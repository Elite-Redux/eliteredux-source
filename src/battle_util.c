#include "battle_util.h"

#include "abilities.hh"
#include "battle.h"
#include "battle_ai_main.h"
#include "battle_ai_util.h"
#include "battle_anim.h"
#include "battle_arena.h"
#include "battle_controllers.h"
#include "battle_events.h"
#include "battle_interface.h"
#include "battle_message.h"
#include "battle_pyramid.h"
#include "battle_scripts.h"
#include "battle_setup.h"
#include "berry.h"
#include "generated/constants/abilities.h"
#include "constants/battle_anim.h"
#include "constants/battle_config.h"
#include "constants/battle_frontier.h"
#include "generated/constants/battle_move_effects.h"
#include "constants/battle_script_commands.h"
#include "constants/battle_string_ids.h"
#include "constants/hold_effects.h"
#include "constants/items.h"
#include "generated/constants/moves.h"
#include "constants/rgb.h"
#include "constants/songs.h"
#include "generated/constants/species.h"
#include "constants/trainers.h"
#include "constants/weather.h"
#include "data.h"
#include "event_data.h"
#include "field_weather.h"
#include "global.h"
#include "international_string_util.h"
#include "item.h"
#include "link.h"
#include "malloc.h"
#include "mgba_printf/mgba.h"
#include "mgba_printf/mini_printf.h"
#include "party_menu.h"
#include "pokedex.h"
#include "pokemon.h"
#include "random.h"
#include "reshow_battle_screen.h"
#include "rtc.h"
#include "safari_zone.h"
#include "sound.h"
#include "sprite.h"
#include "string_util.h"
#include "task.h"
#include "text.h"
#include "trig.h"
#include "ui_battle_menu.h"
#include "util.h"
#include "window.h"
#include "constants/battle_events.h"
#include "script_conditions.hh"
#include "battle_skills.hh"

/*
NOTE: The data and functions in this file up until (but not including) sSoundMovesTable
are actually part of battle_main.c. They needed to be moved to this file in order to
match the ROM; this is also why sSoundMovesTable's declaration is in the middle of
functions instead of at the top of the file with the other declarations.
*/

static bool8 DoesMoveBoostStats(MoveEnum move);
static void UpdateMoveResultFlags(u16 modifier);

extern const u8* const gBattleScriptsForMoveEffects[];
extern const u8* const gBattlescriptsForBallThrow[];
extern const u8* const gBattlescriptsForRunningByItem[];
extern const u8* const gBattlescriptsForUsingItem[];
extern const u8* const gBattlescriptsForSafariActions[];

static const u8 sPkblToEscapeFactor[][3] = {{[B_MSG_MON_CURIOUS] = 0, [B_MSG_MON_ENTHRALLED] = 0, [B_MSG_MON_IGNORED] = 0},
                                            {[B_MSG_MON_CURIOUS] = 3, [B_MSG_MON_ENTHRALLED] = 5, [B_MSG_MON_IGNORED] = 0},
                                            {[B_MSG_MON_CURIOUS] = 2, [B_MSG_MON_ENTHRALLED] = 3, [B_MSG_MON_IGNORED] = 0},
                                            {[B_MSG_MON_CURIOUS] = 1, [B_MSG_MON_ENTHRALLED] = 2, [B_MSG_MON_IGNORED] = 0},
                                            {[B_MSG_MON_CURIOUS] = 1, [B_MSG_MON_ENTHRALLED] = 1, [B_MSG_MON_IGNORED] = 0}};
static const u8 sGoNearCounterToCatchFactor[] = {4, 3, 2, 1};
static const u8 sGoNearCounterToEscapeFactor[] = {4, 4, 4, 4};

static const u16 sSkillSwapBannedAbilities[] = {
    ABILITY_WONDER_GUARD,
    ABILITY_PRISMATIC_FUR,
};

static const u16 sRolePlayBannedAbilities[] = {
    ABILITY_TRACE,
    ABILITY_WONDER_GUARD,
    ABILITY_RECEIVER,
    ABILITY_PRISMATIC_FUR,
};

static const u16 sEntrainmentTargetSimpleBeamBannedAbilities[] = {
    ABILITY_TRUANT,
};

u8 CalcBeatUpPower(void) {
    struct Pokemon* party;
    u8 basePower;
    SpeciesEnum species;

    if (GetBattlerSide(gBattlerAttacker) == B_SIDE_PLAYER)
        party = gPlayerParty;
    else
        party = gEnemyParty;

    // Party slot is set in the battle script for Beat Up
    species = GetMonData(&party[gBattleCommunication[0] - 1], MON_DATA_SPECIES);
    basePower = (gBaseStats[species].baseAttack / 10) + 5;

    return basePower;
}

bool32 IsAffectedByFollowMe(u32 battlerAtk, u32 defSide, u32 move) {
    if (gSideTimers[defSide].followmeTimer == 0 || gBattleMons[gSideTimers[defSide].followmeTarget].hp == 0 || gBattleMoves[move].effect == EFFECT_SNIPE_SHOT ||
        IsAbilityStatusProtected(battlerAtk, CHECK_REDIRECTION))
        return FALSE;

    if (gSideTimers[defSide].followmePowder && IsPowderImmune(battlerAtk, TRUE)) return FALSE;

    return TRUE;
}

u8 GetBattlerBattleMoveTargetFlags(MoveEnum moveId, u8 battler) {
    if (gBattleMoves[moveId].effect == EFFECT_EXPANDING_FORCE && GetCurrentTerrain() == STATUS_FIELD_PSYCHIC_TERRAIN)
        return MOVE_TARGET_BOTH;
    else if (gBattleMoves[moveId].effect == EFFECT_TOXIC_THREAD && IsBattlerTerrainAffected(battler, STATUS_FIELD_TOXIC_TERRAIN))
        return MOVE_TARGET_BOTH;

    switch (moveId) {
        case MOVE_RAIN_DANCE:
        case MOVE_SUNNY_DAY:
        case MOVE_SANDSTORM:
        case MOVE_HAIL:
        case MOVE_EERIE_FOG:
            if (!BATTLER_HAS_ABILITY(battler, ABILITY_FORECAST)) {
                return MOVE_TARGET_USER;
            }
            break;
    }

    ON_ABILITY(battler, FALSE, gAbilities[ability].onModifyTargetFlag, MoveTarget target = gAbilities[ability].onModifyTargetFlag(battler, moveId);
               if (target) return target)

    return gBattleMoves[moveId].target;
}

MoveEnum GetMoveToBeUsed(u8 battler) {
    if (gRoundStructs[battler].noValidMoves) return MOVE_STRUGGLE;

    if (gBattleMons[battler].status2 & STATUS2_MULTIPLETURNS || gBattleMons[battler].status2 & STATUS2_RECHARGE) return gLockedMoves[battler];

    if (gVolatileStructs[battler].encoredMove != MOVE_NONE) return gBattleMons[battler].moves[gVolatileStructs[battler].encoredMovePos];

    return gBattleMons[battler].moves[gBattleStruct->chosenMovePositions[battler]];
}

u8 GetFullChosenTarget(u8 battler, MoveEnum move) {
    if (gRoundStructs[battler].noValidMoves) return GetMoveTarget(battler, MOVE_STRUGGLE, 0);

    if (gBattleMons[battler].status2 & STATUS2_MULTIPLETURNS || gBattleMons[battler].status2 & STATUS2_RECHARGE) return gBattleStruct->moveTarget[battler];

    if (gVolatileStructs[gBattlerAttacker].encoredMove != MOVE_NONE) return GetMoveTarget(battler, move, 0);

    u8 movePos = gBattleStruct->chosenMovePositions[gBattlerAttacker];

    if (gBattleMons[battler].moves[movePos] != move) return GetMoveTarget(battler, move, 0);

    return gBattlerTarget = gBattleStruct->moveTarget[battler];
}

// Functions
void HandleAction_UseMove(void) {
    u32 i, side, moveType;

    gBattlerAttacker = GetTurnBattler();
    if (gBattleStruct->field_91 & 1 << gBattlerAttacker ||
        (!IsBattlerAlive(gBattlerAttacker) &&
         !(gProcessingExtraAttacks && (gQueuedExtraAttackData[0].ability || gQueuedExtraAttackData[0].skill) &&
           gBattleMoves[gQueuedExtraAttackData[0].move].effect == EFFECT_EXPLOSION))) {
        gCurrentActionFuncId = B_ACTION_FINISHED;
        return;
    }

    if (!gProcessingExtraAttacks) {
        SetAbilityState(gBattlerAttacker, ABILITY_RAMPAGE, FALSE);
        SetAbilityState(gBattlerAttacker, ABILITY_MASTER_HAND, FALSE);
        SetAbilityState(gBattlerAttacker, ABILITY_BERSERKER_RAGE, FALSE);
        SetAbilityState(gBattlerAttacker, ABILITY_RAGING_GODDESS, FALSE);
    }

    gIsCriticalHit = FALSE;
    gBattleStruct->atkCancellerTracker = 0;
    gMoveResultFlags = 0;
    gBattleCommunication[6] = 0;
    gBattleScripting.savedMoveEffect = 0;
    gCurrMovePos = gChosenMovePos = gBattleStruct->chosenMovePositions[gBattlerAttacker];

    // choose move
    if (gProcessingExtraAttacks) {
        gCurrentMove = gChosenMove = gQueuedExtraAttackData[0].move;
        if (!gQueuedExtraAttackData[0].movePos) {
            gCurrMovePos = MAX_MON_MOVES;
            gHitMarker |= HITMARKER_NO_PPDEDUCT;
        } else
            gCurrMovePos = gQueuedExtraAttackData[0].movePos - 1;
        gBattlerTarget = gQueuedExtraAttackData[0].target;
        gBattleScripting.usingExtraMove = TRUE;
    } else if (gRoundStructs[gBattlerAttacker].noValidMoves) {
        gRoundStructs[gBattlerAttacker].noValidMoves = FALSE;
        gCurrentMove = gChosenMove = MOVE_STRUGGLE;
        gHitMarker |= HITMARKER_NO_PPDEDUCT;
        gBattlerTarget = gBattleStruct->moveTarget[gBattlerAttacker] = GetMoveTarget(gBattlerAttacker, MOVE_STRUGGLE, 0);
    } else if (gBattleMons[gBattlerAttacker].status2 & STATUS2_MULTIPLETURNS || gBattleMons[gBattlerAttacker].status2 & STATUS2_RECHARGE) {
        gCurrentMove = gChosenMove = gLockedMoves[gBattlerAttacker];
        gBattlerTarget = gBattleStruct->moveTarget[gBattlerAttacker];
    }
    // encore forces you to use the same move
    else if (gVolatileStructs[gBattlerAttacker].encoredMove != MOVE_NONE &&
             gVolatileStructs[gBattlerAttacker].encoredMove == gBattleMons[gBattlerAttacker].moves[gVolatileStructs[gBattlerAttacker].encoredMovePos]) {
        gCurrentMove = gChosenMove = gVolatileStructs[gBattlerAttacker].encoredMove;
        gCurrMovePos = gChosenMovePos = gVolatileStructs[gBattlerAttacker].encoredMovePos;
        gBattlerTarget = gBattleStruct->moveTarget[gBattlerAttacker] = GetMoveTarget(gBattlerAttacker, gCurrentMove, 0);
    }
    // check if the encored move wasn't overwritten
    else if (gVolatileStructs[gBattlerAttacker].encoredMove != MOVE_NONE &&
             gVolatileStructs[gBattlerAttacker].encoredMove != gBattleMons[gBattlerAttacker].moves[gVolatileStructs[gBattlerAttacker].encoredMovePos]) {
        gCurrMovePos = gChosenMovePos = gVolatileStructs[gBattlerAttacker].encoredMovePos;
        gCurrentMove = gChosenMove = gBattleMons[gBattlerAttacker].moves[gCurrMovePos];
        gVolatileStructs[gBattlerAttacker].encoredMove = MOVE_NONE;
        gVolatileStructs[gBattlerAttacker].encoredMovePos = 0;
        gVolatileStructs[gBattlerAttacker].encoreTimer = 0;
        gBattlerTarget = gBattleStruct->moveTarget[gBattlerAttacker] = GetMoveTarget(gBattlerAttacker, gCurrentMove, 0);
    } else if (gBattleMons[gBattlerAttacker].moves[gCurrMovePos] != gChosenMoveByBattler[gBattlerAttacker]) {
        gCurrentMove = gChosenMove = gBattleMons[gBattlerAttacker].moves[gCurrMovePos];
        gBattlerTarget = gBattleStruct->moveTarget[gBattlerAttacker] = GetMoveTarget(gBattlerAttacker, gCurrentMove, 0);
    } else {
        gCurrentMove = gChosenMove = gBattleMons[gBattlerAttacker].moves[gCurrMovePos];
        gBattlerTarget = gBattleStruct->moveTarget[gBattlerAttacker];
    }

    if (gBattleMons[gBattlerAttacker].hp != 0) {
        if (GetBattlerSide(gBattlerAttacker) == B_SIDE_PLAYER)
            gBattleResults.lastUsedMovePlayer = gCurrentMove;
        else
            gBattleResults.lastUsedMoveOpponent = gCurrentMove;
    }

    gCritRoll = MakeCritRoll();
    SetMoldBreaker(gBattlerAttacker, gChosenMove);

    if (BattlerHasAbility(gBattlerAttacker, ABILITY_MYCELIUM_MIGHT, FALSE)) gHitMarker |= HITMARKER_MYCELIUM_MIGHT;

    // Set dynamic move type.
    SetTypeBeforeUsingMove(gChosenMove, gBattlerAttacker);
    GET_MOVE_TYPE(gChosenMove, moveType);

    // choose target
    side = GetBattlerSide(gBattlerAttacker) ^ BIT_SIDE;
    if (IsAffectedByFollowMe(gBattlerAttacker, side, gCurrentMove) && GetBattlerBattleMoveTargetFlags(gCurrentMove, gBattlerAttacker) == MOVE_TARGET_SELECTED &&
        GetBattlerSide(gBattlerAttacker) != GetBattlerSide(gSideTimers[side].followmeTarget)) {
        gBattlerTarget = gSideTimers[side].followmeTarget;
    } else if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE && GetBattlerBattleMoveTargetFlags(gChosenMove, gBattlerAttacker) & MOVE_TARGET_RANDOM) {
        if (GetBattlerSide(gBattlerAttacker) == B_SIDE_PLAYER) {
            if (Random() & 1)
                gBattlerTarget = GetBattlerAtPosition(B_POSITION_OPPONENT_LEFT);
            else
                gBattlerTarget = GetBattlerAtPosition(B_POSITION_OPPONENT_RIGHT);
        } else {
            if (Random() & 1)
                gBattlerTarget = GetBattlerAtPosition(B_POSITION_PLAYER_LEFT);
            else
                gBattlerTarget = GetBattlerAtPosition(B_POSITION_PLAYER_RIGHT);
        }

        if ((gAbsentBattlerFlags & 1 << gBattlerTarget || GetAbilityState(gBattlerTarget, ABILITY_COMMANDER) >= COMMANDER_ACTIVE) &&
            GetBattlerSide(gBattlerAttacker) != GetBattlerSide(gBattlerTarget)) {
            gBattlerTarget = GetBattlerAtPosition(GetBattlerPosition(gBattlerTarget) ^ BIT_FLANK);
        }
    } else if (GetBattlerBattleMoveTargetFlags(gChosenMove, gBattlerAttacker) == MOVE_TARGET_ALLY) {
        if (IsBattlerAlive(BATTLE_PARTNER(gBattlerAttacker)) && GetAbilityState(gBattlerTarget, ABILITY_COMMANDER) < COMMANDER_ACTIVE)
            gBattlerTarget = BATTLE_PARTNER(gBattlerAttacker);
        else
            gBattlerTarget = gBattlerAttacker;
    } else if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE && GetBattlerBattleMoveTargetFlags(gChosenMove, gBattlerAttacker) == MOVE_TARGET_FOES_AND_ALLY) {
        for (gBattlerTarget = 0; gBattlerTarget < gBattlersCount; gBattlerTarget++) {
            if (gBattlerTarget == gBattlerAttacker) continue;
            if (GetAbilityState(gBattlerTarget, ABILITY_COMMANDER) >= COMMANDER_ACTIVE) continue;
            if (IsBattlerAlive(gBattlerTarget)) break;
        }
    } else {
        if (!IsBattlerAlive(gBattlerTarget) || GetAbilityState(gBattlerTarget, ABILITY_COMMANDER) >= COMMANDER_ACTIVE) {
            if (GetBattlerSide(gBattlerAttacker) != GetBattlerSide(gBattlerTarget)) {
                gBattlerTarget = GetBattlerAtPosition(GetBattlerPosition(gBattlerTarget) ^ BIT_FLANK);
            } else {
                gBattlerTarget = GetBattlerAtPosition(GetBattlerPosition(gBattlerAttacker) ^ BIT_SIDE);
                if (!IsBattlerAlive(gBattlerTarget) || GetAbilityState(gBattlerTarget, ABILITY_COMMANDER) >= COMMANDER_ACTIVE)
                    gBattlerTarget = GetBattlerAtPosition(GetBattlerPosition(gBattlerTarget) ^ BIT_FLANK);
            }
        }
    }

    if (IsBattlerAlive(BATTLE_PARTNER(gBattlerTarget))) {
        int flags = GetBattlerBattleMoveTargetFlags(gCurrentMove, gBattlerAttacker);
        int isRedirectableTargetType = flags == MOVE_TARGET_SELECTED || flags == MOVE_TARGET_RANDOM;
        if (isRedirectableTargetType && !HasRedirectionAbility(gBattlerAttacker, gBattlerTarget, gCurrentMove, moveType)) {
            int redirect;
            AbilityEnum ability = ABILITY_NONE;
            if (GetBattlerSide(gBattlerTarget) == GetBattlerSide(gBattlerAttacker)) {
                redirect = BATTLE_OPPOSITE(gBattlerAttacker);
                if (IsBattlerAlive(redirect)) ability = HasRedirectionAbility(gBattlerAttacker, redirect, gCurrentMove, moveType);
                if (!ability) {
                    redirect = BATTLE_PARTNER(redirect);
                    if (IsBattlerAlive(redirect)) ability = HasRedirectionAbility(gBattlerAttacker, redirect, gCurrentMove, moveType);
                }
            } else {
                redirect = BATTLE_PARTNER(gBattlerTarget);
                if (IsBattlerAlive(redirect)) ability = HasRedirectionAbility(gBattlerAttacker, redirect, gCurrentMove, moveType);
            }

            if (ability) {
                gTurnStructs[redirect].redirectedAbility = ability;
                gBattlerTarget = gActiveBattler = redirect;
            }
        }
    }

    if (gBattleTypeFlags & BATTLE_TYPE_PALACE && gRoundStructs[gBattlerAttacker].palaceUnableToUseMove) {
        // Battle Palace, select battle script for failure to use move
        if (gBattleMons[gBattlerAttacker].hp == 0) {
            gCurrentActionFuncId = B_ACTION_FINISHED;
            return;
        } else if (gPalaceSelectionBattleScripts[gBattlerAttacker] != NULL) {
            SetActiveMultistringChooser(B_MSG_INCAPABLE_OF_POWER);
            gBattlescriptCurrInstr = gPalaceSelectionBattleScripts[gBattlerAttacker];
            gPalaceSelectionBattleScripts[gBattlerAttacker] = NULL;
        } else {
            SetActiveMultistringChooser(B_MSG_INCAPABLE_OF_POWER);
            gBattlescriptCurrInstr = BattleScript_MoveUsedLoafingAround;
        }
    } else {
        if (gProcessingExtraAttacks && !IsBattlerAlive(gBattlerTarget) &&
            !((gQueuedExtraAttackData[0].ability || gQueuedExtraAttackData[0].skill) && gBattleMoves[gCurrentMove].effect == EFFECT_EXPLOSION)) {
            gCurrentActionFuncId = B_ACTION_TRY_FINISH;
        } else if (gProcessingExtraAttacks && gQueuedExtraAttackData[0].ability) {
            gBattleScripting.abilityPopupOverwrite = gQueuedExtraAttackData[0].ability;
            gBattlescriptCurrInstr = BattleScript_AttackerUsedAnExtraMove;
        } else if (gProcessingExtraAttacks && gQueuedExtraAttackData[0].skill) {
            gBattleScripting.abilityPopupOverwrite = gQueuedExtraAttackData[0].skill;
            gBattlescriptCurrInstr = BattleScript_SkillUsedAnExtraMove;
        } else {
            gBattlescriptCurrInstr = gBattleScriptsForMoveEffects[gBattleMoves[gCurrentMove].effect];
        }
    }

    if (gBattleTypeFlags & BATTLE_TYPE_ARENA) BattleArena_AddMindPoints(gBattlerAttacker);

    if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE && IsBattlerAlive(gBattlerTarget) && GetBattlerSide(gBattlerTarget) != GetBattlerSide(gBattlerAttacker) &&
        GetAbilityState(gBattlerTarget, ABILITY_COMMANDER) >= COMMANDER_ACTIVE) {
        gBattlerTarget = GetBattlerAtPosition(GetBattlerPosition(gBattlerTarget) ^ BIT_FLANK);
    }

    // Record HP of each battler
    for (i = 0; i < gBattlersCount; i++) gBattleStruct->hpBefore[i] = gBattleMons[i].hp;

    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

int TryScheduleSwitch(ExtraSwitchActionStruct data) {
    for (int i = 1; i <= gQueuedSwitchCount; i++) {
        if (gQueuedSwitchData[i].switchingBattler == data.switchingBattler) return FALSE;
    }

    gQueuedSwitchData[++gQueuedSwitchCount] = data;
    return TRUE;
}

void HandleAction_Switch(void) {
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
    UndoFormChange(gBattlerPartyIndexes[gBattlerAttacker], GetBattlerSide(gBattlerAttacker), TRUE);

    if (gProcessingSwitch) {
        gBattlerAttacker = gQueuedSwitchData[0].sourceBattler;
        gBattlerTarget = gQueuedSwitchData[0].switchingBattler;

        gBattlescriptCurrInstr = gQueuedSwitchData[0].script;

        switch (gQueuedSwitchData[0].cause) {
            case SWITCH_ABILITY:
                gBattlerAbility = gBattlerAttacker;
                gBattleScripting.abilityPopupOverwrite = gQueuedSwitchData[0].ability.id;
                break;

            case SWITCH_ITEM:
                gLastUsedItem = gQueuedSwitchData[0].item;
                break;

            case SWITCH_MOVE:
                gCurrentMove = gQueuedSwitchData[0].move;
                break;
        }

        return;
    }

    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    gActionSelectionCursor[gBattlerAttacker] = 0;
    gMoveSelectionCursor[gBattlerAttacker] = 0;

    PREPARE_MON_NICK_BUFFER(gBattleTextBuff1, gBattlerAttacker, *(gBattleStruct->battlerPartyIndexes + gBattlerAttacker))

    gBattleScripting.battler = gBattlerAttacker;
    gBattlescriptCurrInstr = BattleScript_ActionSwitch;

    if (gBattleResults.playerSwitchesCounter < 255) gBattleResults.playerSwitchesCounter++;
}

void HandleAction_UseItem(void) {
    gBattlerAttacker = gBattlerTarget = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    ClearFuryCutterDestinyBondGrudge(gBattlerAttacker);

    gLastUsedItem = gBattleResources->bufferB[gBattlerAttacker][1] | (gBattleResources->bufferB[gBattlerAttacker][2] << 8);

    if (ItemId_GetPocket(gLastUsedItem) == POCKET_POKE_BALLS) {
        gBattlescriptCurrInstr = gBattlescriptsForBallThrow[gLastUsedItem];
    } else if (gLastUsedItem == ITEM_POKE_DOLL || gLastUsedItem == ITEM_FLUFFY_TAIL) {
        gBattlescriptCurrInstr = gBattlescriptsForRunningByItem[0];
    } else if (GetBattlerSide(gBattlerAttacker) == B_SIDE_PLAYER) {
        gBattlescriptCurrInstr = gBattlescriptsForUsingItem[0];
    } else {
        gBattleScripting.battler = gBattlerAttacker;

        switch (*(gBattleStruct->AI_itemType + (gBattlerAttacker >> 1))) {
            case AI_ITEM_FULL_RESTORE:
            case AI_ITEM_HEAL_HP:
                break;
            case AI_ITEM_CURE_CONDITION:
                gBattleCommunication[MULTISTRING_CHOOSER] = AI_HEAL_CONFUSION;
                if (*(gBattleStruct->AI_itemFlags + gBattlerAttacker / 2) & (1 << AI_HEAL_CONFUSION)) {
                    if (*(gBattleStruct->AI_itemFlags + gBattlerAttacker / 2) & 0x3E) gBattleCommunication[MULTISTRING_CHOOSER] = AI_HEAL_SLEEP;
                } else {
                    // Check for other statuses, stopping at first (shouldn't be more than one)
                    while (!(*(gBattleStruct->AI_itemFlags + gBattlerAttacker / 2) & 1)) {
                        *(gBattleStruct->AI_itemFlags + gBattlerAttacker / 2) >>= 1;
                        gBattleCommunication[MULTISTRING_CHOOSER]++;
                        // MULTISTRING_CHOOSER will be either AI_HEAL_PARALYSIS, AI_HEAL_FREEZE,
                        // AI_HEAL_BURN, AI_HEAL_POISON, or AI_HEAL_SLEEP
                    }
                }
                break;
            case AI_ITEM_X_STAT:
                // gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_STAT_ROSE_ITEM;
                // if (*(gBattleStruct->AI_itemFlags + (gBattlerAttacker >> 1)) & (1 << AI_DIRE_HIT))
                // {
                //     gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_USED_DIRE_HIT;
                // }
                // else
                // {
                //     PREPARE_STAT_BUFFER(gBattleTextBuff1, STAT_ATK)
                //     PREPARE_STRING_BUFFER(gBattleTextBuff2, CHAR_X)

                //     while (!((*(gBattleStruct->AI_itemFlags + (gBattlerAttacker >> 1))) & 1))
                //     {
                //         *(gBattleStruct->AI_itemFlags + gBattlerAttacker / 2) >>= 1;
                //         gBattleTextBuff1[2]++;
                //     }

                //     gBattleScripting.animArg1 = gBattleTextBuff1[2] + 14;
                //     gBattleScripting.animArg2 = 0;
                // }
                break;
            case AI_ITEM_GUARD_SPEC:
                // It seems probable that at some point there was a special message for
                // an AI trainer using Guard Spec in a double battle.
                // There isn't now however, and the assignment to 2 below goes out of
                // bounds for gMistUsedStringIds and instead prints "{mon} is getting pumped"
                // from the next table, gFocusEnergyUsedStringIds.
                // In any case this isn't an issue in the retail version, as no trainers
                // are ever given any Guard Spec to use.
#ifndef UBFIX
                if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE)
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MIST_FAILED + 1;
                else
#endif
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_SET_MIST;
                break;
        }

        gBattlescriptCurrInstr = gBattlescriptsForUsingItem[*(gBattleStruct->AI_itemType + gBattlerAttacker / 2)];
    }
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

bool8 TryRunFromBattle(u8 battler) {
    bool8 effect = FALSE;
    u8 holdEffect;
    u8 pyramidMultiplier;
    u8 speedVar;

    if (gBattleMons[battler].item == ITEM_ENIGMA_BERRY)
        holdEffect = gEnigmaBerries[battler].holdEffect;
    else
        holdEffect = ItemId_GetHoldEffect(gBattleMons[battler].item);

    gPotentialItemEffectBattler = battler;

    if (holdEffect == HOLD_EFFECT_SHED_SHELL) {
        gLastUsedItem = gBattleMons[battler].item;
        gRoundStructs[battler].fleeFlag = 1;
        effect++;
    }
#if B_GHOSTS_ESCAPE >= GEN_6
    else if (IS_BATTLER_OF_TYPE(battler, TYPE_GHOST)) {
        effect++;
    }
#endif
    else if (BattlerHasAbility(battler, ABILITY_RUN_AWAY, FALSE)) {
        if (InBattlePyramid()) {
            gBattleStruct->runTries++;
            pyramidMultiplier = GetPyramidRunMultiplier();
            speedVar = (gBattleMons[battler].speed * pyramidMultiplier) / (gBattleMons[BATTLE_OPPOSITE(battler)].speed) + (gBattleStruct->runTries * 30);
            if (speedVar > (Random() & 0xFF)) {
                SetActiveAbilityPopupOverride(ABILITY_RUN_AWAY);
                gRoundStructs[battler].fleeFlag = 2;
                effect++;
            }
        } else {
            SetActiveAbilityPopupOverride(ABILITY_RUN_AWAY);
            gRoundStructs[battler].fleeFlag = 2;
            effect++;
        }
    } else if (gBattleTypeFlags & (BATTLE_TYPE_FRONTIER | BATTLE_TYPE_TRAINER_HILL) && gBattleTypeFlags & BATTLE_TYPE_TRAINER) {
        effect++;
    } else {
        u8 runningFromBattler = BATTLE_OPPOSITE(battler);
        if (!IsBattlerAlive(runningFromBattler)) runningFromBattler |= BIT_FLANK;

        if (InBattlePyramid()) {
            pyramidMultiplier = GetPyramidRunMultiplier();
            speedVar = (gBattleMons[battler].speed * pyramidMultiplier) / (gBattleMons[runningFromBattler].speed) + (gBattleStruct->runTries * 30);
            if (speedVar > (Random() & 0xFF)) effect++;
        }
#ifdef DEBUG_BUILD
        else  // Debug roms can always run
        {
            effect++;
        }
#else
        else if (gBattleMons[battler].speed < gBattleMons[runningFromBattler].speed) {
            speedVar = (gBattleMons[battler].speed * 128) / (gBattleMons[runningFromBattler].speed) + (gBattleStruct->runTries * 30);
            if (speedVar > (Random() & 0xFF)) effect++;
        } else  // same speed or faster
        {
            effect++;
        }
#endif

        gBattleStruct->runTries++;
    }

    if (effect) {
        gCurrentTurnActionNumber = gBattlersCount;
        gBattleOutcome = B_OUTCOME_RAN;
    }

    return effect;
}

void HandleAction_Run(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];

    if (gBattleTypeFlags & (BATTLE_TYPE_LINK | BATTLE_TYPE_RECORDED_LINK)) {
        gCurrentTurnActionNumber = gBattlersCount;

        for (gActiveBattler = 0; gActiveBattler < gBattlersCount; gActiveBattler++) {
            if (GetBattlerSide(gActiveBattler) == B_SIDE_PLAYER) {
                if (gChosenActionByBattler[gActiveBattler] == B_ACTION_RUN) gBattleOutcome |= B_OUTCOME_LOST;
            } else {
                if (gChosenActionByBattler[gActiveBattler] == B_ACTION_RUN) gBattleOutcome |= B_OUTCOME_WON;
            }
        }

        gBattleOutcome |= B_OUTCOME_LINK_BATTLE_RAN;
        gSaveBlock2Ptr->frontier.disableRecordBattle = TRUE;
    } else {
        if (GetBattlerSide(gBattlerAttacker) == B_SIDE_PLAYER) {
            if (!TryRunFromBattle(gBattlerAttacker))  // failed to run away
            {
                ClearFuryCutterDestinyBondGrudge(gBattlerAttacker);
                gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_CANT_ESCAPE_2;
                gBattlescriptCurrInstr = BattleScript_PrintFailedToRunString;
                gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
            }
        } else {
            if (!CanBattlerEscape(gBattlerAttacker)) {
                gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_ATTACKER_CANT_ESCAPE;
                gBattlescriptCurrInstr = BattleScript_PrintFailedToRunString;
                gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
            } else {
                gCurrentTurnActionNumber = gBattlersCount;
                gBattleOutcome = B_OUTCOME_MON_FLED;
            }
        }
    }
}

void HandleAction_WatchesCarefully(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    gBattlescriptCurrInstr = gBattlescriptsForSafariActions[0];
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

void HandleAction_SafariZoneBallThrow(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    gNumSafariBalls--;
    gLastUsedItem = ITEM_SAFARI_BALL;
    gBattlescriptCurrInstr = gBattlescriptsForBallThrow[ITEM_SAFARI_BALL];
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

void HandleAction_ThrowBall(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    gLastUsedItem = gLastThrownBall;
    RemoveBagItem(gLastUsedItem, 1);
    gBattlescriptCurrInstr = BattleScript_BallThrow;
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

void HandleAction_ShowBattleInfo(void) {
    u8 value = 2;
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    VarSet(VAR_BATTLE_CONTROLLER_PLAYER_F, value);

    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    VarSet(VAR_TEMP_SPECIAL_VAR, gActiveBattler);
    gBattlescriptCurrInstr = BattleScript_PrintCantRunFromTrainer;
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

void HandleAction_ShowInGameWiki(void) {
    u8 value = 2;
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    VarSet(VAR_BATTLE_CONTROLLER_PLAYER_F, value);
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    VarSet(VAR_TEMP_SPECIAL_VAR, gActiveBattler);
    gBattlescriptCurrInstr = BattleScript_PrintCantRunFromTrainer;
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

void HandleAction_ThrowPokeblock(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;
    gBattleCommunication[MULTISTRING_CHOOSER] = gBattleResources->bufferB[gBattlerAttacker][1] - 1;
    gLastUsedItem = gBattleResources->bufferB[gBattlerAttacker][2];

    if (gBattleResults.pokeblockThrows < 0xFF) gBattleResults.pokeblockThrows++;
    if (gBattleStruct->safariPkblThrowCounter < 3) gBattleStruct->safariPkblThrowCounter++;
    if (gBattleStruct->safariEscapeFactor > 1) {
// BUG: safariEscapeFactor can become 0 below. This causes the pokeblock throw glitch.
#ifdef BUGFIX
        if (gBattleStruct->safariEscapeFactor <= sPkblToEscapeFactor[gBattleStruct->safariPkblThrowCounter][gBattleCommunication[MULTISTRING_CHOOSER]])
#else
        if (gBattleStruct->safariEscapeFactor < sPkblToEscapeFactor[gBattleStruct->safariPkblThrowCounter][gBattleCommunication[MULTISTRING_CHOOSER]])
#endif
            gBattleStruct->safariEscapeFactor = 1;
        else
            gBattleStruct->safariEscapeFactor -= sPkblToEscapeFactor[gBattleStruct->safariPkblThrowCounter][gBattleCommunication[MULTISTRING_CHOOSER]];
    }

    gBattlescriptCurrInstr = gBattlescriptsForSafariActions[2];
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

void HandleAction_GoNear(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;

    gBattleStruct->safariCatchFactor += sGoNearCounterToCatchFactor[gBattleStruct->safariGoNearCounter];
    if (gBattleStruct->safariCatchFactor > 20) gBattleStruct->safariCatchFactor = 20;

    gBattleStruct->safariEscapeFactor += sGoNearCounterToEscapeFactor[gBattleStruct->safariGoNearCounter];
    if (gBattleStruct->safariEscapeFactor > 20) gBattleStruct->safariEscapeFactor = 20;

    if (gBattleStruct->safariGoNearCounter < 3) {
        gBattleStruct->safariGoNearCounter++;
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_CREPT_CLOSER;
    } else {
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_CANT_GET_CLOSER;
    }
    gBattlescriptCurrInstr = gBattlescriptsForSafariActions[1];
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
}

void HandleAction_SafariZoneRun(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    PlaySE(SE_FLEE);
    gCurrentTurnActionNumber = gBattlersCount;
    gBattleOutcome = B_OUTCOME_RAN;
}

void HandleAction_WallyBallThrow(void) {
    gBattlerAttacker = gBattlerByTurnOrder[gCurrentTurnActionNumber];
    gBattle_BG0_X = 0;
    gBattle_BG0_Y = 0;

    PREPARE_MON_NICK_BUFFER(gBattleTextBuff1, gBattlerAttacker, gBattlerPartyIndexes[gBattlerAttacker])

    gBattlescriptCurrInstr = gBattlescriptsForSafariActions[3];
    gCurrentActionFuncId = B_ACTION_EXEC_SCRIPT;
    gActionsByTurnOrder[1] = B_ACTION_FINISHED;
}

void ClearMiscTurnFlags() {
    gHitMarker &= ~(HITMARKER_DESTINYBOND | HITMARKER_IGNORE_SUBSTITUTE | HITMARKER_ATTACKSTRING_PRINTED | HITMARKER_NO_PPDEDUCT | HITMARKER_IGNORE_SAFEGUARD |
                    HITMARKER_PASSIVE_DAMAGE | HITMARKER_OBEYS | HITMARKER_x10 | HITMARKER_SYNCHRONISE_EFFECT | HITMARKER_CHARGING | HITMARKER_MYCELIUM_MIGHT |
                    HITMARKER_IGNORE_DISGUISE | HITMARKER_NO_ATTACKSTRING | HITMARKER_MOLD_BREAKER);

    gCurrentMove = 0;
    gHpDealt = 0;
    gBattleMoveDamage = 0;
    gMoveResultFlags = 0;
    gBattleScripting.animTurn = 0;
    gBattleScripting.animTargetsHit = 0;
    gBattleStruct->dynamicMoveType = 0;
    gBattleScripting.moveendState = 0;
    gBattleScripting.abilityLoopCounter = 0;
    gBattleCommunication[3] = 0;
    gBattleCommunication[4] = 0;
    gBattleScripting.multihitMoveEffect = 0;
    gBattleResources->battleScriptsStack->size = 0;
    gBattleScripting.acceleratedTwoTurn = 0;
    gBattleScripting.usingExtraMove = FALSE;
    gChosenMove = MOVE_NONE;
    gSwapDamageCategory = FALSE;
}

void HandleAction_TryFinish(void) {
    gCritRoll = CRIT_ROLL_ONLY_IF_GUARANTEED;

    if (TryPerformExtraAction()) return;

    gProcessingExtraAttacks = FALSE;

    if (gDelayedTurnActionId != B_ACTION_FINISHED) {
        ClearMiscTurnFlags();
        gCurrentActionFuncId = gDelayedTurnActionId;
        gDelayedTurnActionId = B_ACTION_FINISHED;
        return;
    }

    if (!HandleFaintedMonActions()) {
        gBattleStruct->faintedActionsState = 0;
        gCurrentActionFuncId = B_ACTION_FINISHED;
    }
}

int TryPerformExtraAction() {
    gProcessingSwitch = FALSE;
    gProcessingExtraAttacks = FALSE;

    while (gQueuedAttackCount) {
        gQueuedExtraAttackData[0] = gQueuedExtraAttackData[gQueuedAttackCount--];
        FILTER(IsBattlerAlive(gQueuedExtraAttackData[0].attacker) ||
               ((gQueuedExtraAttackData[0].ability || gQueuedExtraAttackData[0].skill) &&
                gBattleMoves[gQueuedExtraAttackData[0].move].effect == EFFECT_EXPLOSION))
        ClearMiscTurnFlags();
        gProcessingExtraAttacks = TRUE;
        gCurrentActionFuncId = B_ACTION_USE_MOVE;
        return TRUE;
    }

    if (!gBattleStruct->canProcessSwitches) return FALSE;

    while (gQueuedSwitchCount) {
        gQueuedSwitchData[0] = gQueuedSwitchData[gQueuedSwitchCount--];
        int switching = gQueuedSwitchData[0].switchingBattler;
        FILTER(IsBattlerAlive(switching) ||
               (gQueuedSwitchData[0].cause == SWITCH_MOVE && gBattleMoves[gQueuedSwitchData[0].move].effect == EFFECT_HEALING_WISH))
        int source = gQueuedSwitchData[0].sourceBattler;
        switch (gQueuedSwitchData[0].cause) {
            case SWITCH_ITEM:
                FILTER(gBattleMons[source].item == gQueuedSwitchData[0].item)
                FILTER_NOT(IsItemNegated(source))
                FILTER_NOT(IsUnnerveAbilityOnOpposingSide(source))
                break;

            case SWITCH_ABILITY:
                AbilityEnum ability = gQueuedSwitchData[0].ability.id;
                FILTER(BattlerHasAbility(source, ability, FALSE))
                if (gQueuedSwitchData[0].ability.setAbilityState) {
                    if (GetAbilityState(source, ability)) {
                        continue;
                    } else {
                        SetAbilityState(source, ability, TRUE);
                    }
                }
                break;
        }
        FILTER(CanBattlerSwitch(switching))
        gProcessingSwitch = TRUE;
        gCurrentActionFuncId = B_ACTION_SWITCH;
        return TRUE;
    }

    return FALSE;
}

void TryPreemptiveActions() {
    int battler = gBattlerByTurnOrder[gCurrentTurnActionNumber];

    for (u8 opponent = GetOppositeSide(battler); opponent < gBattlersCount; opponent += 2) {
        FILTER(IsBattlerAlive(opponent))
        ON_ABILITY(opponent, TRUE, gAbilities[ability].onPreemptAction, gAbilities[ability].onPreemptAction(opponent, ability, battler))
    }

    // Hell mode skills reacting to a switch out, they queue a move like Pursuit
    if (gCurrentActionFuncId == B_ACTION_SWITCH && IsBattlerAlive(battler)) {
        SkillEvent event = {.kind = SKILL_EVENT_SWITCH_OUT, .battler = battler, .other = MAX_BATTLERS_COUNT};
        ON_SKILL(skill->events & SKILL_EVENT_BIT(SKILL_EVENT_SWITCH_OUT), skill->onEvent(skillId, &event))
    }

    if (gQueuedAttackCount) {
        gDelayedTurnActionId = gCurrentActionFuncId;
        gCurrentActionFuncId = B_ACTION_USE_MOVE;
        gQueuedExtraAttackData[0] = gQueuedExtraAttackData[gQueuedAttackCount--];
        gProcessingExtraAttacks = TRUE;
    }
}

void HandleAction_NothingIsFainted(void) {
    gCurrentTurnActionNumber++;
    RecalculateMoveOrder(gCurrentTurnActionNumber, FALSE);
    if (gCurrentTurnActionNumber < gBattlersCount)
        gCurrentActionFuncId = gActionsByTurnOrder[gCurrentTurnActionNumber];
    else
        gCurrentActionFuncId = B_ACTION_FINISHED;
    ClearMiscTurnFlags();
    TryPreemptiveActions();
}

void HandleAction_ActionFinished(void) {
    gBattleStruct->monToSwitchIntoId[gBattlerByTurnOrder[gCurrentTurnActionNumber]] = 6;
    gCurrentTurnActionNumber++;
    RecalculateMoveOrder(gCurrentTurnActionNumber, FALSE);
    if (gCurrentTurnActionNumber < gBattlersCount)
        gCurrentActionFuncId = gActionsByTurnOrder[gCurrentTurnActionNumber];
    else
        gCurrentActionFuncId = B_ACTION_FINISHED;
    TurnStructsClear();
    gLastLandedMoves[gBattlerAttacker] = 0;
    gLastHitByType[gBattlerAttacker] = 0;
    ClearMiscTurnFlags();
    TryPreemptiveActions();
}

// percent in UQ_4_12 format
const u16 gPercentToModifier[] = {
    UQ_4_12(0.00),  // 0
    UQ_4_12(0.01),  // 1
    UQ_4_12(0.02),  // 2
    UQ_4_12(0.03),  // 3
    UQ_4_12(0.04),  // 4
    UQ_4_12(0.05),  // 5
    UQ_4_12(0.06),  // 6
    UQ_4_12(0.07),  // 7
    UQ_4_12(0.08),  // 8
    UQ_4_12(0.09),  // 9
    UQ_4_12(0.10),  // 10
    UQ_4_12(0.11),  // 11
    UQ_4_12(0.12),  // 12
    UQ_4_12(0.13),  // 13
    UQ_4_12(0.14),  // 14
    UQ_4_12(0.15),  // 15
    UQ_4_12(0.16),  // 16
    UQ_4_12(0.17),  // 17
    UQ_4_12(0.18),  // 18
    UQ_4_12(0.19),  // 19
    UQ_4_12(0.20),  // 20
    UQ_4_12(0.21),  // 21
    UQ_4_12(0.22),  // 22
    UQ_4_12(0.23),  // 23
    UQ_4_12(0.24),  // 24
    UQ_4_12(0.25),  // 25
    UQ_4_12(0.26),  // 26
    UQ_4_12(0.27),  // 27
    UQ_4_12(0.28),  // 28
    UQ_4_12(0.29),  // 29
    UQ_4_12(0.30),  // 30
    UQ_4_12(0.31),  // 31
    UQ_4_12(0.32),  // 32
    UQ_4_12(0.33),  // 33
    UQ_4_12(0.34),  // 34
    UQ_4_12(0.35),  // 35
    UQ_4_12(0.36),  // 36
    UQ_4_12(0.37),  // 37
    UQ_4_12(0.38),  // 38
    UQ_4_12(0.39),  // 39
    UQ_4_12(0.40),  // 40
    UQ_4_12(0.41),  // 41
    UQ_4_12(0.42),  // 42
    UQ_4_12(0.43),  // 43
    UQ_4_12(0.44),  // 44
    UQ_4_12(0.45),  // 45
    UQ_4_12(0.46),  // 46
    UQ_4_12(0.47),  // 47
    UQ_4_12(0.48),  // 48
    UQ_4_12(0.49),  // 49
    UQ_4_12(0.50),  // 50
    UQ_4_12(0.51),  // 51
    UQ_4_12(0.52),  // 52
    UQ_4_12(0.53),  // 53
    UQ_4_12(0.54),  // 54
    UQ_4_12(0.55),  // 55
    UQ_4_12(0.56),  // 56
    UQ_4_12(0.57),  // 57
    UQ_4_12(0.58),  // 58
    UQ_4_12(0.59),  // 59
    UQ_4_12(0.60),  // 60
    UQ_4_12(0.61),  // 61
    UQ_4_12(0.62),  // 62
    UQ_4_12(0.63),  // 63
    UQ_4_12(0.64),  // 64
    UQ_4_12(0.65),  // 65
    UQ_4_12(0.66),  // 66
    UQ_4_12(0.67),  // 67
    UQ_4_12(0.68),  // 68
    UQ_4_12(0.69),  // 69
    UQ_4_12(0.70),  // 70
    UQ_4_12(0.71),  // 71
    UQ_4_12(0.72),  // 72
    UQ_4_12(0.73),  // 73
    UQ_4_12(0.74),  // 74
    UQ_4_12(0.75),  // 75
    UQ_4_12(0.76),  // 76
    UQ_4_12(0.77),  // 77
    UQ_4_12(0.78),  // 78
    UQ_4_12(0.79),  // 79
    UQ_4_12(0.80),  // 80
    UQ_4_12(0.81),  // 81
    UQ_4_12(0.82),  // 82
    UQ_4_12(0.83),  // 83
    UQ_4_12(0.84),  // 84
    UQ_4_12(0.85),  // 85
    UQ_4_12(0.86),  // 86
    UQ_4_12(0.87),  // 87
    UQ_4_12(0.88),  // 88
    UQ_4_12(0.89),  // 89
    UQ_4_12(0.90),  // 90
    UQ_4_12(0.91),  // 91
    UQ_4_12(0.92),  // 92
    UQ_4_12(0.93),  // 93
    UQ_4_12(0.94),  // 94
    UQ_4_12(0.95),  // 95
    UQ_4_12(0.96),  // 96
    UQ_4_12(0.97),  // 97
    UQ_4_12(0.98),  // 98
    UQ_4_12(0.99),  // 99
    UQ_4_12(1.00),  // 100
};

#define X UQ_4_12

static const u16 sTypeEffectivenessTable[NUMBER_OF_MON_TYPES][NUMBER_OF_MON_TYPES] = {
    //   normal  fight   flying  poison  ground  rock    bug     ghost   steel   mystery fire    water   grass  electric psychic ice     dragon  dark    fairy
    //   stellar
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(0.0), X(0.5), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // normal
    {X(2.0), X(1.0), X(0.5), X(0.5), X(1.0), X(2.0), X(0.5), X(0.0), X(2.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(2.0), X(1.0), X(2.0), X(0.5), X(1.0)},  // fight
    {X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(0.5), X(2.0), X(1.0), X(0.5), X(1.0),
     X(1.0), X(1.0), X(2.0), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // flying
    {X(1.0), X(1.0), X(1.0), X(0.5), X(0.5), X(0.5), X(1.0), X(0.5), X(0.0), X(1.0),
     X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0)},  // poison
    {X(1.0), X(1.0), X(0.0), X(2.0), X(1.0), X(2.0), X(0.5), X(1.0), X(2.0), X(1.0),
     X(2.0), X(1.0), X(0.5), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // ground
    {X(1.0), X(0.5), X(2.0), X(1.0), X(0.5), X(1.0), X(2.0), X(1.0), X(0.5), X(1.0),
     X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // rock
    {X(1.0), X(0.5), X(0.5), X(0.5), X(1.0), X(1.0), X(1.0), X(0.5), X(0.5), X(1.0),
     X(0.5), X(1.0), X(2.0), X(1.0), X(2.0), X(1.0), X(1.0), X(2.0), X(0.5), X(1.0)},  // bug
    {X(0.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0)},  // ghost
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(0.5), X(1.0),
     X(0.5), X(0.5), X(1.0), X(0.5), X(1.0), X(2.0), X(1.0), X(1.0), X(2.0), X(1.0)},  // steel
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // mystery
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(2.0), X(1.0), X(2.0), X(1.0),
     X(0.5), X(0.5), X(2.0), X(1.0), X(1.0), X(2.0), X(0.5), X(1.0), X(1.0), X(1.0)},  // fire
    {X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0),
     X(2.0), X(0.5), X(0.5), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0)},  // water
    {X(1.0), X(1.0), X(0.5), X(0.5), X(2.0), X(2.0), X(0.5), X(1.0), X(0.5), X(1.0),
     X(0.5), X(2.0), X(0.5), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0)},  // grass
    {X(1.0), X(1.0), X(2.0), X(1.0), X(0.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0),
     X(1.0), X(2.0), X(0.5), X(0.5), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0)},  // electric
    {X(1.0), X(2.0), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(0.0), X(1.0), X(1.0)},  // psychic
    {X(1.0), X(1.0), X(2.0), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0),
     X(0.5), X(0.5), X(2.0), X(1.0), X(1.0), X(0.5), X(2.0), X(1.0), X(1.0), X(1.0)},  // ice
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(0.0), X(1.0)},  // dragon
    {X(1.0), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(0.5), X(0.5), X(1.0)},  // dark
    {X(1.0), X(2.0), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0),
     X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(2.0), X(1.0), X(1.0)},  // fairy
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0)},  // stellar
};

static const u16 sInverseTypeEffectivenessTable[NUMBER_OF_MON_TYPES][NUMBER_OF_MON_TYPES] = {
    //   normal  fight   flying  poison  ground  rock    bug     ghost   steel   mystery fire    water   grass  electric psychic ice     dragon  dark    fairy
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(2.0), X(2.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // normal
    {X(0.5), X(1.0), X(2.0), X(2.0), X(1.0), X(0.5), X(2.0), X(2.0), X(0.5), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(0.5), X(1.0), X(0.5), X(2.0), X(1.0)},  // fight
    {X(1.0), X(0.5), X(1.0), X(1.0), X(1.0), X(2.0), X(0.5), X(1.0), X(2.0), X(1.0),
     X(1.0), X(1.0), X(0.5), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // flying
    {X(1.0), X(1.0), X(1.0), X(2.0), X(2.0), X(2.0), X(1.0), X(2.0), X(2.0), X(1.0),
     X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0)},  // poison
    {X(1.0), X(1.0), X(2.0), X(0.5), X(1.0), X(0.5), X(2.0), X(1.0), X(0.5), X(1.0),
     X(0.5), X(1.0), X(2.0), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // ground
    {X(1.0), X(2.0), X(0.5), X(1.0), X(2.0), X(1.0), X(0.5), X(1.0), X(2.0), X(1.0),
     X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0)},  // rock
    {X(1.0), X(2.0), X(2.0), X(2.0), X(1.0), X(1.0), X(1.0), X(2.0), X(2.0), X(1.0),
     X(2.0), X(1.0), X(0.5), X(1.0), X(0.5), X(1.0), X(1.0), X(0.5), X(2.0), X(1.0)},  // bug
    {X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0)},  // ghost
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(2.0), X(1.0),
     X(2.0), X(2.0), X(1.0), X(2.0), X(1.0), X(0.5), X(1.0), X(1.0), X(0.5), X(1.0)},  // steel
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0)},  // mystery
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(0.5), X(1.0), X(0.5), X(1.0),
     X(2.0), X(2.0), X(0.5), X(1.0), X(1.0), X(0.5), X(2.0), X(1.0), X(1.0), X(1.0)},  // fire
    {X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0),
     X(0.5), X(2.0), X(2.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0)},  // water
    {X(1.0), X(1.0), X(2.0), X(2.0), X(0.5), X(0.5), X(2.0), X(1.0), X(2.0), X(1.0),
     X(2.0), X(0.5), X(2.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0)},  // grass
    {X(1.0), X(1.0), X(0.5), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0),
     X(1.0), X(0.5), X(2.0), X(2.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0)},  // electric
    {X(1.0), X(0.5), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0), X(2.0), X(1.0), X(1.0)},  // psychic
    {X(1.0), X(1.0), X(0.5), X(1.0), X(0.5), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0),
     X(2.0), X(2.0), X(0.5), X(1.0), X(1.0), X(2.0), X(0.5), X(1.0), X(1.0), X(1.0)},  // ice
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(2.0), X(1.0)},  // dragon
    {X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(1.0), X(1.0), X(2.0), X(2.0), X(1.0)},  // dark
    {X(1.0), X(0.5), X(1.0), X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(2.0), X(1.0),
     X(2.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5), X(0.5), X(1.0), X(1.0)},  // fairy
    {X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0),
     X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(1.0), X(0.5)},  // stellar
};

#undef X

// code
u8 GetBattlerForBattleScript(u8 caseId) {
    u8 ret = 0;
    switch (caseId) {
        case BS_TARGET:
            ret = gBattlerTarget;
            break;
        case BS_CHOOSE_FAINTED_MON:
        case BS_ATTACKER:
            ret = gBattlerAttacker;
            break;
        case BS_EFFECT_BATTLER:
            ret = gEffectBattler;
            break;
        case BS_BATTLER_0:
            ret = 0;
            break;
        case BS_SCRIPTING:
            ret = gBattleScripting.battler;
            break;
        case BS_FAINTED:
            ret = gBattlerFainted;
            break;
        case 5:
            ret = gBattlerFainted;
            break;
        case 4:
        case 6:
        case 8:
        case 9:
        case BS_PLAYER1:
            ret = GetBattlerAtPosition(B_POSITION_PLAYER_LEFT);
            break;
        case BS_OPPONENT1:
            ret = GetBattlerAtPosition(B_POSITION_OPPONENT_LEFT);
            break;
        case BS_PLAYER2:
            ret = GetBattlerAtPosition(B_POSITION_PLAYER_RIGHT);
            break;
        case BS_OPPONENT2:
            ret = GetBattlerAtPosition(B_POSITION_OPPONENT_RIGHT);
            break;
        case BS_ABILITY_BATTLER:
            ret = gBattlerAbility;
            break;
        case BS_ABILITY_PARTNER:
            ret = BATTLE_PARTNER(gBattlerAbility);
            break;
        case BS_TARGET_PARTNER:
            ret = BATTLE_PARTNER(gBattlerTarget);
            break;
        case BS_ATTACKER_PARTNER:
            ret = BATTLE_PARTNER(gBattlerAttacker);
            break;
        case BS_STACK_1:
            ret = gStackBattler1;
            break;
        case BS_STACK_2:
            ret = gStackBattler2;
            break;
        case BS_STACK_3:
            ret = gStackBattler3;
            break;
        case BS_STACK_4:
            ret = gStackBattler4;
            break;
    }
    return ret;
}

void MarkAllBattlersForControllerExec(void)  // unused
{
    int i;

    if (gBattleTypeFlags & BATTLE_TYPE_LINK) {
        for (i = 0; i < gBattlersCount; i++) gBattleControllerExecFlags |= (1 << i) << (32 - MAX_BATTLERS_COUNT);
    } else {
        for (i = 0; i < gBattlersCount; i++) gBattleControllerExecFlags |= 1 << i;
    }
}

bool32 IsBattlerMarkedForControllerExec(u8 battlerId) {
    if (gBattleTypeFlags & BATTLE_TYPE_LINK)
        return (gBattleControllerExecFlags & ((1 << battlerId) << 0x1C)) != 0;
    else
        return (gBattleControllerExecFlags & (1 << battlerId)) != 0;
}

void MarkBattlerForControllerExec(u8 battlerId) {
    if (gBattleTypeFlags & BATTLE_TYPE_LINK)
        gBattleControllerExecFlags |= (1 << battlerId) << (32 - MAX_BATTLERS_COUNT);
    else
        gBattleControllerExecFlags |= 1 << battlerId;
}

void MarkBattlerReceivedLinkData(u8 battlerId) {
    s32 i;

    for (i = 0; i < GetLinkPlayerCount(); i++) gBattleControllerExecFlags |= (1 << battlerId) << (i << 2);

    gBattleControllerExecFlags &= ~(0x10000000 << battlerId);
}

void CancelMultiTurnMoves(u8 battler) {
    int i;
    for (i = 0; i < gBattlersCount; i++) {
        FILTER(gVolatileStructs[i].skyDropped && gVolatileStructs[battler].skyDroppedBy == battler)
        gVolatileStructs[i].shouldClearSkyDrop = TRUE;
    }
    gBattleMons[battler].status2 &= ~(STATUS2_MULTIPLETURNS);
    gBattleMons[battler].status2 &= ~(STATUS2_LOCK_CONFUSE);
    gBattleMons[battler].status2 &= ~(STATUS2_UPROAR);
    gBattleMons[battler].status2 &= ~(STATUS2_BIDE);

    if (!gVolatileStructs[battler].skyDropped) gStatuses3[battler] &= ~STATUS3_SEMI_INVULNERABLE;

    gVolatileStructs[battler].rolloutCounter = 0;
    gVolatileStructs[battler].furyCutterCounter = 0;
}

bool8 WasUnableToUseMove(u8 battler) {
    if (gRoundStructs[battler].prlzImmobility || gRoundStructs[battler].usedImprisonedMove || gRoundStructs[battler].loveImmobility ||
        gRoundStructs[battler].usedDisabledMove || gRoundStructs[battler].usedTauntedMove || gRoundStructs[battler].usedGravityPreventedMove ||
        gRoundStructs[battler].usedHealBlockedMove || gRoundStructs[battler].flag2Unknown || gRoundStructs[battler].flinchImmobility ||
        gRoundStructs[battler].powderSelfDmg || gRoundStructs[battler].usedThroatChopPreventedMove)
        return TRUE;
    else
        return FALSE;
}

void PrepareStringBattle(u16 stringId, u8 battler) {
    int hasContrary;

    hasContrary = BATTLER_HAS_ABILITY(battler, ABILITY_CONTRARY);

    // Overwrite
    if (VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_1) != 0) {
        stringId = VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_1);
        VarSet(VAR_TEMP_BATTLE_STRING_OVERWRITE_1, 0);
    } else if (VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_2) != 0) {
        stringId = VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_2);
        VarSet(VAR_TEMP_BATTLE_STRING_OVERWRITE_2, 0);
    } else if (VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_3) != 0) {
        stringId = VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_3);
        VarSet(VAR_TEMP_BATTLE_STRING_OVERWRITE_3, 0);
    } else if (VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_4) != 0) {
        stringId = VarGet(VAR_TEMP_BATTLE_STRING_OVERWRITE_4);
        VarSet(VAR_TEMP_BATTLE_STRING_OVERWRITE_4, 0);
    }

    // Support for Contrary ability.
    // If a move attempted to raise stat - print "won't increase".
    // If a move attempted to lower stat - print "won't decrease".
    if (stringId == STRINGID_STATSWONTDECREASE && !gBattleScripting.statChanger.goesDown)
        stringId = STRINGID_STATSWONTINCREASE;
    else if (stringId == STRINGID_STATSWONTINCREASE && gBattleScripting.statChanger.goesDown)
        stringId = STRINGID_STATSWONTDECREASE;
    else if (stringId == STRINGID_STATSWONTDECREASE2 && hasContrary)
        stringId = STRINGID_STATSWONTINCREASE2;
    else if (stringId == STRINGID_STATSWONTINCREASE2 && hasContrary)
        stringId = STRINGID_STATSWONTDECREASE2;
    else if (stringId == STRINGID_DEFENDERSSTATFELL && GetBattlerSide(gTurnStructs[gBattlerTarget].changedStatsBattlerId) != GetBattlerSide(gBattlerTarget)) {
        StatChanger currentStatChanger = gBattleScripting.statChanger;
        int any = FALSE;
        if (IsBattlerAlive(gBattlerTarget)) {
            ON_ABILITY(
                gBattlerTarget,
                FALSE,
                gAbilities[ability].onStatLowered && IsApplyOnFlagAppropriate(gBattlerTarget, gBattlerTarget, gAbilities[ability].onStatLoweredFor),
                gStackBattler1 = gBattlerTarget;
                if (gAbilities[ability].onStatLowered(gBattlerTarget)) {
                    gBattleScripting.abilityPopupOverwrite = ability;
                    BattleScriptCall(BattleScript_AbilityPopUpStack);
                    any = TRUE;
                })
        }
        int partner = BATTLE_PARTNER(gBattlerTarget);
        if (IsBattlerAlive(partner)) {
            ON_ABILITY(
                partner,
                FALSE,
                gAbilities[ability].onStatLowered && IsApplyOnFlagAppropriate(gBattlerTarget, partner, gAbilities[ability].onStatLoweredFor),
                gStackBattler1 = partner;
                if (gAbilities[ability].onStatLowered(partner)) {
                    gBattleScripting.abilityPopupOverwrite = ability;
                    BattleScriptCall(BattleScript_AbilityPopUpStack);
                    any = TRUE;
                })
        }

        if (any) {
            // EmitPrintString needs statChanger to be correct for printing the string, so queue a stack restoration to be completed after the string is
            // printed.
            BattleScriptCall(BattleScript_RestoreStackState);
            gBattleScripting.statChanger = currentStatChanger;
        }
    }

    // Hell mode skills reacting to a stat stage change, the same way as Defiant above
    if (stringId == STRINGID_ATTACKERSSTATROSE || stringId == STRINGID_DEFENDERSSTATROSE || stringId == STRINGID_ATTACKERSSTATFELL ||
        stringId == STRINGID_DEFENDERSSTATFELL) {
        bool8 onAttacker = stringId == STRINGID_ATTACKERSSTATROSE || stringId == STRINGID_ATTACKERSSTATFELL;
        bool8 up = stringId == STRINGID_ATTACKERSSTATROSE || stringId == STRINGID_DEFENDERSSTATROSE;
        StatChanger currentStatChanger = gBattleScripting.statChanger;
        SkillEvent event = {
            .kind = SKILL_EVENT_STAT_CHANGE,
            .battler = onAttacker ? gBattlerAttacker : gBattlerTarget,
            .other = onAttacker ? MAX_BATTLERS_COUNT : gBattlerAttacker,
            .stat = currentStatChanger.statId,
            .change = up ? 1 : -1,
        };
        int any = FALSE;
        if (IsBattlerAlive(event.battler)) {
            ON_SKILL(skill->events & SKILL_EVENT_BIT(SKILL_EVENT_STAT_CHANGE), any |= skill->onEvent(skillId, &event))
        }
        if (any) {
            BattleScriptCall(BattleScript_RestoreStackState);
            gBattleScripting.statChanger = currentStatChanger;
        }
    }

    gActiveBattler = battler;
    if (gActiveBattler >= gBattlersCount) gActiveBattler = 0;
    BtlController_EmitPrintString(0, stringId);
    MarkBattlerForControllerExec(gActiveBattler);
}

void ResetSentPokesToOpponentValue(void) {
    s32 i;
    u32 bits = 0;

    gSentPokesToOpponent[0] = 0;
    gSentPokesToOpponent[1] = 0;

    for (i = 0; i < gBattlersCount; i += 2) bits |= gBitTable[gBattlerPartyIndexes[i]];

    for (i = 1; i < gBattlersCount; i += 2) gSentPokesToOpponent[(i & BIT_FLANK) >> 1] = bits;
}

void OpponentSwitchInResetSentPokesToOpponentValue(u8 battler) {
    s32 i = 0;
    u32 bits = 0;

    if (GetBattlerSide(battler) == B_SIDE_OPPONENT) {
        u8 flank = ((battler & BIT_FLANK) >> 1);
        gSentPokesToOpponent[flank] = 0;

        for (i = 0; i < gBattlersCount; i += 2) {
            if (!(gAbsentBattlerFlags & 1 << i)) bits |= gBitTable[gBattlerPartyIndexes[i]];
        }

        gSentPokesToOpponent[flank] = bits;
    }
}

void UpdateSentPokesToOpponentValue(u8 battler) {
    if (GetBattlerSide(battler) == B_SIDE_OPPONENT) {
        OpponentSwitchInResetSentPokesToOpponentValue(battler);
    } else {
        s32 i;
        for (i = 1; i < gBattlersCount; i++) gSentPokesToOpponent[(i & BIT_FLANK) >> 1] |= gBitTable[gBattlerPartyIndexes[battler]];
    }
}

void BattleScriptPush(const u8* bsPtr) {
    gBattleResources->battleScriptsStack->ptr[gBattleResources->battleScriptsStack->size++] = bsPtr;
    BattleScriptSaveCurrentStackData();
}

void BattleScriptSaveCurrentStackData() {
    struct SavedStackData savedStackData = {
        .abilityOverride = gBattleScripting.abilityPopupOverwrite,
        .multistringChooser = gBattleCommunication[MULTISTRING_CHOOSER],
        .stackBattler1 = gStackBattler1,
        .stackBattler2 = gStackBattler2,
        .stackBattler3 = gStackBattler3,
        .stackBattler4 = gStackBattler4,
        .statChanger = gBattleScripting.statChanger.value,
    };
    gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size] = savedStackData;
}

void BattleScriptPushCursor() { BattleScriptPush(gBattlescriptCurrInstr); }

void BattleScriptCall(const u8* command) {
    BattleScriptPushCursor();
    gBattlescriptCurrInstr = command;
}

void BattleScriptPop(void) {
    gBattlescriptCurrInstr = gBattleResources->battleScriptsStack->ptr[--gBattleResources->battleScriptsStack->size];
    ReadActiveScriptInitialStackState();
}

void ReadActiveScriptInitialStackState() {
    struct SavedStackData* data = &gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size];
    gBattleScripting.abilityPopupOverwrite = data->abilityOverride;
    gBattleCommunication[MULTISTRING_CHOOSER] = data->multistringChooser;
    gStackBattler1 = data->stackBattler1;
    gStackBattler2 = data->stackBattler2;
    gStackBattler3 = data->stackBattler3;
    gStackBattler4 = data->stackBattler4;
    gBattleScripting.statChanger.value = data->statChanger;
}

void SetActiveStatChanger(int stat, s8 change) {
    SetStatChanger(stat, change);
    gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size].statChanger = gBattleScripting.statChanger.value;
}

void SetActiveMultistringChooser(u8 messageId) {
    gBattleCommunication[MULTISTRING_CHOOSER] = messageId;
    gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size].multistringChooser = messageId;
}

void SetActiveAbilityPopupOverride(u16 abilityPopupOverride) {
    gBattleScripting.abilityPopupOverwrite = abilityPopupOverride;
    gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size].abilityOverride = abilityPopupOverride;
}

void SetActiveStackBattler(u8 battler, u8 number) {
    switch (number) {
        case 1:
            gStackBattler1 = battler;
            gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size].stackBattler1 = battler;
            return;
        case 2:
            gStackBattler2 = battler;
            gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size].stackBattler2 = battler;
            return;
        case 3:
            gStackBattler3 = battler;
            gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size].stackBattler3 = battler;
            return;
        case 4:
            gStackBattler4 = battler;
            gBattleResources->battleScriptsStack->savedStackData[gBattleResources->battleScriptsStack->size].stackBattler4 = battler;
            return;
    }
}

bool32 IsGravityPreventingMove(u32 move) {
    if (!IsGravityActive()) return FALSE;

    switch (move) {
        case MOVE_BOUNCE:
        case MOVE_FLY:
        case MOVE_FLYING_PRESS:
        case MOVE_HIGH_JUMP_KICK:
        case MOVE_JUMP_KICK:
        case MOVE_MAGNET_RISE:
        case MOVE_SKY_DROP:
        case MOVE_SPLASH:
        case MOVE_TELEKINESIS:
        case MOVE_FLOATY_FALL:
        case MOVE_SEISMIC_TOSS:
            return TRUE;
        default:
            return FALSE;
    }
}

bool32 IsHealBlockPreventingMove(u8 battler, u32 move) {
    if (!(gStatuses3[battler] & STATUS3_HEAL_BLOCK) && !IsAbilityOnOpposingSide(battler, ABILITY_PERMANENCE)) return FALSE;

    return IsHealingMoveEffect(gBattleMoves[move].effect) && gBattleMoves[move].split == SPLIT_STATUS;
}

static bool32 IsBelchPreventingMove(u32 battler, u32 move) {
    if (gBattleMoves[move].effect != EFFECT_BELCH) return FALSE;

    if (gBattleStruct->ateBerry[battler & BIT_SIDE] & gBitTable[gBattlerPartyIndexes[battler]]) return FALSE;

    return ItemId_GetPocket(gBattleMons[battler].item) != POCKET_BERRIES || IsUnnerveAbilityOnOpposingSide(battler);
}

u8 TrySetCantSelectMoveBattleScript(void) {
    u32 limitations = 0;
    u8 moveId = gBattleResources->bufferB[gActiveBattler][2] & ~(RET_MEGA_EVOLUTION);
    u32 move = gBattleMons[gActiveBattler].moves[moveId];
    u32 holdEffect = GetBattlerHoldEffect(gActiveBattler, TRUE);
    u16* choicedMove = &gBattleStruct->choicedMove[gActiveBattler];

    if (gVolatileStructs[gActiveBattler].disabledMove == move && move != MOVE_NONE) {
        gBattleScripting.battler = gActiveBattler;
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingDisabledMoveInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingDisabledMove;
            limitations++;
        }
    } else if (gBattleMoves[move].split == SPLIT_STATUS && getMonotypeChampType() == TYPE_FIGHTING && GetBattlerSide(gActiveBattler) == B_SIDE_PLAYER) {
        gBattleScripting.battler = gActiveBattler;
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingDisabledMoveInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingDisabledMove;
            limitations++;
        }
    }

    if (move == gLastMoves[gActiveBattler] && move != MOVE_STRUGGLE && (gBattleMons[gActiveBattler].status2 & STATUS2_TORMENT)) {
        CancelMultiTurnMoves(gActiveBattler);
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingTormentedMoveInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingTormentedMove;
            limitations++;
        }
    }

    if (gVolatileStructs[gActiveBattler].tauntTimer != 0 && gBattleMoves[move].power == 0) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveTauntInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveTaunt;
            limitations++;
        }
    }

    if (gVolatileStructs[gActiveBattler].throatChopTimer != 0 && IsSoundMove(gActiveBattler, move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveThroatChopInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveThroatChop;
            limitations++;
        }
    }

    if (GetImprisonedMovesCount(gActiveBattler, move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingImprisonedMoveInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingImprisonedMove;
            limitations++;
        }
    }

    if (IsGravityPreventingMove(move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveGravityInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveGravity;
            limitations++;
        }
    }

    if (IsHealBlockPreventingMove(gActiveBattler, move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveHealBlockInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveHealBlock;
            limitations++;
        }
    }

    if (IsBelchPreventingMove(gActiveBattler, move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedBelchInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedBelch;
            limitations++;
        }
    }

    if (move == MOVE_STUFF_CHEEKS && ItemId_GetPocket(gBattleMons[gActiveBattler].item) != POCKET_BERRIES) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gPalaceSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedBelchInPalace;
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = 1;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedStuffCheeks;
            limitations++;
        }
    }

    // Sleep Clause
    if (IsSleepClauseDisablingMove(gActiveBattler, move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = 1;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingSleepClauseNotAllowed;
            limitations++;
        }
    }

    // Evasion Clause
    if (IsEvasionClauseDisablingMove(gActiveBattler, move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = 1;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingEvasionClauseNotAllowed;
            limitations++;
        }
    }

    // Disabled because of the disable system
    if (isMoveDisabled(gActiveBattler, move)) {
        gCurrentMove = move;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = 1;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingDisabledNotAllowed;
            limitations++;
        }
    }

    gPotentialItemEffectBattler = gActiveBattler;
    if (HOLD_EFFECT_CHOICE(holdEffect) && *choicedMove != 0 && *choicedMove != 0xFFFF && *choicedMove != move) {
        gCurrentMove = *choicedMove;
        gLastUsedItem = gBattleMons[gActiveBattler].item;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveChoiceItem;
            limitations++;
        }
    } else if ((holdEffect == HOLD_EFFECT_ASSAULT_VEST || holdEffect == HOLD_EFFECT_TACTICAL_VEST) && IS_MOVE_STATUS(move) && move != MOVE_ME_FIRST) {
        gCurrentMove = move;
        gLastUsedItem = gBattleMons[gActiveBattler].item;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveAssaultVest;
            limitations++;
        }
    }
    // Sage Power and Gorilla Tactics
    if ((BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_SAGE_POWER) || BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_GORILLA_TACTICS) ||
         BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_DISCIPLINE)) &&
        *choicedMove != 0 && *choicedMove != 0xFFFF && *choicedMove != move) {
        gCurrentMove = *choicedMove;
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = 1;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedMoveGorillaTactics;  // To Change
            limitations++;
        }
    }

    if (gBattleMons[gActiveBattler].pp[moveId] == 0) {
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingMoveWithNoPP;
            limitations++;
        }
    }

    if (move == gLastChosenMove[gActiveBattler] && gBattleMoves[move].everyOtherTurn && !GetAbilityState(gActiveBattler, ABILITY_RAMPAGE) &&
        !GetAbilityState(gActiveBattler, ABILITY_MASTER_HAND) && !GetAbilityState(gActiveBattler, ABILITY_RAGING_GODDESS) &&
        !GetAbilityState(gActiveBattler, ABILITY_BERSERKER_RAGE)) {
        if (gBattleTypeFlags & BATTLE_TYPE_PALACE) {
            gRoundStructs[gActiveBattler].palaceUnableToUseMove = TRUE;
        } else {
            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_CANTSELECTTWICE;
            gSelectionBattleScripts[gActiveBattler] = BattleScript_SelectingNotAllowedGeneric;
            limitations++;
        }
    }

    return limitations;
}

// Seems unused?
u8 CheckMoveLimitations(u8 battlerId, u8 unusableMoves, u8 check) {
    u8 holdEffect = GetBattlerHoldEffect(battlerId, TRUE);
    u16* choicedMove = &gBattleStruct->choicedMove[battlerId];
    s32 i;

    gPotentialItemEffectBattler = battlerId;

    for (i = 0; i < MAX_MON_MOVES; i++) {
        FILTER_NOT(unusableMoves & (1 << i))
        unusableMoves |= 1 << i;
        FILTER_NOT(gBattleMoves[gBattleMons[battlerId].moves[i]].split == SPLIT_STATUS && getMonotypeChampType() == TYPE_FIGHTING &&
                   GetBattlerSide(battlerId) == B_SIDE_PLAYER)
        FILTER_NOT(gBattleMons[battlerId].moves[i] == 0 && check & MOVE_LIMITATION_ZEROMOVE)
        if (gBattleMons[battlerId].pp[i] == 0 && check & MOVE_LIMITATION_PP) {
            int effect = gBattleMoves[gBattleMons[battlerId].moves[i]].effect;
            FILTER(effect == EFFECT_SPIT_UP || effect == EFFECT_SWALLOW)
            FILTER(gVolatileStructs[battlerId].stockpileCounter)
        }
        FILTER_NOT(gBattleMons[battlerId].moves[i] == gVolatileStructs[battlerId].disabledMove && check & MOVE_LIMITATION_DISABLED)
        FILTER_NOT(gBattleMons[battlerId].moves[i] == gLastMoves[battlerId] && check & MOVE_LIMITATION_TORMENTED &&
                   gBattleMons[battlerId].status2 & STATUS2_TORMENT)
        FILTER_NOT(gVolatileStructs[battlerId].tauntTimer && check & MOVE_LIMITATION_TAUNT && gBattleMoves[gBattleMons[battlerId].moves[i]].power == 0)
        FILTER_NOT(GetImprisonedMovesCount(battlerId, gBattleMons[battlerId].moves[i]) && check & MOVE_LIMITATION_IMPRISON)
        FILTER_NOT(gVolatileStructs[battlerId].encoreTimer && gVolatileStructs[battlerId].encoredMove != gBattleMons[battlerId].moves[i])
        FILTER_NOT(HOLD_EFFECT_CHOICE(holdEffect) && *choicedMove != 0 && *choicedMove != 0xFFFF && *choicedMove != gBattleMons[battlerId].moves[i])
        FILTER_NOT((holdEffect == HOLD_EFFECT_ASSAULT_VEST || holdEffect == HOLD_EFFECT_TACTICAL_VEST) && IS_MOVE_STATUS(gBattleMons[battlerId].moves[i]) &&
                   gBattleMons[battlerId].moves[i] != MOVE_ME_FIRST)
        FILTER_NOT(IsGravityPreventingMove(gBattleMons[battlerId].moves[i]))
        FILTER_NOT(IsHealBlockPreventingMove(battlerId, gBattleMons[battlerId].moves[i]))
        FILTER_NOT(IsBelchPreventingMove(battlerId, gBattleMons[battlerId].moves[i]))
        FILTER_NOT(gVolatileStructs[battlerId].throatChopTimer && IsSoundMove(battlerId, gBattleMons[battlerId].moves[i]))
        FILTER_NOT(gBattleMons[battlerId].moves[i] == MOVE_STUFF_CHEEKS && ItemId_GetPocket(gBattleMons[gActiveBattler].item) != POCKET_BERRIES)
        FILTER_NOT(BattlerHasAbility(battlerId, ABILITY_DISCIPLINE, FALSE) && *choicedMove != 0 && *choicedMove != 0xFFFF &&
                   *choicedMove != gBattleMons[battlerId].moves[i])
        FILTER_NOT(gBattleMons[battlerId].moves[i] == gLastChosenMove[battlerId] && gBattleMoves[gBattleMons[battlerId].moves[i]].everyOtherTurn &&
                   !GetAbilityState(battlerId, ABILITY_RAMPAGE) && !GetAbilityState(battlerId, ABILITY_MASTER_HAND) &&
                   !GetAbilityState(battlerId, ABILITY_RAGING_GODDESS) && !GetAbilityState(battlerId, ABILITY_BERSERKER_RAGE))
        FILTER_NOT(IsSleepClauseDisablingMove(battlerId, gBattleMons[battlerId].moves[i]))
        FILTER_NOT((BATTLER_HAS_ABILITY(battlerId, ABILITY_GORILLA_TACTICS) || BATTLER_HAS_ABILITY(battlerId, ABILITY_SAGE_POWER)) && *choicedMove != 0 &&
                   *choicedMove != 0xFFFF && *choicedMove != gBattleMons[battlerId].moves[i])
        FILTER_NOT(isMoveDisabled(battlerId, gBattleMons[battlerId].moves[i]))
        unusableMoves ^= 1 << i;
    }
    return unusableMoves;
}

bool8 AreAllMovesUnusable(void) {
    u8 unusable;
    unusable = CheckMoveLimitations(gActiveBattler, 0, 0xFF);

    if (unusable == 0xF)  // All moves are unusable.
    {
        gRoundStructs[gActiveBattler].noValidMoves = TRUE;
        gSelectionBattleScripts[gActiveBattler] = BattleScript_NoMovesLeft;
    } else {
        gRoundStructs[gActiveBattler].noValidMoves = FALSE;
    }

    return (unusable == 0xF);
}

u8 GetImprisonedMovesCount(u8 battlerId, MoveEnum move) {
    s32 i;
    u8 imprisonedMoves = 0;
    u8 battlerSide = GetBattlerSide(battlerId);

    for (i = 0; i < gBattlersCount; i++) {
        if (battlerSide != GetBattlerSide(i) && gStatuses3[i] & STATUS3_IMPRISONED_OTHERS) {
            s32 j;
            for (j = 0; j < MAX_MON_MOVES; j++) {
                if (move == gBattleMons[i].moves[j]) break;
            }
            if (j < MAX_MON_MOVES) imprisonedMoves++;
        }
    }

    return imprisonedMoves;
}

int GetOncePerTurnAbilityCounter(int battler, AbilityEnum ability) {
    int index = GetAbilityIndex(battler, ability, TRUE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return FALSE;

    return gTurnStructs[battler].turnAbilityTriggers[index];
}

void SetOncePerTurnAbilityCounter(int battler, AbilityEnum ability, int value) {
    int index = GetAbilityIndex(battler, ability, TRUE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return;

    gTurnStructs[battler].turnAbilityTriggers[index] = value;
}

int CheckAndSetOncePerTurnAbility(int battler, AbilityEnum ability) {
    int index = GetAbilityIndex(battler, ability, TRUE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return FALSE;

    if (!gTurnStructs[battler].turnAbilityTriggers[index]) {
        gTurnStructs[battler].turnAbilityTriggers[index]++;
        return TRUE;
    } else {
        return FALSE;
    }
}

enum {
    ENDTURN_ORDER,
    ENDTURN_REFLECT,
    ENDTURN_LIGHT_SCREEN,
    ENDTURN_AURORA_VEIL,
    ENDTURN_MIST,
    ENDTURN_LUCKY_CHANT,
    ENDTURN_SAFEGUARD,
    ENDTURN_TAILWIND,
    ENDTURN_WISH,
    ENDTURN_RAIN,
    ENDTURN_SANDSTORM,
    ENDTURN_SUN,
    ENDTURN_HAIL,
    ENDTURN_FOG,
    ENDTURN_GRAVITY,
    ENDTURN_WATER_SPORT,
    ENDTURN_MUD_SPORT,
    ENDTURN_TRICK_ROOM,
    ENDTURN_WONDER_ROOM,
    ENDTURN_MAGIC_ROOM,
    ENDTURN_ELECTRIC_TERRAIN,
    ENDTURN_MISTY_TERRAIN,
    ENDTURN_GRASSY_TERRAIN,
    ENDTURN_PSYCHIC_TERRAIN,
    ENDTURN_TOXIC_TERRAIN,
    ENDTURN_ION_DELUGE,
    ENDTURN_FAIRY_LOCK,
    ENDTURN_RETALIATE,
    ENDTURN_RAINBOW,
    ENDTURN_SEA_OF_FIRE,
    ENDTURN_SWAMP,
    ENDTURN_QUASH,
    ENDTURN_SMOKESCREEN,
    ENDTURN_CLEARSKIES,
    ENDTURN_MISC_SIDE_TIMERS,
    ENDTURN_FIELD_COUNT,
};

AbilityEnum AbilityBlocksToxicTerrain(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, toxicTerrainImmune)
    return ABILITY_NONE;
}

u8 DoFieldEndTurnEffects(void) {
    u8 effect = 0;

    for (gBattlerAttacker = 0; gBattlerAttacker < gBattlersCount && gAbsentBattlerFlags & 1 << gBattlerAttacker; gBattlerAttacker++) {
    }
    for (gBattlerTarget = 0; gBattlerTarget < gBattlersCount && gAbsentBattlerFlags & 1 << gBattlerTarget; gBattlerTarget++) {
    }

    do {
        s32 i;
        u8 side;

        switch (gBattleStruct->turnCountersTracker) {
            case ENDTURN_ORDER:
                SortBattlersBySpeed(gBattlerByTurnOrder, FALSE);

                gBattleStruct->turnCountersTracker++;
                gBattleStruct->turnSideTracker = 0;
                FALLTHROUGH
            case ENDTURN_REFLECT:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker;
                    gActiveBattler = gBattlerAttacker = gSideTimers[side].reflectBattlerId;
                    if (gSideStatuses[side] & SIDE_STATUS_REFLECT) {
                        if (!gSideTimers[side].started.reflect && --gSideTimers[side].reflectTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_REFLECT;
                            BattleScriptExecute(BattleScript_SideStatusWoreOff);
                            PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_REFLECT);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect != 0) break;
                }
                if (effect == 0) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_LIGHT_SCREEN:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker;
                    gActiveBattler = gBattlerAttacker = gSideTimers[side].lightscreenBattlerId;
                    if (gSideStatuses[side] & SIDE_STATUS_LIGHTSCREEN) {
                        if (!gSideTimers[side].started.lightscreen && --gSideTimers[side].lightscreenTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_LIGHTSCREEN;
                            BattleScriptExecute(BattleScript_SideStatusWoreOff);
                            gBattleCommunication[MULTISTRING_CHOOSER] = side;
                            PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_LIGHT_SCREEN);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_AURORA_VEIL:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker;
                    gActiveBattler = gBattlerAttacker = side;
                    // Aurora Veil
                    if (gSideStatuses[side] & SIDE_STATUS_AURORA_VEIL) {
                        if (!gSideTimers[side].started.auroraVeil && --gSideTimers[side].auroraVeilTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_AURORA_VEIL;
                            gBattleCommunication[MULTISTRING_CHOOSER] = side;
                            PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_AURORA_VEIL);
                            BattleScriptExecute(BattleScript_SideStatusWoreOff);
                            effect++;
                        }
                    }
                    // Spider Web
                    if (gSideStatuses[side] & SIDE_STATUS_STICKY_WEB) {
                        if (!gSideTimers[side].started.spiderWeb && gSideTimers[side].stickyWebTimer && --gSideTimers[side].stickyWebTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_STICKY_WEB;
                            gSideTimers[side].foamyWeb = FALSE;
                            gBattleCommunication[MULTISTRING_CHOOSER] = BATTLE_OPPOSITE(side);
                            PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_STICKY_WEB);
                            BattleScriptExecute(BattleScript_SideStatusWoreOff);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_MIST:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker;
                    gActiveBattler = gBattlerAttacker = gSideTimers[side].mistBattlerId;
                    if (gSideTimers[side].mistTimer != 0 && !gSideTimers[side].started.mist && --gSideTimers[side].mistTimer == 0) {
                        gSideStatuses[side] &= ~SIDE_STATUS_MIST;
                        BattleScriptExecute(BattleScript_SideStatusWoreOff);
                        gBattleCommunication[MULTISTRING_CHOOSER] = side;
                        PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_MIST);
                        effect++;
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_SAFEGUARD:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker;
                    gActiveBattler = gBattlerAttacker = gSideTimers[side].safeguardBattlerId;
                    if (gSideStatuses[side] & SIDE_STATUS_SAFEGUARD) {
                        if (!gSideTimers[side].started.safeguard && --gSideTimers[side].safeguardTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_SAFEGUARD;
                            BattleScriptExecute(BattleScript_SafeguardEnds);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_LUCKY_CHANT:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker;
                    gActiveBattler = gBattlerAttacker = gSideTimers[side].luckyChantBattlerId;
                    if (gSideStatuses[side] & SIDE_STATUS_LUCKY_CHANT) {
                        if (!gSideTimers[side].started.luckyChant && --gSideTimers[side].luckyChantTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_LUCKY_CHANT;
                            BattleScriptExecute(BattleScript_LuckyChantEnds);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_TAILWIND:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker;
                    gActiveBattler = gBattlerAttacker = gSideTimers[side].tailwindBattlerId;
                    if (gSideStatuses[side] & SIDE_STATUS_TAILWIND) {
                        if (!gSideTimers[side].started.tailwind && --gSideTimers[side].tailwindTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_TAILWIND;
                            BattleScriptExecute(BattleScript_TailwindEnds);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_WISH:
                while (gBattleStruct->turnSideTracker < gBattlersCount) {
                    gActiveBattler = gBattlerByTurnOrder[gBattleStruct->turnSideTracker];
                    if (gWishFutureKnock.wishCounter[gActiveBattler] != 0 && --gWishFutureKnock.wishCounter[gActiveBattler] == 0 &&
                        gBattleMons[gActiveBattler].hp != 0) {
                        gBattlerTarget = gActiveBattler;
                        BattleScriptExecute(BattleScript_WishComesTrue);
                        effect++;
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                }
                break;
            case ENDTURN_RAIN:
                gBattleStruct->turnCountersTracker++;
                REQUIRE(!gFieldTimers.clearSkiesTimer)
                gBattlescriptCurrInstr = BattleScript_RainContinuesOrEnds;

                if (gBattleWeather & WEATHER_RAIN_ANY) {
                    if (!(gBattleWeather & WEATHER_RAIN_PERMANENT) && !(gBattleWeather & WEATHER_RAIN_PRIMAL)) {
                        if (!gFieldTimers.started.weather && --gWishFutureKnock.weatherDuration == 0) {
                            gBattleWeather &= ~WEATHER_RAIN_TEMPORARY;
                            gBattleWeather &= ~WEATHER_RAIN_DOWNPOUR;
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_RAIN_STOPPED;
                        } else if (gBattleWeather & WEATHER_RAIN_DOWNPOUR) {
                            gBattleScripting.animArg1 = B_ANIM_RAIN_CONTINUES;
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_DOWNPOUR;
                            gBattlescriptCurrInstr = BattleScript_DamagingWeatherContinues;
                        }
                        else {
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_RAIN_CONTINUES;
                        }  
                    } else if (gBattleWeather & WEATHER_RAIN_DOWNPOUR) {
                        gBattleScripting.animArg1 = B_ANIM_RAIN_CONTINUES;
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_DOWNPOUR;
                        gBattlescriptCurrInstr = BattleScript_DamagingWeatherContinues;
                    } else {
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_RAIN_CONTINUES;
                    }
                    
                    BattleScriptExecute(gBattlescriptCurrInstr);
                    effect++;
                }
                break;
            case ENDTURN_SANDSTORM:
                if (gBattleWeather & WEATHER_SANDSTORM_ANY) {
                    if (!(gBattleWeather & WEATHER_SANDSTORM_PERMANENT) && !gFieldTimers.started.weather && --gWishFutureKnock.weatherDuration == 0) {
                        gBattleWeather &= ~WEATHER_SANDSTORM_TEMPORARY;
                        gBattlescriptCurrInstr = BattleScript_SandStormHailEnds;
                    } else {
                        gBattlescriptCurrInstr = BattleScript_DamagingWeatherContinues;
                    }

                    gBattleScripting.animArg1 = B_ANIM_SANDSTORM_CONTINUES;
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_SANDSTORM;
                    BattleScriptExecute(gBattlescriptCurrInstr);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_SUN:
                gBattleStruct->turnCountersTracker++;
                REQUIRE(!gFieldTimers.clearSkiesTimer)
                if (gBattleWeather & WEATHER_SUN_ANY) {
                    if (!(gBattleWeather & WEATHER_SUN_PERMANENT) && !(gBattleWeather & WEATHER_SUN_PRIMAL) && !gFieldTimers.started.weather &&
                        --gWishFutureKnock.weatherDuration == 0) {
                        gBattleWeather &= ~WEATHER_SUN_TEMPORARY;
                        gBattlescriptCurrInstr = BattleScript_SunlightFaded;
                    } else {
                        gBattlescriptCurrInstr = BattleScript_SunlightContinues;
                    }

                    BattleScriptExecute(gBattlescriptCurrInstr);
                    effect++;
                }
                break;
            case ENDTURN_HAIL:
                if (gBattleWeather & WEATHER_HAIL_ANY) {
                    if (!(gBattleWeather & WEATHER_HAIL_PERMANENT) && !gFieldTimers.started.weather && --gWishFutureKnock.weatherDuration == 0) {
                        gBattleWeather &= ~WEATHER_HAIL_TEMPORARY;
                        gBattlescriptCurrInstr = BattleScript_SandStormHailEnds;
                    } else {
                        gBattlescriptCurrInstr = BattleScript_DamagingWeatherContinues;
                    }

                    gBattleScripting.animArg1 = B_ANIM_HAIL_CONTINUES;
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_HAIL;
                    BattleScriptExecute(gBattlescriptCurrInstr);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_FOG:
                if (gBattleWeather & WEATHER_FOG_TEMPORARY && !gFieldTimers.started.weather && --gWishFutureKnock.weatherDuration == 0) {
                    gBattleWeather &= ~WEATHER_FOG_ANY;
                    BattleScriptExecute(BattleScript_FogEnds);
                    effect++;
                } else if (gBattleWeather & WEATHER_FOG_ANY) {
                    BattleScriptExecute(BattleScript_FogContinues);
                    effect++;
                } else if (!gBattleWeather && gFieldTimers.fogReturnTimer) {
                    if (gFieldTimers.fogReturnTimer > 50)
                        gBattleWeather = WEATHER_FOG_PERMANENT;
                    else {
                        gBattleWeather = WEATHER_FOG_TEMPORARY;
                        gWishFutureKnock.weatherDuration = gFieldTimers.fogReturnTimer;
                    }
                    gFieldTimers.fogReturnTimer = 0;
                    BattleScriptExecute(BattleScript_FogReturns);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_TRICK_ROOM:
                if (gFieldStatuses & STATUS_FIELD_TRICK_ROOM && !gFieldTimers.started.trickRoom && --gFieldTimers.trickRoomTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_TRICK_ROOM);
                    BattleScriptExecute(BattleScript_TrickRoomEnds);
                    effect++;
                }

                if (gFieldStatuses & STATUS_FIELD_INVERSE_ROOM && !gFieldTimers.started.inverseRoom && --gFieldTimers.inverseRoomTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_INVERSE_ROOM);
                    BattleScriptExecute(BattleScript_InverseRoomEnds);
                    effect++;
                }

                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_WONDER_ROOM:
                if (gFieldStatuses & STATUS_FIELD_WONDER_ROOM && !gFieldTimers.started.wonderRoom && --gFieldTimers.wonderRoomTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_WONDER_ROOM);
                    BattleScriptExecute(BattleScript_WonderRoomEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_MAGIC_ROOM:
                if (gFieldStatuses & STATUS_FIELD_MAGIC_ROOM && --gFieldTimers.magicRoomTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_MAGIC_ROOM);
                    BattleScriptExecute(BattleScript_MagicRoomEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_ELECTRIC_TERRAIN:
                if (gFieldStatuses & STATUS_FIELD_ELECTRIC_TERRAIN &&
                    (!(gFieldStatuses & STATUS_FIELD_TERRAIN_PERMANENT) && !gFieldTimers.started.terrain && --gFieldTimers.terrainTimer == 0)) {
                    gFieldStatuses &= ~(STATUS_FIELD_ELECTRIC_TERRAIN | STATUS_FIELD_TERRAIN_PERMANENT);
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_ELECTRICTERRAINENDS;
                    BattleScriptExecute(BattleScript_TerrainEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_MISTY_TERRAIN:
                if (gFieldStatuses & STATUS_FIELD_MISTY_TERRAIN &&
                    (!(gFieldStatuses & STATUS_FIELD_TERRAIN_PERMANENT) && !gFieldTimers.started.terrain && --gFieldTimers.terrainTimer == 0)) {
                    gFieldStatuses &= ~(STATUS_FIELD_MISTY_TERRAIN);
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MISTYTERRAINENDS;
                    BattleScriptExecute(BattleScript_TerrainEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_GRASSY_TERRAIN:
                if (gFieldStatuses & STATUS_FIELD_GRASSY_TERRAIN) {
                    if (!(gFieldStatuses & STATUS_FIELD_TERRAIN_PERMANENT) && !gFieldTimers.started.terrain && --gFieldTimers.terrainTimer == 0) {
                        gFieldStatuses &= ~(STATUS_FIELD_GRASSY_TERRAIN);
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_GRASSYTERRAINENDS;
                        BattleScriptExecute(BattleScript_TerrainEnds);
                    }
                    BattleScriptExecute(BattleScript_GrassyTerrainHeals);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_PSYCHIC_TERRAIN:
                if (gFieldStatuses & STATUS_FIELD_PSYCHIC_TERRAIN &&
                    (!(gFieldStatuses & STATUS_FIELD_TERRAIN_PERMANENT) && !gFieldTimers.started.terrain && --gFieldTimers.terrainTimer == 0)) {
                    gFieldStatuses &= ~(STATUS_FIELD_PSYCHIC_TERRAIN);
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_PSYCHICTERRAINENDS;
                    BattleScriptExecute(BattleScript_TerrainEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_TOXIC_TERRAIN:
                if (gFieldStatuses & STATUS_FIELD_TOXIC_TERRAIN) {
                    if (!(gFieldStatuses & STATUS_FIELD_TERRAIN_PERMANENT) && !gFieldTimers.started.terrain && !IsAbilityOnField(ABILITY_STENCH) &&
                        --gFieldTimers.terrainTimer == 0) {
                        gFieldStatuses &= ~(STATUS_FIELD_TOXIC_TERRAIN);
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TOXICTERRAINENDS;
                        BattleScriptExecute(BattleScript_TerrainEnds);
                        effect = TRUE;
                    }
                    for (i = 0; i < gBattlersCount; i++) {
                        FILTER(IsBattlerAlive(i))
                        FILTER_NOT(IsMagicGuardProtected(i))
                        FILTER(IsBattlerTerrainAffected(i, STATUS_FIELD_TOXIC_TERRAIN))
                        FILTER_NOT(AbilityBlocksToxicTerrain(i))
                        FILTER_NOT(IS_BATTLER_OF_TYPE(i, TYPE_POISON))
                        FILTER_NOT(IS_BATTLER_OF_TYPE(i, TYPE_STEEL))
                        gStackBattler1 = i;
                        BattleScriptExecute(BattleScript_ToxicTerrainDamages);
                        effect = TRUE;
                    }
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_WATER_SPORT:
                if (gFieldStatuses & STATUS_FIELD_WATERSPORT && --gFieldTimers.waterSportTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_WATERSPORT);
                    BattleScriptExecute(BattleScript_WaterSportEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_MUD_SPORT:
                if (gFieldStatuses & STATUS_FIELD_MUDSPORT && !gFieldTimers.started.mudSport && --gFieldTimers.mudSportTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_MUDSPORT);
                    BattleScriptExecute(BattleScript_MudSportEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_GRAVITY:
                if (gFieldStatuses & STATUS_FIELD_GRAVITY && !gFieldTimers.started.gravity && --gFieldTimers.gravityTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_GRAVITY);
                    BattleScriptExecute(BattleScript_GravityEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_ION_DELUGE:
                gFieldStatuses &= ~(STATUS_FIELD_ION_DELUGE);
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_FAIRY_LOCK:
                if (gFieldStatuses & STATUS_FIELD_FAIRY_LOCK && !gFieldTimers.started.fairyLock && --gFieldTimers.fairyLockTimer == 0) {
                    gFieldStatuses &= ~(STATUS_FIELD_FAIRY_LOCK);
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_RETALIATE:
                if (gSideTimers[B_SIDE_PLAYER].retaliateTimer > 0) gSideTimers[B_SIDE_PLAYER].retaliateTimer--;
                if (gSideTimers[B_SIDE_OPPONENT].retaliateTimer > 0) gSideTimers[B_SIDE_OPPONENT].retaliateTimer--;
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_RAINBOW:
                while (gBattleStruct->turnSideTracker < 2) {
                    u8 side = gBattleStruct->turnSideTracker;
                    if (gSideTimers[side].rainbowTimer) {
                        for (gBattlerAttacker = 0; gBattlerAttacker < gBattlersCount; gBattlerAttacker++) {
                            if (GetBattlerSide(gBattlerAttacker) == side) break;
                        }

                        if (gSideTimers[side].rainbowTimer && !gSideTimers[side].started.rainbow && --gSideTimers[side].rainbowTimer == 0) {
                            BattleScriptExecute(BattleScript_RainbowDisappeared);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect != 0) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_SEA_OF_FIRE:
                while (gBattleStruct->turnSideTracker < 2) {
                    u8 side = gBattleStruct->turnSideTracker;

                    if (gSideTimers[side].fireSeaTimer) {
                        for (gBattlerAttacker = 0; gBattlerAttacker < gBattlersCount; gBattlerAttacker++) {
                            if (GetBattlerSide(gBattlerAttacker) == side) break;
                        }

                        if (gSideTimers[side].fireSeaTimer > 0 && !gSideTimers[side].started.fireSea && --gSideTimers[side].fireSeaTimer == 0) {
                            BattleScriptExecute(BattleScript_TheSeaOfFireDisappeared);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect != 0) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_SWAMP:
                while (gBattleStruct->turnSideTracker < 2) {
                    u8 side = gBattleStruct->turnSideTracker;
                    if (gSideTimers[side].swampTimer) {
                        for (gBattlerAttacker = 0; gBattlerAttacker < gBattlersCount; gBattlerAttacker++) {
                            if (GetBattlerSide(gBattlerAttacker) == side) break;
                        }

                        if (gSideTimers[side].swampTimer && !gSideTimers[side].started.swamp &&
                            !(getMonotypeChampType() == TYPE_WATER && side == B_SIDE_PLAYER) && --gSideTimers[side].swampTimer == 0) {
                            BattleScriptExecute(BattleScript_TheSwampDisappeared);
                            effect++;
                        }
                    }
                    gBattleStruct->turnSideTracker++;
                    if (effect != 0) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_QUASH:
                if (gFieldTimers.quashTimer && !gFieldTimers.started.quash && --gFieldTimers.quashTimer == 0) {
                    BattleScriptExecute(BattleScript_QuashEnds);
                    effect++;
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_SMOKESCREEN:
                while (gBattleStruct->turnSideTracker < 2) {
                    side = gBattleStruct->turnSideTracker++;
                    gActiveBattler = gBattlerAttacker = gSideTimers[side].smokescreenBattler;
                    if (gSideTimers[side].smokescreenTimer) {
                        if (!gSideTimers[side].started.smokescreen && --gSideTimers[side].smokescreenTimer == 0) {
                            gSideStatuses[side] &= ~SIDE_STATUS_SMOKESCREEN;
                            BattleScriptExecute(BattleScript_SideStatusWoreOff);
                            gBattleCommunication[MULTISTRING_CHOOSER] = side;
                            PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_SMOKESCREEN);
                            effect++;
                        }
                    }
                    if (effect) break;
                }
                if (!effect) {
                    gBattleStruct->turnCountersTracker++;
                    gBattleStruct->turnSideTracker = 0;
                }
                break;
            case ENDTURN_CLEARSKIES:
                if (gFieldTimers.clearSkiesTimer && !gFieldTimers.started.clearSkiesTimer) {
                    if (!--gFieldTimers.clearSkiesTimer) {
                        int weather = -1;
                        switch (gBattleWeather) {
                            case WEATHER_STRONG_WINDS:
                                weather = ENUM_WEATHER_STRONG_WINDS;
                                break;
                            case WEATHER_SUN_PRIMAL:
                                weather = ENUM_WEATHER_SUN_PRIMAL;
                                break;
                            case WEATHER_RAIN_PRIMAL:
                                weather = ENUM_WEATHER_RAIN_PRIMAL;
                                break;
                        }
                        gBattleCommunication[MULTISTRING_CHOOSER] = GetWeatherChangeMultistringChooser(weather);
                        BattleScriptExecute(BattleScript_ClearSkiesEnds);
                        effect = TRUE;
                    }
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_MISC_SIDE_TIMERS:
                for (i = 0; i < 2; i++) {
#define DECREMENT_SIDE_TIMER(type) \
    if (!gSideTimers[i].started.type && gSideTimers[i].type##Timer) gSideTimers[i].type##Timer--;

                    DECREMENT_SIDE_TIMER(quickGuard)
                    DECREMENT_SIDE_TIMER(rainbow)
#undef DECREMENT_SIDE_TIMER
                }
                gBattleStruct->turnCountersTracker++;
                break;
            case ENDTURN_FIELD_COUNT:
                effect++;
                break;
        }
    } while (effect == 0);

    return (gBattleMainFunc != BattleTurnPassed);
}

enum {
    ENDTURN_SKY_DROP,
    ENDTURN_INGRAIN,
    ENDTURN_AQUA_RING,
    ENDTURN_ABILITIES,
    ENDTURN_ITEMS1,
    ENDTURN_LEECH_SEED,
    ENDTURN_POISON,
    ENDTURN_BAD_POISON,
    ENDTURN_BURN,
    ENDTURN_FROSTBITE,
    ENDTURN_BLEED,
    ENDTURN_NIGHTMARES,
    ENDTURN_CURSE,
    ENDTURN_SALT_CURE,
    ENDTURN_SYRUP,
    ENDTURN_WRAP,
    ENDTURN_OCTOLOCK,
    ENDTURN_UPROAR,
    ENDTURN_THRASH,
    ENDTURN_FLINCH,
    ENDTURN_DISABLE,
    ENDTURN_ENCORE,
    ENDTURN_MAGNET_RISE,
    ENDTURN_TELEKINESIS,
    ENDTURN_HEALBLOCK,
    ENDTURN_EMBARGO,
    ENDTURN_LOCK_ON,
    ENDTURN_GHASTLY_ECHO,
    ENDTURN_COILED_UP,
    ENDTURN_LASER_FOCUS,
    ENDTURN_TAUNT,
    ENDTURN_YAWN,
    ENDTURN_ITEMS2,
    ENDTURN_ORBS,
    ENDTURN_ROOST,
    ENDTURN_ELECTRIFY,
    ENDTURN_POWDER,
    ENDTURN_THROAT_CHOP,
    ENDTURN_SLOW_START,
    ENDTURN_PLASMA_FISTS,
    ENDTURN_TOXIC_WASTE_DAMAGE,
    ENDTURN_SEA_OF_FIRE_DAMAGE,
    ENDTURN_PARASITIC_SPORES_DAMAGE,
    ENDTURN_GENERIC_BATTLER_TIMERS,
    ENDTURN_BATTLER_COUNT,
};

// Ingrain, Leech Seed, Strength Sap and Aqua Ring
s32 GetDrainedBigRootHp(u32 battler, s32 hp) {
    if (!hp) return -1;

    if (BattlerHasHoldEffect(battler, HOLD_EFFECT_BIG_ROOT, TRUE)) hp = (hp * 3) / 2;  // Buff Big Root's additional healing from 30% to 50%

    if (BattlerHasAbility(battler, ABILITY_ABSORBANT, FALSE)) hp = (hp * 3) / 2;  // Buff Absorbant additional healing from 30% to 50%

    return hp;
}

u16 TakesNoBurnDamage(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, noBurnDamage)
    return FALSE;
}

#define BATTLER_HAS_MAGIC_GUARD(battlerId) IsMagicGuardProtected(battlerId)

#define MAGIC_GUARD_CHECK                        \
    if (IsMagicGuardProtected(gActiveBattler)) { \
        gBattleStruct->turnEffectsTracker++;     \
        break;                                   \
    }

#define TOXIC_BOOST_CHECK                                           \
    if (BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_TOXIC_BOOST)) { \
        gBattleStruct->turnEffectsTracker++;                        \
        break;                                                      \
    }

u8 DoBattlerEndTurnEffects(void) {
    u32 i, effect = 0;

    if (AbilityBattleEffects(ABILITYEFFECT_REACTIVE, 0, 0, ABILITY_BS_EXECUTE, 0)) {
        BattleScriptExecute(gBattlescriptCurrInstr);
        return TRUE;
    }

    gHitMarker |= (HITMARKER_GRUDGE | HITMARKER_SKIP_DMG_TRACK);
    while (gBattleStruct->turnEffectsBattlerId < gBattlersCount && gBattleStruct->turnEffectsTracker <= ENDTURN_BATTLER_COUNT) {
        gActiveBattler = gBattlerAttacker = gBattlerByTurnOrder[gBattleStruct->turnEffectsBattlerId];
        if (gAbsentBattlerFlags & 1 << gActiveBattler) {
            gBattleStruct->turnEffectsBattlerId++;
            continue;
        }

        switch (gBattleStruct->turnEffectsTracker) {
            case ENDTURN_SKY_DROP:
                gBattleStruct->turnEffectsTracker++;
                REQUIRE(gVolatileStructs[gActiveBattler].shouldClearSkyDrop)

                gStackBattler1 = gActiveBattler;
                gVolatileStructs[gActiveBattler].skyDropped = FALSE;
                gVolatileStructs[gActiveBattler].shouldClearSkyDrop = FALSE;
                BattleScriptExecute(BattleScript_End2);
                BattleScriptCall(BattleScript_SkyDropEndsEarly);
                effect++;
                break;
            case ENDTURN_INGRAIN:  // ingrain
                if ((gStatuses3[gActiveBattler] & STATUS3_ROOTED) && !BATTLER_MAX_HP(gActiveBattler) && CanBattlerHeal(gActiveBattler) &&
                    gBattleMons[gActiveBattler].hp != 0) {
                    gBattleMoveDamage = GetDrainedBigRootHp(gActiveBattler, -gBattleMons[gActiveBattler].maxHP / 8);
                    BattleScriptExecute(BattleScript_IngrainTurnHeal);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_AQUA_RING:  // aqua ring
                if ((gStatuses3[gActiveBattler] & STATUS3_AQUA_RING) && !BATTLER_MAX_HP(gActiveBattler) && CanBattlerHeal(gActiveBattler) &&
                    gBattleMons[gActiveBattler].hp != 0) {
                    gBattleMoveDamage = GetDrainedBigRootHp(gActiveBattler, -gBattleMons[gActiveBattler].maxHP / 16);
                    BattleScriptExecute(BattleScript_AquaRingHeal);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_SYRUP:
                if (gVolatileStructs[gActiveBattler].syrupTimer) {
                    gVolatileStructs[gActiveBattler].syrupTimer--;
                    BattleScriptExecute(BattleScript_SyrupDropsSpeed);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_ABILITIES:  // end turn abilities
            {
                MoveEnum move = gLastResultingMoves[gActiveBattler];
                if (move == 0xFFFF) move = 0;
                if (AbilityBattleEffects(ABILITYEFFECT_ENDTURN, gActiveBattler, 0, 0, move)) effect++;

		// Hell mode end turn battle skill, probably ok to put here for now
                ON_SKILL(skill->onEndTurn, if (skill->onEndTurn(skillId, gActiveBattler)) effect++)
            }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_ITEMS1:  // item effects
                if (ItemBattleEffects(1, gActiveBattler, FALSE)) effect++;
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_ITEMS2:  // item effects again
                if (ItemBattleEffects(1, gActiveBattler, TRUE)) effect++;
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_ORBS:
                if (ItemBattleEffects(ITEMEFFECT_ORBS, gActiveBattler, FALSE)) effect++;
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_LEECH_SEED:  // leech seed
                gBattleStruct->turnEffectsTracker++;
                REQUIRE(gStatuses3[gActiveBattler] & STATUS3_LEECHSEED)
                REQUIRE(IsBattlerAlive(gActiveBattler))
                REQUIRE(IsBattlerAlive(gStatuses3[gActiveBattler] & STATUS3_LEECHSEED_BATTLER))
                REQUIRE_NOT(IsMagicGuardProtected(gActiveBattler))

                gBattlerTarget = gStatuses3[gActiveBattler] & STATUS3_LEECHSEED_BATTLER;  // Notice gBattlerTarget is actually the HP receiver.
                gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;
                if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                gBattleScripting.animArg1 = gBattlerTarget;
                gBattleScripting.animArg2 = gBattlerAttacker;
                BattleScriptExecute(BattleScript_LeechSeedTurnDrain);
                effect++;
                break;
            case ENDTURN_TOXIC_WASTE_DAMAGE:
                if (getMonotypeChampType() == TYPE_POISON && gActiveBattler == B_SIDE_PLAYER)
                    effect = gAbilities[ABILITY_TOXIC_SPILL].onEndTurn(ABILITY_NONE, MAX_BATTLERS_COUNT);
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_POISON:  // poison
                gBattleStruct->turnEffectsTracker++;
                REQUIRE(gBattleMons[gActiveBattler].status1 & STATUS1_POISON)
                REQUIRE(IsBattlerAlive(gActiveBattler))

                if (BattlerHasAbility(gActiveBattler, ABILITY_POISON_HEAL, FALSE)) {
                    REQUIRE_NOT(BATTLER_MAX_HP(gActiveBattler))
                    REQUIRE(CanBattlerHeal(gActiveBattler))

                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    gBattleMoveDamage *= -1;
                    BattleScriptExecute(BattleScript_PoisonHealActivates);
                    effect++;
                } else {
                    REQUIRE_NOT(IsMagicGuardProtected(gActiveBattler))
                    REQUIRE_NOT(BattlerHasAbility(gActiveBattler, ABILITY_TOXIC_BOOST, FALSE))

                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    BattleScriptExecute(BattleScript_PoisonTurnDmg);
                    effect++;
                }
                break;
            case ENDTURN_BAD_POISON:  // toxic poison
                gBattleStruct->turnEffectsTracker++;

                REQUIRE(gBattleMons[gActiveBattler].status1 & STATUS1_TOXIC_POISON)
                REQUIRE(IsBattlerAlive(gActiveBattler))

                if (BattlerHasAbility(gActiveBattler, ABILITY_POISON_HEAL, FALSE)) {
                    REQUIRE_NOT(BATTLER_MAX_HP(gActiveBattler))
                    REQUIRE(CanBattlerHeal(gActiveBattler))

                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    gBattleMoveDamage *= -1;
                    BattleScriptExecute(BattleScript_PoisonHealActivates);
                    effect++;
                } else {
                    if ((gBattleMons[gActiveBattler].status1 & STATUS1_TOXIC_COUNTER) != STATUS1_TOXIC_TURN(15))  // not 16 turns
                        gBattleMons[gActiveBattler].status1 += STATUS1_TOXIC_TURN(1);

                    REQUIRE_NOT(IsMagicGuardProtected(gActiveBattler))
                    REQUIRE_NOT(BattlerHasAbility(gActiveBattler, ABILITY_TOXIC_BOOST, FALSE))

                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 16;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    gBattleMoveDamage = (gBattleMons[gActiveBattler].status1 & STATUS1_TOXIC_COUNTER) * gBattleMoveDamage >> 8;
                    BattleScriptExecute(BattleScript_PoisonTurnDmg);
                    effect++;
                }
                break;
            case ENDTURN_SEA_OF_FIRE_DAMAGE:
                gBattleStruct->turnEffectsTracker++;

                REQUIRE(IsBattlerAlive(gActiveBattler))
                REQUIRE_NOT(IS_BATTLER_OF_TYPE(gActiveBattler, TYPE_FIRE))
                REQUIRE(gSideTimers[GetBattlerSide(gActiveBattler)].fireSeaTimer)
                REQUIRE_NOT(IsMagicGuardProtected(gActiveBattler))
                REQUIRE_NOT(BattlerHasAbility(gActiveBattler, ABILITY_FLARE_BOOST, FALSE))

                gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;
                if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                gHitMarker |= HITMARKER_IGNORE_SUBSTITUTE | HITMARKER_PASSIVE_DAMAGE | HITMARKER_IGNORE_DISGUISE;
                BtlController_EmitStatusAnimation(0, FALSE, STATUS1_BURN);
                MarkBattlerForControllerExec(gActiveBattler);
                BattleScriptExecute(BattleScript_HurtByTheSeaOfFire);
                effect++;
                break;
            case ENDTURN_PARASITIC_SPORES_DAMAGE:
                if (IsBattlerAlive(gActiveBattler) && gVolatileStructs[gActiveBattler].parasiticSpores && !IS_BATTLER_OF_TYPE(gActiveBattler, TYPE_GRASS)) {
                    MAGIC_GUARD_CHECK;

                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    BattleScriptExecute(BattleScript_ParasiticSporesDamage);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_BURN:  // burn
                if ((gBattleMons[gActiveBattler].status1 & STATUS1_BURN) && gBattleMons[gActiveBattler].hp != 0 && !TakesNoBurnDamage(gActiveBattler)) {
                    MAGIC_GUARD_CHECK;

                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / (B_BURN_DAMAGE >= GEN_7 ? 16 : 8);
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    BattleScriptExecute(BattleScript_BurnTurnDmg);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_FROSTBITE:  // frostbite
                if ((gBattleMons[gActiveBattler].status1 & STATUS1_FROSTBITE) && gBattleMons[gActiveBattler].hp != 0) {
                    MAGIC_GUARD_CHECK;
#if B_BURN_DAMAGE >= GEN_7
                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 16;
#else
                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;
#endif
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    BattleScriptExecute(BattleScript_FrostbiteTurnDmg);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_BLEED:  // bleed
                if ((gBattleMons[gActiveBattler].status1 & STATUS1_BLEED || IsBloodStainAffected(gActiveBattler)) && gBattleMons[gActiveBattler].hp != 0) {
                    MAGIC_GUARD_CHECK;
                    gBattleMoveDamage = BLEED_DAMAGE(gBattleMons[gActiveBattler].maxHP);
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    BattleScriptExecute(BattleScript_BleedTurnDmg);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_NIGHTMARES:  // spooky nightmares
                if ((gBattleMons[gActiveBattler].status2 & STATUS2_NIGHTMARE) && gBattleMons[gActiveBattler].hp != 0) {
                    MAGIC_GUARD_CHECK;
                    // R/S does not perform this sleep check, which causes the nightmare effect to
                    // persist even after the affected Pokemon has been awakened by Shed Skin.
                    if (gBattleMons[gActiveBattler].status1 & STATUS1_SLEEP) {
                        gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 4;
                        if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                        BattleScriptExecute(BattleScript_NightmareTurnDmg);
                        effect++;
                    } else {
                        gBattleMons[gActiveBattler].status2 &= ~STATUS2_NIGHTMARE;
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_CURSE:  // curse
                if (((gBattleMons[gActiveBattler].status2 & STATUS2_CURSED) || IsBattlerCursed(gActiveBattler)) && gBattleMons[gActiveBattler].hp != 0) {
                    MAGIC_GUARD_CHECK;
                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 4;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    BattleScriptExecute(BattleScript_CurseTurnDmg);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_SALT_CURE:
                if (((getMonotypeChampType() == TYPE_ROCK && GET_BATTLER_SIDE(gActiveBattler) == B_SIDE_PLAYER) ||
                     (gStatuses4[gActiveBattler] & STATUS4_SALT_CURE)) &&
                    gBattleMons[gActiveBattler].hp != 0) {
                    MAGIC_GUARD_CHECK;
                    gBattleMoveDamage = (IS_BATTLER_OF_TYPE(gActiveBattler, TYPE_WATER) || IS_BATTLER_OF_TYPE(gActiveBattler, TYPE_STEEL))
                                            ? gBattleMons[gActiveBattler].maxHP / 4
                                            : gBattleMons[gActiveBattler].maxHP / 8;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    BattleScriptExecute(BattleScript_SaltCureTurnDmg);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_WRAP:  // wrap
                if (getMonotypeChampType() == TYPE_BUG && gBattleMons[gActiveBattler].hp != 0 && GET_BATTLER_SIDE(gActiveBattler) == B_SIDE_PLAYER) {
                    u16 trappedMove = MOVE_INFESTATION;
                    MAGIC_GUARD_CHECK;
                    gBattleScripting.animArg1 = trappedMove;
                    gBattleScripting.animArg2 = trappedMove >> 8;
                    PREPARE_MOVE_BUFFER(gBattleTextBuff1, trappedMove);
                    gBattlescriptCurrInstr = BattleScript_WrapTurnDmg;

                    gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / ((B_BINDING_DAMAGE >= GEN_6) ? 8 : 16);

                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;

                    BattleScriptExecute(gBattlescriptCurrInstr);
                    effect++;
                } else if ((gBattleMons[gActiveBattler].status2 & STATUS2_WRAPPED) && gBattleMons[gActiveBattler].hp != 0) {
                    if (--gVolatileStructs[gActiveBattler].wrapTurns != 0)  // damaged by wrap
                    {
                        MAGIC_GUARD_CHECK;

                        gBattleScripting.animArg1 = gBattleStruct->wrappedMove[gActiveBattler];
                        gBattleScripting.animArg2 = gBattleStruct->wrappedMove[gActiveBattler] >> 8;

                        if (gVolatileStructs[gActiveBattler].wrapAbility) {
                            gBattleScripting.abilityPopupOverwrite = gVolatileStructs[gActiveBattler].wrapAbility;
                            PREPARE_ABILITY_BUFFER(gBattleTextBuff1, gVolatileStructs[gActiveBattler].wrapAbility);
                            gBattlescriptCurrInstr = BattleScript_WrapTurnDmgAbility;
                        } else {
                            PREPARE_MOVE_BUFFER(gBattleTextBuff1, gBattleStruct->wrappedMove[gActiveBattler]);
                            gBattlescriptCurrInstr = BattleScript_WrapTurnDmg;
                        }

                        if (HasGrappler(gBattleStruct->wrappedBy[gActiveBattler])) {
                            gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 6;
                        } else if (BattlerHasHoldEffect(gBattleStruct->wrappedBy[gActiveBattler], HOLD_EFFECT_BINDING_BAND, TRUE))
                            gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 6;
                        else
                            gBattleMoveDamage = gBattleMons[gActiveBattler].maxHP / 8;

                        if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    } else  // broke free
                    {
                        gBattleMons[gActiveBattler].status2 &= ~(STATUS2_WRAPPED);

                        if (gVolatileStructs[gActiveBattler].wrapAbility) {
                            gBattleScripting.abilityPopupOverwrite = gVolatileStructs[gActiveBattler].wrapAbility;
                            PREPARE_ABILITY_BUFFER(gBattleTextBuff1, gVolatileStructs[gActiveBattler].wrapAbility);
                            gBattlescriptCurrInstr = BattleScript_WrapEndsAbility;
                        } else {
                            PREPARE_MOVE_BUFFER(gBattleTextBuff1, gBattleStruct->wrappedMove[gActiveBattler]);
                            gBattlescriptCurrInstr = BattleScript_WrapEnds;
                        }

                        gVolatileStructs[gEffectBattler].wrapAbility = ABILITY_NONE;
                    }
                    BattleScriptExecute(gBattlescriptCurrInstr);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_OCTOLOCK:

                if (gVolatileStructs[gActiveBattler].octolock && !IsStatDropBlocked(gActiveBattler, STAT_DEF, FALSE) &&
                    !IsStatDropBlocked(gActiveBattler, STAT_SPDEF, FALSE) && !BattlerHasHoldEffect(gActiveBattler, HOLD_EFFECT_CLEAR_AMULET, TRUE)) {
                    gBattlerTarget = gActiveBattler;
                    BattleScriptExecute(BattleScript_OctolockEndTurn);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_UPROAR:  // uproar
                if (gBattleMons[gActiveBattler].status2 & STATUS2_UPROAR) {
                    for (gBattlerAttacker = 0; gBattlerAttacker < gBattlersCount; gBattlerAttacker++) {
                        if ((gBattleMons[gBattlerAttacker].status1 & STATUS1_SLEEP) && !IsSoundproof(gBattlerAttacker)) {
                            gBattleMons[gBattlerAttacker].status1 &= ~(STATUS1_SLEEP);
                            gBattleMons[gBattlerAttacker].status2 &= ~(STATUS2_NIGHTMARE);
                            BattleScriptExecute(BattleScript_MonWokeUpInUproar);
                            gActiveBattler = gBattlerAttacker;
                            BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[gActiveBattler].status1);
                            MarkBattlerForControllerExec(gActiveBattler);
                            break;
                        }
                    }
                    if (gBattlerAttacker != gBattlersCount) {
                        effect = 2;  // a pokemon was awaken
                        break;
                    } else {
                        gBattlerAttacker = gActiveBattler;
                        gBattleMons[gActiveBattler].status2 -= STATUS2_UPROAR_TURN(1);  // uproar timer goes down
                        if (WasUnableToUseMove(gActiveBattler)) {
                            CancelMultiTurnMoves(gActiveBattler);
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_UPROAR_ENDS;
                        } else if (gBattleMons[gActiveBattler].status2 & STATUS2_UPROAR) {
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_UPROAR_CONTINUES;
                            gBattleMons[gActiveBattler].status2 |= STATUS2_MULTIPLETURNS;
                        } else {
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_UPROAR_ENDS;
                            CancelMultiTurnMoves(gActiveBattler);
                        }
                        BattleScriptExecute(BattleScript_PrintUproarOverTurns);
                        effect = 1;
                    }
                }
                if (effect != 2) gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_THRASH:  // thrash
                if (gBattleMons[gActiveBattler].status2 & STATUS2_LOCK_CONFUSE) {
                    gBattleMons[gActiveBattler].status2 -= STATUS2_LOCK_CONFUSE_TURN(1);
                    if (WasUnableToUseMove(gActiveBattler))
                        CancelMultiTurnMoves(gActiveBattler);
                    else if (!(gBattleMons[gActiveBattler].status2 & STATUS2_LOCK_CONFUSE) && (gBattleMons[gActiveBattler].status2 & STATUS2_MULTIPLETURNS)) {
                        gBattleMons[gActiveBattler].status2 &= ~(STATUS2_MULTIPLETURNS);
                        if (!(gBattleMons[gActiveBattler].status2 & STATUS2_CONFUSION)) {
                            gBattleScripting.moveEffect = MOVE_EFFECT_CONFUSION | MOVE_EFFECT_AFFECTS_USER;
                            SetMoveEffect(TRUE, 0);
                            if (gBattleMons[gActiveBattler].status2 & STATUS2_CONFUSION) BattleScriptExecute(BattleScript_ThrashConfuses);
                            effect++;
                        }
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_FLINCH:  // reset flinch
                gBattleMons[gActiveBattler].status2 &= ~(STATUS2_FLINCHED);
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_DISABLE:  // disable
                if (gVolatileStructs[gActiveBattler].disableTimer != 0) {
                    for (i = 0; i < MAX_MON_MOVES; i++) {
                        if (gVolatileStructs[gActiveBattler].disabledMove == gBattleMons[gActiveBattler].moves[i]) break;
                    }
                    if (i == MAX_MON_MOVES)  // pokemon does not have the disabled move anymore
                    {
                        gVolatileStructs[gActiveBattler].disabledMove = 0;
                        gVolatileStructs[gActiveBattler].disableTimer = 0;
                    } else if (--gVolatileStructs[gActiveBattler].disableTimer == 0)  // disable ends
                    {
                        gVolatileStructs[gActiveBattler].disabledMove = 0;
                        BattleScriptExecute(BattleScript_DisabledNoMore);
                        effect++;
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_ENCORE:  // encore
                if (gVolatileStructs[gActiveBattler].encoreTimer != 0) {
                    if (gBattleMons[gActiveBattler].moves[gVolatileStructs[gActiveBattler].encoredMovePos] !=
                        gVolatileStructs[gActiveBattler].encoredMove)  // pokemon does not have the encored move anymore
                    {
                        gVolatileStructs[gActiveBattler].encoredMove = 0;
                        gVolatileStructs[gActiveBattler].encoreTimer = 0;
                    } else if (--gVolatileStructs[gActiveBattler].encoreTimer == 0 ||
                               gBattleMons[gActiveBattler].pp[gVolatileStructs[gActiveBattler].encoredMovePos] == 0) {
                        gVolatileStructs[gActiveBattler].encoredMove = 0;
                        gVolatileStructs[gActiveBattler].encoreTimer = 0;
                        BattleScriptExecute(BattleScript_EncoredNoMore);
                        effect++;
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_LOCK_ON:  // lock-on decrement
                if (gStatuses3[gActiveBattler] & STATUS3_ALWAYS_HITS) gStatuses3[gActiveBattler] -= STATUS3_ALWAYS_HITS_TURN(1);
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_GHASTLY_ECHO:
                if (gVolatileStructs[gActiveBattler].ghastlyEchoTimer && --gVolatileStructs[gActiveBattler].ghastlyEchoTimer == 0)
                    gStatuses4[gActiveBattler] &= ~STATUS4_GHASTLY_ECHO;
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_COILED_UP:
                if ((gStatuses4[gActiveBattler] & STATUS4_COILED) && (gBattleMoves[gLastMoves[gActiveBattler]].flags & FLAG_STRONG_JAW_BOOST) &&
                    !GetAbilityState(gActiveBattler, ABILITY_SIDEWINDER))
                    gStatuses4[gActiveBattler] &= ~(STATUS4_COILED);
                else
                    SetAbilityState(gActiveBattler, ABILITY_SIDEWINDER, FALSE);

                if (gStatuses4[gActiveBattler] & STATUS4_CUTTHROAT &&
                    IsKeenEdge(gActiveBattler, gLastMoves[gActiveBattler], GetTypeBeforeUsingMove(gLastMoves[gActiveBattler], gActiveBattler)))
                    gStatuses4[gActiveBattler] &= ~STATUS4_CUTTHROAT;

                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_TAUNT:  // taunt
                if (gVolatileStructs[gActiveBattler].tauntTimer && --gVolatileStructs[gActiveBattler].tauntTimer == 0) {
                    BattleScriptExecute(BattleScript_BufferEndTurn);
                    PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_TAUNT);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_YAWN:  // yawn
                if (gStatuses3[gActiveBattler] & STATUS3_YAWN) {
                    gStatuses3[gActiveBattler] -= STATUS3_YAWN_TURN(1);
                    if (!(gStatuses3[gActiveBattler] & STATUS3_YAWN) && CanSleep(gActiveBattler)) {
                        CancelMultiTurnMoves(gActiveBattler);
                        gEffectBattler = gActiveBattler;

                        gBattleMons[gActiveBattler].status1 |= (Random() & 3) + 2;
                        BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[gActiveBattler].status1);
                        MarkBattlerForControllerExec(gActiveBattler);
                        BattleScriptExecute(BattleScript_YawnMakesAsleep);
                        effect++;
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_LASER_FOCUS:
                if (gStatuses3[gActiveBattler] & STATUS3_LASER_FOCUS) {
                    if (gVolatileStructs[gActiveBattler].laserFocusTimer == 0 || --gVolatileStructs[gActiveBattler].laserFocusTimer == 0)
                        gStatuses3[gActiveBattler] &= ~(STATUS3_LASER_FOCUS);
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_EMBARGO:
                if (gStatuses3[gActiveBattler] & STATUS3_EMBARGO) {
                    if (gVolatileStructs[gActiveBattler].embargoTimer == 0 || --gVolatileStructs[gActiveBattler].embargoTimer == 0) {
                        gStatuses3[gActiveBattler] &= ~(STATUS3_EMBARGO);
                        BattleScriptExecute(BattleScript_EmbargoEndTurn);
                        effect++;
                    }
                }

                gVolatileStructs[gActiveBattler].substituteDestroyedThisTurn = FALSE;

                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_MAGNET_RISE:
                if (gStatuses3[gActiveBattler] & STATUS3_MAGNET_RISE) {
                    if (gVolatileStructs[gActiveBattler].magnetRiseTimer == 0 || --gVolatileStructs[gActiveBattler].magnetRiseTimer == 0) {
                        gStatuses3[gActiveBattler] &= ~(STATUS3_MAGNET_RISE);
                        BattleScriptExecute(BattleScript_BufferEndTurn);
                        PREPARE_STRING_BUFFER(gBattleTextBuff1, STRINGID_ELECTROMAGNETISM);
                        effect++;
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_TELEKINESIS:
                if (gStatuses3[gActiveBattler] & STATUS3_TELEKINESIS) {
                    if (gVolatileStructs[gActiveBattler].telekinesisTimer == 0 || --gVolatileStructs[gActiveBattler].telekinesisTimer == 0) {
                        gStatuses3[gActiveBattler] &= ~(STATUS3_TELEKINESIS);
                        BattleScriptExecute(BattleScript_TelekinesisEndTurn);
                        effect++;
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_HEALBLOCK:
                if (gStatuses3[gActiveBattler] & STATUS3_HEAL_BLOCK) {
                    if (gVolatileStructs[gActiveBattler].healBlockTimer == 0 || --gVolatileStructs[gActiveBattler].healBlockTimer == 0) {
                        gStatuses3[gActiveBattler] &= ~(STATUS3_HEAL_BLOCK);
                        BattleScriptExecute(BattleScript_BufferEndTurn);
                        PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_HEAL_BLOCK);
                        effect++;
                    }
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_ROOST:  // Return flying type.
                if (gBattleResources->flags->flags[gActiveBattler] & RESOURCE_FLAG_ROOST) {
                    gBattleResources->flags->flags[gActiveBattler] &= ~(RESOURCE_FLAG_ROOST);
                    gBattleMons[gActiveBattler].type1 = gBattleStruct->roostTypes[gActiveBattler][0];
                    gBattleMons[gActiveBattler].type2 = gBattleStruct->roostTypes[gActiveBattler][1];
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_ELECTRIFY:
                gStatuses4[gActiveBattler] &= ~(STATUS4_ELECTRIFIED);
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_POWDER:
                gBattleMons[gActiveBattler].status2 &= ~(STATUS2_POWDER);
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_THROAT_CHOP:
                if (gVolatileStructs[gActiveBattler].throatChopTimer && --gVolatileStructs[gActiveBattler].throatChopTimer == 0) {
                    BattleScriptExecute(BattleScript_ThroatChopEndTurn);
                    effect++;
                }
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_SLOW_START:
                if (gVolatileStructs[gActiveBattler].slowStartTimer) {
                    gVolatileStructs[gActiveBattler].slowStartTimer--;

                    if (gVolatileStructs[gActiveBattler].slowStartTimer == 0 && (BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_SLOW_START))) {
                        BattleScriptExecute(BattleScript_SlowStartEnds);
                        effect++;
                    } else if (gVolatileStructs[gActiveBattler].slowStartTimer == 0 && (BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_LETHARGY))) {
                        BattleScriptExecute(BattleScript_LethargyEnds);
                        effect++;
                    }
                }

                if (BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_DISCIPLINE) && !BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_GORILLA_TACTICS) &&
                    !BATTLER_HAS_ABILITY(gActiveBattler, ABILITY_SAGE_POWER) && !HOLD_EFFECT_CHOICE(GetBattlerHoldEffect(gActiveBattler, FALSE)) &&
                    gVolatileStructs[gActiveBattler].disciplineCounter) {
                    gVolatileStructs[gActiveBattler].disciplineCounter--;
                    if (gVolatileStructs[gActiveBattler].disciplineCounter == 0) {
                        gBattleStruct->choicedMove[gActiveBattler] = MOVE_NONE;
                        BattleScriptExecute(BattleScript_DisciplineLockEnds);
                        effect++;
                    }
                }
                gBattleStruct->turnEffectsTracker++;

                break;
            case ENDTURN_PLASMA_FISTS:
                gStatuses4[gActiveBattler] &= ~(STATUS4_PLASMA_FISTS);
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_GENERIC_BATTLER_TIMERS:
                if (!gVolatileStructs[gActiveBattler].started.fear) {
                    gStatuses4[gActiveBattler] &= ~STATUS4_FEAR;
                    gVolatileStructs[gActiveBattler].fear = FALSE;
                }
#define CLEAR_ONE_TURN(flag) \
    if (!gVolatileStructs[gActiveBattler].started.flag) gVolatileStructs[gActiveBattler].flag = FALSE;
                CLEAR_ONE_TURN(rapidResponse)
                CLEAR_ONE_TURN(readiedAction)
                CLEAR_ONE_TURN(showdownMode)
                CLEAR_ONE_TURN(violentRush)
                CLEAR_ONE_TURN(onTheProwl)
#undef CLEAR_ONE_TURN
#define SUBTRACT_VOLATILE_TIMER(flag) \
    if (gVolatileStructs[gActiveBattler].flag && !gVolatileStructs[gActiveBattler].started.flag) gVolatileStructs[gActiveBattler].flag--;
                SUBTRACT_VOLATILE_TIMER(dazed)
                SUBTRACT_VOLATILE_TIMER(trepidation)
                SUBTRACT_VOLATILE_TIMER(drenched)
#undef SUBTRACT_VOLATILE_TIMER
                gBattleStruct->turnEffectsTracker++;
                break;
            case ENDTURN_BATTLER_COUNT:  // done
                gLastChosenMove[gActiveBattler] = gChosenMoveByBattler[gActiveBattler];
                gBattleStruct->turnEffectsTracker = 0;
                gBattleStruct->turnEffectsBattlerId++;
                break;
        }

        if (effect != 0) return effect;
    }
    gHitMarker &= ~(HITMARKER_GRUDGE | HITMARKER_SKIP_DMG_TRACK);
    return 0;
}

bool8 HandleWishPerishSongOnTurnEnd(void) {
    gHitMarker |= (HITMARKER_GRUDGE | HITMARKER_SKIP_DMG_TRACK);

    switch (gBattleStruct->wishPerishSongState) {
        case 0:
            while (gBattleStruct->wishPerishSongBattlerId < gBattlersCount) {
                gActiveBattler = gBattleStruct->wishPerishSongBattlerId;
                if (gAbsentBattlerFlags & 1 << gActiveBattler) {
                    gBattleStruct->wishPerishSongBattlerId++;
                    continue;
                }

                gBattleStruct->wishPerishSongBattlerId++;
                if (gWishFutureKnock.futureSightCounter[gActiveBattler] != 0 && --gWishFutureKnock.futureSightCounter[gActiveBattler] == 0 &&
                    gBattleMons[gActiveBattler].hp != 0) {
                    if (gWishFutureKnock.futureSightMove[gActiveBattler] == MOVE_FUTURE_SIGHT)
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_FUTURE_SIGHT;
                    else
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_DOOM_DESIRE;

                    PREPARE_MOVE_BUFFER(gBattleTextBuff1, gWishFutureKnock.futureSightMove[gActiveBattler]);

                    gBattlerTarget = gActiveBattler;
                    gBattlerAttacker = gWishFutureKnock.futureSightAttacker[gActiveBattler];
                    gTurnStructs[gBattlerTarget].dmg = 0xFFFF;
                    gCurrentMove = gWishFutureKnock.futureSightMove[gActiveBattler];
                    SetTypeBeforeUsingMove(gCurrentMove, gActiveBattler);
                    BattleScriptExecute(BattleScript_MonTookFutureAttack);

                    if (gWishFutureKnock.futureSightCounter[gActiveBattler] == 0 && gWishFutureKnock.futureSightCounter[gActiveBattler ^ BIT_FLANK] == 0) {
                        gSideStatuses[GET_BATTLER_SIDE(gBattlerTarget)] &= ~(SIDE_STATUS_FUTUREATTACK);
                    }
                    return TRUE;
                }
            }
            gBattleStruct->wishPerishSongState = 1;
            gBattleStruct->wishPerishSongBattlerId = 0;
            FALLTHROUGH
        case 1:
            while (gBattleStruct->wishPerishSongBattlerId < gBattlersCount) {
                gActiveBattler = gBattlerAttacker = gBattlerByTurnOrder[gBattleStruct->wishPerishSongBattlerId];
                if (gAbsentBattlerFlags & 1 << gActiveBattler) {
                    gBattleStruct->wishPerishSongBattlerId++;
                    continue;
                }
                gBattleStruct->wishPerishSongBattlerId++;
                if (gStatuses3[gActiveBattler] & STATUS3_PERISH_SONG) {
                    PREPARE_BYTE_NUMBER_BUFFER(gBattleTextBuff1, 1, gVolatileStructs[gActiveBattler].perishSongTimer);
                    if (gVolatileStructs[gActiveBattler].perishSongTimer == 0) {
                        gStatuses3[gActiveBattler] &= ~STATUS3_PERISH_SONG;
                        gBattleMoveDamage = gBattleMons[gActiveBattler].hp;
                        gBattlescriptCurrInstr = BattleScript_PerishSongTakesLife;
                    } else {
                        gVolatileStructs[gActiveBattler].perishSongTimer--;
                        gBattlescriptCurrInstr = BattleScript_PerishSongCountGoesDown;
                    }
                    BattleScriptExecute(gBattlescriptCurrInstr);
                    return TRUE;
                }
            }
            // Hm...
            {
                u8* state = &gBattleStruct->wishPerishSongState;
                *state = 2;
                gBattleStruct->wishPerishSongBattlerId = 0;
            }
            FALLTHROUGH
        case 2:
            if ((gBattleTypeFlags & BATTLE_TYPE_ARENA) && gBattleStruct->arenaTurnCounter == 2 && gBattleMons[0].hp != 0 && gBattleMons[1].hp != 0) {
                s32 i;

                for (i = 0; i < 2; i++) CancelMultiTurnMoves(i);

                gBattlescriptCurrInstr = BattleScript_ArenaDoJudgment;
                BattleScriptExecute(BattleScript_ArenaDoJudgment);
                gBattleStruct->wishPerishSongState++;
                return TRUE;
            }
            break;
    }

    gHitMarker &= ~(HITMARKER_GRUDGE | HITMARKER_SKIP_DMG_TRACK);

    return FALSE;
}

#define FAINTED_ACTIONS_MAX_CASE 7

bool8 HandleFaintedMonActions(void) {
    if (gBattleTypeFlags & BATTLE_TYPE_SAFARI) return FALSE;
    do {
        s32 i;
        switch (gBattleStruct->faintedActionsState) {
            case 0:
                gBattleStruct->faintedActionsBattlerId = 0;
                gBattleStruct->faintedActionsState++;
                for (i = 0; i < gBattlersCount; i++) {
                    if (gAbsentBattlerFlags & 1 << i && !HasNoMonsToSwitch(i, PARTY_SIZE, PARTY_SIZE)) gAbsentBattlerFlags &= ~(1 << i);
                }
                FALLTHROUGH
            case 1:
                do {
                    gBattlerFainted = gBattlerTarget = gBattleStruct->faintedActionsBattlerId;
                    if (gBattleMons[gBattleStruct->faintedActionsBattlerId].hp == 0 &&
                        !(gBattleStruct->givenExpMons & 1 << gBattlerPartyIndexes[gBattleStruct->faintedActionsBattlerId]) &&
                        !(gAbsentBattlerFlags & 1 << gBattleStruct->faintedActionsBattlerId)) {
                        BattleScriptExecute(BattleScript_GiveExp);
                        gBattleStruct->faintedActionsState = 2;
                        return TRUE;
                    }
                } while (++gBattleStruct->faintedActionsBattlerId != gBattlersCount);
                gBattleStruct->faintedActionsState = 3;
                break;
            case 2:
                OpponentSwitchInResetSentPokesToOpponentValue(gBattlerFainted);
                if (++gBattleStruct->faintedActionsBattlerId == gBattlersCount)
                    gBattleStruct->faintedActionsState = 3;
                else
                    gBattleStruct->faintedActionsState = 1;

                // Don't switch mons until all pokemon performed their actions or the battle's over.
                if (gBattleOutcome == 0 && !NoAliveMonsForEitherParty() && gCurrentTurnActionNumber != gBattlersCount) {
                    gAbsentBattlerFlags |= 1 << gBattlerFainted;
                    return FALSE;
                }
                break;
            case 3:
                // Don't switch mons until all pokemon performed their actions or the battle's over.
                if (gBattleOutcome == 0 && !NoAliveMonsForEitherParty() && gCurrentTurnActionNumber != gBattlersCount) {
                    return FALSE;
                }
                gBattleStruct->faintedActionsBattlerId = 0;
                gBattleStruct->faintedActionsState++;
                FALLTHROUGH
            case 4:
                do {
                    gBattlerFainted = gBattlerTarget = gBattleStruct->faintedActionsBattlerId;
                    if (gBattleMons[gBattleStruct->faintedActionsBattlerId].hp == 0 && !(gAbsentBattlerFlags & 1 << gBattleStruct->faintedActionsBattlerId)) {
                        BattleScriptExecute(BattleScript_HandleFaintedMon);
                        gBattleStruct->faintedActionsState = 5;
                        return TRUE;
                    }
                } while (++gBattleStruct->faintedActionsBattlerId != gBattlersCount);
                gBattleStruct->faintedActionsState = 6;
                break;
            case 5:
                if (++gBattleStruct->faintedActionsBattlerId == gBattlersCount)
                    gBattleStruct->faintedActionsState = 6;
                else
                    gBattleStruct->faintedActionsState = 4;
                break;
            case 6:
                if (ItemBattleEffects(1, 0, TRUE)) return TRUE;
                gBattleStruct->faintedActionsState++;
                break;
            case FAINTED_ACTIONS_MAX_CASE:
                break;
        }
    } while (gBattleStruct->faintedActionsState != FAINTED_ACTIONS_MAX_CASE);
    return FALSE;
}

void TryClearRageAndFuryCutter(void) {
    s32 i;
    for (i = 0; i < gBattlersCount; i++) {
        if ((gBattleMons[i].status2 & STATUS2_RAGE) && gChosenMoveByBattler[i] != MOVE_RAGE) gBattleMons[i].status2 &= ~(STATUS2_RAGE);
        if (gVolatileStructs[i].furyCutterCounter != 0 && gChosenMoveByBattler[i] != MOVE_FURY_CUTTER) gVolatileStructs[i].furyCutterCounter = 0;
    }
}

enum {
    CANCELLER_FLAGS,
    CANCELLER_ASLEEP,
    CANCELLER_FROZEN,
    CANCELLER_TRUANT,
    CANCELLER_RECHARGE,
    CANCELLER_FLINCH,
    CANCELLER_DISABLED,
    CANCELLER_GRAVITY,
    CANCELLER_HEAL_BLOCKED,
    CANCELLER_TAUNTED,
    CANCELLER_IMPRISONED,
    CANCELLER_PARALYSED,
    CANCELLER_BIDE,
    CANCELLER_THAW,
    CANCELLER_POWDER_MOVE,
    CANCELLER_POWDER_STATUS,
    CANCELLER_THROAT_CHOP,
    CANCELLER_SKY_DROP,
    CANCELLER_QUICK_GUARD,
    CANCELLER_PSYCHIC_TERRAIN,
    CANCELLER_CONFUSED,
    CANCELLER_MULTIHIT_MOVES,
    CANCELLER_END,
};

u16 IsPowderImmune(int battler, int checkMoldBreaker) {
    if (IsMyceliumMightActive(gBattlerAttacker)) return FALSE;
    if (IS_BATTLER_OF_TYPE(battler, TYPE_GRASS)) return TRUE;
    if (BattlerHasHoldEffect(battler, HOLD_EFFECT_SAFETY_GOGGLES, TRUE)) return TRUE;
    RETURN_ABILITY_IF_FLAG(battler, checkMoldBreaker, powderImmune)
    if (IS_BATTLER_OF_TYPE(battler, TYPE_BUG)) RETURN_ABILITY_IF_FLAG(battler, checkMoldBreaker, pollinateImmunities)
    return FALSE;
}

u8 AtkCanceller_UnableToUseMove(void) {
    u8 effect = 0;
    s32* bideDmg = &gBattleScripting.bideDmg;
    do {
        switch (gBattleStruct->atkCancellerTracker) {
            case CANCELLER_FLAGS:  // flags clear
                gBattleMons[gBattlerAttacker].status2 &= ~(STATUS2_DESTINY_BOND);
                gStatuses3[gBattlerAttacker] &= ~(STATUS3_GRUDGE);
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_ASLEEP:  // check being asleep
                if (gBattleMons[gBattlerAttacker].status1 & STATUS1_SLEEP && !(gProcessingExtraAttacks && gTurnStructs[gBattlerAttacker].sleepTalk)) {
                    if (UproarWakeUpCheck(gBattlerAttacker)) {
                        gBattleMons[gBattlerAttacker].status1 &= ~(STATUS1_SLEEP);
                        gBattleMons[gBattlerAttacker].status2 &= ~(STATUS2_NIGHTMARE);
                        BattleScriptCall(BattleScript_MoveUsedWokeUp);
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_WOKE_UP_UPROAR;
                        effect = 3;
                    } else {
                        u8 toSub;
                        if (BATTLER_HAS_ABILITY(gBattlerAttacker, ABILITY_EARLY_BIRD))
                            toSub = 2;
                        else
                            toSub = 1;

                        if ((gBattleMons[gBattlerAttacker].status1 & STATUS1_SLEEP) < toSub)
                            gBattleMons[gBattlerAttacker].status1 &= ~(STATUS1_SLEEP);
                        else
                            gBattleMons[gBattlerAttacker].status1 -= toSub;

                        if (gBattleMons[gBattlerAttacker].status1 & STATUS1_SLEEP) {
                            if (gChosenMove != MOVE_SNORE && gChosenMove != MOVE_SLEEP_TALK) {
                                gActiveBattler = gBattlerAttacker;
                                BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[gBattlerAttacker].status1);
                                MarkBattlerForControllerExec(gBattlerAttacker);
                                gBattlescriptCurrInstr = BattleScript_MoveUsedIsAsleep;
                                gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                                effect = 1;
                            }
                        } else {
                            gBattleMons[gBattlerAttacker].status2 &= ~(STATUS2_NIGHTMARE);
                            BattleScriptCall(BattleScript_MoveUsedWokeUp);
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_WOKE_UP;
                            effect = 3;
                        }
                    }
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_FROZEN:  // check being frozen
                if (gBattleMons[gBattlerAttacker].status1 & STATUS1_FREEZE && !(gBattleMoves[gCurrentMove].flags & FLAG_THAW_USER)) {
                    if (Random() % 5) {
                        gBattlescriptCurrInstr = BattleScript_MoveUsedIsFrozen;
                        gHitMarker |= HITMARKER_NO_ATTACKSTRING;
                        effect = 1;
                    } else  // unfreeze
                    {
                        gBattleMons[gBattlerAttacker].status1 &= ~(STATUS1_FREEZE);
                        BattleScriptCall(BattleScript_MoveUsedUnfroze);
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_DEFROSTED;
                        effect = 2;
                    }
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_SKY_DROP:
                if (gVolatileStructs[gBattlerAttacker].skyDropped) {
                    gBattlescriptCurrInstr = BattleScript_SkyDropInAir;
                    gHitMarker |= HITMARKER_NO_ATTACKSTRING;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_QUICK_GUARD:
                if (GetBattlerSide(gBattlerAttacker) != GetBattlerSide(gBattlerTarget) && gSideTimers[GetBattlerSide(gBattlerTarget)].quickGuardTimer &&
                    !gProcessingExtraAttacks && GetMovePriority(gBattlerAttacker, gCurrentMove, gBattlerTarget) > 0) {
                    gBattlescriptCurrInstr = BattleScript_ButItFailed;
                    gHitMarker |= HITMARKER_NO_ATTACKSTRING;
                    effect = TRUE;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_TRUANT:  // truant
                if (GetAbilityState(gBattlerAttacker, ABILITY_TRUANT) && !IS_MOVE_STATUS(gCurrentMove)) {
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    SetActiveMultistringChooser(B_MSG_LOAFING);
                    gBattlerAbility = gBattlerAttacker;
                    SetActiveAbilityPopupOverride(ABILITY_TRUANT);
                    gBattlescriptCurrInstr = BattleScript_TruantLoafingAround;
                    gMoveResultFlags |= MOVE_RESULT_MISSED;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_RECHARGE:  // recharge
                if (gBattleMons[gBattlerAttacker].status2 & STATUS2_RECHARGE && !gProcessingExtraAttacks) {
                    gBattleMons[gBattlerAttacker].status2 &= ~(STATUS2_RECHARGE);
                    gVolatileStructs[gBattlerAttacker].rechargeTimer = 0;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedMustRecharge;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_FLINCH:  // flinch
                if (gBattleMons[gBattlerAttacker].status2 & STATUS2_FLINCHED && !gProcessingExtraAttacks) {
                    gRoundStructs[gBattlerAttacker].flinchImmobility = TRUE;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedFlinched;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_DISABLED:  // disabled move
                if (gVolatileStructs[gBattlerAttacker].disabledMove == gCurrentMove && gVolatileStructs[gBattlerAttacker].disabledMove != 0) {
                    gRoundStructs[gBattlerAttacker].usedDisabledMove = TRUE;
                    gBattleScripting.battler = gBattlerAttacker;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedIsDisabled;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_HEAL_BLOCKED:
                if (IsHealBlockPreventingMove(gBattlerAttacker, gCurrentMove)) {
                    gRoundStructs[gBattlerAttacker].usedHealBlockedMove = TRUE;
                    gBattleScripting.battler = gBattlerAttacker;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedHealBlockPrevents;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_GRAVITY:
                if (gFieldStatuses & STATUS_FIELD_GRAVITY && IsGravityPreventingMove(gCurrentMove)) {
                    gRoundStructs[gBattlerAttacker].usedGravityPreventedMove = TRUE;
                    gBattleScripting.battler = gBattlerAttacker;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedGravityPrevents;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_TAUNTED:  // taunt
                if (gVolatileStructs[gBattlerAttacker].tauntTimer && gBattleMoves[gCurrentMove].power == 0) {
                    gRoundStructs[gBattlerAttacker].usedTauntedMove = TRUE;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedIsTaunted;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_IMPRISONED:  // imprisoned
                if (GetImprisonedMovesCount(gBattlerAttacker, gCurrentMove)) {
                    gRoundStructs[gBattlerAttacker].usedImprisonedMove = TRUE;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedIsImprisoned;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_CONFUSED:  // confusion
                gBattleStruct->atkCancellerTracker++;

                REQUIRE(gBattleMons[gBattlerAttacker].status2 & STATUS2_CONFUSION)
                REQUIRE(!gProcessingExtraAttacks)

                if ((--gBattleMons[gBattlerAttacker].status2 & STATUS2_CONFUSION) == 0) {
                    BattleScriptCall(BattleScript_MoveUsedIsConfusedNoMore);
                    effect = 3;
                } else if (Random() % 3 == 0) {
                    Type moveType = TYPE_MYSTERY;
                    gBattlerTarget = gBattlerAttacker;
                    gBattleMoveDamage = CalculateMoveDamage(MOVE_NONE,
                                                            gBattlerAttacker,
                                                            gBattlerAttacker,
                                                            &moveType,
                                                            IsAbilityOnSide(BATTLE_OPPOSITE(gBattlerAttacker), ABILITY_COSMIC_DAZE) ? 80 : 40,
                                                            FALSE,
                                                            0,
                                                            TRUE);
                    gRoundStructs[gBattlerAttacker].confusionSelfDmg = TRUE;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    gBattlerTarget = gBattlerAttacker;
                    SetActiveMultistringChooser(TRUE);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedIsConfused;
                    effect = 1;
                } else {
                    gBattleCommunication[MULTISTRING_CHOOSER] = FALSE;
                    BattleScriptCall(BattleScript_MoveUsedIsConfused);
                    effect = 3;
                }
                break;
            case CANCELLER_PARALYSED:  // paralysis
                // Paralyzed enemies will always move but will still have a speed penalty
                bool8 disableParalysisCancel = (isHellMode() && GET_BATTLER_SIDE(gBattlerAttacker) != B_SIDE_PLAYER);

                // Pokemon Champions paralysis chance is 12.5%, otherwise it's 25% chance
                u8 mod = B_USE_CHAMPIONS_PARALYSIS ? 8 : 4;
                bool8 isImmobilized = (Random() % mod) == 0;

                if (!gProcessingExtraAttacks && (gBattleMons[gBattlerAttacker].status1 & STATUS1_PARALYSIS) && isImmobilized && !disableParalysisCancel) {
                    gRoundStructs[gBattlerAttacker].prlzImmobility = TRUE;

                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedIsParalyzed;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_BIDE:  // bide
                if (!gProcessingExtraAttacks && gBattleMons[gBattlerAttacker].status2 & STATUS2_BIDE) {
                    gBattleMons[gBattlerAttacker].status2 -= STATUS2_BIDE_TURN(1);
                    if (gBattleMons[gBattlerAttacker].status2 & STATUS2_BIDE) {
                        gBattlescriptCurrInstr = BattleScript_BideStoringEnergy;
                    } else {
                        // This is removed in Emerald for some reason
                        // gBattleMons[gBattlerAttacker].status2 &= ~(STATUS2_MULTIPLETURNS);
                        if (gTakenDmg[gBattlerAttacker]) {
                            gCurrentMove = MOVE_BIDE;
                            *bideDmg = gTakenDmg[gBattlerAttacker] * 2;
                            gBattlerTarget = gTakenDmgByBattler[gBattlerAttacker];
                            if (gAbsentBattlerFlags & 1 << gBattlerTarget) gBattlerTarget = GetMoveTarget(gBattlerAttacker, MOVE_BIDE, 1);
                            gBattlescriptCurrInstr = BattleScript_BideAttack;
                        } else {
                            gBattlescriptCurrInstr = BattleScript_BideNoEnergyToAttack;
                        }
                    }
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_THAW:  // move thawing
                if (gBattleMons[gBattlerAttacker].status1 & STATUS1_FREEZE) {
                    if (!(gBattleMoves[gCurrentMove].effect == EFFECT_BURN_UP && !IS_BATTLER_OF_TYPE(gBattlerAttacker, TYPE_FIRE))) {
                        gBattleMons[gBattlerAttacker].status1 &= ~(STATUS1_FREEZE);
                        BattleScriptCall(BattleScript_MoveUsedUnfroze);
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_DEFROSTED_BY_MOVE;
                    }
                    effect = 2;
                }
                if (gBattleMons[gBattlerAttacker].status1 & STATUS1_FROSTBITE && (gBattleMoves[gCurrentMove].flags & FLAG_THAW_USER)) {
                    if (!(gBattleMoves[gCurrentMove].effect == EFFECT_BURN_UP && !IS_BATTLER_OF_TYPE(gBattlerAttacker, TYPE_FIRE))) {
                        gBattleMons[gBattlerAttacker].status1 &= ~STATUS1_FROSTBITE;
                        BattleScriptCall(BattleScript_MoveUsedUnfrostbite);
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_FROSTBITE_HEALED_BY_MOVE;
                    }
                    effect = 2;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_POWDER_MOVE:
                if ((gBattleMoves[gCurrentMove].flags & FLAG_POWDER) && (gBattlerAttacker != gBattlerTarget) &&
                    !IsMyceliumMightActive(gBattlerAttacker))  // Rage Powder targets the user
                {
                    if (IsPowderImmune(gBattlerTarget, TRUE)) {
                        // Script checks if it was actually blocked by the item
                        gLastUsedItem = gBattleMons[gBattlerTarget].item;
                        effect = 1;
                        gBattlescriptCurrInstr = BattleScript_PowderMoveNoEffect;
                    }
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_POWDER_STATUS:
                if (gBattleMons[gBattlerAttacker].status2 & STATUS2_POWDER) {
                    u32 moveType;
                    GET_MOVE_TYPE(gCurrentMove, moveType);
                    if (moveType == TYPE_FIRE) {
                        gRoundStructs[gBattlerAttacker].powderSelfDmg = TRUE;
                        gBattleMoveDamage = BATTLER_HAS_MAGIC_GUARD(gBattlerAttacker) ? 0 : (gBattleMons[gBattlerAttacker].maxHP / 4);
                        gBattlescriptCurrInstr = BattleScript_MoveUsedPowder;
                        effect = 1;
                    }
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_THROAT_CHOP:
                if (gVolatileStructs[gBattlerAttacker].throatChopTimer && IsSoundMove(gBattlerAttacker, gCurrentMove)) {
                    gRoundStructs[gBattlerAttacker].usedThroatChopPreventedMove = TRUE;
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedIsThroatChopPrevented;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_MULTIHIT_MOVES:
                gBattleStruct->atkCancellerTracker++;
                switch (GetMultihitType(gBattlerAttacker, gCurrentMove)) {
                    default:
                        continue;

                    case MULTIHIT_TWO:
                        gTurnStructs[gBattlerAttacker].multiHitCounter = 2;
                        break;

                    case MULTIHIT_THREE:
                    case MULTIHIT_TRIPLE_KICK:
                        gTurnStructs[gBattlerAttacker].multiHitCounter = 3;
                        break;

                    case MULTIHIT_FIVE:
                        gTurnStructs[gBattlerAttacker].multiHitCounter = 5;
                        break;

                    case MULTIHIT_TEN:
                    case MULTIHIT_TEN_CAN_MISS:
                        gTurnStructs[gBattlerAttacker].multiHitCounter = 10;
                        break;

                    case MULTIHIT_FOUR_OR_FIVE:
                        gTurnStructs[gBattlerAttacker].multiHitCounter = 4 + (Random() % 2);
                        break;

                    case MULTIHIT_TWO_TO_FIVE:
                        gTurnStructs[gBattlerAttacker].multiHitCounter = 2 + (Random() % 2) + 2 * (Random() % 3 == 0);
                        break;

                    case MULTIHIT_BEAT_UP: {
                        struct Pokemon* party;
                        int i;

                        if (GetBattlerSide(gBattlerAttacker) == B_SIDE_PLAYER)
                            party = gPlayerParty;
                        else
                            party = gEnemyParty;

                        for (i = 0; i < PARTY_SIZE; i++) {
                            if (GetMonData(&party[i], MON_DATA_HP) && GetMonData(&party[i], MON_DATA_SPECIES) != SPECIES_NONE &&
                                !GetMonData(&party[i], MON_DATA_IS_EGG) && !GetMonData(&party[i], MON_DATA_STATUS))
                                gTurnStructs[gBattlerAttacker].multiHitCounter++;
                        }
                        gBattleCommunication[0] = 0;  // For later
                    } break;
                }
                PREPARE_BYTE_NUMBER_BUFFER(gBattleScripting.multihitString, 1 + (gTurnStructs[gBattlerAttacker].multiHitCounter >= 10), 0)
                break;
            case CANCELLER_PSYCHIC_TERRAIN:
                if (IsBattlerTerrainAffected(gBattlerTarget, STATUS_FIELD_PSYCHIC_TERRAIN) && !gProcessingExtraAttacks &&
                    GetChosenMovePriority(gBattlerAttacker, gBattlerTarget) > 0 && GetBattlerSide(gBattlerAttacker) != GetBattlerSide(gBattlerTarget)) {
                    CancelMultiTurnMoves(gBattlerAttacker);
                    gBattlescriptCurrInstr = BattleScript_MoveUsedPsychicTerrainPrevents;
                    gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
                    effect = 1;
                }
                gBattleStruct->atkCancellerTracker++;
                break;
            case CANCELLER_END:
                break;
        }

    } while (gBattleStruct->atkCancellerTracker < CANCELLER_END && effect == 0);

    if (effect == 1) {
        gRoundStructs[gBattlerAttacker].attackCancelled = TRUE;
    } else if (effect == 2) {
        gActiveBattler = gBattlerAttacker;
        BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[gActiveBattler].status1);
        MarkBattlerForControllerExec(gActiveBattler);
    }
    return effect;
}

MultihitType GetMultihitType(int battler, MoveEnum move) {
    switch (gBattleMoves[move].hitCountOverride) {
        case 2:
            return MULTIHIT_TWO;

        case 3:
            return MULTIHIT_THREE;
    }

    switch (gBattleMoves[move].effect) {
        case EFFECT_MULTI_HIT:
            if (move == MOVE_WATER_SHURIKEN && BattlerHasAbility(battler, ABILITY_GIANT_SHURIKEN, FALSE)) return MULTIHIT_SINGLE;

            if (HasSkillLink(battler)) return MULTIHIT_FIVE;

            if (move == MOVE_WATER_SHURIKEN && BattlerHasAbility(battler, ABILITY_BATTLE_BOND, FALSE) && gBattleMons[battler].species == SPECIES_GRENINJA_ASH)
                return MULTIHIT_THREE;

            return BattlerHasHoldEffect(battler, HOLD_EFFECT_LOADED_DICE, FALSE) ? MULTIHIT_FOUR_OR_FIVE : MULTIHIT_TWO_TO_FIVE;

        case EFFECT_DOUBLE_HIT:
            if (gBattleMoves[move].argument == 3) return MULTIHIT_THREE;
            return MULTIHIT_TWO;

        case EFFECT_TRIPLE_KICK:
            if (HasSkillLink(battler)) return MULTIHIT_THREE;
            return MULTIHIT_TRIPLE_KICK;

        case EFFECT_TEN_HITS:
            if (HasSkillLink(battler)) return MULTIHIT_TEN;
            return MULTIHIT_TEN_CAN_MISS;

        case EFFECT_BEAT_UP:
            return MULTIHIT_BEAT_UP;
    }

    return MULTIHIT_SINGLE;
}

bool8 HasNoMonsToSwitch(u8 battler, u8 partyIdBattlerOn1, u8 partyIdBattlerOn2) {
    struct Pokemon* party;
    u8 id1, id2;
    s32 i;

    if (!(gBattleTypeFlags & BATTLE_TYPE_DOUBLE)) return FALSE;

    if (BATTLE_TWO_VS_ONE_OPPONENT && GetBattlerSide(battler) == B_SIDE_OPPONENT) {
        id2 = GetBattlerAtPosition(B_POSITION_OPPONENT_LEFT);
        id1 = GetBattlerAtPosition(B_POSITION_OPPONENT_RIGHT);
        party = gEnemyParty;

        if (partyIdBattlerOn1 == PARTY_SIZE) partyIdBattlerOn1 = gBattlerPartyIndexes[id2];
        if (partyIdBattlerOn2 == PARTY_SIZE) partyIdBattlerOn2 = gBattlerPartyIndexes[id1];

        for (i = 0; i < PARTY_SIZE; i++) {
            if (GetMonData(&party[i], MON_DATA_HP) != 0 && GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_NONE &&
                GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_EGG && i != partyIdBattlerOn1 && i != partyIdBattlerOn2 &&
                i != *(gBattleStruct->monToSwitchIntoId + id2) && i != id1[gBattleStruct->monToSwitchIntoId])
                break;
        }
        return (i == PARTY_SIZE);
    } else if (gBattleTypeFlags & BATTLE_TYPE_INGAME_PARTNER) {
        if (GetBattlerSide(battler) == B_SIDE_PLAYER)
            party = gPlayerParty;
        else
            party = gEnemyParty;

        id1 = ((battler & BIT_FLANK) / 2);
        for (i = id1 * 3; i < id1 * 3 + 3; i++) {
            if (GetMonData(&party[i], MON_DATA_HP) != 0 && GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_NONE &&
                GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_EGG)
                break;
        }
        return (i == id1 * 3 + 3);
    } else if (gBattleTypeFlags & BATTLE_TYPE_MULTI) {
        if (gBattleTypeFlags & BATTLE_TYPE_TOWER_LINK_MULTI) {
            if (GetBattlerSide(battler) == B_SIDE_PLAYER) {
                party = gPlayerParty;
                id2 = GetBattlerMultiplayerId(battler);
                id1 = GetLinkTrainerFlankId(id2);
            } else {
                party = gEnemyParty;
                if (battler == 1)
                    id1 = 0;
                else
                    id1 = 1;
            }
        } else {
            id2 = GetBattlerMultiplayerId(battler);

            if (GetBattlerSide(battler) == B_SIDE_PLAYER)
                party = gPlayerParty;
            else
                party = gEnemyParty;

            id1 = GetLinkTrainerFlankId(id2);
        }

        for (i = id1 * 3; i < id1 * 3 + 3; i++) {
            if (GetMonData(&party[i], MON_DATA_HP) != 0 && GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_NONE &&
                GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_EGG)
                break;
        }
        return (i == id1 * 3 + 3);
    } else if ((gBattleTypeFlags & BATTLE_TYPE_TWO_OPPONENTS) && GetBattlerSide(battler) == B_SIDE_OPPONENT) {
        party = gEnemyParty;

        if (battler == 1)
            id1 = 0;
        else
            id1 = 3;

        for (i = id1; i < id1 + 3; i++) {
            if (GetMonData(&party[i], MON_DATA_HP) != 0 && GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_NONE &&
                GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_EGG)
                break;
        }
        return (i == id1 + 3);
    } else {
        if (GetBattlerSide(battler) == B_SIDE_OPPONENT) {
            id2 = GetBattlerAtPosition(B_POSITION_OPPONENT_LEFT);
            id1 = GetBattlerAtPosition(B_POSITION_OPPONENT_RIGHT);
            party = gEnemyParty;
        } else {
            id2 = GetBattlerAtPosition(B_POSITION_PLAYER_LEFT);
            id1 = GetBattlerAtPosition(B_POSITION_PLAYER_RIGHT);
            party = gPlayerParty;
        }

        if (partyIdBattlerOn1 == PARTY_SIZE) partyIdBattlerOn1 = gBattlerPartyIndexes[id2];
        if (partyIdBattlerOn2 == PARTY_SIZE) partyIdBattlerOn2 = gBattlerPartyIndexes[id1];

        for (i = 0; i < PARTY_SIZE; i++) {
            if (GetMonData(&party[i], MON_DATA_HP) != 0 && GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_NONE &&
                GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_EGG && i != partyIdBattlerOn1 && i != partyIdBattlerOn2 &&
                i != *(gBattleStruct->monToSwitchIntoId + id2) && i != id1[gBattleStruct->monToSwitchIntoId])
                break;
        }
        return (i == PARTY_SIZE);
    }
}

static const u16 sWeatherFlagsInfo[][3] = {
    [ENUM_WEATHER_RAIN] = {WEATHER_RAIN_TEMPORARY, WEATHER_RAIN_PERMANENT, HOLD_EFFECT_DAMP_ROCK},
    [ENUM_WEATHER_RAIN_PRIMAL] = {WEATHER_RAIN_PRIMAL, WEATHER_RAIN_PRIMAL, HOLD_EFFECT_DAMP_ROCK},
    [ENUM_WEATHER_SUN] = {WEATHER_SUN_TEMPORARY, WEATHER_SUN_PERMANENT, HOLD_EFFECT_HEAT_ROCK},
    [ENUM_WEATHER_SUN_PRIMAL] = {WEATHER_SUN_PRIMAL, WEATHER_SUN_PRIMAL, HOLD_EFFECT_HEAT_ROCK},
    [ENUM_WEATHER_SANDSTORM] = {WEATHER_SANDSTORM_TEMPORARY, WEATHER_SANDSTORM_PERMANENT, HOLD_EFFECT_SMOOTH_ROCK},
    [ENUM_WEATHER_HAIL] = {WEATHER_HAIL_TEMPORARY, WEATHER_HAIL_PERMANENT, HOLD_EFFECT_ICY_ROCK},
    [ENUM_WEATHER_STRONG_WINDS] = {WEATHER_STRONG_WINDS, WEATHER_STRONG_WINDS, HOLD_EFFECT_NONE},
    [ENUM_WEATHER_FOG] = {WEATHER_FOG_TEMPORARY, WEATHER_FOG_PERMANENT, HOLD_EFFECT_SMOKE_BALL},
    [ENUM_WEATHER_DOWNPOUR] = {WEATHER_RAIN_DOWNPOUR, WEATHER_RAIN_DOWNPOUR, HOLD_EFFECT_DAMP_ROCK}
};

bool32 TryChangeBattleWeather(u8 battler, u32 weatherEnumId, bool32 viaAbility) {
    if (FlagGet(FLAG_PERMANENT_UNCHANGEABLE_WEATHER)) {
        return FALSE;
    }
    if ((gBattleWeather & WEATHER_PRIMAL_ANY) && (!viaAbility || (!BATTLER_HAS_ABILITY(battler, ABILITY_DESOLATE_LAND) && !BATTLER_HAS_ABILITY(battler, ABILITY_BLISTERING_SUN) &&
        !BATTLER_HAS_ABILITY(battler, ABILITY_PRIMORDIAL_SEA) && !BATTLER_HAS_ABILITY(battler, ABILITY_DELTA_STREAM)))) {
        return FALSE;
    } else if (weatherEnumId != ENUM_WEATHER_SUN_PRIMAL && weatherEnumId != ENUM_WEATHER_RAIN_PRIMAL && weatherEnumId != ENUM_WEATHER_STRONG_WINDS &&
               !WEATHER_HAS_EFFECT) {
        return FALSE;
    } else if (!(gBattleWeather & (sWeatherFlagsInfo[weatherEnumId][0] | sWeatherFlagsInfo[weatherEnumId][1]))) {
        gBattleWeather = (sWeatherFlagsInfo[weatherEnumId][0]);
        gFieldTimers.started.weather = TRUE;
        if (GetBattlerHoldEffect(battler, TRUE) == sWeatherFlagsInfo[weatherEnumId][2])
            gWishFutureKnock.weatherDuration = WEATHER_DURATION_EXTENDED;
        else
            gWishFutureKnock.weatherDuration = WEATHER_DURATION;

        return TRUE;
    }

    return FALSE;
}

bool32 SetPermanentWeather(u32 weatherEnumId) {
    if (FlagGet(FLAG_PERMANENT_UNCHANGEABLE_WEATHER)) {
        return FALSE;
    } else {
        gBattleWeather = (sWeatherFlagsInfo[weatherEnumId][0]);
        gWishFutureKnock.weatherDuration = 255;
        FlagSet(FLAG_PERMANENT_UNCHANGEABLE_WEATHER);

        return TRUE;
    }

    return FALSE;
}

bool8 UseOutOfTurnAttack(u8 battler, u8 target, AbilityEnum ability, MoveEnum move, u8 movePower) {
    if (gTurnStructs[battler].usedOutOfTurnMove) return FALSE;
    if (gBattleMons[battler].status1 & (STATUS1_SLEEP | STATUS1_FREEZE)) return FALSE;
    if (!IsBattlerAlive(battler) && !(ability && gBattleMoves[move].effect == EFFECT_EXPLOSION)) return FALSE;

    // used for Dancer, Parroting, etc. to ensure no copying of copied moves
    gTurnStructs[battler].usedOutOfTurnMove = TRUE;

    gQueuedExtraAttackData[++gQueuedAttackCount] = (struct ExtraAttackActionStruct){
        .ability = ability,
        .move = move,
        .attacker = battler,
        .target = target,
        .movePower = movePower,
    };

    return TRUE;
}

bool32 TryChangeBattleTerrain(u32 battler, u32 statusFlag, u8* timer) {
    if (!(gFieldStatuses & statusFlag) && !(gFieldStatuses & STATUS_FIELD_TERRAIN_PERMANENT)) {
        gFieldStatuses &= ~STATUS_FIELD_TERRAIN_ANY;
        gFieldStatuses |= statusFlag;
        gFieldTimers.started.terrain = TRUE;
        gFieldTimers.terrainBattlerId = battler;

        if (BattlerHasHoldEffect(battler, HOLD_EFFECT_TERRAIN_EXTENDER, TRUE))
            *timer = TERRAIN_DURATION_EXTENDED;
        else
            *timer = TERRAIN_DURATION;

        gBattleScripting.battler = battler;
        return TRUE;
    }

    return FALSE;
}

// Ability,     form >, form <=, hp divided
const HpTransformation gHpTransformations[] = {
    {ABILITY_SHIELDS_DOWN, SPECIES_MINIOR, SPECIES_MINIOR_CORE_RED, 2},
    {ABILITY_SHIELDS_DOWN, SPECIES_MINIOR_METEOR_BLUE, SPECIES_MINIOR_CORE_BLUE, 2},
    {ABILITY_SHIELDS_DOWN, SPECIES_MINIOR_METEOR_GREEN, SPECIES_MINIOR_CORE_GREEN, 2},
    {ABILITY_SHIELDS_DOWN, SPECIES_MINIOR_METEOR_INDIGO, SPECIES_MINIOR_CORE_INDIGO, 2},
    {ABILITY_SHIELDS_DOWN, SPECIES_MINIOR_METEOR_ORANGE, SPECIES_MINIOR_CORE_ORANGE, 2},
    {ABILITY_SHIELDS_DOWN, SPECIES_MINIOR_METEOR_VIOLET, SPECIES_MINIOR_CORE_VIOLET, 2},
    {ABILITY_SHIELDS_DOWN, SPECIES_MINIOR_METEOR_YELLOW, SPECIES_MINIOR_CORE_YELLOW, 2},
    {ABILITY_SCHOOLING, SPECIES_WISHIWASHI_SCHOOL, SPECIES_WISHIWASHI, 4},
    {ABILITY_APE_SHIFT, SPECIES_SLAKING_MEGA, SPECIES_SLAKING_MEGA_APE_SHIFT, 2},
    {ABILITY_REVELATION, SPECIES_UNOWN_REVELATION, SPECIES_UNOWN, 4},
    {ABILITY_LOCUST_SWARM, SPECIES_WISPYWASPY_HIVEMIND, SPECIES_WISPYWASPY, 4},
    {ABILITY_PUFFED_OUT, SPECIES_MINIOR_REDUX, SPECIES_MINIOR_REDUX_INFLATE, 2},
};

bool32 ShouldChangeFormHpBased(u32 battler) {
    u32 i;
    SpeciesEnum species = gBattleMons[battler].species;

    if (gBattleMons[battler].status2 & STATUS2_TRANSFORMED) return FALSE;
    if (!IsBattlerAlive(battler)) return FALSE;

    for (i = 0; i < ARRAY_COUNT(gHpTransformations); i++) {
        if (BattlerHasAbility(battler, gHpTransformations[i].ability, FALSE)) {
            if (gHpTransformations[i].ability == ABILITY_SCHOOLING && gBattleMons[battler].level < 20) continue;
            if (species == gHpTransformations[i].lowHpSpecies && gBattleMons[battler].hp > gBattleMons[battler].maxHP / gHpTransformations[i].hpFraction) {
                if (gHpTransformations[i].ability == ABILITY_SHIELDS_DOWN && GetAbilityState(battler, ABILITY_SHIELDS_DOWN)) {
                    return FALSE;
                }
                gBattleScripting.abilityPopupOverwrite = gHpTransformations[i].ability;
                UpdateAbilityStateIndicesForNewSpecies(gActiveBattler, gHpTransformations[i].highHpSpecies);
                gBattleMons[battler].species = gHpTransformations[i].highHpSpecies;
                return TRUE;
            }
            if (species == gHpTransformations[i].highHpSpecies && gBattleMons[battler].hp <= gBattleMons[battler].maxHP / gHpTransformations[i].hpFraction) {
                gBattleScripting.abilityPopupOverwrite = gHpTransformations[i].ability;
                UpdateAbilityStateIndicesForNewSpecies(gActiveBattler, gHpTransformations[i].lowHpSpecies);
                gBattleMons[battler].species = gHpTransformations[i].lowHpSpecies;
                return TRUE;
            }
        }
    }

    // Darmanitan
    if (species == SPECIES_DARMANITAN && (BattlerHasAbility(battler, ABILITY_ZEN_MODE, FALSE)) && gBattleMons[battler].hp != 0) {
        gBattleScripting.abilityPopupOverwrite = ABILITY_ZEN_MODE;
        gBattlerAttacker = battler;
        UpdateAbilityStateIndicesForNewSpecies(gActiveBattler, SPECIES_DARMANITAN_ZEN_MODE);
        gBattleMons[battler].species = SPECIES_DARMANITAN_ZEN_MODE;
        return TRUE;
    }

    // Darmanitan Galarian
    if (species == SPECIES_DARMANITAN_GALARIAN && (BattlerHasAbility(battler, ABILITY_ZEN_MODE, FALSE)) && gBattleMons[battler].hp != 0) {
        gBattleScripting.abilityPopupOverwrite = ABILITY_ZEN_MODE;
        gBattlerAttacker = battler;
        UpdateAbilityStateIndicesForNewSpecies(gActiveBattler, SPECIES_DARMANITAN_ZEN_MODE_GALARIAN);
        gBattleMons[battler].species = SPECIES_DARMANITAN_ZEN_MODE_GALARIAN;
        return TRUE;
    }

    // Castform
    if (BattlerHasAbility(battler, ABILITY_FORECAST, FALSE) && IsBattlerAlive(battler) && GET_BASE_SPECIES_ID(species) == SPECIES_CASTFORM) {
        int newSpecies = SPECIES_NONE;
        if (!IsWeatherActive(WEATHER_ANY))
            newSpecies = SPECIES_CASTFORM;
        else if (gBattleWeather & WEATHER_RAIN_ANY)
            newSpecies = SPECIES_CASTFORM_RAINY;
        else if (gBattleWeather & WEATHER_SUN_ANY)
            newSpecies = SPECIES_CASTFORM_SUNNY;
        else if (gBattleWeather & WEATHER_SANDSTORM_ANY)
            newSpecies = SPECIES_CASTFORM_SANDY;
        else if (gBattleWeather & WEATHER_FOG_ANY)
            newSpecies = SPECIES_CASTFORM_FOGGY;
        else if (gBattleWeather & WEATHER_HAIL_ANY)
            newSpecies = SPECIES_CASTFORM_SNOWY;
        else
            newSpecies = SPECIES_CASTFORM;

        if (newSpecies && newSpecies != species) {
            gBattleScripting.abilityPopupOverwrite = ABILITY_FORECAST;
            gBattlerAttacker = battler;
            UpdateAbilityStateIndicesForNewSpecies(gActiveBattler, newSpecies);
            gBattleMons[battler].species = newSpecies;
            return TRUE;
        }
    }

    // Cherrim
    if (gBattleMons[battler].species == SPECIES_CHERRIM && BattlerHasAbility(battler, ABILITY_FLOWER_GIFT, FALSE) && gBattleMons[battler].hp != 0) {
        if (gBattleWeather & (WEATHER_SUN_ANY)) {
            gBattleScripting.abilityPopupOverwrite = ABILITY_FLOWER_GIFT;
            gBattlerAttacker = battler;
            UpdateAbilityStateIndicesForNewSpecies(gActiveBattler, SPECIES_CHERRIM_SUNSHINE);
            gBattleMons[battler].species = SPECIES_CHERRIM_SUNSHINE;
            return TRUE;
        }
    } else if (gBattleMons[battler].species == SPECIES_CHERRIM_SUNSHINE && BattlerHasAbility(battler, ABILITY_FLOWER_GIFT, FALSE) &&
               gBattleMons[battler].hp != 0) {
        if (!(gBattleWeather & (WEATHER_SUN_ANY))) {
            gBattleScripting.abilityPopupOverwrite = ABILITY_FLOWER_GIFT;
            gBattlerAttacker = battler;
            UpdateAbilityStateIndicesForNewSpecies(gActiveBattler, SPECIES_CHERRIM);
            gBattleMons[battler].species = SPECIES_CHERRIM;
            return TRUE;
        }
    }

    return FALSE;
}

bool32 TryPrimalReversion(u8 battlerId, int useReturn) {
    if (BattlerHasHoldEffect(battlerId, HOLD_EFFECT_PRIMAL_ORB, FALSE) &&
        GetPrimalReversionSpecies(gBattleMons[battlerId].species, gBattleMons[battlerId].item) != SPECIES_NONE) {
        gBattlerAttacker = battlerId;
        if (useReturn) {
            BattleScriptCall(BattleScript_PrimalReversionRet);
        } else {
            BattleScriptExecute(BattleScript_PrimalReversion);
        }
        return TRUE;
    }
    return FALSE;
}

void DisableSwitchInAbility(u8 battlerId, AbilityEnum ability) {
    int index = GetAbilityIndex(battlerId, ability, TRUE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return;
    gVolatileStructs[battlerId].switchInAbilityDone[index] = TRUE;
}

bool8 CheckAndSetSwitchInAbility(u8 battlerId, AbilityEnum ability) {
    int index = GetAbilityIndex(battlerId, ability, FALSE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return FALSE;

    if (!gVolatileStructs[battlerId].switchInAbilityDone[index]) {
        gVolatileStructs[battlerId].switchInAbilityDone[index] = TRUE;
        gBattleScripting.abilityPopupOverwrite = ability;
        gBattlerAbility = gBattlerAttacker = battlerId;
        return TRUE;
    }

    return FALSE;
}

s8 GetSingleUseAbilityCountByIndex(u8 battler, int index) {
    return gBattleStruct->singleuseability[gBattlerPartyIndexes[battler]][index][GetBattlerSide(battler)];
}

s8 GetSingleUseAbilityCounter(u8 battler, AbilityEnum ability) {
    int index = GetAbilityIndex(battler, ability, TRUE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return -1;

    return GetSingleUseAbilityCountByIndex(battler, index);
}

void SetSingleUseAbilityCountByIndex(u8 battler, int index, u8 value) {
    gBattleStruct->singleuseability[gBattlerPartyIndexes[battler]][index][GetBattlerSide(battler)] = value;
}

void SetSingleUseAbilityCounter(u8 battler, AbilityEnum ability, u8 value) {
    int index = GetAbilityIndex(battler, ability, TRUE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return;

    SetSingleUseAbilityCountByIndex(battler, index, value);
}

void IncrementSingleUseAbilityCounter(u8 battler, AbilityEnum ability, u8 value) {
    SetSingleUseAbilityCounter(battler, ability, GetSingleUseAbilityCounter(battler, ability) + value);
}

AbilityStates GetAbilityStateAs(u8 battler, AbilityEnum ability) { return (AbilityStates){.intValue = GetAbilityState(battler, ability)}; }

u32 GetAbilityState(u8 battler, AbilityEnum ability) {
    int index = GetAbilityIndex(battler, ability, FALSE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return 0;

    return gVolatileStructs[battler].abilityState[index];
}

void SetAbilityStateAs(u8 battler, AbilityEnum ability, AbilityStates value) { SetAbilityState(battler, ability, value.intValue); }

void SetAbilityState(u8 battler, AbilityEnum ability, u32 value) {
    int index = GetAbilityIndex(battler, ability, FALSE);

    if (index >= GetNumPossibleAbilitiesForBattler()) return;

    gVolatileStructs[battler].abilityState[index] = value;
}

void IncrementAbilityState(u8 battler, AbilityEnum ability, u32 value) { SetAbilityState(battler, ability, GetAbilityState(battler, ability) + value); }

bool8 UseEntryMove(u8 battler, AbilityEnum ability, u16 extraMove, u8 movePower) {
    int target = gBattlersCount;
    u8 i;
    u8 opposingBattler = BATTLE_OPPOSITE(battler);

    // Checks Target
    for (i = 0; i < 2; opposingBattler ^= BIT_FLANK, i++) {
        if (IsBattlerAlive(opposingBattler)) {
            target = opposingBattler;
            break;
        }
    }

    // This is the stuff that has to be changed for each ability
    if (target < gBattlersCount && CanUseExtraMove(battler, target)) {
        gQueuedExtraAttackData[++gQueuedAttackCount] = (struct ExtraAttackActionStruct){
            .ability = ability,
            .attacker = battler,
            .move = extraMove,
            .movePower = movePower,
            .target = target,
            .falseSwipe = TRUE,
        };
    }
    return FALSE;
}

int AdjustFollowupMoveTarget(u8 battler, u8* target, MoveEnum move, FollowupType type) {
    if (gMoveResultFlags & MOVE_RESULT_NO_EFFECT && !(type & FOLLOWUP_ALLOW_FAILED)) return FALSE;

    switch (GetBattlerBattleMoveTargetFlags(move, battler)) {
        case MOVE_TARGET_BOTH:
        case MOVE_TARGET_FOES_AND_ALLY:
            *target = GetMoveTarget(battler, MOVE_POUND, MOVE_TARGET_SELECTED + 1);
            return IsBattlerAlive(*target);

        default:
            if (*target == battler || *target == BATTLE_PARTNER(battler)) {
                if (type & FOLLOWUP_ALLOW_SELF)
                    *target = GetMoveTarget(battler, MOVE_POUND, MOVE_TARGET_SELECTED + 1);
                else
                    return FALSE;
            }
            return battler != *target && IsBattlerAlive(*target);
    }
}

u16 UseAttackerFollowUpMove(u8 battler, int target, AbilityEnum ability, MoveEnum extraMove, u8 movePower) {
    if (!CanUseExtraMove(battler, target)) return FALSE;
    if (!CheckAndSetOncePerTurnAbility(battler, ability)) return FALSE;

    gQueuedExtraAttackData[++gQueuedAttackCount] = (struct ExtraAttackActionStruct){
        .ability = ability,
        .attacker = battler,
        .target = target,
        .move = extraMove,
        .movePower = movePower,
    };

    return FALSE;
}

int AbilityHealMonStatus(u8 battler, AbilityEnum ability) {
    if (!(gBattleMons[battler].status1 & STATUS1_ANY)) return FALSE;

    if (gBattleMons[battler].status1 & (STATUS1_POISON | STATUS1_TOXIC_POISON)) StringCopy(gBattleTextBuff1, gStatusConditionString_PoisonJpn);
    if (gBattleMons[battler].status1 & STATUS1_SLEEP) StringCopy(gBattleTextBuff1, gStatusConditionString_SleepJpn);
    if (gBattleMons[battler].status1 & STATUS1_PARALYSIS) StringCopy(gBattleTextBuff1, gStatusConditionString_ParalysisJpn);
    if (gBattleMons[battler].status1 & STATUS1_BURN) StringCopy(gBattleTextBuff1, gStatusConditionString_BurnJpn);
    if (gBattleMons[battler].status1 & (STATUS1_FREEZE | STATUS1_FROSTBITE)) StringCopy(gBattleTextBuff1, gStatusConditionString_IceJpn);
    if (gBattleMons[battler].status1 & STATUS1_BLEED) StringCopy(gBattleTextBuff1, gStatusConditionString_BleedJpn);

    gBattleScripting.abilityPopupOverwrite = ability;
    gBattleMons[battler].status1 = 0;
    gBattleMons[battler].status2 &= ~(STATUS2_NIGHTMARE);
    gBattleScripting.battler = gActiveBattler = battler;
    BattleScriptPushCursorAndCallback(BattleScript_ShedSkinActivates);
    BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[battler].status1);
    MarkBattlerForControllerExec(gActiveBattler);
    return TRUE;
}

bool8 CanMoveHaveExtraFlinchChance(MoveEnum move) { return gBattleMoves[move].flags & FLAG_KINGS_ROCK_AFFECTED; }

int WasMoveSuccessful() { return !(gMoveResultFlags & MOVE_RESULT_NO_EFFECT) && gBattlerAttacker != gBattlerTarget; }

int DidMoveHit() { return WasMoveSuccessful() && TARGET_TURN_DAMAGED; }

int ShouldApplyOnHitEffect(int applyTo) { return DidMoveHit() && IsBattlerAlive(applyTo); }

int UseIntimidateClone(AbilityEnum abilityToCheck, u8 battler) {
    if (!GetIntimidateData(abilityToCheck)) return FALSE;

    gBattlerTarget = BATTLE_OPPOSITE(battler);
    if (!IsBattlerAlive(gBattlerTarget) && !IsBattlerAlive(BATTLE_PARTNER(gBattlerTarget))) return FALSE;

    BattleScriptPushCursorAndCallback(BattleScript_IntimidateActivatedNew);
    return TRUE;
}

u8 getMonotypeChampType(void) {
    if (VarGet(VAR_BATTLE_FIELD_EFFECT_TYPE) == BATTLE_FIELD_EFFECT_MONOCHAMP)
        return VarGet(VAR_BATTLE_FIELD_ID);
    else
        return TYPE_NONE;
}

bool8 TryToSetMonotypeChampEffect(u8 battler) {
    // Mainly to announce the effect
    u16 champType = getMonotypeChampType();

    switch (champType) {
        case TYPE_NORMAL:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Normal);
            return TRUE;
            break;
        case TYPE_FIGHTING:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Fighting);
            return TRUE;
            break;
        case TYPE_FLYING:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Flying);
            return TRUE;
            break;
        case TYPE_POISON:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Poison);
            return TRUE;
            break;
        case TYPE_GROUND:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Ground);
            return TRUE;
            break;
        case TYPE_ROCK:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Rock);
            return TRUE;
            break;
        case TYPE_BUG:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Bug);
            return TRUE;
            break;
        case TYPE_GHOST:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Ghost);
            return TRUE;
            break;
        case TYPE_STEEL:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Steel);
            return TRUE;
            break;
        case TYPE_FIRE:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Fire);
            return TRUE;
            break;
        case TYPE_WATER:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Water);
            return TRUE;
            break;
        case TYPE_GRASS:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Grass);
            return TRUE;
            break;
        case TYPE_ELECTRIC:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Electric);
            return TRUE;
            break;
        case TYPE_PSYCHIC:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Psychic);
            return TRUE;
            break;
        case TYPE_ICE:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Ice);
            return TRUE;
            break;
        case TYPE_DRAGON:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Dragon);
            return TRUE;
            break;
        case TYPE_DARK:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Dark);
            return TRUE;
            break;
        case TYPE_FAIRY:
            BattleScriptPushCursorAndCallback(BattleScript_SetMonotypeEffect_Fairy);
            return TRUE;
            break;
    }
    return FALSE;
}

bool8 TryToSetFieldEffect(u8 battler) {
    u16 effect = VarGet(VAR_BATTLE_FIELD_EFFECT_TYPE);
    u16 fieldEffectId = VarGet(VAR_BATTLE_FIELD_ID);
    bool8 isTemporary = FALSE;

    // VarSet(VAR_BATTLE_FIELD_EFFECT_TYPE, 0);
    // VarSet(VAR_BATTLE_FIELD_ID, 0);

    switch (effect) {
        // Weather
        case BATTLE_FIELD_EFFECT_WEATHER:
            switch (fieldEffectId) {
                case WEATHER_RAIN_ANY:
                    if (TryChangeBattleWeather(battler, ENUM_WEATHER_RAIN, isTemporary)) {
                        BattleScriptPushCursorAndCallback(BattleScript_SetRainFromScript);
                        return TRUE;
                    } else if (gBattleWeather & WEATHER_PRIMAL_ANY && WEATHER_HAS_EFFECT) {
                        BattleScriptPushCursorAndCallback(BattleScript_BlockedByPrimalWeatherEnd3);
                        return TRUE;
                    }
                    break;
                case WEATHER_SANDSTORM_ANY:
                    if (TryChangeBattleWeather(battler, ENUM_WEATHER_SANDSTORM, isTemporary)) {
                        BattleScriptPushCursorAndCallback(BattleScript_SetSandstormFromScript);
                        return TRUE;
                    } else if (gBattleWeather & WEATHER_PRIMAL_ANY && WEATHER_HAS_EFFECT) {
                        BattleScriptPushCursorAndCallback(BattleScript_BlockedByPrimalWeatherEnd3);
                        return TRUE;
                    }
                    break;
                case WEATHER_SUN_ANY:
                    if (TryChangeBattleWeather(battler, ENUM_WEATHER_SUN, isTemporary)) {
                        BattleScriptPushCursorAndCallback(BattleScript_SetSunFromScript);
                        return TRUE;
                    } else if (gBattleWeather & WEATHER_PRIMAL_ANY && WEATHER_HAS_EFFECT) {
                        BattleScriptPushCursorAndCallback(BattleScript_BlockedByPrimalWeatherEnd3);
                        return TRUE;
                    }
                    break;
                case WEATHER_HAIL_ANY:
                    if (TryChangeBattleWeather(battler, ENUM_WEATHER_HAIL, isTemporary)) {
                        BattleScriptPushCursorAndCallback(BattleScript_SetHailFromScript);
                        return TRUE;
                    } else if (gBattleWeather & WEATHER_PRIMAL_ANY && WEATHER_HAS_EFFECT) {
                        BattleScriptPushCursorAndCallback(BattleScript_BlockedByPrimalWeatherEnd3);
                        return TRUE;
                    }
                    break;
                    /*case WEATHER_STRONG_WINDS:
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TERRAINBECOMESPSYCHIC;
                        break;*/
            }
            break;
        // Terrain
        case BATTLE_FIELD_EFFECT_TERRAIN:
            if (fieldEffectId & STATUS_FIELD_TERRAIN_ANY) {
                u16 terrainFlags = fieldEffectId & STATUS_FIELD_TERRAIN_ANY;     // only works for status flag (1 << 15)
                gFieldStatuses = terrainFlags | STATUS_FIELD_TERRAIN_PERMANENT;  // terrain is permanent
                switch (fieldEffectId & STATUS_FIELD_TERRAIN_ANY) {
                    case STATUS_FIELD_ELECTRIC_TERRAIN:
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TERRAINBECOMESELECTRIC;
                        break;
                    case STATUS_FIELD_MISTY_TERRAIN:
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TERRAINBECOMESMISTY;
                        break;
                    case STATUS_FIELD_GRASSY_TERRAIN:
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TERRAINBECOMESGRASSY;
                        break;
                    case STATUS_FIELD_PSYCHIC_TERRAIN:
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TERRAINBECOMESPSYCHIC;
                        break;
                    case STATUS_FIELD_TOXIC_TERRAIN:
                        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TERRAINBECOMESTOXIC;
                        break;
                }
                BattleScriptPushCursorAndCallback(BattleScript_OverworldTerrain);
                return TRUE;
            }
            break;
        // Room
        case BATTLE_FIELD_EFFECT_ROOM:
            switch (fieldEffectId) {
                case STATUS_FIELD_TRICK_ROOM:
                    if (!(gFieldStatuses & STATUS_FIELD_TRICK_ROOM)) {
                        // Enable Trick Room
                        gFieldTimers.started.trickRoom = TRUE;
                        gFieldStatuses |= STATUS_FIELD_TRICK_ROOM;
                        if (isTemporary)
                            gFieldTimers.trickRoomTimer = TRICK_ROOM_DURATION;
                        else
                            gFieldTimers.trickRoomTimer = ROOM_DURATION_MAX;
                        BattleScriptPushCursorAndCallback(BattleScript_SetTrickRoomFromScript);
                        return TRUE;
                    }
                    break;
                case STATUS_FIELD_MAGIC_ROOM:
                    if (!(gFieldStatuses & STATUS_FIELD_MAGIC_ROOM)) {
                        // Enable Magic Room
                        gFieldTimers.started.magicRoom = TRUE;
                        gFieldStatuses |= STATUS_FIELD_MAGIC_ROOM;
                        if (isTemporary)
                            gFieldTimers.magicRoomTimer = MAGIC_ROOM_DURATION;
                        else
                            gFieldTimers.magicRoomTimer = ROOM_DURATION_MAX;
                        BattleScriptPushCursorAndCallback(BattleScript_SetMagicRoomFromScript);
                        return TRUE;
                    }
                    break;
                case STATUS_FIELD_WONDER_ROOM:
                    if (!(gFieldStatuses & STATUS_FIELD_WONDER_ROOM)) {
                        // Enable Wonder Room
                        gFieldTimers.started.wonderRoom = TRUE;
                        gFieldStatuses |= STATUS_FIELD_WONDER_ROOM;
                        if (isTemporary)
                            gFieldTimers.wonderRoomTimer = WONDER_ROOM_DURATION;
                        else
                            gFieldTimers.wonderRoomTimer = ROOM_DURATION_MAX;
                        BattleScriptPushCursorAndCallback(BattleScript_SetTrickRoomFromScript);
                        return TRUE;
                    }
                    break;
                case STATUS_FIELD_INVERSE_ROOM:
                    if (!(gFieldStatuses & STATUS_FIELD_INVERSE_ROOM)) {
                        // Enable Inverse Room
                        gFieldTimers.started.inverseRoom = TRUE;
                        gFieldStatuses |= STATUS_FIELD_INVERSE_ROOM;
                        if (isTemporary)
                            gFieldTimers.inverseRoomTimer = INVERSE_ROOM_DURATION;
                        else
                            gFieldTimers.inverseRoomTimer = ROOM_DURATION_MAX;
                        BattleScriptPushCursorAndCallback(BattleScript_SetInverseRoomFromScript);
                        return TRUE;
                    }
                    break;
                case STATUS_FIELD_GRAVITY:
                    if (!(gFieldStatuses & STATUS_FIELD_GRAVITY)) {
                        // Enable Trick Room
                        gFieldStatuses |= STATUS_FIELD_GRAVITY;
                        gFieldTimers.started.gravity = TRUE;
                        if (isTemporary)
                            gFieldTimers.gravityTimer = GRAVITY_DURATION;
                        else
                            gFieldTimers.gravityTimer = ROOM_DURATION_MAX;
                        BattleScriptPushCursorAndCallback(BattleScript_SetGravityFromScript);
                        return TRUE;
                    }
                    break;
            }
            break;
        case BATTLE_FIELD_EFFECT_MONOCHAMP:
            if (TryToSetMonotypeChampEffect(battler)) return TRUE;
            break;
        // Other
        default:
            if (GetCurrentWeather() == WEATHER_RAIN_THUNDERSTORM && !(gFieldStatuses & STATUS_FIELD_ELECTRIC_TERRAIN)) {
                // overworld weather started rain, so just do electric terrain anim
                gFieldStatuses = (STATUS_FIELD_ELECTRIC_TERRAIN | STATUS_FIELD_TERRAIN_PERMANENT);
                gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_TERRAINBECOMESELECTRIC;
                BattleScriptPushCursorAndCallback(BattleScript_OverworldTerrain);
                return TRUE;
            }
            break;
    }

    return FALSE;
}

u8 AbilityBattleEffects(u8 caseID, u8 battler, AbilityEnum ability, u8 extraArg, MoveEnum moveArg) {
    u8 effect = 0;
    u32 moveType, move;
    u32 i;

    if (gBattleTypeFlags & BATTLE_TYPE_SAFARI) return 0;

    if (gBattlerAttacker >= gBattlersCount) gBattlerAttacker = battler;

    if (moveArg)
        move = moveArg;
    else
        move = gCurrentMove;

    GET_MOVE_TYPE(move, moveType);

    switch (caseID) {
        case ABILITYEFFECT_SWITCH_IN_TERRAIN:
            if (TryToSetFieldEffect(battler)) effect++;
            break;
        case ABILITYEFFECT_SWITCH_IN_WEATHER:
            if (!(gBattleTypeFlags & BATTLE_TYPE_RECORDED)) {
                switch (GetCurrentWeather()) {
                    case WEATHER_RAIN:
                    case WEATHER_RAIN_THUNDERSTORM:
                    case WEATHER_DOWNPOUR:
                        if (!(gBattleWeather & WEATHER_RAIN_ANY)) {
                            gBattleWeather = (WEATHER_RAIN_TEMPORARY | WEATHER_RAIN_PERMANENT);
                            gBattleScripting.animArg1 = B_ANIM_RAIN_CONTINUES;
                            effect++;
                        }
                        break;
                    case WEATHER_SANDSTORM:
                        if (!(gBattleWeather & WEATHER_SANDSTORM_ANY)) {
                            gBattleWeather = (WEATHER_SANDSTORM_PERMANENT | WEATHER_SANDSTORM_TEMPORARY);
                            gBattleScripting.animArg1 = B_ANIM_SANDSTORM_CONTINUES;
                            effect++;
                        }
                        break;
                    case WEATHER_DROUGHT:
                        if (!(gBattleWeather & WEATHER_SUN_ANY)) {
                            gBattleWeather = (WEATHER_SUN_PERMANENT | WEATHER_SUN_TEMPORARY);
                            gBattleScripting.animArg1 = B_ANIM_SUN_CONTINUES;
                            effect++;
                        }
                        break;
                    // case WEATHER_FOG_DIAGONAL:  // added to Lavaridge Gym; doesn't trigger WEATHER_FOG_PERMANENT
                    case WEATHER_FOG_HORIZONTAL:
                        if (!(gBattleWeather & WEATHER_FOG_PERMANENT)) {
                            gBattleWeather = WEATHER_FOG_PERMANENT;
                            gBattleScripting.animArg1 = B_ANIM_FOG_CONTINUES;
                            effect++;
                        }
                        break;
                }
            }
            if (effect) {
                gBattleCommunication[MULTISTRING_CHOOSER] = GetCurrentWeather();
                BattleScriptPushCursorAndCallback(BattleScript_OverworldWeatherStarts);
            }
            break;
        case ABILITYEFFECT_ON_SWITCHIN:  // 0
            gBattleScripting.battler = battler;

            for (i = 0; i <= GetNumPossibleAbilitiesForBattler(); i++) {
                effect += HandleSwitchInAbility(i, battler);
            }
            break;
        case ABILITYEFFECT_ENDTURN:  // 1
            for (i = 0; i <= GetNumPossibleAbilitiesForBattler(); i++) {
                effect += HandleEndTurnAbility(i, battler);
            }
            break;
        case ABILITYEFFECT_MOVES_BLOCK:  // 2
            effect = TestImmunityAbilities(battler,
                                           gBattlerAttacker,
                                           move,
                                           moveType,
                                           &gBattlescriptCurrInstr,
                                           &gBattleScripting.battlerPopupOverwrite,
                                           &gBattleScripting.abilityPopupOverwrite);

            if (effect) {
                SetActiveAbilityPopupOverride(gBattleScripting.abilityPopupOverwrite);
                if (gBattleScripting.battlerPopupOverwrite == BATTLE_PARTNER(battler))
                    gBattleScripting.battler = BATTLE_PARTNER(battler);
                else
                    gBattleScripting.battler = battler;

                if (gBattleMons[gBattlerAttacker].status2 & STATUS2_MULTIPLETURNS) gHitMarker |= HITMARKER_NO_PPDEDUCT;
            }
            break;
        case ABILITYEFFECT_ABSORBING:  // 3
            if (move != MOVE_NONE) {
                int statId;
                int any = FALSE;

                effect = TestAbsorbingAbilities(battler, gBattlerAttacker, move, moveType, &statId, &gBattleScripting.abilityPopupOverwrite);

                if (effect) {
                    if (gBattleMoves[gCurrentMove].effect == EFFECT_RECOIL_IF_MISS) {
                        gBattlescriptCurrInstr = BattleScript_RecoilIfMissCrashed;
                    } else {
                        gBattlescriptCurrInstr = BattleScript_AfterAbsorbEffect;
                    }
                    SetActiveAbilityPopupOverride(gBattleScripting.abilityPopupOverwrite);

                    if (effect & ABSORB_RESULT_HEAL && !BATTLER_MAX_HP(battler) && CanBattlerHeal(battler))  // Drain Hp ability.
                    {
                        any = TRUE;
                        gBattleMoveDamage = gBattleMons[battler].maxHP / 4;
                        if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                        gBattleMoveDamage *= -1;
                        BattleScriptCall(BattleScript_MoveHPDrain);
                    }

                    if (effect & ABSORB_RESULT_STAT && CanRaiseStat(battler, statId))  // Boost Stat ability;
                    {
                        any = TRUE;
                        SetActiveStatChanger(statId, 1 + gAbilities[gBattleScripting.abilityPopupOverwrite].absorbUp2);
                        ChangeStatBuffs(battler, 1 + gAbilities[gBattleScripting.abilityPopupOverwrite].absorbUp2, statId, MOVE_EFFECT_AFFECTS_USER, NULL);
                        BattleScriptCall(BattleScript_MoveStatDrain);
                    }

                    if (effect & ABSORB_RESULT_FLASH_FIRE)  // Flash Fire special case
                    {
                        any = TRUE;
                        if (!(gBattleResources->flags->flags[battler] & RESOURCE_FLAG_FLASH_FIRE))
                            SetActiveMultistringChooser(B_MSG_FLASH_FIRE_BOOST);
                        else
                            SetActiveMultistringChooser(B_MSG_FLASH_FIRE_NO_BOOST);

                        gBattleResources->flags->flags[battler] |= RESOURCE_FLAG_FLASH_FIRE;
                        BattleScriptCall(BattleScript_FlashFireBoost);
                    }

                    if (effect & ABSORB_RESULT_EVAPORATE && !gSideTimers[GetBattlerSide(battler)].mistTimer) {
                        any = TRUE;
                        int side = GetBattlerSide(battler);
                        gSideStatuses[side] |= SIDE_STATUS_MIST;
                        gSideTimers[side].started.mist = TRUE;
                        gSideTimers[side].mistTimer = SCREEN_DURATION;
                        gSideTimers[side].mistBattlerId = battler;
                        BattleScriptCall(BattleScript_DefenderSetsMist);
                    }

                    if (!any) BattleScriptCall(BattleScript_MonMadeMoveUseless);

                    BattleScriptCall(BattleScript_AttackStringAbilityPopUp);

                    gTurnStructs[gBattlerAttacker].multiHitCounter = 0;
                    if (!gRoundStructs[gBattlerAttacker].notFirstStrike) BattleScriptCall(BattleScript_PPReduce);
                }
            }
            break;
        case ABILITYEFFECT_MOVE_END:  // Think contact abilities.
            for (i = 0; i <= GetNumPossibleAbilitiesForBattler(); i++) {
                effect += HandleDefenderAbility(i, battler, gBattlerAttacker, move);
            }
            // Hell mode skills reacting to the hit. Moves used by skills and abilities on their own don't count.
            // A damaging move it's immune to counts too, the skill filters it
            if (!gProcessingExtraAttacks && GetBattlerSide(battler) != GetBattlerSide(gBattlerAttacker) && IsBattlerAlive(battler) &&
                (DidMoveHit() || (gMoveResultFlags & MOVE_RESULT_DOESNT_AFFECT_FOE && !IS_MOVE_STATUS(move)))) {
                SkillEvent event = {.kind = SKILL_EVENT_HIT, .battler = battler, .other = gBattlerAttacker, .moveType = moveType, .move = move};
                ON_SKILL(skill->events & SKILL_EVENT_BIT(SKILL_EVENT_HIT), effect += skill->onEvent(skillId, &event))
            }
            break;

        case ABILITYEFFECT_MOVE_END_ATTACKER:  // Same as above, but for attacker
            for (i = 0; i <= GetNumPossibleAbilitiesForBattler(); i++) {
                effect += HandleAttackerAbility(i, battler, gBattlerTarget, move);
            }
            break;

        case ABILITYEFFECT_MOVE_END_OTHER:  // Abilities that activate on *another* battler's moveend: Dancer, Soul-Heart, Receiver, Symbiosis
            u8 target = GetBattlerSide(gBattlerTarget) == GetBattlerSide(gBattlerAttacker) ? gBattlerTarget : BATTLE_OPPOSITE(battler);
            ON_ABILITY(battler,
                       FALSE,
                       gAbilities[ability].onCopyMove,
                       REQUIRE_NOT(gAbilities[ability].onCopyMove(ability, battler, gBattlerAttacker, target, gCurrentMove)))

            break;
        case ABILITYEFFECT_IMMUNITY:  // 5
            for (battler = 0; battler < gBattlersCount; battler++) {
                StatusCheckEnum status = CHECK_NONE;

                if (gBattleMons[battler].status1 & STATUS1_POISON_ANY)
                    status = CHECK_POISON;
                else if (gBattleMons[battler].status1 & STATUS1_BLEED)
                    status = CHECK_BLEED;
                else if (gBattleMons[battler].status1 & STATUS1_BURN)
                    status = CHECK_BURN;
                else if (gBattleMons[battler].status1 & STATUS1_FROSTBITE)
                    status = CHECK_FROSTBITE;
                else if (gBattleMons[battler].status1 & STATUS1_SLEEP)
                    status = CHECK_SLEEP;
                else if (gBattleMons[battler].status1 & STATUS1_PARALYSIS)
                    status = CHECK_PARALYSIS;
                else if (gBattleMons[battler].status2 & STATUS2_CONFUSION)
                    status = CHECK_CONFUSION;
                else if (gBattleMons[battler].status2 & STATUS2_INFATUATION)
                    status = CHECK_INFATUATE;
                else if (gVolatileStructs[battler].tauntTimer || gVolatileStructs[battler].disableTimer || gVolatileStructs[battler].encoreTimer ||
                         gBattleMons[battler].status2 & STATUS2_TORMENT)
                    status = CHECK_RESTRICTING;
                else if (gStatuses4[battler] & STATUS4_FEAR)
                    status = CHECK_FEAR;

                if (status) {
                    int immunityAbility = ABILITY_NONE;

                    ON_ABILITY(
                        battler,
                        FALSE,
                        gAbilities[ability].removesStatusOnImmunity && gAbilities[ability].onStatusImmune,
                        if (gAbilities[ability].onStatusImmune(battler, battler, ability, status)) {
                            immunityAbility = ability;
                            break;
                        })

                    if (immunityAbility) {
                        gBattleScripting.abilityPopupOverwrite = immunityAbility;
                        effect = 1;

                        switch (status) {
                            case CHECK_POISON:
                                StringCopy(gBattleTextBuff1, gStatusConditionString_PoisonJpn);
                                break;
                            case CHECK_BLEED:
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BleedJpn);
                                break;
                            case CHECK_BURN:
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BurnJpn);
                                break;
                            case CHECK_FROSTBITE:
                                StringCopy(gBattleTextBuff1, gStatusConditionString_IceJpn);
                                break;
                            case CHECK_SLEEP:
                                StringCopy(gBattleTextBuff1, gStatusConditionString_SleepJpn);
                                break;
                            case CHECK_PARALYSIS:
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ParalysisJpn);
                                break;
                            case CHECK_CONFUSION:
                                effect = 2;
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ConfusionJpn);
                                break;
                            case CHECK_INFATUATE:
                                effect = 3;
                                break;
                            case CHECK_RESTRICTING:
                                effect = 4;
                                break;
                            case CHECK_FEAR:
                                effect = 5;
                                break;
                        }
                    }
                }

                if (effect) {
                    gBattleScripting.battler = gActiveBattler = gBattlerAbility = battler;
                    switch (effect) {
                        case 1:  // status cleared
                            gBattleMons[battler].status1 = 0;
                            BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[gActiveBattler].status1);
                            MarkBattlerForControllerExec(gActiveBattler);
                            BattleScriptCall(BattleScript_AbilityCuredStatus);
                            break;
                        case 2:  // get rid of confusion
                            gBattleMons[battler].status2 &= ~(STATUS2_CONFUSION);
                            BattleScriptCall(BattleScript_AbilityCuredStatus);
                            break;
                        case 3:  // get rid of infatuation
                            gBattleMons[battler].status2 &= ~(STATUS2_INFATUATION);
                            BattleScriptCall(BattleScript_BattlerGotOverItsInfatuation);
                            break;
                        case 4:  // get rid of taunt
                            gVolatileStructs[battler].tauntTimer = 0;
                            gVolatileStructs[battler].disableTimer = 0;
                            gVolatileStructs[battler].encoreTimer = 0;
                            gBattleMons[battler].status2 &= ~STATUS2_TORMENT;
                            BattleScriptCall(BattleScript_BattlerShookOffTaunt);
                            break;
                        case 5: // get rid of fear
                            gStatuses4[battler] &= ~STATUS4_FEAR;
                            gVolatileStructs[battler].started.fear = FALSE;
                            gVolatileStructs[battler].fear = FALSE;
                            BattleScriptCall(BattleScript_BattlerGotOverItsFear);
                            break;
                    }

                    return effect;
                }
            }
            break;
        case ABILITYEFFECT_FORECAST:  // 6
            // for (battler = 0; battler < gBattlersCount; battler++) {
            //     if (BATTLER_HAS_ABILITY(battler, ABILITY_FORECAST) || BATTLER_HAS_ABILITY(battler, ABILITY_FLOWER_GIFT)) {
            //         if (ShouldChangeFormHpBased(battler)) {
            //             gStackBattler1 = battler;
            //             BattleScriptCall(BattleScript_StackBattlerFormChange);
            //             effect = TRUE;
            //         }
            //     }
            // }
            break;
        case ABILITYEFFECT_SYNCHRONIZE:
            if (BattlerHasAbility(battler, ABILITY_SYNCHRONIZE, FALSE) && (gHitMarker & HITMARKER_SYNCHRONISE_EFFECT)) {
                gHitMarker &= ~(HITMARKER_SYNCHRONISE_EFFECT);

                if (!(gBattleMons[gBattlerAttacker].status1 & STATUS1_ANY)) {
                    gBattleStruct->synchronizeMoveEffect &= ~(MOVE_EFFECT_AFFECTS_USER | MOVE_EFFECT_CERTAIN);
#if B_SYNCHRONIZE_TOXIC < GEN_5
                    if (gBattleStruct->synchronizeMoveEffect == MOVE_EFFECT_TOXIC) gBattleStruct->synchronizeMoveEffect = MOVE_EFFECT_POISON;
#endif

                    gBattleScripting.moveEffect = gBattleStruct->synchronizeMoveEffect + MOVE_EFFECT_AFFECTS_USER;
                    gBattleScripting.battler = gBattlerAbility = gBattlerTarget;
                    PREPARE_ABILITY_BUFFER(gBattleTextBuff1, ABILITY_SYNCHRONIZE);
                    gBattleScripting.abilityPopupOverwrite = ABILITY_SYNCHRONIZE;
                    BattleScriptCall(BattleScript_SynchronizeActivates);
                    gHitMarker |= HITMARKER_IGNORE_SAFEGUARD;
                    effect++;
                }
            }
            break;
        case ABILITYEFFECT_ATK_SYNCHRONIZE:  // 8
            if (BattlerHasAbility(battler, ABILITY_SYNCHRONIZE, FALSE) && (gHitMarker & HITMARKER_SYNCHRONISE_EFFECT)) {
                gHitMarker &= ~(HITMARKER_SYNCHRONISE_EFFECT);

                if (!(gBattleMons[gBattlerTarget].status1 & STATUS1_ANY)) {
                    gBattleStruct->synchronizeMoveEffect &= ~(MOVE_EFFECT_AFFECTS_USER | MOVE_EFFECT_CERTAIN);
                    if (gBattleStruct->synchronizeMoveEffect == MOVE_EFFECT_TOXIC) gBattleStruct->synchronizeMoveEffect = MOVE_EFFECT_POISON;

                    gBattleScripting.moveEffect = gBattleStruct->synchronizeMoveEffect;
                    gBattleScripting.battler = gBattlerAbility = gBattlerAttacker;
                    PREPARE_ABILITY_BUFFER(gBattleTextBuff1, ABILITY_SYNCHRONIZE);
                    gBattleScripting.abilityPopupOverwrite = ABILITY_SYNCHRONIZE;
                    BattleScriptCall(BattleScript_SynchronizeActivates);
                    gHitMarker |= HITMARKER_IGNORE_SAFEGUARD;
                    effect++;
                }
            }
            break;
        case ABILITYEFFECT_TRACE1:
        case ABILITYEFFECT_TRACE2:
            // for (i = 0; i < gBattlersCount; i++) {
            //     if (GetBattlerAbility(i) == ABILITY_TRACE && (gBattleResources->flags->flags[i] & RESOURCE_FLAG_TRACED)) {
            //         u8 side = (GetBattlerPosition(i) ^ BIT_SIDE) & BIT_SIDE;  // side of the opposing pokemon
            //         u8 target1 = GetBattlerAtPosition(side);
            //         u8 target2 = GetBattlerAtPosition(side + BIT_FLANK);

            //         if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE) {
            //             if (!IsRolePlayBannedAbility(GetBattlerAbility(target1)) && gBattleMons[target1].hp != 0 &&
            //                 !IsRolePlayBannedAbility(GetBattlerAbility(target2)) && gBattleMons[target2].hp != 0)
            //                 gStackBattler2 = GetBattlerAtPosition(((Random() & 1) * 2) | side), effect++;
            //             else if (!IsRolePlayBannedAbility(GetBattlerAbility(target1)) && gBattleMons[target1].hp != 0)
            //                 gStackBattler2 = target1, effect++;
            //             else if (!IsRolePlayBannedAbility(GetBattlerAbility(target2)) && gBattleMons[target2].hp != 0)
            //                 gStackBattler2 = target2, effect++;
            //         } else {
            //             if (!IsRolePlayBannedAbility(GetBattlerAbility(target1)) && gBattleMons[target1].hp != 0) gStackBattler2 = target1, effect++;
            //         }

            //         if (effect) {
            //             gBattleResources->flags->flags[i] &= ~(RESOURCE_FLAG_TRACED);
            //             gBattleStruct->tracedAbility[i] = GetBattlerAbility(gStackBattler2);
            //             gStackBattler1 = i;

            //             PREPARE_ABILITY_BUFFER(gBattleTextBuff1, gBattleStruct->tracedAbility[i])
            //             gBattleScripting.abilityPopupOverwrite = ABILITY_TRACE;

            //             if (caseID == ABILITYEFFECT_TRACE1) {
            //                 BattleScriptPushCursorAndCallback(BattleScript_TraceActivatesEnd3);
            //             } else {
            //                 BattleScriptCall(BattleScript_TraceActivates);
            //             }
            //             break;
            //         }
            //     }
            // }
            break;
        case ABILITYEFFECT_NEUTRALIZINGGAS:
            // Prints message only. separate from ABILITYEFFECT_ON_SWITCHIN bc activates before entry hazards
            for (i = 0; i < gBattlersCount; i++) {
                if (!gFieldTimers.neutralizingGas && BattlerHasAbility(i, ABILITY_NEUTRALIZING_GAS, FALSE)) {
                    gFieldTimers.neutralizingGas = TRUE;
                    battler = i;
                    gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_SWITCHIN_NEUTRALIZING_GAS;
                    gBattleScripting.abilityPopupOverwrite = ABILITY_NEUTRALIZING_GAS;
                    if (extraArg == ABILITY_BS_PUSH_CURSOR_AND_CALLBACK) BattleScriptPushCursorAndCallback(BattleScript_End3);
                    BattleScriptCall(BattleScript_SwitchInAbilityMsgRet);
                    effect++;

                    for (i = 0; i < gBattlersCount; i++) {
                        AbilityEnum abilities[TOTAL_ABILITY_COUNT];
                        u8 j = 0;
                        if (DoesBattlerHaveAbilityShield(i)) continue;
                        ARRAY_COPY(abilities, gBattleMons[i].abilities)
                        for (j = 0; j < TOTAL_ABILITY_COUNT; j++) {
                            if (!IsPersistentOrUnsuppressableAbility(abilities[j])) abilities[j] = ABILITY_NONE;
                        }
                        UpdateAbilityStateIndices(i, abilities);
                    }

                    break;
                }
            }
            break;
        case ABILITYEFFECT_AFTER_RECOIL:
            // Nosferatu
            if (BATTLER_HAS_ABILITY(battler, ABILITY_NOSFERATU) && ShouldApplyOnHitEffect(battler) && IsMoveMakingContact(move, battler) &&
                !BATTLER_MAX_HP(battler) && CanBattlerHeal(battler)) {
                gBattleScripting.abilityPopupOverwrite = ABILITY_NOSFERATU;
                gBattleMoveDamage = -gTurnStructs[battler].savedDmg / 2;
                if (!gBattleMoveDamage) gBattleMoveDamage = -1;
                BattleScriptCall(BattleScript_NosferatuActivated);
                effect++;
            } else if (HasTrainerSkill(battler, SKILL_DRAIN_TWICE_DAMAGE) && ShouldApplyOnHitEffect(battler) && gTurnStructs[battler].savedDmg &&
                       !BATTLER_MAX_HP(battler) && CanBattlerHeal(battler)) {
                // Nosferatu's heal without its ability popup, twice the damage dealt
                gBattleMoveDamage = -gTurnStructs[battler].savedDmg * 2;
                BattleScriptCall(BattleScript_DrainHeal);
                effect++;
            }
            break;
        case ABILITYEFFECT_REACTIVE:
            if (gBattleStruct->statStageCheckState == STAT_STAGE_CHECK_NEEDED) {
                u8 i, statId, j;
                bool8 found = FALSE;
                for (i = 0; i < gBattlersCount; i++) {
                    if (BattlerHasHoldEffect(i, HOLD_EFFECT_MIRROR_HERB, TRUE)) {
                        for (statId = STAT_ATK; statId < NUM_BATTLE_STATS; statId++) {
                            for (j = 0; j < gBattlersCount; j++) {
                                FILTER(GetBattlerSide(i) != GetBattlerSide(j))
                                if (gBattleStruct->statChangesToCheck[j][statId - 1] > 0) {
                                    found = TRUE;
                                    break;
                                }
                            }
                            if (found) break;
                        }
                    }
                    if (found) break;
                }

                if (found) {
                    if (extraArg == ABILITY_BS_PUSH_CURSOR_AND_CALLBACK) {
                        BattleScriptPushCursorAndCallback(BattleScript_End3);
                    } else if (extraArg == ABILITY_BS_EXECUTE) {
                        BattleScriptExecute(BattleScript_End2);
                    }
                    BattleScriptCall(BattleScript_PerformCopyStatEffects);
                    gBattleStruct->statStageCheckState = STAT_STAGE_CHECK_IN_PROGRESS;
                    effect++;
                }
            }

            for (int i = 0; i < gBattlersCount; i++) {
                FILTER(IsBattlerAlive(i))
                ON_ABILITY(i, FALSE, gAbilities[ability].onReactive, effect += gAbilities[ability].onReactive(ability, i, extraArg))
            }

            if (gBattleStruct->statStageCheckState == STAT_STAGE_CHECK_NEEDED) {
                gBattleStruct->statStageCheckState = STAT_STAGE_CHECK_NOT_NEEDED;
                ZERO(gBattleStruct->statChangesToCheck)
            }
            break;
        case ABILITYEFFECT_MOVE_END_EITHER:
            break;
    }

    // Restore state in case of clobbering
    if (effect) {
        gBattlerAbility = battler;
        ReadActiveScriptInitialStackState();
    }

    return effect;
}

bool32 IsUnsuppressableAbility(AbilityEnum ability) { return gAbilities[ability].unsuppressable; }

int IsPersistentOrUnsuppressableAbility(AbilityEnum ability) { return gAbilities[ability].unsuppressable || gAbilities[ability].persistent; }

u32 IsAbilityOnSide(u32 battlerId, AbilityEnum ability) {
    if (BATTLER_HAS_ABILITY_AND_ALIVE(battlerId, ability, TRUE))
        return battlerId + 1;
    else if (BATTLER_HAS_ABILITY_AND_ALIVE(BATTLE_PARTNER(battlerId), ability, TRUE))
        return BATTLE_PARTNER(battlerId) + 1;
    else
        return 0;
}

u32 IsAbilityOnOpposingSide(u32 battlerId, AbilityEnum ability) { return IsAbilityOnSide(BATTLE_OPPOSITE(battlerId), ability); }

u32 IsAbilityOnField(AbilityEnum ability) {
    u32 i;

    for (i = 0; i < gBattlersCount; i++) {
        if (!IsBattlerAlive(i)) continue;
        if (BattlerHasAbility(i, ability, TRUE)) return i + 1;
    }

    return 0;
}

u32 IsAbilityOnFieldExcept(u32 battlerId, AbilityEnum ability) {
    u32 i;

    for (i = 0; i < gBattlersCount; i++) {
        if (i == battlerId) continue;
        if (!IsBattlerAlive(i)) continue;
        if (BattlerHasAbility(i, ability, TRUE)) return i + 1;
    }

    return 0;
}

u32 IsAbilityPreventingEscape(u32 battlerId) {
    if (ItemId_GetHoldEffect(gBattleMons[battlerId].item) == HOLD_EFFECT_SHED_SHELL) return 0;
    if (IS_BATTLER_OF_TYPE(battlerId, TYPE_GHOST)) return 0;
    for (int opponent = GetOppositeSide(battlerId); opponent < gBattlersCount; opponent += 2) {
        FILTER(IsBattlerAlive(opponent))
        ON_ABILITY(opponent, FALSE, gAbilities[ability].onTrap, if (gAbilities[ability].onTrap(battlerId)) return opponent + 1)
    }
    return 0;
}

bool32 CanBattlerEscape(u32 battlerId)  // no ability check
{
    if (gVolatileStructs[battlerId].skyDropped) return FALSE;
    if (BattlerHasHoldEffect(battlerId, HOLD_EFFECT_SHED_SHELL, TRUE))
        return TRUE;
    else if ((B_GHOSTS_ESCAPE >= GEN_6 && !IS_BATTLER_OF_TYPE(battlerId, TYPE_GHOST)) &&
             gBattleMons[battlerId].status2 & (STATUS2_ESCAPE_PREVENTION | STATUS2_WRAPPED))
        return FALSE;
    else if (gStatuses4[battlerId] & STATUS4_COMMANDED)
        return FALSE;
    else if (gStatuses3[battlerId] & STATUS3_ROOTED)
        return FALSE;
    else if (gFieldStatuses & STATUS_FIELD_FAIRY_LOCK)
        return FALSE;
    else if (GetBattlerSide(battlerId) == B_SIDE_PLAYER && getMonotypeChampType() == TYPE_FIGHTING)
        return FALSE;
    else if (gVolatileStructs[battlerId].fear)
        return FALSE;
    else
        return TRUE;
}

void BattleScriptExecuteCurrentAction() {
    gBattleResources->battleCallbackStack->function[gBattleResources->battleCallbackStack->size++] = gBattleMainFunc;
    gBattleMainFunc = RunActionsUntilFinishedThenPop;
}

void BattleScriptExecute(const u8* BS_ptr) {
    gBattlescriptCurrInstr = BS_ptr;
    gBattleResources->battleCallbackStack->function[gBattleResources->battleCallbackStack->size++] = gBattleMainFunc;
    gBattleMainFunc = RunBattleScriptCommands_PopCallbacksStack;
    gCurrentActionFuncId = B_ACTION_USE_MOVE;
    BattleScriptSaveCurrentStackData();
}

void BattleScriptPushCursorAndCallback(const u8* BS_ptr) {
    BattleScriptCall(BS_ptr);
    gBattleResources->battleCallbackStack->function[gBattleResources->battleCallbackStack->size++] = gBattleMainFunc;
    gBattleMainFunc = RunBattleScriptCommands;
}

enum {
    ITEM_NO_EFFECT,      // 0
    ITEM_STATUS_CHANGE,  // 1
    ITEM_EFFECT_OTHER,   // 2
    ITEM_PP_CHANGE,      // 3
    ITEM_HP_CHANGE,      // 4
    ITEM_STATS_CHANGE,   // 5
};

int IsTerrainActive(int terrainFlag) {
    if (!TERRAIN_HAS_EFFECT) return FALSE;
    return (gFieldStatuses & terrainFlag) != 0;
}

u32 TerrainTypeToFieldStatus(TerrainType type) {
    int flag = 0;
    if (type & TERRAIN_TOXIC) flag |= STATUS_FIELD_TOXIC_TERRAIN;
    if (type & TERRAIN_MISTY) flag |= STATUS_FIELD_MISTY_TERRAIN;
    if (type & TERRAIN_GRASSY) flag |= STATUS_FIELD_GRASSY_TERRAIN;
    if (type & TERRAIN_ELECTRIC) flag |= STATUS_FIELD_ELECTRIC_TERRAIN;
    if (type & TERRAIN_PSYCHIC) flag |= STATUS_FIELD_PSYCHIC_TERRAIN;
    return flag;
}

bool32 IsBattlerTerrainAffected(u8 battlerId, u32 terrainFlag) {
    if (!IsTerrainActive(terrainFlag)) return FALSE;
    if (gStatuses3[battlerId] & STATUS3_SEMI_INVULNERABLE) return FALSE;

    if (IsBattlerGrounded(battlerId)) return TRUE;

    TerrainType type = TERRAIN_NONE;
    switch (gFieldStatuses & STATUS_FIELD_TERRAIN_ANY) {
        case STATUS_FIELD_TOXIC_TERRAIN:
            type = TERRAIN_TOXIC;
            break;
        case STATUS_FIELD_MISTY_TERRAIN:
            type = TERRAIN_MISTY;
            break;
        case STATUS_FIELD_GRASSY_TERRAIN:
            type = TERRAIN_GRASSY;
            break;
        case STATUS_FIELD_ELECTRIC_TERRAIN:
            type = TERRAIN_ELECTRIC;
            break;
        case STATUS_FIELD_PSYCHIC_TERRAIN:
            type = TERRAIN_PSYCHIC;
            break;
    }

    ON_ABILITY(battlerId, FALSE, gAbilities[ability].allowTerrainIfAirborne & type, return TRUE)

    return FALSE;
}

bool8 IsEvasionClauseDisablingMove(u8 battlerId, MoveEnum move) {
    MoveBehaviorEnum moveEffect = gBattleMoves[move].effect;
    bool8 isPlayerMon = (GetBattlerSide(battlerId) == B_SIDE_PLAYER);

    if (gSaveBlock2Ptr->gameDifficulty != DIFFICULTY_HELL || !(gBattleTypeFlags & BATTLE_TYPE_TRAINER))  // Evasion Clause is only enabled for hell mode
        return FALSE;

    if (isPlayerMon) {
        // Evasion Clause enforced on the player’s side (exceptions being moves like Detect or Mind Reader)
        switch (moveEffect) {
            // Evasion Up Moves
            case EFFECT_EVASION_UP:
            case EFFECT_MINIMIZE:
                // Accuracy Down Moves - not sure if needed
                // case EFFECT_ACCURACY_DOWN:
                return TRUE;
                break;
        }
    }

    return FALSE;
}

bool8 IsSleepDisabled(u8 battlerId) {
    // Sleep Clause
    struct Pokemon* party;
    u8 asleepmons = 0;
    u8 i;

    if (GetBattlerSide(battlerId) == B_SIDE_PLAYER)
        party = gPlayerParty;
    else
        party = gEnemyParty;

    for (i = 0; i < PARTY_SIZE; i++) {
        if ((GetMonData(&party[i], MON_DATA_STATUS) & (STATUS1_SLEEP)) && GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_EGG &&
            GetMonData(&party[i], MON_DATA_SPECIES2) != SPECIES_NONE)
            asleepmons++;
    }

    if (asleepmons != 0 && !(getMonotypeChampType() == TYPE_DARK && GetBattlerSide(battlerId) == B_SIDE_PLAYER))  // AI Sleep Clause disabled for Monochamp Dark
        return TRUE;
    else
        return FALSE;
}

bool8 IsSleepClauseDisablingMove(u8 battlerId, MoveEnum move) {
    u32 target = BATTLE_OPPOSITE(battlerId);
    MoveBehaviorEnum moveEffect = gBattleMoves[move].effect;
    bool8 isSleepingMove = FALSE;
    u16 partnerchosenmove = gChosenMoveByBattler[BATTLE_PARTNER(battlerId)];
    bool8 IsDoubleBattle = FALSE;
    bool8 partnerChoseSleepMove = FALSE;

    if (gSaveBlock2Ptr->gameDifficulty == DIFFICULTY_EASY)  // Sleep Clause is disabled in easy mode
        return FALSE;

    if ((gBattleTypeFlags & BATTLE_TYPE_DOUBLE)) IsDoubleBattle = TRUE;

    if (!IsBattlerAlive(BATTLE_PARTNER(battlerId)) || !IsDoubleBattle) partnerchosenmove = MOVE_NONE;

    switch (moveEffect) {
        case EFFECT_SLEEP:
        case EFFECT_YAWN:
            isSleepingMove = TRUE;
            break;
        default:
            return FALSE;
            break;
    }

    if (IsDoubleBattle) {
        switch (gBattleMoves[partnerchosenmove].effect) {
            case EFFECT_SLEEP:
            case EFFECT_YAWN:
                partnerChoseSleepMove = TRUE;
                break;
        }
    }

    if (partnerChoseSleepMove && isSleepingMove && IsDoubleBattle)  // To speed up things
        return TRUE;
    else if (IsSleepDisabled(target) && isSleepingMove)
        return TRUE;
    else
        return FALSE;
}

bool8 CanBeDisabled(u8 battlerId) {
    if (gVolatileStructs[battlerId].disabledMove || IsAbilityStatusProtected(battlerId, CHECK_RESTRICTING)) return FALSE;
    return TRUE;
}

int IsStatusImmune(u8 battlerId, StatusCheckEnum status) {
    if (!IsBattlerAlive(battlerId)) return TRUE;
    if (gBattleMons[battlerId].status1) return TRUE;
    if (IsBattlerTerrainAffected(battlerId, STATUS_FIELD_MISTY_TERRAIN)) return TRUE;
    if (gSideStatuses[GetBattlerSide(battlerId)] & SIDE_STATUS_SAFEGUARD) return TRUE;
    return IsAbilityStatusProtected(battlerId, status);
}

bool32 CanSleep(u8 battlerId) {
    if (gBattleMons[battlerId].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(gBattlerAttacker)) return TRUE;

    if (IsStatusImmune(battlerId, CHECK_SLEEP)) return FALSE;

    if (IsBattlerTerrainAffected(battlerId, STATUS_FIELD_ELECTRIC_TERRAIN)) return FALSE;
    return TRUE;
}

bool32 CanBePoisoned(u8 battlerAttacker, u8 battlerTarget, MoveEnum move) {
    if (gBattleMons[battlerTarget].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(battlerAttacker)) return TRUE;

    if (IsStatusImmune(battlerTarget, CHECK_POISON)) return FALSE;

    if (!CanPoisonType(battlerAttacker, battlerTarget, move)) return FALSE;
    return TRUE;
}

bool32 CanBeBurnedIgnoreTypeImmunity(u8 battlerId) {
    if (gBattleMons[battlerId].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(gBattlerAttacker)) return TRUE;

    if (IsStatusImmune(battlerId, CHECK_BURN)) return FALSE;

    return TRUE;
}

bool32 CanBeBurned(u8 battlerAttacker, u8 battlerTarget) {
    if (gBattleMons[battlerTarget].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(gBattlerAttacker)) return TRUE;

    if (IsStatusImmune(battlerTarget, CHECK_BURN)) return FALSE;

    if (!CanBurnType(battlerAttacker, battlerTarget)) return FALSE;
    return TRUE;
}

bool32 CanBeParalyzed(u8 battlerAttacker, u8 battlerTarget) {
    if (gBattleMons[battlerTarget].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(battlerAttacker)) return TRUE;

    if (IsStatusImmune(battlerTarget, CHECK_PARALYSIS)) return FALSE;

    if (!CanParalyzeType(battlerAttacker, battlerTarget)) return FALSE;
    return TRUE;
}

bool32 CanBeParalyzedIgnoreType(u8 battlerAttacker, u8 battlerTarget) {
    if (gBattleMons[battlerTarget].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(battlerAttacker)) return TRUE;

    if (IsStatusImmune(battlerTarget, CHECK_PARALYSIS)) return FALSE;
    return TRUE;
}

bool32 CanBeFrozen(u8 battlerId) {
    if (IsStatusImmune(battlerId, CHECK_FROSTBITE)) return FALSE;

    return TRUE;
}

bool32 CanGetFrostbite(u8 battlerId) {
    if (gBattleMons[battlerId].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(gBattlerAttacker)) return TRUE;

    if (!gVolatileStructs[battlerId].iceStatue && IS_BATTLER_OF_TYPE(battlerId, TYPE_ICE)) return FALSE;

    if (IsStatusImmune(battlerId, CHECK_FROSTBITE)) return FALSE;
    return TRUE;
}

bool32 CanBleed(u8 battlerId) {
    if (gBattleMons[battlerId].status1 & STATUS1_ANY) return FALSE;
    if (IsMyceliumMightActive(gBattlerAttacker)) return TRUE;

    if (IsStatusImmune(battlerId, CHECK_BLEED)) return FALSE;

    if (IS_BATTLER_OF_TYPE(battlerId, TYPE_ROCK) || IS_BATTLER_OF_TYPE(battlerId, TYPE_GHOST)) return FALSE;
    return TRUE;
}

bool32 CanBeConfused(u8 battlerId) {
    if (gBattleMons[battlerId].status2 & STATUS2_CONFUSION) return FALSE;
    if (IsMyceliumMightActive(gBattlerAttacker)) return TRUE;

    if (IsAbilityStatusProtected(battlerId, CHECK_CONFUSION)) return FALSE;

    return TRUE;
}

bool32 CanBeDrenched(u8 battlerId) {
    if (gVolatileStructs[battlerId].drenched) return FALSE;
    if (IsMyceliumMightActive(gBattlerAttacker)) return TRUE;

    if (IS_BATTLER_OF_TYPE(battlerId, TYPE_WATER)) return FALSE;
    if (IsAbilityStatusProtected(battlerId, CHECK_DRENCH)) return FALSE;

    return TRUE;
}

int CanInfatuate(u8 battlerAtk, u8 battlerDef) {
    if (gBattleMons[battlerDef].status2 & STATUS2_INFATUATION) return FALSE;
    if (battlerAtk == battlerDef) return FALSE;
    if (!IsBattlerAlive(battlerAtk)) return FALSE;

    if (IsMyceliumMightActive(battlerAtk)) return TRUE;
    if (IsAbilityStatusProtected(battlerDef, CHECK_INFATUATE)) return FALSE;
    return TRUE;
}

// second argument is 1/X of current hp compared to max hp
bool32 HasEnoughHpToEatBerry(u32 battlerId, u32 hpFraction, u32 itemId) {
    bool32 isBerry = (ItemId_GetPocket(itemId) == POCKET_BERRIES);

    if (gBattleMons[battlerId].hp == 0) return FALSE;
    if (gBattleScripting.overrideBerryRequirements) return TRUE;
    // Unnerve prevents consumption of opponents' berries.
    if (isBerry && IsUnnerveAbilityOnOpposingSide(battlerId)) return FALSE;
    if (gBattleMons[battlerId].hp <= gBattleMons[battlerId].maxHP / hpFraction) return TRUE;

    if (hpFraction <= 4 && BattlerHasAbility(battlerId, ABILITY_GLUTTONY, FALSE) && isBerry && gBattleMons[battlerId].hp <= gBattleMons[battlerId].maxHP / 2) {
        return TRUE;
    }

    return FALSE;
}

AbilityEnum HasRipenEffect(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, ripen);
    return ABILITY_NONE;
}

static u8 HealConfuseBerry(u32 battlerId, u32 itemId, u8 flavorId, bool32 end2) {
    if (HasEnoughHpToEatBerry(battlerId, 4, itemId)) {
        PREPARE_FLAVOR_BUFFER(gBattleTextBuff1, flavorId);

        gBattleMoveDamage = gBattleMons[battlerId].maxHP / GetBattlerHoldEffectParam(battlerId);
        if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
        gBattleMoveDamage *= -1;

        if (HasRipenEffect(battlerId)) {
            gBattleMoveDamage *= 2;
            gBattlerAbility = battlerId;
        }
        gBattleScripting.battler = battlerId;
        if (end2) {
            if (GetFlavorRelationByNature(gBattleMons[battlerId].nature, flavorId) < 0)
                BattleScriptExecute(BattleScript_BerryConfuseHealEnd2);
            else
                BattleScriptExecute(BattleScript_ItemHealHP_RemoveItemEnd2);
        } else {
            BattleScriptCall(GetFlavorRelationByNature(gBattleMons[battlerId].nature, flavorId) < 0 ? BattleScript_BerryConfuseHealRet
                                                                                                    : BattleScript_ItemHealHP_RemoveItemRet);
        }

        return ITEM_HP_CHANGE;
    }
    return 0;
}

static u8 StatRaiseBerry(u32 battlerId, u32 itemId, u32 statId, bool32 end2) {
    if (CanRaiseStat(battlerId, statId) && HasEnoughHpToEatBerry(battlerId, GetBattlerHoldEffectParam(battlerId), itemId)) {
        BufferStatChange(battlerId, statId, STRINGID_STATROSE);
        if (HasRipenEffect(battlerId))
            SetStatChanger(statId, 2);
        else
            SetStatChanger(statId, 1);

        gBattleScripting.animArg1 = 14 + statId;
        gBattleScripting.animArg2 = 0;
        gStackBattler1 = battlerId;

        if (end2) {
            BattleScriptExecute(BattleScript_BerryStatRaiseEnd2);
        } else {
            BattleScriptCall(BattleScript_BerryStatRaiseRet);
        }
        return ITEM_STATS_CHANGE;
    }
    return 0;
}

static u8 RandomStatRaiseBerry(u32 battlerId, u32 itemId, bool32 end2) {
    s32 i;
    u16 stringId;

    for (i = 0; i < 5; i++) {
        if (CanRaiseStat(battlerId, STAT_ATK + i)) break;
    }
    if (i != 5 && HasEnoughHpToEatBerry(battlerId, GetBattlerHoldEffectParam(battlerId), itemId)) {
        do {
            i = Random() % 5;
        } while (!CanRaiseStat(battlerId, STAT_ATK + i));

        stringId = (BATTLER_HAS_ABILITY(battlerId, ABILITY_CONTRARY)) ? STRINGID_STATFELL : STRINGID_STATROSE;
        gBattleTextBuff2[0] = B_BUFF_PLACEHOLDER_BEGIN;
        gBattleTextBuff2[1] = B_BUFF_STRING;
        gBattleTextBuff2[2] = STRINGID_STATSHARPLY;
        gBattleTextBuff2[3] = STRINGID_STATSHARPLY >> 8;
        gBattleTextBuff2[4] = B_BUFF_STRING;
        gBattleTextBuff2[5] = stringId;
        gBattleTextBuff2[6] = stringId >> 8;
        gBattleTextBuff2[7] = EOS;
        if (HasRipenEffect(battlerId))
            SET_STATCHANGER_WITH_SIGN(i + 1, 4);
        else
            SET_STATCHANGER_WITH_SIGN(i + 1, 2);

        gBattleScripting.animArg1 = 0x21 + i + 6;
        gBattleScripting.animArg2 = 0;
        gStackBattler1 = battlerId;
        if (end2) {
            BattleScriptExecute(BattleScript_BerryStatRaiseEnd2);
        } else {
            BattleScriptCall(BattleScript_BerryStatRaiseRet);
        }

        return ITEM_STATS_CHANGE;
    }
    return 0;
}

static u8 TrySetMicleBerry(u32 battlerId, u32 itemId, bool32 end2) {
    if (HasEnoughHpToEatBerry(battlerId, 4, itemId)) {
        gRoundStructs[battlerId].usedMicleBerry = TRUE;  // battler's next attack has increased accuracy

        if (end2) {
            BattleScriptExecute(BattleScript_MicleBerryActivateEnd2);
        } else {
            BattleScriptCall(BattleScript_MicleBerryActivateRet);
        }
        return ITEM_EFFECT_OTHER;
    }
    return 0;
}

static u8 DamagedStatBoostBerryEffect(u8 battlerId, u8 statId, u8 split) {
    Type moveType;
    GET_MOVE_TYPE(gCurrentMove, moveType)
    if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && CanRaiseStat(battlerId, statId) &&
        !DoesSubstituteBlockMove(gBattlerAttacker, battlerId, gCurrentMove, moveType) && GetBattleMoveSplit(gCurrentMove) == split) {
        BufferStatChange(battlerId, statId, STRINGID_STATROSE);

        gEffectBattler = battlerId;
        if (HasRipenEffect(battlerId))
            SetStatChanger(statId, 2);
        else
            SetStatChanger(statId, 1);

        gBattleScripting.animArg1 = 14 + statId;
        gBattleScripting.animArg2 = 0;
        gStackBattler1 = battlerId;
        BattleScriptCall(BattleScript_BerryStatRaiseRet);
        return ITEM_STATS_CHANGE;
    }
    return 0;
}

u8 TryHandleSeed(u8 battler, u32 terrainFlag, u8 statId, u16 itemId, bool32 execute) {
    if (gFieldStatuses & terrainFlag && CanRaiseStat(battler, statId)) {
        BufferStatChange(battler, statId, STRINGID_STATROSE);
        gLastUsedItem = itemId;  // For surge abilities
        SetStatChanger(statId, 1);
        gBattleScripting.animArg1 = 0xE + statId;
        gBattleScripting.animArg2 = 0;
        gStackBattler1 = battler;
        if (execute) {
            BattleScriptExecute(BattleScript_BerryStatRaiseEnd2);
        } else {
            BattleScriptCall(BattleScript_BerryStatRaiseRet);
        }
        return ITEM_STATS_CHANGE;
    }
    return 0;
}

static u8 ItemHealHp(u32 battlerId, u32 itemId, bool32 end2, bool32 percentHeal) {
    if (!CanBattlerHeal(battlerId)) return 0;

    if (HasEnoughHpToEatBerry(battlerId, 2, itemId) &&
        !(gBattleScripting.overrideBerryRequirements && gBattleMons[battlerId].hp == gBattleMons[battlerId].maxHP)) {
        if (percentHeal)
            gBattleMoveDamage = (gBattleMons[battlerId].maxHP * GetBattlerHoldEffectParam(battlerId) / 100) * -1;
        else
            gBattleMoveDamage = GetBattlerHoldEffectParam(battlerId) * -1;

        // check ripen
        if (ItemId_GetPocket(itemId) == POCKET_BERRIES && HasRipenEffect(battlerId)) gBattleMoveDamage *= 2;

        gBattlerAbility = battlerId;  // in SWSH, berry juice shows ability pop up but has no effect. This is mimicked here
        if (end2) {
            BattleScriptExecute(BattleScript_ItemHealHP_RemoveItemEnd2);
        } else {
            BattleScriptCall(BattleScript_ItemHealHP_RemoveItemRet);
        }
        return ITEM_HP_CHANGE;
    }
    return 0;
}

static bool32 GetMentalHerbEffect(u8 battlerId) {
    bool32 ret = FALSE;

    if (IsUnnerveAbilityOnOpposingSide(battlerId)) return FALSE;

    // Check infatuation
    if (gBattleMons[battlerId].status2 & STATUS2_INFATUATION) {
        gBattleMons[battlerId].status2 &= ~(STATUS2_INFATUATION);
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MENTALHERBCURE_INFATUATION;  // STRINGID_TARGETGOTOVERINFATUATION
        StringCopy(gBattleTextBuff1, gStatusConditionString_LoveJpn);
        ret = TRUE;
    }
    // Check taunt
    if (gVolatileStructs[battlerId].tauntTimer != 0) {
        gVolatileStructs[battlerId].tauntTimer = gVolatileStructs[battlerId].tauntTimer2 = 0;
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MENTALHERBCURE_TAUNT;
        PREPARE_MOVE_BUFFER(gBattleTextBuff1, MOVE_TAUNT);
        ret = TRUE;
    }
    // Check encore
    if (gVolatileStructs[battlerId].encoreTimer != 0) {
        gVolatileStructs[battlerId].encoredMove = 0;
        gVolatileStructs[battlerId].encoreTimerStartValue = gVolatileStructs[battlerId].encoreTimer = 0;
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MENTALHERBCURE_ENCORE;  // STRINGID_PKMNENCOREENDED
        ret = TRUE;
    }
    // Check torment
    if (gBattleMons[battlerId].status2 & STATUS2_TORMENT) {
        gBattleMons[battlerId].status2 &= ~(STATUS2_TORMENT);
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MENTALHERBCURE_TORMENT;
        ret = TRUE;
    }
    // Check heal block
    if (gStatuses3[battlerId] & STATUS3_HEAL_BLOCK) {
        gStatuses3[battlerId] &= ~(STATUS3_HEAL_BLOCK);
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MENTALHERBCURE_HEALBLOCK;
        ret = TRUE;
    }
    // Check disable
    if (gVolatileStructs[battlerId].disableTimer != 0) {
        gVolatileStructs[battlerId].disableTimer = gVolatileStructs[battlerId].disableTimerStartValue = 0;
        gVolatileStructs[battlerId].disabledMove = 0;
        gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_MENTALHERBCURE_DISABLE;
        ret = TRUE;
    }
    return ret;
}

static int CanUseHoney(int battler) {
    SpeciesEnum species = GET_BASE_SPECIES_ID(gBattleMons[battler].species);
    switch (species) {
        case SPECIES_COMBEE:
        case SPECIES_VESPIQUEN:
        case SPECIES_BEEFENDER:
        case SPECIES_MARBEEP:
        case SPECIES_FLUFFBEE:
        case SPECIES_AMPHYBUZZ:
        case SPECIES_WEEDLE:
        case SPECIES_KAKUNA:
        case SPECIES_BEEDRILL:
            return TRUE;

        default:
            return BattlerHasAbility(battler, ABILITY_HONEY_GATHER, FALSE);
    }
}

u8 ItemBattleEffects(u8 caseID, u8 battlerId, bool8 moveTurn) {
    int i = 0, moveType;
    u8 effect = ITEM_NO_EFFECT;
    u8 changedPP = 0;
    u8 battlerHoldEffect, atkHoldEffect;
    u8 atkHoldEffectParam;
    u16 atkItem;

    gLastUsedItem = gBattleMons[battlerId].item;
    battlerHoldEffect = GetBattlerHoldEffect(battlerId, TRUE);

    atkItem = gBattleMons[gBattlerAttacker].item;
    atkHoldEffect = GetBattlerHoldEffect(gBattlerAttacker, TRUE);
    atkHoldEffectParam = GetBattlerHoldEffectParam(gBattlerAttacker);

    switch (caseID) {
        case ITEMEFFECT_ON_SWITCH_IN:
            if (!gTurnStructs[battlerId].switchInItemDone) {
                switch (battlerHoldEffect) {
                    case HOLD_EFFECT_DOUBLE_PRIZE:
                        if (GetBattlerSide(battlerId) == B_SIDE_PLAYER && !gBattleStruct->moneyMultiplierItem) {
                            gBattleStruct->moneyMultiplier *= 2;
                            gBattleStruct->moneyMultiplierItem = 1;
                        }
                        break;
                    case HOLD_EFFECT_RESTORE_STATS:
                        REQUIRE_NOT(IsUnnerveAbilityOnOpposingSide(battlerId))
                        for (i = 0; i < NUM_BATTLE_STATS; i++) {
                            if (gBattleMons[battlerId].statStages[i] < DEFAULT_STAT_STAGE) {
                                gBattleMons[battlerId].statStages[i] = DEFAULT_STAT_STAGE;
                                effect = ITEM_STATS_CHANGE;
                            }
                        }
                        if (effect) {
                            gBattleScripting.battler = battlerId;
                            gPotentialItemEffectBattler = battlerId;
                            gActiveBattler = gBattlerAttacker = battlerId;
                            BattleScriptExecute(BattleScript_WhiteHerbEnd2);
                        }
                        break;
                    case HOLD_EFFECT_CONFUSE_SPICY:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SPICY, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_DRY:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_DRY, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_SWEET:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SWEET, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_BITTER:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_BITTER, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_SOUR:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SOUR, TRUE);
                        break;
                    case HOLD_EFFECT_ATTACK_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_ATK, TRUE);
                        break;
                    case HOLD_EFFECT_DEFENSE_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_DEF, TRUE);
                        break;
                    case HOLD_EFFECT_SPEED_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPEED, TRUE);
                        break;
                    case HOLD_EFFECT_SP_ATTACK_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPATK, TRUE);
                        break;
                    case HOLD_EFFECT_SP_DEFENSE_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPDEF, TRUE);
                        break;
                    case HOLD_EFFECT_CRITICAL_UP:
                        if (B_BERRIES_INSTANT >= GEN_4 && gVolatileStructs[battlerId].critBoost < 3 &&
                            HasEnoughHpToEatBerry(battlerId, GetBattlerHoldEffectParam(battlerId), gLastUsedItem)) {
                            int increase = min(2, 3 - gVolatileStructs[battlerId].critBoost);
                            gVolatileStructs[battlerId].critBoost += increase;
                            BattleScriptExecute(BattleScript_BerryFocusEnergyEnd2);
                            effect = ITEM_EFFECT_OTHER;
                        }
                        break;
                    case HOLD_EFFECT_RANDOM_STAT_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = RandomStatRaiseBerry(battlerId, gLastUsedItem, TRUE);
                        break;
                    case HOLD_EFFECT_CURE_PAR:
                        if (B_BERRIES_INSTANT >= GEN_4 && gBattleMons[battlerId].status1 & STATUS1_PARALYSIS && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_PARALYSIS);
                            BattleScriptExecute(BattleScript_BerryCurePrlzEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_PSN:
                        if (B_BERRIES_INSTANT >= GEN_4 && gBattleMons[battlerId].status1 & STATUS1_POISON_ANY && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_POISON_ANY | STATUS1_TOXIC_COUNTER);
                            BattleScriptExecute(BattleScript_BerryCurePsnEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_BRN:
                        if (B_BERRIES_INSTANT >= GEN_4 && gBattleMons[battlerId].status1 & STATUS1_BURN && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_BURN);
                            BattleScriptExecute(BattleScript_BerryCureBrnEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_FRZ:
                        if (gBattleMons[battlerId].status1 & STATUS1_FROSTBITE && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~STATUS1_FROSTBITE;
                            BattleScriptCall(BattleScript_BerryCureFsbRet);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_SLP:
                        if (B_BERRIES_INSTANT >= GEN_4 && gBattleMons[battlerId].status1 & STATUS1_SLEEP && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_SLEEP);
                            gBattleMons[battlerId].status2 &= ~(STATUS2_NIGHTMARE);
                            BattleScriptExecute(BattleScript_BerryCureSlpEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_STATUS:
                        if (B_BERRIES_INSTANT >= GEN_4 &&
                            (gBattleMons[battlerId].status1 & STATUS1_ANY || gBattleMons[battlerId].status2 & STATUS2_CONFUSION) &&
                            (gBattleScripting.overrideBerryRequirements || !IsUnnerveAbilityOnOpposingSide(battlerId))) {
                            i = 0;
                            if (gBattleMons[battlerId].status1 & STATUS1_POISON_ANY) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_PoisonJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_SLEEP) {
                                gBattleMons[battlerId].status2 &= ~(STATUS2_NIGHTMARE);
                                StringCopy(gBattleTextBuff1, gStatusConditionString_SleepJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_PARALYSIS) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ParalysisJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_BURN) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BurnJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_FREEZE || gBattleMons[battlerId].status1 & STATUS1_FROSTBITE) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_IceJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status2 & STATUS2_CONFUSION) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ConfusionJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_BLEED) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BleedJpn);
                                i++;
                            }
                            if (!(i > 1))
                                gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_CURED_PROBLEM;
                            else
                                gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_NORMALIZED_STATUS;
                            gBattleMons[battlerId].status1 = 0;
                            gBattleMons[battlerId].status2 &= ~(STATUS2_CONFUSION);
                            BattleScriptExecute(BattleScript_BerryCureChosenStatusEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_RESTORE_HP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = ItemHealHp(battlerId, gLastUsedItem, TRUE, FALSE);
                        break;
                    case HOLD_EFFECT_HONEY:
                        REQUIRE(CanUseHoney(battlerId))
                        FALLTHROUGH
                    case HOLD_EFFECT_RESTORE_PCT_HP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = ItemHealHp(battlerId, gLastUsedItem, TRUE, TRUE);
                        break;
                    case HOLD_EFFECT_AIR_BALLOON:
                        effect = ITEM_EFFECT_OTHER;
                        gBattleScripting.battler = battlerId;
                        BattleScriptPushCursorAndCallback(BattleScript_AirBaloonMsgIn);
                        RecordItemEffectBattle(battlerId, HOLD_EFFECT_AIR_BALLOON);
                        break;
                    case HOLD_EFFECT_ROOM_SERVICE:
                        if (TryRoomService(battlerId)) {
                            BattleScriptExecute(BattleScript_BerryStatRaiseEnd2);
                            effect = ITEM_STATS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_SEEDS:
                        switch (ItemId_GetSecondaryId(gBattleMons[battlerId].item)) {
                            case HOLD_EFFECT_PARAM_ELECTRIC_TERRAIN:
                                effect = TryHandleSeed(battlerId, STATUS_FIELD_ELECTRIC_TERRAIN, STAT_DEF, gLastUsedItem, TRUE);
                                break;
                            case HOLD_EFFECT_PARAM_GRASSY_TERRAIN:
                                effect = TryHandleSeed(battlerId, STATUS_FIELD_GRASSY_TERRAIN, STAT_DEF, gLastUsedItem, TRUE);
                                break;
                            case HOLD_EFFECT_PARAM_MISTY_TERRAIN:
                                effect = TryHandleSeed(battlerId, STATUS_FIELD_MISTY_TERRAIN, STAT_SPDEF, gLastUsedItem, TRUE);
                                break;
                            case HOLD_EFFECT_PARAM_PSYCHIC_TERRAIN:
                                effect = TryHandleSeed(battlerId, STATUS_FIELD_PSYCHIC_TERRAIN, STAT_SPDEF, gLastUsedItem, TRUE);
                                break;
                            case HOLD_EFFECT_PARAM_TOXIC_TERRAIN:
                                effect = TryHandleSeed(battlerId, STATUS_FIELD_TOXIC_TERRAIN, STAT_SPDEF, gLastUsedItem, TRUE);
                                break;
                        }
                        break;
                }

                if (effect) {
                    gTurnStructs[battlerId].switchInItemDone = TRUE;
                    gActiveBattler = gBattlerAttacker = gPotentialItemEffectBattler = gBattleScripting.battler = battlerId;
                    switch (effect) {
                        case ITEM_STATUS_CHANGE:
                            BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[battlerId].status1);
                            MarkBattlerForControllerExec(gActiveBattler);
                            break;
                        case ITEM_PP_CHANGE:
                            if (!(gBattleMons[battlerId].status2 & STATUS2_TRANSFORMED) && !(gVolatileStructs[battlerId].mimickedMoves & 1 << i))
                                gBattleMons[battlerId].pp[i] = changedPP;
                            break;
                    }
                }
            }
            break;
        case 1:
            if (gBattleMons[battlerId].hp) {
                switch (battlerHoldEffect) {
                    case HOLD_EFFECT_RESTORE_HP:
                        if (!moveTurn) effect = ItemHealHp(battlerId, gLastUsedItem, TRUE, FALSE);
                        break;
                    case HOLD_EFFECT_HONEY:
                        REQUIRE(CanUseHoney(battlerId))
                        if (!moveTurn && ItemHealHp(battlerId, gLastUsedItem, TRUE, FALSE)) {
                            effect = TRUE;
                            break;
                        } else {
                            goto LEFTOVERS;
                        }
                    case HOLD_EFFECT_RESTORE_PCT_HP:
                        if (!moveTurn) effect = ItemHealHp(battlerId, gLastUsedItem, TRUE, TRUE);
                        break;
                    case HOLD_EFFECT_RESTORE_PP:
                        if (!moveTurn) {
                            struct Pokemon* mon;
                            u8 ppBonuses;
                            MoveEnum move;

                            mon = GetBattlerPartyData(battlerId);
                            for (i = 0; i < MAX_MON_MOVES; i++) {
                                move = GetMonData(mon, MON_DATA_MOVE1 + i);
                                changedPP = GetMonData(mon, MON_DATA_PP1 + i);
                                ppBonuses = GetMonData(mon, MON_DATA_PP_BONUSES);
                                if (move && changedPP == 0) break;
                            }
                            if (i != MAX_MON_MOVES) {
                                u8 maxPP;
                                u8 ppRestored = GetBattlerHoldEffectParam(battlerId);

                                if (GetBattlerSide(gActiveBattler) == B_SIDE_PLAYER)
                                    maxPP = CalculatePPWithBonusPlayer(move, ppBonuses, i);
                                else
                                    maxPP = CalculatePPWithBonus(move, ppBonuses, i);

                                if (HasRipenEffect(battlerId)) {
                                    ppRestored *= 2;
                                    gBattlerAbility = battlerId;
                                }
                                if (changedPP + ppRestored > maxPP)
                                    changedPP = maxPP;
                                else
                                    changedPP = changedPP + ppRestored;

                                PREPARE_MOVE_BUFFER(gBattleTextBuff1, move);

                                BattleScriptExecute(BattleScript_BerryPPHealEnd2);
                                BtlController_EmitSetMonData(0, i + REQUEST_PPMOVE1_BATTLE, 0, 1, &changedPP);
                                MarkBattlerForControllerExec(gActiveBattler);
                                effect = ITEM_PP_CHANGE;
                            }
                        }
                        break;
                    case HOLD_EFFECT_RESTORE_STATS:
                        REQUIRE_NOT(IsUnnerveAbilityOnOpposingSide(battlerId))
                        for (i = 0; i < NUM_BATTLE_STATS; i++) {
                            if (gBattleMons[battlerId].statStages[i] < DEFAULT_STAT_STAGE) {
                                gBattleMons[battlerId].statStages[i] = DEFAULT_STAT_STAGE;
                                effect = ITEM_STATS_CHANGE;
                            }
                        }
                        if (effect) {
                            gBattleScripting.battler = battlerId;
                            gPotentialItemEffectBattler = battlerId;
                            gActiveBattler = gBattlerAttacker = battlerId;
                            BattleScriptExecute(BattleScript_WhiteHerbEnd2);
                        }
                        break;
                    case HOLD_EFFECT_BLACK_SLUDGE:
                        if (IS_BATTLER_OF_TYPE(battlerId, TYPE_POISON)) {
                            goto LEFTOVERS;
                        } else if (!BATTLER_HAS_MAGIC_GUARD(battlerId) && !moveTurn) {
                            gBattleMoveDamage = gBattleMons[battlerId].maxHP / 8;
                            if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                            BattleScriptExecute(BattleScript_ItemHurtEnd2);
                            effect = ITEM_HP_CHANGE;
                            RecordItemEffectBattle(battlerId, battlerHoldEffect);
                            PREPARE_ITEM_BUFFER(gBattleTextBuff1, gLastUsedItem);
                        }
                        break;
                    case HOLD_EFFECT_LEFTOVERS:
                    LEFTOVERS:
                        if (gBattleMons[battlerId].hp < gBattleMons[battlerId].maxHP && CanBattlerHeal(battlerId) && !moveTurn) {
                            gBattleMoveDamage = gBattleMons[battlerId].maxHP / 16;
                            if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                            gBattleMoveDamage *= -1;
                            BattleScriptExecute(BattleScript_ItemHealHP_End2);
                            effect = ITEM_HP_CHANGE;
                            RecordItemEffectBattle(battlerId, battlerHoldEffect);
                        }
                        break;
                    case HOLD_EFFECT_CONFUSE_SPICY:
                        if (!moveTurn) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SPICY, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_DRY:
                        if (!moveTurn) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_DRY, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_SWEET:
                        if (!moveTurn) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SWEET, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_BITTER:
                        if (!moveTurn) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_BITTER, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_SOUR:
                        if (!moveTurn) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SOUR, TRUE);
                        break;
                    case HOLD_EFFECT_ATTACK_UP:
                        if (!moveTurn) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_ATK, TRUE);
                        break;
                    case HOLD_EFFECT_DEFENSE_UP:
                        if (!moveTurn) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_DEF, TRUE);
                        break;
                    case HOLD_EFFECT_SPEED_UP:
                        if (!moveTurn) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPEED, TRUE);
                        break;
                    case HOLD_EFFECT_SP_ATTACK_UP:
                        if (!moveTurn) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPATK, TRUE);
                        break;
                    case HOLD_EFFECT_SP_DEFENSE_UP:
                        if (!moveTurn) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPDEF, TRUE);
                        break;
                    case HOLD_EFFECT_CRITICAL_UP:
                        if (!moveTurn && !(gVolatileStructs[battlerId].critBoost < 3) &&
                            HasEnoughHpToEatBerry(battlerId, GetBattlerHoldEffectParam(battlerId), gLastUsedItem)) {
                            int increase = min(2, 3 - gVolatileStructs[battlerId].critBoost);
                            gVolatileStructs[battlerId].critBoost += increase;
                            BattleScriptExecute(BattleScript_BerryFocusEnergyEnd2);
                            effect = ITEM_EFFECT_OTHER;
                        }
                        break;
                    case HOLD_EFFECT_RANDOM_STAT_UP:
                        if (!moveTurn) effect = RandomStatRaiseBerry(battlerId, gLastUsedItem, TRUE);
                        break;
                    case HOLD_EFFECT_CURE_PAR:
                        if (gBattleMons[battlerId].status1 & STATUS1_PARALYSIS && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_PARALYSIS);
                            BattleScriptExecute(BattleScript_BerryCurePrlzEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_PSN:
                        if (gBattleMons[battlerId].status1 & STATUS1_POISON_ANY && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_POISON_ANY | STATUS1_TOXIC_COUNTER);
                            BattleScriptExecute(BattleScript_BerryCurePsnEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_BRN:
                        if (gBattleMons[battlerId].status1 & STATUS1_BURN && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_BURN);
                            BattleScriptExecute(BattleScript_BerryCureBrnEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_FRZ:
                        if (gBattleMons[battlerId].status1 & STATUS1_FROSTBITE && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~STATUS1_FROSTBITE;
                            BattleScriptExecute(BattleScript_BerryCureFsbEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_SLP:
                        if (gBattleMons[battlerId].status1 & STATUS1_SLEEP && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_SLEEP);
                            gBattleMons[battlerId].status2 &= ~(STATUS2_NIGHTMARE);
                            BattleScriptExecute(BattleScript_BerryCureSlpEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_CONFUSION:
                        if (gBattleMons[battlerId].status2 & STATUS2_CONFUSION && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status2 &= ~(STATUS2_CONFUSION);
                            BattleScriptExecute(BattleScript_BerryCureConfusionEnd2);
                            effect = ITEM_EFFECT_OTHER;
                        }
                        break;
                    case HOLD_EFFECT_CURE_STATUS:
                        if ((gBattleMons[battlerId].status1 & STATUS1_ANY || gBattleMons[battlerId].status2 & STATUS2_CONFUSION) &&
                            (gBattleScripting.overrideBerryRequirements || !IsUnnerveAbilityOnOpposingSide(battlerId))) {
                            i = 0;
                            if (gBattleMons[battlerId].status1 & STATUS1_POISON_ANY) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_PoisonJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_SLEEP) {
                                gBattleMons[battlerId].status2 &= ~(STATUS2_NIGHTMARE);
                                StringCopy(gBattleTextBuff1, gStatusConditionString_SleepJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_PARALYSIS) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ParalysisJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_BURN) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BurnJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_FREEZE || gBattleMons[battlerId].status1 & STATUS1_FROSTBITE) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_IceJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status2 & STATUS2_CONFUSION) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ConfusionJpn);
                                i++;
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_BLEED) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BleedJpn);
                                i++;
                            }
                            if (!(i > 1))
                                gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_CURED_PROBLEM;
                            else
                                gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_NORMALIZED_STATUS;
                            gBattleMons[battlerId].status1 = 0;
                            gBattleMons[battlerId].status2 &= ~(STATUS2_CONFUSION);
                            BattleScriptExecute(BattleScript_BerryCureChosenStatusEnd2);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_MENTAL_HERB:
                        if (GetMentalHerbEffect(battlerId)) {
                            gStackBattler1 = battlerId;
                            BattleScriptExecute(BattleScript_MentalHerbCureEnd2);
                            effect = ITEM_EFFECT_OTHER;
                        }
                        break;
                    case HOLD_EFFECT_MICLE_BERRY:
                        if (!moveTurn) effect = TrySetMicleBerry(battlerId, gLastUsedItem, TRUE);
                        break;
                }

                if (effect) {
                    gActiveBattler = gBattlerAttacker = gPotentialItemEffectBattler = gBattleScripting.battler = battlerId;
                    switch (effect) {
                        case ITEM_STATUS_CHANGE:
                            BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[battlerId].status1);
                            MarkBattlerForControllerExec(gActiveBattler);
                            break;
                        case ITEM_PP_CHANGE:
                            if (!(gBattleMons[battlerId].status2 & STATUS2_TRANSFORMED) && !(gVolatileStructs[battlerId].mimickedMoves & 1 << i))
                                gBattleMons[battlerId].pp[i] = changedPP;
                            break;
                    }
                }
            }
            break;
        case ITEMEFFECT_BATTLER_MOVE_END:
            goto DO_ITEMEFFECT_MOVE_END;  // this hurts a bit to do, but is an easy solution
        case ITEMEFFECT_MOVE_END:
            for (battlerId = 0; battlerId < gBattlersCount; battlerId++) {
                gLastUsedItem = gBattleMons[battlerId].item;
                battlerHoldEffect = GetBattlerHoldEffect(battlerId, TRUE);
            DO_ITEMEFFECT_MOVE_END:
                switch (battlerHoldEffect) {
                    case HOLD_EFFECT_MICLE_BERRY:
                        if (B_HP_BERRIES >= GEN_4) effect = TrySetMicleBerry(battlerId, gLastUsedItem, FALSE);
                        break;
                    case HOLD_EFFECT_RESTORE_HP:
                        if (B_HP_BERRIES >= GEN_4) effect = ItemHealHp(battlerId, gLastUsedItem, FALSE, FALSE);
                        break;
                    case HOLD_EFFECT_HONEY:
                        REQUIRE(CanUseHoney(battlerId))
                        FALLTHROUGH
                    case HOLD_EFFECT_RESTORE_PCT_HP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = ItemHealHp(battlerId, gLastUsedItem, FALSE, TRUE);
                        break;
                    case HOLD_EFFECT_CONFUSE_SPICY:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SPICY, FALSE);
                        break;
                    case HOLD_EFFECT_CONFUSE_DRY:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_DRY, FALSE);
                        break;
                    case HOLD_EFFECT_CONFUSE_SWEET:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SWEET, FALSE);
                        break;
                    case HOLD_EFFECT_CONFUSE_BITTER:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_BITTER, FALSE);
                        break;
                    case HOLD_EFFECT_CONFUSE_SOUR:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = HealConfuseBerry(battlerId, gLastUsedItem, FLAVOR_SOUR, FALSE);
                        break;
                    case HOLD_EFFECT_ATTACK_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_ATK, FALSE);
                        break;
                    case HOLD_EFFECT_DEFENSE_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_DEF, FALSE);
                        break;
                    case HOLD_EFFECT_SPEED_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPEED, FALSE);
                        break;
                    case HOLD_EFFECT_SP_ATTACK_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPATK, FALSE);
                        break;
                    case HOLD_EFFECT_SP_DEFENSE_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = StatRaiseBerry(battlerId, gLastUsedItem, STAT_SPDEF, FALSE);
                        break;
                    case HOLD_EFFECT_RANDOM_STAT_UP:
                        if (B_BERRIES_INSTANT >= GEN_4) effect = RandomStatRaiseBerry(battlerId, gLastUsedItem, FALSE);
                        break;
                    case HOLD_EFFECT_CURE_PAR:
                        if (gBattleMons[battlerId].status1 & STATUS1_PARALYSIS && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_PARALYSIS);
                            BattleScriptCall(BattleScript_BerryCureParRet);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_PSN:
                        if (gBattleMons[battlerId].status1 & STATUS1_POISON_ANY && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_POISON_ANY | STATUS1_TOXIC_COUNTER);
                            BattleScriptCall(BattleScript_BerryCurePsnRet);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_BRN:
                        if (gBattleMons[battlerId].status1 & STATUS1_BURN && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_BURN);
                            BattleScriptCall(BattleScript_BerryCureBrnRet);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_FRZ:
                        if (gBattleMons[battlerId].status1 & STATUS1_FROSTBITE && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~STATUS1_FROSTBITE;
                            BattleScriptCall(BattleScript_BerryCureFsbRet);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_SLP:
                        if (gBattleMons[battlerId].status1 & STATUS1_SLEEP && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status1 &= ~(STATUS1_SLEEP);
                            gBattleMons[battlerId].status2 &= ~(STATUS2_NIGHTMARE);
                            BattleScriptCall(BattleScript_BerryCureSlpRet);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_CURE_CONFUSION:
                        if (gBattleMons[battlerId].status2 & STATUS2_CONFUSION && !IsUnnerveAbilityOnOpposingSide(battlerId)) {
                            gBattleMons[battlerId].status2 &= ~(STATUS2_CONFUSION);
                            BattleScriptCall(BattleScript_BerryCureConfusionRet);
                            effect = ITEM_EFFECT_OTHER;
                        }
                        break;
                    case HOLD_EFFECT_MENTAL_HERB:
                        if (GetMentalHerbEffect(battlerId)) {
                            gStackBattler1 = battlerId;
                            BattleScriptCall(BattleScript_MentalHerbCureRet);
                            effect = ITEM_EFFECT_OTHER;
                        }
                        break;
                    case HOLD_EFFECT_CURE_STATUS:
                        if ((gBattleMons[battlerId].status1 & STATUS1_ANY || gBattleMons[battlerId].status2 & STATUS2_CONFUSION) &&
                            (gBattleScripting.overrideBerryRequirements || !IsUnnerveAbilityOnOpposingSide(battlerId))) {
                            if (gBattleMons[battlerId].status1 & STATUS1_POISON_ANY) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_PoisonJpn);
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_SLEEP) {
                                gBattleMons[battlerId].status2 &= ~(STATUS2_NIGHTMARE);
                                StringCopy(gBattleTextBuff1, gStatusConditionString_SleepJpn);
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_PARALYSIS) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ParalysisJpn);
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_BURN) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BurnJpn);
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_FREEZE || gBattleMons[battlerId].status1 & STATUS1_FROSTBITE) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_IceJpn);
                            }
                            if (gBattleMons[battlerId].status2 & STATUS2_CONFUSION) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_ConfusionJpn);
                            }
                            if (gBattleMons[battlerId].status1 & STATUS1_BLEED) {
                                StringCopy(gBattleTextBuff1, gStatusConditionString_BleedJpn);
                            }
                            gBattleMons[battlerId].status1 = 0;
                            gBattleMons[battlerId].status2 &= ~(STATUS2_CONFUSION);
                            gBattleCommunication[MULTISTRING_CHOOSER] = B_MSG_CURED_PROBLEM;
                            BattleScriptCall(BattleScript_BerryCureChosenStatusRet);
                            effect = ITEM_STATUS_CHANGE;
                        }
                        break;
                    case HOLD_EFFECT_RESTORE_STATS:
                        REQUIRE_NOT(IsUnnerveAbilityOnOpposingSide(battlerId))
                        for (i = 0; i < NUM_BATTLE_STATS; i++) {
                            if (gBattleMons[battlerId].statStages[i] < DEFAULT_STAT_STAGE) {
                                gBattleMons[battlerId].statStages[i] = DEFAULT_STAT_STAGE;
                                effect = ITEM_STATS_CHANGE;
                            }
                        }
                        if (effect) {
                            gBattleScripting.battler = battlerId;
                            gPotentialItemEffectBattler = battlerId;
                            BattleScriptCall(BattleScript_WhiteHerbRet);
                            return effect;
                        }
                        break;
                }

                if (effect) {
                    gActiveBattler = gPotentialItemEffectBattler = gBattleScripting.battler = battlerId;
                    if (effect == ITEM_STATUS_CHANGE) {
                        BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[gActiveBattler].status1);
                        MarkBattlerForControllerExec(gActiveBattler);
                    }
                    break;
                }
            }
            break;
        case ITEMEFFECT_KINGSROCK:
            // Occur on each hit of a multi-strike move
            switch (atkHoldEffect) {
                case HOLD_EFFECT_FLINCH:
#if B_SERENE_GRACE_BOOST >= GEN_5
                    if (BattlerHasAbility(gBattlerAttacker, ABILITY_SERENE_GRACE, FALSE)) {
                        atkHoldEffectParam *= 2;
                        atkHoldEffectParam = min(100, atkHoldEffectParam);
                    }
                    if (gSideTimers[GetBattlerSide(gBattlerAttacker)].rainbowTimer) {
                        atkHoldEffectParam *= 2;
                        atkHoldEffectParam = min(100, atkHoldEffectParam);
                    }
#endif
                    if (gBattleMoveDamage != 0  // Need to have done damage
                        && !(gMoveResultFlags & MOVE_RESULT_NO_EFFECT) && TARGET_TURN_DAMAGED && (Random() % 100) < atkHoldEffectParam &&
                        gBattleMoves[gCurrentMove].flags & FLAG_KINGS_ROCK_AFFECTED && gBattleMons[gBattlerTarget].hp) {
                        gBattleScripting.moveEffect = MOVE_EFFECT_FLINCH;
                        SetMoveEffect(FALSE, 0);
                    }
                    break;
                case HOLD_EFFECT_BLUNDER_POLICY:
                    if (gBattleStruct->blunderPolicy && gBattleMons[gBattlerAttacker].hp != 0 && CanRaiseStat(gBattlerAttacker, STAT_SPEED)) {
                        gBattleStruct->blunderPolicy = FALSE;
                        gLastUsedItem = atkItem;
                        SetStatChanger(STAT_SPEED, 2);
                        effect = ITEM_STATS_CHANGE;
                        BattleScriptCall(BattleScript_AttackerItemStatRaise);
                    }
                    break;
            }
            break;
        case ITEMEFFECT_LIFEORB_SHELLBELL:
            // Occur after the final hit of a multi-strike move
            switch (atkHoldEffect) {
                case HOLD_EFFECT_SHELL_BELL:
                    REQUIRE(gTurnStructs[gBattlerAttacker].savedDmg)
                    REQUIRE(IsBattlerAlive(gBattlerAttacker))
                    REQUIRE_NOT(BATTLER_MAX_HP(gBattlerAttacker))
                    REQUIRE(CanBattlerHeal(gBattlerAttacker))
                    REQUIRE_NOT(TestSheerForceFlag(gBattlerAttacker, gCurrentMove))
                    REQUIRE(gBattlerAttacker != gBattlerTarget)

                    gLastUsedItem = atkItem;
                    gPotentialItemEffectBattler = gBattlerAttacker;
                    gBattleScripting.battler = gBattlerAttacker;
                    gBattleMoveDamage = (gTurnStructs[gBattlerAttacker].savedDmg / 8) * -1;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = -1;
                    BattleScriptCall(BattleScript_ItemHealHP_Ret);
                    effect = ITEM_HP_CHANGE;
                    break;
                case HOLD_EFFECT_LIFE_ORB: {
                    int canProc = gBattlerAttacker == gBattlerByTurnOrder[gCurrentTurnActionNumber];
                    if (canProc && gQueuedAttackCount) {
                        // Delay life orb until all extra attack actions for the battler are processed
                        int i;
                        for (i = 1; i <= gQueuedAttackCount; i++) {
                            FILTER(gQueuedExtraAttackData[i].attacker == gBattlerAttacker)

                            canProc = FALSE;
                            break;
                        }
                    }

                    REQUIRE(canProc)
                    REQUIRE(gTurnStructs[gBattlerAttacker].damagedMons)
                    REQUIRE(IsBattlerAlive(gBattlerAttacker))
                    REQUIRE_NOT(TestSheerForceFlag(gBattlerAttacker, gCurrentMove))
                    REQUIRE_NOT(BATTLER_HAS_MAGIC_GUARD(gBattlerAttacker))
                    REQUIRE(gBattlerAttacker != gBattlerTarget)

                    gBattleMoveDamage = gBattleMons[gBattlerAttacker].maxHP / 10;
                    if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                    effect = ITEM_HP_CHANGE;
                    BattleScriptCall(BattleScript_ItemHurtRet);
                    gLastUsedItem = gBattleMons[gBattlerAttacker].item;
                } break;
                case HOLD_EFFECT_THROAT_SPRAY:  // Does NOT need to be a damaging move
                    REQUIRE(IsBattlerAlive(gBattlerAttacker))
                    REQUIRE(gRoundStructs[gBattlerAttacker].targetAffected || gTurnStructs[gBattlerAttacker].damagedMons)
                    REQUIRE(IsSoundMove(gBattlerAttacker, gCurrentMove))
                    REQUIRE(CanRaiseStat(gBattlerAttacker, STAT_SPATK))
                    REQUIRE_NOT(NoAliveMonsForEitherParty())

                    gLastUsedItem = atkItem;
                    gBattleScripting.battler = gBattlerAttacker;
                    SetStatChanger(STAT_SPATK, 1);
                    effect = ITEM_STATS_CHANGE;
                    BattleScriptCall(BattleScript_AttackerItemStatRaise);
                    break;
            }
            break;
        case ITEMEFFECT_TARGET:
            if (!(gMoveResultFlags & MOVE_RESULT_NO_EFFECT)) {
                GET_MOVE_TYPE(gCurrentMove, moveType);
                switch (battlerHoldEffect) {
                    case HOLD_EFFECT_RED_CARD:
                        REQUIRE_NOT(IsUnnerveAbilityOnOpposingSide(battlerId))
                        REQUIRE(TARGET_TURN_DAMAGED)

                        TryScheduleSwitch((ExtraSwitchActionStruct){
                            .cause = SWITCH_ITEM,
                            .item = gBattleMons[battlerId].item,
                            .sourceBattler = battlerId,
                            .switchingBattler = gBattlerAttacker,
                            .script = BattleScript_RedCardActivates,
                        });
                        break;
                    case HOLD_EFFECT_EJECT_BUTTON:
                        REQUIRE_NOT(IsUnnerveAbilityOnOpposingSide(battlerId))
                        REQUIRE(TARGET_TURN_DAMAGED)

                        TryScheduleSwitch((ExtraSwitchActionStruct){
                            .cause = SWITCH_ITEM,
                            .item = gBattleMons[battlerId].item,
                            .sourceBattler = battlerId,
                            .switchingBattler = battlerId,
                            .script = BattleScript_EjectButtonActivates,
                        });
                        break;
                    case HOLD_EFFECT_AIR_BALLOON:
                        if (gBattlerTarget != gBattlerAttacker && TARGET_TURN_DAMAGED) {
                            effect = ITEM_EFFECT_OTHER;
                            BattleScriptCall(BattleScript_AirBaloonMsgPop);
                        }
                        break;
                    case HOLD_EFFECT_ROCKY_HELMET:
                        if (TARGET_TURN_DAMAGED && IsMoveMakingContact(gCurrentMove, gBattlerAttacker) && IsBattlerAlive(gBattlerAttacker) &&
                            !BATTLER_HAS_MAGIC_GUARD(gBattlerAttacker)) {
                            gBattleMoveDamage = gBattleMons[gBattlerAttacker].maxHP / 6;
                            if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                            effect = ITEM_HP_CHANGE;
                            BattleScriptCall(BattleScript_RockyHelmetActivates);
                            PREPARE_ITEM_BUFFER(gBattleTextBuff1, gLastUsedItem);
                            RecordItemEffectBattle(battlerId, HOLD_EFFECT_ROCKY_HELMET);
                        }
                        break;
                    case HOLD_EFFECT_WEAKNESS_POLICY:
                        if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && gMoveResultFlags & MOVE_RESULT_SUPER_EFFECTIVE) {
                            effect = ITEM_STATS_CHANGE;
                            BattleScriptCall(BattleScript_WeaknessPolicy);
                        }
                        break;
                    case HOLD_EFFECT_SNOWBALL:
                        if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && moveType == TYPE_ICE) {
                            effect = ITEM_STATS_CHANGE;
                            SetStatChanger(STAT_ATK, 1);
                            BattleScriptCall(BattleScript_TargetItemStatRaise);
                        }
                        break;
                    case HOLD_EFFECT_LUMINOUS_MOSS:
                        if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && moveType == TYPE_WATER) {
                            effect = ITEM_STATS_CHANGE;
                            SetStatChanger(STAT_SPDEF, 1);
                            BattleScriptCall(BattleScript_TargetItemStatRaise);
                        }
                        break;
                    case HOLD_EFFECT_CELL_BATTERY:
                        if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && moveType == TYPE_ELECTRIC) {
                            effect = ITEM_STATS_CHANGE;
                            SetStatChanger(STAT_ATK, 1);
                            BattleScriptCall(BattleScript_TargetItemStatRaise);
                        }
                        break;
                    case HOLD_EFFECT_ABSORB_BULB:
                        if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && moveType == TYPE_WATER) {
                            effect = ITEM_STATS_CHANGE;
                            SetStatChanger(STAT_SPATK, 1);
                            BattleScriptCall(BattleScript_TargetItemStatRaise);
                        }
                        break;
                    case HOLD_EFFECT_JABOCA_BERRY:  // consume and damage attacker if used physical move
                        if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && !DoesSubstituteBlockMove(gBattlerAttacker, battlerId, gCurrentMove, moveType) &&
                            IS_MOVE_PHYSICAL(gCurrentMove) && !BATTLER_HAS_MAGIC_GUARD(gBattlerAttacker)) {
                            gBattleMoveDamage = gBattleMons[gBattlerAttacker].maxHP / 8;
                            if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                            if (HasRipenEffect(battlerId)) gBattleMoveDamage *= 2;

                            effect = ITEM_HP_CHANGE;
                            BattleScriptCall(BattleScript_JabocaRowapBerryActivates);
                            PREPARE_ITEM_BUFFER(gBattleTextBuff1, gLastUsedItem);
                            RecordItemEffectBattle(battlerId, HOLD_EFFECT_ROCKY_HELMET);
                        }
                        break;
                    case HOLD_EFFECT_ROWAP_BERRY:  // consume and damage attacker if used special move
                        if (IsBattlerAlive(battlerId) && TARGET_TURN_DAMAGED && !DoesSubstituteBlockMove(gBattlerAttacker, battlerId, gCurrentMove, moveType) &&
                            IS_MOVE_SPECIAL(gCurrentMove) && !BATTLER_HAS_MAGIC_GUARD(gBattlerAttacker)) {
                            gBattleMoveDamage = gBattleMons[gBattlerAttacker].maxHP / 8;
                            if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                            if (HasRipenEffect(battlerId)) gBattleMoveDamage *= 2;

                            effect = ITEM_HP_CHANGE;
                            BattleScriptCall(BattleScript_JabocaRowapBerryActivates);
                            PREPARE_ITEM_BUFFER(gBattleTextBuff1, gLastUsedItem);
                            RecordItemEffectBattle(battlerId, HOLD_EFFECT_ROCKY_HELMET);
                        }
                        break;
                    case HOLD_EFFECT_KEE_BERRY:  // consume and boost defense if used physical move
                        effect = DamagedStatBoostBerryEffect(battlerId, STAT_DEF, SPLIT_PHYSICAL);
                        break;
                    case HOLD_EFFECT_MARANGA_BERRY:  // consume and boost sp. defense if used special move
                        effect = DamagedStatBoostBerryEffect(battlerId, STAT_SPDEF, SPLIT_SPECIAL);
                        break;
                    case HOLD_EFFECT_STICKY_BARB:
                        if (TARGET_TURN_DAMAGED && (!(gMoveResultFlags & MOVE_RESULT_NO_EFFECT)) && IsMoveMakingContact(gCurrentMove, gBattlerAttacker) &&
                            !DoesSubstituteBlockMove(gBattlerAttacker, battlerId, gCurrentMove, moveType) && IsBattlerAlive(gBattlerAttacker) &&
                            CanStealItem(gBattlerAttacker, gBattlerTarget, gBattleMons[gBattlerTarget].item) &&
                            gBattleMons[gBattlerAttacker].item == ITEM_NONE) {
                            // No sticky hold checks.
                            gEffectBattler = battlerId;                         // gEffectBattler = target
                            StealTargetItem(gBattlerAttacker, gBattlerTarget);  // Attacker takes target's barb
                            BattleScriptCall(BattleScript_StickyBarbTransfer);
                            effect = ITEM_EFFECT_OTHER;
                        }
                        break;
                }
            }
            break;
        case ITEMEFFECT_ORBS:
            switch (battlerHoldEffect) {
                case HOLD_EFFECT_TOXIC_ORB:
                    if (CanBePoisoned(battlerId, battlerId, MOVE_NONE)) {
                        effect = ITEM_STATUS_CHANGE;
                        gBattleMons[battlerId].status1 = STATUS1_TOXIC_POISON;
                        BattleScriptExecute(BattleScript_ToxicOrb);
                        RecordItemEffectBattle(battlerId, battlerHoldEffect);
                    }
                    break;
                case HOLD_EFFECT_FLAME_ORB:
                    if (CanBeBurned(battlerId, battlerId)) {
                        effect = ITEM_STATUS_CHANGE;
                        gBattleMons[battlerId].status1 = STATUS1_BURN;
                        BattleScriptExecute(BattleScript_FlameOrb);
                        RecordItemEffectBattle(battlerId, battlerHoldEffect);
                    }
                    break;
                case HOLD_EFFECT_FROST_ORB:
                    if (CanGetFrostbite(battlerId)) {
                        effect = ITEM_STATUS_CHANGE;
                        gBattleMons[battlerId].status1 = STATUS1_FROSTBITE;
                        BattleScriptExecute(BattleScript_FrostOrb);
                        RecordItemEffectBattle(battlerId, battlerHoldEffect);
                    }
                    break;
                case HOLD_EFFECT_STICKY_BARB:  // Not an orb per se, but similar effect, and needs to NOT activate with pickpocket
                    if (!BATTLER_HAS_MAGIC_GUARD(battlerId)) {
                        gBattleMoveDamage = gBattleMons[battlerId].maxHP / 8;
                        if (gBattleMoveDamage == 0) gBattleMoveDamage = 1;
                        BattleScriptExecute(BattleScript_ItemHurtEnd2);
                        effect = ITEM_HP_CHANGE;
                        RecordItemEffectBattle(battlerId, battlerHoldEffect);
                        PREPARE_ITEM_BUFFER(gBattleTextBuff1, gLastUsedItem);
                    }
                    break;
            }

            if (effect == ITEM_STATUS_CHANGE) {
                gActiveBattler = battlerId;
                BtlController_EmitSetMonData(0, REQUEST_STATUS_BATTLE, 0, 4, &gBattleMons[battlerId].status1);
                MarkBattlerForControllerExec(gActiveBattler);
            }
            break;
    }

    // Berry was successfully used on a Pokemon.
    if (effect && (gLastUsedItem >= FIRST_BERRY_INDEX && gLastUsedItem <= LAST_BERRY_INDEX)) {
        gBattleStruct->ateBerry[battlerId & BIT_SIDE] |= gBitTable[gBattlerPartyIndexes[battlerId]];
        SetCudChew(battlerId, gLastUsedItem);
    }

    return effect;
}

void ClearFuryCutterDestinyBondGrudge(u8 battlerId) {
    gVolatileStructs[battlerId].furyCutterCounter = 0;
    gBattleMons[battlerId].status2 &= ~(STATUS2_DESTINY_BOND);
    gStatuses3[battlerId] &= ~(STATUS3_GRUDGE);
}

void HandleAction_RunBattleScript(void)  // identical to RunBattleScriptCommands
{
#if PRINT_BATTLE_SCRIPT_TRACING
    MGBA_PRINT_DEBUG("Exec: %d Addr: %X Cmd: %X Bytes: %d %d",
                     gBattleControllerExecFlags,
                     gBattlescriptCurrInstr,
                     gBattlescriptCurrInstr[0],
                     gBattlescriptCurrInstr[1],
                     gBattlescriptCurrInstr[2])
#endif
    if (gBattleControllerExecFlags == 0) gBattleScriptingCommandsTable[*gBattlescriptCurrInstr]();
}

u32 SetRandomTarget(u32 battlerId) {
    u32 target;
    static const u8 targets[2][2] = {
        [B_SIDE_PLAYER] = {B_POSITION_OPPONENT_LEFT, B_POSITION_OPPONENT_RIGHT},
        [B_SIDE_OPPONENT] = {B_POSITION_PLAYER_LEFT, B_POSITION_PLAYER_RIGHT},
    };

    if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE) {
        target = GetBattlerAtPosition(targets[GetBattlerSide(battlerId)][Random() % 2]);
        if (!IsBattlerAlive(target)) target ^= BIT_FLANK;
    } else {
        target = GetBattlerAtPosition(targets[GetBattlerSide(battlerId)][0]);
    }

    return target;
}

u32 GetMoveTarget(u8 attacker, MoveEnum move, u8 setTarget) {
    u8 targetBattler = 0;
    u32 moveTarget, side;

    if (setTarget)
        moveTarget = setTarget - 1;
    else
        moveTarget = GetBattlerBattleMoveTargetFlags(move, attacker);

    // Special cases
    if (move == MOVE_CURSE) {
        if (IS_BATTLER_OF_TYPE(attacker, TYPE_GHOST))
            moveTarget = MOVE_TARGET_SELECTED;
        else if (IsBattlerWeatherAffected(attacker, WEATHER_FOG_ANY))
            moveTarget = MOVE_TARGET_SELECTED;
        else
            moveTarget = MOVE_TARGET_USER;
    }

    switch (moveTarget) {
        case MOVE_TARGET_SELECTED:
            side = GetBattlerSide(attacker) ^ BIT_SIDE;
            if (IsAffectedByFollowMe(attacker, side, move)) {
                targetBattler = gSideTimers[side].followmeTarget;
            } else {
                targetBattler = SetRandomTarget(attacker);
                if (!HasRedirectionAbility(attacker, targetBattler, move, gBattleMoves[move].type)) {
                    int opposite = BATTLE_OPPOSITE(attacker);
                    AbilityEnum ability = 0;
                    if (!IsBattlerAlive(opposite) || !(ability = HasRedirectionAbility(attacker, opposite, move, gBattleMoves[move].type)))
                        opposite = BATTLE_PARTNER(opposite);
                    if (ability || (IsBattlerAlive(opposite) && (ability = HasRedirectionAbility(attacker, opposite, move, gBattleMoves[move].type)))) {
                        targetBattler ^= BIT_FLANK;
                        gTurnStructs[targetBattler].redirectedAbility = ability;
                    }
                }
            }
            break;
        case MOVE_TARGET_DEPENDS:
        case MOVE_TARGET_BOTH:
        case MOVE_TARGET_FOES_AND_ALLY:
        case MOVE_TARGET_OPPONENTS_FIELD:
            targetBattler = GetBattlerAtPosition((GetBattlerPosition(attacker) & BIT_SIDE) ^ BIT_SIDE);
            if (!IsBattlerAlive(targetBattler)) {
                if (IsBattlerAlive(BATTLE_PARTNER(targetBattler)))
                    targetBattler = BATTLE_PARTNER(targetBattler);
                else if (moveTarget == MOVE_TARGET_FOES_AND_ALLY && IsBattlerAlive(BATTLE_PARTNER(attacker)))
                    targetBattler = BATTLE_PARTNER(attacker);
            }
            break;
        case MOVE_TARGET_RANDOM:
            side = GetBattlerSide(attacker) ^ BIT_SIDE;
            if (IsAffectedByFollowMe(attacker, side, move))
                targetBattler = gSideTimers[side].followmeTarget;
            else if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE && moveTarget & MOVE_TARGET_RANDOM)
                targetBattler = SetRandomTarget(attacker);
            else
                targetBattler = GetBattlerAtPosition((GetBattlerPosition(attacker) & BIT_SIDE) ^ BIT_SIDE);
            break;
        case MOVE_TARGET_USER_OR_SELECTED:
        case MOVE_TARGET_USER:
        default:
            targetBattler = attacker;
            break;
        case MOVE_TARGET_ALLY:
            if (IsBattlerAlive(BATTLE_PARTNER(attacker)))
                targetBattler = BATTLE_PARTNER(attacker);
            else
                targetBattler = attacker;
            break;
    }

    return targetBattler;
}

static bool32 IsMonEventLegal(u8 battlerId) {
    if (GetBattlerSide(battlerId) == B_SIDE_OPPONENT) return TRUE;
    if (GetMonData(&gPlayerParty[gBattlerPartyIndexes[battlerId]], MON_DATA_SPECIES, NULL) != SPECIES_DEOXYS &&
        GetMonData(&gPlayerParty[gBattlerPartyIndexes[battlerId]], MON_DATA_SPECIES, NULL) != SPECIES_MEW)
        return TRUE;
    return GetMonData(&gPlayerParty[gBattlerPartyIndexes[battlerId]], MON_DATA_EVENT_LEGAL, NULL);
}

u8 IsMonDisobedient(void) {
    s32 rnd;
    s32 calc;
    u8 obedienceLevel = 0;

    if (gBattleTypeFlags & (BATTLE_TYPE_LINK | BATTLE_TYPE_RECORDED_LINK)) return 0;
    if (GetBattlerSide(gBattlerAttacker) == B_SIDE_OPPONENT) return 0;

    if (IsMonEventLegal(gBattlerAttacker))  // only false if illegal Mew or Deoxys
    {
        if (gBattleTypeFlags & BATTLE_TYPE_INGAME_PARTNER && GetBattlerPosition(gBattlerAttacker) == 2) return 0;
        if (gBattleTypeFlags & BATTLE_TYPE_FRONTIER) return 0;
        if (gBattleTypeFlags & BATTLE_TYPE_RECORDED) return 0;
        if (!IsOtherTrainer(gBattleMons[gBattlerAttacker].otId, gBattleMons[gBattlerAttacker].otName)) return 0;
        if (FlagGet(FLAG_BADGE08_GET)) return 0;

        obedienceLevel = 25;

        if (FlagGet(FLAG_BADGE02_GET)) obedienceLevel = 40;
        if (FlagGet(FLAG_BADGE03_GET)) obedienceLevel = 50;
        if (FlagGet(FLAG_BADGE04_GET)) obedienceLevel = 60;
        if (FlagGet(FLAG_BADGE05_GET)) obedienceLevel = 70;
        if (FlagGet(FLAG_BADGE06_GET)) obedienceLevel = 80;
        if (FlagGet(FLAG_BADGE07_GET)) obedienceLevel = 90;
    }

    // if (gBattleMons[gBattlerAttacker].level <= obedienceLevel)
    return 0;
    rnd = (Random() & 255);
    calc = (gBattleMons[gBattlerAttacker].level + obedienceLevel) * rnd >> 8;
    if (calc < obedienceLevel) return 0;

    // is not obedient
    if (gCurrentMove == MOVE_RAGE) gBattleMons[gBattlerAttacker].status2 &= ~(STATUS2_RAGE);
    if (gBattleMons[gBattlerAttacker].status1 & STATUS1_SLEEP && (gCurrentMove == MOVE_SNORE || gCurrentMove == MOVE_SLEEP_TALK)) {
        gBattlescriptCurrInstr = BattleScript_IgnoresWhileAsleep;
        return 1;
    }

    rnd = (Random() & 255);
    calc = (gBattleMons[gBattlerAttacker].level + obedienceLevel) * rnd >> 8;
    if (calc < obedienceLevel) {
        calc = CheckMoveLimitations(gBattlerAttacker, 1 << gCurrMovePos, 0xFF);
        if (calc == 0xF)  // all moves cannot be used
        {
            // Randomly select, then print a disobedient string
            // B_MSG_LOAFING, B_MSG_WONT_OBEY, B_MSG_TURNED_AWAY, or B_MSG_PRETEND_NOT_NOTICE
            SetActiveMultistringChooser(Random() & (NUM_LOAF_STRINGS - 1));
            gBattlescriptCurrInstr = BattleScript_MoveUsedLoafingAround;
            return 1;
        } else  // use a random move
        {
            do {
                gCurrMovePos = gChosenMovePos = Random() & (MAX_MON_MOVES - 1);
            } while (1 << gCurrMovePos & calc);

            gCalledMove = gBattleMons[gBattlerAttacker].moves[gCurrMovePos];
            gBattlescriptCurrInstr = BattleScript_IgnoresAndUsesRandomMove;
            gBattlerTarget = GetMoveTarget(gBattlerAttacker, gCalledMove, 0);
            return 2;
        }
    } else {
        obedienceLevel = gBattleMons[gBattlerAttacker].level - obedienceLevel;

        calc = (Random() & 255);
        if (calc < obedienceLevel && CanSleep(gBattlerAttacker)) {
            // try putting asleep
            int i;
            for (i = 0; i < gBattlersCount; i++) {
                if (gBattleMons[i].status2 & STATUS2_UPROAR) break;
            }
            if (i == gBattlersCount) {
                gBattlescriptCurrInstr = BattleScript_IgnoresAndFallsAsleep;
                return 1;
            }
        }
        calc -= obedienceLevel;
        if (calc < obedienceLevel) {
            u8 moveType = TYPE_MYSTERY;
            gBattleMoveDamage = CalculateMoveDamage(MOVE_NONE, gBattlerAttacker, gBattlerAttacker, &moveType, 40, CRIT_ROLL_ONLY_IF_GUARANTEED, FALSE, TRUE);
            gBattlerTarget = gBattlerAttacker;
            gBattlescriptCurrInstr = BattleScript_IgnoresAndHitsItself;
            gHitMarker |= HITMARKER_UNABLE_TO_USE_MOVE;
            return 2;
        } else {
            // Randomly select, then print a disobedient string
            // B_MSG_LOAFING, B_MSG_WONT_OBEY, B_MSG_TURNED_AWAY, or B_MSG_PRETEND_NOT_NOTICE
            SetActiveMultistringChooser(Random() & (NUM_LOAF_STRINGS - 1));
            gBattlescriptCurrInstr = BattleScript_MoveUsedLoafingAround;
            return 1;
        }
    }
}

bool8 IsItemNegated(u8 battlerId) {
    if (gStatuses3[battlerId] & STATUS3_EMBARGO) return TRUE;
    if (BattlerHasAbility(battlerId, ABILITY_KLUTZ, FALSE)) return TRUE;
    return FALSE;
}

u32 GetBattlerHoldEffect(u8 battlerId, bool32 checkNegating) {
    if (checkNegating && IsItemNegated(battlerId)) return HOLD_EFFECT_NONE;

    gPotentialItemEffectBattler = battlerId;

    if (B_ENABLE_DEBUG && gBattleStruct->debugHoldEffects[battlerId] != 0 && gBattleMons[battlerId].item)
        return gBattleStruct->debugHoldEffects[battlerId];
    else if (gBattleMons[battlerId].item == ITEM_ENIGMA_BERRY)
        return gEnigmaBerries[battlerId].holdEffect;
    else
        return ItemId_GetHoldEffect(gBattleMons[battlerId].item);
}

// Hell skills, extra abilities and items come from gTrainers, which Frontier, e-Reader, Trainer Hill and
// Secret Base opponents don't index: their gTrainerBattleOpponent_A is an id in their own tables
bool32 IsHellTrainerBattle(void) {
    return isHellMode() && (gBattleTypeFlags & BATTLE_TYPE_TRAINER) &&
           !(gBattleTypeFlags & (BATTLE_TYPE_FRONTIER | BATTLE_TYPE_EREADER_TRAINER | BATTLE_TYPE_TRAINER_HILL | BATTLE_TYPE_SECRET_BASE));
}

// Verifies the validity of this item on the hell mode defined items, checks for difficulty and negating pieces
static const struct HellItem* GetSkillItem(u8 battlerId, u32 holdEffect, bool32 checkNegating) {
    if (!IsHellTrainerBattle() || GetBattlerSide(battlerId) != B_SIDE_OPPONENT) return NULL;
    if (checkNegating && IsItemNegated(battlerId)) return NULL;
    for (int i = 0; i < HELL_MODE_EXTRA_ITEMS; i++) {
        const struct HellItem* extra = &gTrainers[gTrainerBattleOpponent_A].hellItems[i];
        if (extra->item != ITEM_NONE && ItemId_GetHoldEffect(extra->item) == holdEffect) return extra;
    }
    return NULL;
}

// Its item or a skill's extra_item. GetBattlerHoldEffect only sees the item
// TODO: the switches on GetBattlerHoldEffect in ItemBattleEffects still only see the item (Leftovers, Shell Bell,
// Life Orb recoil, Rocky Helmet...) until we change them
bool32 BattlerHasHoldEffect(u8 battlerId, u32 holdEffect, bool32 checkNegating) {
    return GetBattlerHoldEffect(battlerId, checkNegating) == holdEffect || GetSkillItem(battlerId, holdEffect, checkNegating);
}

u32 GetBattlerHoldEffectParamFor(u8 battlerId, u32 holdEffect) {
    const struct HellItem* extra = GetSkillItem(battlerId, holdEffect, FALSE);
    if (extra) return extra->strength ? extra->strength : ItemId_GetHoldEffectParam(extra->item);
    return GetBattlerHoldEffectParam(battlerId);
}

bool8 DoesBattlerHaveAbilityShield(u8 battlerId) {
    for (int i = 0; i < ARRAY_COUNT(gBattleMons[battlerId].abilities); i++) {
        if (gAbilities[gBattleMons[battlerId].abilities[i]].blocksAbilitySuppression) return TRUE;
    }
    if (!BattlerHasHoldEffect(battlerId, HOLD_EFFECT_ABILITY_SHIELD, FALSE)) return FALSE;
    return !(gStatuses3[battlerId] & STATUS3_EMBARGO);
}

u32 GetBattlerHoldEffectParam(u8 battlerId) {
    if (gBattleMons[battlerId].item == ITEM_ENIGMA_BERRY)
        return gEnigmaBerries[battlerId].holdEffectParam;
    else
        return ItemId_GetHoldEffectParam(gBattleMons[battlerId].item);
}

bool32 IsMoveMakingContact(MoveEnum move, u8 battlerAtk) {
    if (!gBattleMoves[move].contact) {
        if (move == MOVE_SHELL_SIDE_ARM && gSwapDamageCategory)
            return TRUE;
        else
            return FALSE;
    } else if (BattlerHasAbility(battlerAtk, ABILITY_LONG_REACH, TRUE)) {
        return FALSE;
    }   else if (BattlerHasAbility(battlerAtk, ABILITY_PROJECTAIL, TRUE)) {
        return FALSE;
    } else if (BattlerHasHoldEffect(battlerAtk, HOLD_EFFECT_PROTECTIVE_PADS, TRUE)) {
        return FALSE;
    } else if (BattlerHasHoldEffect(battlerAtk, HOLD_EFFECT_PUNCHING_GLOVE, TRUE) && IsIronFistBoosted(battlerAtk, move)) {
        return FALSE;
    } else {
        return TRUE;
    }
}

ProtectType IsBattlerProtected(u8 battlerId, MoveEnum move) {
    int moveType;

    GET_MOVE_TYPE(move, moveType)

    // Protective Pads doesn't stop Unseen Fist from bypassing Protect effects, so IsMoveMakingContact() isn't used here.
    // This means extra logic is needed to handle Shell Side Arm.
    if (IS_MOVE_STATUS(move) && !(gBattleMoves[move].flags & FLAG_PROTECT_AFFECTED)) return PROTECT_NONE;

    switch (gRoundStructs[battlerId].protectMove) {
        case MOVE_MERCULIGHT:
            if (GetTotalAccuracy(gBattlerAttacker, battlerId, move, NULL) < 101 && !IS_MOVE_STATUS(move)) return PROTECT_BLOCK_ALWAYS_TOUCH;
            break;

        case MOVE_DETECT:
            if (GetTotalAccuracy(gBattlerAttacker, battlerId, move, NULL) < 101) return PROTECT_BLOCK;
            break;
    }

    int evadesProtect = FALSE;

    if ((BATTLER_HAS_ABILITY(gBattlerAttacker, ABILITY_UNSEEN_FIST) || BATTLER_HAS_ABILITY(gBattlerAttacker, ABILITY_FINAL_BLOW)) &&
        (gBattleMoves[move].contact || (move == MOVE_SHELL_SIDE_ARM && gSwapDamageCategory)))
        evadesProtect = TRUE;
    else if (BATTLER_HAS_ABILITY(gBattlerAttacker, ABILITY_DEMOLITIONIST) && gVolatileStructs[gBattlerAttacker].readiedAction)
        evadesProtect = TRUE;
    else if (BATTLER_HAS_ABILITY(gBattlerAttacker, ABILITY_PINNACLE_BLADE) && IsKeenEdge(battlerId, move, moveType))
        evadesProtect = TRUE;
    else if (!(gBattleMoves[move].flags & FLAG_PROTECT_AFFECTED))
        evadesProtect = TRUE;
    else if (gBattleMoves[move].effect == EFFECT_FEINT)
        evadesProtect = TRUE;

    if (!evadesProtect) {
        switch (gRoundStructs[battlerId].protectMove) {
            case MOVE_NONE:
                break;

            case MOVE_OBSTRUCT:
            case MOVE_SILK_TRAP:
            case MOVE_BURNING_BULWARK:
            case MOVE_KINGS_SHIELD:
            // Angel's Wrath
            case MOVE_IRON_DEFENSE:
                if (!IS_MOVE_STATUS(move)) return PROTECT_BLOCK;
                break;

            case MOVE_TANGLING_HUSK:
                if (moveType != TYPE_FIRE) return PROTECT_BLOCK;
                break;

            case MOVE_CAMOUFLAGE:
                return PROTECT_BLOCK_ALWAYS_TOUCH;

            default:
                return PROTECT_BLOCK;
        }

        if (gSideStatuses[GetBattlerSide(battlerId)] & SIDE_STATUS_WIDE_GUARD &&
            GetBattlerBattleMoveTargetFlags(move, gBattlerAttacker) & (MOVE_TARGET_BOTH | MOVE_TARGET_FOES_AND_ALLY))
            return PROTECT_BLOCK;
        else if (gSideStatuses[GetBattlerSide(battlerId)] & SIDE_STATUS_CRAFTY_SHIELD && IS_MOVE_STATUS(move))
            return PROTECT_BLOCK;
        else if (gSideStatuses[GetBattlerSide(battlerId)] & SIDE_STATUS_MAT_BLOCK && !IS_MOVE_STATUS(move))
            return PROTECT_BLOCK;
    }

    switch (gRoundStructs[battlerId].protectMove) {
        case MOVE_ICE_BURN:
        case MOVE_FREEZE_SHOCK:
            return PROTECT_TOUCH_BUT_DAMAGED;
    }

    return PROTECT_NONE;
}

static int CheckGroundingEffects(u8 battlerId) {
    if (BattlerHasHoldEffect(battlerId, HOLD_EFFECT_IRON_BALL, TRUE))
        return TRUE;
    else if (IsGravityActive())
        return TRUE;
    else if (gStatuses3[battlerId] & STATUS3_ROOTED)
        return TRUE;
    else if (gStatuses3[battlerId] & STATUS3_SMACKED_DOWN)
        return TRUE;
    else if (getMonotypeChampType() == TYPE_GROUND && GetBattlerSide(battlerId) == B_SIDE_PLAYER)
        return TRUE;

    return FALSE;
}

static AbilityEnum CheckLevitatingEffects(u8 battlerId) {
    if (gStatuses3[battlerId] & STATUS3_TELEKINESIS)
        return TRUE;
    else if (gStatuses3[battlerId] & STATUS3_MAGNET_RISE)
        return TRUE;
    else if (BattlerHasHoldEffect(battlerId, HOLD_EFFECT_AIR_BALLOON, TRUE))
        return TRUE;
    RETURN_ABILITY_IF_FLAG(battlerId, TRUE, levitate)

    return FALSE;
}

bool32 IsBattlerGroundedIgnoreType(u8 battlerId) {
    if (CheckGroundingEffects(battlerId)) return TRUE;
    return !CheckLevitatingEffects(battlerId);
}

bool32 IsBattlerGrounded(u8 battlerId) {
    if (CheckGroundingEffects(battlerId)) return TRUE;
    if (IS_BATTLER_OF_TYPE(battlerId, TYPE_FLYING)) return FALSE;
    return !CheckLevitatingEffects(battlerId);
}

bool32 IsBattlerAlive(u8 battlerId) {
    if (gBattleMons[battlerId].hp == 0)
        return FALSE;
    else if (battlerId >= gBattlersCount)
        return FALSE;
    else if (gAbsentBattlerFlags & 1 << battlerId)
        return FALSE;
    else
        return TRUE;
}

u8 GetBattleMonMoveSlot(struct BattlePokemon* battleMon, MoveEnum move) {
    u8 i;

    for (i = 0; i < 4; i++) {
        if (battleMon->moves[i] == move) break;
    }
    return i;
}

u32 GetBattlerWeight(u8 battlerId) {
    u32 i;
    u32 weight = GetPokedexHeightWeight(SpeciesToNationalPokedexNum(gBattleMons[battlerId].species), 1);
    u32 holdEffect = GetBattlerHoldEffect(battlerId, TRUE);

    if (BATTLER_HAS_ABILITY(battlerId, ABILITY_HEAVY_METAL)) weight *= 2;

    if (BATTLER_HAS_ABILITY(battlerId, ABILITY_LIGHT_METAL)) weight /= 2;

    if (BATTLER_HAS_ABILITY(battlerId, ABILITY_LEAD_COAT)) weight *= 3;

    if (BATTLER_HAS_ABILITY(battlerId, ABILITY_TERASTAL_TREASURE)) weight *= 3;

    if (BATTLER_HAS_ABILITY(battlerId, ABILITY_CHROME_COAT)) weight *= 3;

    if (holdEffect == HOLD_EFFECT_FLOAT_STONE) weight /= 2;

    for (i = 0; i < gVolatileStructs[battlerId].autotomizeCount; i++) {
        if (weight > 1000) {
            weight -= 1000;
        } else if (weight <= 1000) {
            weight = 1;
            break;
        }
    }

    if (weight == 0) weight = 1;

    return weight;
}

u32 CountBattlerStatIncreases(u8 battlerId, bool32 countEvasionAcc) {
    u32 i;
    u32 count = 0;

    for (i = 0; i < NUM_BATTLE_STATS; i++) {
        if ((i == STAT_ACC || i == STAT_EVASION) && !countEvasionAcc) continue;
        if (gBattleMons[battlerId].statStages[i] > DEFAULT_STAT_STAGE)  // Stat is increased.
            count += gBattleMons[battlerId].statStages[i] - DEFAULT_STAT_STAGE;
    }

    return count;
}

int CountBattlerStatDecreases(int battler) {
    int i;
    int count = 0;

    for (i = 0; i < NUM_STATS; i++) {
        if (gBattleMons[battler].statStages[i] < DEFAULT_STAT_STAGE)  // Stat is increased.
            count += DEFAULT_STAT_STAGE - gBattleMons[battler].statStages[i];
    }

    return count;
}

u32 GetMoveTargetCount(MoveEnum move, u8 battlerAtk, u8 battlerDef) {
    int flags = GetBattlerBattleMoveTargetFlags(move, battlerAtk);
    if (move == MOVE_SPARKLING_ARIA && flags == MOVE_TARGET_FOES_AND_ALLY) flags = MOVE_TARGET_BOTH;
    switch (flags) {
        case MOVE_TARGET_BOTH:
            return IsBattlerAlive(battlerDef) + IsBattlerAlive(BATTLE_PARTNER(battlerDef));
        case MOVE_TARGET_FOES_AND_ALLY:
            return IsBattlerAlive(battlerDef) + IsBattlerAlive(BATTLE_PARTNER(battlerDef)) + IsBattlerAlive(BATTLE_PARTNER(battlerAtk));
        case MOVE_TARGET_OPPONENTS_FIELD:
            return 1;
        case MOVE_TARGET_DEPENDS:
        case MOVE_TARGET_SELECTED:
        case MOVE_TARGET_RANDOM:
        case MOVE_TARGET_USER_OR_SELECTED:
            return IsBattlerAlive(battlerDef);
        case MOVE_TARGET_USER:
            return IsBattlerAlive(battlerAtk);
        default:
            return 0;
    }
}

u16 DivideModifier(u16 mod1, u16 mod2) { return (((u32)mod1) << UQ_4_12_PRECISION) / mod2; }

void MulModifier(u16* modifier, u16 val) { *modifier = UQ_4_12_TO_INT((*modifier * val) + UQ_4_12_ROUND); }

u32 ApplyModifier(u16 modifier, u32 val) { return UQ_4_12_TO_INT((modifier * val) + UQ_4_12_ROUND); }

static const u8 sFlailHpScaleToPowerTable[] = {1, 200, 4, 150, 9, 100, 16, 80, 32, 40, 48, 20};

// format: min. weight (hectograms), base power
static const u16 sWeightToDamageTable[] = {100, 20, 250, 40, 500, 60, 1000, 80, 2000, 100, 0xFFFF, 0xFFFF};

static const u8 sSpeedDiffPowerTable[] = {40, 60, 80, 120, 150};
static const u8 sHeatCrashPowerTable[] = {40, 40, 60, 80, 100, 120};
static const u8 sTrumpCardPowerTable[] = {200, 80, 60, 50, 40};

#include "generated/data/item/natural_gift.h"

static u16 CalcMoveBasePower(MoveEnum move, u8 battlerAtk, u8 battlerDef) {
    u16 basePower = gBattleMoves[move].power;

    switch (gBattleMoves[move].effect) {
        case EFFECT_FLING: {
            u16 item = gTurnStructs[gActiveBattler].flungItem ? gTurnStructs[gActiveBattler].flungItem : gBattleMons[battlerAtk].item;
            switch (item) {
                case ITEM_IRON_BALL:
                case ITEM_BIG_NUGGET:
                    basePower = 130;
                    break;
            }
        } break;
        case EFFECT_ROLLOUT:
            if (!gVolatileStructs[battlerAtk].rolloutCounter) {
                // For damage preview
                REQUIRE(gBattleMons[battlerAtk].status2 & STATUS2_DEFENSE_CURL)
                basePower = basePower << 1;
            } else {
                basePower = basePower << (gVolatileStructs[battlerAtk].rolloutCounter - 1);
            }
            break;
        case EFFECT_MAGNITUDE:
            basePower = gBattleStruct->magnitudeBasePower;
            break;
        case EFFECT_TRIPLE_KICK:
            REQUIRE(gTurnStructs[battlerAtk].multiHitCounter)
            basePower *= 4 - gTurnStructs[battlerAtk].multiHitCounter;
            break;
        case EFFECT_WEATHER_BALL:
            if (HasChloroplast(battlerAtk) || HasAuroraBorealis(battlerAtk))
                basePower *= 2;
            else if (gBattleWeather & WEATHER_ANY && WEATHER_HAS_EFFECT)
                basePower *= 2;
            break;
        case EFFECT_PURSUIT:
            if (gActionsByTurnOrder[GetBattlerTurnOrderNum(gBattlerTarget)] == B_ACTION_SWITCH) basePower *= 2;
            break;
        case EFFECT_NATURAL_GIFT:
            if (ItemId_GetPocket(gBattleMons[battlerAtk].item) == POCKET_BERRIES) {
                basePower = gNaturalGiftTable[gBattleMons[battlerAtk].item - FIRST_BERRY_INDEX].power;
            } else {
                return 0;
            }
            break;
        case EFFECT_WAKE_UP_SLAP:
            if (gBattleMons[battlerDef].status1 & STATUS1_SLEEP || IsComatose(battlerDef)) basePower *= 2;
            break;
        case EFFECT_SMELLINGSALT:
            if (gBattleMons[battlerDef].status1 & STATUS1_PARALYSIS) basePower *= 2;
            break;
        case EFFECT_FOCUS_PUNCH:
            if (gRoundStructs[battlerAtk].physicalDmg || gRoundStructs[battlerAtk].specialDmg) basePower = 40;
            break;
        case EFFECT_EXPLOSION:
            if (move == MOVE_MISTY_EXPLOSION && GetCurrentTerrain() == STATUS_FIELD_MISTY_TERRAIN && IsBattlerGrounded(battlerAtk))
                MulModifier(&basePower, UQ_4_12(1.5));
            break;
        case EFFECT_BEAT_UP:
            basePower = CalcBeatUpPower();
            break;
        case EFFECT_MISC_HIT:
            switch (gBattleMoves[move].argument) {
                case MISC_EFFECT_FAINTED_MON_BOOST:
                    basePower += 10 * gFaintedMonCount[GetBattlerSide(battlerAtk)];
                    break;
                case MISC_EFFECT_ELECTRIC_TERRAIN_BOOST:
                    if (IsBattlerTerrainAffected(battlerAtk, STATUS_FIELD_ELECTRIC_TERRAIN)) basePower = basePower * 3 / 2;
                    break;
                case MISC_EFFECT_TOOK_DAMAGE_BOOST:
                    basePower += 20 * min(6, gBattleStruct->timesDamaged[gBattlerPartyIndexes[battlerAtk]][GetBattlerSide(battlerAtk)]);
                    break;
                case MISC_EFFECT_DOUBLE_DAMAGE:
                    basePower *= 1 + ((Random() % 100) < gBattleMoves[move].secondaryEffectChance);
                    break;
                case MISC_EFFECT_DOUBLE_DAMAGE_VS_BLEEDING:
                    if (gBattleMons[battlerDef].status1 & STATUS1_BLEED || IsBloodStainAffected(battlerDef)) basePower *= 2;
                    break;
                case MISC_EFFECT_50_PERCENT_PLUS_DAMAGE_VS_BLEEDING:
                    if (gBattleMons[battlerDef].status1 & STATUS1_BLEED || IsBloodStainAffected(battlerDef)) basePower *= 1.5;
                    break;
                case MISC_EFFECT_DOUBLE_DAMAGE_IN_FOG:
                    if (IsBattlerWeatherAffected(battlerAtk, WEATHER_FOG_ANY)) basePower *= 2;
                    break;
            }
            break;
    }

    basePower = UpdateBaseDamage(basePower, battlerAtk, battlerDef, move, gBattleMoves[move].effect);

    // move-specific base power changes
    switch (move) {
        case MOVE_WATER_SHURIKEN:
            if (gBattleMons[battlerAtk].species == SPECIES_GRENINJA_ASH)
                basePower = 20;
            else if (BATTLER_HAS_ABILITY(battlerAtk, ABILITY_GIANT_SHURIKEN))
                basePower = 100;
            break;
        case MOVE_DRAGON_DARTS:
            if (BATTLER_HAS_ABILITY(battlerAtk, ABILITY_PARENTAL_BOND)) basePower = basePower * 5 / 4;
            break;
        case MOVE_SELF_DESTRUCT:
            if (gRoundStructs[battlerAtk].physicalDmg || gRoundStructs[battlerAtk].specialDmg) basePower *= 2;
            break;
        case MOVE_DREAM_INVERSION:
            if (gBattleMons[battlerDef].status1 & STATUS1_SLEEP) basePower *= 2;
            break;
        case MOVE_FLYING_PRESS:
            if (BATTLER_HAS_ABILITY(battlerAtk, ABILITY_WRESTLE_SHOWMAN)) basePower += 10;
            break;
        case MOVE_ROAR_OF_TIME:
            if (BattlerHasAbility(battlerAtk, ABILITY_TEMPORAL_RUPTURE, FALSE)) basePower = 100;
            break;
    }

    if (BATTLER_HAS_ABILITY(battlerAtk, ABILITY_ANGELS_WRATH)) {
        switch (move) {
            case MOVE_TACKLE:
                basePower = 100;
                break;
            case MOVE_POISON_STING:
                basePower = 120;
                break;
            case MOVE_ELECTROWEB:
                basePower = 155;
                break;
            case MOVE_BUG_BITE:
                basePower = 140;
                break;
        }
    }

    if (basePower == 0) basePower = 1;
    return basePower;
}

#undef MUL
#undef RESISTANCE

u16 CalculateAbilityMultipliers(
    int battlerAtk, int battlerDef, MoveEnum move, int moveType, int basePower, int typeEffectivenessMultiplier, int isCrit, u16* resistanceMultiplier) {
    u16 multiplier = UQ_4_12(1.0);
    int hasFortKnox = HasFortKnox(battlerDef);

    if (!hasFortKnox) {
        for (int sourceBattler = 0; sourceBattler < gBattlersCount; sourceBattler++) {
            FILTER(battlerAtk == sourceBattler || battlerDef == sourceBattler || IsBattlerAlive(sourceBattler))
            ON_ABILITY(
                sourceBattler,
                FALSE,
                gAbilities[ability].onOffensiveMultiplier && IsApplyOnFlagAppropriate(battlerAtk, sourceBattler, gAbilities[ability].onOffensiveMultiplierFor),
                gAbilities[ability].onOffensiveMultiplier(
                    battlerAtk, ability, battlerDef, move, moveType, basePower, typeEffectivenessMultiplier, isCrit, resistanceMultiplier, &multiplier))
        }
    }

    ON_ABILITY(battlerDef,
               TRUE,
               gAbilities[ability].onDefensiveMultiplier,
               gAbilities[ability].onDefensiveMultiplier(
                   battlerDef, ability, battlerAtk, move, moveType, typeEffectivenessMultiplier, isCrit, resistanceMultiplier, &multiplier))

    // Extra Skill
    if (GET_BATTLER_SIDE(battlerDef) != B_SIDE_PLAYER) {
        ON_SKILL(skill->onDefensiveMultiplier, skill->onDefensiveMultiplier(battlerDef, resistanceMultiplier, &multiplier))
    }

    return multiplier;
}

u32 CalcMoveBasePowerAfterModifiers(MoveEnum move, u8 fixedPower, u8 battlerAtk, u8 battlerDef, u8 moveType, bool32 updateFlags) {
    u32 holdEffectAtk, holdEffectParamAtk;
    u16 basePower = CalcMoveBasePower(move, battlerAtk, battlerDef);
    u16 actualPower = fixedPower ? fixedPower : basePower;
    u16 holdEffectModifier;
    u16 modifier = UQ_4_12(1.0);
    u32 atkSide = GET_BATTLER_SIDE(battlerAtk);

    if (gBattleMoves[move].doubleDamageVsMega && GetBaseSpeciesFromMega(gBattleMons[battlerDef].species)) {
        MulModifier(&modifier, UQ_4_12(2.0));
    }

    holdEffectAtk = GetBattlerHoldEffect(battlerAtk, TRUE);
    holdEffectParamAtk = GetBattlerHoldEffectParam(battlerAtk);
    if (holdEffectParamAtk > 100) holdEffectParamAtk = 100;

    holdEffectModifier = UQ_4_12(1.0) + gPercentToModifier[holdEffectParamAtk];

    // attacker's hold effect
    switch (holdEffectAtk) {
        case HOLD_EFFECT_MUSCLE_BAND:
            if (IS_MOVE_PHYSICAL(move)) MulModifier(&modifier, holdEffectModifier);
            break;
        case HOLD_EFFECT_WISE_GLASSES:
            if (IS_MOVE_SPECIAL(move)) MulModifier(&modifier, holdEffectModifier);
            break;
        case HOLD_EFFECT_SOUL_DEW:
            if ((GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_LATIAS ||
                 GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_LATIOS) &&
                !(gBattleTypeFlags & BATTLE_TYPE_FRONTIER) && IS_MOVE_SPECIAL(move))
                MulModifier(&modifier, holdEffectModifier);
            break;
        case HOLD_EFFECT_GEMS:
            if (gTurnStructs[battlerAtk].gemBoost && gBattleMons[battlerAtk].item)
                MulModifier(&modifier, UQ_4_12(1.0) + gPercentToModifier[gTurnStructs[battlerAtk].gemParam]);
            break;
        case HOLD_EFFECT_PLATE:
        case HOLD_EFFECT_TYPE_POWER:
            if (moveType == ItemId_GetSecondaryId(gBattleMons[battlerAtk].item)) MulModifier(&modifier, holdEffectModifier);
            break;
        case HOLD_EFFECT_TRINITY_EMBLEM:
            if (moveType == TYPE_FIRE || moveType == TYPE_ELECTRIC || moveType == TYPE_WATER) MulModifier(&modifier, holdEffectModifier);
            break;
    }

    // move effect
    switch (gBattleMoves[move].effect) {
        case EFFECT_DOUBLE_DMG_IF_STATUS1:
            if (gBattleMons[battlerDef].status1 & (gBattleMoves[move].argument))
                MulModifier(&modifier, UQ_4_12(2.0));
            else if (gBattleMoves[move].argument & STATUS1_POISON_ANY && IsPoisonedForMove(battlerDef))
                MUL_MODIFIER(&modifier, 2.0);
            break;
        case EFFECT_FACADE:
            if (gBattleMons[battlerAtk].status1 & (STATUS1_BURN | STATUS1_POISON_ANY | STATUS1_PARALYSIS | STATUS1_FROSTBITE | STATUS1_BLEED) ||
                IsBloodStainAffected(battlerAtk))
                MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case EFFECT_BRINE:
            if (gBattleMons[battlerDef].hp <= (gBattleMons[battlerDef].maxHP / 2)) MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case EFFECT_VENOSHOCK:
            if (IsPoisonedForMove(battlerDef)) MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case EFFECT_RETALIATE:
            if (gSideTimers[atkSide].retaliateTimer == 1) MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case EFFECT_SOLARBEAM:
            if (IsBattlerWeatherAffected(battlerAtk, (WEATHER_HAIL_ANY | WEATHER_SANDSTORM_ANY | WEATHER_RAIN_ANY | WEATHER_FOG_ANY)) &&
                !HasChloroplast(gBattlerAttacker))
                MulModifier(&modifier, UQ_4_12(0.5));
            break;
        case EFFECT_STOMPING_TANTRUM:
            if (gBattleStruct->lastMoveFailed & 1 << battlerAtk) MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case EFFECT_BULLDOZE:
        case EFFECT_MAGNITUDE:
        case EFFECT_EARTHQUAKE:
            if (GetCurrentTerrain() == STATUS_FIELD_GRASSY_TERRAIN && !(gStatuses3[battlerDef] & STATUS3_SEMI_INVULNERABLE))
                MulModifier(&modifier, UQ_4_12(1.0));
            break;
        case EFFECT_KNOCK_OFF:
#if B_KNOCK_OFF_DMG >= GEN_6
            if (gBattleMons[battlerDef].item != ITEM_NONE && CanBattlerGetOrLoseItem(battlerDef, gBattleMons[battlerDef].item))
                MulModifier(&modifier, UQ_4_12(1.5));
#endif
            break;
    }

    // various effecs
    if (gRoundStructs[battlerAtk].helpingHand) MulModifier(&modifier, UQ_4_12(1.5));
    if (gStatuses4[battlerAtk] & STATUS4_GHASTLY_ECHO) MulModifier(&modifier, UQ_4_12(1.5));
    if (gStatuses3[battlerAtk] & STATUS3_CHARGED_UP && moveType == TYPE_ELECTRIC) MulModifier(&modifier, UQ_4_12(2.0));
    if (gStatuses3[battlerAtk] & STATUS3_ME_FIRST) MulModifier(&modifier, UQ_4_12(1.5));
    if (gVolatileStructs[battlerDef].fear) MulModifier(&modifier, UQ_4_12(1.25));
    if (gRoundStructs[battlerDef].safePassage) MulModifier(&modifier, UQ_4_12(.65));

    if (IsBattlerTerrainAffected(battlerAtk, STATUS_FIELD_TERRAIN_ANY)) {
        int terrainType = -1;
        switch (gFieldStatuses & STATUS_FIELD_TERRAIN_ANY) {
            case STATUS_FIELD_ELECTRIC_TERRAIN:
                terrainType = TYPE_ELECTRIC;
                break;

            case STATUS_FIELD_PSYCHIC_TERRAIN:
                terrainType = TYPE_PSYCHIC;
                break;

            case STATUS_FIELD_GRASSY_TERRAIN:
                terrainType = TYPE_GRASS;
                break;

            case STATUS_FIELD_MISTY_TERRAIN:
                terrainType = TYPE_FAIRY;
                break;

            case STATUS_FIELD_TOXIC_TERRAIN:
                terrainType = TYPE_POISON;
                break;
        }

        if (terrainType == moveType) MUL_MODIFIER(&modifier, 1.3);
    }

    return ApplyModifier(modifier, actualPower);
}

AbilityEnum IgnoresBurnAtkDrop(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, negatesBurnAtkDrop)
    return FALSE;
}

AbilityEnum IgnoresFrostbiteSpatkDrop(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, negatesFrzSpatkDrop)
    return FALSE;
}

u32 CalculateStat(
    u8 battler, u8 statEnum, u8 secondaryStat[NUM_STATS], MoveEnum move, bool8 isAttack, bool8 isCrit, bool8 isUnaware, bool8 calculatingSecondary) {
    u32 statBase = 0;
    u8 statStage = gBattleMons[battler].statStages[statEnum];
    u8 extraStatLevel = 0;

    if (isWonderRoomActive()) {
        if (statEnum == STAT_ATK)
            statEnum = STAT_SPATK;
        else if (statEnum == STAT_SPATK)
            statEnum = STAT_ATK;
    }

    switch (statEnum) {
        case STAT_HP:
            return 0;
        case STAT_ATK:
            statBase = gBattleMons[battler].attack;
            extraStatLevel = gVolatileStructs[battler].extraAttackLevel;

            // Violent Rush
            if (gVolatileStructs[battler].violentRush) statBase = statBase * 6 / 5;

            // Showdown Mode
            if (gVolatileStructs[battler].showdownMode) statBase = statBase * 6 / 5;

            // Huge Power on First Turn
            if (gVolatileStructs[battler].readiedAction) statBase *= 2;

            // Burn
            if ((gBattleMons[battler].status1 & STATUS1_BURN) && gBattleMoves[move].effect != EFFECT_FACADE && !IgnoresBurnAtkDrop(battler)) statBase /= 2;
            break;

        case STAT_SPATK:
            statBase = gBattleMons[battler].spAttack;
            extraStatLevel = gVolatileStructs[battler].extraSpAttackLevel;

            // Special Violent Rush
            if (gVolatileStructs[battler].rapidResponse) statBase = statBase * 6 / 5;

            // Frostbite
            if ((gBattleMons[battler].status1 & STATUS1_FROSTBITE) && gBattleMoves[move].effect != EFFECT_FACADE && !IgnoresFrostbiteSpatkDrop(battler))
                statBase /= 2;
            break;

        case STAT_DEF:
            statBase = gBattleMons[battler].defense;
            extraStatLevel = gVolatileStructs[battler].extraDefenseLevel;

            // Hail
            if (IS_BATTLER_OF_TYPE(battler, TYPE_ICE) && IsBattlerWeatherAffected(battler, WEATHER_HAIL_ANY)) statBase = statBase * 3 / 2;
            break;

        case STAT_SPDEF:
            statBase = gBattleMons[battler].spDefense;
            extraStatLevel = gVolatileStructs[battler].extraSpDefenseLevel;

            // Sandstorm
            if (IS_BATTLER_OF_TYPE(battler, TYPE_ROCK) && IsBattlerWeatherAffected(battler, WEATHER_SANDSTORM_ANY)) statBase = statBase * 3 / 2;
            break;
        case STAT_SPEED:
            statBase = GetBattlerTotalSpeedStat(battler, calculatingSecondary ? TOTAL_SPEED_SECONDARY : TOTAL_SPEED_PRIMARY, move);
            extraStatLevel = gVolatileStructs[battler].extraSpeedLevel;
            break;
    }

    NonStackingState flags = 0;
    for (int sourceBattler = 0; sourceBattler < gBattlersCount; sourceBattler++) {
        FILTER(sourceBattler == battler || IsBattlerAlive(sourceBattler))
        ON_ABILITY(sourceBattler,
                   TRUE,
                   gAbilities[ability].onStat && IsApplyOnFlagAppropriate(battler, sourceBattler, gAbilities[ability].onStatFor),
                   gAbilities[ability].onStat(ability, battler, move, statEnum, &statBase, &flags))
    }

    if (isUnaware)
        statStage = DEFAULT_STAT_STAGE;
    else if (isWonderRoomActive() && (statEnum == STAT_ATK || statEnum == STAT_SPATK))
        statStage = DEFAULT_STAT_STAGE;
    else if (isCrit && isAttack)
        statStage = max(statStage, DEFAULT_STAT_STAGE);
    else if (isCrit && !isAttack)
        statStage = min(statStage, DEFAULT_STAT_STAGE);

    if (!BenefitsFromStatBuffs(battler)) statStage = min(statStage, DEFAULT_STAT_STAGE);

    if (!calculatingSecondary && secondaryStat) {
        if (statEnum != STAT_SPEED && secondaryStat[statEnum]) {
            statBase = statBase * (100 + secondaryStat[statEnum]) / 100;
        }

        for (int i = STAT_ATK; i < NUM_STATS; i++) {
            FILTER(i != statEnum)
            FILTER(secondaryStat[i])
            statBase += CalculateStat(battler, i, 0, move, isAttack, isCrit, isUnaware, TRUE) * secondaryStat[i] / 100;
        }

        if (statEnum == STAT_SPEED && secondaryStat[STAT_SPEED]) {
            statBase *= gStatStageRatios[statStage][0];
            statBase /= gStatStageRatios[statStage][1];
            statBase += CalculateStat(battler, STAT_SPEED, 0, move, isAttack, isCrit, isUnaware, TRUE) * secondaryStat[STAT_SPEED] / 100;
            return statBase;
        }
    }

    statBase *= gStatStageRatios[statStage][0];
    statBase /= gStatStageRatios[statStage][1];
    if (extraStatLevel) {
        statBase = statBase + ((statBase / 5) * extraStatLevel);
    }

    return statBase;
}

static u32 CalcAttackStat(MoveEnum move, u8 battlerAtk, u8 battlerDef, u8 moveType, bool32 isCrit, bool32 updateFlags) {
    u8 atkStatToUse = IS_MOVE_PHYSICAL(move) ? STAT_ATK : STAT_SPATK;
    u8 secondaryAtkStatToUse[NUM_STATS] = {0};
    u8 statBattler = battlerAtk;
    // Calculates Highest Attack Stat after stat boosts
    bool8 isUnaware = IsUnaware(battlerDef);
    u32 atkStat;
    u16 modifier;

    if (gBattleMoves[move].effect == EFFECT_LASH_OUT) isCrit = TRUE;

    if (gBattleMoves[move].effect == EFFECT_FOUL_PLAY) {
        isUnaware = IsUnaware(battlerAtk);
        statBattler = battlerDef;
    } else if (gBattleMoves[move].effect == EFFECT_BODY_PRESS) {
        atkStatToUse = STAT_DEF;
    } else if (getMonotypeChampType() == TYPE_ICE && GetBattlerSide(battlerDef) == B_SIDE_PLAYER) {
        // Monotype Champ Ice uses Speed to calculate attacks
        atkStatToUse = STAT_SPEED;
    }

    else {
        ON_ABILITY(battlerAtk,
                   FALSE,
                   gAbilities[ability].onChooseOffensiveStat,
                   gAbilities[ability].onChooseOffensiveStat(battlerAtk, move, isCrit, isUnaware, &atkStatToUse, secondaryAtkStatToUse))
    }

    atkStat = CalculateStat(statBattler, atkStatToUse, secondaryAtkStatToUse, move, TRUE, isCrit, isUnaware, FALSE);

    // apply attack stat modifiers
    modifier = UQ_4_12(1.0);

    // Fog
    if (((IS_BATTLER_OF_TYPE(battlerDef, TYPE_GHOST) && !gVolatileStructs[battlerDef].trickOrTreat) || HasTrainerSkill(battlerDef, SKILL_FOG_BENEFITS)) &&
        IsBattlerWeatherAffected(battlerDef, WEATHER_FOG_ANY))
        MUL_MODIFIER(&modifier, .8);

    // Infatuation
    if ((gBattleMons[battlerAtk].status2 & STATUS2_INFATUATION) && (gBattleMons[battlerAtk].status2 & STATUS2_INFATUATED_WITH(battlerDef)))
        MulModifier(&modifier, UQ_4_12(0.75));

    // attacker's hold effect
    switch (GetBattlerHoldEffect(battlerAtk, TRUE)) {
        case HOLD_EFFECT_THICK_CLUB:
            if ((GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_CUBONE ||
                 GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_MAROWAK) &&
                IS_MOVE_PHYSICAL(move))
                MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case HOLD_EFFECT_DEEP_SEA_TOOTH:
            if (gBattleMons[battlerAtk].species == SPECIES_CLAMPERL && IS_MOVE_SPECIAL(move)) MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case HOLD_EFFECT_LIGHT_BALL:
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU) MulModifier(&modifier, UQ_4_12(2.0));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_PARTNER) MulModifier(&modifier, UQ_4_12(1.6));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_BELLE) MulModifier(&modifier, UQ_4_12(1.6));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_COSPLAY) MulModifier(&modifier, UQ_4_12(1.6));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_LIBRE) MulModifier(&modifier, UQ_4_12(1.6));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_POP_STAR) MulModifier(&modifier, UQ_4_12(1.6));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_ROCK_STAR) MulModifier(&modifier, UQ_4_12(1.6));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_PH_D) MulModifier(&modifier, UQ_4_12(1.6));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PICHU) MulModifier(&modifier, UQ_4_12(1.4));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PICHU_SPIKY_EARED) MulModifier(&modifier, UQ_4_12(1.4));
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_PIKACHU_REDUX) MulModifier(&modifier, UQ_4_12(1.0));
            break;
        case HOLD_EFFECT_LEEK:
            if (GET_BASE_SPECIES_ID(gBattleMons[battlerAtk].species) == SPECIES_FARFETCHD && IS_MOVE_PHYSICAL(move)) MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case HOLD_EFFECT_CHOICE_BAND:
            if (IS_MOVE_PHYSICAL(move)) MulModifier(&modifier, UQ_4_12(1.5));
            break;
        case HOLD_EFFECT_CHOICE_SPECS:
            if (IS_MOVE_SPECIAL(move)) MulModifier(&modifier, UQ_4_12(1.5));
            break;
    }

    return ApplyModifier(modifier, atkStat);
}

static bool32 CanEvolve(u32 species) {
    u32 i;

    for (i = 0; gEvolutionTable[species][i].method; i++) {
        if (gEvolutionTable[species][i].method) return TRUE;
    }
    return FALSE;
}

bool32 CanEvolveStrict(SpeciesEnum species) {
    u32 i;

    for (i = 0; gEvolutionTable[species][i].method; i++) {
        if ((gEvolutionTable[species][i].method != EVO_DEEVOLUTION) && gEvolutionTable[species][i].method) return TRUE;
    }
    return FALSE;
}

void SetSwapDamageCategory(int battler, int target, MoveEnum move, Type moveType) {
    switch (gBattleMoves[move].splitFlag) {
        default:
            gSwapDamageCategory = FALSE;
            ON_ABILITY(battler, FALSE, gAbilities[ability].onSwapSplit, gSwapDamageCategory = gAbilities[ability].onSwapSplit(battler, move, moveType);
                       if (gSwapDamageCategory) break)
            break;

        case USE_HIGHEST_OFFENSE: {
            int isTargetUnaware = IsUnaware(target);
            int atk = CalculateStat(battler, STAT_ATK, 0, move, TRUE, FALSE, isTargetUnaware, FALSE);
            int spAtk = CalculateStat(battler, STAT_SPATK, 0, move, TRUE, FALSE, isTargetUnaware, FALSE);
            if (atk > spAtk)
                gSwapDamageCategory = gBattleMoves[move].split == SPLIT_SPECIAL;
            else if (atk < spAtk)
                gSwapDamageCategory = gBattleMoves[move].split == SPLIT_PHYSICAL;
            else
                gSwapDamageCategory = Random() % 2;
            break;
        }

        case USE_HIGHEST_DAMAGE: {
            int isUnaware = IsUnaware(battler);
            int isTargetUnaware = IsUnaware(target);
            // Atk / Def > SpAtk / SpDef is equivalent to Atk * SpDef > SpAtk * Def and doesn't have rounding issues
            int atk = CalculateStat(battler, STAT_ATK, 0, move, TRUE, FALSE, isTargetUnaware, FALSE) *
                      CalculateStat(target, STAT_SPDEF, 0, move, TRUE, FALSE, isUnaware, FALSE);
            int spAtk = CalculateStat(battler, STAT_SPATK, 0, move, TRUE, FALSE, isTargetUnaware, FALSE) *
                        CalculateStat(target, STAT_DEF, 0, move, TRUE, FALSE, isUnaware, FALSE);
            if (atk > spAtk)
                gSwapDamageCategory = gBattleMoves[move].split == SPLIT_SPECIAL;
            else if (atk < spAtk)
                gSwapDamageCategory = gBattleMoves[move].split == SPLIT_PHYSICAL;
            else
                gSwapDamageCategory = Random() % 2;
            break;
        }
    }

    if (BattlerHasHoldEffect(battler, HOLD_EFFECT_SWIRLY_GLASSES, TRUE)) gSwapDamageCategory = !gSwapDamageCategory;
}

u8 CalculateBattlerLowestDefense(u8 battler) {
    u8 defense = gBattleMons[battler].defense;
    u8 specialDefense = gBattleMons[battler].spDefense;

    if (defense < specialDefense)
        return STAT_DEF;
    else
        return STAT_SPDEF;
}

u8 CalculateBattlerHighestAttack(u8 battler) {
    u8 attack = gBattleMons[battler].attack;
    u8 specialAttack = gBattleMons[battler].spAttack;

    if (attack > specialAttack)
        return STAT_ATK;
    else
        return STAT_SPATK;
}

static u32 CalcDefenseStat(MoveEnum move, u8 battlerAtk, u8 battlerDef, u8 moveType, bool32 isCrit, bool32 updateFlags) {
    u8 defStatToUse = 0;
    u8 noPositiveStatStages = isCrit || gBattleMoves[move].flags & FLAG_STAT_STAGES_IGNORED ||
                              (gBattleMons[battlerDef].status2 & STATUS2_WRAPPED &&
                                (BattlerHasAbility(battlerAtk, ABILITY_GRIP_PINCER, FALSE) || BattlerHasAbility(battlerAtk, ABILITY_WORLD_SERPENT, FALSE) || BattlerHasAbility(battlerAtk, ABILITY_ENGULF, FALSE)));
    u8 isUnaware = IsUnaware(battlerAtk);
    u8 secondaryDefStats[NUM_STATS] = {0};

    for (int i = 0; i < gBattlersCount && !defStatToUse; i++) {
        int abilityBattler = (battlerAtk + i) % gBattlersCount;
        FILTER(i == 0 || IsBattlerAlive(abilityBattler))

        ON_ABILITY(abilityBattler,
                   FALSE,
                   gAbilities[ability].onChooseDefensiveStat &&
                       IsTargettedApplyOnFlagAppropriate(battlerAtk, abilityBattler, battlerAtk, battlerDef, gAbilities[ability].onChooseDefensiveStatFor),
                   gAbilities[ability].onChooseDefensiveStat(battlerAtk, battlerDef, move, noPositiveStatStages, isUnaware, &defStatToUse, secondaryDefStats))
    }

    if (!defStatToUse) {
        if (gBattleMoves[move].splitFlag == HITS_SPDEF) {
            defStatToUse = STAT_SPDEF;
        } else if (gBattleMoves[move].splitFlag == HITS_DEF || IS_MOVE_PHYSICAL(move)) {
            defStatToUse = STAT_DEF;
        } else  // is special
        {
            defStatToUse = STAT_SPDEF;
        }
    }

    u32 defStat = CalculateStat(battlerDef, defStatToUse, secondaryDefStats, move, FALSE, noPositiveStatStages, isUnaware, FALSE);

    // apply defense stat modifiers
    u16 modifier = UQ_4_12(1.0);

    // Out of the switch so a skill's extra_item counts too
    // TODO: Generalize the switch with something better
    if (BattlerHasHoldEffect(battlerDef, HOLD_EFFECT_EVIOLITE, TRUE) && CanEvolveStrict(gBattleMons[battlerDef].species) &&
        gBattleMons[battlerDef].species != SPECIES_NECROZMA)
        MulModifier(&modifier, UQ_4_12(1.5));

    // target's hold effects
    switch (GetBattlerHoldEffect(battlerDef, TRUE)) {
        case HOLD_EFFECT_DEEP_SEA_SCALE:
            if (gBattleMons[battlerDef].species == SPECIES_CLAMPERL && defStatToUse == STAT_SPDEF) MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case HOLD_EFFECT_METAL_POWDER:
            if (gBattleMons[battlerDef].species == SPECIES_DITTO && defStatToUse == STAT_DEF && !(gBattleMons[battlerDef].status2 & STATUS2_TRANSFORMED))
                MulModifier(&modifier, UQ_4_12(2.0));
            break;
        case HOLD_EFFECT_ASSAULT_VEST:
            if (defStatToUse == STAT_SPDEF) MulModifier(&modifier, UQ_4_12(1.5));
            break;
        case HOLD_EFFECT_TACTICAL_VEST:
            if (defStatToUse == STAT_DEF) MulModifier(&modifier, UQ_4_12(1.5));
            break;
#if B_SOUL_DEW_BOOST <= GEN_6
        case HOLD_EFFECT_SOUL_DEW:
            if ((GET_BASE_SPECIES_ID(gBattleMons[battlerDef].species) == SPECIES_LATIAS ||
                 GET_BASE_SPECIES_ID(gBattleMons[battlerDef].species) == SPECIES_LATIOS) &&
                !(gBattleTypeFlags & BATTLE_TYPE_FRONTIER) && defStatToUse == STAT_SPDEF)
                MulModifier(&modifier, UQ_4_12(1.5));
            break;
#endif
    }

    return ApplyModifier(modifier, defStat);
}

u8 StabMultiplierInHalves(u8 battler, u8 moveType, MoveEnum move) {
    if (move == MOVE_STRUGGLE) return 2;
    if (IsAbilityOnFieldExcept(battler, ABILITY_RELIC_STONE)) return 2;
    int isStab = IS_BATTLER_OF_TYPE(battler, moveType);
    if (!isStab) {
        ON_ABILITY(battler, FALSE, gAbilities[ability].onStab, isStab = gAbilities[ability].onStab(moveType); if (isStab) break)
    }
    if (isStab) {
        ON_ABILITY(battler, FALSE, gAbilities[ability].adaptability, return 4)
        return 3;
    }
    return 2;
}

u16 GetParentalBondMultiplier(MultihitType parentalBondType, int turn) {
    switch (parentalBondType) {
        case PARENTAL_BOND_HYPER_AGGRESSIVE:
            REQUIRE(turn)
            return UQ_4_12(0.25);

        case PARENTAL_BOND_THREE_HEADED:
            if (turn == 1) return UQ_4_12(0.2);
            if (turn == 2) return UQ_4_12(0.15);
            break;

        case PARENTAL_BOND_MINION_CONTROL:
            REQUIRE(turn)
            return UQ_4_12(0.1);

        case PARENTAL_BOND_PRIMAL_MAW:
            REQUIRE(turn)
            return UQ_4_12(0.4);

        case PARENTAL_BOND_DUAL_WIELD:
            return UQ_4_12(0.7);

        case PARENTAL_BOND_FAMILIA_BOND:
            REQUIRE(turn)
            return UQ_4_12(0.5);

        case PARENTAL_BOND_MAGUS_BLADES:
            REQUIRE(turn)
            return UQ_4_12(0.6);
    }

    return UQ_4_12(1.0);
}

u32 CalcFinalDmg(u32 dmg, MoveEnum move, u8 battlerAtk, u8 battlerDef, u8 moveType, u16 typeEffectivenessModifier, bool32 isCrit, bool32 updateFlags) {
    u32 percentBoost;
    u32 defSide = GET_BATTLER_SIDE(battlerDef);
    u16 finalModifier = UQ_4_12(1.0);
    u8 sliderValue = gSaveBlock2Ptr->damageSliderValue;
    u16 ignored;

    // check multiple targets in double battle
    if (GetMoveTargetCount(move, battlerAtk, battlerDef) >= 2) MulModifier(&finalModifier, UQ_4_12(0.75));

    // take type effectiveness
    MulModifier(&finalModifier, typeEffectivenessModifier);

    MulModifier(&finalModifier,
                CalculateAbilityMultipliers(
                    battlerAtk, battlerDef, move, moveType, CalcMoveBasePower(move, battlerAtk, battlerDef), typeEffectivenessModifier, isCrit, &ignored));

    // check crit
    if (isCrit) {
        if (gBattleMoves[move].effect == EFFECT_MISC_HIT && gBattleMoves[move].argument == MISC_EFFECT_INCREASED_CRIT_DAMAGE) {
            dmg = ApplyModifier(UQ_4_12(2.0), dmg);
        } else {
            dmg = ApplyModifier(UQ_4_12(1.5), dmg);
        }
    }

    if (isHellMode()) {
        // Post-Brawly, enemy teams take 10% less damage (35% damage reduction total as a result of combining with Global-wide damage reduction)
        if (defSide != B_SIDE_PLAYER && FlagGet(FLAG_BADGE02_GET)) dmg = ApplyModifier(UQ_4_12(0.9), dmg);

        // Global-wide damage reduction (-25% applies to you and the opponent)
        dmg = ApplyModifier(UQ_4_12(0.75), dmg);

        sliderValue = DAMAGE_SLIDER_VALUE_DEFAULT;
    }

    // This way it can be set in scripts when needed
    if (VarGet(VAR_DAMAGE_SLIDER_VALUE) != DAMAGE_SLIDER_VALUE_DEFAULT) sliderValue = VarGet(VAR_DAMAGE_SLIDER_VALUE);

    // Damage Slider
    switch (sliderValue) {
        case DAMAGE_SLIDER_VALUE_10_PERCENT:  // 10%
            dmg = ApplyModifier(UQ_4_12(0.1), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_20_PERCENT:  // 20%
            dmg = ApplyModifier(UQ_4_12(0.2), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_30_PERCENT:  // 30%
            dmg = ApplyModifier(UQ_4_12(0.3), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_40_PERCENT:  // 40%
            dmg = ApplyModifier(UQ_4_12(0.4), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_50_PERCENT:  // 50%
            dmg = ApplyModifier(UQ_4_12(0.5), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_60_PERCENT:  // 60%
            dmg = ApplyModifier(UQ_4_12(0.6), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_70_PERCENT:  // 70%
            dmg = ApplyModifier(UQ_4_12(0.7), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_80_PERCENT:  // 80%
            dmg = ApplyModifier(UQ_4_12(0.8), dmg);
            break;
        case DAMAGE_SLIDER_VALUE_90_PERCENT:  // 90%
            dmg = ApplyModifier(UQ_4_12(0.9), dmg);
            break;
    }

#define CHECK_WEATHER_DOUBLE_BOOST(boost, drop) (BATTLER_HAS_ABILITY(battlerAtk, ABILITY_WEATHER_DOUBLE_BOOST) ? UQ_4_12(boost) : UQ_4_12(drop))

    // check sunny/rain weather
    if (IsBattlerWeatherAffected(battlerAtk, WEATHER_RAIN_PERMANENT)) {
        if (gBattleMoves[move].effect == EFFECT_WEATHER_BOOST)
            dmg = ApplyModifier(CHECK_WEATHER_DOUBLE_BOOST(1.2 * 1.2, 1.2), dmg);
        else if (moveType == TYPE_FIRE)
            dmg = ApplyModifier(CHECK_WEATHER_DOUBLE_BOOST(1.2, 0.5), dmg);
        else if (moveType == TYPE_WATER)
            dmg = ApplyModifier(UQ_4_12(1.2), dmg);
    } else if (IsBattlerWeatherAffected(battlerAtk, WEATHER_RAIN_TEMPORARY | WEATHER_RAIN_PRIMAL)) {
        if (gBattleMoves[move].effect == EFFECT_WEATHER_BOOST)
            dmg = ApplyModifier(CHECK_WEATHER_DOUBLE_BOOST(1.5 * 1.5, 1.5), dmg);
        else if (moveType == TYPE_FIRE)
            dmg = ApplyModifier(CHECK_WEATHER_DOUBLE_BOOST(1.5, 0.5), dmg);
        else if (moveType == TYPE_WATER)
            dmg = ApplyModifier(UQ_4_12(1.5), dmg);
    } else if (IsBattlerWeatherAffected(battlerAtk, WEATHER_SUN_PERMANENT)) {
        if (gBattleMoves[move].effect == EFFECT_WEATHER_BOOST)
            dmg = ApplyModifier(CHECK_WEATHER_DOUBLE_BOOST(1.2 * 1.2, 1.2), dmg);
        else if (moveType == TYPE_FIRE)
            dmg = ApplyModifier(UQ_4_12(1.2), dmg);
        else if (moveType == TYPE_WATER) {
            u16 modifier = CHECK_WEATHER_DOUBLE_BOOST(1.2, 0.5);
            if (modifier < UQ_4_12(1.0)) {
                if (BATTLER_HAS_ABILITY(battlerAtk, ABILITY_NIKA))
                    modifier = UQ_4_12(1.0);
                else if (move == MOVE_STEAM_ERUPTION)
                    modifier = UQ_4_12(1.0);
            }
            dmg = ApplyModifier(modifier, dmg);
        }
    } else if (IsBattlerWeatherAffected(battlerAtk, WEATHER_SUN_TEMPORARY | WEATHER_SUN_PRIMAL)) {
        if (gBattleMoves[move].effect == EFFECT_WEATHER_BOOST)
            dmg = ApplyModifier(CHECK_WEATHER_DOUBLE_BOOST(1.5 * 1.5, 1.5), dmg);
        else if (moveType == TYPE_FIRE)
            dmg = ApplyModifier(UQ_4_12(1.5), dmg);
        else if (moveType == TYPE_WATER) {
            u16 modifier = CHECK_WEATHER_DOUBLE_BOOST(1.5, 0.5);
            if (modifier < UQ_4_12(1.0)) {
                if (BATTLER_HAS_ABILITY(battlerAtk, ABILITY_NIKA))
                    modifier = UQ_4_12(1.0);
                else if (move == MOVE_STEAM_ERUPTION)
                    modifier = UQ_4_12(1.0);
            }
            dmg = ApplyModifier(modifier, dmg);
        }
    }

#undef CHECK_WEATHER_DOUBLE_BOOST

    // check stab
    switch (StabMultiplierInHalves(battlerAtk, moveType, move)) {
        case 4:
            MulModifier(&finalModifier, UQ_4_12(2.0));
            break;
        case 3:
            MulModifier(&finalModifier, UQ_4_12(1.5));
            break;
    }

    // reflect, light screen, aurora veil
    if (((gSideStatuses[defSide] & SIDE_STATUS_REFLECT && IS_MOVE_PHYSICAL(move)) ||
         (gSideStatuses[defSide] & SIDE_STATUS_LIGHTSCREEN && IS_MOVE_SPECIAL(move)) || (gSideStatuses[defSide] & SIDE_STATUS_AURORA_VEIL)) &&
        !Infiltrates(battlerAtk, move, moveType, INFILTRATE_SCREENS | INFILTRATE_BREAK_SCREENS) && !isCrit) {
        if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE)
            MulModifier(&finalModifier, UQ_4_12(0.66));
        else
            MulModifier(&finalModifier, UQ_4_12(0.5));
    }

    if (gTurnStructs[battlerAtk].parentalBondOn) {
        MulModifier(&finalModifier,
                    GetParentalBondMultiplier(gTurnStructs[battlerAtk].parentalBondTrigger,
                                              gTurnStructs[battlerAtk].parentalBondInitialCount - gTurnStructs[battlerAtk].parentalBondOn));
    }

    // target's ally's abilities
    if (BATTLER_HAS_ABILITY_AND_ALIVE(BATTLE_PARTNER(battlerDef), ABILITY_FRIEND_GUARD, TRUE)) MulModifier(&finalModifier, UQ_4_12(0.75));
    if (BATTLER_HAS_ABILITY_AND_ALIVE(BATTLE_PARTNER(battlerDef), ABILITY_CARETAKER, TRUE)) MulModifier(&finalModifier, UQ_4_12(0.75));
    if (BATTLER_HAS_ABILITY_AND_ALIVE(BATTLE_PARTNER(battlerDef), ABILITY_FOOD_LOVERS, TRUE)) MulModifier(&finalModifier, UQ_4_12(0.75));

    // attacker's hold effect
    switch (GetBattlerHoldEffect(battlerAtk, TRUE)) {
        case HOLD_EFFECT_METRONOME:
            percentBoost = min((gBattleStruct->sameMoveTurns[battlerAtk] * GetBattlerHoldEffectParam(battlerAtk)), 100);
            MulModifier(&finalModifier, UQ_4_12(1.0) + gPercentToModifier[percentBoost]);
            break;
        case HOLD_EFFECT_AMULET_COIN:
            if (gBattleMons[battlerAtk].species == SPECIES_MEOWTH_PARTNER || gBattleMons[battlerAtk].species == SPECIES_MEOWTH_PARTNER_MEGA)
                MUL_MODIFIER(&finalModifier, 1.3);
            break;
        case HOLD_EFFECT_PUNCHING_GLOVE:
            if (IsIronFistBoosted(battlerAtk, move)) MulModifier(&finalModifier, UQ_4_12(1.1));
            break;
    }
    // See Eviolite above
    if (BattlerHasHoldEffect(battlerAtk, HOLD_EFFECT_EXPERT_BELT, TRUE) && typeEffectivenessModifier >= UQ_4_12(2.0)) MulModifier(&finalModifier, UQ_4_12(1.2));
    if (BattlerHasHoldEffect(battlerAtk, HOLD_EFFECT_LIFE_ORB, TRUE)) MulModifier(&finalModifier, UQ_4_12(1.3));
    // Metaphor Cloak: moves with a secondary effect deal half damage (their effect chance is doubled in GetMoveEffectChance)
    if (BattlerHasHoldEffect(battlerAtk, HOLD_EFFECT_METAPHOR_CLOAK, TRUE) && gBattleMoves[move].flags & FLAG_SHEER_FORCE_BOOST) MulModifier(&finalModifier, UQ_4_12(0.5));

    // target's hold effect
    switch (GetBattlerHoldEffect(battlerDef, TRUE)) {
        // berries reducing dmg
        case HOLD_EFFECT_RESIST_BERRY:
            if (moveType == ItemId_GetSecondaryId(gBattleMons[battlerDef].item) && (moveType == TYPE_NORMAL || typeEffectivenessModifier >= UQ_4_12(2.0)) &&
                !IsUnnerveAbilityOnOpposingSide(battlerDef)) {
                if (HasRipenEffect(battlerDef))
                    MulModifier(&finalModifier, UQ_4_12(0.25));
                else
                    MulModifier(&finalModifier, UQ_4_12(0.5));
                if (updateFlags) gTurnStructs[battlerDef].berryReduced = TRUE;
            }
            break;
    }

    if (gRoundStructs[battlerDef].glaiveRush) MulModifier(&finalModifier, UQ_4_12(2.0));

    if (gBattleMoves[move].flags & FLAG_DMG_UNDERGROUND && gStatuses3[battlerDef] & STATUS3_UNDERGROUND) MulModifier(&finalModifier, UQ_4_12(2.0));
    if (gBattleMoves[move].flags & FLAG_DMG_UNDERWATER && gStatuses3[battlerDef] & STATUS3_UNDERWATER) MulModifier(&finalModifier, UQ_4_12(2.0));
    if (gBattleMoves[move].flags & FLAG_DMG_2X_IN_AIR && gStatuses3[battlerDef] & STATUS3_ON_AIR) MulModifier(&finalModifier, UQ_4_12(2.0));

    if (typeEffectivenessModifier >= UQ_4_12(2.0) && gBattleMoves[move].effect == EFFECT_MISC_HIT &&
        gBattleMoves[move].argument == MISC_EFFECT_SUPEREFFECTIVE_BOOST) {
        MulModifier(&finalModifier, UQ_4_12(4.0 / 3.0));
    }

    dmg = ApplyModifier(finalModifier, dmg);
    if (dmg == 0) dmg = 1;

    return dmg;
}

s32 DoMoveDamageCalcInternal(
    MoveEnum move, u8 battlerAtk, u8 battlerDef, u8 moveType, s32 fixedBasePower, u8 critRoll, bool32 updateFlags, u16 typeEffectivenessModifier) {
    s32 dmg;

    // Don't calculate damage if the move has no effect on target.
    if (typeEffectivenessModifier == UQ_4_12(0)) return -1;

    SetCritFlag(battlerAtk, battlerDef, move, typeEffectivenessModifier, critRoll);

    gBattleMovePower = CalcMoveBasePowerAfterModifiers(move, fixedBasePower, battlerAtk, battlerDef, moveType, updateFlags);

    // long dmg basic formula
    dmg = ((gBattleMons[battlerAtk].level * 2) / 5) + 2;
    dmg *= gBattleMovePower;
    dmg *= CalcAttackStat(move, battlerAtk, battlerDef, moveType, gIsCriticalHit, updateFlags);
    dmg /= CalcDefenseStat(move, battlerAtk, battlerDef, moveType, gIsCriticalHit, updateFlags);
    dmg = (dmg / 50) + 2;

    // Calculate final modifiers.
    dmg = CalcFinalDmg(dmg, move, battlerAtk, battlerDef, moveType, typeEffectivenessModifier, gIsCriticalHit, updateFlags);

    // Monotype Champ Damage Mods
    switch (getMonotypeChampType()) {
        case TYPE_GRASS:
            // 30% damage reduction for champions team
            if (GetBattlerSide(battlerDef) != B_SIDE_PLAYER) dmg = dmg * 0.7;
            break;
        case TYPE_PSYCHIC:
            // 30% blanket damage reduction for champions team
            if (GetBattlerSide(battlerDef) != B_SIDE_PLAYER) dmg = dmg * 0.7;
            break;
        case TYPE_ELECTRIC:
            // 30% damage reduction for champions team
            if (GetBattlerSide(battlerDef) != B_SIDE_PLAYER) dmg = dmg * 0.7;
            break;
        case TYPE_POISON:
            // 30% blanket damage reduction
            dmg = dmg * 0.7;
            break;
        case TYPE_STEEL:
            // 30% damage reduction
            dmg = dmg * 0.7;
            break;
        case TYPE_GROUND:
            // Ground champions mons have 35% reduced damage from super effective attacks
            if (GetBattlerSide(battlerDef) != B_SIDE_PLAYER) {
                if (typeEffectivenessModifier >= UQ_4_12(2.0)) dmg = dmg * 0.65;
            }
            break;
        case TYPE_FIGHTING:
            // Super effective moves do neutral damage
            if (typeEffectivenessModifier == UQ_4_12(4.0))
                dmg = dmg / 4;
            else if (typeEffectivenessModifier == UQ_4_12(2.0))
                dmg = dmg / 2;

            // Fighting moves boosted for both sides by 1.5x
            if (gBattleMoves[move].type == TYPE_FIGHTING) {
                dmg = dmg * 1.5;
            }
            break;
    }

    return dmg;
}

static s32 DoMoveDamageCalc(MoveEnum move,
                            u8 battlerAtk,
                            u8 battlerDef,
                            u8* moveType,
                            s32 fixedBasePower,
                            u8 critRoll,
                            bool32 randomFactor,
                            bool32 updateFlags,
                            u16* typeEffectivenessModifier) {
    s32 dmg;
    SetSwapDamageCategory(battlerAtk, battlerDef, move, *moveType);
    *typeEffectivenessModifier = CalcTypeEffectivenessMultiplier(move, *moveType, battlerAtk, battlerDef, updateFlags);
    dmg = DoMoveDamageCalcInternal(move, battlerAtk, battlerDef, *moveType, fixedBasePower, critRoll, updateFlags, *typeEffectivenessModifier);

    if (gBattleMoves[move].type2 && gBattleMoves[move].type2 != *moveType && gBattleMoves[move].type2 != TYPE_MYSTERY) {
        u8 type2 = gBattleMoves[move].type2;
        u16 typeEffectivenessModifier2 = CalcTypeEffectivenessMultiplier(move, type2, battlerAtk, battlerDef, FALSE);
        s32 dmg2 = DoMoveDamageCalcInternal(move, battlerAtk, battlerDef, type2, fixedBasePower, critRoll, FALSE, typeEffectivenessModifier2);

        if (dmg2 > dmg) {
            *typeEffectivenessModifier = typeEffectivenessModifier2;
            dmg = dmg2;
            *moveType = type2;
            if (updateFlags) UpdateMoveResultFlags(typeEffectivenessModifier2);
        }
    }

    if (dmg < 0) return 0;

    // Add a random factor.
    if (randomFactor) {
        s32 roll = (IsAbilityOnSide(battlerDef, ABILITY_BAD_LUCK) || IsAbilityOnSide(battlerDef, ABILITY_BAD_OMEN) || IsAbilityOnSide(battlerDef, ABILITY_CURSED_DOLL)) ? 15 : Random() % 16;
        dmg *= 100 - roll;
        dmg /= 100;
    }

    if (dmg == 0) dmg = 1;

    return dmg;
}

s32 DoMoveDamageCalcBattleMenu(MoveEnum move, u8 battlerAtk, u8 battlerDef, u8* moveType, u8 critRoll, u8 randomFactor, u16* typeEffectivenessModifier) {
    s32 dmg = DoMoveDamageCalc(move, battlerAtk, battlerDef, moveType, 0, critRoll, FALSE, FALSE, typeEffectivenessModifier);

    if (IsAbilityOnSide(battlerDef, ABILITY_BAD_LUCK) || IsAbilityOnSide(battlerDef, ABILITY_BAD_OMEN) || IsAbilityOnSide(battlerDef, ABILITY_CURSED_DOLL)) randomFactor = 16;

    // Add a random factor.
    dmg *= 100 - randomFactor;
    dmg /= 100;

    if (dmg == 0 && *typeEffectivenessModifier > 0) dmg = 1;

    return dmg;
}

s32 CalculateMoveDamage(MoveEnum move, u8 battlerAtk, u8 battlerDef, u8* moveType, s32 fixedBasePower, u8 critRoll, bool32 randomFactor, bool32 updateFlags) {
    u16 typeEffectiveness;
    return DoMoveDamageCalc(move, battlerAtk, battlerDef, moveType, fixedBasePower, critRoll, randomFactor, updateFlags, &typeEffectiveness);
}

// for AI - get move damage and effectiveness with one function call
s32 CalculateMoveDamageAndEffectiveness(MoveEnum move, u8 battlerAtk, u8 battlerDef, u8* moveType, u16* typeEffectivenessModifier) {
    int val = DoMoveDamageCalc(move, battlerAtk, battlerDef, moveType, 0, CRIT_ROLL_ONLY_IF_GUARANTEED, FALSE, FALSE, typeEffectivenessModifier);
    gSwapDamageCategory = FALSE;
    return val;
}

int CalcMoveDamageAi(MoveEnum move, int battlerAtk, int battlerDef, u8* moveType, int fixedBasePower, struct MoveState* moveState) {
    u16 typeEffectivenessModifier;
    int val = DoMoveDamageCalc(move, battlerAtk, battlerDef, moveType, fixedBasePower, CRIT_ROLL_ONLY_IF_GUARANTEED, 0, FALSE, &typeEffectivenessModifier);

    if (typeEffectivenessModifier > UQ_4_12(1.0))
        moveState->effectiveness = AI_EFFECTIVENESS_SE;
    else if (typeEffectivenessModifier < UQ_4_12(1.0))
        moveState->effectiveness = AI_EFFECTIVENESS_NVE;

    moveState->type = *moveType;
    return val;
}

#include "generated/data/move_type_modifiers.h"

void MulByTypeEffectiveness(u16* modifier, MoveEnum move, u8 moveType, u8 battlerDef, u8 defType, u8 battlerAtk, bool32 recordAbilities) {
    u16 mod = GetTypeModifier(moveType, defType, battlerAtk, battlerDef);

    int abilityModified = FALSE;
    ON_ABILITY(
        battlerAtk, FALSE, gAbilities[ability].onTypeEffectiveness, if (gAbilities[ability].onTypeEffectiveness(battlerAtk, defType, move, moveType, &mod)) {
            abilityModified = TRUE;
            break;
        })

    if (!abilityModified) {
        if (mod == UQ_4_12(0.0) && HasTrainerSkill(battlerAtk, SKILL_IGNORE_IMMUNITIES)) {
            mod = UQ_4_12(1.0);
        } else if (mod == UQ_4_12(0.0) && BattlerHasHoldEffect(battlerDef, HOLD_EFFECT_RING_TARGET, TRUE)) {
            mod = UQ_4_12(1.0);
            if (recordAbilities) RecordItemEffectBattle(battlerDef, HOLD_EFFECT_RING_TARGET);
        } else if ((moveType == TYPE_FIGHTING || moveType == TYPE_NORMAL) && defType == TYPE_GHOST && gStatuses4[battlerDef] & STATUS4_FORESIGHT &&
                   mod == UQ_4_12(0.0)) {
            mod = UQ_4_12(1.0);
        } else if (moveType == TYPE_FAIRY && (defType == TYPE_POISON || defType == TYPE_STEEL) && GetBattlerSide(battlerDef) == B_SIDE_PLAYER &&
                   getMonotypeChampType() == TYPE_FAIRY) {
            mod = UQ_4_12(2.0);  // super-effective
        } else if (mod == UQ_4_12(0.0) && GetBattlerSide(battlerDef) == B_SIDE_PLAYER && getMonotypeChampType() == TYPE_DRAGON) {
            mod = UQ_4_12(1.0);
        } else if (getMonotypeChampType() == TYPE_ROCK) {
            if (GetBattlerSide(battlerDef) == B_SIDE_PLAYER && defType == TYPE_ROCK && moveType == TYPE_ROCK)
                mod = UQ_4_12(2.0);  // super-effective
            else if (GetBattlerSide(battlerDef) != B_SIDE_PLAYER && moveType == TYPE_ROCK)
                mod = UQ_4_12(0.0);  // Immune
        } else if (gVolatileStructs[battlerDef].iceStatue && moveType == TYPE_ICE && defType == TYPE_ICE && mod < UQ_4_12(1)) {
            mod *= 2;
        }
    }

    if (moveType == TYPE_GROUND && defType == TYPE_FLYING && IsBattlerGrounded(battlerDef) && mod == UQ_4_12(0.0)) mod = UQ_4_12(1.0);

    mod = UpdateTypeModifier(defType, gBattleMoves[move].effect, mod);

    if (moveType == TYPE_FIRE && gVolatileStructs[battlerDef].tarShot) mod = UQ_4_12(2.0);  // super-effective

    // WEATHER_STRONG_WINDS weakens Super Effective moves against Flying-type Pokémon
    if (gBattleWeather & WEATHER_STRONG_WINDS && WEATHER_HAS_EFFECT) {
        if (defType == TYPE_FLYING && mod >= UQ_4_12(2.0)) mod = UQ_4_12(1.0);
    }

    MulModifier(modifier, mod);
}

static void TryNoticeIllusionInTypeEffectiveness(u32 move, u32 moveType, u32 battlerAtk, u32 battlerDef, u16 resultingModifier, u32 illusionSpecies) {
    // Check if the type effectiveness would've been different if the pokemon really had the types as the disguise.
    u16 presumedModifier = UQ_4_12(1.0);
    MulByTypeEffectiveness(&presumedModifier, move, moveType, battlerDef, gBaseStats[illusionSpecies].type1, battlerAtk, FALSE);
    if (gBaseStats[illusionSpecies].type2 != gBaseStats[illusionSpecies].type1)
        MulByTypeEffectiveness(&presumedModifier, move, moveType, battlerDef, gBaseStats[illusionSpecies].type2, battlerAtk, FALSE);

    // TODO: Allow AI to notice illusion
}

static void UpdateMoveResultFlags(u16 modifier) {
    if (modifier == UQ_4_12(0.0)) {
        gMoveResultFlags |= MOVE_RESULT_DOESNT_AFFECT_FOE;
        gMoveResultFlags &= ~(MOVE_RESULT_NOT_VERY_EFFECTIVE | MOVE_RESULT_SUPER_EFFECTIVE);
    } else if (modifier == UQ_4_12(1.0)) {
        gMoveResultFlags &= ~(MOVE_RESULT_NOT_VERY_EFFECTIVE | MOVE_RESULT_SUPER_EFFECTIVE | MOVE_RESULT_DOESNT_AFFECT_FOE);
    } else if (modifier > UQ_4_12(1.0)) {
        gMoveResultFlags |= MOVE_RESULT_SUPER_EFFECTIVE;
        gMoveResultFlags &= ~(MOVE_RESULT_NOT_VERY_EFFECTIVE | MOVE_RESULT_DOESNT_AFFECT_FOE);
    } else  // if (modifier < UQ_4_12(1.0))
    {
        gMoveResultFlags |= MOVE_RESULT_NOT_VERY_EFFECTIVE;
        gMoveResultFlags &= ~(MOVE_RESULT_SUPER_EFFECTIVE | MOVE_RESULT_DOESNT_AFFECT_FOE);
    }
}

static u16 CalcTypeEffectivenessMultiplierInternal(MoveEnum move, Type moveType, u8 battlerAtk, u8 battlerDef, bool32 recordAbilities, u16 modifier) {
    u32 illusionSpecies;
    u16 modifier1, modifier2, modifier3;
    u8 currentAttackBattler = gBattlerAttacker;
    u16 immunityAbility = 0;
    gBattlerAttacker = battlerAtk;
    modifier1 = modifier2 = modifier3 = UQ_4_12(1.0);
    MulByTypeEffectiveness(&modifier1, move, moveType, battlerDef, gBattleMons[battlerDef].type1, battlerAtk, recordAbilities);
    if (gBattleMons[battlerDef].type2 != gBattleMons[battlerDef].type1)
        MulByTypeEffectiveness(&modifier2, move, moveType, battlerDef, gBattleMons[battlerDef].type2, battlerAtk, recordAbilities);
    if (gBattleMons[battlerDef].type3 != TYPE_MYSTERY && gBattleMons[battlerDef].type3 != gBattleMons[battlerDef].type2 &&
        gBattleMons[battlerDef].type3 != gBattleMons[battlerDef].type1)
        MulByTypeEffectiveness(&modifier3, move, moveType, battlerDef, gBattleMons[battlerDef].type3, battlerAtk, recordAbilities);

    MulModifier(&modifier, modifier1);
    MulModifier(&modifier, modifier2);
    MulModifier(&modifier, modifier3);

    // Super-effective damage is reduced from 2x to 1.5x, and 4x to 2x
    if (isHellMode() && HELL_MODE_TYPE_EFFECTIVENESS_CHANGE) {
        switch (modifier) {
            case UQ_4_12(2.0):
                modifier = UQ_4_12(1.5);
                break;
            case UQ_4_12(4.0):
                modifier = UQ_4_12(2.5);
                break;
        }
    }

    if (recordAbilities && (illusionSpecies = GetIllusionMonSpecies(battlerDef)))
        TryNoticeIllusionInTypeEffectiveness(move, moveType, battlerAtk, battlerDef, modifier, illusionSpecies);

    if (modifier && moveType == TYPE_GROUND && !IsBattlerGroundedIgnoreType(battlerDef)) {
        modifier = 0;
        immunityAbility = CheckLevitatingEffects(battlerDef);
        if (immunityAbility == TRUE) immunityAbility = ABILITY_NONE;
    }

    // Thousand Arrows ignores type modifiers for flying mons
    if (!IsBattlerGrounded(battlerDef) && gBattleMoves[move].flags & FLAG_DMG_UNGROUNDED_IGNORE_TYPE_IF_FLYING && moveType == TYPE_GROUND &&
        modifier == UQ_4_12(0)) {
        modifier = UQ_4_12(1.0);
    }

    for (int i = 0; i < gBattlersCount; i++) {
        int battler = (battlerDef + i) % gBattlersCount;
        FILTER(battler == battlerDef || battler == battlerAtk || IsBattlerAlive(battler))
        ON_ABILITY(battler,
                   TRUE,
                   gAbilities[ability].onAfterTypeEffectiveness &&
                       IsTargettedApplyOnFlagAppropriate(battlerAtk, battler, battlerAtk, battlerDef, gAbilities[ability].onAfterTypeEffectivenessFor),
                   int wasImmune = modifier == 0;
                   gAbilities[ability].onAfterTypeEffectiveness(battlerAtk, ability, battlerDef, move, moveType, &modifier, modifier1, modifier2, modifier3);
                   if (!wasImmune && !modifier) immunityAbility = ability)
    }

    if (recordAbilities && immunityAbility && !modifier) {
        SetActiveAbilityPopupOverride(immunityAbility);
        gBattleScripting.abilityPopupOverwrite = immunityAbility;
        gMoveResultFlags |= (MOVE_RESULT_MISSED | MOVE_RESULT_DOESNT_AFFECT_FOE);
        gLastLandedMoves[battlerDef] = 0;
        gBattleCommunication[MISS_TYPE] = B_MSG_AVOIDED_DMG;
    }

    gBattlerAttacker = currentAttackBattler;

    return modifier;
}

static inline bool8 IsValidType(Type type) {
    return (unsigned)type < (unsigned)NUMBER_OF_MON_TYPES;
}

u16 CalcTypeEffectivenessMultiplier(MoveEnum move, Type moveType, u8 battlerAtk, u8 battlerDef, bool32 recordAbilities) {
    u16 modifier = UQ_4_12(1.0);

    if (move != MOVE_STRUGGLE && IsValidType(moveType)) {
        modifier = CalcTypeEffectivenessMultiplierInternal(move, moveType, battlerAtk, battlerDef, recordAbilities, modifier);
    }

    if (modifier != UQ_4_12(0.0) && GetBattleMoveSplit(move) == SPLIT_STATUS) modifier = UQ_4_12(1.0);

    if (recordAbilities) UpdateMoveResultFlags(modifier);
    return modifier;
}

u16 CalcPartyMonTypeEffectivenessMultiplier(MoveEnum move, SpeciesEnum speciesDef, u16 abilityDef, u8 battlerDef) {
    u16 modifier = UQ_4_12(1.0);
    u8 moveType = gBattleMoves[move].type;

    if (move != MOVE_STRUGGLE && IsValidType(moveType)) {
        MulByTypeEffectiveness(&modifier, move, moveType, 0, gBaseStats[speciesDef].type1, 0, FALSE);
        if (gBaseStats[speciesDef].type2 != gBaseStats[speciesDef].type1)
            MulByTypeEffectiveness(&modifier, move, moveType, 0, gBaseStats[speciesDef].type2, 0, FALSE);

        if (moveType == TYPE_GROUND) {
            ON_ABILITY(battlerDef, TRUE, gAbilities[ability].levitate, modifier = UQ_4_12(0); break)
        }

        if (moveType == TYPE_ROCK && (BATTLER_HAS_ABILITY(battlerDef, ABILITY_MOUNTAINEER))) modifier = UQ_4_12(0.0);
        if ((moveType == TYPE_DARK || moveType == TYPE_GHOST || moveType == TYPE_BUG) && (BATTLER_HAS_ABILITY(battlerDef, ABILITY_GIFTED_MIND)))
            modifier = UQ_4_12(0.0);
        if (abilityDef == ABILITY_WONDER_GUARD && modifier <= UQ_4_12(1.0) && gBattleMoves[move].power) modifier = UQ_4_12(0.0);
    }

    UpdateMoveResultFlags(modifier);
    return modifier;
}

u16 GetTypeModifier(int atkType, int defType, int battlerAtk, int battlerDef) {
    int inverted = IsInverseRoomActive();
    int miracleEyeAtk = battlerAtk < MAX_BATTLERS_COUNT ? gStatuses3[battlerAtk] & STATUS3_MIRACLE_EYED : FALSE;
    int miracleEyeDef = gStatuses3[battlerDef] & STATUS3_MIRACLE_EYED;
    int ret;
    if (miracleEyeAtk) inverted = !inverted;
    if (miracleEyeDef) inverted = !inverted;
    if (B_FLAG_INVERSE_BATTLE != 0 && FlagGet(B_FLAG_INVERSE_BATTLE)) inverted = !inverted;

    if (inverted)
        ret = sInverseTypeEffectivenessTable[atkType][defType];
    else
        ret = sTypeEffectivenessTable[atkType][defType];

    if ((miracleEyeDef || miracleEyeAtk) && atkType == TYPE_DARK && defType == TYPE_PSYCHIC) ret = 0;

    return ret;
}

s32 GetStealthHazardDamage(u8 hazardType, u8 battlerId) {
    u8 type1 = gBattleMons[battlerId].type1;
    u8 type2 = gBattleMons[battlerId].type2;
    u8 type3 = gBattleMons[battlerId].type3;
    u32 maxHp = gBattleMons[battlerId].maxHP;
    s32 dmg = 0;
    u16 modifier = UQ_4_12(1.0);

    MulModifier(&modifier, GetTypeModifier(hazardType, type1, MAX_BATTLERS_COUNT, battlerId));
    if (type2 != type1) MulModifier(&modifier, GetTypeModifier(hazardType, type2, MAX_BATTLERS_COUNT, battlerId));
    if (type3 != TYPE_MYSTERY && type3 != type1 && type3 != type2) MulModifier(&modifier, GetTypeModifier(hazardType, type3, MAX_BATTLERS_COUNT, battlerId));

    switch (modifier) {
        case UQ_4_12(0.0):
            dmg = 0;
            break;
        case UQ_4_12(0.25):
            dmg = maxHp / 32;
            if (dmg == 0) dmg = 1;
            break;
        case UQ_4_12(0.5):
            dmg = maxHp / 16;
            if (dmg == 0) dmg = 1;
            break;
        case UQ_4_12(1.0):
            dmg = maxHp / 8;
            if (dmg == 0) dmg = 1;
            break;
        case UQ_4_12(2.0):
            dmg = maxHp / 4;
            if (dmg == 0) dmg = 1;
            break;
        case UQ_4_12(4.0):
            dmg = maxHp / 2;
            if (dmg == 0) dmg = 1;
            break;
    }

    return dmg;
}

bool32 IsPartnerMonFromSameTrainer(u8 battlerId) {
    if (GetBattlerSide(battlerId) == B_SIDE_OPPONENT && gBattleTypeFlags & BATTLE_TYPE_TWO_OPPONENTS)
        return FALSE;
    else if (GetBattlerSide(battlerId) == B_SIDE_PLAYER && gBattleTypeFlags & BATTLE_TYPE_INGAME_PARTNER)
        return FALSE;
    else if (gBattleTypeFlags & BATTLE_TYPE_MULTI)
        return FALSE;
    else
        return TRUE;
}

SpeciesEnum GetMegaEvolutionSpecies(SpeciesEnum preEvoSpecies, u16 heldItemId) {
    u32 i;

    for (i = 0; gFormChangeTable[preEvoSpecies][i].method; i++) {
        if (gFormChangeTable[preEvoSpecies][i].method == EVO_MEGA_EVOLUTION && gFormChangeTable[preEvoSpecies][i].param == heldItemId)
            return gFormChangeTable[preEvoSpecies][i].targetSpecies;
    }
    return SPECIES_NONE;
}

SpeciesEnum GetPrimalReversionSpecies(SpeciesEnum preEvoSpecies, u16 heldItemId) {
    u32 i;

    for (i = 0; gFormChangeTable[preEvoSpecies][i].method; i++) {
        if (gFormChangeTable[preEvoSpecies][i].method == EVO_PRIMAL_REVERSION && gFormChangeTable[preEvoSpecies][i].param == heldItemId)
            return gFormChangeTable[preEvoSpecies][i].targetSpecies;
    }
    return SPECIES_NONE;
}

SpeciesEnum GetWishMegaEvolutionSpecies(SpeciesEnum preEvoSpecies, MoveEnum moveId1, MoveEnum moveId2, MoveEnum moveId3, MoveEnum moveId4) {
    u32 i, par;

    for (i = 0; gFormChangeTable[preEvoSpecies][i].method; i++) {
        if (gFormChangeTable[preEvoSpecies][i].method == EVO_MOVE_MEGA_EVOLUTION) {
            par = gFormChangeTable[preEvoSpecies][i].param;
            if (par == moveId1 || par == moveId2 || par == moveId3 || par == moveId4) return gFormChangeTable[preEvoSpecies][i].targetSpecies;
        }
    }
    return SPECIES_NONE;
}

bool32 CanMegaEvolve(u8 battlerId) {
    u32 itemId, species;
    struct Pokemon* mon;
    u8 battlerPosition = GetBattlerPosition(battlerId);
    u8 partnerPosition = GetBattlerPosition(BATTLE_PARTNER(battlerId));
    struct MegaEvolutionData* mega = &(((struct ChooseMoveStruct*)(&gBattleResources->bufferA[gActiveBattler][4]))->mega);

    // Check if Player has a Mega Ring and the appropriate flag is set
    if ((GetBattlerPosition(battlerId) == B_POSITION_PLAYER_LEFT ||
         (!(gBattleTypeFlags & BATTLE_TYPE_MULTI) && GetBattlerPosition(battlerId) == B_POSITION_PLAYER_RIGHT)) &&
        (!CheckBagHasItem(ITEM_MEGA_BRACELET, 1) || !FlagGet(FLAG_SYS_RECEIVED_KEYSTONE))) {
        if (GetBattlerSide(battlerId) == B_SIDE_PLAYER) return FALSE;
    }

    // Gets mon data.
    if (GetBattlerSide(battlerId) == B_SIDE_OPPONENT)
        mon = &gEnemyParty[gBattlerPartyIndexes[battlerId]];
    else
        mon = &gPlayerParty[gBattlerPartyIndexes[battlerId]];

    species = GetMonData(mon, MON_DATA_SPECIES);
    itemId = GetMonData(mon, MON_DATA_HELD_ITEM);

    // Check if trainer already mega evolved a pokemon.
    if (GetBattlerSide(battlerId) == B_SIDE_PLAYER) {
        // There can be a lot of primal mons per battle, it's only checked with the player
        if (mega->alreadyEvolved[battlerPosition] && ItemId_GetHoldEffect(itemId) != HOLD_EFFECT_PRIMAL_ORB) return FALSE;

        if (gBattleTypeFlags & BATTLE_TYPE_DOUBLE) {
            if (IsPartnerMonFromSameTrainer(battlerId) &&
                ItemId_GetHoldEffect(itemId) != HOLD_EFFECT_PRIMAL_ORB  // There can be a lot of primal mons per battle
                && (mega->alreadyEvolved[partnerPosition] || (mega->toEvolve & 1 << BATTLE_PARTNER(battlerId))))
                return FALSE;
        }
    }

    // Check if there is an entry in the evolution table for regular Mega Evolution.
    if (GetMegaEvolutionSpecies(species, itemId) != SPECIES_NONE) {
        if (isMagicRoomActive()) return FALSE;

        gBattleStruct->mega.isWishMegaEvo = FALSE;
        gBattleStruct->mega.isPrimalReversion = FALSE;
        return TRUE;
    }

    // Check if there is an entry in the evolution table for regular Primal Reversion.
    if (GetPrimalReversionSpecies(species, itemId) != SPECIES_NONE) {
        gBattleStruct->mega.isWishMegaEvo = FALSE;
        gBattleStruct->mega.isPrimalReversion = TRUE;
        return TRUE;
    }

    // Check if there is an entry in the evolution table for Wish Mega Evolution.
    if (GetWishMegaEvolutionSpecies(
            species, GetMonData(mon, MON_DATA_MOVE1), GetMonData(mon, MON_DATA_MOVE2), GetMonData(mon, MON_DATA_MOVE3), GetMonData(mon, MON_DATA_MOVE4))) {
        gBattleStruct->mega.isWishMegaEvo = TRUE;
        return TRUE;
    }

    // No checks passed, the mon CAN'T mega evolve.
    return FALSE;
}

void UndoMegaEvolution(u32 monId) {
    SpeciesEnum species = GetMonData(&gPlayerParty[monId], MON_DATA_SPECIES);
    u16 baseSpecies = gBattleStruct->mega.playerBaseSpecies[monId];
    bool8 multibattle = VarGet(VAR_0x8004) == SPECIAL_BATTLE_MULTI;

    if (gSaveBlock2Ptr->permanentMegaMode && species != SPECIES_ZYGARDE_COMPLETE) return;

    if (baseSpecies != SPECIES_NONE && species != baseSpecies) SetMonData(&gPlayerParty[monId], MON_DATA_SPECIES, &baseSpecies);

    if (gBattleStruct->mega.evolvedPartyIds[B_SIDE_PLAYER] & 1 << monId) {
        gBattleStruct->mega.evolvedPartyIds[B_SIDE_PLAYER] &= ~(1 << monId);
        if (multibattle && gBattleStruct->mega.playerEvolvedSpecies == SPECIES_NONE)  // This fixes a problem with multis and mega evolutions
            SetMonData(&gPlayerParty[monId], MON_DATA_SPECIES, &baseSpecies);
        else
            SetMonData(&gPlayerParty[monId], MON_DATA_SPECIES, &gBattleStruct->mega.playerEvolvedSpecies);

        CalculateMonStats(&gPlayerParty[monId]);
    } else if (gBattleStruct->mega.primalRevertedPartyIds[B_SIDE_PLAYER] & 1 << monId) {
        gBattleStruct->mega.primalRevertedPartyIds[B_SIDE_PLAYER] &= ~(1 << monId);
        SetMonData(&gPlayerParty[monId], MON_DATA_SPECIES, &baseSpecies);
        CalculateMonStats(&gPlayerParty[monId]);
    }
    // While not exactly a mega evolution, Zygarde follows the same rules.
    else if (GetMonData(&gPlayerParty[monId], MON_DATA_SPECIES, NULL) == SPECIES_ZYGARDE_COMPLETE) {
        SetMonData(&gPlayerParty[monId], MON_DATA_SPECIES, &gBattleStruct->changedSpecies[monId]);
        gBattleStruct->changedSpecies[monId] = 0;
        CalculateMonStats(&gPlayerParty[monId]);
    }
}

#include "generated/data/pokemon/undo_form_change.h"

void UndoFormChange(u32 monId, u32 side, bool32 isSwitchingOut)
// || gBattleMons[battlerDef].status2 & STATUS2_TRANSFORMED check for transformed mon before reverting
{
    u32 i, currSpecies;
    struct Pokemon* party = (side == B_SIDE_PLAYER) ? gPlayerParty : gEnemyParty;

    currSpecies = GetMonData(&party[monId], MON_DATA_SPECIES, NULL);
    for (i = 0; i < ARRAY_COUNT(gUndoFormChangeTable); i++) {
        if (currSpecies == gUndoFormChangeTable[i][0] && (!isSwitchingOut || gUndoFormChangeTable[i][2] == TRUE)) {
            SetMonData(&party[monId], MON_DATA_SPECIES, &gUndoFormChangeTable[i][1]);
            CalculateMonStats(&party[monId]);
            break;
        }
    }
}

bool32 DoBattlersShareType(u32 battler1, u32 battler2) {
    s32 i;
    u8 types1[3] = {gBattleMons[battler1].type1, gBattleMons[battler1].type2, gBattleMons[battler1].type3};
    u8 types2[3] = {gBattleMons[battler2].type1, gBattleMons[battler2].type2, gBattleMons[battler2].type3};

    if (types1[2] == TYPE_MYSTERY) types1[2] = types1[0];
    if (types2[2] == TYPE_MYSTERY) types2[2] = types2[0];

    for (i = 0; i < 3; i++) {
        if (types1[i] == types2[0] || types1[i] == types2[1] || types1[i] == types2[2]) return TRUE;
    }

    return FALSE;
}

bool32 CanBattlerGetOrLoseItem(u8 battlerId, u16 itemId) {
    SpeciesEnum species = gBattleMons[battlerId].species;
    u16 holdEffect = ItemId_GetHoldEffect(itemId);

    // Mail can be stolen now
    if (itemId == ITEM_ENIGMA_BERRY)
        return FALSE;
    else if (holdEffect == HOLD_EFFECT_PRIMAL_ORB)
        return FALSE;
    else if (holdEffect == HOLD_EFFECT_MEGA_STONE)
        return FALSE;
    else if (GET_BASE_SPECIES_ID(species) == SPECIES_GENESECT && holdEffect == HOLD_EFFECT_DRIVE)
        return FALSE;
    else if (GET_BASE_SPECIES_ID(species) == SPECIES_SILVALLY && holdEffect == HOLD_EFFECT_MEMORY)
        return FALSE;
    else if (GET_BASE_SPECIES_ID(species) == SPECIES_ARCEUS && holdEffect == HOLD_EFFECT_PLATE)
        return FALSE;
#ifdef HOLD_EFFECT_Z_CRYSTAL
    else if (holdEffect == HOLD_EFFECT_Z_CRYSTAL)
        return FALSE;
#endif
    else
        return TRUE;
}

u32 GetIllusionMonSpecies(u32 battlerId) {
    struct Pokemon* illusionMon = GetIllusionMonPtr(battlerId);
    if (illusionMon != NULL) return GetMonData(illusionMon, MON_DATA_SPECIES);
    return SPECIES_NONE;
}

struct Pokemon* GetIllusionMonPtr(u32 battlerId) {
    if (gBattleStruct->illusion[battlerId].broken) return NULL;
    if (!gBattleStruct->illusion[battlerId].set) {
        if (GetBattlerSide(battlerId) == B_SIDE_PLAYER)
            SetIllusionMon(&gPlayerParty[gBattlerPartyIndexes[battlerId]], battlerId);
        else
            SetIllusionMon(&gEnemyParty[gBattlerPartyIndexes[battlerId]], battlerId);
    }
    if (!gBattleStruct->illusion[battlerId].on) return NULL;

    return gBattleStruct->illusion[battlerId].mon;
}

void ClearIllusionMon(u32 battlerId){ZERO(gBattleStruct -> illusion[battlerId])}

bool32 SetIllusionMon(struct Pokemon* mon, u32 battlerId) {
    struct Pokemon *party, *partnerMon;
    s32 i, id;
    SpeciesEnum species = GetMonData(mon, MON_DATA_SPECIES, NULL);
    u32 personality = GetMonData(mon, MON_DATA_SPECIES, NULL);
    AbilityEnum ability = RandomizeAbility(GetMonAbility(mon), species, personality);
    bool8 isEnemyMon = GetBattlerSide(battlerId) == B_SIDE_OPPONENT;

    gBattleStruct->illusion[battlerId].set = 1;
    if (ability != ABILITY_ILLUSION && !MonHasInnate(mon, ABILITY_ILLUSION, isEnemyMon)) return FALSE;

    if (GetBattlerSide(battlerId) == B_SIDE_PLAYER)
        party = gPlayerParty;
    else
        party = gEnemyParty;

    if (IsBattlerAlive(BATTLE_PARTNER(battlerId)))
        partnerMon = &party[gBattlerPartyIndexes[BATTLE_PARTNER(battlerId)]];
    else
        partnerMon = mon;

    // Find last alive non-egg pokemon.
    for (i = PARTY_SIZE - 1; i >= 0; i--) {
        id = i;
        if (GetMonData(&party[id], MON_DATA_SANITY_HAS_SPECIES) && GetMonData(&party[id], MON_DATA_HP) && !GetMonData(&party[id], MON_DATA_IS_EGG) &&
            &party[id] != mon && &party[id] != partnerMon) {
            gBattleStruct->illusion[battlerId].on = 1;
            gBattleStruct->illusion[battlerId].broken = 0;
            gBattleStruct->illusion[battlerId].partyId = id;
            gBattleStruct->illusion[battlerId].mon = &party[id];
            return TRUE;
        }
    }

    return FALSE;
}

bool8 ShouldGetStatBadgeBoost(u16 badgeFlag, u8 battlerId) {
    if (B_BADGE_BOOST != GEN_3)
        return FALSE;
    else if (gBattleTypeFlags & (BATTLE_TYPE_LINK | BATTLE_TYPE_EREADER_TRAINER | BATTLE_TYPE_RECORDED_LINK | BATTLE_TYPE_FRONTIER))
        return FALSE;
    else if (GetBattlerSide(battlerId) != B_SIDE_PLAYER)
        return FALSE;
    else if (gBattleTypeFlags & BATTLE_TYPE_TRAINER && gTrainerBattleOpponent_A == TRAINER_SECRET_BASE)
        return FALSE;
    else if (FlagGet(badgeFlag))
        return TRUE;
    else
        return FALSE;
}

u8 GetBattleMoveSplit(MoveEnum moveId) {
    if (gSwapDamageCategory)  // Photon Geyser, Shell Side Arm, Light That Burns the Sky
        return gBattleMoves[moveId].split == SPLIT_PHYSICAL ? SPLIT_SPECIAL : SPLIT_PHYSICAL;
    else if (IS_MOVE_STATUS(moveId) || B_PHYSICAL_SPECIAL_SPLIT >= GEN_4)
        return gBattleMoves[moveId].split;
    else if (gBattleMoves[moveId].type < TYPE_MYSTERY)
        return SPLIT_PHYSICAL;
    else
        return SPLIT_SPECIAL;
}

bool32 TryRemoveScreens(u8 battler) {
    bool32 removed = FALSE;
    u8 battlerSide = GetBattlerSide(battler);
    u8 enemySide = GetOppositeSide(battler);

    // try to remove from battler's side
    if (gSideStatuses[battlerSide] & (SIDE_STATUS_REFLECT | SIDE_STATUS_LIGHTSCREEN | SIDE_STATUS_AURORA_VEIL | SIDE_STATUS_SMOKESCREEN)) {
        gSideStatuses[battlerSide] &= ~(SIDE_STATUS_REFLECT | SIDE_STATUS_LIGHTSCREEN | SIDE_STATUS_AURORA_VEIL | SIDE_STATUS_SMOKESCREEN);
        gSideTimers[battlerSide].reflectTimer = 0;
        gSideTimers[battlerSide].lightscreenTimer = 0;
        gSideTimers[battlerSide].auroraVeilTimer = 0;
        gSideTimers[battlerSide].smokescreenTimer = 0;
        removed = TRUE;
    }

    // try to remove from battler opponent's side
    if (gSideStatuses[enemySide] & (SIDE_STATUS_REFLECT | SIDE_STATUS_LIGHTSCREEN | SIDE_STATUS_AURORA_VEIL | SIDE_STATUS_SMOKESCREEN)) {
        gSideStatuses[enemySide] &= ~(SIDE_STATUS_REFLECT | SIDE_STATUS_LIGHTSCREEN | SIDE_STATUS_AURORA_VEIL | SIDE_STATUS_SMOKESCREEN);
        gSideTimers[enemySide].reflectTimer = 0;
        gSideTimers[enemySide].lightscreenTimer = 0;
        gSideTimers[enemySide].auroraVeilTimer = 0;
        gSideTimers[enemySide].smokescreenTimer = 0;
        removed = TRUE;
    }

    return removed;
}

AbilityEnum IsUnnerveAbilityOnOpposingSide(u8 battlerId) {
    int opponent = BATTLE_OPPOSITE(battlerId);
    if (IsBattlerAlive(opponent)) {
        RETURN_ABILITY_IF_FLAG(BATTLE_OPPOSITE(battlerId), FALSE, unnerve)
    }
    opponent = BATTLE_PARTNER(opponent);
    if (IsBattlerAlive(opponent)) {
        RETURN_ABILITY_IF_FLAG(BATTLE_OPPOSITE(battlerId), FALSE, unnerve)
    }
    return FALSE;
}

bool32 TestMoveFlags(MoveEnum move, u32 flag) {
    if (gBattleMoves[move].flags & flag) return TRUE;
    return FALSE;
}

struct Pokemon* GetBattlerPartyData(u8 battlerId) {
    struct Pokemon* mon;
    if (GetBattlerSide(battlerId) == B_SIDE_PLAYER)
        mon = &gPlayerParty[gBattlerPartyIndexes[battlerId]];
    else
        mon = &gEnemyParty[gBattlerPartyIndexes[battlerId]];
    return mon;
}

// Make sure the input bank is any bank on the specific mon's side
bool32 CanFling(u8 battlerId) {
    u16 item = gBattleMons[battlerId].item;

    if (item == ITEM_NONE || IsItemNegated(battlerId) || !CanBattlerGetOrLoseItem(battlerId, item)) return FALSE;

    return TRUE;
}

// ability checks
bool32 IsRolePlayBannedAbilityAtk(AbilityEnum ability) {
    if (IsPersistentOrUnsuppressableAbility(ability)) return TRUE;
    return FALSE;
}

bool32 IsRolePlayBannedAbility(AbilityEnum ability) {
    u32 i;
    if (!ability) return TRUE;
    if (IsPersistentOrUnsuppressableAbility(ability)) return TRUE;
    for (i = 0; i < ARRAY_COUNT(sRolePlayBannedAbilities); i++) {
        if (ability == sRolePlayBannedAbilities[i]) return TRUE;
    }
    return FALSE;
}

bool32 IsWorrySeedBannedAbility(AbilityEnum ability) {
    if (IsPersistentOrUnsuppressableAbility(ability)) return TRUE;
    return FALSE;
}

bool32 IsGastroAcidBannedAbility(AbilityEnum ability) {
    if (IsPersistentOrUnsuppressableAbility(ability)) return TRUE;
    return FALSE;
}

bool32 IsEntrainmentBannedAbilityAttacker(AbilityEnum ability) {
    u32 i;
    if (IsPersistentOrUnsuppressableAbility(ability)) return TRUE;
    for (i = 0; i < ARRAY_COUNT(sSkillSwapBannedAbilities); i++) {
        if (ability == sSkillSwapBannedAbilities[i]) return TRUE;
    }
    return FALSE;
}

bool32 IsEntrainmentTargetOrSimpleBeamBannedAbility(AbilityEnum ability) {
    u32 i;
    if (IsPersistentOrUnsuppressableAbility(ability)) return TRUE;
    for (i = 0; i < ARRAY_COUNT(sEntrainmentTargetSimpleBeamBannedAbilities); i++) {
        if (ability == sEntrainmentTargetSimpleBeamBannedAbilities[i]) return TRUE;
    }
    return FALSE;
}

// Sort an array of battlers by speed
// Useful for effects like pickpocket, eject button, red card, dancer
void SortBattlersBySpeed(u8* battlers, bool8 slowToFast) {
    int i, count = SortBattlersExcept(battlers, TRUE, 0);
    if (slowToFast) {
        int temp;
        for (i = 0; i < count / 2; i++) {
            SWAP(battlers[i], battlers[count - i - 1], temp)
        }
    }
}

void TryRestoreStolenItems(void) {
    u32 i;
    u16 stolenItem = ITEM_NONE;

    if (B_RESTORE_ALL_ITEMS) {
        for (i = 0; i < PARTY_SIZE; i++) {
            if (GetMonData(&gPlayerParty[i], MON_DATA_HELD_ITEM, NULL) != gBattleStruct->itemStolen[i].originalItem) {
                stolenItem = gBattleStruct->itemStolen[i].originalItem;
                SetMonData(&gPlayerParty[i], MON_DATA_HELD_ITEM, &stolenItem);
            }
        }
    } else {
        for (i = 0; i < PARTY_SIZE; i++) {
            if (gBattleStruct->itemStolen[i].stolen) {
                stolenItem = gBattleStruct->itemStolen[i].originalItem;
                if (stolenItem != ITEM_NONE && ItemId_GetPocket(stolenItem) != POCKET_BERRIES)
                    SetMonData(&gPlayerParty[i], MON_DATA_HELD_ITEM, &stolenItem);  // Restore stolen non-berry items
            }
        }
    }
}

bool32 CanStealItem(u8 battlerStealing, u8 battlerItem, u16 item) {
    if (!item) return FALSE;
    if (gBattleMons[battlerStealing].item) return FALSE;

    if (!CanBattlerGetOrLoseItem(battlerItem, item)          // Battler with item cannot have it stolen
        || !CanBattlerGetOrLoseItem(battlerStealing, item))  // Stealer cannot take the item
        return FALSE;

    return TRUE;
}

void TrySaveExchangedItem(u8 battlerId, u16 stolenItem) {
// Because BtlController_EmitSetMonData does SetMonData, we need to save the stolen item only if it matches the battler's original
// So, if the player steals an item during battle and has it stolen from it, it will not end the battle with it (naturally)
#if B_TRAINERS_KNOCK_OFF_ITEMS == TRUE
    // If regular trainer battle and mon's original item matches what is being stolen, save it to be restored at end of battle
    if (gBattleTypeFlags & BATTLE_TYPE_TRAINER && !(gBattleTypeFlags & BATTLE_TYPE_FRONTIER) && GetBattlerSide(battlerId) == B_SIDE_PLAYER &&
        stolenItem == gBattleStruct->itemStolen[gBattlerPartyIndexes[battlerId]].originalItem)
        gBattleStruct->itemStolen[gBattlerPartyIndexes[battlerId]].stolen = TRUE;
#endif
}

bool32 IsBattlerAffectedByHazards(u8 battlerId, bool32 stealthRock, int spikes) {
    if (BattlerHasHoldEffect(battlerId, HOLD_EFFECT_HEAVY_DUTY_BOOTS, TRUE)) return FALSE;
    if (BattlerHasAbility(battlerId, ABILITY_SHIELD_DUST, FALSE)) return FALSE;
    if (stealthRock) ON_ABILITY(battlerId, FALSE, gAbilities[ability].stealthRockImmune, return FALSE)
    if ((stealthRock || spikes) && IS_BATTLER_OF_TYPE(battlerId, TYPE_GROUND))
        ON_ABILITY(battlerId, FALSE, gAbilities[ability].tectonizeImmunities, return FALSE)
    return TRUE;
}

bool32 TestSheerForceFlag(u8 battler, MoveEnum move) {
    if (BattlerHasAbility(battler, ABILITY_SHEER_FORCE, FALSE) && gBattleMoves[move].flags & FLAG_SHEER_FORCE_BOOST)
        return TRUE;
    else
        return FALSE;
}

int StatLowerableOrMirrorArmor(int battler, int stat) {
    if (CanLowerStat(battler, stat)) return TRUE;

    return HasMirrorArmor(battler);
}

// This function is the body of "jumpifstat", but can be used dynamically in a function
bool32 CompareStat(u8 battlerId, u8 statId, u8 cmpTo, u8 cmpKind) {
    bool8 ret = FALSE;
    u8 statValue = gBattleMons[battlerId].statStages[statId];

    // Because this command is used as a way of checking if a stat can be lowered/raised,
    // we need to do some modification at run-time.
    if (BattlerHasAbility(battlerId, ABILITY_CONTRARY, TRUE)) {
        if (cmpKind == CMP_GREATER_THAN)
            cmpKind = CMP_LESS_THAN;
        else if (cmpKind == CMP_LESS_THAN)
            cmpKind = CMP_GREATER_THAN;

        if (cmpTo == MIN_STAT_STAGE)
            cmpTo = MAX_STAT_STAGE;
        else if (cmpTo == MAX_STAT_STAGE)
            cmpTo = MIN_STAT_STAGE;
    }

    switch (cmpKind) {
        case CMP_EQUAL:
            if (statValue == cmpTo) ret = TRUE;
            break;
        case CMP_NOT_EQUAL:
            if (statValue != cmpTo) ret = TRUE;
            break;
        case CMP_GREATER_THAN:
            if (statValue > cmpTo) ret = TRUE;
            break;
        case CMP_LESS_THAN:
            if (statValue < cmpTo) ret = TRUE;
            break;
        case CMP_COMMON_BITS:
            if (statValue & cmpTo) ret = TRUE;
            break;
        case CMP_NO_COMMON_BITS:
            if (!(statValue & cmpTo)) ret = TRUE;
            break;
    }

    return ret;
}

void BufferStatChange(u8 battlerId, u8 statId, u8 stringId) {
    bool8 hasContrary = FALSE;

    if (BattlerHasAbility(battlerId, ABILITY_CONTRARY, TRUE)) hasContrary = TRUE;

    PREPARE_STAT_BUFFER(gBattleTextBuff1, statId);
    if (stringId == STRINGID_STATFELL) {
        if (hasContrary)
            PREPARE_STRING_BUFFER(gBattleTextBuff2, STRINGID_STATROSE)
        else
            PREPARE_STRING_BUFFER(gBattleTextBuff2, STRINGID_STATFELL)
    } else if (stringId == STRINGID_STATROSE) {
        if (hasContrary)
            PREPARE_STRING_BUFFER(gBattleTextBuff2, STRINGID_STATFELL)
        else
            PREPARE_STRING_BUFFER(gBattleTextBuff2, STRINGID_STATROSE)
    } else {
        PREPARE_STRING_BUFFER(gBattleTextBuff2, stringId)
    }
}

bool32 TryRoomService(u8 battlerId) {
    if (IsTrickRoomActive() && CanLowerStat(battlerId, STAT_SPEED)) {
        BufferStatChange(battlerId, STAT_SPEED, STRINGID_STATFELL);
        gEffectBattler = gBattleScripting.battler = battlerId;
        SetActiveStatChanger(STAT_SPEED, -1);
        gBattleScripting.animArg1 = 0xE + STAT_SPEED;
        gBattleScripting.animArg2 = 0;
        gLastUsedItem = gBattleMons[battlerId].item;
        return TRUE;
    } else {
        return FALSE;
    }
}

bool32 BlocksPrankster(MoveEnum move, u8 battlerPrankster, u8 battlerDef, bool32 checkTarget) {
    if (gProcessingExtraAttacks) {
        if (!gQueuedExtraAttackData[0].prankster) return FALSE;
    } else {
        if (!IS_MOVE_STATUS(move)) return FALSE;
        if (!BattlerHasAbility(battlerPrankster, ABILITY_PRANKSTER, FALSE)) return FALSE;
    }
    if (GetBattlerSide(battlerPrankster) == GetBattlerSide(battlerDef)) return FALSE;
    if (checkTarget && (gBattleMoves[move].target & (MOVE_TARGET_OPPONENTS_FIELD | MOVE_TARGET_DEPENDS))) return FALSE;
    if (!IS_BATTLER_OF_TYPE(battlerDef, TYPE_DARK)) return FALSE;
    if (gStatuses3[battlerDef] & STATUS3_SEMI_INVULNERABLE) return FALSE;

    return TRUE;
}

u16 GetUsedHeldItem(u8 battler) { return gBattleStruct->usedHeldItems[gBattlerPartyIndexes[battler]][GetBattlerSide(battler)]; }

WeatherFlag IsWeatherActive(WeatherFlag weather) {
    if (!(gBattleWeather & weather)) return FALSE;
    return WEATHER_HAS_EFFECT;
}

// A Hell trainer skill that only changes how the engine treats the trainer's Pokemon
bool32 HasTrainerSkill(u8 battler, BattleSkillEnum skill) {
    if (GetBattlerSide(battler) == B_SIDE_PLAYER) return FALSE;
    for (int i = 0; i < ARRAY_COUNT(gActiveSkills); i++)
        if (gActiveSkills[i] == skill) return TRUE;
    return FALSE;
}

bool32 IsBattlerWeatherAffected(u8 battlerId, WeatherFlag weatherFlags) {
    if (gBattleWeather & weatherFlags && WEATHER_HAS_EFFECT) {
        // given weather is active -> check if its sun, rain against utility umbrella ( since only 1 weather can be active at once)
        if (gBattleWeather & (WEATHER_SUN_ANY | WEATHER_RAIN_ANY) && BattlerHasHoldEffect(battlerId, HOLD_EFFECT_UTILITY_UMBRELLA, TRUE))
            return FALSE;  // utility umbrella blocks sun, rain effects

        return TRUE;
    }
    return FALSE;
}

bool32 DoesBattlerIgnoreAbilityorInnateChecks(u8 battler) { return SetMoldBreaker(battler, MOVE_NONE); }

bool8 HasAnyLoweredStat(u8 battler) {
    u8 i;
    for (i = STAT_ATK; i < NUM_BATTLE_STATS; i++) {
        if (CompareStat(battler, i, DEFAULT_STAT_STAGE, CMP_LESS_THAN)) return TRUE;
    }
    return FALSE;
}

s32 GetCurrentTerrain(void) {
    if (!TERRAIN_HAS_EFFECT) return 0;

    return gFieldStatuses & STATUS_FIELD_TERRAIN_ANY;
}

bool8 IsTrickRoomActive(void) {
    if ((IsAbilityOnField(ABILITY_CLUELESS) || IsAbilityOnField(ABILITY_ROOM_BREAKER)) || getMonotypeChampType() == TYPE_FLYING)
        return FALSE;
    else if ((gFieldStatuses & STATUS_FIELD_TRICK_ROOM) || (getMonotypeChampType() == TYPE_NORMAL && gBattleResults.battleTurnCounter % 2 == 1))
        return TRUE;
    else
        return FALSE;
}

bool8 IsInverseRoomActive(void) {
    if ((IsAbilityOnField(ABILITY_CLUELESS) || IsAbilityOnField(ABILITY_ROOM_BREAKER)))
        return FALSE;
    else if (gFieldStatuses & STATUS_FIELD_INVERSE_ROOM)
        return TRUE;
    else
        return FALSE;
}

bool8 IsGravityActive(void) {
    if (IsAbilityOnField(ABILITY_CLUELESS))
        return FALSE;
    else if (gFieldStatuses & STATUS_FIELD_GRAVITY)
        return TRUE;
    else
        return FALSE;
}

bool8 isMagicRoomActive(void) {
    if ((IsAbilityOnField(ABILITY_CLUELESS) || IsAbilityOnField(ABILITY_ROOM_BREAKER)))
        return FALSE;
    else if (gFieldStatuses & STATUS_FIELD_MAGIC_ROOM)
        return TRUE;
    else
        return FALSE;
}

bool8 isWonderRoomActive(void) {
    if ((IsAbilityOnField(ABILITY_CLUELESS) || IsAbilityOnField(ABILITY_ROOM_BREAKER)))
        return FALSE;
    else if ((gFieldStatuses & STATUS_FIELD_WONDER_ROOM) || (getMonotypeChampType() == TYPE_NORMAL && gBattleResults.battleTurnCounter % 2 == 0))
        return TRUE;
    else
        return FALSE;
}

bool8 CanUseExtraMove(u8 sBattlerAttacker, u8 sBattlerTarget) {
    if (sBattlerAttacker != sBattlerTarget && IsBattlerAlive(sBattlerAttacker) && IsBattlerAlive(sBattlerTarget) &&
        !gRoundStructs[sBattlerAttacker].attackCancelled)
        return TRUE;
    else
        return FALSE;
}

int GetHighestStatIdExcept(int battlerId, int includeStatStages, int exclude) {
    u8 i;
    u8 highestId = STAT_ATK;
    u32 highestStat = 0;

    for (i = STAT_ATK; i < NUM_STATS; i++) {
        u16 statVal = (&gBattleMons[battlerId].attack)[i - 1];
        if (i == exclude) continue;
        if (includeStatStages) {
            u8 statStage = gBattleMons[battlerId].statStages[i];
            if (!BenefitsFromStatBuffs(battlerId)) statStage = min(statStage, DEFAULT_STAT_STAGE);

            statVal = statVal * gStatStageRatios[statStage][0] / gStatStageRatios[statStage][1];
        }
        if (statVal > highestStat) {
            highestStat = statVal;
            highestId = i;
        }
    }
    return highestId;
}

u8 GetHighestStatId(u8 battlerId, u8 includeStatStages) { return GetHighestStatIdExcept(battlerId, includeStatStages, 0); }

u8 GetHighestAttackingStatId(u8 battlerId, u8 includeStatStages) {
    u8 i;
    u8 highestId = STAT_ATK;
    u32 highestStat = 0;

    for (i = STAT_ATK; i <= STAT_SPATK; i += STAT_SPATK - STAT_ATK) {
        u16 statVal = (&gBattleMons[battlerId].attack)[i - 1];
        if (includeStatStages) {
            u8 statStage = gBattleMons[battlerId].statStages[i];
            if (!BenefitsFromStatBuffs(battlerId)) statStage = min(statStage, DEFAULT_STAT_STAGE);

            statVal = statVal * gStatStageRatios[statStage][0] / gStatStageRatios[statStage][1];
        }
        if (statVal > highestStat) {
            highestStat = statVal;
            highestId = i;
        }
    }
    return highestId;
}

u8 GetHighestDefendingStatId(u8 battlerId, u8 includeStatStages) {
    u8 i;
    u8 highestId = STAT_DEF;
    u32 highestStat = 0;

    for (i = STAT_DEF; i <= STAT_SPDEF; i += STAT_SPDEF - STAT_DEF) {
        u16 statVal = (&gBattleMons[battlerId].attack)[i - 1];
        if (includeStatStages) {
            u8 statStage = gBattleMons[battlerId].statStages[i];
            if (!BenefitsFromStatBuffs(battlerId)) statStage = min(statStage, DEFAULT_STAT_STAGE);

            statVal = statVal * gStatStageRatios[statStage][0] / gStatStageRatios[statStage][1];
        }
        if (statVal > highestStat) {
            highestStat = statVal;
            highestId = i;
        }
    }
    return highestId;
}

u8 TranslateStatId(u8 statId, u8 battlerId) {
    if ((statId & STAT_HIGHEST_MASK) == STAT_HIGHEST_ATTACKING) return GetHighestAttackingStatId(battlerId, statId & STAT_USE_STAT_BOOSTS_IN_CALC);
    if ((statId & STAT_HIGHEST_MASK) == STAT_HIGHEST_DEFENDING) return GetHighestDefendingStatId(battlerId, statId & STAT_USE_STAT_BOOSTS_IN_CALC);
    if ((statId & STAT_HIGHEST_MASK) == STAT_HIGHEST_TOTAL) return GetHighestStatId(battlerId, statId & STAT_USE_STAT_BOOSTS_IN_CALC);
    return statId;
}

bool32 IsAlly(u32 battlerAtk, u32 battlerDef) { return (GetBattlerSide(battlerAtk) == GetBattlerSide(battlerDef)); }

AbilityEnum GetInnateInSlot(int level, SpeciesEnum species, u8 position, u32 personality, u8 isPlayer) {
    if (isPlayer && CanDisableInnates() && level < getInnateDisableLevel(position)) return ABILITY_NONE;

    return isPlayer ? RandomizeInnate(gBaseStats[species].innates[position], species, personality) : gBaseStats[species].innates[position];
}

void UpdateAbilityStateIndicesForNewSpecies(u8 battler, u16 newSpecies) {
    u32 personality = gBattleMons[battler].personality;
    bool8 isPlayer = GetBattlerSide(battler) == B_SIDE_PLAYER;
    int level = gBattleMons[battler].level;
    u16 newAbilities[] = {
        GetAbilityBySpecies(newSpecies, gBattleMons[battler].abilityNum),
        GetInnateInSlot(level, newSpecies, 0, personality, isPlayer),
        GetInnateInSlot(level, newSpecies, 1, personality, isPlayer),
        GetInnateInSlot(level, newSpecies, 2, personality, isPlayer),
    };
    if (isPlayer) newAbilities[0] = RandomizeAbility(newAbilities[0], newSpecies, personality);
    UpdateAbilityStateIndices(battler, newAbilities);
}

void UpdateAbilityStateIndicesForNewAbility(u8 battler, u16 newAbility) {
    SpeciesEnum species = gBattleMons[battler].species;
    u32 personality = gBattleMons[battler].personality;
    bool8 isPlayer = GetBattlerSide(battler) == B_SIDE_PLAYER;
    int level = gBattleMons[battler].level;
    u16 newAbilities[] = {
        newAbility,
        GetInnateInSlot(level, species, 0, personality, isPlayer),
        GetInnateInSlot(level, species, 1, personality, isPlayer),
        GetInnateInSlot(level, species, 2, personality, isPlayer),
    };
    UpdateAbilityStateIndices(battler, newAbilities);
}

void UpdateAbilityStateIndices(u8 battler, u16 newAbilities[]) {
    u8 i, j;
    u8 switchInAbilityDone[TOTAL_ABILITY_COUNT + HELL_MODE_EXTRA_ABILITIES] = {0};
    u8 turnAbilityTriggers[NUM_INNATE_PER_SPECIES + 1] = {0};
    u32 abilityState[NUM_INNATE_PER_SPECIES + 1] = {0};
    SpeciesEnum species = gBattleMons[battler].species;
    u32 personality = gBattleMons[battler].personality;
    bool8 isPlayer = GetBattlerSide(battler) == B_SIDE_PLAYER;
    int level = gBattleMons[battler].level;
    u16 oldAbilities[] = {
        GetBattlerAbility(battler),
        GetInnateInSlot(level, species, 0, personality, isPlayer),
        GetInnateInSlot(level, species, 1, personality, isPlayer),
        GetInnateInSlot(level, species, 2, personality, isPlayer),
    };

    for (i = 0; i < NUM_INNATE_PER_SPECIES + 1; i++) {
        for (j = 0; j < NUM_INNATE_PER_SPECIES + 1; j++) {
            if (newAbilities[i] == oldAbilities[j]) break;
        }
        if (j >= NUM_INNATE_PER_SPECIES + 1) continue;
        switchInAbilityDone[i] = gVolatileStructs[battler].switchInAbilityDone[j];
        turnAbilityTriggers[i] = gTurnStructs[battler].turnAbilityTriggers[j];
        abilityState[i] = gVolatileStructs[battler].abilityState[j];
    }

    ARRAY_COPY(gVolatileStructs[battler].switchInAbilityDone, switchInAbilityDone);
    ARRAY_COPY(gTurnStructs[battler].turnAbilityTriggers, turnAbilityTriggers);
    ARRAY_COPY(gVolatileStructs[battler].abilityState, abilityState);
}

u16 IsSoundproof(u8 battler) {
    ON_ABILITY(battler, TRUE, gAbilities[ability].isSoundproof && IsApplyOnFlagAppropriate(battler, battler, gAbilities[ability].onImmuneFor), return TRUE)
    int ally = BATTLE_PARTNER(battler);
    if (IsBattlerAlive(ally)) {
        ON_ABILITY(ally, TRUE, gAbilities[ability].isSoundproof && IsApplyOnFlagAppropriate(battler, ally, gAbilities[ability].onImmuneFor), return TRUE)
    }
    return FALSE;
}

u8 GetTurnBattler() {
    if (gProcessingExtraAttacks)
        return gQueuedExtraAttackData[0].attacker;
    else
        return gBattlerByTurnOrder[gCurrentTurnActionNumber];
}

bool32 IsHealingMoveEffect(MoveBehaviorEnum effect) {
    switch (effect) {
        case EFFECT_ABSORB:
        case EFFECT_MORNING_SUN:
        case EFFECT_MOONLIGHT:
        case EFFECT_RESTORE_HP:
        case EFFECT_REST:
        case EFFECT_ROOST:
        case EFFECT_WISH:
        case EFFECT_HEALING_WISH:
        case EFFECT_REVIVAL_BLESSING:
        case EFFECT_SOFTBOILED:
        case EFFECT_SYNTHESIS:
        case EFFECT_SHORE_UP:
        case EFFECT_JUNGLE_HEALING:
        case EFFECT_HEAL_PULSE:
        case EFFECT_MATCHA_GOTCHA:
        case EFFECT_STRENGTH_SAP:
        case EFFECT_DRAIN_BRAIN:
        case EFFECT_PARTY_FAVORS:
        case EFFECT_REFRESH:
        case EFFECT_HEAL_BELL:
            return TRUE;
        default:
            return FALSE;
    }
}

bool8 IsBattlerCursed(u8 battler) {
    if (getMonotypeChampType() == TYPE_GHOST && GetBattlerSide(battler) == B_SIDE_PLAYER)
        return TRUE;
    else
        return FALSE;
}

void MakePlayerTeamAsleep(void) {
    u8 i;
    u32 status = STATUS1_SLEEP_TURN(3);

    for (i = 0; i < PARTY_SIZE; i++) {
        if (GetMonData(&gPlayerParty[i], MON_DATA_SPECIES, NULL) != SPECIES_NONE && !GetMonData(&gPlayerParty[i], MON_DATA_IS_EGG, NULL))
            SetMonData(&gPlayerParty[i], MON_DATA_STATUS, &status);
    }
}

AbilityEnum IsMagicGuardProtected(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, magicGuard)
    if (isMagicRoomActive()) return TRUE;

    return FALSE;
}

int TestAbsorbingAbilitiesOnly(int target, int gActiveBattler, MoveEnum move, int moveType) {
    int ignored;
    return TestAbsorbingAbilities(target, gActiveBattler, move, moveType, &ignored, (u16*)&ignored);
}

int TestAbsorbingAbilities(int battler, int battlerAtk, MoveEnum move, int moveType, int* statId, u16* absorbingAbility) {
    ON_ABILITY(
        battler, TRUE, gAbilities[ability].onAbsorb, int result = gAbilities[ability].onAbsorb(battler, move, moveType, statId); if (result) {
            *absorbingAbility = ability;
            return result;
        })
    return FALSE;
}

static int HandleAnyImmunityAbilityAs(AbilityEnum ability, int battler, int attacker, MoveEnum move, int moveType, const u8** immunityScript);
static int HandleAlliedImmunityAbilityAs(AbilityEnum ability, int battler, int attacker, MoveEnum move, int moveType, const u8** immunityScript);
static int HandleImmunityAbilityAs(AbilityEnum ability, int battler, int attacker, MoveEnum move, int moveType, const u8** immunityScript);

int TestImmunityAbilitiesOnly(int battler, int attacker, MoveEnum move, int moveType) {
    int ignored;
    return TestImmunityAbilities(battler, attacker, move, moveType, (const u8**)&ignored, (u8*)&ignored, (u16*)&ignored);
}

int TestImmunityAbilities(int battler, int attacker, MoveEnum move, int moveType, const u8** immunityScript, u8* overrideBattler, u16* abilityPopup) {
    for (int i = 0; i < gBattlersCount; i++) {
        int testBattler = (battler + i) % gBattlersCount;
        FILTER(testBattler == attacker || testBattler == battler || IsBattlerAlive(testBattler))

        ON_ABILITY(
            testBattler,
            TRUE,
            gAbilities[ability].onImmune && IsApplyOnFlagAppropriate(battler, testBattler, gAbilities[ability].onImmuneFor),
            if (gAbilities[ability].onImmune(battler, attacker, move, moveType, immunityScript)) {
                *abilityPopup = ability;

                if (testBattler != battler) *overrideBattler = testBattler;
                return TRUE;
            })
    }

    if (BlocksPrankster(move, attacker, battler, TRUE) && !(gBattleMoves[move].flags & FLAG_MAGIC_COAT_AFFECTED && !gRoundStructs[attacker].usesBouncedMove &&
                                                            BATTLER_HAS_ABILITY(battler, ABILITY_MAGIC_BOUNCE))) {
        *immunityScript = BattleScript_DarkTypePreventsPrankster;
        return TRUE;
    }

    return FALSE;
}

int CanBattlerHeal(int battler) {
    if (gStatuses3[battler] & STATUS3_HEAL_BLOCK) return FALSE;
    if (gBattleMons[battler].status1 & STATUS1_BLEED) return FALSE;
    if (IsBloodStainAffected(battler)) return FALSE;
    if (IsAbilityOnOpposingSide(battler, ABILITY_PERMANENCE)) return FALSE;
    if (gBattleMons[battler].status1 & STATUS1_POISON_ANY && IsAbilityOnOpposingSide(battler, ABILITY_HEMOLYSIS)) return FALSE;
    return TRUE;
}

int BenefitsFromStatBuffs(int battler) {
    if (gBattleMons[battler].status1 & STATUS1_BLEED) return FALSE;
    if (IsBloodStainAffected(battler)) return FALSE;
    if (gBattleMons[battler].status1 & STATUS1_POISON_ANY && IsAbilityOnOpposingSide(battler, ABILITY_HEMOLYSIS)) return FALSE;
    return TRUE;
}

AbilityEnum IsComatose(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, alwaysSleeping);
    return ABILITY_NONE;
}

int IsBloodStainAffected(int battler) {
    if (IS_BATTLER_OF_TYPE(battler, TYPE_GHOST)) return FALSE;
    if (IS_BATTLER_OF_TYPE(battler, TYPE_ROCK)) return FALSE;
    return BATTLER_HAS_ABILITY(battler, ABILITY_BLOOD_STAIN);
}

AbilityEnum IsUnaware(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, TRUE, unaware)
    return FALSE;
}

int HandleAttackerAbility(int abilityNumber, int battler, int target, MoveEnum move) {
    AbilityEnum ability;
    Type moveType;
    u8 numPossibleAbilities = GetNumPossibleAbilitiesForBattler();

    if (abilityNumber > numPossibleAbilities) return FALSE;

    abilityNumber = numPossibleAbilities - abilityNumber;

    GET_MOVE_TYPE(move, moveType)
    gBattlerAbility = battler;

    if (abilityNumber == numPossibleAbilities) {
        return HandleMiscAbilityMoveEffects(battler, target, move);
    }

    ability = GetBattlerAbilityInSlot(battler, abilityNumber);

    if (!gAbilities[ability].onAttacker) return FALSE;

    if (IsSuppressed(battler, ability, FALSE)) return FALSE;

    gBattleScripting.abilityPopupOverwrite = ability;
    int result = gAbilities[ability].onAttacker(ability, battler, target, move, moveType);

    if (result & 1) {
        BattleScriptCall(BattleScript_AbilityPopUp);
    }

    return result;
}

int CheckHalfHpAbility(int battlerDef, int battlerAtk) {
    if (!ShouldApplyOnHitEffect(battlerDef)) return FALSE;
    if (gBattleStruct->hpBefore[battlerDef] <= gBattleMons[battlerDef].maxHP / 2) return FALSE;
    if (gBattleMons[battlerDef].hp > gBattleMons[battlerDef].maxHP / 2) return FALSE;
    return TRUE;
}

int HandleDefenderAbility(int abilityNumber, int battler, int attacker, MoveEnum move) {
    AbilityEnum ability;
    Type moveType;
    u8 numPossibleAbilities = GetNumPossibleAbilitiesForBattler();

    if (battler >= gBattlersCount) return FALSE;

    if (abilityNumber > numPossibleAbilities) return FALSE;

    abilityNumber = numPossibleAbilities - abilityNumber;

    GET_MOVE_TYPE(move, moveType)
    gBattlerAbility = battler;

    if (abilityNumber == numPossibleAbilities) {
        return HandleMiscAbilityMoveEffects(battler, attacker, move);
    }

    ability = GetBattlerAbilityInSlot(battler, abilityNumber);

    if (!gAbilities[ability].onDefender) return FALSE;

    if (IsSuppressed(battler, ability, FALSE)) return FALSE;

    gBattleScripting.abilityPopupOverwrite = ability;
    int result = gAbilities[ability].onDefender(ability, battler, attacker, move, moveType);

    if (!result) return FALSE;

    if (result & 1) {
        BattleScriptCall(BattleScript_AbilityPopUp);
    }

    return TRUE;
}

int HandleMiscAbilityMoveEffects(int battler, int opponent, MoveEnum move) {
    int effect = 0;

    if (gVolatileStructs[battler].parasiticSpores && ShouldApplyOnHitEffect(opponent) && IsMoveMakingContact(move, gBattlerAttacker) &&
        !gVolatileStructs[opponent].parasiticSpores) {
        gBattleScripting.abilityPopupOverwrite = ABILITY_PARASITIC_SPORES;
        gVolatileStructs[opponent].parasiticSpores = TRUE;
        gStackBattler1 = battler;
        gStackBattler2 = opponent;
        BattleScriptCall(BattleScript_ParasiticSporesSpread);
        if (BATTLER_HAS_ABILITY(battler, ABILITY_PARASITIC_SPORES)) BattleScriptCall(BattleScript_AbilityPopUp);
        effect++;
    }

    return effect;
}

int HandleSwitchInAbility(int abilityNumber, int battler) {
    AbilityEnum ability;
    int numPossibleAbilities = GetNumPossibleAbilitiesForBattler();

    if (abilityNumber > numPossibleAbilities) return FALSE;

    abilityNumber = numPossibleAbilities - abilityNumber;

    // Extra Switch in effects
    if (abilityNumber == numPossibleAbilities) {
        int effect = 0;

        // Hell mode battle skills onEntry hooks, uses similar detection as monotype effects
        if (!gVolatileStructs[battler].usedSkillEntry) {
            gVolatileStructs[battler].usedSkillEntry = TRUE;
            ON_SKILL(skill->onEntry, if (skill->onEntry(skillId, battler)) effect++)
        }

        {
            int commander = IsAbilityOnSide(battler, ABILITY_COMMANDER);
            if (commander-- && !GetAbilityState(commander, ABILITY_COMMANDER) && IsBattlerAlive(BATTLE_PARTNER(commander)) &&
                GET_BASE_SPECIES_ID(gBattleMons[commander].species) == SPECIES_TATSUGIRI &&
                GET_BASE_SPECIES_ID(gBattleMons[BATTLE_PARTNER(commander)].species) == SPECIES_DONDOZO) {
                int partner = BATTLE_PARTNER(commander);
                gStatuses3[commander] |= STATUS3_SEMI_INVULNERABLE;
                gStatuses4[partner] |= STATUS4_COMMANDED;
                SetAbilityState(commander, ABILITY_COMMANDER, COMMANDER_ACTIVE);
                gBattleScripting.abilityPopupOverwrite = ABILITY_COMMANDER;
                gStackBattler1 = commander;
                gStackBattler2 = partner;
                BattleScriptPushCursorAndCallback(BattleScript_CommanderActivates);
                effect++;
            }
        }

        // Dragon Monotype
        if (getMonotypeChampType() == TYPE_DRAGON && GetBattlerSide(battler) == B_SIDE_PLAYER && !gVolatileStructs[battler].usedMonotypeEntry) {
            gBattleScripting.abilityPopupOverwrite = ABILITY_FEARMONGER;
            gVolatileStructs[battler].usedMonotypeEntry = TRUE;

            if (UseIntimidateClone(ABILITY_FEARMONGER, B_SIDE_OPPONENT)) {
                effect = TRUE;
                gBattlerAbility = battler;
                BattleScriptCall(BattleScript_AbilityPopUp);
            }
        }

        // Totem Boost
        if (FlagGet(FLAG_TOTEM_BATTLE) && GetBattlerSide(battler) != B_SIDE_PLAYER && gBattleResults.battleTurnCounter == 0 &&
            !(gBattleTypeFlags & BATTLE_TYPE_TRAINER) && !gBattleMons[battler].wasalreadytotemboosted) {
            FlagSet(FLAG_SMART_AI);

            gBattlerAttacker = battler;
            gBattleMons[battler].wasalreadytotemboosted = TRUE;

            gBattleMons[battler].statStages[STAT_ATK] = gBattleMons[battler].statStages[STAT_ATK] + VarGet(VAR_TOTEM_POKEMON_ATK_BOOST);
            gBattleMons[battler].statStages[STAT_DEF] = gBattleMons[battler].statStages[STAT_DEF] + VarGet(VAR_TOTEM_POKEMON_DEF_BOOST);
            gBattleMons[battler].statStages[STAT_SPATK] = gBattleMons[battler].statStages[STAT_SPATK] + VarGet(VAR_TOTEM_POKEMON_SP_ATK_BOOST);
            gBattleMons[battler].statStages[STAT_SPDEF] = gBattleMons[battler].statStages[STAT_SPDEF] + VarGet(VAR_TOTEM_POKEMON_SP_DEF_BOOST);
            gBattleMons[battler].statStages[STAT_SPEED] = gBattleMons[battler].statStages[STAT_SPEED] + VarGet(VAR_TOTEM_POKEMON_SPEED_BOOST);
            gBattleMons[battler].statStages[STAT_ACC] = gBattleMons[battler].statStages[STAT_ACC] + VarGet(VAR_TOTEM_POKEMON_ACCURACY_BOOST);
            gBattleMons[battler].statStages[STAT_EVASION] = gBattleMons[battler].statStages[STAT_EVASION] + VarGet(VAR_TOTEM_POKEMON_EVASION_BOOST);

            SetStatChanger(STAT_ATK, 1);  // Just for the animation
            switch (VarGet(VAR_TOTEM_MESSAGE)) {
                case TOTEM_FIGHT_HAXORUS:
                    BattleScriptPushCursorAndCallback(BattleScript_HaxorusTotemBoostActivated);
                    break;
                default:
                    BattleScriptPushCursorAndCallback(BattleScript_WildTotemBoostActivated);
                    break;
            }
            effect++;

            VarSet(VAR_TOTEM_POKEMON_ATK_BOOST, 0);
            VarSet(VAR_TOTEM_POKEMON_DEF_BOOST, 0);
            VarSet(VAR_TOTEM_POKEMON_SP_ATK_BOOST, 0);
            VarSet(VAR_TOTEM_POKEMON_SP_DEF_BOOST, 0);
            VarSet(VAR_TOTEM_POKEMON_SPEED_BOOST, 0);
            VarSet(VAR_TOTEM_POKEMON_ACCURACY_BOOST, 0);
            VarSet(VAR_TOTEM_POKEMON_EVASION_BOOST, 0);
            VarSet(VAR_TOTEM_MESSAGE, 0);
        }

        return effect;
    }

    ability = GetBattlerAbilityInSlot(battler, abilityNumber);
    AbilityOnEntryHandler handler = gAbilities[ability].onEntry;
    if (!handler) return FALSE;

    if (IsSuppressed(battler, ability, FALSE)) return FALSE;

    switch (ability) {
        case ABILITY_TRACE:
            break;
        default:
            if (!CheckAndSetSwitchInAbility(battler, ability)) return FALSE;
            break;
    }

    gBattleScripting.abilityPopupOverwrite = ability;
    gBattlerAbility = gBattleScripting.battler = battler;

    int result = handler(ability, battler);

    if (result & 1) BattleScriptCall(BattleScript_AbilityPopUp);

    return result;
}

#define ANNOUNCE_SIMPLE_ABILITY(abilityToAnnounce, announceMessage)         \
    case abilityToAnnounce:                                                 \
        gBattleCommunication[MULTISTRING_CHOOSER] = announceMessage;        \
        BattleScriptPushCursorAndCallback(BattleScript_SwitchInAbilityMsg); \
        return TRUE;

int HandleEndTurnAbility(int abilityNumber, int battler) {
    AbilityEnum ability;
    u8 numPossibleAbilities = GetNumPossibleAbilitiesForBattler();

    if (!IsBattlerAlive(battler)) return FALSE;

    if (abilityNumber > numPossibleAbilities) return FALSE;
    abilityNumber = numPossibleAbilities - abilityNumber;

    gBattlerAttacker = gBattlerAbility = battler;

    if (abilityNumber == numPossibleAbilities) {
        // TODO: Handle non-ability actions that happen in this pass
        return FALSE;
    }

    ability = GetBattlerAbilityInSlot(battler, abilityNumber);

    if (!gAbilities[ability].onEndTurn) return FALSE;

    if (IsSuppressed(battler, ability, FALSE)) return FALSE;

    gBattleScripting.abilityPopupOverwrite = ability;
    int result = gAbilities[ability].onEndTurn(ability, battler);
    if (!result) return FALSE;

    if (result & 1) {
        BattleScriptCall(BattleScript_AbilityPopUp);
    }
    return TRUE;
}

int IsDance(int attacker, MoveEnum move) { return DoesMoveMatchFlag(attacker, move, TYPE_NORMAL, MOVE_FLAG_DANCE); }

int HasAnyStatusOrAbility(int battler) {
    if (gBattleMons[battler].status1 && STATUS1_ANY) return TRUE;
    if (IsComatose(battler)) return TRUE;
    if (IsBloodStainAffected(battler)) return TRUE;
    return FALSE;
}

int IsSuppressed(int battler, AbilityEnum ability, int checkMoldBreaker) {
    // (B_NEUTRALIZING_GAS_WORKS_ON_INNATES || GetBattlerAbility(battler) == ability) assumes that
    // Neutralizing Gas will always disable battlers' main ability regardless of if it works on innates or not
    if ((checkMoldBreaker && battler != gBattlerAttacker && gHitMarker & HITMARKER_MOLD_BREAKER && gAbilities[ability].breakable) ||
        (((gFieldTimers.neutralizingGas && (B_NEUTRALIZING_GAS_WORKS_ON_INNATES || GetBattlerAbility(battler) == ability)) || gStatuses3[battler] & STATUS3_GASTRO_ACID) &&
        !IsUnsuppressableAbility(ability))) {
        return !DoesBattlerHaveAbilityShield(battler);
    }

    return FALSE;
}

AbilityEnum GetAbilityAtIndex(int battler, int abilityNumber, int checkMoldBreaker) {
    AbilityEnum ability = GetBattlerAbilityInSlot(battler, abilityNumber);

    if (IsSuppressed(battler, ability, checkMoldBreaker)) return ABILITY_NONE;

    return ability;
}

AbilityEnum BattlerHasAbility(u8 battler, AbilityEnum ability, int checkMoldBreaker) {
    u8 i;

    for (i = 0; i < GetNumPossibleAbilitiesForBattler(); i++) {
        if (GetBattlerAbilityInSlot(battler, i) == ability && !IsSuppressed(battler, ability, checkMoldBreaker)) return ability;
    }

    return FALSE;
}

void RepopulateAbilities(int battler) {
    int isPlayer = GET_BATTLER_SIDE(battler) == B_SIDE_PLAYER;
    u8 i;
    gBattleMons[battler].abilities[0] = GetAbilityBySpecies(gBattleMons[battler].species, gBattleMons[battler].abilityNum);
    gBattleMons[battler].abilities[1] =
        GetInnateInSlot(gBattleMons[battler].level, gBattleMons[battler].species, 0, gBattleMons[battler].personality, isPlayer);
    gBattleMons[battler].abilities[2] =
        GetInnateInSlot(gBattleMons[battler].level, gBattleMons[battler].species, 1, gBattleMons[battler].personality, isPlayer);
    gBattleMons[battler].abilities[3] =
        GetInnateInSlot(gBattleMons[battler].level, gBattleMons[battler].species, 2, gBattleMons[battler].personality, isPlayer);

    // Extra Abilities
    for (i = 0; i < HELL_MODE_EXTRA_ABILITIES; i++) gBattleMons[battler].extraAbilities[i] = GetExtraAbilityToSetToBattler(i, !isPlayer);

    if (isPlayer)
        gBattleMons[battler].abilities[0] = RandomizeAbility(GetBattlerAbility(battler), gBattleMons[battler].species, gBattleMons[battler].personality);
}

int GetAbilityIndex(int battler, AbilityEnum ability, int checkMoldBreaker) {
    int i;
    int abilityCount = GetNumPossibleAbilitiesForBattler();

    for (i = 0; i < abilityCount; i++) {
        if (GetBattlerAbilityInSlot(battler, i) == ability) {
            if (!IsSuppressed(battler, ability, checkMoldBreaker))
                return i;
            else
                return abilityCount;
        }
    }

    return i;
}

int HasAbilityIgnoringSuppression(int battler, AbilityEnum ability) {
    int i;

    for (i = 0; i < GetNumPossibleAbilitiesForBattler(); i++) {
        if (GetBattlerAbilityInSlot(battler, i) == ability) return TRUE;
    }

    return FALSE;
}

void ReplaceAbility(int battler, AbilityEnum ability) { gBattleMons[battler].abilities[0] = ability; }

AbilityEnum GetBattlerAbility(int battler) { return gBattleMons[battler].abilities[0]; }

AbilityEnum IsStickyHold(int battler) {
    AbilityEnum ability = BattlerHasAbility(battler, ABILITY_STICKY_HOLD, TRUE);
    if (!ability) ability = BattlerHasAbility(battler, ABILITY_SUPERSWEET_SYRUP, TRUE);
    return ability;
}

AbilityEnum HasMirrorArmor(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, TRUE, mirrorArmor)
    return FALSE;
}

AbilityEnum HasChloroplast(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, chloroplast)
    return FALSE;
}

AbilityEnum HasAuroraBorealis(int battler) {
    if (BattlerHasAbility(battler, ABILITY_AURORA_BOREALIS, FALSE)) return ABILITY_AURORA_BOREALIS;
    return FALSE;
}

AbilityEnum HasRedirectionAbility(int battlerAtk, int battlerDef, MoveEnum move, int type) {
    if (!type) return ABILITY_NONE;
    if (battlerAtk == battlerDef) return ABILITY_NONE;
    if (gBattleMoves[move].effect == EFFECT_SNIPE_SHOT) return ABILITY_NONE;
    if (IsAbilityStatusProtected(battlerAtk, CHECK_REDIRECTION)) return ABILITY_NONE;
    RETURN_ABILITY_IF_FLAG(battlerDef, TRUE, redirectType == type)
    return ABILITY_NONE;
}

AbilityEnum HasGrappler(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, grappler);
    return ABILITY_NONE;
}

int CanRaiseStat(int battler, int stat) { return CompareStat(battler, stat, MAX_STAT_STAGE, CMP_LESS_THAN); }

int CanLowerStat(int battler, int stat) { return CompareStat(battler, stat, MIN_STAT_STAGE, CMP_GREATER_THAN); }

AbilityEnum HasSkillLink(int battler) {
    RETURN_ABILITY_IF_FLAG(battler, FALSE, skillLink)
    return FALSE;
}

int IsMegaLauncherBoosted(int battler, MoveEnum move) { return DoesMoveMatchFlag(battler, move, TYPE_NORMAL, MOVE_FLAG_MEGA_LAUNCHER); }

int IsIronFistBoosted(int battler, MoveEnum move) { return DoesMoveMatchFlag(battler, move, TYPE_NORMAL, MOVE_FLAG_PUNCH); }

int IsStrikerBoosted(int battler, MoveEnum move) { return DoesMoveMatchFlag(battler, move, TYPE_NORMAL, MOVE_FLAG_KICK); }

int IsSoundMove(int battler, MoveEnum move) { return DoesMoveMatchFlag(battler, move, TYPE_NORMAL, MOVE_FLAG_SOUND); }

int IsKeenEdge(int battler, MoveEnum move, Type moveType) { return DoesMoveMatchFlag(battler, move, moveType, MOVE_FLAG_KEEN_EDGE); }

int IsPoisonedForMove(int battler) {
    return gBattleMons[battler].status1 & STATUS1_POISON_ANY || IsBattlerTerrainAffected(battler, STATUS_FIELD_TOXIC_TERRAIN);
}
