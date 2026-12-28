/* -*- mode: c; tab-width: 4; c-basic-offset: 4; c-file-style: "linux" -*- */
//
// Real-time on-map combat for SDLPAL.
//
// SDLPAL is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License, version 3
// as published by the Free Software Foundation.
//
// How it works: monsters on the map are event objects whose touch script is
//    0007 (start battle) -> [0003 jump] -> 0052 (vanish) -> 0050 (fade) -> 0000
// Instead of running that script, the event object is replaced by its enemy
// team, drawn with the battle sprites and driven by one tick per map frame.
// Anything with a different script (bosses, story fights) is left alone and
// still uses the original battle screen.
//

#include "main.h"
#include "arpg.h"
#include <math.h>

#ifdef PAL_ARPG_TEST
#define MAX_PACKS          16
#else
#define MAX_PACKS          4
#endif
#define MAX_POPUPS         24
#define MAX_FLIPPED        2048
#define MAX_EFFECTS        24
#define MAX_SMOOTH_EVENTS  8192

// All distances are |dx| + 2 * |dy|, the same isometric metric play.c uses.
#define AGGRO_RANGE        150
#define LEASH_RANGE        420
#define ENEMY_REACH        48
#define ENEMY_HIT_REACH    64
#define PLAYER_REACH       84
#define SPELL_RANGE        320
#define ALLY_RANGE         280    // followers do not chase farther than this from the leader

#define SWING_TICKS        4
#define SWING_HIT_TICK     2     // ticks left when the blow lands
#define CAST_TICKS         8
#define CAST_FIRE_TICK     3     // ticks left when the spell goes off
#define MAX_ATTACKERS      2     // enemies allowed to wind up at the same time

typedef enum { kMobChase, kMobWindup, kMobCast, kMobRecover, kMobDying } MOBSTATE;

typedef struct tagMOB
{
   BOOL       fUsed;
   ENEMY      e;
   LPSPRITE   lpSprite;
   int        iHP, iMaxHP;
   int        x, y;
   int        px, py;       // position one tick ago
   int        iTarget;      // party member it is after
   BOOL       fMelee;       // decided on a physical attack
   MOBSTATE   state;
   int        iTimer;       // ticks left in the current state
   int        iWindup;      // total windup ticks
   int        iCooldown;    // ticks until it may attack again
   int        iHurt;        // ticks of hit stun left
   int        iFrame, iAnim;
   BOOL       fFlip;
   WORD       wObject;                   // enemy object
   WORD       wTurnScript, wReadyScript; // scripted battles only
   BOOL       fActed;                    // has had its first turn
} MOB;

typedef struct tagPACK
{
   BOOL       fActive;
   WORD       wEvent;
   WORD       wVanish;
   WORD       wLostScript;
   BOOL       fScripted;    // fought inside ARPG_ScriptBattle
   BOOL       fBoss;        // no running away
   int        nSlot;        // slots the enemy team has, for summons
   int        iExp, iCash;
   WORD       rgwEndScript[MAX_ENEMIES_IN_TEAM];   // item drops
   MOB        rgMob[MAX_ENEMIES_IN_TEAM];
} PACK;

typedef struct tagPOPUP
{
   int        iTTL, x, y, iValue;
   NUMCOLOR   color;
} POPUP;

typedef struct tagFIGHTER
{
   BOOL       fDetached;    // follower has left the formation; x, y are valid
   int        x, y;
   WORD       wDirection;
   int        iWalk;
   int        iSwing, iCast, iCooldown, iHurt;   // ticks left
   WORD       wSpell;
   BOOL       fFlip;
} FIGHTER;

typedef struct tagEFFECT
{
   LPSPRITE   lpSprite;
   int        nFrame, iFire, iFrameMs, iTotal;   // iTotal = 0: unused
   int        iMs;
   int        x, y;
   BOOL       fScreen;      // x, y are screen coordinates
   WORD       wObject;
   int        iMember, iStrength;
   MOB       *lpTarget;     // NULL: every enemy in range
   int        iTargetMember;
   BOOL       fHit;         // damage already dealt
} EFFECT;

static PACK     g_rgPack[MAX_PACKS];
static FIGHTER  g_rgFighter[MAX_PLAYABLE_PLAYER_ROLES];
static EFFECT   g_rgEffect[MAX_EFFECTS];
static LPSPRITE g_rgFireSprite[256];
static WORD     g_wSpell, g_wSpellRole;
static int      g_iSpellMember;
static BOOL     g_fSmooth;
static float    g_flAlpha = 1.0f;
static int      g_nRedraw;    // frames drawn between ticks, for testing
static PAL_POS  g_prevViewport;
static int      g_rgPrevParty[MAX_PLAYABLE_PLAYER_ROLES][2];
static WORD     g_rgPrevEvent[MAX_SMOOTH_EVENTS][2];
static POPUP    g_rgPopup[MAX_POPUPS];
static LPSPRITE g_rgEnemySprite[1024];
static LPSPRITE g_rgPlayerSprite[256];
static struct { LPCBITMAPRLE lpSrc; LPBYTE lpDst; } g_rgFlipped[MAX_FLIPPED];
static int      g_nFlipped;
static PACK    *g_lpScriptPack;   // the battle ARPG_ScriptBattle is running
static INT      g_iScriptResult;
static BOOL     g_rgfSynced[MAX_ENEMIES_IN_TEAM];

static int PartyX(VOID) { return PAL_X(gpGlobals->viewport) + PAL_X(gpGlobals->partyoffset); }
static int PartyY(VOID) { return PAL_Y(gpGlobals->viewport) + PAL_Y(gpGlobals->partyoffset); }
static WORD Role(int i) { return gpGlobals->rgParty[i].wPlayerRole; }
static BOOL Standing(int i) { return gpGlobals->g.PlayerRoles.rgwHP[Role(i)] > 0; }
static int Dist(int x1, int y1, int x2, int y2) { return abs(x1 - x2) + abs(y1 - y2) * 2; }

static WORD
DirTo(
   int        dx,
   int        dy
)
{
   return (dx > 0) ? (dy > 0 ? kDirEast : kDirNorth) : (dy > 0 ? kDirSouth : kDirWest);
}

static int
FighterX(
   int        i
)
{
   if (i == 0)
   {
      return PartyX();
   }
   return g_rgFighter[i].fDetached ? g_rgFighter[i].x : gpGlobals->rgParty[i].x + PAL_X(gpGlobals->viewport);
}

static int
FighterY(
   int        i
)
{
   if (i == 0)
   {
      return PartyY();
   }
   return g_rgFighter[i].fDetached ? g_rgFighter[i].y : gpGlobals->rgParty[i].y + PAL_Y(gpGlobals->viewport);
}

BOOL
ARPG_Enabled(
   VOID
)
{
   static int iEnabled = -1;
   if (iEnabled < 0)
   {
      const char *p = getenv("PAL_ARPG");
      iEnabled = !(p != NULL && p[0] == '0');
   }
   return iEnabled;
}

VOID
ARPG_Reset(
   VOID
)
{
   memset(g_rgPack, 0, sizeof(g_rgPack));
   memset(g_rgPopup, 0, sizeof(g_rgPopup));
   memset(g_rgFighter, 0, sizeof(g_rgFighter));
   memset(g_rgEffect, 0, sizeof(g_rgEffect));
   // g_lpScriptPack stays: ARPG_ScriptBattle sees its pack gone and stops
}

//
// Sprites. Loaded once and kept: the GPU backend caches bitmaps by address.
//
static LPSPRITE
LoadSprite(
   FILE      *fp,
   int        iChunk
)
{
   LPSPRITE   lp;
   int        l = PAL_MKFGetDecompressedSize(iChunk, fp);

   if (l <= 0)
   {
      return NULL;
   }
   lp = UTIL_calloc(l, 1);
   PAL_MKFDecompressChunk(lp, l, iChunk, fp);
   return lp;
}

static LPSPRITE
EnemySprite(
   WORD       wEnemyID
)
{
   if (wEnemyID >= sizeof(g_rgEnemySprite) / sizeof(g_rgEnemySprite[0]))
   {
      return NULL;
   }
   if (g_rgEnemySprite[wEnemyID] == NULL)
   {
      FILE *fp = UTIL_OpenRequiredFile("abc.mkf");
      g_rgEnemySprite[wEnemyID] = LoadSprite(fp, wEnemyID);
      fclose(fp);
   }
   return g_rgEnemySprite[wEnemyID];
}

static LPSPRITE
PlayerSprite(
   int        iMember
)
{
   WORD s = PAL_GetPlayerBattleSprite(gpGlobals->rgParty[iMember].wPlayerRole);

   if (s >= sizeof(g_rgPlayerSprite) / sizeof(g_rgPlayerSprite[0]))
   {
      return NULL;
   }
   if (g_rgPlayerSprite[s] == NULL)
   {
      g_rgPlayerSprite[s] = LoadSprite(gpGlobals->f.fpF, s);
   }
   return g_rgPlayerSprite[s];
}

//
// Battle sprites only face one way, so build mirrored RLE bitmaps on demand.
//
static LPCBITMAPRLE
Flip(
   LPCBITMAPRLE   lpSrc
)
{
   int      i, w, h, x, y;
   LPCBYTE  p = lpSrc;
   LPBYTE   px, mask, out, q;

   if (lpSrc == NULL)
   {
      return NULL;
   }
   for (i = 0; i < g_nFlipped; i++)
   {
      if (g_rgFlipped[i].lpSrc == lpSrc)
      {
         return g_rgFlipped[i].lpDst;
      }
   }
   if (g_nFlipped >= MAX_FLIPPED)
   {
      return lpSrc;
   }

   w = PAL_RLEGetWidth(lpSrc);
   h = PAL_RLEGetHeight(lpSrc);
   if (p[0] == 0x02 && p[1] == 0x00 && p[2] == 0x00 && p[3] == 0x00)
   {
      p += 4;
   }
   p += 4;

   px = UTIL_calloc(w * h, 2);
   mask = px + w * h;
   for (i = 0; i < w * h;)
   {
      int T = *p++;
      if ((T & 0x80) && T <= 0x80 + w)
      {
         i += T - 0x80;
      }
      else
      {
         for (; T > 0; T--, i++, p++)
         {
            if (i < w * h)
            {
               int d = (i / w) * w + (w - 1 - i % w);
               px[d] = *p;
               mask[d] = 1;
            }
         }
      }
   }

   out = q = UTIL_calloc(4 + w * h * 2 + h * 2, 1);
   *q++ = w & 0xFF; *q++ = w >> 8;
   *q++ = h & 0xFF; *q++ = h >> 8;
   for (y = 0; y < h; y++)
   {
      for (x = 0; x < w;)
      {
         int n = 1;
         BYTE m = mask[y * w + x];
         while (x + n < w && n < 127 && mask[y * w + x + n] == m)
         {
            n++;
         }
         if (m)
         {
            *q++ = n;
            memcpy(q, px + y * w + x, n);
            q += n;
         }
         else
         {
            *q++ = 0x80 + n;
         }
         x += n;
      }
   }
   free(px);

   g_rgFlipped[g_nFlipped].lpSrc = lpSrc;
   g_rgFlipped[g_nFlipped++].lpDst = out;
   return out;
}

static LPCBITMAPRLE
HealthBar(
   int        iFill          // 0 - 24
)
{
   static BYTE rgBar[25][4 + 3 * 27];
   LPBYTE      p = rgBar[iFill];

   if (p[0] == 0)
   {
      int x, y;
      *p++ = 26; *p++ = 0; *p++ = 3; *p++ = 0;
      for (y = 0; y < 3; y++)
      {
         *p++ = 26;
         for (x = 0; x < 26; x++)
         {
            *p++ = (y == 1 && x >= 1 && x <= iFill) ? 0x1A : 0x00;
         }
      }
   }
   return rgBar[iFill];
}

static VOID
AddPopup(
   int        x,
   int        y,
   int        iValue,
   NUMCOLOR   color
)
{
   int i, iOldest = 0;
   for (i = 0; i < MAX_POPUPS; i++)
   {
      if (g_rgPopup[i].iTTL < g_rgPopup[iOldest].iTTL)
      {
         iOldest = i;
      }
   }
   g_rgPopup[iOldest].iTTL = 8;
   g_rgPopup[iOldest].x = x;
   g_rgPopup[iOldest].y = y;
   g_rgPopup[iOldest].iValue = iValue;
   g_rgPopup[iOldest].color = color;
}

//
// Recognize the common monster script. Returns the start-battle entry or NULL.
//
static LPSCRIPTENTRY
MobScript(
   WORD       wEvent,
   LPWORD     pwVanish
)
{
   LPEVENTOBJECT   p = &gpGlobals->g.lprgEventObject[wEvent - 1];
   LPSCRIPTENTRY   s = gpGlobals->g.lprgScriptEntry, lpBattle;
   int             i = p->wTriggerScript, n;

   if (p->wTriggerMode < kTriggerTouchNear || i == 0 ||
      s[i].wOperation != 0x0007 || s[i].rgwOperand[2] == 0)
   {
      return NULL;
   }
   lpBattle = &s[i++];

   for (n = 0; n < 4 && s[i].wOperation == 0x0003 && s[i].rgwOperand[1] == 0; n++)
   {
      i = s[i].rgwOperand[0];
   }
   if (s[i].wOperation != 0x0052 || s[i + 1].wOperation != 0x0050 || s[i + 2].wOperation != 0)
   {
      return NULL;
   }
   if (pwVanish != NULL)
   {
      *pwVanish = s[i].rgwOperand[0] ? s[i].rgwOperand[0] : 800;
   }
   return lpBattle;
}

BOOL
ARPG_IsMob(
   WORD       wEventObjectID
)
{
   return ARPG_Enabled() && MobScript(wEventObjectID, NULL) != NULL;
}

BOOL
ARPG_OwnsEvent(
   WORD       wEventObjectID
)
{
   int i;
   for (i = 0; i < MAX_PACKS; i++)
   {
      if (g_rgPack[i].fActive && g_rgPack[i].wEvent == wEventObjectID)
      {
         return TRUE;
      }
   }
   return FALSE;
}

BOOL
ARPG_InCombat(
   VOID
)
{
   int i;
   for (i = 0; i < MAX_PACKS; i++)
   {
      if (g_rgPack[i].fActive)
      {
         return TRUE;
      }
   }
   return FALSE;
}

BOOL
ARPG_PlayerBusy(
   VOID
)
{
   return g_rgFighter[0].iSwing > 0 || g_rgFighter[0].iCast > 0 || (ARPG_InCombat() && !Standing(0));
}

static BOOL
Alive(
   const MOB *m
)
{
   return m->fUsed && m->state != kMobDying;
}

static MOB *
NearestTo(
   int        x,
   int        y,
   int       *pDist
)
{
   MOB  *best = NULL;
   int   i, j, d, bd = 0x7FFFFFFF;

   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
      {
         MOB *m = &g_rgPack[i].rgMob[j];
         if (Alive(m) && (d = Dist(m->x, m->y, x, y)) < bd)
         {
            bd = d;
            best = m;
         }
      }
   }
   *pDist = bd;
   return best;
}

static MOB *
Nearest(
   int       *pDist
)
{
   return NearestTo(PartyX(), PartyY(), pDist);
}

//
// A pack goes away: spells in flight must not point into it.
//
static VOID
ForgetTargets(
   PACK      *pack
)
{
   int i;
   for (i = 0; i < MAX_EFFECTS; i++)
   {
      MOB *t = g_rgEffect[i].lpTarget;
      if (t >= pack->rgMob && t < pack->rgMob + MAX_ENEMIES_IN_TEAM)
      {
         g_rgEffect[i].lpTarget = NULL;
         g_rgEffect[i].fHit = TRUE;
      }
   }
}

BOOL
ARPG_NearestEnemy(
   int       *px,
   int       *py,
   int       *pDist
)
{
   MOB *m = Nearest(pDist);
   if (m == NULL)
   {
      return FALSE;
   }
   *px = m->x;
   *py = m->y;
   return TRUE;
}

static const int g_rgSpawnOffset[][2] = {
   {0, 0}, {-32, 16}, {32, -16}, {-32, -16}, {32, 16}, {0, 32}, {0, -32}, {-64, 0}, {64, 0}
};
#define NUM_SPAWN_OFFSET ((int)(sizeof(g_rgSpawnOffset) / sizeof(g_rgSpawnOffset[0])))

static VOID
InitMob(
   PACK      *pack,
   int        k,
   WORD       w,
   int        bx,
   int        by,
   int       *po
)
{
   MOB *m = &pack->rgMob[k];

   memset(m, 0, sizeof(*m));
   m->wObject = w;
   m->e = gpGlobals->g.lprgEnemy[gpGlobals->g.rgObject[w].enemy.wEnemyID];
   m->lpSprite = EnemySprite(gpGlobals->g.rgObject[w].enemy.wEnemyID);
   m->iHP = m->iMaxHP = m->e.wHealth;
   m->wTurnScript = gpGlobals->g.rgObject[w].enemy.wScriptOnTurnStart;
   m->wReadyScript = gpGlobals->g.rgObject[w].enemy.wScriptOnReady;
   pack->rgwEndScript[k] = gpGlobals->g.rgObject[w].enemy.wScriptOnBattleEnd;
   m->x = bx;
   m->y = by;
   for (; *po < NUM_SPAWN_OFFSET; (*po)++)
   {
      int x = bx + g_rgSpawnOffset[*po][0], y = by + g_rgSpawnOffset[*po][1];
      if (*po == 0 || !PAL_CheckObstacle(PAL_XY(x, y), FALSE, 0))
      {
         m->x = x;
         m->y = y;
         (*po)++;
         break;
      }
   }
   m->px = m->x;
   m->py = m->y;
   m->state = kMobChase;
   m->fUsed = TRUE;
}

static VOID
SpawnTeam(
   PACK      *pack,
   WORD       wTeam,
   int        bx,
   int        by
)
{
   int i, n = 0, o = 0;

   memset(pack, 0, sizeof(*pack));
   for (i = 0; i < MAX_ENEMIES_IN_TEAM; i++)
   {
      WORD w = gpGlobals->g.lprgEnemyTeam[wTeam].rgwEnemy[i];
      if (w == 0xFFFF)
      {
         continue;
      }
      pack->nSlot++;
      if (w == 0)
      {
         continue;
      }
      InitMob(pack, n, w, bx, by, &o);
      pack->rgMob[n].iCooldown = 4 + n * 3;
      n++;
   }
   pack->fActive = (n > 0);
}

static VOID
Spawn(
   PACK      *pack,
   WORD       wEvent
)
{
   LPEVENTOBJECT   p = &gpGlobals->g.lprgEventObject[wEvent - 1];
   WORD            wVanish = 0;
   LPSCRIPTENTRY   s = MobScript(wEvent, &wVanish);

   SpawnTeam(pack, s->rgwOperand[0], p->x, p->y);
   pack->wEvent = wEvent;
   pack->wVanish = wVanish;
   pack->wLostScript = s->rgwOperand[1];
   ARPG_LOG("spawn event=%d hp=%d at %d,%d\n", wEvent, pack->rgMob[0].iHP, p->x, p->y);
}

//
// Give the rewards of a cleared pack, then do what the original script does.
//
static VOID
FinishPack(
   PACK      *pack
)
{
   int             i, j;

   gpGlobals->dwCash += pack->iCash;

   for (i = 0; i < MAX_ENEMIES_IN_TEAM; i++)
   {
      if (pack->rgwEndScript[i] != 0)
      {
         PAL_RunTriggerScript(pack->rgwEndScript[i], i);
      }
   }

   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      WORD    w = gpGlobals->rgParty[i].wPlayerRole;
      DWORD   dwExp;

      if (gpGlobals->g.PlayerRoles.rgwHP[w] == 0)
      {
         continue;
      }

      dwExp = gpGlobals->Exp.rgPrimaryExp[w].wExp + pack->iExp;
      while (gpGlobals->g.PlayerRoles.rgwLevel[w] < MAX_LEVELS &&
         dwExp >= gpGlobals->g.rgLevelUpExp[gpGlobals->g.PlayerRoles.rgwLevel[w]])
      {
         dwExp -= gpGlobals->g.rgLevelUpExp[gpGlobals->g.PlayerRoles.rgwLevel[w]];
         PAL_PlayerLevelUp(w, 1);
         gpGlobals->g.PlayerRoles.rgwHP[w] = gpGlobals->g.PlayerRoles.rgwMaxHP[w];
         gpGlobals->g.PlayerRoles.rgwMP[w] = gpGlobals->g.PlayerRoles.rgwMaxMP[w];
         ARPG_LOG("level up role=%d level=%d\n", w, gpGlobals->g.PlayerRoles.rgwLevel[w]);
      }
      gpGlobals->Exp.rgPrimaryExp[w].wExp = (WORD)dwExp;

      for (j = 0; w < MAX_PLAYABLE_PLAYER_ROLES && j < gpGlobals->g.nLevelUpMagic; j++)
      {
         LEVELUPMAGIC m = gpGlobals->g.lprgLevelUpMagic[j].m[w];
         if (m.wMagic != 0 && m.wLevel <= gpGlobals->g.PlayerRoles.rgwLevel[w])
         {
            PAL_AddMagic(w, m.wMagic);
         }
      }
   }

   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      WORD    w = Role(i);

      //
      // The original recovers half of what is missing after each battle,
      // including members who fell.
      //
      gpGlobals->g.PlayerRoles.rgwHP[w] +=
         (gpGlobals->g.PlayerRoles.rgwMaxHP[w] - gpGlobals->g.PlayerRoles.rgwHP[w]) / 2;
      gpGlobals->g.PlayerRoles.rgwMP[w] +=
         (gpGlobals->g.PlayerRoles.rgwMaxMP[w] - gpGlobals->g.PlayerRoles.rgwMP[w]) / 2;
   }

   if (pack->fScripted)
   {
      g_iScriptResult = kBattleResultWon;   // the script that started it goes on from here
   }
   else
   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[pack->wEvent - 1];
      p->sState *= -1;
      p->sVanishTime = pack->wVanish;
   }
   ARPG_LOG("clear event=%d exp=%d cash=%d player_hp=%d\n", pack->wEvent, pack->iExp, pack->iCash,
      gpGlobals->g.PlayerRoles.rgwHP[gpGlobals->rgParty[0].wPlayerRole]);
   pack->fActive = FALSE;
}

static VOID
HitMob(
   PACK      *pack,
   MOB       *m,
   int        iDamage,
   BOOL       fCritical,
   int        iFromX
)
{
   int x = m->x + ((m->x >= iFromX) ? 8 : -8);

   if (iDamage <= 0)
   {
      iDamage = 1;
   }
   m->iHP -= iDamage;
   m->iHurt = 2;
   if (fCritical && (m->state == kMobWindup || m->state == kMobCast))
   {
      m->state = kMobRecover;   // critical hits interrupt
      m->iTimer = 3;
   }
   if (!PAL_CheckObstacle(PAL_XY(x, m->y), FALSE, 0))
   {
      m->x = x;
   }
   AddPopup(m->x, m->y - 44, iDamage, fCritical ? kNumColorYellow : kNumColorBlue);

   if (m->iHP <= 0)
   {
      m->state = kMobDying;
      m->iTimer = 5;
      pack->iExp += m->e.wExp;
      pack->iCash += m->e.wCash;
      AUDIO_PlaySound(m->e.wDeathSound);
   }
}

//
// Same numbers as kBattleActionAttack in fight.c
//
static VOID
PhysicalHit(
   PACK      *pack,
   MOB       *m,
   int        iMember
)
{
   WORD    w = Role(iMember);
   WORD    def = m->e.wDefense + (m->e.wLevel + 6) * 4;
   int     iDamage;
   BOOL    fCritical = FALSE;

   iDamage = PAL_CalcPhysicalAttackDamage(PAL_GetPlayerAttackStrength(w), def, m->e.wPhysicalResistance);
   iDamage += RandomLong(1, 2);
   if (RandomLong(0, 5) == 0 || gpGlobals->rgPlayerStatus[w][kStatusBravery] > 0)
   {
      iDamage *= 3;
      fCritical = TRUE;
   }
   if (w == 0 && RandomLong(0, 11) == 0)
   {
      iDamage *= 2;
      fCritical = TRUE;
   }
   iDamage = (int)(iDamage * RandomFloat(1, 1.125));
   HitMob(pack, m, iDamage, fCritical, FighterX(iMember));
   ARPG_LOG("member %d hits %d%s, enemy hp=%d\n", iMember, iDamage, fCritical ? " crit" : "", m->iHP);
}

static VOID
HurtMember(
   int        iMember,
   int        iDamage
)
{
   WORD    w = Role(iMember);

   if (iDamage <= 0)
   {
      iDamage = 1;
   }
   if (iDamage > gpGlobals->g.PlayerRoles.rgwHP[w])
   {
      iDamage = gpGlobals->g.PlayerRoles.rgwHP[w];
   }
#ifdef PAL_ARPG_TEST
   if (getenv("PAL_TEST_IMMORTAL") != NULL && iDamage >= gpGlobals->g.PlayerRoles.rgwHP[w])
   {
      iDamage = gpGlobals->g.PlayerRoles.rgwHP[w] - 1;   // long fights, to see every script
   }
#endif
   gpGlobals->g.PlayerRoles.rgwHP[w] -= iDamage;
   g_rgFighter[iMember].iHurt = 2;
   AddPopup(FighterX(iMember), FighterY(iMember) - 50, iDamage, kNumColorCyan);
   ARPG_LOG("member %d takes %d, hp=%d\n", iMember, iDamage, gpGlobals->g.PlayerRoles.rgwHP[w]);

   if (gpGlobals->g.PlayerRoles.rgwHP[w] == 0)
   {
      AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwDeathSound[w]);
      g_rgFighter[iMember].iSwing = g_rgFighter[iMember].iCast = 0;
   }
}

//
// Same numbers as the physical attack in PAL_BattleEnemyPerformAction
//
static VOID
MobHit(
   MOB       *m
)
{
   WORD    w = Role(m->iTarget);
   int     str = (SHORT)m->e.wAttackStrength + (m->e.wLevel + 6) * 6;
   int     iDamage;

   if (RandomLong(0, 16) >= 10)
   {
      AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwCoverSound[w]);
      ARPG_LOG("member %d blocks\n", m->iTarget);
      return;
   }
   if (str < 0)
   {
      str = 0;
   }
   iDamage = PAL_CalcPhysicalAttackDamage(str + RandomLong(0, 2), PAL_GetPlayerDefense(w), 2);
   iDamage += RandomLong(0, 1);
   if (gpGlobals->rgPlayerStatus[w][kStatusProtect])
   {
      iDamage /= 2;
   }
   AUDIO_PlaySound(m->e.wCallSound);
   HurtMember(m->iTarget, iDamage);
}

//
// ---- Spells ----
//
static LPMAGIC
MagicOf(
   WORD       wObject
)
{
   return &gpGlobals->g.lprgMagic[gpGlobals->g.rgObject[wObject].magic.wMagicNumber];
}

//
// Damage spells whose scripts do nothing that needs the battle screen.
// Summons, trances and per-turn statuses are not supported on the map.
//
static BOOL
IsAttackSpell(
   WORD       wObject
)
{
   LPMAGIC         g = MagicOf(wObject);
   LPSCRIPTENTRY   s = &gpGlobals->g.lprgScriptEntry[gpGlobals->g.rgObject[wObject].magic.wScriptOnUse];

   if (g->wType > kMagicTypeAttackField || (SHORT)g->wBaseDamage <= 0 ||
      gpGlobals->g.rgObject[wObject].magic.wScriptOnSuccess != 0)
   {
      return FALSE;
   }
   // use script: none, pay cash (1e), shake (35) or blow (6b)
   return gpGlobals->g.rgObject[wObject].magic.wScriptOnUse == 0 ||
      (s[1].wOperation == 0 && (s->wOperation == 0x001E || s->wOperation == 0x0035 || s->wOperation == 0x006B));
}

//
// Enemies also cast damage spells that poison. The poison is left out: it
// only works turn by turn.
//
static BOOL
IsEnemySpell(
   WORD       wObject
)
{
   LPMAGIC g = MagicOf(wObject);
   return IsAttackSpell(wObject) || (g->wType <= kMagicTypeAttackField && (SHORT)g->wBaseDamage > 0);
}

static BOOL
IsHealSpell(
   WORD       wObject
)
{
   LPMAGIC     g = MagicOf(wObject);
   OBJECT     *o = &gpGlobals->g.rgObject[wObject];

   return (g->wType == kMagicTypeApplyToPlayer || g->wType == kMagicTypeApplyToParty) &&
      o->magic.wScriptOnUse == 0 && o->magic.wScriptOnSuccess != 0 &&
      gpGlobals->g.lprgScriptEntry[o->magic.wScriptOnSuccess].wOperation == 0x001B;
}

//
// Walk the list of (member, spell) pairs. Returns FALSE when there is none.
//
static BOOL
SelectSpell(
   BOOL       fNext
)
{
   int    i, j, iFirstMember = -1;
   WORD   wFirst = 0;
   BOOL   fPassed = FALSE;

   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      for (j = 0; j < MAX_PLAYER_MAGICS; j++)
      {
         WORD wObject = gpGlobals->g.PlayerRoles.rgwMagic[j][Role(i)];
         if (wObject == 0 || !Standing(i) || (!IsAttackSpell(wObject) && !IsHealSpell(wObject)))
         {
            continue;
         }
         if (Role(i) == g_wSpellRole && wObject == g_wSpell)
         {
            if (!fNext)
            {
               g_iSpellMember = i;
               return TRUE;
            }
            fPassed = TRUE;
            continue;
         }
         if (fPassed)
         {
            g_iSpellMember = i;
            g_wSpellRole = Role(i);
            g_wSpell = wObject;
            return TRUE;
         }
         if (iFirstMember < 0)
         {
            iFirstMember = i;
            wFirst = wObject;
         }
      }
   }
   if (iFirstMember >= 0)
   {
      g_iSpellMember = iFirstMember;
      g_wSpellRole = Role(iFirstMember);
      g_wSpell = wFirst;
      return TRUE;
   }
   if (!fPassed)
   {
      g_wSpell = 0;
   }
   return fPassed;
}

static VOID
AddEffect(
   WORD       wObject,
   int        x,
   int        y,
   int        iMember,      // caster, or -1 when cast by an enemy
   int        str,
   MOB       *target,
   int        iTargetMember,
   BOOL       fCarryDamage
)
{
   LPMAGIC   g = MagicOf(wObject);
   LPSPRITE  lp;
   int       i, n;

   if (g->wEffect >= sizeof(g_rgFireSprite) / sizeof(g_rgFireSprite[0]))
   {
      return;
   }
   if (g_rgFireSprite[g->wEffect] == NULL)
   {
      g_rgFireSprite[g->wEffect] = LoadSprite(gpGlobals->f.fpFIRE, g->wEffect);
   }
   lp = g_rgFireSprite[g->wEffect];

   for (i = 0; i < MAX_EFFECTS && g_rgEffect[i].iTotal > 0; i++);
   if (i == MAX_EFFECTS)
   {
      if (!fCarryDamage)
      {
         return;
      }
      i = 0;
   }
   n = (lp != NULL) ? PAL_SpriteGetNumFrames(lp) : 1;
   memset(&g_rgEffect[i], 0, sizeof(EFFECT));
   g_rgEffect[i].lpSprite = lp;
   g_rgEffect[i].nFrame = n;
   g_rgEffect[i].iFire = (g->wFireDelay < n) ? g->wFireDelay : 0;
   g_rgEffect[i].iFrameMs = (g->wSpeed + 5) * 10;
   if (g_rgEffect[i].iFrameMs < 20)
   {
      g_rgEffect[i].iFrameMs = 20;
   }
   g_rgEffect[i].iTotal = n;
   if ((SHORT)g->wEffectTimes > 0)
   {
      g_rgEffect[i].iTotal += (n - g_rgEffect[i].iFire) * (SHORT)g->wEffectTimes;
   }
   g_rgEffect[i].x = x + (SHORT)g->wXOffset;
   g_rgEffect[i].y = y + (SHORT)g->wYOffset;
   g_rgEffect[i].fScreen = (g->wType == kMagicTypeAttackField);
   g_rgEffect[i].wObject = wObject;
   g_rgEffect[i].iMember = iMember;
   g_rgEffect[i].iStrength = str;
   g_rgEffect[i].lpTarget = target;
   g_rgEffect[i].iTargetMember = iTargetMember;
   g_rgEffect[i].fHit = !fCarryDamage;
}

//
// An attack spell takes effect: place the animation, damage follows later.
//
static VOID
LaunchAttack(
   WORD       wObject,
   int        iMember,
   MOB       *caster,
   MOB       *target
)
{
   LPMAGIC   g = MagicOf(wObject);
   int       i, j, n = 0, sx = 0, sy = 0, str;

   if (iMember >= 0)
   {
      str = PAL_GetPlayerMagicStrength(Role(iMember));
   }
   else
   {
      str = (SHORT)caster->e.wMagicStrength + (caster->e.wLevel + 6) * 6;
      if (str < 0)
      {
         str = 0;
      }
   }
   AUDIO_PlaySound(g->wSound);

   if (g->wType == kMagicTypeNormal)
   {
      if (iMember >= 0)
      {
         AddEffect(wObject, target->x, target->y, iMember, str, target, 0, TRUE);
      }
      else
      {
         AddEffect(wObject, FighterX(caster->iTarget), FighterY(caster->iTarget), -1, str, NULL, caster->iTarget, TRUE);
      }
      return;
   }

   if (g->wType == kMagicTypeAttackField)
   {
      AddEffect(wObject, 160, 200, iMember, str, NULL, -1, TRUE);   // covers the screen
      return;
   }

   if (iMember >= 0)
   {
      for (i = 0; i < MAX_PACKS; i++)
      {
         for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
         {
            MOB *m = &g_rgPack[i].rgMob[j];
            if (Alive(m) && Dist(m->x, m->y, PartyX(), PartyY()) <= SPELL_RANGE)
            {
               if (g->wType == kMagicTypeAttackAll)
               {
                  AddEffect(wObject, m->x, m->y, iMember, str, NULL, -1, n == 0);
               }
               sx += m->x;
               sy += m->y;
               n++;
            }
         }
      }
   }
   else
   {
      for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
      {
         if (Standing(i))
         {
            if (g->wType == kMagicTypeAttackAll)
            {
               AddEffect(wObject, FighterX(i), FighterY(i), -1, str, NULL, -1, n == 0);
            }
            sx += FighterX(i);
            sy += FighterY(i);
            n++;
         }
      }
   }
   if (g->wType == kMagicTypeAttackWhole && n > 0)
   {
      AddEffect(wObject, sx / n, sy / n, iMember, str, NULL, -1, TRUE);
   }
}

static VOID
SpellDamage(
   EFFECT    *fx
)
{
   LPMAGIC   g = MagicOf(fx->wObject);
   int       i, j;

   if (g->wShake > 0)
   {
      VIDEO_ShakeScreen(g->wShake, 3);
   }

   if (fx->iMember >= 0)
   {
      for (i = 0; i < MAX_PACKS; i++)
      {
         for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
         {
            MOB   *m = &g_rgPack[i].rgMob[j];
            int    d;
            if (!Alive(m) || (fx->lpTarget != NULL && fx->lpTarget != m) ||
               (fx->lpTarget == NULL && Dist(m->x, m->y, PartyX(), PartyY()) > SPELL_RANGE))
            {
               continue;
            }
            d = PAL_CalcMagicDamage(fx->iStrength, m->e.wDefense + (m->e.wLevel + 6) * 4,
               m->e.wElemResistance, m->e.wPoisonResistance, 1, fx->wObject);
            HitMob(&g_rgPack[i], m, d, FALSE, FighterX(fx->iMember));
            ARPG_LOG("spell %d hits %d, enemy hp=%d\n", fx->wObject, d, m->iHP);
         }
      }
      return;
   }

   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      WORD   rgwRes[NUM_MAGIC_ELEMENTAL], w = Role(i);
      int    d;
      if (!Standing(i) || (fx->iTargetMember >= 0 && fx->iTargetMember != i))
      {
         continue;
      }
      for (j = 0; j < NUM_MAGIC_ELEMENTAL; j++)
      {
         rgwRes[j] = 100 + PAL_GetPlayerElementalResistance(w, j);
      }
      d = PAL_CalcMagicDamage(fx->iStrength, PAL_GetPlayerDefense(w), rgwRes,
         100 + PAL_GetPlayerPoisonResistance(w), 20, fx->wObject);
      d /= ((gpGlobals->rgPlayerStatus[w][kStatusProtect] > 0) ? 2 : 1) + (RandomLong(0, 2) == 0 ? 1 : 0);
      ARPG_LOG("enemy spell %d\n", fx->wObject);
      HurtMember(i, d);
   }
}

static VOID
UpdateEffects(
   VOID
)
{
   int i;
   for (i = 0; i < MAX_EFFECTS; i++)
   {
      EFFECT *fx = &g_rgEffect[i];
      if (fx->iTotal <= 0)
      {
         continue;
      }
      fx->iMs += FRAME_TIME;
      if (!fx->fHit && fx->iMs >= fx->iTotal * fx->iFrameMs * 6 / 10)
      {
         fx->fHit = TRUE;
         SpellDamage(fx);
      }
      if (fx->iMs >= fx->iTotal * fx->iFrameMs)
      {
         fx->iTotal = 0;
      }
   }
}

VOID
ARPG_NextSpell(
   VOID
)
{
   if (SelectSpell(TRUE))
   {
      ARPG_LOG("selected spell %d of member %d\n", g_wSpell, g_iSpellMember);
   }
}

VOID
ARPG_CastSpell(
   VOID
)
{
   FIGHTER  *f;
   int       d;

   if (!SelectSpell(FALSE))
   {
      return;
   }
   f = &g_rgFighter[g_iSpellMember];
   if (f->iSwing > 0 || f->iCast > 0 ||
      gpGlobals->g.PlayerRoles.rgwMP[g_wSpellRole] < MagicOf(g_wSpell)->wCostMP ||
      (IsAttackSpell(g_wSpell) && (Nearest(&d) == NULL || d > SPELL_RANGE)))
   {
      return;
   }
   f->wSpell = g_wSpell;
   f->iCast = CAST_TICKS;
   AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwMagicSound[g_wSpellRole]);
}

static VOID
FinishCast(
   int        iMember
)
{
   FIGHTER  *f = &g_rgFighter[iMember];
   OBJECT   *o = &gpGlobals->g.rgObject[f->wSpell];
   LPMAGIC   g = MagicOf(f->wSpell);
   WORD      w = Role(iMember);
   int       i, d;

   if (IsAttackSpell(f->wSpell))
   {
      MOB *m = Nearest(&d);
      if (m == NULL || d > SPELL_RANGE)
      {
         return;
      }
      if (o->magic.wScriptOnUse != 0)
      {
         o->magic.wScriptOnUse = PAL_RunTriggerScript(o->magic.wScriptOnUse, w);
         if (!g_fScriptSuccess)
         {
            return;
         }
      }
      LaunchAttack(f->wSpell, iMember, NULL, m);
   }
   else
   {
      int   rgOld[MAX_PLAYABLE_PLAYER_ROLES], iBest = iMember;
      for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
      {
         LPPLAYERROLES r = &gpGlobals->g.PlayerRoles;
         rgOld[i] = r->rgwHP[Role(i)];
         if (Standing(i) && (int)r->rgwHP[Role(i)] * r->rgwMaxHP[Role(iBest)] <
            (int)r->rgwHP[Role(iBest)] * r->rgwMaxHP[Role(i)])
         {
            iBest = i;   // the most wounded
         }
      }
      o->magic.wScriptOnSuccess = PAL_RunTriggerScript(o->magic.wScriptOnSuccess, Role(iBest));
      if (!g_fScriptSuccess)
      {
         return;   // nobody needs healing, no MP spent
      }
      AUDIO_PlaySound(g->wSound);
      for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
      {
         d = gpGlobals->g.PlayerRoles.rgwHP[Role(i)] - rgOld[i];
         if (d > 0)
         {
            AddPopup(FighterX(i), FighterY(i) - 50, d, kNumColorYellow);
            AddEffect(f->wSpell, FighterX(i), FighterY(i), iMember, 0, NULL, -1, FALSE);
            ARPG_LOG("member %d heals member %d by %d\n", iMember, i, d);
         }
      }
   }

   ARPG_LOG("member %d casts %d, mp %d -> %d\n", iMember, f->wSpell,
      gpGlobals->g.PlayerRoles.rgwMP[w], gpGlobals->g.PlayerRoles.rgwMP[w] - g->wCostMP);
   gpGlobals->g.PlayerRoles.rgwMP[w] -= g->wCostMP;
}

//
// ---- Party members ----
//
static VOID
StartSwing(
   int        iMember,
   MOB       *m
)
{
   FIGHTER *f = &g_rgFighter[iMember];
   f->fFlip = (m != NULL) ? (m->x > FighterX(iMember)) :
      (gpGlobals->wPartyDirection == kDirNorth || gpGlobals->wPartyDirection == kDirEast);
   f->iSwing = SWING_TICKS;
   AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwAttackSound[Role(iMember)]);
}

VOID
ARPG_PlayerAttack(
   VOID
)
{
   int     d;
   MOB    *m = Nearest(&d);

   if (ARPG_PlayerBusy())
   {
      return;
   }
   if (m != NULL && d <= PLAYER_REACH * 2)
   {
      gpGlobals->wPartyDirection = DirTo(m->x - PartyX(), m->y - PartyY());
   }
   else
   {
      m = NULL;
   }
   StartSwing(0, m);
}

static VOID
UpdateFighters(
   VOID
)
{
   int i, p, j, d;

   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      FIGHTER *f = &g_rgFighter[i];

      if (f->iHurt > 0)
      {
         f->iHurt--;
      }
      if (f->iCooldown > 0)
      {
         f->iCooldown--;
      }
      if (f->iCast > 0 && --f->iCast == CAST_FIRE_TICK && Standing(i))
      {
         FinishCast(i);
      }
      if (f->iSwing > 0 && --f->iSwing == SWING_HIT_TICK)
      {
         BOOL  fAll = PAL_PlayerCanAttackAll(Role(i));
         MOB  *nearest = NearestTo(FighterX(i), FighterY(i), &d);
         AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwWeaponSound[Role(i)]);
         for (p = 0; p < MAX_PACKS; p++)
         {
            for (j = 0; g_rgPack[p].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
            {
               MOB *m = &g_rgPack[p].rgMob[j];
               if (Alive(m) && (m == nearest || fAll) &&
                  Dist(m->x, m->y, FighterX(i), FighterY(i)) <= PLAYER_REACH)
               {
                  PhysicalHit(&g_rgPack[p], m, i);
               }
            }
         }
      }
   }
}

//
// Where a follower belongs when nothing is going on (see PAL_UpdatePartyGestures).
//
static VOID
Formation(
   int        i,
   int       *px,
   int       *py
)
{
   TRAIL  *t = &gpGlobals->rgTrail[1];

   if (i == 2)
   {
      *px = t->x + ((t->wDirection == kDirEast || t->wDirection == kDirWest) ? -16 : 16);
      *py = t->y + 8;
   }
   else
   {
      *px = t->x + ((t->wDirection == kDirWest || t->wDirection == kDirSouth) ? 16 : -16);
      *py = t->y + ((t->wDirection == kDirWest || t->wDirection == kDirNorth) ? 8 : -8);
   }
   if (PAL_CheckObstacleWithRange(PAL_XY(*px, *py), TRUE, 0, TRUE))
   {
      *px = t->x;
      *py = t->y;
   }
}

//
// Followers fight on their own: walk to the nearest enemy, strike, come back.
// Called after the leader has moved.
//
VOID
ARPG_MoveAllies(
   VOID
)
{
   int i, d;

   if (!ARPG_Enabled())
   {
      return;
   }

   for (i = 1; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      FIGHTER *f = &g_rgFighter[i];
      MOB     *m;
      int      tx, ty, dx, dy, iStop = 0, iStep = 0, iFrames;

      if (!f->fDetached)
      {
         if (!ARPG_InCombat())
         {
            continue;
         }
         f->x = gpGlobals->rgParty[i].x + PAL_X(gpGlobals->viewport);
         f->y = gpGlobals->rgParty[i].y + PAL_Y(gpGlobals->viewport);
         f->fDetached = TRUE;
         f->iCooldown = 3 + i * 2;
      }

      Formation(i, &tx, &ty);
      if (Dist(f->x, f->y, PartyX(), PartyY()) > 400)
      {
         f->x = tx;   // left behind
         f->y = ty;
      }

      m = NearestTo(f->x, f->y, &d);
      if (m != NULL && Dist(m->x, m->y, PartyX(), PartyY()) <= ALLY_RANGE)
      {
         tx = m->x;
         ty = m->y;
         iStop = PLAYER_REACH - 24;
#ifdef PAL_ARPG_TEST
         if (getenv("PAL_TEST_CAST") != NULL && *getenv("PAL_TEST_CAST") == 'o')
         {
            f->iCooldown = 9;
         }
#endif
         if (Standing(i) && d <= PLAYER_REACH - 8 && f->iCooldown == 0 && f->iSwing == 0 && f->iCast == 0)
         {
            f->wDirection = DirTo(m->x - f->x, m->y - f->y);
            StartSwing(i, m);
            f->iCooldown = SWING_TICKS + 8 + RandomLong(0, 4);
         }
      }

      dx = tx - f->x;
      dy = ty - f->y;
      if ((Standing(i) || !ARPG_InCombat()) && f->iSwing == 0 && f->iCast == 0 &&
         abs(dx) + abs(dy) * 2 > iStop)
      {
         int sx = (abs(dx) < 14) ? dx : (dx > 0 ? 14 : -14);
         int sy = (abs(dy) < 7) ? dy : (dy > 0 ? 7 : -7);
         BOOL fMoved = FALSE;
         f->wDirection = DirTo(dx, dy);
         if (sx != 0 && !PAL_CheckObstacle(PAL_XY(f->x + sx, f->y), FALSE, 0))
         {
            f->x += sx;
            fMoved = TRUE;
         }
         if (sy != 0 && !PAL_CheckObstacle(PAL_XY(f->x, f->y + sy), FALSE, 0))
         {
            f->y += sy;
            fMoved = TRUE;
         }
         if (fMoved)
         {
            f->iWalk = (f->iWalk + 1) % 4;
            iStep = f->iWalk;
         }
         else if (!ARPG_InCombat())
         {
            f->x = tx;   // blocked by a wall on the way back
            f->y = ty;
         }
      }

      if (!ARPG_InCombat() && Dist(f->x, f->y, tx, ty) < 4)
      {
         f->fDetached = FALSE;
      }

      iFrames = gpGlobals->g.PlayerRoles.rgwWalkFrames[Role(i)];
      gpGlobals->rgParty[i].x = f->x - PAL_X(gpGlobals->viewport);
      gpGlobals->rgParty[i].y = f->y - PAL_Y(gpGlobals->viewport);
      gpGlobals->rgParty[i].wFrame = (iFrames == 4) ? f->wDirection * 4 + iStep :
         f->wDirection * 3 + ((iStep & 1) ? (iStep + 1) / 2 : 0);
   }
}

//
// ---- Scripted battles ----
// Bosses pick their moves with scripts written for the battle screen. They
// read and write g_Battle, so the enemies are copied there around each call.
//
BOOL
ARPG_InScriptBattle(
   VOID
)
{
   return g_lpScriptPack != NULL;
}

static VOID
RunEnemyScript(
   PACK      *pack,
   int        k,
   BOOL       fTurnStart
)
{
   MOB    *m = &pack->rgMob[k];
   WORD   *pw = fTurnStart ? &m->wTurnScript : &m->wReadyScript;
   WORD    rgwHealth[MAX_ENEMIES_IN_TEAM];
   int     i;

   if (*pw == 0)
   {
      return;
   }
   for (i = 0; i < MAX_ENEMIES_IN_TEAM; i++)
   {
      MOB *o = &pack->rgMob[i];
      memset(&g_Battle.rgEnemy[i], 0, sizeof(BATTLEENEMY));
      g_rgfSynced[i] = Alive(o);
      rgwHealth[i] = 0;
      if (g_rgfSynced[i])
      {
         g_Battle.rgEnemy[i].wObjectID = o->wObject;
         g_Battle.rgEnemy[i].e = o->e;
         rgwHealth[i] = (WORD)((o->iHP > 0xFFFF) ? 0xFFFF : o->iHP);
         g_Battle.rgEnemy[i].e.wHealth = rgwHealth[i];
      }
   }
   g_Battle.wMaxEnemyIndex = MAX_ENEMIES_IN_TEAM - 1;
   g_Battle.BattleResult = kBattleResultOnGoing;
   g_Battle.fIsBoss = pack->fBoss;
   g_Battle.fEnemyMoving = TRUE;
   g_Battle.iHidingTime = 0;
   g_Battle.wMovingPlayerIndex = (WORD)m->iTarget;

   *pw = PAL_RunTriggerScript(*pw, (WORD)k);

   for (i = 0; i < MAX_ENEMIES_IN_TEAM; i++)
   {
      MOB *o = &pack->rgMob[i];
      if (g_rgfSynced[i] && Alive(o))
      {
         o->e.wMagic = g_Battle.rgEnemy[i].e.wMagic;
         o->e.wMagicRate = g_Battle.rgEnemy[i].e.wMagicRate;
         o->iHP += (int)g_Battle.rgEnemy[i].e.wHealth - (int)rgwHealth[i];
         if (o->iHP <= 0)
         {
            o->iHP = 1;
         }
      }
   }
   if (g_Battle.BattleResult != kBattleResultOnGoing && g_iScriptResult == kBattleResultOnGoing)
   {
      g_iScriptResult = g_Battle.BattleResult;
   }
   ARPG_LOG("enemy %d %s script -> %04x magic=%d result=%d\n", k, fTurnStart ? "turn" : "ready", *pw,
      m->e.wMagic, g_iScriptResult);
   PAL_ClearKeyState();
}

BOOL
ARPG_EnemySummon(
   WORD       wEnemy,
   WORD       wObject,
   int        nCount
)
{
   PACK  *pack = g_lpScriptPack;
   int    i, nFree = 0, o = 1;

   if (pack == NULL || wEnemy >= MAX_ENEMIES_IN_TEAM)
   {
      return FALSE;
   }
   if (wObject == 0 || wObject == 0xFFFF)
   {
      wObject = pack->rgMob[wEnemy].wObject;
   }
   if (nCount <= 0)
   {
      nCount = 1;
   }
   for (i = 0; i < pack->nSlot; i++)
   {
      nFree += !pack->rgMob[i].fUsed;
   }
   if (nFree < nCount)
   {
      return FALSE;
   }
   for (i = 0; i < pack->nSlot && nCount > 0; i++)
   {
      if (!pack->rgMob[i].fUsed)
      {
         InitMob(pack, i, wObject, pack->rgMob[wEnemy].x, pack->rgMob[wEnemy].y, &o);
         pack->rgMob[i].iCooldown = 8;
         g_rgfSynced[i] = FALSE;
         nCount--;
      }
   }
   AUDIO_PlaySound(212);
   ARPG_LOG("enemy %d summons object %d\n", wEnemy, wObject);
   return TRUE;
}

VOID
ARPG_EnemyTransform(
   WORD       wEnemy,
   WORD       wObject
)
{
   MOB *m;

   if (g_lpScriptPack == NULL || wEnemy >= MAX_ENEMIES_IN_TEAM)
   {
      return;
   }
   m = &g_lpScriptPack->rgMob[wEnemy];
   m->wObject = wObject;
   m->e = gpGlobals->g.lprgEnemy[gpGlobals->g.rgObject[wObject].enemy.wEnemyID];
   m->lpSprite = EnemySprite(gpGlobals->g.rgObject[wObject].enemy.wEnemyID);
   m->iFrame = 0;
   m->state = kMobRecover;
   m->iTimer = 3;
   g_rgfSynced[wEnemy] = FALSE;
   AUDIO_PlaySound(47);
   ARPG_LOG("enemy %d becomes object %d\n", wEnemy, wObject);
}

VOID
ARPG_EnemyEscape(
   VOID
)
{
   AUDIO_PlaySound(45);
   g_iScriptResult = kBattleResultTerminated;
   ARPG_LOG("enemies escape\n");
}

//
// ---- Enemies ----
//
static VOID
MoveMob(
   PACK      *pack,
   MOB       *m,
   int        d
)
{
   int   sx = 0, sy = 0, dx = FighterX(m->iTarget) - m->x, dy = FighterY(m->iTarget) - m->y, j;

   if (d > ENEMY_REACH - 8)
   {
      sx = (abs(dx) < 6) ? dx : (dx > 0 ? 6 : -6);
      sy = (abs(dy) < 3) ? dy : (dy > 0 ? 3 : -3);
   }

   //
   // Keep the pack from standing on one spot
   //
   for (j = 0; j < MAX_ENEMIES_IN_TEAM; j++)
   {
      MOB *o = &pack->rgMob[j];
      if (o != m && Alive(o) && Dist(o->x, o->y, m->x, m->y) < 40)
      {
         sx += (m->x > o->x || (m->x == o->x && m > o)) ? 4 : -4;
         sy += (m->y > o->y || (m->y == o->y && m > o)) ? 2 : -2;
      }
   }

   if (sx != 0 && !PAL_CheckObstacle(PAL_XY(m->x + sx, m->y), FALSE, 0))
   {
      m->x += sx;
   }
   if (sy != 0 && !PAL_CheckObstacle(PAL_XY(m->x, m->y + sy), FALSE, 0))
   {
      m->y += sy;
   }
}

static VOID
UpdateMob(
   PACK      *pack,
   MOB       *m,
   int       *pnAttackers
)
{
   int i, d = 0x7FFFFFFF;

   if (m->state == kMobDying)
   {
      if (--m->iTimer <= 0)
      {
         m->fUsed = FALSE;
      }
      return;
   }

   if (m->state == kMobChase || !Standing(m->iTarget))
   {
      for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
      {
         int di = Dist(m->x, m->y, FighterX(i), FighterY(i)) - (i == m->iTarget ? 16 : 0);
         if (Standing(i) && di < d)
         {
            d = di;
            m->iTarget = i;
         }
      }
   }
   d = Dist(m->x, m->y, FighterX(m->iTarget), FighterY(m->iTarget));

   if (m->iCooldown > 0)
   {
      m->iCooldown--;
   }

   //
   // Idle animation; wIdleAnimSpeed is in 40 ms battle frames
   //
   if (++m->iAnim * 5 >= m->e.wIdleAnimSpeed * 2)
   {
      m->iAnim = 0;
      m->iFrame = (m->e.wIdleFrames > 0) ? (m->iFrame + 1) % m->e.wIdleFrames : 0;
   }

   if (m->iHurt > 0)
   {
      m->iHurt--;
      return;
   }

   switch (m->state)
   {
   case kMobChase:
      m->fFlip = (FighterX(m->iTarget) < m->x);
      if (d <= SPELL_RANGE / 2 && m->iCooldown == 0 && !m->fMelee)
      {
         if (pack->fScripted)
         {
            //
            // One turn of the original battle: its scripts choose the move
            //
            int k = (int)(m - pack->rgMob);
            if (m->fActed)
            {
               RunEnemyScript(pack, k, TRUE);
            }
            m->fActed = TRUE;
            if (g_iScriptResult == kBattleResultOnGoing && Alive(m))
            {
               RunEnemyScript(pack, k, FALSE);
            }
            if (g_iScriptResult != kBattleResultOnGoing || !Alive(m) || m->state != kMobChase)
            {
               return;
            }
         }
         //
         // Same odds as the original: a spell, or else a physical attack
         //
         if (m->e.wMagic != 0 && RandomLong(0, 9) < m->e.wMagicRate)
         {
            if (m->e.wMagic == 0xFFFF)
            {
               m->iCooldown = 12;   // this enemy skips its turn
               break;
            }
            if (IsEnemySpell(m->e.wMagic))
            {
               m->state = kMobCast;
               m->iWindup = m->iTimer = (m->e.wMagicFrames > 5) ? m->e.wMagicFrames : 5;
               AUDIO_PlaySound(m->e.wMagicSound);
               break;
            }
            ARPG_LOG("enemy magic %d has no map version, strikes instead\n", m->e.wMagic);
         }
         m->fMelee = TRUE;
      }
      if (d <= ENEMY_REACH && m->iCooldown == 0 && *pnAttackers < MAX_ATTACKERS)
      {
         m->state = kMobWindup;
         m->iWindup = m->iTimer = (m->e.wAttackFrames > 4) ? m->e.wAttackFrames : 4;
         (*pnAttackers)++;
         AUDIO_PlaySound(m->e.wAttackSound);
      }
      else
      {
         MoveMob(pack, m, d);
      }
      break;

   case kMobCast:
   case kMobWindup:
      if (--m->iTimer <= 0)
      {
         if (m->state == kMobCast)
         {
            LaunchAttack(m->e.wMagic, -1, m, NULL);
         }
         else if (d <= ENEMY_HIT_REACH)
         {
            MobHit(m);
         }
         else
         {
            ARPG_LOG("t=%u dodged by member %d\n", (unsigned)SDL_GetTicks(), m->iTarget);
         }
         m->state = kMobRecover;
         m->iTimer = 3;
         m->iCooldown = 10 + RandomLong(0, 6);
         if (pack->fScripted && (m->e.wDualMove >= 2 || (m->e.wDualMove != 0 && RandomLong(0, 1))))
         {
            m->iCooldown /= 2;   // these may act twice a turn
         }
         m->fMelee = FALSE;
      }
      break;

   case kMobRecover:
      if (--m->iTimer <= 0)
      {
         m->state = kMobChase;
      }
      break;

   default:
      break;
   }
}

static BOOL
AnyoneStanding(
   VOID
)
{
   int i;
   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      if (Standing(i))
      {
         return TRUE;
      }
   }
   return FALSE;
}

VOID
ARPG_Update(
   VOID
)
{
   int     i, j, nAttackers = 0;
   WORD    wEvent;
   BOOL    fWasInCombat = ARPG_InCombat();

   if (!ARPG_Enabled())
   {
      return;
   }

   for (i = 0; i < MAX_POPUPS; i++)
   {
      if (g_rgPopup[i].iTTL > 0)
      {
         g_rgPopup[i].iTTL--;
         g_rgPopup[i].y -= 2;
      }
   }

   //
   // Wake up monsters close to the player
   //
   for (wEvent = gpGlobals->g.rgScene[gpGlobals->wNumScene - 1].wEventObjectIndex + 1;
      wEvent <= gpGlobals->g.rgScene[gpGlobals->wNumScene].wEventObjectIndex; wEvent++)
   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[wEvent - 1];
      if (p->sState <= 0 || p->sVanishTime != 0 || ARPG_OwnsEvent(wEvent) || !ARPG_IsMob(wEvent) ||
         Dist(p->x, p->y, PartyX(), PartyY()) > AGGRO_RANGE)
      {
         continue;
      }
      for (i = 0; i < MAX_PACKS; i++)
      {
         if (!g_rgPack[i].fActive)
         {
            Spawn(&g_rgPack[i], wEvent);
            break;
         }
      }
   }

   if (!fWasInCombat && ARPG_InCombat())
   {
      //
      // PAL_StartBattle does the same: nobody enters a fight dead
      //
      for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
      {
         if (gpGlobals->g.PlayerRoles.rgwHP[Role(i)] == 0)
         {
            gpGlobals->g.PlayerRoles.rgwHP[Role(i)] = 1;
         }
      }
      PAL_UpdateEquipments();
   }

   UpdateFighters();
   UpdateEffects();

   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
      {
         nAttackers += (g_rgPack[i].rgMob[j].fUsed && g_rgPack[i].rgMob[j].state == kMobWindup);
      }
   }

   for (i = 0; i < MAX_PACKS; i++)
   {
      PACK *pack = &g_rgPack[i];
      BOOL  fLeft = FALSE, fNear = FALSE;

      if (!pack->fActive)
      {
         continue;
      }
      for (j = 0; j < MAX_ENEMIES_IN_TEAM && AnyoneStanding(); j++)
      {
         MOB *m = &pack->rgMob[j];
         if (m->fUsed)
         {
            UpdateMob(pack, m, &nAttackers);
            if (g_lpScriptPack != NULL && g_iScriptResult != kBattleResultOnGoing)
            {
               return;   // a script ended the battle
            }
            fLeft |= m->fUsed;
            fNear |= Dist(m->x, m->y, PartyX(), PartyY()) < LEASH_RANGE;
         }
      }

      if (!AnyoneStanding())
      {
         //
         // Defeated: run the original "battle lost" script
         //
         WORD wEventID = pack->wEvent, wScript = pack->wLostScript;
         ARPG_LOG("party defeated\n");
         PAL_MakeScene();   // show the final blow before the screen turns red
         VIDEO_UpdateScreen(NULL);
         if (g_lpScriptPack != NULL)
         {
            g_iScriptResult = kBattleResultLost;   // the script decides what losing means
            return;
         }
         ARPG_Reset();
         PAL_RunTriggerScript(wScript, wEventID);
         return;
      }
      if (!fLeft)
      {
         ForgetTargets(pack);
         FinishPack(pack);
      }
      else if (!fNear && !pack->fBoss)
      {
         ARPG_LOG("leash event=%d\n", pack->wEvent);
         ForgetTargets(pack);
         pack->fActive = FALSE;   // the monster goes back to its spot
         if (pack->fScripted)
         {
            g_iScriptResult = kBattleResultFleed;
         }
      }
   }

   if (fWasInCombat && !ARPG_InCombat())
   {
      //
      // The enemy got away with someone down: do not leave them unable to move
      //
      for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
      {
         if (!Standing(i))
         {
            gpGlobals->g.PlayerRoles.rgwHP[Role(i)] = 1;
         }
      }
   }
}

static VOID
ScriptBattleFrame(
   VOID
)
{
   ARPG_SmoothBegin();
   ARPG_Update();
   if (g_iScriptResult != kBattleResultOnGoing || !g_lpScriptPack->fActive)
   {
      return;
   }

   if (ARPG_PlayerBusy())
   {
      PAL_UpdatePartyGestures(FALSE);
   }
   else
   {
      PAL_UpdateParty();
   }
   ARPG_MoveAllies();

   PAL_MakeScene();
   if (!ARPG_SmoothReady())
   {
      VIDEO_UpdateScreen(NULL);
   }

   //
   // Same keys as on the map, without the system menu: no saving in a fight
   //
   if (g_InputState.dwKeyPress & kKeyUseItem)
   {
      PAL_GameUseItem();
   }
   else if (g_InputState.dwKeyPress & kKeyThrowItem)
   {
      PAL_GameEquipItem();
   }
   else if (g_InputState.dwKeyPress & kKeyForce)
   {
      ARPG_CastSpell();
   }
   else if (g_InputState.dwKeyPress & kKeyDefend)
   {
      ARPG_NextSpell();
   }
   else if (g_InputState.dwKeyPress & kKeyStatus)
   {
      PAL_PlayerStatus();
   }
   else if (g_InputState.dwKeyPress & (kKeySearch | kKeyAuto))
   {
      ARPG_PlayerAttack();
   }
}

INT
ARPG_ScriptBattle(
   WORD       wEnemyTeam,
   BOOL       fIsBoss,
   WORD       wEventObjectID
)
{
   static const int rgFront[4][2] = { {-64, 32}, {-64, -32}, {64, -32}, {64, 32} };   // S W N E
   static int   s_iOff = -1;   // PAL_ARPG_BOSS=0: scripted battles keep the battle screen
   PACK        *pack = NULL;
   DWORD        dwTime;
   int          i, x = PartyX(), y = PartyY();
   WORD         wHide = 0;
   INT          iResult;

   if (s_iOff < 0)
   {
      const char *p = getenv("PAL_ARPG_BOSS");
      s_iOff = (p != NULL && *p == '0');
   }
   if (s_iOff || !ARPG_Enabled() || gpGlobals->fAutoBattle || gpGlobals->fInBattle || g_lpScriptPack != NULL ||
      wEnemyTeam >= gpGlobals->g.nEnemyTeam)
   {
      return -1;
   }

   //
   // The enemies appear where the one who started the fight stands, or in
   // front of the party.
   //
   if (wEventObjectID > gpGlobals->g.rgScene[gpGlobals->wNumScene - 1].wEventObjectIndex &&
      wEventObjectID <= gpGlobals->g.rgScene[gpGlobals->wNumScene].wEventObjectIndex)
   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[wEventObjectID - 1];
      if (p->wSpriteNum != 0 && p->sState > 0 && p->sVanishTime == 0 && Dist(p->x, p->y, x, y) < LEASH_RANGE)
      {
         x = p->x;
         y = p->y;
         wHide = wEventObjectID;
      }
   }
   if (wHide == 0)
   {
      int fx = x + rgFront[gpGlobals->wPartyDirection & 3][0], fy = y + rgFront[gpGlobals->wPartyDirection & 3][1];
      if (!PAL_CheckObstacle(PAL_XY(fx, fy), FALSE, 0))
      {
         x = fx;
         y = fy;
      }
   }

   for (i = 0; i < MAX_PACKS; i++)
   {
      if (!g_rgPack[i].fActive)
      {
         pack = &g_rgPack[i];
         break;
      }
   }
   if (pack == NULL)
   {
      ARPG_Reset();
      pack = &g_rgPack[0];
   }
   SpawnTeam(pack, wEnemyTeam, x, y);
   if (!pack->fActive)
   {
      return -1;
   }
   pack->wEvent = wHide;
   pack->fScripted = TRUE;
   pack->fBoss = fIsBoss;
   g_lpScriptPack = pack;
   g_iScriptResult = kBattleResultOnGoing;
   ARPG_LOG("script battle t=%u team=%d boss=%d event=%d enemies hp=%d at %d,%d\n", (unsigned)SDL_GetTicks(), wEnemyTeam, fIsBoss,
      wEventObjectID, pack->rgMob[0].iHP, x, y);

   //
   // What PAL_StartBattle does before a fight
   //
   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      if (gpGlobals->g.PlayerRoles.rgwHP[Role(i)] == 0)
      {
         gpGlobals->g.PlayerRoles.rgwHP[Role(i)] = 1;
         gpGlobals->rgPlayerStatus[Role(i)][kStatusPuppet] = 0;
      }
   }
   for (i = 0; i < MAX_ENEMIES_IN_TEAM; i++)
   {
      if (pack->rgMob[i].fUsed && pack->rgMob[i].e.wHealth == 32760)
      {
         int w;
         for (w = 0; w < MAX_PLAYER_ROLES; w++)   // the last boss: everyone starts fresh
         {
            gpGlobals->g.PlayerRoles.rgwHP[w] = gpGlobals->g.PlayerRoles.rgwMaxHP[w];
            gpGlobals->g.PlayerRoles.rgwMP[w] = gpGlobals->g.PlayerRoles.rgwMaxMP[w];
         }
      }
   }
   PAL_UpdateEquipments();
   AUDIO_PlayMusic(gpGlobals->wNumBattleMusic, TRUE, 0);
   PAL_ClearKeyState();
   g_fSmooth = FALSE;
   PAL_MakeScene();
   VIDEO_UpdateScreen(NULL);

   //
   // First turn: opening words
   //
   for (i = 0; i < MAX_ENEMIES_IN_TEAM && g_iScriptResult == kBattleResultOnGoing; i++)
   {
      if (Alive(&pack->rgMob[i]))
      {
         RunEnemyScript(pack, i, TRUE);
      }
   }

   dwTime = SDL_GetTicks();
   while (g_iScriptResult == kBattleResultOnGoing && pack->fActive)
   {
      PAL_ClearKeyState();
      ARPG_SmoothWait(dwTime);
      dwTime = SDL_GetTicks() + FRAME_TIME;
#ifdef PAL_ARPG_TEST
      if (ARPG_TestFrame())
      {
         continue;
      }
#endif
      ARPG_AutoFrame();
      ScriptBattleFrame();
   }

   iResult = (g_iScriptResult == kBattleResultOnGoing) ? kBattleResultTerminated : g_iScriptResult;
   g_lpScriptPack = NULL;
   if (pack->fActive)
   {
      ForgetTargets(pack);
      pack->fActive = FALSE;
   }
   if (iResult == kBattleResultLost)
   {
      ARPG_Reset();
   }
   if (!ARPG_InCombat())
   {
      memset(g_rgFighter, 0, sizeof(g_rgFighter));
   }
   g_fSmooth = FALSE;

   //
   // What PAL_StartBattle does after a fight
   //
   PAL_ClearAllPlayerStatus();
   for (i = 0; i < MAX_PLAYER_ROLES; i++)
   {
      PAL_CurePoisonByLevel((WORD)i, 3);
      PAL_RemoveEquipmentEffect((WORD)i, kBodyPartExtra);
   }
   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      if (gpGlobals->g.PlayerRoles.rgwHP[Role(i)] == 0)
      {
         gpGlobals->g.PlayerRoles.rgwHP[Role(i)] = 1;   // or the story could not go on
      }
   }
   AUDIO_PlayMusic(gpGlobals->wNumMusic, TRUE, 1);
   PAL_ClearKeyState();
   PAL_MakeScene();
   VIDEO_UpdateScreen(NULL);
   ARPG_LOG("script battle t=%u team=%d result=%d\n", (unsigned)SDL_GetTicks(), wEnemyTeam, iResult);
   return iResult;
}

//
// ---- Smooth motion ----
// The game logic stays at 10 ticks per second (scripts depend on it). While
// waiting for the next tick, the scene is redrawn with everything placed
// between its previous and current position.
//
static int
Lerp(
   int        a,
   int        b
)
{
   if (abs(a - b) > 40)
   {
      return b;   // teleported
   }
   return a + (int)floorf((b - a) * g_flAlpha + 0.5f);
}

VOID
ARPG_SmoothBegin(
   VOID
)
{
   int i, j;

   static int s_iOff = -1;   // PAL_ARPG_SMOOTH=0 turns this off

   if (s_iOff < 0)
   {
      const char *p = getenv("PAL_ARPG_SMOOTH");
      s_iOff = (p != NULL && *p == '0');
   }
   g_fSmooth = FALSE;
   if (s_iOff || !ARPG_Enabled() || gpGlobals->fEnteringScene || gpGlobals->g.nEventObject > MAX_SMOOTH_EVENTS)
   {
      return;
   }
   g_prevViewport = gpGlobals->viewport;
   for (i = 0; i < MAX_PLAYABLE_PLAYER_ROLES; i++)
   {
      g_rgPrevParty[i][0] = gpGlobals->rgParty[i].x + PAL_X(gpGlobals->viewport);
      g_rgPrevParty[i][1] = gpGlobals->rgParty[i].y + PAL_Y(gpGlobals->viewport);
   }
   for (i = gpGlobals->g.rgScene[gpGlobals->wNumScene - 1].wEventObjectIndex;
      i < gpGlobals->g.rgScene[gpGlobals->wNumScene].wEventObjectIndex; i++)
   {
      g_rgPrevEvent[i][0] = gpGlobals->g.lprgEventObject[i].x;
      g_rgPrevEvent[i][1] = gpGlobals->g.lprgEventObject[i].y;
   }
   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; j < MAX_ENEMIES_IN_TEAM; j++)
      {
         g_rgPack[i].rgMob[j].px = g_rgPack[i].rgMob[j].x;
         g_rgPack[i].rgMob[j].py = g_rgPack[i].rgMob[j].y;
      }
   }
   g_fSmooth = TRUE;
}

VOID
ARPG_SmoothBreak(
   VOID
)
{
   g_fSmooth = FALSE;
}

BOOL
ARPG_SmoothReady(
   VOID
)
{
   return g_fSmooth && !gpGlobals->fNeedToFadeIn && !gpGlobals->fEnteringScene &&
      gpGlobals->wScreenWave == 0;
}

static VOID
DrawBetween(
   VOID
)
{
   static WORD  rgSaved[MAX_SMOOTH_EVENTS][2];
   PAL_POS      viewport = gpGlobals->viewport;
   PARTY        rgParty[MAX_PLAYABLE_PLAYER_ROLES];
   int          i, vx, vy;
   int          iFirst = gpGlobals->g.rgScene[gpGlobals->wNumScene - 1].wEventObjectIndex;
   int          iLast = gpGlobals->g.rgScene[gpGlobals->wNumScene].wEventObjectIndex;

   memcpy(rgParty, gpGlobals->rgParty, sizeof(rgParty));
   vx = Lerp(PAL_X(g_prevViewport), PAL_X(viewport));
   vy = Lerp(PAL_Y(g_prevViewport), PAL_Y(viewport));

   for (i = 0; i < MAX_PLAYABLE_PLAYER_ROLES; i++)
   {
      gpGlobals->rgParty[i].x = Lerp(g_rgPrevParty[i][0], rgParty[i].x + PAL_X(viewport)) - vx;
      gpGlobals->rgParty[i].y = Lerp(g_rgPrevParty[i][1], rgParty[i].y + PAL_Y(viewport)) - vy;
   }
   for (i = iFirst; i < iLast; i++)
   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[i];
      rgSaved[i][0] = p->x;
      rgSaved[i][1] = p->y;
      p->x = Lerp(g_rgPrevEvent[i][0], p->x);
      p->y = Lerp(g_rgPrevEvent[i][1], p->y);
   }
   gpGlobals->viewport = PAL_XY(vx, vy);

   PAL_MakeScene();
   VIDEO_UpdateScreen(NULL);
   g_nRedraw++;

   gpGlobals->viewport = viewport;
   memcpy(gpGlobals->rgParty, rgParty, sizeof(rgParty));
   for (i = iFirst; i < iLast; i++)
   {
      gpGlobals->g.lprgEventObject[i].x = rgSaved[i][0];
      gpGlobals->g.lprgEventObject[i].y = rgSaved[i][1];
   }
}

//
// Replaces PAL_DelayUntil in the main loop.
//
VOID
ARPG_SmoothWait(
   DWORD      dwTime
)
{
   if (!ARPG_SmoothReady())
   {
      PAL_DelayUntil(dwTime);
      return;
   }

   PAL_ProcessEvent();
   while (!SDL_TICKS_PASSED(SDL_GetTicks(), dwTime))
   {
      DWORD dwNext = SDL_GetTicks() + 16;
      g_flAlpha = 1.0f - (float)(int)(dwTime - SDL_GetTicks()) / FRAME_TIME;
      g_flAlpha = (g_flAlpha < 0) ? 0 : ((g_flAlpha > 1) ? 1 : g_flAlpha);
      DrawBetween();
      if (SDL_TICKS_PASSED(dwNext, dwTime))
      {
         dwNext = dwTime;
      }
      PAL_DelayUntil(dwNext);
   }
   g_flAlpha = 1.0f;
}

//
// ---- Drawing ----
//
LPCBITMAPRLE
ARPG_PartyFrame(
   int            iMember,
   LPCBITMAPRLE   lpDefault
)
{
   static const int rgSwing[SWING_TICKS + 1] = { 9, 9, 9, 8, 7 };
   LPCBITMAPRLE     lp;
   FIGHTER         *f;
   int              iFrame;

   if (iMember > gpGlobals->wMaxPartyMemberIndex)
   {
      return lpDefault;   // story followers do not fight
   }
   f = &g_rgFighter[iMember];
   if (ARPG_InCombat() && !Standing(iMember))
   {
      iFrame = 2;
   }
   else if (f->iSwing > 0)
   {
      iFrame = rgSwing[f->iSwing];
   }
   else if (f->iCast > 0)
   {
      iFrame = (f->iCast > CAST_FIRE_TICK) ? 5 : 6;
   }
   else if (f->iHurt == 2)
   {
      iFrame = 4;
   }
   else
   {
      return lpDefault;
   }
   lp = PAL_SpriteGetFrame(PlayerSprite(iMember), iFrame);
   if (lp == NULL)
   {
      return lpDefault;
   }
   return f->fFlip ? Flip(lp) : lp;
}

VOID
ARPG_AddSprites(
   VOID (*lpfnAdd)(LPCBITMAPRLE, int, int, int)
)
{
   int i, j;

   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
      {
         MOB            *m = &g_rgPack[i].rgMob[j];
         LPCBITMAPRLE    lp;
         int             iFrame = m->iFrame, x, y, n, iFirst;

         if (!m->fUsed || (m->state == kMobDying && (m->iTimer & 1)) || m->iHurt == 2)
         {
            continue;   // blink when hit or dying
         }
         if (m->state == kMobWindup || m->state == kMobCast)
         {
            n = (m->state == kMobCast) ? m->e.wMagicFrames : m->e.wAttackFrames;
            iFirst = m->e.wIdleFrames + ((m->state == kMobCast) ? 0 : m->e.wMagicFrames);
            iFrame = (n == 0) ? m->e.wIdleFrames - 1 :
               iFirst + (int)((m->iWindup - m->iTimer + g_flAlpha * 0.99f) * n / (m->iWindup + 1));
         }
         lp = PAL_SpriteGetFrame(m->lpSprite, iFrame);
         if (lp == NULL && (lp = PAL_SpriteGetFrame(m->lpSprite, 0)) == NULL)
         {
            continue;
         }
         if (m->fFlip)
         {
            lp = Flip(lp);
         }
         x = Lerp(m->px, m->x) - PAL_X(gpGlobals->viewport) - PAL_RLEGetWidth(lp) / 2;
         y = Lerp(m->py, m->y) - PAL_Y(gpGlobals->viewport) + 10;
         if (x >= 320 || x < -(int)PAL_RLEGetWidth(lp) || y - (int)PAL_RLEGetHeight(lp) >= 200 || y < 0)
         {
            continue;
         }
         lpfnAdd(lp, x, y, 2);
      }
   }
}

static VOID
DrawEffects(
   VOID
)
{
   int i;
   for (i = 0; i < MAX_EFFECTS; i++)
   {
      EFFECT        *fx = &g_rgEffect[i];
      LPCBITMAPRLE   lp;
      int            k, x, y;

      if (fx->iTotal <= 0)
      {
         continue;
      }
      k = (fx->iMs + (int)(g_flAlpha * FRAME_TIME)) / fx->iFrameMs;
      if (k >= fx->iTotal)
      {
         continue;
      }
      if (k >= fx->nFrame)
      {
         k = (k - fx->iFire) % (fx->nFrame - fx->iFire) + fx->iFire;
      }
      if ((lp = PAL_SpriteGetFrame(fx->lpSprite, k)) == NULL)
      {
         continue;
      }
      x = fx->x - (fx->fScreen ? 0 : PAL_X(gpGlobals->viewport));
      y = fx->y - (fx->fScreen ? 0 : PAL_Y(gpGlobals->viewport));
      PAL_RLEBlitToSurface(lp, gpScreen, PAL_XY(x - PAL_RLEGetWidth(lp) / 2, y - PAL_RLEGetHeight(lp)));
      ARPG_LightSpell(lp, x - PAL_RLEGetWidth(lp) / 2, y - PAL_RLEGetHeight(lp), y);
   }
}

//
// The leader's lantern, and the flash of each blade
//
static VOID
AddLights(
   VOID
)
{
   int i;

   ARPG_LightAdd(gpGlobals->rgParty[0].x, gpGlobals->rgParty[0].y, 135, 0.66f, 0.50f, 0.28f);
   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      if (g_rgFighter[i].iSwing > 0 && g_rgFighter[i].iSwing <= SWING_HIT_TICK + 1)
      {
         float f = (g_rgFighter[i].iSwing - g_flAlpha + 1) / (SWING_HIT_TICK + 1);
         ARPG_LightAdd(gpGlobals->rgParty[i].x, gpGlobals->rgParty[i].y, 90, 0.55f * f, 0.75f * f, 1.05f * f);
      }
   }
}

//
// The sign in the corner while the game plays by itself, and what is under it
//
#define TAG_W   64
#define TAG_H   20
#define TAG_X   (320 - TAG_W)
#define TAG_Y   2

static BYTE   g_rgTagOff[TAG_W * TAG_H], g_rgTagOn[TAG_W * TAG_H];
static BOOL   g_fTag, g_fTagKnown;

static VOID
TagCopy(
   LPBYTE     lp,
   BOOL       fToScreen
)
{
   int y;
   for (y = 0; y < TAG_H; y++)
   {
      LPBYTE p = (LPBYTE)gpScreen->pixels + (TAG_Y + y) * gpScreen->pitch + TAG_X;
      memcpy(fToScreen ? p : lp + y * TAG_W, fToScreen ? lp + y * TAG_W : p, TAG_W);
   }
}

static VOID
DrawTag(
   VOID
)
{
   LPCWSTR lpsz = L"\u81EA\u52D5 G";   // "auto" and the key that ends it
   TagCopy(g_rgTagOff, FALSE);
   PAL_DrawText(lpsz, PAL_XY(314 - PAL_TextWidth(lpsz), 4), MENUITEM_COLOR, TRUE, FALSE, FALSE);
   TagCopy(g_rgTagOn, FALSE);
   g_fTag = g_fTagKnown = TRUE;
}

VOID
ARPG_DrawOverlay(
   VOID
)
{
   int i, j;

   if (!ARPG_Enabled())
   {
      return;
   }
   DrawEffects();
   AddLights();
   ARPG_LightCapture();

   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
      {
         MOB *m = &g_rgPack[i].rgMob[j];
         if (Alive(m) && m->iMaxHP > 0)
         {
            int iFill = (m->iHP * 24 + m->iMaxHP - 1) / m->iMaxHP;
            PAL_RLEBlitToSurface(HealthBar(iFill), gpScreen,
               PAL_XY(Lerp(m->px, m->x) - PAL_X(gpGlobals->viewport) - 13,
                  Lerp(m->py, m->y) - PAL_Y(gpGlobals->viewport) + 14));
         }
      }
   }

   for (i = 0; i < MAX_POPUPS; i++)
   {
      if (g_rgPopup[i].iTTL > 0)
      {
         int x = g_rgPopup[i].x - PAL_X(gpGlobals->viewport) - 15;
         int y = g_rgPopup[i].y - PAL_Y(gpGlobals->viewport) - (int)(g_flAlpha * 2);
         if (x > 0 && x < 290 && y > 0 && y < 190)
         {
            PAL_DrawNumber(g_rgPopup[i].iValue, 5, PAL_XY(x, y), g_rgPopup[i].color, kNumAlignMid);
         }
      }
   }

   if (ARPG_InCombat())
   {
      for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
      {
         PAL_PlayerInfoBox(PAL_XY(4 + 77 * i, 165), Role(i), 0, TIMEMETER_COLOR_DEFAULT, FALSE);
      }
      if (SelectSpell(FALSE))
      {
         //
         // Selected spell: caster's name, spell, cost
         //
         WORD    wCost = MagicOf(g_wSpell)->wCostMP;
         BOOL    fEnough = gpGlobals->g.PlayerRoles.rgwMP[g_wSpellRole] >= wCost;
         int     w = PAL_TextWidth(PAL_GetWord(g_wSpell));
         PAL_DrawText(PAL_GetWord(g_wSpell), PAL_XY(292 - w, 146),
            fEnough ? MENUITEM_COLOR : MENUITEM_COLOR_INACTIVE, TRUE, FALSE, FALSE);
         PAL_DrawNumber(wCost, 3, PAL_XY(294, 151), fEnough ? kNumColorCyan : kNumColorYellow, kNumAlignRight);
         PAL_RLEBlitToSurface(HealthBar(24), gpScreen, PAL_XY(4 + 77 * g_iSpellMember + 24, 160));
      }
   }

   g_fTag = FALSE;
   if (ARPG_AutoActive())
   {
      DrawTag();
   }
}

//
// Called while waiting for input. A dialog keeps the last picture of the map on
// the screen, so the sign has to come and go without the map being drawn again.
//
VOID
ARPG_AutoSign(
   BOOL       fMayDraw
)
{
   BYTE       b[TAG_W * TAG_H];
   SDL_Rect   rect = { TAG_X, TAG_Y, TAG_W, TAG_H };

   if (ARPG_AutoActive())
   {
      if (!fMayDraw || g_fTag)
      {
         return;
      }
      DrawTag();
   }
   else
   {
      if (!g_fTagKnown)
      {
         return;
      }
      TagCopy(b, FALSE);
      if (memcmp(b, g_rgTagOn, sizeof(b)) != 0)
      {
         return;   // not there, or something else has been drawn over it
      }
      TagCopy(g_rgTagOff, TRUE);
      g_fTag = FALSE;
   }
   VIDEO_UpdateScreen(&rect);
}

//
// For a bot that looks after the others: 1 = the selected spell heals,
// 0 = it does not. -1 = nobody is below 60%, or no healing is known.
//
int
ARPG_WantHeal(
   VOID
)
{
   LPPLAYERROLES r = &gpGlobals->g.PlayerRoles;
   int i, j;
   BOOL fHurt = FALSE, fKnown = FALSE;
   for (i = 0; i <= gpGlobals->wMaxPartyMemberIndex; i++)
   {
      fHurt |= Standing(i) && r->rgwHP[Role(i)] * 10 < r->rgwMaxHP[Role(i)] * 6;
      for (j = 0; Standing(i) && j < MAX_PLAYER_MAGICS; j++)
      {
         fKnown |= r->rgwMagic[j][Role(i)] != 0 && IsHealSpell(r->rgwMagic[j][Role(i)]);
      }
   }
   return (!fHurt || !fKnown || !SelectSpell(FALSE)) ? -1 : IsHealSpell(g_wSpell);
}

//
// The enemy about to strike the leader, for a bot that steps out of the way.
//
BOOL
ARPG_Threat(
   int       *px,
   int       *py,
   int       *piTimer
)
{
   int i, j;
   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
      {
         MOB *m = &g_rgPack[i].rgMob[j];
         if (Alive(m) && m->state == kMobWindup && m->iTarget == 0 &&
            Dist(m->x, m->y, PartyX(), PartyY()) <= ENEMY_HIT_REACH + 16)
         {
            *px = m->x;
            *py = m->y;
            *piTimer = m->iTimer;
            return TRUE;
         }
      }
   }
   return FALSE;
}

#ifdef PAL_ARPG_TEST
//
// Headless bot. Environment variables:
//   PAL_TEST_EVENT  event object to walk to (its scene is loaded directly)
//   PAL_TEST_MS     quit after this many milliseconds
//   PAL_TEST_DUMP   directory for BMP frames (optional), 25 per second
//   PAL_TEST_DUMP60 set = 60 per second
//   PAL_TEST_IDLE   "1" = never attack (to test defeat)
//   PAL_TEST_PARTY  "roles:level", e.g. "012:12" = first three roles at level 12
//   PAL_TEST_CAST   "1" = cast every spell in turn, "h" = same, and start wounded,
//                   "o" = know every spell, 999 MP, and nobody strikes
//   PAL_TEST_FROM   "dx,dy" start offset from the event object
//
static int g_iTestFrame;

static BOOL
TestCastOnly(
   VOID
)
{
   const char *p = getenv("PAL_TEST_CAST");
   return p != NULL && *p == 'o';
}

BOOL ARPG_TestActive(VOID) { return getenv("PAL_TEST_EVENT") != NULL; }

static int
TestDir(
   int dx,
   int dy
)
{
   static int iStuck, lx, ly;
   int dir = (dx > 0) ? (dy > 0 ? kDirEast : kDirNorth) : (dy > 0 ? kDirSouth : kDirWest);
   iStuck = (lx == PartyX() && ly == PartyY()) ? iStuck + 1 : 0;
   lx = PartyX();
   ly = PartyY();
   return (iStuck > 2) ? RandomLong(0, 3) : dir;
}

//
// PAL_TEST_HORDE="team,team,...": enemies keep coming from all sides
//
static VOID
TestHorde(
   WORD       wEvent
)
{
   static int  iTick;
   const char *p = getenv("PAL_TEST_HORDE");
   int         rgTeam[16], nTeam = 0, i, j;

   if (p == NULL || ++iTick % 3 != 0)
   {
      return;
   }
   while (nTeam < 16 && p != NULL && *p != '\0')
   {
      rgTeam[nTeam++] = atoi(p);
      p = strchr(p, ',');
      p = (p != NULL) ? p + 1 : NULL;
   }
   for (i = 0; i < MAX_PACKS; i++)
   {
      if (!g_rgPack[i].fActive)
      {
         for (j = 0; j < 12; j++)
         {
            int x = PartyX() + RandomLong(-190, 190), y = PartyY() + RandomLong(-100, 100);
            if (Dist(x, y, PartyX(), PartyY()) > 170 && !PAL_CheckObstacle(PAL_XY(x, y), FALSE, 0))
            {
               SpawnTeam(&g_rgPack[i], (WORD)rgTeam[RandomLong(0, nTeam - 1)], x, y);
               g_rgPack[i].wEvent = wEvent;
               g_rgPack[i].wVanish = 0;
               g_rgPack[i].iExp = 0;
               memset(g_rgPack[i].rgwEndScript, 0, sizeof(g_rgPack[i].rgwEndScript));
               break;
            }
         }
         break;
      }
   }
}

//
// PAL_TEST_STAGE=<event>[:script in hex]: with the story bot, go straight to
// the scene of that event object and run its script, party from
// PAL_TEST_PARTY, start offset from PAL_TEST_FROM. For recording boss fights.
// Returns TRUE when the scene has to be loaded.
//
static BOOL
TestStage(
   VOID
)
{
   static int     iTick;
   const char    *p = getenv("PAL_TEST_STAGE"), *q;
   int            iEvent, i, j, n = 0, dx = 64, dy = 32, iLevel;
   LPEVENTOBJECT  e;

   if (p == NULL)
   {
      return FALSE;
   }
   iEvent = atoi(p);
   e = &gpGlobals->g.lprgEventObject[iEvent - 1];
   if (iTick >= 24)
   {
      TestHorde((WORD)iEvent);
      return FALSE;
   }
   if (++iTick == 1)
   {
      if ((q = getenv("PAL_TEST_FROM")) != NULL)
      {
         sscanf(q, "%d,%d", &dx, &dy);
      }
      for (i = 0; !(gpGlobals->g.rgScene[i].wEventObjectIndex < iEvent &&
         iEvent <= gpGlobals->g.rgScene[i + 1].wEventObjectIndex); i++);
      if ((q = getenv("PAL_TEST_PARTY")) != NULL)
      {
         iLevel = strchr(q, ':') ? atoi(strchr(q, ':') + 1) : 1;
         for (; *q >= '0' && *q <= '5'; q++, n++)
         {
            WORD w = *q - '0';
            gpGlobals->rgParty[n].wPlayerRole = w;
            while (gpGlobals->g.PlayerRoles.rgwLevel[w] < iLevel)
            {
               PAL_PlayerLevelUp(w, 1);
            }
            for (j = 0; w < 5 && j < gpGlobals->g.nLevelUpMagic; j++)
            {
               LEVELUPMAGIC m = gpGlobals->g.lprgLevelUpMagic[j].m[w];
               if (m.wMagic != 0 && m.wLevel <= iLevel)
               {
                  PAL_AddMagic(w, m.wMagic);
               }
            }
            gpGlobals->g.PlayerRoles.rgwHP[w] = gpGlobals->g.PlayerRoles.rgwMaxHP[w];
            gpGlobals->g.PlayerRoles.rgwMP[w] = gpGlobals->g.PlayerRoles.rgwMaxMP[w];
         }
         gpGlobals->wMaxPartyMemberIndex = n - 1;
         for (i = 0; i < 5; i++)   // the story may bring in the others
         {
            while (gpGlobals->g.PlayerRoles.rgwLevel[i] < iLevel)
            {
               PAL_PlayerLevelUp(i, 1);
            }
            gpGlobals->g.PlayerRoles.rgwHP[i] = gpGlobals->g.PlayerRoles.rgwMaxHP[i];
            gpGlobals->g.PlayerRoles.rgwMP[i] = gpGlobals->g.PlayerRoles.rgwMaxMP[i];
         }
      }
      for (i = 0; !(gpGlobals->g.rgScene[i].wEventObjectIndex < iEvent &&
         iEvent <= gpGlobals->g.rgScene[i + 1].wEventObjectIndex); i++);
      for (j = 0; j < MAX_PLAYABLE_PLAYER_ROLES; j++)
      {
         gpGlobals->rgTrail[j].x = e->x + dx;
         gpGlobals->rgTrail[j].y = e->y + dy;
      }
      gpGlobals->wNumScene = i + 1;
      gpGlobals->fEnteringScene = TRUE;
      gpGlobals->wLayer = 0;
      gpGlobals->fNeedToFadeIn = TRUE;
      gpGlobals->fNightPalette = FALSE;
      gpGlobals->viewport = PAL_XY(e->x + dx - PAL_X(gpGlobals->partyoffset),
         e->y + dy - PAL_Y(gpGlobals->partyoffset));
      gpGlobals->wPartyDirection = (dx > 0) ? (dy > 0 ? kDirWest : kDirSouth) : (dy > 0 ? kDirNorth : kDirEast);
      PAL_SetLoadFlags(kLoadScene | kLoadPlayerSprite);
      fprintf(stderr, "[stage] scene=%d event=%d at %d,%d state=%d\n", i + 1, iEvent, e->x, e->y, e->sState);
      return TRUE;
   }
   if (iTick == 24)
   {
      WORD wScript = strchr(p, ':') ? (WORD)strtol(strchr(p, ':') + 1, NULL, 16) : e->wTriggerScript;
      if (strstr(p, ":0") != NULL)
      {
         return FALSE;   // walking there sets it off
      }
      if (e->sState <= 0)
      {
         e->sState = 1;
      }
      fprintf(stderr, "[stage] t=%u script=%x\n", (unsigned)SDL_GetTicks(), wScript);
      PAL_RunTriggerScript(wScript, (WORD)iEvent);
      fprintf(stderr, "[stage] t=%u done\n", (unsigned)SDL_GetTicks());
   }
   return FALSE;
}

BOOL
ARPG_TestFrame(
   VOID
)
{
   int            iEvent, x, y, d, dx = 160, dy = 80, i;
   const char    *p = getenv("PAL_TEST_FROM");
   LPEVENTOBJECT  e;

   if (ARPG_StoryActive())
   {
      if (TestStage())
      {
         return TRUE;
      }
      ARPG_StoryFrame();
      return FALSE;
   }
   if (!ARPG_TestActive())
   {
      return FALSE;
   }
   iEvent = atoi(getenv("PAL_TEST_EVENT"));
   e = &gpGlobals->g.lprgEventObject[iEvent - 1];

   if (g_iTestFrame++ == 0)
   {
      for (i = 0; !(gpGlobals->g.rgScene[i].wEventObjectIndex < iEvent &&
         iEvent <= gpGlobals->g.rgScene[i + 1].wEventObjectIndex); i++);
      if (p != NULL)
      {
         sscanf(p, "%d,%d", &dx, &dy);
      }
      if ((p = getenv("PAL_TEST_PARTY")) != NULL)
      {
         int n = 0, iLevel = strchr(p, ':') ? atoi(strchr(p, ':') + 1) : 1, j;
         for (; *p >= '0' && *p <= '5'; p++, n++)
         {
            WORD w = *p - '0';
            gpGlobals->rgParty[n].wPlayerRole = w;
            while (gpGlobals->g.PlayerRoles.rgwLevel[w] < iLevel)
            {
               PAL_PlayerLevelUp(w, 1);
            }
            for (j = 0; w < 5 && j < gpGlobals->g.nLevelUpMagic; j++)
            {
               LEVELUPMAGIC m = gpGlobals->g.lprgLevelUpMagic[j].m[w];
               if (m.wMagic != 0 && (m.wLevel <= iLevel || TestCastOnly()))
               {
                  PAL_AddMagic(w, m.wMagic);
               }
            }
            gpGlobals->g.PlayerRoles.rgwHP[w] = gpGlobals->g.PlayerRoles.rgwMaxHP[w];
            gpGlobals->g.PlayerRoles.rgwMP[w] = gpGlobals->g.PlayerRoles.rgwMaxMP[w];
            if (TestCastOnly())
            {
               gpGlobals->g.PlayerRoles.rgwMP[w] = gpGlobals->g.PlayerRoles.rgwMaxMP[w] = 999;
            }
            if (getenv("PAL_TEST_CAST") != NULL && getenv("PAL_TEST_CAST")[0] == 'h')
            {
               gpGlobals->g.PlayerRoles.rgwHP[w] /= 2;
            }
         }
         gpGlobals->wMaxPartyMemberIndex = n - 1;
         for (i = 0; i < MAX_PLAYABLE_PLAYER_ROLES; i++)
         {
            gpGlobals->rgTrail[i].x = e->x + dx;
            gpGlobals->rgTrail[i].y = e->y + dy;
         }
         for (i = 0; !(gpGlobals->g.rgScene[i].wEventObjectIndex < iEvent &&
            iEvent <= gpGlobals->g.rgScene[i + 1].wEventObjectIndex); i++);
      }
      gpGlobals->wNumScene = i + 1;
      gpGlobals->fEnteringScene = TRUE;
      gpGlobals->wLayer = 0;
      gpGlobals->viewport = PAL_XY(e->x + dx - PAL_X(gpGlobals->partyoffset),
         e->y + dy - PAL_Y(gpGlobals->partyoffset));
      PAL_SetLoadFlags(kLoadScene | kLoadPlayerSprite);
      fprintf(stderr, "[test] scene=%d event=%d at %d,%d mob=%d\n", i + 1, iEvent, e->x, e->y, ARPG_IsMob(iEvent));
      return TRUE;
   }

   g_InputState.dir = kDirUnknown;
   if (ARPG_NearestEnemy(&x, &y, &d))
   {
      if (getenv("PAL_TEST_IDLE") != NULL)
      {
         return FALSE;
      }
      if (getenv("PAL_TEST_CAST") != NULL && d < SPELL_RANGE && !ARPG_PlayerBusy() && g_iTestFrame % 12 < 2)
      {
         g_InputState.dwKeyPress |= (g_iTestFrame % 12 == 0) ? kKeyDefend : kKeyForce;
      }
      else if (TestCastOnly() && d < SPELL_RANGE / 2)
      {
         return FALSE;
      }
      else if (d <= PLAYER_REACH - 8)
      {
         g_InputState.dwKeyPress |= kKeySearch;
      }
      else
      {
         g_InputState.dir = TestDir(x - PartyX(), y - PartyY());
      }
   }
   else if (e->sState > 0 && e->sVanishTime == 0)
   {
      g_InputState.dir = TestDir(e->x - PartyX(), e->y - PartyY());
   }
   return FALSE;
}

VOID
ARPG_TestPoll(
   VOID
)
{
   static DWORD dwNext;
   static BOOL  fLogged;
   static int   iLastFrame;
   static DWORD dwLastFrame;
   DWORD        t = SDL_GetTicks();
   const char  *p = getenv("PAL_TEST_MS");
   static const char *pKey;
   static BOOL  fKey;

   //
   // PAL_TEST_LIGHT_KEY=ms,ms,...: press L at these times, as a real key event
   //
   if (!fKey)
   {
      fKey = TRUE;
      pKey = getenv("PAL_TEST_LIGHT_KEY");
   }
   if (pKey != NULL && t >= (DWORD)atoi(pKey))
   {
      SDL_Event e;
      memset(&e, 0, sizeof(e));
      e.type = SDL_KEYDOWN;
#if SDL_VERSION_ATLEAST(3,0,0)
      e.key.key = SDLK_l;
#else
      e.key.keysym.sym = SDLK_l;
#endif
      SDL_PushEvent(&e);
      fprintf(stderr, "[light] key at %u\n", (unsigned)t);
      pKey = strchr(pKey, ',');
      pKey = pKey ? pKey + 1 : NULL;
   }

   if (ARPG_StoryActive())
   {
      ARPG_StoryPoll();
      return;
   }
   if (!ARPG_TestActive() || g_iTestFrame == 0)
   {
      return;
   }
   if (gpGlobals->fInBattle)
   {
      g_InputState.dir = kDirUnknown;   // let go of the arrow keys
   }
   if (gpGlobals->fInBattle && !fLogged)
   {
      fLogged = TRUE;
      fprintf(stderr, "[test] original battle screen, boss=%d\n", g_Battle.fIsBoss);
   }
   if (iLastFrame != g_iTestFrame)
   {
      iLastFrame = g_iTestFrame;
      dwLastFrame = t;
   }
   if ((gpGlobals->fInBattle || t - dwLastFrame > 1000) && t > dwNext) // battle or dialog
   {
      dwNext = t + 200;
      g_InputState.dwKeyPress |= kKeySearch;
   }
   if (p != NULL && t > (DWORD)atoi(p))
   {
      WORD w = gpGlobals->rgParty[0].wPlayerRole;
      fprintf(stderr, "[test] end hp=%d level=%d exp=%d cash=%d scene=%d ticks=%d redraws=%d\n",
         gpGlobals->g.PlayerRoles.rgwHP[w], gpGlobals->g.PlayerRoles.rgwLevel[w],
         gpGlobals->Exp.rgPrimaryExp[w].wExp, (int)gpGlobals->dwCash, gpGlobals->wNumScene, g_iTestFrame, g_nRedraw);
      fflush(stderr);
      _exit(0);
   }
}

VOID
ARPG_TestDump(
   VOID
)
{
   static DWORD  dwLast;
   DWORD         t = SDL_GetTicks();
   const char   *p = getenv("PAL_TEST_DUMP");
   char          sz[512];

   if (p == NULL || (g_iTestFrame == 0 && !ARPG_StoryActive()) || t - dwLast < (getenv("PAL_TEST_DUMP60") ? 12 : 40))
   {
      return;
   }
   dwLast = t;
   snprintf(sz, sizeof(sz), "%s/%07u.bmp", p, (unsigned)t);
   if (ARPG_LightEnabled())
   {
      static Uint64 ull;
      static int    n;
      Uint64        q = SDL_GetPerformanceCounter();
      ARPG_LightScreen(gpScreen);
      ull += SDL_GetPerformanceCounter() - q;
      if (++n % 500 == 0)
      {
         fprintf(stderr, "[light] %.2f ms per frame\n", ull * 1000.0 / SDL_GetPerformanceFrequency() / n);
      }
   }
   SDL_SaveBMP(ARPG_LightScreen(gpScreen), sz);
   if ((p = getenv("PAL_TEST_DUMP_REAL")) != NULL)   // what the window was last given
   {
      extern SDL_Surface *gpScreenReal;
      snprintf(sz, sizeof(sz), "%s/%07u.bmp", p, (unsigned)t);
      SDL_SaveBMP(gpScreenReal, sz);
   }
   if ((p = getenv("PAL_TEST_DUMP_OFF")) != NULL)   // the same frame without the lights
   {
      snprintf(sz, sizeof(sz), "%s/%07u.bmp", p, (unsigned)t);
      SDL_SaveBMP(gpScreen, sz);
   }
}
#endif
