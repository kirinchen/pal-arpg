/* -*- mode: c; tab-width: 4; c-basic-offset: 4; c-file-style: "linux" -*- */
//
// Plays the game by itself: walks to things, talks, picks up, goes through doors
// and fights. G turns it on and off; any other input takes over at once. It never
// opens a menu or a shop, saves, or goes on after a defeat.
//
// This file is part of SDLPAL and distributed under the GNU GPL version 3
// or later; see LICENSE.
//
// In PAL_ARPG_TEST builds it can also run unattended, from the start of the game:
//   PAL_TEST_STORY   "1" = play; "god" = play with full HP and high attack,
//                    to check the story scripts rather than the balance
//   PAL_TEST_LOAD    start from this save slot instead of a new game
//   PAL_TEST_SAVE    save here (slot 1) every so many ticks
//   PAL_TEST_DODGE   "1" = step away from an enemy that is winding up a blow;
//                    "2" = also heal whoever is below 60%
//   PAL_TEST_DIALOG  milliseconds before a dialog page is confirmed (1200)
//
#include "main.h"
#include "arpg.h"

#define GW         128
#define GH         256
#define MAX_EV     8192

static short  s_rgDist[GW * GH];
static short  s_rgFrom[GW * GH];      // direction of the last step, 4 = pushed
static int    s_rgParent[GW * GH];
static BYTE   s_rgZone[GW * GH];      // 1 = touch event tried, 2 = door, 3 = stairs or ride
static WORD   s_rgTries[MAX_EV], s_rgTotal[MAX_EV], s_rgScript[MAX_EV];
static WORD   s_rgVisit[512];
static WORD   s_rgUsed[MAX_EV];   // times an item was used on an event
static BOOL   s_fWait;
static BOOL   s_fRides;     // plan with lily pads; they move, so a plan can be wrong
static int    s_iItemNth;
static int    s_iItem;       // quest item to use on the target
static int    s_iLast, s_iTarget, s_iAge, s_iScene, s_iTick;
#ifdef PAL_ARPG_TEST
static int    s_nScene, s_nBattle;
#endif

static BOOL   s_fAuto;

#ifdef PAL_ARPG_TEST
BOOL
ARPG_StoryActive(
   VOID
)
{
   return getenv("PAL_TEST_STORY") != NULL;
}

static BOOL
God(
   VOID
)
{
   return ARPG_StoryActive() && !strcmp(getenv("PAL_TEST_STORY"), "god");
}

// "hp": nobody dies, but hits are as weak as they really are
static BOOL
Tank(
   VOID
)
{
   return ARPG_StoryActive() && !strcmp(getenv("PAL_TEST_STORY"), "hp");
}
#endif

BOOL
ARPG_AutoActive(
   VOID
)
{
#ifdef PAL_ARPG_TEST
   if (ARPG_StoryActive())
   {
      return TRUE;
   }
#endif
   return s_fAuto;
}

VOID
ARPG_AutoStop(
   VOID
)
{
   if (s_fAuto)
   {
      s_fAuto = FALSE;
      g_InputState.dir = kDirUnknown;   // whatever it was about to do
      g_InputState.dwKeyPress = 0;
   }
}

VOID
ARPG_AutoToggle(
   VOID
)
{
   if (s_fAuto)
   {
      ARPG_AutoStop();
   }
   else if (ARPG_Enabled() && gpGlobals->fInMainGame)
   {
      s_fAuto = TRUE;
      s_iTarget = 0;
      s_fWait = FALSE;
   }
}

//
// Another game was started or loaded: what was tried there means nothing here
//
VOID
ARPG_AutoReset(
   VOID
)
{
   ARPG_AutoStop();
   memset(s_rgTries, 0, sizeof(s_rgTries));
   memset(s_rgTotal, 0, sizeof(s_rgTotal));
   memset(s_rgScript, 0, sizeof(s_rgScript));
   memset(s_rgVisit, 0, sizeof(s_rgVisit));
   memset(s_rgUsed, 0, sizeof(s_rgUsed));
   s_iTarget = s_iLast = s_iItem = s_iItemNth = s_iAge = s_iScene = 0;
   s_fWait = FALSE;
}

//
// A dialog or picture has been waiting for a key since dwSince: go on?
//
BOOL
ARPG_AutoConfirm(
   DWORD      dwSince
)
{
   DWORD dwWait = 900;
#ifdef PAL_ARPG_TEST
   if (getenv("PAL_TEST_DIALOG") != NULL)
   {
      dwWait = atoi(getenv("PAL_TEST_DIALOG"));
   }
#endif
   ARPG_AutoSign(TRUE);
   return ARPG_AutoActive() && SDL_GetTicks() - dwSince > dwWait;
}

//
// Called whenever input is polled: a few story fights use the original battle screen
//
VOID
ARPG_AutoPoll(
   VOID
)
{
   static DWORD dwLast;
   ARPG_AutoSign(FALSE);
   if (s_fAuto && gpGlobals->fInBattle)
   {
      g_InputState.dir = kDirUnknown;   // or the menu moves to spells
      if (SDL_GetTicks() - dwLast > 250)
      {
         dwLast = SDL_GetTicks();
         g_InputState.dwKeyPress |= kKeySearch;
      }
   }
}

// 0 = stand and fight, 1 = step out of the way of a blow, 2 = and heal
static int
Care(
   VOID
)
{
#ifdef PAL_ARPG_TEST
   if (ARPG_StoryActive())
   {
      return getenv("PAL_TEST_DODGE") ? atoi(getenv("PAL_TEST_DODGE")) : 0;
   }
#endif
   return 2;
}

static int PX(VOID) { return PAL_X(gpGlobals->viewport) + PAL_X(gpGlobals->partyoffset); }
static int PY(VOID) { return PAL_Y(gpGlobals->viewport) + PAL_Y(gpGlobals->partyoffset); }

//
// Scene that a touch script leads to, or 0
//
static int
Destination(
   WORD       wScript
)
{
   int i;
   for (i = 0; i < 12 && wScript != 0; i++, wScript++)
   {
      LPSCRIPTENTRY s = &gpGlobals->g.lprgScriptEntry[wScript];
      if (s->wOperation == 0x0059)
      {
         return s->rgwOperand[0];
      }
      if (s->wOperation <= 0x0002)
      {
         break;
      }
   }
   return 0;
}

//
// Where a touch script carries the party. Stairs: *pfAbs = FALSE and an offset
// in the grid. Rides (lily pads): *pfAbs = TRUE and the place. 0 = nowhere.
//
static int
Push(
   WORD       wScript,
   BOOL      *pfAbs
)
{
   int   i, x = 0, y = 0;
   BOOL  fRide = FALSE;

   *pfAbs = FALSE;
   for (i = 0; i < 80 && wScript != 0; i++, wScript++)
   {
      LPSCRIPTENTRY s = &gpGlobals->g.lprgScriptEntry[wScript];
      const WORD   *o = s->rgwOperand;
      if (s->wOperation == 0x006E)
      {
         x += (SHORT)o[0];
         y += (SHORT)o[1];
      }
      else if (s->wOperation == 0x0044 || s->wOperation == 0x0097)
      {
         fRide = TRUE;
      }
      else if (fRide && (s->wOperation == 0x007A || s->wOperation == 0x007B || s->wOperation == 0x0070))
      {
         *pfAbs = TRUE;
         return (o[1] * 2 + o[2]) * GW + o[0] * 2 + o[2];
      }
      else if (s->wOperation <= 0x0002 || (!fRide && s->wOperation != 0x0015 &&
         s->wOperation != 0x0009 && s->wOperation != 0x0005))
      {
         break;
      }
   }
   return y / 8 * GW + x / 16;
}

//
// Shortest paths from the party to everywhere. Doors are ends of paths; touch
// events that already fired (such as stairs that push the party) cost extra.
//
#define TOUCH_COST   30

static VOID
Flood(
   VOID
)
{
   static BYTE  rgDone[GW * GH];
   static int   rgPush[GW * GH];
   static int   rgNext[GW * GH], rgHead[TOUCH_COST + 2];
   int          d, i, x, y, r, cost, nEmpty, s = (PY() / 8) * GW + PX() / 16;

   memset(s_rgZone, 0, sizeof(s_rgZone));
   memset(rgDone, 0, sizeof(rgDone));
   memset(s_rgDist, 0xFF, sizeof(s_rgDist));
   memset(rgHead, 0xFF, sizeof(rgHead));
   if (s < 0 || s >= GW * GH)
   {
      return;
   }

   for (i = gpGlobals->g.rgScene[s_iScene - 1].wEventObjectIndex;
      i < gpGlobals->g.rgScene[s_iScene].wEventObjectIndex && i + 1 < MAX_EV; i++)
   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[i];
      BYTE          z;
      int           iPush;
      BOOL          fAbs;
      if (p->sState <= 0 || p->sVanishTime != 0 || p->wTriggerMode < kTriggerTouchNear || ARPG_IsMob(i + 1))
      {
         continue;
      }
      iPush = Push(p->wTriggerScript, &fAbs);
      if (fAbs && !s_fRides)
      {
         iPush = 0;
      }
      z = iPush ? 3 : Destination(p->wTriggerScript) ? 2 : (s_rgTries[i + 1] ? 1 : 0);
      r = (p->wTriggerMode - kTriggerTouchNear) * 32 + 16;
      for (y = p->y / 8 - r / 16 - 1; y <= p->y / 8 + r / 16 + 1; y++)
      {
         for (x = p->x / 16 - r / 16 - 1; x <= p->x / 16 + r / 16 + 1; x++)
         {
            if (x >= 0 && y >= 0 && x < GW && y < GH && abs(p->x - x * 16) + abs(p->y - y * 8) * 2 < r &&
               s_rgZone[y * GW + x] < z)
            {
               s_rgZone[y * GW + x] = z;
               rgPush[y * GW + x] = fAbs ? iPush : y * GW + x + iPush;
            }
         }
      }
   }

   s_rgDist[s] = 0;
   s_rgFrom[s] = -1;
   s_rgParent[s] = -1;
   rgNext[s] = -1;
   rgHead[0] = s;
   for (cost = 0, nEmpty = 0; nEmpty < TOUCH_COST + 2; cost++)
   {
      int *b = &rgHead[cost % (TOUCH_COST + 2)];
      nEmpty = (*b < 0) ? nEmpty + 1 : 0;
      while (*b >= 0)
      {
         int c = *b;
         *b = rgNext[c];
         if (rgDone[c])
         {
            continue;
         }
         rgDone[c] = 1;
         if (s_rgZone[c] == 2 && c != s)
         {
            continue;
         }
         if (s_rgZone[c] == 3)
         {
            int n = rgPush[c];
            if (n >= 0 && n < GW * GH && s_rgDist[n] < 0)
            {
               s_rgDist[n] = (short)(cost + 6);
               s_rgFrom[n] = 4;
               s_rgParent[n] = c;
               rgNext[n] = rgHead[(cost + 6) % (TOUCH_COST + 2)];
               rgHead[(cost + 6) % (TOUCH_COST + 2)] = n;
            }
            continue;
         }
         for (d = 0; d < 4; d++)
         {
            int n, w;
            x = c % GW + ((d == kDirWest || d == kDirSouth) ? -1 : 1);
            y = c / GW + ((d == kDirWest || d == kDirNorth) ? -1 : 1);
            n = y * GW + x;
            if (x < 0 || y < 0 || x >= GW || y >= GH || rgDone[n] || s_rgDist[n] >= 0 ||
               PAL_CheckObstacleWithRange(PAL_XY(x * 16, y * 8), TRUE, 0, TRUE))
            {
               continue;
            }
            w = (s_rgZone[n] == 1) ? TOUCH_COST : 1;
            s_rgDist[n] = (short)(cost + w);
            s_rgFrom[n] = (short)d;
            s_rgParent[n] = c;
            rgNext[n] = rgHead[(cost + w) % (TOUCH_COST + 2)];
            rgHead[(cost + w) % (TOUCH_COST + 2)] = n;
         }
      }
   }
}

static BOOL
SearchHits(
   int            x,
   int            y,
   int            dir,
   LPEVENTOBJECT  p
)
{
   PAL_POS        v = gpGlobals->viewport;
   WORD           d = gpGlobals->wPartyDirection;
   TRIGGERRANGE   r;
   int            i;

   gpGlobals->viewport = PAL_XY(x - PAL_X(gpGlobals->partyoffset), y - PAL_Y(gpGlobals->partyoffset));
   gpGlobals->wPartyDirection = dir;
   r = PAL_GetSearchTriggerRange();
   gpGlobals->viewport = v;
   gpGlobals->wPartyDirection = d;
   for (i = 0; i < 13 && i < p->wTriggerMode * 6 - 4; i++)
   {
      if (PAL_X(r.rgPos[i]) / 32 == p->x / 32 && PAL_Y(r.rgPos[i]) / 16 == p->y / 16 &&
         !(PAL_X(r.rgPos[i]) % 32) == !(p->x % 32))
      {
         return TRUE;
      }
   }
   return FALSE;
}

//
// An item may work on several events: each check jumps to the next one.
//
static LPSCRIPTENTRY
ItemScript(
   int            iItem,
   int            k        // k-th event the item works on
)
{
   LPSCRIPTENTRY s = &gpGlobals->g.lprgScriptEntry[gpGlobals->g.rgObject[iItem].item.wScriptOnUse];
   s += (s->wOperation == 0x0005);
   while (s->wOperation == 0x0081 && k-- > 0)
   {
      s = &gpGlobals->g.lprgScriptEntry[s->rgwOperand[2]];
      s += (s->wOperation == 0x0005);
   }
   return (s->wOperation == 0x0081) ? s : NULL;
}

//
// Quest items are used in front of someone (script operation 0x81)
//
static BOOL
ItemHits(
   int            x,
   int            y,
   int            dir,
   LPEVENTOBJECT  p,
   int            iItem
)
{
   LPSCRIPTENTRY s = ItemScript(iItem, s_iItemNth);
   if (s == NULL)
   {
      return FALSE;
   }
   x = p->x + ((dir == kDirWest || dir == kDirSouth) ? 16 : -16) - x;
   y = p->y + ((dir == kDirWest || dir == kDirNorth) ? 8 : -8) - y;
   return abs(x) + abs(y * 2) < s->rgwOperand[1] * 32 + 16;
}

//
// Nearest place from where the event can be triggered; -1 when out of reach
//
static int
Goal(
   LPEVENTOBJECT  p,
   int           *pDir
)
{
   int   x, y, d, best = -1;
   int   cx = p->x / 16, cy = p->y / 8, R = 14;

   for (y = cy - R; y <= cy + R; y++)
   {
      for (x = cx - R; x <= cx + R; x++)
      {
         int n = y * GW + x;
         if (x < 0 || y < 0 || x >= GW || y >= GH || s_rgDist[n] < 0 ||
            (best >= 0 && s_rgDist[n] >= s_rgDist[best]))
         {
            continue;
         }
         if (s_iItem == 0 && p->wTriggerMode >= kTriggerTouchNear)
         {
            if (abs(p->x - x * 16) + abs(p->y - y * 8) * 2 <
               (p->wTriggerMode - kTriggerTouchNear) * 32 + 16)
            {
               best = n;
            }
            continue;
         }
         if (s_rgZone[n] >= 2)
         {
            continue;   // cannot stay there
         }
         for (d = 0; d < 4; d++)
         {
            if (s_iItem ? ItemHits(x * 16, y * 8, d, p, s_iItem) : SearchHits(x * 16, y * 8, d, p))
            {
               best = n;
               *pDir = d;
               break;
            }
         }
      }
   }
   return best;
}

static VOID
PlayFrame(
   VOID
)
{
   int   i, first, last, iBest = 0, iBestScore = 0x7FFFFFFF, goal, dir = 0, x = -1, y, d;

   s_iTick++;
   g_InputState.dir = kDirUnknown;

#ifdef PAL_ARPG_TEST
   //
   // PAL_TEST_BOSS=<enemy team>: fight it right here as a boss, report, quit
   //
   if (getenv("PAL_TEST_BOSS") != NULL && s_iTick == 30)
   {
      int iTeam = atoi(getenv("PAL_TEST_BOSS")), r, t0 = s_iTick;
      if (getenv("PAL_TEST_ENEMY") != NULL)
      {
         //
         // Show an enemy no object points at: lend it the team's first object
         //
         WORD w = gpGlobals->g.lprgEnemyTeam[iTeam].rgwEnemy[0];
         gpGlobals->g.rgObject[w].enemy.wEnemyID = (WORD)atoi(getenv("PAL_TEST_ENEMY"));
      }
      r = ARPG_ScriptBattle((WORD)iTeam, TRUE, 0);
      fprintf(stderr, "[boss] team=%d result=%d ticks=%d hp=%d level=%d\n", iTeam, r, s_iTick - t0,
         gpGlobals->g.PlayerRoles.rgwHP[gpGlobals->rgParty[0].wPlayerRole], gpGlobals->g.PlayerRoles.rgwLevel[0]);
      fflush(stderr);
      _exit(0);
   }

   if (Tank())
   {
      for (i = 0; i < MAX_PLAYER_ROLES; i++)
      {
         gpGlobals->g.PlayerRoles.rgwHP[i] = gpGlobals->g.PlayerRoles.rgwMaxHP[i];
         gpGlobals->g.PlayerRoles.rgwMP[i] = gpGlobals->g.PlayerRoles.rgwMaxMP[i];
      }
   }
   if (God())
   {
      for (i = 0; i < MAX_PLAYER_ROLES; i++)
      {
         gpGlobals->g.PlayerRoles.rgwHP[i] = gpGlobals->g.PlayerRoles.rgwMaxHP[i];
         gpGlobals->g.PlayerRoles.rgwMP[i] = gpGlobals->g.PlayerRoles.rgwMaxMP[i];
         gpGlobals->g.PlayerRoles.rgwAttackStrength[i] = 5000;
      }
      if (gpGlobals->dwCash < 5000)
      {
         gpGlobals->dwCash = 5000;
      }
   }

   if (getenv("PAL_TEST_SAVE") != NULL && s_iTick % atoi(getenv("PAL_TEST_SAVE")) == 0)
   {
      PAL_SaveGame(1, 1);
   }

   if (getenv("PAL_TEST_VERBOSE") != NULL && s_iTick % 200 == 0)
   {
      fprintf(stderr, "[stat] t=%u attack=%d hp=%d/%d\n", (unsigned)SDL_GetTicks() / 1000,
         PAL_GetPlayerAttackStrength(gpGlobals->rgParty[0].wPlayerRole),
         gpGlobals->g.PlayerRoles.rgwHP[gpGlobals->rgParty[0].wPlayerRole],
         gpGlobals->g.PlayerRoles.rgwMaxHP[gpGlobals->rgParty[0].wPlayerRole]);
   }

#endif

   if (s_iScene != gpGlobals->wNumScene)
   {
      s_iScene = gpGlobals->wNumScene;
      s_iTarget = 0;
      if (s_rgVisit[s_iScene]++ == 0)
      {
#ifdef PAL_ARPG_TEST
         if (getenv("PAL_TEST_SAVE") != NULL)
         {
            PAL_SaveGame(1000 + s_iScene, 1);   // one save per place
         }
         s_nScene++;
         fprintf(stderr, "[story] t=%us new scene %d (total %d) party=%d level=%d cash=%u battles=%d\n",
            (unsigned)SDL_GetTicks() / 1000, s_iScene, s_nScene, gpGlobals->wMaxPartyMemberIndex + 1,
            gpGlobals->g.PlayerRoles.rgwLevel[0], (unsigned)gpGlobals->dwCash, s_nBattle);
#endif
      }
   }

   if (s_fWait)
   {
      s_fWait = FALSE;
      return;
   }

   if (ARPG_NearestEnemy(&x, &y, &d))
   {
      s_iTarget = 0;
      int tx, ty, iTimer;
      if (Care() >= 1 && ARPG_Threat(&tx, &ty, &iTimer))
      {
         //
         // Of the four ways out, the one that ends farthest away
         //
         static const int rgStep[4][2] = { {-16, 8}, {-16, -8}, {16, -8}, {16, 8} };   // S W N E
         int iBestDist = -1, k, iBestDir = kDirUnknown;
         for (k = 0; k < 4; k++)
         {
            int n, cx = PX(), cy = PY(), di;
            for (n = 0; n < 3 && !PAL_CheckObstacle(PAL_XY(cx + rgStep[k][0], cy + rgStep[k][1]), FALSE, 0); n++)
            {
               cx += rgStep[k][0];
               cy += rgStep[k][1];
            }
            di = abs(cx - tx) + abs(cy - ty) * 2;
            if (di > iBestDist)
            {
               iBestDist = di;
               iBestDir = k;
            }
         }
         g_InputState.dir = iBestDir;
         return;
      }
      if (Care() == 2 && ARPG_WantHeal() >= 0)
      {
         if (s_iTick % 2 == 0)
         {
            g_InputState.dwKeyPress |= ARPG_WantHeal() ? kKeyForce : kKeyDefend;
            return;
         }
      }
      else if (!ARPG_PlayerBusy() && d < 200 && s_iTick % 16 < 2)
      {
         // next spell, then cast it
         g_InputState.dwKeyPress |= (s_iTick % 16 == 0) ? kKeyDefend : kKeyForce;
         return;
      }
      if (Care() >= 1 && d < 130 && s_iTick % 14 > 10)
      {
         g_InputState.dir = (s_iTick / 14) % 4;   // keep moving around it
         return;
      }
      if (d <= 76)
      {
         g_InputState.dwKeyPress |= kKeySearch;
         return;
      }
      g_InputState.dir = (x > PX()) ? (y > PY() ? kDirEast : kDirNorth) : (y > PY() ? kDirSouth : kDirWest);
      if (s_iTick % 40 > 30)
      {
         g_InputState.dir = RandomLong(0, 3);
      }
      return;
   }

   first = gpGlobals->g.rgScene[s_iScene - 1].wEventObjectIndex + 1;
   last = gpGlobals->g.rgScene[s_iScene].wEventObjectIndex;
   for (i = first; i <= last && i < MAX_EV; i++)
   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[i - 1];
      if (i != s_iTarget && p->sState > 0 && p->sVanishTime == 0 && p->wTriggerMode >= kTriggerTouchNear &&
         s_rgScript[i] == p->wTriggerScript && !Destination(p->wTriggerScript) &&
         abs(p->x - PX()) + abs(p->y - PY()) * 2 < (p->wTriggerMode - kTriggerTouchNear) * 32 + 16)
      {
         s_rgTries[i]++;   // stepped on it on the way
      }
   }
   if (s_iTarget == 0 || (s_iAge > 0 && s_iAge % 25 == 0))
   {
      s_fRides = RandomLong(0, 1);
   }
   Flood();

#ifdef PAL_ARPG_TEST
   if (getenv("PAL_TEST_VERBOSE") != NULL && *getenv("PAL_TEST_VERBOSE") == '2')
   {
      fprintf(stderr, "[step] %d at %d,%d target=%d\n", s_iTick, PX(), PY(), s_iTarget);
   }
#endif

   if (s_iTarget != 0)
   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[s_iTarget - 1];
      if (++s_iAge > (s_iScene == 17 ? 120 : 250))
      {
         s_rgTries[s_iTarget]++;
         s_rgTotal[s_iTarget]++;
         s_iTarget = 0;
      }
      else if (p->sState <= 0 || p->sVanishTime != 0 || Goal(p, &dir) < 0)
      {
         s_rgTries[s_iTarget]++;   // gone, or pushed away from it
         s_rgTotal[s_iTarget]++;
         s_iTarget = 0;
      }
   }

   if (s_iTarget == 0)
   {
      for (i = first; i <= last && i < MAX_EV; i++)
      {
         LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[i - 1];
         int           iScore, iDest;
         BOOL          fAbs;
         if (p->sState <= 0 || p->sVanishTime != 0 || p->wTriggerMode == 0 || p->wTriggerScript == 0 ||
            (p->wTriggerMode >= kTriggerTouchNear && Push(p->wTriggerScript, &fAbs) && !fAbs))
         {
            continue;
         }
         if (s_rgScript[i] != p->wTriggerScript)
         {
            s_rgScript[i] = p->wTriggerScript;
            s_rgTries[i] = 0;
         }
         if ((goal = Goal(p, &dir)) < 0)
         {
            continue;
         }
         iDest = (p->wTriggerMode >= kTriggerTouchNear) ? Destination(p->wTriggerScript) : 0;
         iScore = s_rgDist[goal] + s_rgTotal[i] * 40;
         iScore += iDest ? 200 + s_rgVisit[iDest] * 60 + s_rgTries[i] * 60 : s_rgTries[i] * 400;
         if (iScore < iBestScore)
         {
            iBestScore = iScore;
            iBest = i;
         }
      }
      s_iItem = 0;
      for (i = 0; i < MAX_INVENTORY; i++)
      {
         int            iItem = gpGlobals->rgInventory[i].wItem, e, k, iScore;
         LPSCRIPTENTRY  s;
         if (iItem == 0 || gpGlobals->rgInventory[i].nAmount == 0 || gpGlobals->g.rgObject[iItem].item.wScriptOnUse == 0)
         {
            continue;
         }
         for (k = 0; k < 12 && (s = ItemScript(iItem, k)) != NULL; k++)
         {
            int iOldItem = s_iItem, iOldNth = s_iItemNth;
            e = s->rgwOperand[0];
            if (e < first || e > last || gpGlobals->g.lprgEventObject[e - 1].sState <= 0)
            {
               continue;
            }
            s_iItem = iItem;
            s_iItemNth = k;
            goal = Goal(&gpGlobals->g.lprgEventObject[e - 1], &dir);
            if (goal >= 0 && (iScore = s_rgDist[goal] + s_rgUsed[e] * 500) < iBestScore)
            {
               iBestScore = iScore;
               iBest = e;
            }
            else
            {
               s_iItem = iOldItem;
               s_iItemNth = iOldNth;
            }
         }
      }
      s_iTarget = s_iLast = iBest;
      s_iAge = 0;
#ifdef PAL_ARPG_TEST
      if (iBest != 0 && getenv("PAL_TEST_VERBOSE") != NULL)
      {
         fprintf(stderr, "[bot] t=%u scene=%d ev=%d script=%x tries=%d total=%d score=%d\n", (unsigned)SDL_GetTicks() / 1000,
            s_iScene, iBest, s_rgScript[iBest], s_rgTries[iBest], s_rgTotal[iBest], iBestScore);
      }
#endif
      if (iBest == 0)
      {
         g_InputState.dir = (s_iTick / 5 % 3) ? RandomLong(0, 3) : kDirUnknown;
         return;
      }
   }

   {
      LPEVENTOBJECT p = &gpGlobals->g.lprgEventObject[s_iTarget - 1];
      goal = Goal(p, &dir);
      if (goal < 0)
      {
         s_iTarget = 0;
         return;
      }
      if (s_rgDist[goal] == 0)
      {
         s_rgTries[s_iTarget]++;
         s_rgTotal[s_iTarget]++;
         if (s_iItem != 0)
         {
#ifdef PAL_ARPG_TEST
            fprintf(stderr, "[story] t=%us uses item %d on event %d\n", (unsigned)SDL_GetTicks() / 1000, s_iItem, s_iTarget);
#endif
            s_rgUsed[s_iTarget]++;
            gpGlobals->wPartyDirection = dir;
            gpGlobals->g.rgObject[s_iItem].item.wScriptOnUse =
               PAL_RunTriggerScript(gpGlobals->g.rgObject[s_iItem].item.wScriptOnUse, 0xFFFF);
            if ((gpGlobals->g.rgObject[s_iItem].item.wFlags & kItemFlagConsuming) && g_fScriptSuccess)
            {
               PAL_AddItemToInventory(s_iItem, -1);
            }
         }
         else if (p->wTriggerMode < kTriggerTouchNear)
         {
            gpGlobals->wPartyDirection = dir;
            g_InputState.dwKeyPress |= kKeySearch;
         }
         else
         {
            g_InputState.dir = RandomLong(0, 3);
         }
         s_iTarget = 0;
         return;
      }
      //
      // First real step of the path. When standing on stairs it is the step
      // after the push, taken in the same tick (as when holding the key).
      //
      dir = kDirUnknown;
      for (i = goal; s_rgParent[i] >= 0; i = s_rgParent[i])
      {
         if (s_rgFrom[i] != 4)
         {
            dir = s_rgFrom[i];
            x = i;
         }
      }
      if (s_iItem == 0 && p->wTriggerMode >= kTriggerTouchNear && x == goal)
      {
         s_rgTries[s_iTarget]++;
         s_rgTotal[s_iTarget]++;
         s_iTarget = 0;
         s_fWait = TRUE;
      }
      g_InputState.dir = dir;
   }
}

VOID
ARPG_AutoFrame(
   VOID
)
{
   if (s_fAuto && !gpGlobals->fEnteringScene)
   {
      PlayFrame();
      if (!ARPG_InCombat())
      {
         g_InputState.dwKeyPress &= ~(kKeyForce | kKeyDefend);   // these open menus then
      }
   }
}

#ifdef PAL_ARPG_TEST
VOID
ARPG_StoryFrame(
   VOID
)
{
   PlayFrame();
}

//
// Called whenever input is polled: fights in the original battle screen, and
// presses a key if nothing has moved for long.
//
VOID
ARPG_StoryPoll(
   VOID
)
{
   static int     iLastTick = -1, n;
   static DWORD   dwLast, dwNext;
   static BOOL    fBattle;
   static BOOL    fEnd, fShot;
   DWORD          t = SDL_GetTicks(), dwWait = 1200;
   const char    *p = getenv("PAL_TEST_DIALOG");
   int            i;

   if (p != NULL)
   {
      dwWait = atoi(p);
   }
   p = getenv("PAL_TEST_MS");
   if (p != NULL && t > (DWORD)atoi(p) && !fEnd)
   {
      fEnd = TRUE;
      fprintf(stderr, "[story] end scenes=%d ticks=%d scene=%d at %d,%d level=%d battles=%d\n", s_nScene, s_iTick,
         s_iScene, PX(), PY(), gpGlobals->g.PlayerRoles.rgwLevel[0], s_nBattle);
      fflush(stderr);
      _exit(0);
   }

   if (gpGlobals->fInBattle != fBattle)
   {
      fBattle = gpGlobals->fInBattle;
      if (fBattle)
      {
         s_nBattle++;
         fprintf(stderr, "[story] t=%us original battle in scene %d boss=%d\n", (unsigned)t / 1000, s_iScene, g_Battle.fIsBoss);
      }
   }
   if (fBattle)
   {
      g_InputState.dir = kDirUnknown;   // let go of the arrow keys, or the menu moves to spells
   }
   if (fBattle && God())
   {
      for (i = 0; i < MAX_PLAYER_ROLES; i++)
      {
         gpGlobals->g.PlayerRoles.rgwHP[i] = gpGlobals->g.PlayerRoles.rgwMaxHP[i];
      }
   }

   if (iLastTick != s_iTick)
   {
      iLastTick = s_iTick;
      dwLast = t;
      n = 0;
      fShot = FALSE;
   }
   if (t - dwLast > 60000 && !fShot && !fBattle)
   {
      char sz[64];
      fShot = TRUE;
      snprintf(sz, sizeof(sz), "stall-%u.bmp", (unsigned)t / 1000);
      SDL_SaveBMP(gpScreen, sz);
      fprintf(stderr, "[story] t=%us stalled in scene %d at %d,%d target=%d\n", (unsigned)t / 1000, s_iScene, PX(), PY(), s_iLast);
   }
   if (t - dwLast > (fBattle ? dwWait : s_iScene ? 120000 : 30000) && (int)(t - dwNext) > 0)
   {
      if (!fBattle)
      {
         fprintf(stderr, "[story] t=%us had to press a key in scene %d\n", (unsigned)t / 1000, s_iScene);
      }
      dwNext = t + (fBattle ? 250 : dwWait);
      //
      // Mostly confirm; now and then cancel, to leave shops
      //
      g_InputState.dwKeyPress |= (!fBattle && ++n % 40 > 30) ? kKeyMenu : kKeySearch;
   }
}
#endif
