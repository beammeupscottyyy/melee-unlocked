/* MeleeVS native host side: what its three files share (mu_meleevs.c, mu_meleevs_css.c, mu_meleevs_online.c). */
#ifndef MU_MELEEVS_PRIV_H
#define MU_MELEEVS_PRIV_H
int mu_meleevs_tag_env(void);    /* first character of MELEE_MELEEVS_TAG, 0 if unset (read once) */
int mu_meleevs_offline(void);    /* no network match, online menu or replay */
void mu_meleevs_announce_no_replay(void); /* this match keeps no replay (Squad's marker, the host skips it) */
int mu_meleevs_is_online(void);  /* an online Tag match is set up (mu_meleevs_online_start) */
#endif
