/* -*- mode: c; tab-width: 4; c-basic-offset: 4; c-file-style: "linux" -*- */
//
// Real-time on-map combat for SDLPAL.
//
// SDLPAL is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License, version 3
// as published by the Free Software Foundation.
//

#ifndef ARPG_H
#define ARPG_H

#include "common.h"

PAL_C_LINKAGE_BEGIN

// TRUE unless the environment variable PAL_ARPG is "0".
BOOL ARPG_Enabled(VOID);

// Forget all active fights (scene change, game load).
VOID ARPG_Reset(VOID);

// TRUE if touching this event object starts an ordinary (non-boss, non-story)
// battle, i.e. the fight can happen on the map instead.
BOOL ARPG_IsMob(WORD wEventObjectID);

// TRUE if the event object is currently replaced by enemies on the map.
BOOL ARPG_OwnsEvent(WORD wEventObjectID);

// One logic tick (one map frame, 100 ms).
VOID ARPG_Update(VOID);

BOOL ARPG_InCombat(VOID);
BOOL ARPG_PlayerBusy(VOID);
VOID ARPG_PlayerAttack(VOID);
VOID ARPG_NextSpell(VOID);
VOID ARPG_CastSpell(VOID);
VOID ARPG_MoveAllies(VOID);

// Smooth motion between logic ticks.
VOID ARPG_SmoothBegin(VOID);
VOID ARPG_SmoothBreak(VOID);
BOOL ARPG_SmoothReady(VOID);
VOID ARPG_SmoothWait(DWORD dwTime);

// Rendering hooks, called from scene.c.
LPCBITMAPRLE ARPG_PartyFrame(int iMember, LPCBITMAPRLE lpDefault);
VOID ARPG_AddSprites(VOID (*lpfnAdd)(LPCBITMAPRLE, int, int, int));
VOID ARPG_DrawOverlay(VOID);

// arpg_light.c
BOOL ARPG_LightEnabled(VOID);
VOID ARPG_LightToggle(VOID);
VOID ARPG_LightBegin(VOID);
VOID ARPG_LightActor(LPCBITMAPRLE lp, int x, int y, int iLayer);
VOID ARPG_LightAdd(int x, int y, int iRadius, float r, float g, float b);
VOID ARPG_LightSpell(LPCBITMAPRLE lp, int x, int y, int ybase);
VOID ARPG_LightCapture(VOID);
SDL_Surface *ARPG_LightScreen(SDL_Surface *lpScreen);

// A battle started by a script (bosses, story fights), fought on the map.
// Returns the battle result, or -1 if it must use the original battle screen.
INT ARPG_ScriptBattle(WORD wEnemyTeam, BOOL fIsBoss, WORD wEventObjectID);
BOOL ARPG_InScriptBattle(VOID);

// What enemy scripts do during such a battle. wEnemy is the enemy's slot.
BOOL ARPG_EnemySummon(WORD wEnemy, WORD wObject, int nCount);
VOID ARPG_EnemyTransform(WORD wEnemy, WORD wObject);
VOID ARPG_EnemyEscape(VOID);

// Position of the nearest living enemy on the map.
BOOL ARPG_NearestEnemy(int *px, int *py, int *pDist);

// arpg_bot.c: G lets the game play on by itself; any other input takes over.
BOOL ARPG_AutoActive(VOID);
VOID ARPG_AutoToggle(VOID);
VOID ARPG_AutoStop(VOID);
VOID ARPG_AutoReset(VOID);
VOID ARPG_AutoFrame(VOID);
VOID ARPG_AutoPoll(VOID);
BOOL ARPG_AutoConfirm(DWORD dwSince);
VOID ARPG_AutoSign(BOOL fMayDraw);
int ARPG_WantHeal(VOID);
BOOL ARPG_Threat(int *px, int *py, int *piTimer);

#ifdef PAL_ARPG_TEST
BOOL ARPG_TestActive(VOID);
BOOL ARPG_StoryActive(VOID);
VOID ARPG_StoryFrame(VOID);
VOID ARPG_StoryPoll(VOID);
BOOL ARPG_TestFrame(VOID);
VOID ARPG_TestPoll(VOID);
VOID ARPG_TestDump(VOID);
#define ARPG_LOG(...) fprintf(stderr, "[arpg] " __VA_ARGS__)
#else
#define ARPG_LOG(...)
#endif

PAL_C_LINKAGE_END

#endif
