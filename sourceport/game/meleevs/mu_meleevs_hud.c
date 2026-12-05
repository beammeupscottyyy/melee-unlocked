/* MeleeVS Tag Battle HUD: the tags over each fighter ("Point: N", the assist's countdown,
 * "Assist Ready") and the "Assist Ready" / "Share Stock?" lines under the HUD percents.
 * Ported from MeleeVS's src/melee/if/ifnametag.c. ifnametag.c and ifall.c call in here under
 * #if MU_MELEEVS. Display only: it reads Tag Battle state and never changes it, so it cannot
 * desync a match. */
#include "mu_meleevs_hud.h"

#include <string.h>
#include <dolphin/gx.h>
#include <melee/if/forward.h>
#include <melee/if/ifall.h>
#include <melee/mod/tag_assist.h>
#include <melee/pl/player.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/gobjplink.h>
#include <sysdolphin/baselib/gobjproc.h>
#include <sysdolphin/baselib/hsd_3915.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/state.h>

#define SLOTS 6 /* Gm_Player_NumMax */

static inline bool tag_slot(int slot)
{
    return TagAssist_IsTagBattleOn() && slot >= 0 && slot < 4;
}

/* Point port's text color by team (Red, Blue, Green); the assist stays white. */
static const GXColor s_teamTextColor[3] = {
    { 255, 90, 90, 255 },
    { 100, 160, 255, 255 },
    { 90, 225, 100, 255 },
};
static const GXColor s_whiteTextColor = { 255, 255, 255, 255 };

#define TAG_LABEL_SCALE 0.85f
#define TAG_BAR_PAD (18.0f * TAG_LABEL_SCALE)
#define TAG_BAR_PER_CHAR (10.7f * TAG_LABEL_SCALE)
#define TAG_BAR_HEIGHT (22.0f * TAG_LABEL_SCALE)
#define TAG_BAR_TOP (22.3f - TAG_BAR_HEIGHT * 0.5f)
#define TAG_BAR_TEXT_DY 56.0f
#define TAG_ARROW_GAP (4.0f * TAG_LABEL_SCALE)
#define TAG_ARROW_HEIGHT (12.0f * TAG_LABEL_SCALE)
#define TAG_ARROW_HALF_WIDTH (12.5f * TAG_LABEL_SCALE)
#define TAG_READY_BADGE_FRAMES 120

static int s_lastLen[SLOTS];
static int s_lastKey[SLOTS];
static bool s_barVisible[SLOTS];
static u16 s_readyBadge[SLOTS];
static bool s_wasReady[SLOTS];
static char s_pointText[SLOTS][9];
static char s_countdownText[SLOTS][12];

bool mvs_nametag_has(int slot)
{
    return tag_slot(slot);
}

float mvs_nametag_scale(int slot)
{
    return tag_slot(slot) ? TAG_LABEL_SCALE : 1.0f;
}

bool mvs_nametag_should_show(int slot)
{
    return tag_slot(slot) && (TagAssist_IsAssistOut(slot) || s_readyBadge[slot] > 0);
}

/* ':' not '(': the SIS encoder only knows a few ASCII punctuation marks, and others eat the
 * next byte as half of a Shift JIS pair. */
const char* mvs_nametag_text(int slot)
{
    if (!tag_slot(slot)) {
        return NULL;
    }
    if (TagAssist_IsPortCurrentlyPoint(slot) && !TagAssist_IsAssistOut(slot)) {
        return "Assist Ready";
    }
    if (TagAssist_IsPortCurrentlyPoint(slot)) {
        memcpy(s_pointText[slot], "Point: ", 7);
        s_pointText[slot][7] = (char) ('0' + TagAssist_GetTagsRemaining(slot) % 10);
        s_pointText[slot][8] = '\0';
        return s_pointText[slot];
    }
    {
        u32 framesLeft = TagAssist_GetAssistFramesLeft(slot);
        u32 tenths;
        if (framesLeft == 0) {
            return "Assist: ..."; /* timer done, bench waiting on the fighter */
        }
        tenths = (framesLeft * 10 + 59) / 60;
        memcpy(s_countdownText[slot], "Assist: ", 8);
        s_countdownText[slot][8] = (char) ('0' + (tenths / 10) % 10);
        s_countdownText[slot][9] = '.';
        s_countdownText[slot][10] = (char) ('0' + tenths % 10);
        s_countdownText[slot][11] = '\0';
        return s_countdownText[slot];
    }
}

/* Changes whenever the visible text would, so the text is only rewritten then. */
static int content_key(int slot)
{
    if (!tag_slot(slot)) {
        return -1;
    }
    if (!TagAssist_IsAssistOut(slot)) {
        return s_readyBadge[slot] > 0 ? 300 : -1;
    }
    if (TagAssist_IsPortCurrentlyPoint(slot)) {
        return (int) (100 + TagAssist_GetTagsRemaining(slot));
    }
    {
        u32 framesLeft = TagAssist_GetAssistFramesLeft(slot);
        return framesLeft == 0 ? 200 : (int) ((framesLeft * 10 + 59) / 60);
    }
}

void mvs_nametag_reset(void)
{
    int i;
    for (i = 0; i < SLOTS; i++) {
        s_lastKey[i] = -1;
        s_lastLen[i] = 0;
        s_barVisible[i] = false;
        s_readyBadge[i] = 0;
        s_wasReady[i] = false;
    }
}

void mvs_nametag_think(int slot, HSD_Text* text, int entry)
{
    int key;
    if (!tag_slot(slot)) {
        return;
    }
    {
        bool ready = TagAssist_IsPortCurrentlyPoint(slot) && TagAssist_IsAssistReady(slot);
        if (!ready) {
            s_readyBadge[slot] = 0;
        } else if (!s_wasReady[slot]) {
            s_readyBadge[slot] = TAG_READY_BADGE_FRAMES;
        } else if (s_readyBadge[slot] > 0) {
            s_readyBadge[slot]--;
        }
        s_wasReady[slot] = ready;
    }
    key = content_key(slot);
    if (key != s_lastKey[slot]) {
        /* In place (803A70A0): recreating the entry every tick leaks the SIS heap. */
        const char* str = mvs_nametag_text(slot);
        int team = Player_GetTeam(slot);
        s_lastKey[slot] = key;
        s_lastLen[slot] = (int) strlen(str);
        HSD_SisLib_803A70A0(text, entry, (char*) str);
        HSD_SisLib_803A74F0(text, entry,
                            (GXColor*) (TagAssist_IsPortCurrentlyPoint(slot) && team >= 0 &&
                                                team < 3
                                            ? &s_teamTextColor[team]
                                            : &s_whiteTextColor));
    }
}

void mvs_nametag_set_bar(int slot, bool shown)
{
    if (slot >= 0 && slot < SLOTS) {
        s_barVisible[slot] = shown && mvs_nametag_should_show(slot);
    }
}

void mvs_nametag_render(int slot, HSD_JObj* jobj, int pass)
{
    static const GXColor bar = { 0, 0, 0, 0xB0 };
    static const GXColor assistArrow = { 200, 200, 200, 255 };
    const GXColor* arrow = &assistArrow;
    float w, cx, top, bottom, tri_top;
    int team;
    if (pass != 0 || !tag_slot(slot) || !s_barVisible[slot]) {
        return;
    }
    w = TAG_BAR_PAD + TAG_BAR_PER_CHAR * s_lastLen[slot];
    cx = jobj->translate.x;
    /* The plate's translate is (screen x, -screen y); the text sits TAG_BAR_TEXT_DY above. */
    top = jobj->translate.y + TAG_BAR_TEXT_DY - TAG_BAR_TOP;
    bottom = top - TAG_BAR_HEIGHT;
    tri_top = bottom - TAG_ARROW_GAP;
    team = Player_GetTeam(slot);
    if (TagAssist_IsPortCurrentlyPoint(slot) && team >= 0 && team < 3) {
        arrow = &s_teamTextColor[team];
    }
    hsd_80391A04(1.0f, 1.0f, 1);
    DrawRectangle(cx - w * 0.5f, bottom, w, TAG_BAR_HEIGHT, (GXColor*) &bar);
    GXBegin(GX_TRIANGLES, GX_VTXFMT0, 3);
    GXPosition2f32(cx - TAG_ARROW_HALF_WIDTH, tri_top);
    GXColor4u8(arrow->r, arrow->g, arrow->b, arrow->a);
    GXPosition2f32(cx + TAG_ARROW_HALF_WIDTH, tri_top);
    GXColor4u8(arrow->r, arrow->g, arrow->b, arrow->a);
    GXPosition2f32(cx, tri_top - TAG_ARROW_HEIGHT);
    GXColor4u8(arrow->r, arrow->g, arrow->b, arrow->a);
    GXEnd();
    HSD_StateInvalidate(-1);
}

/* "Assist Ready" under a benched assist's HUD percent, "Share Stock?" under a lone point's.
 * HUD world units: origin screen centre, y down, 1 unit = 10 px. */
#define READY_HUD_SCALE 0.045f
#define READY_HUD_CELL_BOTTOM 23.0f
#define READY_HUD_OFFSCREEN -5000.0f
#define READY_HUD_PLATE_W 12.5f
#define READY_HUD_PLATE_H 2.2f
#define READY_HUD_PLATE_CELL_H (32.0f * READY_HUD_SCALE)

static struct {
    HSD_GObj* gobj;
    HSD_GObj* plate_gobj;
    HSD_Text* text;
    int entry[4];
    int share_entry[4];
    bool shown[4];
    bool ready_shown[4];
    bool share_shown[4];
} s_readyHud;

static void ReadyHud_DrawPlates(HSD_GObj* gobj, intptr_t pass)
{
    static const GXColor plate = { 0, 0, 0, 0xB0 };
    int i;
    (void) gobj;
    if (pass != 0) {
        return;
    }
    hsd_80391A04(1.0f, 1.0f, 1);
    for (i = 0; i < 4; i++) {
        float cy;
        if (!s_readyHud.shown[i]) {
            continue;
        }
        cy = READY_HUD_CELL_BOTTOM - READY_HUD_PLATE_CELL_H * 0.5f;
        DrawRectangle(ifAll_GetPlayerHUDPosition(i)->x - READY_HUD_PLATE_W * 0.5f,
                      -cy - READY_HUD_PLATE_H * 0.5f, READY_HUD_PLATE_W, READY_HUD_PLATE_H,
                      (GXColor*) &plate);
    }
    HSD_StateInvalidate(-1);
}

static void ReadyHud_Set(int i, int entry, bool* shownFlag, bool show)
{
    if (show) {
        if (!*shownFlag) {
            int team = Player_GetTeam(i);
            if (team >= 0 && team < 3) {
                HSD_SisLib_803A74F0(s_readyHud.text, entry, (GXColor*) &s_teamTextColor[team]);
            }
        }
        HSD_SisLib_803A746C(s_readyHud.text, entry, ifAll_GetPlayerHUDPosition(i)->x,
                            READY_HUD_CELL_BOTTOM - 32.0f);
    } else if (*shownFlag) {
        HSD_SisLib_803A746C(s_readyHud.text, entry, READY_HUD_OFFSCREEN, 0.0f);
    }
    *shownFlag = show;
}

static void ReadyHud_Think(HSD_GObj* gobj)
{
    int i;
    (void) gobj;
    for (i = 0; i < 4; i++) {
        bool hud = TagAssist_IsTagBattleOn() && !ifAll_IsHUDHidden();
        bool ready = hud && !TagAssist_IsPortCurrentlyPoint(i) && TagAssist_IsAssistReady(i);
        bool share = hud && TagAssist_CanShareStock(i);
        ReadyHud_Set(i, s_readyHud.entry[i], &s_readyHud.ready_shown[i], ready);
        ReadyHud_Set(i, s_readyHud.share_entry[i], &s_readyHud.share_shown[i], share);
        s_readyHud.shown[i] = ready || share;
    }
}

void mvs_ready_hud_create(void)
{
    int canvas;
    int i;
    s_readyHud.text = NULL;
    s_readyHud.gobj = NULL;
    s_readyHud.plate_gobj = NULL;
    if (!TagAssist_IsTagBattleOn()) {
        return;
    }
    s_readyHud.plate_gobj = GObj_Create(HSD_GOBJ_CLASS_UI, 15, 0);
    GObj_SetupGXLink(s_readyHud.plate_gobj, ReadyHud_DrawPlates, 11, 0);
    canvas = HSD_SisLib_803A611C(2, ifAll_GetHUDGObj(), HSD_GOBJ_CLASS_UI, 15, 0, 11, 0, 19);
    s_readyHud.text = HSD_SisLib_803A6754(2, canvas);
    s_readyHud.text->default_kerning = 1;
    s_readyHud.text->default_alignment = 1;
    for (i = 0; i < 4; i++) {
        s_readyHud.shown[i] = false;
        s_readyHud.ready_shown[i] = false;
        s_readyHud.share_shown[i] = false;
        s_readyHud.entry[i] =
            HSD_SisLib_803A6B98(s_readyHud.text, READY_HUD_OFFSCREEN, 0.0f, "Assist Ready");
        HSD_SisLib_803A7548(s_readyHud.text, s_readyHud.entry[i], READY_HUD_SCALE,
                            READY_HUD_SCALE);
        s_readyHud.share_entry[i] =
            HSD_SisLib_803A6B98(s_readyHud.text, READY_HUD_OFFSCREEN, 0.0f, "Share Stock?");
        HSD_SisLib_803A7548(s_readyHud.text, s_readyHud.share_entry[i], READY_HUD_SCALE,
                            READY_HUD_SCALE);
    }
    s_readyHud.gobj = GObj_Create(HSD_GOBJ_CLASS_UI, 15, 0);
    HSD_GObj_SetupProc(s_readyHud.gobj, ReadyHud_Think, 17);
}

void mvs_ready_hud_free(void)
{
    if (s_readyHud.plate_gobj != NULL) {
        HSD_GObjFree(s_readyHud.plate_gobj);
        s_readyHud.plate_gobj = NULL;
    }
    if (s_readyHud.gobj != NULL) {
        HSD_GObjFree(s_readyHud.gobj);
        s_readyHud.gobj = NULL;
    }
    if (s_readyHud.text != NULL) {
        HSD_SisLib_803A5CC4(s_readyHud.text);
        s_readyHud.text = NULL;
    }
}
