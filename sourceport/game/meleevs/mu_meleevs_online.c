/* MeleeVS, native build: an online Tag match (each human brings one CPU assist). Setup comes from the Friends room
 * once it carries the mode; until then MELEE_MELEEVS_ASSISTS stands in. */
#include <melee/gm/types.h>
#include <melee/mod/tag_assist.h>
#include "mu_meleevs_priv.h"

char* getenv(const char* name);
int sscanf(const char* s, const char* fmt, ...);

static int s_online; /* an online Tag match is set up (mu_meleevs_online_start) */

int mu_meleevs_is_online(void)
{
    return s_online;
}

/* Online solo vs solo Tag: each human brings one CPU assist. Both machines hold the same two picks
 * (the room's setup), so the start data they derive
 * matches without sending the whole struct. */
#include <melee/mn/types.h>
#include "mu_meleevs.h"

static struct { int set, ckind, color; } s_assist[2];

void mu_meleevs_online_set_assist(int side, int ckind, int color)
{
    if (side < 0 || side > 1) {
        return;
    }
    s_assist[side].set = 1;
    s_assist[side].ckind = ckind;
    s_assist[side].color = color;
}

void mu_meleevs_online_clear(void)
{
    s_assist[0].set = s_assist[1].set = 0;
    if (s_online) {
        s_online = 0;
        TagAssist_LeaveTagBattle();
    }
}

/* shortcut: MELEE_MELEEVS_ASSISTS="<kind>:<color>,<kind>:<color>" stands in for the Friends room's setup. */
static void env_assists(void)
{
    const char* v = getenv("MELEE_MELEEVS_ASSISTS");
    int k0, c0, k1, c1;
    if (v != NULL && !s_assist[0].set && sscanf(v, "%d:%d,%d:%d", &k0, &c0, &k1, &c1) == 4) {
        mu_meleevs_online_set_assist(0, k0, c0);
        mu_meleevs_online_set_assist(1, k1, c1);
    }
}

int mu_meleevs_online_assist(int slot, int* ckind, int* color)
{
    if (!s_online || slot < 2 || slot > 3 || !s_assist[slot - 2].set) { /* a Friends room's CPUs are in the block */
        return 0;
    }
    *ckind = s_assist[slot - 2].ckind;
    *color = s_assist[slot - 2].color;
    return 1;
}

int mu_meleevs_lobby_abi(void); /* mu_online_abi.c: the Friends room's frozen setup is MeleeVS */

/* A Friends room's MeleeVS match: the room froze 2 people and their 2 CPU assists, teams on, one of each per
 * team, and the host wrote that block on every machine (yougame_lobby_setup.h). Only Tag Battle goes on. */
static int lobby_start(StartMeleeData* start)
{
    int i, humans = 0, cpus = 0;
    if (!start->rules.is_teams) {
        return 0;
    }
    for (i = 0; i < 4; i++) {
        if (start->players[i].slot_type == Gm_PKind_Human) humans++;
        else if (start->players[i].slot_type == Gm_PKind_Cpu) cpus++;
    }
    if (humans != 2 || cpus != 2) {
        return 0;
    }
    if (!s_online) {
        s_online = 1;
        TagAssist_EnterForcedOn();
    }
    for (i = 0; i < 4; i++) {
        TagAssist_CssSyncPortTeam(i, start->players[i].slot_type == Gm_PKind_NA ? 2 : (unsigned char) start->players[i].team);
    }
    return 1;
}

int mu_meleevs_online_start(StartMeleeData* start)
{
    int side;
    /* Every online match passes here: one that is not a Tag match leaves no Tag state from the last. */
    if (mu_meleevs_lobby_abi()) {
        if (lobby_start(start)) {
            return 1;
        }
        mu_meleevs_online_clear();
        return 0;
    }
    if (mu_meleevs_tag_env() == 0) { /* shortcut: MELEE_MELEEVS_TAG + MELEE_MELEEVS_ASSISTS, solo vs solo by env */
        mu_meleevs_online_clear();
        return 0;
    }
    env_assists();
    if (!s_assist[0].set || !s_assist[1].set || start->players[0].slot_type != Gm_PKind_Human ||
        start->players[1].slot_type != Gm_PKind_Human) {
        return 0;
    }
    start->rules.is_teams = 1;
    for (side = 0; side < 2; side++) {
        PlayerInitData* human = &start->players[side];
        PlayerInitData* cpu = &start->players[2 + side];
        *cpu = *human;
        cpu->slot_type = Gm_PKind_Cpu;
        cpu->slot = (u8) (2 + side);
        cpu->ckind = (s8) s_assist[side].ckind;
        cpu->color = (u8) s_assist[side].color;
        cpu->cpu_kind = 4;
        cpu->cpu_level = 9;
        cpu->nametag = 0;
        human->team = (u8) side;
        cpu->team = (u8) side;
    }
    if (!s_online) {
        s_online = 1;
        TagAssist_EnterForcedOn();
    }
    for (side = 0; side < 4; side++) {
        TagAssist_CssSyncPortTeam(side, (unsigned char) start->players[side].team);
    }
    return 1;
}

/* Squad's replay marker (op 8, any nonzero value): the host then neither saves nor spectates this
 * match, since a recording holds the 1v1 start data and not the assists or the tag swaps. The host
 * clears it when the recording starts; Squad announces every other match itself. */
#if MU_SQUAD
#include <mu_squad_wire.h>
int mu_slippi_command(u8 command, const u8* payload, unsigned int size, u8* response, unsigned int capacity,
                      unsigned int* got);
#endif
void mu_meleevs_announce_no_replay(void)
{
#if MU_SQUAD
    u8 marker[2];
    marker[0] = MU_SQUAD_OP_REPLAY_MATCH;
    marker[1] = 1;
    mu_slippi_command(MU_SQUAD_COMMAND, marker, sizeof marker, NULL, 0, NULL);
#endif
}

/* Online: only an online Tag match (leave a Squad match's own marker alone). */
void mu_meleevs_online_announce_replay(void)
{
    if (s_online) {
        mu_meleevs_announce_no_replay();
    }
}
