/* MeleeVS Tag Battle, native build: what the game's shims call (mu_meleevs.c). */
#ifndef MU_MELEEVS_H
#define MU_MELEEVS_H
#if MU_MELEEVS
#include <melee/gm/types.h>

/* The CPU assist `side` (0 or 1: the human on port 1 or 2) brings to an online solo vs solo Tag match.
 * The lock-in message will call this once both sides' picks are exchanged; until then
 * MELEE_MELEEVS_ASSISTS=<kind>:<color>,<kind>:<color> (the same on both machines) stands in. */
void mu_meleevs_online_set_assist(int side, int ckind, int color);
void mu_meleevs_online_clear(void);

/* Turns the negotiated 1v1 start data into the Tag match: teams on, each human with a CPU assist on
 * the same team in slot 2 or 3. Idempotent and derived only from the exchanged setup, so both machines
 * get the same result. Call after every import of the match's game info. Returns whether it applied. */
int mu_meleevs_online_start(StartMeleeData* start);

/* The assist in `slot` (2 or 3) of the match set up by mu_meleevs_online_start, for the preload. */
int mu_meleevs_online_assist(int slot, int* ckind, int* color);

/* Once per online match, just before it is recorded: this match cannot be played back from a replay. */
void mu_meleevs_online_announce_replay(void);
#endif
#endif
