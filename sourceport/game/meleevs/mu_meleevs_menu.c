/* MeleeVS's row in the VS Mode menu (MENU_KIND_VS, SEL_VS_MELEEVS). The menu's tables, wrap and confirm are edited
 * in mnmain.c (sourceport/patches/meleevs-native.patch); this file gives the sixth row its label picture and its
 * words, the way shim/mu_mex_menu.c does for an m-ex disc's row. The picture is baked art, as the online rows' are
 * (tools/bake_meleevs_label.ps1). */
#include <mu_native.h>
#include <melee/mn/forward.h>
#include <melee/mn/types.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/tobj.h>
#include "mu_meleevs_label_art.h"
#include <mu_lobby_wire.h>

/* The row's label jobj has the label picture of whatever the menu's texture animation holds at this row's frame.
 * Every row's picture is one 176x30 IA4 image; point this row's at ours. */
void mu_meleevs_vs_label(HSD_JObj* label, int menu_kind, int selection)
{
    static HSD_ImageDesc image;
    HSD_DObj* dobj;
    if (label == NULL || menu_kind != MENU_KIND_VS || selection != SEL_VS_MELEEVS) {
        return;
    }
    for (dobj = label->u.dobj; dobj != NULL; dobj = dobj->next) {
        HSD_TObj* texture;
        if (dobj->mobj == NULL) {
            continue;
        }
        for (texture = dobj->mobj->tobj; texture != NULL; texture = texture->next) {
            HSD_ImageDesc* original = texture->imagedesc;
            if (original != NULL && original->width == MU_LABEL_W && original->height == MU_LABEL_H &&
                original->format == GX_TF_IA4) {
                image = *original;
                DISC_SET(image.image_ptr, mu_baked_meleevs);
                texture->imagedesc = &image;
            }
        }
    }
}

/* The hovered row's words under the menu, in the game's own text object (mn_80229A7C). */
void mu_meleevs_vs_describe(HSD_Text* text, int menu_kind, int selection)
{
    if (menu_kind == MENU_KIND_VS && selection == SEL_VS_MELEEVS) {
        mu_slippi_menu_description(text, "MeleeVS - 2v2 Tag Fighter Mode"); /* the base MeleeVS menu entry's words */
    }
}

/* The Friends room's mode is MeleeVS (MU_LOBBY_M_MELEEVS), on its select screen: the mode toggle shows this
 * row's label in place of the heading, as Squad Strike's does (shim/mu_squad_css.c, shim/mu_menu_label.c). */
int mu_meleevs_lobby_chosen(void)
{
    const MuLobbyView* v = mu_lobby_css() ? mu_lobby_read() : NULL;
    return v != NULL && (v->mode & MU_LOBBY_M_MELEEVS) != 0;
}

const unsigned char* mu_meleevs_label_art(void)
{
    return mu_baked_meleevs;
}
