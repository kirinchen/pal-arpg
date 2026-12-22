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

#define MAX_PACKS          4
#define MAX_POPUPS         24
#define MAX_FLIPPED        512

// All distances are |dx| + 2 * |dy|, the same isometric metric play.c uses.
#define AGGRO_RANGE        150
#define LEASH_RANGE        420
#define ENEMY_REACH        48
#define ENEMY_HIT_REACH    64
#define PLAYER_REACH       84

#define SWING_TICKS        4
#define SWING_HIT_TICK     2     // ticks left when the blow lands
#define MAX_ATTACKERS      2     // enemies allowed to wind up at the same time

typedef enum { kMobChase, kMobWindup, kMobRecover, kMobDying } MOBSTATE;

typedef struct tagMOB
{
   BOOL       fUsed;
   ENEMY      e;
   LPSPRITE   lpSprite;
   int        iHP, iMaxHP;
   int        x, y;
   MOBSTATE   state;
   int        iTimer;       // ticks left in the current state
   int        iWindup;      // total windup ticks
   int        iCooldown;    // ticks until it may attack again
   int        iHurt;        // ticks of hit stun left
   int        iFrame, iAnim;
   BOOL       fFlip;
} MOB;

typedef struct tagPACK
{
   BOOL       fActive;
   WORD       wEvent;
   WORD       wVanish;
   WORD       wLostScript;
   int        iExp, iCash;
   WORD       rgwEndScript[MAX_ENEMIES_IN_TEAM];   // item drops
   MOB        rgMob[MAX_ENEMIES_IN_TEAM];
} PACK;

typedef struct tagPOPUP
{
   int        iTTL, x, y, iValue;
   NUMCOLOR   color;
} POPUP;

static PACK     g_rgPack[MAX_PACKS];
static POPUP    g_rgPopup[MAX_POPUPS];
static int      g_iSwing;
static BOOL     g_fSwingFlip;
static LPSPRITE g_rgEnemySprite[1024];
static LPSPRITE g_rgPlayerSprite[256];
static struct { LPCBITMAPRLE lpSrc; LPBYTE lpDst; } g_rgFlipped[MAX_FLIPPED];
static int      g_nFlipped;

static int PartyX(VOID) { return PAL_X(gpGlobals->viewport) + PAL_X(gpGlobals->partyoffset); }
static int PartyY(VOID) { return PAL_Y(gpGlobals->viewport) + PAL_Y(gpGlobals->partyoffset); }
static int Dist(int x1, int y1, int x2, int y2) { return abs(x1 - x2) + abs(y1 - y2) * 2; }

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
   g_iSwing = 0;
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
   VOID
)
{
   WORD s = PAL_GetPlayerBattleSprite(gpGlobals->rgParty[0].wPlayerRole);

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
   return g_iSwing > 0;
}

static BOOL
Alive(
   const MOB *m
)
{
   return m->fUsed && m->state != kMobDying;
}

static MOB *
Nearest(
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
         if (Alive(m) && (d = Dist(m->x, m->y, PartyX(), PartyY())) < bd)
         {
            bd = d;
            best = m;
         }
      }
   }
   *pDist = bd;
   return best;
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

static VOID
Spawn(
   PACK      *pack,
   WORD       wEvent
)
{
   static const int rgOffset[][2] = {
      {0, 0}, {-32, 16}, {32, -16}, {-32, -16}, {32, 16}, {0, 32}, {0, -32}, {-64, 0}, {64, 0}
   };
   LPEVENTOBJECT   p = &gpGlobals->g.lprgEventObject[wEvent - 1];
   LPSCRIPTENTRY   s;
   int             i, n = 0, o = 0;

   memset(pack, 0, sizeof(*pack));
   s = MobScript(wEvent, &pack->wVanish);
   pack->wEvent = wEvent;
   pack->wLostScript = s->rgwOperand[1];

   for (i = 0; i < MAX_ENEMIES_IN_TEAM; i++)
   {
      WORD   w = gpGlobals->g.lprgEnemyTeam[s->rgwOperand[0]].rgwEnemy[i];
      MOB   *m = &pack->rgMob[n];

      if (w == 0 || w == 0xFFFF)
      {
         continue;
      }
      m->e = gpGlobals->g.lprgEnemy[gpGlobals->g.rgObject[w].enemy.wEnemyID];
      m->lpSprite = EnemySprite(gpGlobals->g.rgObject[w].enemy.wEnemyID);
      m->iHP = m->iMaxHP = m->e.wHealth;
      pack->rgwEndScript[n] = gpGlobals->g.rgObject[w].enemy.wScriptOnBattleEnd;
      m->x = p->x;
      m->y = p->y;
      for (; o < (int)(sizeof(rgOffset) / sizeof(rgOffset[0])); o++)
      {
         int x = p->x + rgOffset[o][0], y = p->y + rgOffset[o][1];
         if (o == 0 || !PAL_CheckObstacle(PAL_XY(x, y), FALSE, 0))
         {
            m->x = x;
            m->y = y;
            o++;
            break;
         }
      }
      m->state = kMobChase;
      m->iCooldown = 4 + n * 3;
      m->fUsed = TRUE;
      n++;
   }

   pack->fActive = (n > 0);
   ARPG_LOG("spawn event=%d enemies=%d hp=%d at %d,%d\n", wEvent, n, pack->rgMob[0].iHP, p->x, p->y);
}

//
// Give the rewards of a cleared pack, then do what the original script does.
//
static VOID
FinishPack(
   PACK      *pack
)
{
   LPEVENTOBJECT   p = &gpGlobals->g.lprgEventObject[pack->wEvent - 1];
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

      //
      // The original recovers half of what is missing after each battle.
      //
      gpGlobals->g.PlayerRoles.rgwHP[w] +=
         (gpGlobals->g.PlayerRoles.rgwMaxHP[w] - gpGlobals->g.PlayerRoles.rgwHP[w]) / 2;
      gpGlobals->g.PlayerRoles.rgwMP[w] +=
         (gpGlobals->g.PlayerRoles.rgwMaxMP[w] - gpGlobals->g.PlayerRoles.rgwMP[w]) / 2;
   }

   p->sState *= -1;
   p->sVanishTime = pack->wVanish;
   ARPG_LOG("clear event=%d exp=%d cash=%d player_hp=%d\n", pack->wEvent, pack->iExp, pack->iCash,
      gpGlobals->g.PlayerRoles.rgwHP[gpGlobals->rgParty[0].wPlayerRole]);
   pack->fActive = FALSE;
}

static VOID
HitMob(
   PACK      *pack,
   MOB       *m
)
{
   WORD    w = gpGlobals->rgParty[0].wPlayerRole;
   WORD    def = m->e.wDefense + (m->e.wLevel + 6) * 4;
   int     iDamage, dx, x;
   BOOL    fCritical = FALSE;

   //
   // Same numbers as kBattleActionAttack in fight.c
   //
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
   if (iDamage <= 0)
   {
      iDamage = 1;
   }

   m->iHP -= iDamage;
   m->iHurt = 2;
   if (m->state == kMobWindup && fCritical)
   {
      m->state = kMobRecover;   // critical hits interrupt
      m->iTimer = 3;
   }
   dx = (m->x >= PartyX()) ? 8 : -8;
   x = m->x + dx;
   if (!PAL_CheckObstacle(PAL_XY(x, m->y), FALSE, 0))
   {
      m->x = x;
   }
   AddPopup(m->x, m->y - 44, iDamage, fCritical ? kNumColorYellow : kNumColorBlue);
   ARPG_LOG("player hits %d%s, enemy hp=%d\n", iDamage, fCritical ? " crit" : "", m->iHP);

   if (m->iHP <= 0)
   {
      m->state = kMobDying;
      m->iTimer = 5;
      pack->iExp += m->e.wExp;
      pack->iCash += m->e.wCash;
      AUDIO_PlaySound(m->e.wDeathSound);
   }
}

static VOID
HitPlayer(
   MOB       *m
)
{
   WORD    w = gpGlobals->rgParty[0].wPlayerRole;
   int     str = (SHORT)m->e.wAttackStrength + (m->e.wLevel + 6) * 6;
   int     iDamage;

   //
   // Same numbers as the physical attack in PAL_BattleEnemyPerformAction
   //
   if (RandomLong(0, 16) >= 10)
   {
      AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwCoverSound[w]);
      ARPG_LOG("player blocks\n");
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
   if (iDamage <= 0)
   {
      iDamage = 1;
   }
   if (iDamage > gpGlobals->g.PlayerRoles.rgwHP[w])
   {
      iDamage = gpGlobals->g.PlayerRoles.rgwHP[w];
   }
   gpGlobals->g.PlayerRoles.rgwHP[w] -= iDamage;
   AUDIO_PlaySound(m->e.wCallSound);
   AddPopup(PartyX(), PartyY() - 50, iDamage, kNumColorCyan);
   ARPG_LOG("enemy hits %d, player hp=%d\n", iDamage, gpGlobals->g.PlayerRoles.rgwHP[w]);
}

VOID
ARPG_PlayerAttack(
   VOID
)
{
   WORD    w = gpGlobals->rgParty[0].wPlayerRole;
   int     d;
   MOB    *m;

   if (g_iSwing > 0)
   {
      return;
   }
   m = Nearest(&d);
   if (m != NULL && d <= PLAYER_REACH * 2)
   {
      int dx = m->x - PartyX(), dy = m->y - PartyY();
      gpGlobals->wPartyDirection = (dx > 0) ? (dy > 0 ? kDirEast : kDirNorth) : (dy > 0 ? kDirSouth : kDirWest);
   }
   g_fSwingFlip = (gpGlobals->wPartyDirection == kDirNorth || gpGlobals->wPartyDirection == kDirEast);
   g_iSwing = SWING_TICKS;
   AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwAttackSound[w]);
}

static VOID
UpdateSwing(
   VOID
)
{
   int     i, j, d;
   BOOL    fAll = PAL_PlayerCanAttackAll(gpGlobals->rgParty[0].wPlayerRole);
   MOB    *near;

   if (g_iSwing == 0 || --g_iSwing != SWING_HIT_TICK)
   {
      return;
   }

   AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwWeaponSound[gpGlobals->rgParty[0].wPlayerRole]);
   near = Nearest(&d);
   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
      {
         MOB *m = &g_rgPack[i].rgMob[j];
         if (Alive(m) && (m == near || fAll) &&
            Dist(m->x, m->y, PartyX(), PartyY()) <= PLAYER_REACH)
         {
            HitMob(&g_rgPack[i], m);
         }
      }
   }
}

static VOID
MoveMob(
   PACK      *pack,
   MOB       *m,
   int        d
)
{
   int   sx = 0, sy = 0, dx = PartyX() - m->x, dy = PartyY() - m->y, j;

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
   int d = Dist(m->x, m->y, PartyX(), PartyY());

   if (m->state == kMobDying)
   {
      if (--m->iTimer <= 0)
      {
         m->fUsed = FALSE;
      }
      return;
   }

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
      m->fFlip = (PartyX() < m->x);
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

   case kMobWindup:
      if (--m->iTimer <= 0)
      {
         if (d <= ENEMY_HIT_REACH)
         {
            HitPlayer(m);
         }
         m->state = kMobRecover;
         m->iTimer = 3;
         m->iCooldown = 10 + RandomLong(0, 6);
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

VOID
ARPG_Update(
   VOID
)
{
   int     i, j, nAttackers = 0;
   WORD    w = gpGlobals->rgParty[0].wPlayerRole, wEvent;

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

   UpdateSwing();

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
      for (j = 0; j < MAX_ENEMIES_IN_TEAM; j++)
      {
         MOB *m = &pack->rgMob[j];
         if (m->fUsed)
         {
            UpdateMob(pack, m, &nAttackers);
            fLeft |= m->fUsed;
            fNear |= Dist(m->x, m->y, PartyX(), PartyY()) < LEASH_RANGE;
         }
      }

      if (gpGlobals->g.PlayerRoles.rgwHP[w] == 0)
      {
         //
         // Defeated: run the original "battle lost" script
         //
         WORD wEventID = pack->wEvent, wScript = pack->wLostScript;
         ARPG_LOG("player defeated\n");
         AUDIO_PlaySound(gpGlobals->g.PlayerRoles.rgwDeathSound[w]);
         PAL_MakeScene();   // show the final blow before the screen turns red
         VIDEO_UpdateScreen(NULL);
         ARPG_Reset();
         PAL_RunTriggerScript(wScript, wEventID);
         return;
      }
      if (!fLeft)
      {
         FinishPack(pack);
      }
      else if (!fNear)
      {
         ARPG_LOG("leash event=%d\n", pack->wEvent);
         pack->fActive = FALSE;   // the monster goes back to its spot
      }
   }
}

LPCBITMAPRLE
ARPG_PlayerFrame(
   LPCBITMAPRLE   lpDefault
)
{
   static const int rgFrame[SWING_TICKS + 1] = { 9, 9, 9, 8, 7 };
   LPCBITMAPRLE     lp;

   if (g_iSwing <= 0)
   {
      return lpDefault;
   }
   lp = PAL_SpriteGetFrame(PlayerSprite(), rgFrame[g_iSwing]);
   if (lp == NULL)
   {
      return lpDefault;
   }
   return g_fSwingFlip ? Flip(lp) : lp;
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
         int             iFrame = m->iFrame, x, y;

         if (!m->fUsed || (m->state == kMobDying && (m->iTimer & 1)) || m->iHurt == 2)
         {
            continue;   // blink when hit or dying
         }
         if (m->state == kMobWindup)
         {
            iFrame = (m->e.wAttackFrames == 0) ? m->e.wIdleFrames - 1 :
               m->e.wIdleFrames + m->e.wMagicFrames +
               (m->iWindup - m->iTimer) * m->e.wAttackFrames / m->iWindup;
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
         x = m->x - PAL_X(gpGlobals->viewport) - PAL_RLEGetWidth(lp) / 2;
         y = m->y - PAL_Y(gpGlobals->viewport) + 10;
         if (x >= 320 || x < -(int)PAL_RLEGetWidth(lp) || y - (int)PAL_RLEGetHeight(lp) >= 200 || y < 0)
         {
            continue;
         }
         lpfnAdd(lp, x, y, 2);
      }
   }
}

VOID
ARPG_DrawOverlay(
   VOID
)
{
   int i, j;

   for (i = 0; i < MAX_PACKS; i++)
   {
      for (j = 0; g_rgPack[i].fActive && j < MAX_ENEMIES_IN_TEAM; j++)
      {
         MOB *m = &g_rgPack[i].rgMob[j];
         if (Alive(m) && m->iMaxHP > 0)
         {
            int iFill = (m->iHP * 24 + m->iMaxHP - 1) / m->iMaxHP;
            PAL_RLEBlitToSurface(HealthBar(iFill), gpScreen,
               PAL_XY(m->x - PAL_X(gpGlobals->viewport) - 13, m->y - PAL_Y(gpGlobals->viewport) + 14));
         }
      }
   }

   for (i = 0; i < MAX_POPUPS; i++)
   {
      if (g_rgPopup[i].iTTL > 0)
      {
         int x = g_rgPopup[i].x - PAL_X(gpGlobals->viewport) - 15;
         int y = g_rgPopup[i].y - PAL_Y(gpGlobals->viewport);
         if (x > 0 && x < 290 && y > 0 && y < 190)
         {
            PAL_DrawNumber(g_rgPopup[i].iValue, 5, PAL_XY(x, y), g_rgPopup[i].color, kNumAlignMid);
         }
      }
   }

   if (ARPG_InCombat())
   {
      WORD w = gpGlobals->rgParty[0].wPlayerRole;
      int  iMax = gpGlobals->g.PlayerRoles.rgwMaxHP[w], iHP = gpGlobals->g.PlayerRoles.rgwHP[w];
      PAL_DrawNumber(iHP, 4, PAL_XY(6, 184), kNumColorYellow, kNumAlignRight);
      PAL_RLEBlitToSurface(PAL_SpriteGetFrame(gpSpriteUI, SPRITENUM_SLASH), gpScreen, PAL_XY(31, 186));
      PAL_DrawNumber(iMax, 4, PAL_XY(34, 187), kNumColorBlue, kNumAlignRight);
      PAL_RLEBlitToSurface(HealthBar(iMax > 0 ? iHP * 24 / iMax : 0), gpScreen, PAL_XY(8, 179));
   }
}

#ifdef PAL_ARPG_TEST
//
// Headless bot. Environment variables:
//   PAL_TEST_EVENT  event object to walk to (its scene is loaded directly)
//   PAL_TEST_MS     quit after this many milliseconds
//   PAL_TEST_DUMP   directory for BMP frames (optional)
//   PAL_TEST_IDLE   "1" = never attack (to test defeat)
//   PAL_TEST_FROM   "dx,dy" start offset from the event object
//
static int g_iTestFrame;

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

BOOL
ARPG_TestFrame(
   VOID
)
{
   int            iEvent, x, y, d, dx = 160, dy = 80, i;
   const char    *p = getenv("PAL_TEST_FROM");
   LPEVENTOBJECT  e;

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
      gpGlobals->wNumScene = i + 1;
      gpGlobals->fEnteringScene = TRUE;
      gpGlobals->wLayer = 0;
      gpGlobals->viewport = PAL_XY(e->x + dx - PAL_X(gpGlobals->partyoffset),
         e->y + dy - PAL_Y(gpGlobals->partyoffset));
      PAL_SetLoadFlags(kLoadScene);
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
      if (d <= PLAYER_REACH - 8)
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

   if (!ARPG_TestActive() || g_iTestFrame == 0)
   {
      return;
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
      fprintf(stderr, "[test] end hp=%d level=%d exp=%d cash=%d scene=%d frames=%d\n",
         gpGlobals->g.PlayerRoles.rgwHP[w], gpGlobals->g.PlayerRoles.rgwLevel[w],
         gpGlobals->Exp.rgPrimaryExp[w].wExp, (int)gpGlobals->dwCash, gpGlobals->wNumScene, g_iTestFrame);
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

   if (p == NULL || g_iTestFrame == 0 || t - dwLast < 40)
   {
      return;
   }
   dwLast = t;
   snprintf(sz, sizeof(sz), "%s/%07u.bmp", p, (unsigned)t);
   SDL_SaveBMP(gpScreen, sz);
}
#endif
