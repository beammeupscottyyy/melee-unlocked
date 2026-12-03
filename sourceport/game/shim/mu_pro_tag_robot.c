/* A pro AI's name tag: the small white robot after the name (owner 11-19).
 * Drawn by the game with the tag's own letters (the name tag text's render callback), at the place
 * the tag set this frame, so it is part of the tag: it cannot lag, drift or shake against the name
 * the way a picture drawn over the window from a reported position did. Display only. */
#include "mu_native.h"
#include <dolphin/gx.h>
#include <melee/gm/gmvs.h>
#include <melee/pl/player.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/dobj.h>
int mu_nametag_position(int slot, float* x, float* y);   /* if/ifnametag.c */

/* The name tag's 3D model for a slot: the GX link 9 object at the tag's point (its array is ifnametag.c's own). */
static HSD_JObj* tag_model(int slot)
{
    float x = 0.0f, y = 0.0f;
    HSD_GObj* it;
    if (HSD_GObjGXLinkHead == NULL || !mu_nametag_position(slot, &x, &y)) return NULL;
    for (it = HSD_GObjGXLinkHead[9]; it != NULL; it = it->next_gx) {
        HSD_JObj* j = it->hsd_obj;
        if (j != NULL && j->translate.x == x && -j->translate.y == y) return j;
    }
    return NULL;
}

/* The tag's arrow: the model's one mesh (probe 11-30: the model is a root and one joint with a DObj; the tag's
 * letters are SIS text, not part of it). The game sets and clears that joint's HIDDEN every frame, so the arrow
 * is hidden through its mesh's own flag, which the game never touches (owner 11-30: hide it while they talk). */
static HSD_DObj* tag_arrow_mesh(HSD_JObj* root)
{
    if (root == NULL || root->child == NULL) return NULL;
    return root->child->u.dobj;
}
static HSD_DObj* hidden_arrow[4];
static void tag_arrow_show(int slot, int show)
{
    HSD_DObj* mesh = show ? hidden_arrow[slot] : tag_arrow_mesh(tag_model(slot));
    HSD_DObj* d;
    if (mesh == NULL) return;
    d = mesh->next;   /* the arrow: the mesh's second part (11-30 captures: the first is the P letters, the last their backing) */
    if (mesh->next == NULL) return;   /* a single part is the whole tag: never hidden */
    if (show) HSD_DObjClearFlags(d, DOBJ_HIDDEN); else HSD_DObjSetFlags(d, DOBJ_HIDDEN);
    hidden_arrow[slot] = show ? NULL : mesh;
}

int mu_nametag_position(int slot, float* x, float* y);        /* if/ifnametag.c: the tag, 640x480 units */
int mu_pro_tag_icon(int slot, float* dx, float* width);       /* if/ifnametag.c: the room left for the robot */
int mu_player_badge(int slot);                                /* shim/mu_entry.c: 1 the developer's account */
int mu_player_voice(int slot);                                /* shim/mu_entry.c: 1 that player is heard now */

#define ROBOT_SIZE 64            /* texels a side */
#define ROBOT_SPAN 12.0f         /* the picture's side in robot units; the robot is 11.2 wide */
#define ROBOT_TOP (-6.325f)      /* the picture's top edge in robot units (the robot is centred in it) */
#define ARROW_DY (-12.0f)        /* the tag's arrow's middle above the tag's point, 480 units */
#define ROBOT_DY (-32.8f)        /* the robot's middle above the tag's point, 480 units: the letters' middle (measured) */
#define ROBOT_HEIGHT 14.5f       /* at most the letters' height, 480 units (ten robot units) */
#define DEV_DY (-55.0f)          /* above the player indicator's letters and backing, not on its plate */

static unsigned char robot_image[ROBOT_SIZE * ROBOT_SIZE * 4];   /* GX RGBA8: 4x4 tiles, AR then GB */
static int robot_built;

static int in_box(float x, float y, float x0, float y0, float x1, float y1, float r)
{
    float dx, dy;
    if (x < x0 || x > x1 || y < y0 || y > y1) return 0;
    dx = x < x0 + r ? x0 + r - x : x > x1 - r ? x - (x1 - r) : 0.0f;
    dy = y < y0 + r ? y0 + r - y : y > y1 - r ? y - (y1 - r) : 0.0f;
    return dx * dx + dy * dy <= r * r;
}

static int in_disc(float x, float y, float cx, float cy, float r)
{
    return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
}

/* 0 nothing, 1 white, 2 dark, at a point in robot units (x right, y down, the head's middle near 0). */
static int robot_at(float x, float y)
{
    int v = 0;
    if (in_disc(x, y, 0.0f, -4.3f, 1.05f)) v = 1;                           /* antenna ball */
    if (in_box(x, y, -0.35f, -3.6f, 0.35f, -2.4f, 0.0f)) v = 1;             /* antenna */
    if (in_box(x, y, -5.6f, -0.9f, -4.0f, 1.9f, 0.6f)) v = 1;               /* ears */
    if (in_box(x, y, 4.0f, -0.9f, 5.6f, 1.9f, 0.6f)) v = 1;
    if (in_box(x, y, -4.4f, -2.9f, 4.4f, 4.7f, 1.6f)) v = 1;                /* head */
    if (in_disc(x, y, -1.75f, 0.2f, 1.2f) || in_disc(x, y, 1.75f, 0.2f, 1.2f)) v = 2;   /* eyes */
    if (in_box(x, y, -2.3f, 2.3f, 2.3f, 3.6f, 0.5f)) v = 2;                 /* mouth */
    if (in_box(x, y, -0.95f, 2.5f, -0.55f, 3.4f, 0.0f) || in_box(x, y, 0.55f, 2.5f, 0.95f, 3.4f, 0.0f)) v = 1;
    return v;
}

static void robot_build(void)
{
    int px, py, sx, sy;
    for (py = 0; py < ROBOT_SIZE; py++) {
        for (px = 0; px < ROBOT_SIZE; px++) {
            int white = 0, dark = 0;
            unsigned char* tile = robot_image + ((py / 4) * (ROBOT_SIZE / 4) + px / 4) * 64;
            const int at = (py % 4) * 4 + px % 4;
            unsigned r = 255, g = 255, b = 255;
            for (sy = 0; sy < 4; sy++) {
                for (sx = 0; sx < 4; sx++) {
                    const float x = ((float) px + ((float) sx + 0.5f) / 4.0f) / ROBOT_SIZE * ROBOT_SPAN - ROBOT_SPAN / 2;
                    const float y = ((float) py + ((float) sy + 0.5f) / 4.0f) / ROBOT_SIZE * ROBOT_SPAN + ROBOT_TOP;
                    const int v = robot_at(x, y);
                    if (v == 1) white++;
                    else if (v == 2) dark++;
                }
            }
            if (white + dark > 0) {   /* the covered part's colour; the edge's cover is the alpha */
                r = (unsigned) (255 * white + 24 * dark) / (unsigned) (white + dark);
                g = (unsigned) (255 * white + 24 * dark) / (unsigned) (white + dark);
                b = (unsigned) (255 * white + 34 * dark) / (unsigned) (white + dark);
            }
            tile[at * 2] = (unsigned char) ((white + dark) * 255 / 16);
            tile[at * 2 + 1] = (unsigned char) r;
            tile[32 + at * 2] = (unsigned char) g;
            tile[32 + at * 2 + 1] = (unsigned char) b;
        }
    }
    robot_built = 1;
}

/* The developer's tag: D, E and V, each its own 64x64 picture (white, the edge's cover as alpha), drawn over the
 * whole plate and tinted per letter with a hue that cycles (owner 11-29: rainbow). */
static unsigned char dev_image[3][ROBOT_SIZE * ROBOT_SIZE * 4];
static int dev_built;
static unsigned dev_frame;

static float seg_dist2(float x, float y, float ax, float ay, float bx, float by)
{
    const float vx = bx - ax, vy = by - ay;
    float t = ((x - ax) * vx + (y - ay) * vy) / (vx * vx + vy * vy);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return (x - ax - t * vx) * (x - ax - t * vx) + (y - ay - t * vy) * (y - ay - t * vy);
}

/* 1 inside the letter, at a point in letter units (x -6..6 right, y -6..6 down). */
static int dev_at(int letter, float x, float y)
{
    if (letter == 0)   /* D: a rounded box with its middle cut out, flat on the left */
        return (in_box(x, y, -4.2f, -5.2f, 4.2f, 5.2f, 3.6f) || in_box(x, y, -4.2f, -5.2f, 0.0f, 5.2f, 0.0f)) &&
               !(in_box(x, y, -1.9f, -3.0f, 2.0f, 3.0f, 1.6f) || in_box(x, y, -1.9f, -3.0f, 0.0f, 3.0f, 0.0f));
    if (letter == 1)   /* E */
        return in_box(x, y, -4.2f, -5.2f, -1.9f, 5.2f, 0.3f) || in_box(x, y, -4.2f, -5.2f, 4.0f, -3.0f, 0.3f) ||
               in_box(x, y, -4.2f, -1.1f, 2.8f, 1.1f, 0.3f) || in_box(x, y, -4.2f, 3.0f, 4.0f, 5.2f, 0.3f);
    /* V */
    return seg_dist2(x, y, -3.6f, -4.6f, 0.0f, 4.6f) <= 1.25f * 1.25f || seg_dist2(x, y, 3.6f, -4.6f, 0.0f, 4.6f) <= 1.25f * 1.25f;
}

static void dev_build(void)
{
    int letter, px, py, sx, sy;
    for (letter = 0; letter < 3; letter++) {
        for (py = 0; py < ROBOT_SIZE; py++) {
            for (px = 0; px < ROBOT_SIZE; px++) {
                int cover = 0;
                unsigned char* tile = dev_image[letter] + ((py / 4) * (ROBOT_SIZE / 4) + px / 4) * 64;
                const int at = (py % 4) * 4 + px % 4;
                for (sy = 0; sy < 4; sy++)
                    for (sx = 0; sx < 4; sx++) {
                        const float x = ((float) px + ((float) sx + 0.5f) / 4.0f) / ROBOT_SIZE * 12.0f - 6.0f;
                        const float y = ((float) py + ((float) sy + 0.5f) / 4.0f) / ROBOT_SIZE * 12.0f - 6.0f;
                        cover += dev_at(letter, x, y);
                    }
                tile[at * 2] = (unsigned char) (cover * 255 / 16);
                tile[at * 2 + 1] = 255;
                tile[32 + at * 2] = 255;
                tile[32 + at * 2 + 1] = 255;
            }
        }
    }
    dev_built = 1;
}

/* A bright hue (0..359) as a colour. */
static GXColor dev_hue(unsigned h)
{
    GXColor c = { 255, 255, 255, 255 };
    const unsigned s = h % 360 / 60, f = h % 60 * 255 / 60;
    const unsigned char lo = 60, up = (unsigned char) (lo + (255 - lo) * f / 255), down = (unsigned char) (255 - (255 - lo) * f / 255);
    switch (s) {
    case 0: c.r = 255; c.g = up; c.b = lo; break;
    case 1: c.r = down; c.g = 255; c.b = lo; break;
    case 2: c.r = lo; c.g = 255; c.b = up; break;
    case 3: c.r = lo; c.g = down; c.b = 255; break;
    case 4: c.r = up; c.g = lo; c.b = 255; break;
    default: c.r = 255; c.g = lo; c.b = down; break;
    }
    return c;
}

/* The developer's DEV above the player indicator: centred on the tag's point and as wide as the
 * plate's room (the three spaces and the icon's room). */
static void dev_tag_draw(HSD_Text* text, float x, float y, float dx, float width)
{
    static const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    const float ws = mu_widescreen() ? 0.26952344f / 0.4f : 1.0f;
    const float span = 2.0f * dx + width;          /* the room, 640x480 units */
    float side = span / 3.0f / ws * 1.08f;          /* one letter's picture */
    float cy = y + DEV_DY;
    int letter, i;
    if (side > ROBOT_HEIGHT * 1.25f) side = ROBOT_HEIGHT * 1.25f;
    if (!dev_built) dev_build();
    for (letter = 0; letter < 3; letter++) {
        GXTexObj tex;
        const GXColor c = dev_hue(dev_frame * 3u + (unsigned) letter * 50u);
        const float cx = x + ((float) letter - 1.0f) * side * 0.86f * ws;
        GXInitTexObj(&tex, (void*) dev_image[letter], ROBOT_SIZE, ROBOT_SIZE, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GXInitTexObjLOD(&tex, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
        GXLoadTexObj(&tex, GX_TEXMAP0);
        GXSetTevColor(GX_TEVREG0, c);
        GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
        GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO);
        GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
        GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
        GXBegin(GX_QUADS, GX_VTXFMT0, 4);
        for (i = 0; i < 4; i++) {
            GXPosition3f32(cx + (uv[i][0] * 2 - 1) * side * 0.5f * ws, -(cy + (uv[i][1] * 2 - 1) * side * 0.5f), text->pos_z);
            GXTexCoord2f32(uv[i][0], uv[i][1]);
        }
        GXEnd();
    }
}

/* Voice chat (owner 11-29, spec 1b): a speaker over a talking player's tag, in the player's colour with a thin dark
 * edge and a dark shadow down and right, as the tag's letters have; centred on the tag's arrow. */
static unsigned char speaker_image[ROBOT_SIZE * ROBOT_SIZE * 4];
static int speaker_built;

static int speaker_inner(float x, float y)
{
    float d, h;
    if (x >= -5.6f && x <= -3.0f && y >= -1.9f && y <= 1.9f) return 1;                 /* the box */
    h = 1.9f + (x + 3.0f) * (4.7f - 1.9f) / 3.2f;                                      /* the cone */
    if (x >= -3.0f && x <= 0.2f && y >= -h && y <= h) return 1;
    if (x > 0.9f) {                                                                    /* two waves */
        d = __builtin_sqrtf((x - 0.2f) * (x - 0.2f) + y * y);
        if ((y < 0 ? -y : y) < (x - 0.2f) * 1.15f && ((d >= 2.2f && d <= 3.3f) || (d >= 4.3f && d <= 5.4f))) return 1;
    }
    return 0;
}

/* 0 nothing, 1 the colour, 2 the dark edge or shadow. */
static int speaker_at(float x, float y)
{
    if (speaker_inner(x, y)) return 1;
    if (speaker_inner(x - 0.6f, y) || speaker_inner(x + 0.6f, y) || speaker_inner(x, y - 0.6f) || speaker_inner(x, y + 0.6f) ||
        speaker_inner(x - 0.9f, y - 0.9f)) return 2;
    return 0;
}

static void speaker_build(void)
{
    int px, py, sx, sy;
    for (py = 0; py < ROBOT_SIZE; py++) {
        for (px = 0; px < ROBOT_SIZE; px++) {
            int lit = 0, dark = 0;
            unsigned char* tile = speaker_image + ((py / 4) * (ROBOT_SIZE / 4) + px / 4) * 64;
            const int at = (py % 4) * 4 + px % 4;
            unsigned c = 255;
            for (sy = 0; sy < 4; sy++) {
                for (sx = 0; sx < 4; sx++) {
                    const float x = ((float) px + ((float) sx + 0.5f) / 4.0f) / ROBOT_SIZE * ROBOT_SPAN - ROBOT_SPAN / 2;
                    const float y = ((float) py + ((float) sy + 0.5f) / 4.0f) / ROBOT_SIZE * ROBOT_SPAN - ROBOT_SPAN / 2;
                    const int v = speaker_at(x, y);
                    if (v == 1) lit++;
                    else if (v == 2) dark++;
                }
            }
            if (lit + dark > 0) c = (unsigned) (255 * lit + 16 * dark) / (unsigned) (lit + dark);
            tile[at * 2] = (unsigned char) ((lit + dark) * 255 / 16);
            tile[at * 2 + 1] = (unsigned char) c;
            tile[32 + at * 2] = (unsigned char) c;
            tile[32 + at * 2 + 1] = (unsigned char) c;
        }
    }
    speaker_built = 1;
}

static void speaker_draw(HSD_Text* text, int slot, float x, float y, float tag_half)
{
    static const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    static const GXColor port_colour[4] = { { 240, 60, 60, 255 }, { 70, 120, 255, 255 }, { 255, 215, 40, 255 }, { 60, 205, 80, 255 } };
    const float ws = mu_widescreen() ? 0.26952344f / 0.4f : 1.0f;
    const float side = 21.0f;                                  /* 480 units: covers the arrow */
    /* Owner 11-30: in the tag's arrow's place, centred under the letters, whatever the tag says. */
    const float cx = x - 3.0f * ws, cy = y + ARROW_DY;   /* the waves make the picture right-heavy: centred by eye */
    (void) tag_half;
    GXTexObj tex;
    int i;
    if (!speaker_built) speaker_build();
    GXInitTexObj(&tex, (void*) speaker_image, ROBOT_SIZE, ROBOT_SIZE, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&tex, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GXLoadTexObj(&tex, GX_TEXMAP0);
    GXSetTevColor(GX_TEVREG0, port_colour[slot & 3]);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO);
    GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    for (i = 0; i < 4; i++) {
        GXPosition3f32(cx + (uv[i][0] * 2 - 1) * side * 0.5f * ws, -(cy + (uv[i][1] * 2 - 1) * side * 0.5f), text->pos_z);
        GXTexCoord2f32(uv[i][0], uv[i][1]);
    }
    GXEnd();
}

/* The name tag text's render callback: SIS has set its camera, vertex layout (position and one
 * texture coordinate, direct) and blending, and sets the letters' own state again after this. */
void mu_pro_tag_robot_draw(void* object)
{
    HSD_GObj* gobj = object;
    HSD_Text* text = gobj != NULL ? gobj->user_data : NULL;
    static const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    const GXColor white = { 255, 255, 255, 255 };
    int slot, i, state_set = 0;
    if (text == NULL) return;
    dev_frame++;   /* display only: the rainbow's step */
    for (slot = 0; slot < 4; slot++) {
        float x = 0.0f, y = 0.0f, dx = 0.0f, width = 0.0f, u, half, cx, cy;
        float ws;
        if (Player_GetPlayerSlotType(slot) == Gm_PKind_NA) continue;
        if (!mu_nametag_position(slot, &x, &y)) continue;
        {
            const int icon = mu_pro_tag_icon(slot, &dx, &width) && width > 0.0f;
            const int dev = mu_player_badge(slot) == 1;
            /* The developer's DEV always shows (owner 11-30), with the icon's room or, without one, a tag's usual room. */
            const float room_dx = icon ? dx : 6.0f, room_w = icon ? width : 12.0f;
            const float tag_half = dev ? (2.0f * room_dx + room_w) * 0.5f : (icon ? dx + width : 24.0f);   /* "P2" is about 30 units wide with its shadow */
            if (dev) { dev_tag_draw(text, x, y, room_dx, room_w); state_set = 0; }
            if (mu_player_voice(slot)) { tag_arrow_show(slot, 0); speaker_draw(text, slot, x, y, tag_half); state_set = 0; }   /* talking */
            else if (hidden_arrow[slot] != NULL) tag_arrow_show(slot, 1);
            if (dev || !icon) continue;   /* the developer: DEV, no robot; no icon room: no robot */
        }
        /* The name sits half the robot's room left of the tag's point; the robot's middle is half the
         * name plus half its room right of the name's middle: the tag's point plus half the name. */
        /* True widescreen stretches this canvas sideways; the tag narrows its letters by ws to stay in
         * shape (NAMETAG_TEXT_SCALE_X), and so does the robot. */
        ws = mu_widescreen() ? 0.26952344f / 0.4f : 1.0f;
        u = ROBOT_HEIGHT / 10.0f;
        if (width / ws * 0.98f / 11.2f < u) u = width / ws * 0.98f / 11.2f;
        if (u < 0.05f) continue;
        half = u * ROBOT_SPAN / 2;
        cx = x + dx;
        cy = y + ROBOT_DY + (ROBOT_TOP + ROBOT_SPAN / 2) * u;   /* the picture's middle; the head's stays on the line */
        if (!state_set) {
            GXTexObj tex;
            if (!robot_built) robot_build();
            GXInitTexObj(&tex, (void*) robot_image, ROBOT_SIZE, ROBOT_SIZE, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
            GXInitTexObjLOD(&tex, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
            GXLoadTexObj(&tex, GX_TEXMAP0);
            GXSetTevColor(GX_TEVREG0, white);
            GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
            GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO);
            GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
            GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
            state_set = 1;
        }
        GXBegin(GX_QUADS, GX_VTXFMT0, 4);
        for (i = 0; i < 4; i++) {
            GXPosition3f32(cx + (uv[i][0] * 2 - 1) * half * ws, -(cy + (uv[i][1] * 2 - 1) * half), text->pos_z);
            GXTexCoord2f32(uv[i][0], uv[i][1]);
        }
        GXEnd();
    }
}

/* Snapshot exclusions: the baked picture is not game state. */
MU_EXCLUSIONS(pro_tag_robot,
              MU_EXCLUDE(robot_image),
              MU_EXCLUDE(robot_built),
              MU_EXCLUDE(speaker_image),
              MU_EXCLUDE(speaker_built),
              MU_EXCLUDE(dev_image),
              MU_EXCLUDE(dev_built),
              MU_EXCLUDE(dev_frame))
