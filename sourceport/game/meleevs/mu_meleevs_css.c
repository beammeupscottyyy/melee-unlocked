/* MeleeVS, native build: the Tag Battle character select and match start, offline (the VS Mode menu's MeleeVS row).
 * Its edits to the game's source are in sourceport/patches/meleevs-native.patch under #if MU_MELEEVS. */
#include <melee/gm/types.h>
#include <melee/mod/tag_assist.h>
#include "mu_meleevs_priv.h"


static int s_menu_pick; /* the VS Mode menu's MeleeVS row chose this Melee VS (mu_meleevs_menu_pick) */

/* shortcut: MELEE_MELEEVS_TAG=1 makes VS Mode's character select Tag Battle's, in place of the PC
 * port's MELEE VS menu entry; port that menu (mn/mnmain.c) to replace this switch. */
static int wanted(void)
{
    return (s_menu_pick || mu_meleevs_tag_env() == '1') && mu_meleevs_offline();
}

/* The VS Mode menu's MeleeVS row: this Melee VS is Tag Battle (mnmain.c). Backing out to the menus clears it. */
void mu_meleevs_menu_pick(void)
{
    s_menu_pick = 1;
}

/* onEnterCss (gm/gmvsmode.c): the first VS CSS turns Tag Battle on, which opens the preset 2v2
 * with MeleeVS's rules; a CSS back from a match keeps the players' own choices. */
void mu_meleevs_enter_css(void)
{
    if (!wanted()) {
        TagAssist_LeaveTagBattle();
    } else if (!TagAssist_IsTagBattleOn()) {
        TagAssist_EnterForcedOn();
        TagAssist_ApplyDefaultRules();
    }
}

/* onExitCss: backing out to the menus ends Tag Battle, so no other mode's CSS or match sees it. */
void mu_meleevs_exit_css(int back_to_menu)
{
    if (back_to_menu) {
        s_menu_pick = 0;
        TagAssist_LeaveTagBattle();
    }
}

/* onEnterVs, after the match's start data is final: the last offline check, then the teams exactly
 * as the match starts them (an empty port goes to Green, which tag_assist.c never pairs). */
void mu_meleevs_enter_vs(StartMeleeData* start)
{
    int i;
    if (mu_meleevs_is_online()) {
        return;
    }
    if (!mu_meleevs_offline() || !start->rules.is_teams) {
        TagAssist_LeaveTagBattle();
        return;
    }
    if (!TagAssist_IsTagBattleOn()) {
        return;
    }
    for (i = 0; i < 4; i++) {
        TagAssist_CssSyncPortTeam(i, start->players[i].slot_type == Gm_PKind_NA ? 2 : start->players[i].team);
    }
    /* A recording holds plain teams start data, not the tags and assists, so playback could not
     * play this match: it keeps no replay (v1). gmSquad_OnEnterVs already sent this match's 0. */
    mu_meleevs_announce_no_replay();
}

