/* Skins online: play on the disc's costume, draw the skin as made.
 *
 * Online (and in a replay of an online game) the game loads the disc's own costume file for every
 * fighter: its bones place the hurtboxes, hitboxes and the ECB, so both players' games compute the
 * same match whatever skins either player has. The host hands over the selected skin's own file
 * (MuHostApi.costume_visual, version 36) and this file draws it in place of the costume:
 *
 *  - load (ftData_80085820/800858E4): the skin's archive is parsed where the host put it (outside every
 *    game heap and snapshot) and its model and texture animations are found by the costume's names;
 *  - fighter creation: a second model is built from the skin (the same classes, part walk, dobj list
 *    and texture list the game builds for the costume), kept beside the fighter, never read by play;
 *  - every draw: each bone of that model takes the costume bone's value wherever the costume's
 *    animation or the game's own code set it, and the skin's own rest value elsewhere (what the skin
 *    shows offline, where its file is the costume); its texture animations take the costume's frames;
 *    the fighter is then drawn with that model swapped in, and everything is put back.
 *
 * The draw reads gameplay and writes only the skin model. Rollback never draws (shim/mu_online.c
 * refreshes the bone matrices gameplay reads without a draw), and the skin model lives in the game's
 * heap from before the match, so a restored snapshot holds it as it was. */
#include <string.h>
#include <mu_native.h>
#include <melee/ft/fighter.h>
#include <melee/ft/ftanim.h>
#include <melee/ft/ftparts.h>
#include <sysdolphin/baselib/memory.h>
#include <melee/ft/types.h>
#include <melee/ft/dobjlist.h>
#include <melee/ft/ftmaterial.h>
#include <sysdolphin/baselib/class.h>
#include <sysdolphin/baselib/archive.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/aobj.h>
#include <sysdolphin/baselib/fobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/tobj.h>
#include <melee/gr/types.h>
#include <melee/gr/grdatfiles.h>
#include <melee/gr/granime.h>

#define MU_SKIN_KINDS FT_KIND_TABLE_MAX
#define MU_SKIN_COSTUMES 256   /* every costume number a fighter can have (u8): added m-ex colours past the disc's too */
#define MU_SKIN_FIGHTERS 8
#define MU_SKIN_DOBJS 124
#define MU_SKIN_HAT_DOBJS 32
#define MU_SKIN_HAT_JOINTS 64
extern u32* HSD_RandSeedPtr;

typedef struct MuSkinCostume {
    HSD_Archive archive;
    HSD_Joint* joint;
    HSD_MatAnimJoint* matanim;
} MuSkinCostume;

typedef struct MuSkinRest {
    f32 v[9];   /* rotate xyz, scale xyz, translate xyz */
} MuSkinRest;

typedef struct MuSkinFighter {
    Fighter* fp;
    HSD_JObj* root;
    u32 parts_num;
    FighterBone model[MAX_FT_PARTS];   /* what the part walk set up for the skin's model */
    FighterBone parts[MAX_FT_PARTS];   /* the draw's parts: the costume part's state, the skin's model */
    MuSkinRest disc_rest[MAX_FT_PARTS], skin_rest[MAX_FT_PARTS];
    HSD_DObj* dobjs[MU_SKIN_DOBJS];
    u32 dobj_count;
    CostumeTObjList tobjs;
    /* the draw's swap, put back by mu_skin_draw_end */
    HSD_JObj* saved_root;
    FighterBone* saved_parts;
    DObjList saved_dobjs;
    CostumeTObjList saved_tobjs;
    HSD_AObj* borrowed[MAX_FT_PARTS];
    u32 saved_seed;
    int drawing;
    /* Jigglypuff's hat (ftpurin.c): the skin's own hat beside the costume's, drawn in its place. */
    HSD_JObj* hat;
    HSD_JObj* hat_joints[MU_SKIN_HAT_JOINTS];
    u32 hat_joint_count, disc_hat_joint_count;
    HSD_DObj* hat_dobjs[MU_SKIN_HAT_DOBJS];
    u32 hat_dobj_count;
    DObjList hat_list;     /* hat_dobjs, as the parts tables take them */
    FtPartsVis* hat_vis;   /* the hat's parts tables over the skin's hat (in the game heap: rollback keeps it) */
} MuSkinFighter;

static MuSkinCostume skin_costumes[MU_SKIN_KINDS][MU_SKIN_COSTUMES];
static MuSkinFighter skin_fighters[MU_SKIN_FIGHTERS];

/* shim/mu_entry.c: the host's MuHostApi.costume_visual and costume_visual_reset (version 36). */
unsigned int mu_costume_visual(const char* dat_name, unsigned int* size);
void mu_costume_visual_reset(void);

static MuSkinCostume* skin_costume(int kind, int costume)
{
    if (kind < 0 || kind >= MU_SKIN_KINDS || costume < 0 || costume >= MU_SKIN_COSTUMES) {
        return NULL;
    }
    return &skin_costumes[kind][costume];
}

/* The skin's own symbol for `name`, or one of the same fighter and part (a skin exported from another
 * colour's file: "PlyFox5KOr_Share_joint" where the slot asks for "PlyFox5K_Share_joint"), as the
 * costume's own loader accepts (lbarchive.c). */
static void* skin_symbol(HSD_Archive* archive, const char* name, const char* part)
{
    void* found = HSD_ArchiveGetPublicAddress(archive, name);
    const char* k;
    size_t head, part_len;
    u32 i;
    if (found != NULL || name == NULL) {
        return found;
    }
    for (k = name; *k != '\0' && !(k[0] == '5' && k[1] == 'K'); k++) {
    }
    if (*k == '\0') {
        return NULL;
    }
    head = (size_t) (k + 2 - name);
    part_len = strlen(part);
    for (i = 0; i < archive->header.nb_public; i++) {
        const char* sym = archive->symbols + archive->public_info[i].symbol;
        const size_t n = strlen(sym);
        if (strncmp(sym, name, head) == 0 && n >= part_len && strcmp(sym + n - part_len, part) == 0) {
            return HSD_ArchiveGetPublicAddress(archive, sym);
        }
    }
    return NULL;
}

static void skin_costume_load(int kind, int costume, const char* dat_name, const char* joint_name,
                              const char* matanim_name);

void mu_skin_costume_load(int kind, int costume, const char* dat_name, const char* joint_name,
                          const char* matanim_name)
{
    const u32 seed = *HSD_RandSeedPtr;
    skin_costume_load(kind, costume, dat_name, joint_name, matanim_name);
    *HSD_RandSeedPtr = seed;
}

static void skin_costume_load(int kind, int costume, const char* dat_name, const char* joint_name,
                              const char* matanim_name)
{
    MuSkinCostume* c = skin_costume(kind, costume);
    unsigned int size = 0, at;
    if (c == NULL) {
        return;
    }
    memset(c, 0, sizeof(*c));
    if (dat_name == NULL || joint_name == NULL) {
        return;
    }
    at = mu_costume_visual(dat_name, &size);
    if (at == 0 || size < 0x20) {
        return;
    }
    if (HSD_ArchiveParse(&c->archive, (u8*) (mu_uptr) at, size) != 0) {
        memset(c, 0, sizeof(*c));
        return;
    }
    c->joint = skin_symbol(&c->archive, joint_name, "_Share_joint");
    c->matanim = matanim_name != NULL ? skin_symbol(&c->archive, matanim_name, "_Share_matanim_joint") : NULL;
    if (c->joint == NULL) {
        memset(c, 0, sizeof(*c));
    }
}

/* The game dropped its costume files (a new scene): the skins' copies in host memory go with them.
 * This runs as the fighter system starts over for a scene (Fighter_800679B0, which also starts the
 * fighters' allocators over), so every fighter of the scene before is gone and its skin model with
 * it: the game does not destroy its objects one by one when a scene ends, it starts their memory
 * over, so Fighter_Unload_8006DABC (mu_skin_fighter_destroy) never ran for them. Their records are
 * forgotten here, nothing freed (that memory is no longer theirs). Kept, a record would still name
 * the address the next scene's fighter gets, and that fighter would be drawn through bones that
 * are now other objects. */
void mu_skin_costume_clear_all(void)
{
    memset(skin_costumes, 0, sizeof(skin_costumes));
    memset(skin_fighters, 0, sizeof(skin_fighters));
    mu_costume_visual_reset();
}

static MuSkinFighter* skin_fighter_of(const Fighter* fp)
{
    int i;
    for (i = 0; i < MU_SKIN_FIGHTERS; i++) {
        if (skin_fighters[i].fp == fp && skin_fighters[i].root != NULL) {
            return &skin_fighters[i];
        }
    }
    return NULL;
}

static void skin_rest_of(const HSD_JObj* j, MuSkinRest* out)
{
    out->v[0] = j->rotate.x; out->v[1] = j->rotate.y; out->v[2] = j->rotate.z;
    out->v[3] = j->scale.x; out->v[4] = j->scale.y; out->v[5] = j->scale.z;
    out->v[6] = j->translate.x; out->v[7] = j->translate.y; out->v[8] = j->translate.z;
}

/* ftParts_SetupParts over the skin's model, into this record (the same skip table, the same depth
 * first walk, the same per-bone setup and mobj class); the fighter's own lists are untouched. */
static int skin_setup_parts(Fighter* fp, MuSkinFighter* s)
{
    HSD_JObj* jobj = s->root;
    HSD_DObj** own = fp->dobj_list.data;
    u32 own_count = fp->dobj_list.count;
    u32 part = 0, depth = 0;
    int dobj_count = 0;
    fp->dobj_list.data = s->dobjs;
    while (jobj != NULL && part < s->parts_num) {
        if (ftParts_8007506C(fp->kind, part) != 0) {
            s->model[part].joint = NULL;
            part++;
            continue;
        }
        if (dobj_count >= MU_SKIN_DOBJS) {
            break;
        }
        ftParts_80074194(fp, &s->model[part], jobj, &dobj_count, depth);
        part++;
        if (!(HSD_JObjGetFlags(jobj) & JOBJ_INSTANCE) && HSD_JObjGetChild(jobj) != NULL) {
            jobj = HSD_JObjGetChild(jobj);
            depth++;
            continue;
        }
        if (HSD_JObjGetNext(jobj) != NULL) {
            jobj = HSD_JObjGetNext(jobj);
            continue;
        }
        while (1) {
            if (HSD_JObjGetParent(jobj) == NULL) {
                jobj = NULL;
                break;
            }
            if (HSD_JObjGetNext(HSD_JObjGetParent(jobj)) != NULL) {
                jobj = HSD_JObjGetNext(HSD_JObjGetParent(jobj));
                depth--;
                break;
            }
            jobj = HSD_JObjGetParent(jobj);
            depth--;
        }
    }
    fp->dobj_list.data = own;
    fp->dobj_list.count = own_count;
    s->dobj_count = (u32) dobj_count;
    /* Every part filled. Bones the skin adds after the costume's (the host hands such a skin over
     * only when its first bones are the costume's, cosmetic_mods.cpp costume_parts_fit) are no part:
     * they rest on their parents as the skin's file has them. */
    return part == s->parts_num;
}

/* After the fighter's own model, parts and texture list are set up (fighter.c, Fighter_Create). */
static void skin_fighter_create(HSD_GObj* gobj);

/* Building the skin's model must not touch the game's random sequence. */
void mu_skin_fighter_create(HSD_GObj* gobj)
{
    const u32 seed = *HSD_RandSeedPtr;
    skin_fighter_create(gobj);
    *HSD_RandSeedPtr = seed;
}

static void skin_fighter_create(HSD_GObj* gobj)
{
    Fighter* fp = GET_FIGHTER(gobj);
    MuSkinCostume* c = skin_costume(fp->kind, fp->costume_id);
    MuSkinFighter* s = NULL;
    DObjList list;
    u32 i;
    /* A fighter made at this address: any record still naming it belongs to a fighter that is gone
     * (a fighter freed without Fighter_Unload_8006DABC). It is forgotten, nothing freed, before this
     * fighter's own record, or the lookup by address would find the old one first. */
    for (i = 0; i < MU_SKIN_FIGHTERS; i++) {
        if (skin_fighters[i].fp == fp) {
            memset(&skin_fighters[i], 0, sizeof(skin_fighters[i]));
        }
    }
    if (c == NULL || c->joint == NULL || fp->parts == NULL || DP(ftPartsTable[fp->kind]) == NULL) {
        return;
    }
    for (i = 0; i < MU_SKIN_FIGHTERS; i++) {
        if (skin_fighters[i].root == NULL) {
            s = &skin_fighters[i];
            break;
        }
    }
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->parts_num = DP(ftPartsTable[fp->kind])->parts_num;
    if (s->parts_num > MAX_FT_PARTS) {
        return;
    }
    ftPartsPObjSetDefaultClass();
    s->root = HSD_JObjLoadJoint(c->joint);
    ftPartsPObjClearDefaultClass();
    if (s->root == NULL) {
        return;
    }
    ftParts_80073758(s->root);
    s->fp = fp;
    if (!skin_setup_parts(fp, s)) {
        OSReport("skins: the skin of fighter %d has another bone order than its costume; the costume shows\n",
                 fp->player_idx);
        HSD_JObjRemoveAll(s->root);
        memset(s, 0, sizeof(*s));
        return;
    }
    for (i = 0; i < s->parts_num; i++) {
        if (s->model[i].joint != NULL && fp->parts[i].joint != NULL) {
            skin_rest_of(fp->parts[i].joint, &s->disc_rest[i]);
            skin_rest_of(s->model[i].joint, &s->skin_rest[i]);
        }
    }
    if (c->matanim != NULL) {
        HSD_JObjAddAnimAll(s->root, NULL, c->matanim, NULL);
        HSD_JObjReqAnimAll(s->root, 0.0F);
    }
    list.count = s->dobj_count;
    list.data = s->dobjs;
    ftAnim_80070200(fp, &DP(fp->ft_data->x8)->x8, &s->tobjs, &list);
}

/* A tree's joints in the order the game walks them (ftParts_80075650), and their meshes. */
static u32 skin_walk(HSD_JObj* jobj, HSD_JObj** joints, u32 max_joints, HSD_DObj** dobjs, u32 max_dobjs, u32* dobj_count)
{
    u32 n = 0;
    if (dobj_count != NULL) {
        *dobj_count = 0;
    }
    while (jobj != NULL) {
        HSD_DObj* d;
        if (joints != NULL && n < max_joints) {
            joints[n] = jobj;
        }
        n++;
        for (d = HSD_JObjGetDObj(jobj); d != NULL && dobjs != NULL; d = d->next) {
            if (*dobj_count < max_dobjs) {
                dobjs[*dobj_count] = d;
            }
            (*dobj_count)++;
        }
        if (!(HSD_JObjGetFlags(jobj) & JOBJ_INSTANCE) && HSD_JObjGetChild(jobj) != NULL) {
            jobj = HSD_JObjGetChild(jobj);
            continue;
        }
        while (jobj != NULL && HSD_JObjGetNext(jobj) == NULL) {
            jobj = HSD_JObjGetParent(jobj);
        }
        if (jobj != NULL) {
            jobj = HSD_JObjGetNext(jobj);
        }
    }
    return n;
}

static void skin_hat_free(MuSkinFighter* s)
{
    if (s->hat != NULL) {
        HSD_JObjRemoveAll(s->hat);
    }
    if (s->hat_vis != NULL) {
        HSD_Free(s->hat_vis);
    }
    s->hat_vis = NULL;
    s->hat = NULL;
    s->hat_joint_count = s->disc_hat_joint_count = s->hat_dobj_count = 0;
}

/* ftPr_Init_8013C360, after the costume's hat is made from the costume file (disc_hat, named
 * joint_name there) and its parts tables (parts) set up: the same hat from the skin's file, made the
 * same way with the same tables over its own meshes, kept for the draw. Made while the fighter loads,
 * so every rollback snapshot of the match holds it. */
void mu_skin_accessory_create(HSD_GObj* gobj, HSD_JObj* disc_hat, const char* joint_name, FtPartsDesc* parts)
{
    Fighter* fp = GET_FIGHTER(gobj);
    MuSkinFighter* s = skin_fighter_of(fp);
    MuSkinCostume* c = skin_costume(fp->kind, fp->costume_id);
    HSD_Joint* joint;
    u32 seed, k;
    if (s == NULL || c == NULL || c->joint == NULL || disc_hat == NULL || joint_name == NULL) {
        return;
    }
    seed = *HSD_RandSeedPtr;
    skin_hat_free(s);
    joint = HSD_ArchiveGetPublicAddress(&c->archive, joint_name);
    if (joint != NULL) {
        ftPartsPObjSetDefaultClass();
        s->hat = HSD_JObjLoadJoint(joint);
        ftPartsPObjClearDefaultClass();
    }
    if (s->hat != NULL) {
        s->hat_joint_count = skin_walk(s->hat, s->hat_joints, MU_SKIN_HAT_JOINTS, s->hat_dobjs, MU_SKIN_HAT_DOBJS,
                                       &s->hat_dobj_count);
        s->disc_hat_joint_count = skin_walk(disc_hat, NULL, 0, NULL, 0, NULL);
        if (s->hat_joint_count > MU_SKIN_HAT_JOINTS || s->hat_dobj_count > MU_SKIN_HAT_DOBJS) {
            skin_hat_free(s);
        }
    }
    for (k = 0; s->hat != NULL && k < s->hat_dobj_count; k++) {
        if (s->hat_dobjs[k]->mobj != NULL) {
            hsdChangeClass(s->hat_dobjs[k]->mobj, &ftMObj);
        }
    }
    if (s->hat != NULL && parts != NULL) {
        s->hat_list.count = s->hat_dobj_count;
        s->hat_list.data = s->hat_dobjs;
        s->hat_vis = HSD_MemAlloc(sizeof(FtPartsVis));
        if (s->hat_vis != NULL) {
            memset(s->hat_vis, 0, sizeof(FtPartsVis));
            ftParts_8007487C(parts, s->hat_vis, fp->costume_id, &s->hat_list, &s->hat_list);
        }
    }
    *HSD_RandSeedPtr = seed;
}

/* ftPr_Init_UnkIntBoolFunc0: a part of the costume's hat shown (on) or hidden by its parts tables;
 * the skin's hat does the same with its own tables, as it does offline where its file is the costume. */
void mu_skin_accessory_part(Fighter* fp, int part, int on)
{
    MuSkinFighter* s = skin_fighter_of(fp);
    if (s == NULL || s->hat == NULL || s->hat_vis == NULL) {
        return;
    }
    if (on) {
        ftParts_80074CA0(s->hat_vis, part, &s->hat_list);
    } else {
        ftParts_80074D7C(s->hat_vis, part, &s->hat_list);
    }
}

/* ftPr_Init_8013C494: the costume's hat goes, and the skin's with it. */
void mu_skin_accessory_destroy(HSD_GObj* gobj)
{
    MuSkinFighter* s = skin_fighter_of(GET_FIGHTER(gobj));
    if (s != NULL) {
        skin_hat_free(s);
    }
}

/* ftPr_Init_UnkMtxFunc0, inside the skin's draw, with the costume's hat placed on the skin's bone:
 * the costume's hat is displayed with every mesh hidden (its bones get what a draw gives them), then
 * the skin's hat takes its pose (each joint the costume hat's, when the two have the same joints;
 * the hat's dynamics move the costume's) and is drawn; its meshes show as its own parts tables say
 * (mu_skin_accessory_part). Nonzero when the skin's hat was drawn. */
int mu_skin_accessory_draw(HSD_GObj* gobj, HSD_JObj* disc_hat, DObjList* disc_dobjs, MtxPtr mtx, MtxPtr vmtx, u32 rendermode)
{
    Fighter* fp = GET_FIGHTER(gobj);
    MuSkinFighter* s = skin_fighter_of(fp);
    static u8 hidden[MU_SKIN_HAT_DOBJS];
    HSD_JObj* disc_joints[MU_SKIN_HAT_JOINTS];
    u32 k, n, seed;
    if (s == NULL || !s->drawing || s->hat == NULL || disc_hat == NULL || disc_dobjs == NULL) {
        return 0;
    }
    seed = *HSD_RandSeedPtr;
    n = disc_dobjs->count < MU_SKIN_HAT_DOBJS ? disc_dobjs->count : MU_SKIN_HAT_DOBJS;
    for (k = 0; k < n; k++) {
        HSD_DObj* d = disc_dobjs->data[k];
        hidden[k] = d != NULL && (d->flags & DOBJ_HIDDEN);
        if (d != NULL) {
            HSD_DObjSetFlags(d, DOBJ_HIDDEN);
        }
    }
    HSD_JObjDispAll(disc_hat, vmtx, rendermode, 0);
    for (k = 0; k < n; k++) {
        HSD_DObj* d = disc_dobjs->data[k];
        if (d != NULL && !hidden[k]) {
            HSD_DObjClearFlags(d, DOBJ_HIDDEN);
        }
    }
    if (s->hat_joint_count == s->disc_hat_joint_count &&
        skin_walk(disc_hat, disc_joints, MU_SKIN_HAT_JOINTS, NULL, 0, NULL) == s->hat_joint_count)
    {
        for (k = 1; k < s->hat_joint_count; k++) {
            HSD_JObj* g = disc_joints[k];
            HSD_JObj* v = s->hat_joints[k];
            v->rotate = g->rotate;
            v->scale = g->scale;
            v->translate = g->translate;
            v->flags = (v->flags & ~JOBJ_HIDDEN) | (g->flags & JOBJ_HIDDEN);
            HSD_JObjSetMtxDirty(v);
        }
    }
    HSD_JObjCopyMtx(s->hat, mtx);
    s->hat->flags |= JOBJ_USER_DEF_MTX | JOBJ_MTX_INDEP_PARENT | JOBJ_MTX_INDEP_SRT;
    HSD_JObjSetMtxDirty(s->hat);
    HSD_JObjDispAll(s->hat, vmtx, rendermode, 0);
    *HSD_RandSeedPtr = seed;
    return 1;
}

/* Fighter_Unload_8006DABC, before the fighter's own model goes. */
void mu_skin_fighter_destroy(Fighter* fp)
{
    MuSkinFighter* s = skin_fighter_of(fp);
    if (s == NULL) {
        return;
    }
    skin_hat_free(s);
    HSD_JObjRemoveAll(s->root);
    memset(s, 0, sizeof(*s));
}

/* Which of a joint's nine channels its animation drives (HSD_FObj types: rotate 1-3, translate 5-7,
 * scale 8-10), as bits in the MuSkinRest order. */
static u32 skin_animated(const HSD_JObj* j)
{
    static const signed char bit[11] = {-1, 0, 1, 2, -1, 6, 7, 8, 3, 4, 5};
    u32 mask = 0;
    const HSD_FObj* f;
    if (j->aobj == NULL) {
        return 0;
    }
    for (f = j->aobj->fobj; f != NULL; f = f->next) {
        if (f->obj_type < 11 && bit[f->obj_type] >= 0) {
            mask |= 1u << bit[f->obj_type];
        }
    }
    return mask;
}

static void skin_pose(Fighter* fp, MuSkinFighter* s, int borrow)
{
    u32 i, k;
    /* Posing must not touch the game's random sequence (the texture and material steps below can
     * draw from it): it is put back as it was. */
    const u32 seed = *HSD_RandSeedPtr;
    for (i = 0; i < s->parts_num; i++) {
        HSD_JObj* g = fp->parts[i].joint;
        HSD_JObj* v = s->model[i].joint;
        const FighterBone* m = &s->model[i];
        FighterBone* b = &s->parts[i];
        MuSkinRest now, out;
        u32 animated;
        /* The part's state is the costume part's (the game sets it as it plays); what describes the
         * model (its joint, lighting, texgen and specular flags, depth, dobj range) is the skin's. */
        *b = fp->parts[i];
        b->joint = v;
        b->flags_b1 = m->flags_b1; b->flags_b7 = m->flags_b7;
        b->flags2_b0 = m->flags2_b0; b->flags2_b1 = m->flags2_b1; b->flags2_b2 = m->flags2_b2;
        b->flags2_b3 = m->flags2_b3; b->flags2_b4 = m->flags2_b4; b->flags2_b6 = m->flags2_b6;
        b->xC = m->xC; b->xD = m->xD;
        s->borrowed[i] = NULL;
        if (g == NULL || v == NULL) {
            continue;
        }
        skin_rest_of(g, &now);
        animated = skin_animated(g);
        for (k = 0; k < 9; k++) {
            /* Driven by the animation or by the game's own code (hair, head turns, scaling): the
             * value is the costume's. Resting: the skin's own rest, as its file shows offline. */
            const int driven = (animated >> k) & 1 || memcmp(&now.v[k], &s->disc_rest[i].v[k], sizeof(f32)) != 0;
            out.v[k] = driven ? now.v[k] : s->skin_rest[i].v[k];
        }
        v->rotate.x = out.v[0]; v->rotate.y = out.v[1]; v->rotate.z = out.v[2];
        v->scale.x = out.v[3]; v->scale.y = out.v[4]; v->scale.z = out.v[5];
        v->translate.x = out.v[6]; v->translate.y = out.v[7]; v->translate.z = out.v[8];
        v->flags = (v->flags & ~JOBJ_HIDDEN) | (g->flags & JOBJ_HIDDEN);
        if (g->flags & JOBJ_USER_DEF_MTX) {
            v->flags |= JOBJ_USER_DEF_MTX;
            PSMTXCopy(g->mtx, v->mtx);
        } else {
            v->flags &= ~JOBJ_USER_DEF_MTX;
        }
        /* The sub-frame renderer reads a drawn joint's animation to place it between game frames
         * (pobj.c): the skin bone plays the costume bone's tracks over its own values. */
        if (borrow) {
            s->borrowed[i] = v->aobj;
            v->aobj = g->aobj;
        }
        HSD_JObjSetMtxDirty(v);
    }
    /* Every bone's world matrix now, drawn or not: a skinned mesh blends bones that have no mesh of
     * their own, and the native renderer sets up only the bones it draws (mu_refresh_part_matrices
     * does the same for the costume's model). Parents come first in part order. */
    for (i = 0; i < s->parts_num; i++) {
        if (s->model[i].joint != NULL) {
            HSD_JObjSetupMatrix(s->model[i].joint);
        }
    }
    /* Which meshes show (hands, faces, hats, a high or low detail body): the game switches them by
     * mesh number through the fighter's parts tables, and only when a part changes (ftParts_80074B6C
     * and its cache in fp->x5AC). The skin's meshes take the costume's states by number, which is what
     * those tables do to the skin's own meshes when its file is the costume. */
    {
        const u32 n = fp->dobj_list.count < s->dobj_count ? fp->dobj_list.count : s->dobj_count;
        for (k = 0; k < n; k++) {
            HSD_DObj* from = fp->dobj_list.data[k];
            HSD_DObj* to = s->dobjs[k];
            if (from == NULL || to == NULL) {
                continue;
            }
            if (from->flags & DOBJ_HIDDEN) {
                HSD_DObjSetFlags(to, DOBJ_HIDDEN);
            } else {
                HSD_DObjClearFlags(to, DOBJ_HIDDEN);
            }
        }
    }
    /* Texture animations (eyes, mouths): the frames the game asked of the costume's list. */
    for (i = 0; i < s->tobjs.n_costume_tobjs && i < fp->tobj_list.n_costume_tobjs; i++) {
        HSD_TObj* from = fp->tobj_list.costume_tobjs[i];
        HSD_TObj* to = s->tobjs.costume_tobjs[i];
        if (from != NULL && to != NULL && from->aobj != NULL && to->aobj != NULL) {
            HSD_AObjReqAnim(to->aobj, from->aobj->curr_frame);
            HSD_TObjAnim(to);
        }
    }
    *HSD_RandSeedPtr = seed;
}

/* Around the fighter's draw (ftDrawCommon_80080E18), after the costume's bone matrices are set up for
 * gameplay: the skin's model takes the costume's place until mu_skin_draw_end. */
const char* mu_test_getenv(const char* name);

/* MELEE_TEST_SKIN_STAGE (tests only): "create" builds the skin's model and never poses or draws it,
 * "pose" also poses it but draws the costume; unset is the whole path. */
static int skin_test_stage(void)
{
    static int stage = -1;
    if (stage < 0) {
        const char* v = mu_test_getenv("MELEE_TEST_SKIN_STAGE");
        stage = v == NULL ? 2 : strcmp(v, "create") == 0 ? 0 : strcmp(v, "pose") == 0 ? 1 : 2;
    }
    return stage;
}

void mu_skin_draw_begin(HSD_GObj* gobj)
{
    Fighter* fp = GET_FIGHTER(gobj);
    MuSkinFighter* s = skin_fighter_of(fp);
    if (s == NULL || s->drawing || skin_test_stage() == 0) {
        return;
    }
    skin_pose(fp, s, 1);
    if (skin_test_stage() == 1) {
        u32 i;
        for (i = 0; i < s->parts_num; i++) {
            if (s->model[i].joint != NULL) {
                s->model[i].joint->aobj = s->borrowed[i];
            }
            s->borrowed[i] = NULL;
        }
        return;
    }
    /* The costume's model is still displayed, every mesh hidden: displaying a model does more to its
     * bones than set their matrices (each bone's class runs its own display step), and play reads the
     * costume's bones afterwards, so they get exactly what a draw of the costume gives them. Hidden
     * meshes put nothing on the screen. */
    {
        u32 k;
        static u8 hidden[MU_SKIN_DOBJS];
        const u32 n = fp->dobj_list.count < MU_SKIN_DOBJS ? fp->dobj_list.count : MU_SKIN_DOBJS;
        for (k = 0; k < n; k++) {
            HSD_DObj* d = fp->dobj_list.data[k];
            hidden[k] = d != NULL && (d->flags & DOBJ_HIDDEN);
            if (d != NULL) {
                HSD_DObjSetFlags(d, DOBJ_HIDDEN);
            }
        }
        HSD_JObjDispAll(gobj->hsd_obj, NULL, 7, 0);
        for (k = 0; k < n; k++) {
            HSD_DObj* d = fp->dobj_list.data[k];
            if (d != NULL && !hidden[k]) {
                HSD_DObjClearFlags(d, DOBJ_HIDDEN);
            }
        }
    }
    /* Drawing a model can spawn particles from it, and particles draw random numbers: the skin's
     * draw must leave the game's random sequence where the costume's draw leaves it. */
    s->saved_seed = *HSD_RandSeedPtr;
    s->saved_root = gobj->hsd_obj;
    s->saved_parts = fp->parts;
    s->saved_dobjs = fp->dobj_list;
    s->saved_tobjs = fp->tobj_list;
    gobj->hsd_obj = s->root;
    fp->parts = s->parts;
    fp->dobj_list.data = s->dobjs;
    fp->dobj_list.count = s->dobj_count;
    fp->tobj_list = s->tobjs;
    s->drawing = 1;
}

void mu_skin_draw_end(HSD_GObj* gobj)
{
    Fighter* fp = GET_FIGHTER(gobj);
    MuSkinFighter* s = skin_fighter_of(fp);
    u32 i;
    if (s == NULL || !s->drawing) {
        return;
    }
    s->tobjs = fp->tobj_list;
    /* The draw switched meshes on and off through the parts tables (ftParts_800750C8); a draw of the
     * costume leaves those states on the costume's meshes, so they go back there by number. */
    {
        const u32 n = s->saved_dobjs.count < s->dobj_count ? s->saved_dobjs.count : s->dobj_count;
        for (i = 0; i < n; i++) {
            HSD_DObj* from = s->dobjs[i];
            HSD_DObj* to = s->saved_dobjs.data[i];
            if (from == NULL || to == NULL) continue;
            if (from->flags & DOBJ_HIDDEN) HSD_DObjSetFlags(to, DOBJ_HIDDEN);
            else HSD_DObjClearFlags(to, DOBJ_HIDDEN);
        }
    }
    *HSD_RandSeedPtr = s->saved_seed;
    gobj->hsd_obj = s->saved_root;
    fp->parts = s->saved_parts;
    fp->dobj_list = s->saved_dobjs;
    fp->tobj_list = s->saved_tobjs;
    for (i = 0; i < s->parts_num; i++) {
        if (s->model[i].joint != NULL) {
            s->model[i].joint->aobj = s->borrowed[i];
        }
        s->borrowed[i] = NULL;
    }
    s->drawing = 0;
}

/* The fighter's shadow (lbshadow.c rebuilds its object list every frame from the fighter's model): the
 * skin's model, posed now, so the shadow has the skin's shape. The costume's model otherwise. */
HSD_JObj* mu_skin_shadow_jobj(HSD_GObj* gobj)
{
    Fighter* fp = GET_FIGHTER(gobj);
    MuSkinFighter* s = skin_fighter_of(fp);
    if (s == NULL || s->drawing || skin_test_stage() < 2 || mu_test_getenv("MELEE_TEST_SKIN_NO_SHADOW") != NULL) {
        return gobj->hsd_obj;
    }
    skin_pose(fp, s, 0);
    return s->root;
}

/* MELEE_TEST_SKIN_METAL=<frames> (tests only): player 1's fighter turns metal as a Metal Box makes it
 * (1200 frames, 100 health) once that many engine frames of a match have passed, so a test can show a
 * skin's fighter metal online. Unset: nothing. */
HSD_GObj* Player_GetEntity(s32 slot);
void ftCo_800C8348(HSD_GObj* gobj, int timer, int health);
int atoi(const char*);

void mu_skin_test_frame(void)
{
    static int at = -2, frames;
    HSD_GObj* gobj;
    if (at == -2) {
        const char* v = mu_test_getenv("MELEE_TEST_SKIN_METAL");
        at = v != NULL && *v != '\0' ? atoi(v) : -1;
    }
    if (at < 0) {
        return;
    }
    gobj = Player_GetEntity(0);
    if (gobj == NULL) {
        frames = 0;
        return;
    }
    if (++frames == at) {
        OSReport("skins: test: player 1 turns metal\n");
        ftCo_800C8348(gobj, 1200, 100);
    }
}

/* A stage skin drawn over the original stage online (host stage_graft.h overlay_visuals) hangs each
 * skin model's copy after the original model's root: under the model's parent, which the stage
 * animates every frame (Ground_801C1CD0), but outside the root's own tree, which is all that stage
 * code indexes (Ground_801C3FA4) and asks about animations. Its "mu_skin_anim" table gives each copy
 * the skin's own animations: {model, links from the root, roots in the copy, joint animation,
 * material animation, loop}, ended by model 0xFFFFFFFF. The random seed is kept. */
typedef struct DISC_STRUCT MuSkinAnim {
    be_u32 model;
    be_u32 position;
    be_u32 length;
    DISC_PTR(HSD_AnimJoint) joint;
    DISC_PTR(HSD_MatAnimJoint) material;
    be_u32 loop;
} MuSkinAnim;

void mu_stage_skin_anims(HSD_JObj* root, int model)
{
    UnkArchiveStruct* files = grDatFiles_801C6330(model);
    const MuSkinAnim* t;
    u32 seed;
    int guard;
    if (root == NULL || files == NULL || files->unk0 == NULL) {
        return;
    }
    t = HSD_ArchiveGetPublicAddress(files->unk0, "mu_skin_anim");
    if (t == NULL) {
        return;
    }
    seed = *HSD_RandSeedPtr;
    for (guard = 0; guard < 256 && BEV(t->model) != 0xFFFFFFFFu; t++, guard++) {
        HSD_JObj* j = root;
        HSD_AnimJoint* aj = DP(t->joint);
        HSD_MatAnimJoint* ma = DP(t->material);
        u32 k;
        if (BEV(t->model) != (u32) model) {
            continue;
        }
        for (k = 0; k < BEV(t->position) && j != NULL; k++) {
            j = j->next;
        }
        for (k = 0; k < BEV(t->length) && j != NULL; k++) {
            HSD_JObjAddAnimAll(j, aj, ma, NULL);
            HSD_JObjReqAnimAll(j, 0.0f);
            /* Always looped: the stage code restarts its own scenery animations (or loops them by the
             * model's flag); nothing restarts the copies', which would otherwise stop at their end. */
            grAnime_801C752C(j, 1, 0x77A4, HSD_AObjSetFlags, 3, 0x20000000);
            j = j->next;
            aj = aj != NULL ? DP(aj->next) : NULL;
            ma = ma != NULL ? DP(ma->next) : NULL;
        }
    }
    *HSD_RandSeedPtr = seed;
}
