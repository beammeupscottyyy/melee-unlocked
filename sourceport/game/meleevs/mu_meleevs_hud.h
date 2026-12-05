#ifndef MU_MELEEVS_HUD_H
#define MU_MELEEVS_HUD_H

/* MeleeVS Tag Battle HUD hooks for ifnametag.c / ifall.c (mu_meleevs_hud.c). Display only. */
#include <melee/ft/forward.h>
#include <sysdolphin/baselib/forward.h>

bool mvs_nametag_has(int slot);          /* every Tag Battle port 0-3 gets a text entry */
bool mvs_nametag_should_show(int slot);  /* drawn this frame */
float mvs_nametag_scale(int slot);       /* text scale factor */
const char* mvs_nametag_text(int slot);  /* NULL outside Tag Battle */
void mvs_nametag_reset(void);            /* new nametag set (un_802FD4C8) */
void mvs_nametag_think(int slot, HSD_Text* text, int entry); /* per frame, before visibility */
void mvs_nametag_set_bar(int slot, bool shown);
void mvs_nametag_render(int slot, HSD_JObj* jobj, int pass);
void mvs_ready_hud_create(void);
void mvs_ready_hud_free(void);

#endif
