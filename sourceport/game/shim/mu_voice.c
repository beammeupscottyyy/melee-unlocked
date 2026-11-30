/* Where each fighter stands, for proximity voice chat (port/runtime/host/voice_scene.h). Every game in a
 * match simulates the same fighters, so each places the others' voices from its own copy and no position
 * travels with the sound. Read only: nothing here changes the game.
 * Found by name by the host, so a host without it and a game without it still load each other. */
#include "mu_native.h"

#include <melee/ft/fighter.h>
#include <melee/ft/types.h>
#include <melee/pl/player.h>
#include <sysdolphin/baselib/gobj.h>

/* A player slot can still name its fighter after the match has freed it (scene changes, the results
 * screen): only a fighter on the live fighter list is read. */
static int voice_fighter_alive(HSD_GObj* gobj)
{
    HSD_GObj* it;
    if (HSD_GObjPLinkHead == NULL) {
        return 0;
    }
    for (it = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; it != NULL; it = it->next) {
        if (it == gobj) {
            return 1;
        }
    }
    return 0;
}

/* Per slot: x and y in stage units. Returns a bit per slot with a fighter on the stage. */
MU_EXPORT unsigned mu_voice_positions_v1(float out[4][2])
{
    unsigned present = 0;
    int slot;
    __builtin_memset(out, 0, sizeof(float) * 4 * 2);
    for (slot = 0; slot < 4; ++slot) {
        HSD_GObj* gobj;
        Fighter* fp;
        if (Player_GetPlayerState(slot) == 0) {
            continue;
        }
        gobj = Player_GetEntityAtIndex(slot, 0);
        if (gobj == NULL || !voice_fighter_alive(gobj) || (fp = gobj->user_data) == NULL || fp->gobj != gobj) {
            continue;
        }
        out[slot][0] = fp->cur_pos.x;
        out[slot][1] = fp->cur_pos.y;
        present |= 1u << slot;
    }
    return present;
}
