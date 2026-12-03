/* The online menu's Lobbies page, included at the end of mu_slippi_menu.c (it shares that file's state).
 *
 * Owner 11-29: "lobbies and all the rooms need to be the main focus", on the menu's own plates ("1:1, native").
 * YouGame's Friends row opens it (under the launcher, YouGame signed in). Its rows are the menu's own rows: the
 * lobbies (a friend's first, then the public ones the board lists, at most four), then the Friends row itself,
 * labelled "Create a lobby", which does what the Friends row always did. Each lobby's label is the menu's label
 * image, lettered at run time with the game's font (host CMD_YOUGAME_MENU 0x61); the description line under it
 * is the lobby's mode, seats and players (0x60). A on a lobby: the host opens the YouGame Friends select and its
 * Lobby goes to that one (0x62). B: back to YouGame's page on the Friends row. Z does nothing here. The list is
 * asked again every two seconds; when it changes, the page is shown again with the cursor kept. */

#include "mu_menu_label_art.h"
#define MU_LOBBIES_PAGE 0   /* the X page of lobbies (off with the runtime kLobbyOn) */
#include <dolphin/mtx.h>
enum { LOBBY_ROWS = 4 };
static void lobby_flat_reset(void);
static unsigned char lobby_art[LOBBY_ROWS + 1][MU_LABEL_BYTES] __attribute__((aligned(32)));
static int lobby_art_ok[LOBBY_ROWS + 1];
static char lobby_name[LOBBY_ROWS][24], lobby_line[LOBBY_ROWS][48];
static int lobby_frames, lobby_pick_frames;
static unsigned char lobby_kind[LOBBY_ROWS], lobby_have[LOBBY_ROWS], lobby_size[LOBBY_ROWS];
static MainMenuData* lobby_data;   /* the menu the page last drew on (put back as it was when the page closes) */
static void r1_fetch(void);
static void lobby_panel_unfold(void);
static void r1_free(void);
static void r1_frame(int row);
static int lobby_style(void);
static int lobby_party_focus = -1;   /* the party's "+" under the cursor (lobby_think), -1 on the list */

const unsigned char* mu_lobby_page_art(int index)   /* mu_menu_label.c: rows 0-3, 4 the Create row */
{
    if (!lobby_page || index < 0 || index > LOBBY_ROWS || !lobby_art_ok[index]) return NULL;
    return lobby_art[index];
}

static void lobby_label(int index, u8 row)
{
    int half;
    lobby_art_ok[index] = 0;
    if (row != 0xFF && lobby_style() == 0) {   /* R1: the plate bare, its name drawn as text (r1_frame), lined up */
        memset(lobby_art[index], 0, MU_LABEL_BYTES);
        lobby_art_ok[index] = 1;
        return;
    }
    for (half = 0; half < 2; ++half) {
        u8 ask[4] = { 0x61, row, (u8) half, 0 };
        unsigned int got = 0;
        int result;
        if (row != 0xFF && lobby_style() == 0) { extern float r1_margin(void); ask[3] = (u8) r1_margin(); }
        result = mu_slippi_cmd(CMD_YOUGAME_MENU, ask, ask[3] ? 4 : 3, lobby_art[index] + half * (MU_LABEL_BYTES / 2), MU_LABEL_BYTES / 2, &got);
        if (result != 0 || got != MU_LABEL_BYTES / 2) {
            OSReport("online menu: Lobbies page: row %d's label did not come (%d, %u bytes)\n", (int) row, result, got);
            return;
        }
    }
    lobby_art_ok[index] = 1;
}

/* The list again; 1 when what the page shows changed. */
static int lobby_fetch(void)
{
    static unsigned char buf[4 + LOBBY_ROWS * 75];
    char names[LOBBY_ROWS][24];
    u8 op = 0x60;
    unsigned int got = 0;
    int n, i, changed;
    if (mu_slippi_cmd(CMD_YOUGAME_MENU, &op, 1, buf, sizeof buf, &got) != 0 || got < 3) return 0;
    n = buf[0] > LOBBY_ROWS ? LOBBY_ROWS : buf[0];
    if (got < 3u + (unsigned) n * 75u) return 0;
    memset(names, 0, sizeof names);
    for (i = 0; i < n; ++i) {
        const unsigned char* r = buf + 3 + i * 75;
        memcpy(names[i], r + 3, 23);
        lobby_kind[i] = r[2];
        lobby_have[i] = r[0];
        lobby_size[i] = r[1];
        memcpy(lobby_line[i], r + 27, 47);
        lobby_line[i][47] = 0;
    }
    changed = n != lobby_n || memcmp(names, lobby_name, sizeof names) != 0;
    memcpy(lobby_name, names, sizeof names);
    lobby_n = n;
    if (changed) {
        for (i = 0; i < n; ++i) lobby_label(i, (u8) i);
        lobby_label(LOBBY_ROWS, 0xFF);
        OSReport("online menu: Lobbies page: %d lobbies\n", n);
    }
    r1_fetch();   /* the seats, the party and the friends: they change without the names changing */
    return changed;
}

static void lobbies_page_close(void)
{
    u8 op = 0x63;
    if (!lobby_page) return;
    lobby_desc_free();
    if (lobby_data != NULL) {
        int i;
        for (i = 0; i < 8; ++i) {
            HSD_JObj* slot = lobby_data->tree[4 + mn_80229A04(MENU_KIND_8, i)];
            if (slot == NULL) continue;
            slot->flags &= ~JOBJ_USER_DEF_MTX;
            HSD_JObjSetMtxDirty(slot);
        }
        lobby_data = NULL;
    }
    lobby_panel_unfold();
    lobby_page = 0;
    lobby_party_focus = -1;
    lobby_flat_reset();
    lobby_n = 0;
    memset(lobby_name, 0, sizeof lobby_name);
    mu_slippi_cmd(CMD_YOUGAME_MENU, &op, 1, NULL, 0, NULL);
}

static const char* lobby_row_words(int option)
{
    if (!lobby_page) return NULL;
    if (option >= MU_SLP_OPT_LOBBY0 && option < MU_SLP_OPT_LOBBY0 + lobby_n)
        return lobby_style() == 0 ? "A: Join     X: Create a lobby     Right: Invite friends" : lobby_line[option - MU_SLP_OPT_LOBBY0];
    if (option == MU_SLP_OPT_FRIENDS && lobby_style() == 0) return "A: Create a lobby     Right: Invite friends";
    if (option == MU_SLP_OPT_FRIENDS) return lobby_n ? "Make your own lobby." : "No lobbies yet. Make your own.";
    return NULL;
}

/* The party's open places ("+") take the cursor (owner 11-30: "select the party and + buttons to invite my friends"):
 * Right from the list moves onto the first "+", Left and Right step between them, Left from the first or B goes back
 * to the list, A invites: the Create path (the Friends lobby, whose YouGame picker invites them). -1: on the list. */
static int r1_party_open(void);
static void lobby_party_focus_set(int focus)
{
    extern int r1_dirty_mark(void);
    lobby_party_focus = focus;
    r1_dirty_mark();
    OSReport("online menu: Lobbies page: party cursor %d\n", focus);
}

/* From the menu's input, before everything else; 1 when this frame was the page's. */
static int lobby_think(HSD_GObj* gp, u32 buttons)
{
    const int row = mn_804A04F0.hovered_selection;
    int row_create = 0;
    {   /* MELEE_TEST_LP_PRESS=<frames>:<keys> (hidden runs): after the page has shown that many frames, one key a
         * frame: R right, L left, A confirm, B back, U up, D down. */
        static int test_at = -1, test_frames;
        static const char* test_keys;
        if (lobby_page && test_at != -2) {
            if (test_at == -1) {
                const char* v = mu_test_getenv("MELEE_TEST_LP_PRESS");
                test_at = -2;
                if (v != NULL) { test_at = 0; for (; *v >= '0' && *v <= '9'; ++v) test_at = test_at * 10 + (*v - '0'); test_keys = *v == ':' ? v + 1 : ""; }
            }
            if (test_at >= 0 && ++test_frames >= test_at && (test_frames - test_at) % 20 == 0 && test_keys != NULL && *test_keys) {
                const char k = *test_keys++;
                buttons = k == 'R' ? MenuInput_Right : k == 'L' ? MenuInput_Left : k == 'A' ? MenuInput_Confirm :
                          k == 'B' ? MenuInput_Back : k == 'U' ? MenuInput_Up : k == 'D' ? MenuInput_Down : 0;
                OSReport("online menu: test: Lobbies page key %c\n", k);
            }
        }
    }
    if (lobby_page && lobby_party_focus >= 0 && mn_804A04F0.cur_menu == MENU_KIND_8) {
        const int open = r1_party_open();
        if (open <= 0) { lobby_party_focus_set(-1); return 1; }
        if (lobby_party_focus >= open) lobby_party_focus_set(open - 1);
        if ((buttons & MenuInput_Back) || ((buttons & MenuInput_Left) && lobby_party_focus == 0)) {
            lobby_party_focus_set(-1);
            sfxBack();
            return 1;
        }
        if (buttons & MenuInput_Left) { lobby_party_focus_set(lobby_party_focus - 1); sfxMove(); return 1; }
        if (buttons & MenuInput_Right) { if (lobby_party_focus + 1 < open) { lobby_party_focus_set(lobby_party_focus + 1); sfxMove(); } return 1; }
        if ((buttons & MenuInput_Confirm) && mn_804D6BC8.cooldown == 0) {
            /* The party's "+": the YouGame Friends select by code (host 0x6A), this player's lobby open on their code */
            u8 op = 0x6A, ok = 0;
            unsigned int got = 0;
            OSReport("online menu: Lobbies page: invite from the party\n");
            lobby_party_focus = -1;
            mu_slippi_cmd(CMD_YOUGAME_MENU, &op, 1, &ok, 1, &got);
            mn_804D6BC8.cooldown = 30;
            if (got == 1 && ok) { sfxForward(); pages_notice_show("Opening your lobby..."); lobby_pick_frames = 1; }
            else sfxBack();
            return 1;
        } else {
            return 1;   /* up, down and the rest stay on the party */
        }
    } else if (lobby_page && (buttons & MenuInput_Right) && !(buttons & (MenuInput_Confirm | MenuInput_Back)) &&
               mn_804A04F0.cur_menu == MENU_KIND_8 && lobby_style() == 0 && r1_party_open() > 0) {
        lobby_party_focus_set(0);
        sfxMove();
        return 1;
    }
    (void) gp;
    if (!lobby_page) {
        /* X on the Friends row (owner 12-01: Friends is YouGame Friends again, as it was; the lobbies are their own page) */
        /* Off with the Lobby (owner 12-01: back to YouGame Friends by code, no lobby system): set to 1 to bring it back. */
        if (MU_LOBBIES_PAGE && (buttons & MenuInput_XButton) && mn_804A04F0.cur_menu == MENU_KIND_8 && split_layout() && !slippi_submenu &&
            mu_slippi_menu_option(row) == MU_SLP_OPT_FRIENDS && (yg_flags & YG_ROWS_OPEN) && !split_friends() &&
            mn_804D6BC8.cooldown == 0) {
            lobby_page = 1;
            lobby_flat_reset();
            lobby_n = -1;
            lobby_fetch();
            lobby_frames = 0;
            mu_mnmain_install_online_menu();
            mn_804D6BC8.cooldown = 5;
            sfxForward();
            mn_80229894(MENU_KIND_8, 0, 1);
            slp.force_clear = 1;
            OSReport("online menu: Friends opens the Lobbies page\n");
            return 1;
        }
        return 0;
    }
    if (mn_804A04F0.cur_menu != MENU_KIND_8) { lobbies_page_close(); return 0; }   /* left the menu some other way */
    pages_flip_pending = 0;   /* no page turn here */
    if (buttons & MenuInput_Back) {
        lobbies_page_close();
        mu_mnmain_install_online_menu();
        mn_804D6BC8.cooldown = 5;
        sfxBack();
        mn_80229894(MENU_KIND_8, mu_online_menu_row(pages(), 0, MU_SLP_OPT_FRIENDS), 3);
        slp.force_clear = 1;
        return 1;
    }
    if (!row_create && (buttons & MenuInput_XButton) && mn_804D6BC8.cooldown == 0) buttons = MenuInput_Confirm, row_create = 1;
    if (buttons & MenuInput_Confirm) {
        const int option = row_create ? MU_SLP_OPT_FRIENDS : mu_slippi_menu_option(row);
        if (option >= MU_SLP_OPT_LOBBY0 && option < MU_SLP_OPT_LOBBY0 + lobby_n) {
            u8 ask[2] = { 0x62, (u8) row }, ok = 0;
            unsigned int got = 0;
            mu_slippi_cmd(CMD_YOUGAME_MENU, ask, 2, &ok, 1, &got);
            mn_804D6BC8.cooldown = 30;
            if (got == 1 && ok) { sfxForward(); pages_notice_show("Joining the lobby..."); lobby_pick_frames = 1; }
            else sfxBack();
            return 1;
        }
        if (option == MU_SLP_OPT_FRIENDS) {
            /* Create a lobby: YouGame's page is put back (the cursor on Friends) and the Friends row is confirmed there
             * by the menu's own one-shot confirm (auto_slot), so its path runs on its own page's rows as it always did. */
            const int friends = mu_online_menu_row(pages(), 0, MU_SLP_OPT_FRIENDS);
            lobbies_page_close();
            mu_mnmain_install_online_menu();
            mn_804D6BC8.cooldown = 5;
            sfxForward();
            mn_80229894(MENU_KIND_8, friends, 1);
            slp.force_clear = 1;
            auto_slot = friends;
            OSReport("online menu: Lobbies page: Create a lobby (the Friends row on YouGame's page)\n");
            return 1;
        }
        return 0;
    }
    if (++lobby_frames % 120 == 0 && lobby_fetch()) {
        const int keep = row < mu_slippi_menu_count() ? row : mu_slippi_menu_count() - 1;
        mu_mnmain_install_online_menu();
        mn_80229894(MENU_KIND_8, keep, 1);
        slp.force_clear = 1;
    }
    return 0;
}

/* Tests (hidden runs): MELEE_TEST_LOBBY_PAGE=<frames> presses the Friends row that many frames after the menu opens. */
static int lobby_test_press(void)
{
    static int frames, done;
    const char* v = mu_test_getenv("MELEE_TEST_LOBBY_PAGE");
    int at = 0;
    if (done || v == NULL) return 0;
    for (; *v >= '0' && *v <= '9'; ++v) at = at * 10 + (*v - '0');
    if (mn_804A04F0.cur_menu != MENU_KIND_8 || lobby_page) return 0;
    if (++frames < at) return 0;
    done = 1;
    mn_804A04F0.hovered_selection = (u8) mu_online_menu_row(pages(), 0, MU_SLP_OPT_FRIENDS);
    OSReport("online menu: test: Friends pressed for the Lobbies page\n");
    return 1;
}

/* The page's description line, in the bar where the menu's own description is (mnmain.c mn_80229A7C makes that one
 * at -9.5, 9.1, a 364.68 x 38.39 box, letters 0.0521): the same text system and size, centred, the menu's own
 * description hidden while the page shows. A row's native words can't carry it (the first row's stream has none). */
static int lobby_desc_row = -1;
static void card_free(void);
static void card_frame(int row);
static void lobby_rows_place(MainMenuData* data);
static void flat_rows(MainMenuData* data, int friends);
/* A part of the menu's panel put away while the page shows: its matrix the page's own, of no size (the panel's
 * animation sets its hidden flag and its scale every frame, never a matrix the joint owns). Put back on close. */
enum { LOBBY_FOLDS = 40 };
static HSD_JObj* lobby_folded[LOBBY_FOLDS];
static int lobby_folds;
static void lobby_panel_fold(HSD_JObj* j)
{
    int i;
    for (i = 0; i < lobby_folds && lobby_folded[i] != j; ++i) {}
    if (i == lobby_folds) { if (lobby_folds == LOBBY_FOLDS) return; lobby_folded[lobby_folds++] = j; }
    PSMTXScale(j->mtx, 0.0f, 0.0f, 0.0f);
    j->flags |= JOBJ_USER_DEF_MTX;
    HSD_JObjSetMtxDirty(j);
}
static void lobby_panel_unfold(void)
{
    int i;
    for (i = 0; i < lobby_folds; ++i) {
        lobby_folded[i]->flags &= ~JOBJ_USER_DEF_MTX;
        HSD_JObjSetMtxDirty(lobby_folded[i]);
    }
    lobby_folds = 0;
}
static void lobby_desc_free(void)
{
    card_free();
    r1_free();
    if (lobby_desc_text != NULL) HSD_SisLib_803A5CC4(lobby_desc_text);
    lobby_desc_text = NULL;
    lobby_desc_row = -1;
}
static void lobby_desc_frame(MainMenuData* data, int row)
{
    const char* words;
    if (!lobby_page) { lobby_desc_free(); return; }
    if (data->description != NULL) data->description->hidden = 1;
    lobby_data = data;
    {   /* MELEE_TEST_LP_PHIDE=<from>,<to> (hidden runs): hide the panel's nodes from..to to find its glass card */
        extern HSD_GObj* mu_menu_panel;
        const char* s = mu_test_getenv("MELEE_TEST_LP_PHIDE");
        if (s != NULL && mu_menu_panel != NULL && mu_menu_panel->hsd_obj != NULL) {
            int from = 0, to = 0, i;
            while (*s >= '0' && *s <= '9') from = from * 10 + (*s++ - '0');
            if (*s == ',') { ++s; while (*s >= '0' && *s <= '9') to = to * 10 + (*s++ - '0'); } else to = from;
            for (i = from; i <= to; ++i) {
                HSD_JObj* j = NULL;
                lb_80011E24((HSD_JObj*) mu_menu_panel->hsd_obj, &j, i, -1);
                if (j != NULL) lobby_panel_fold(j);
            }
        }
    }
    if (lobby_style() == 0) {
        if (data->tree[14] != NULL) lobby_panel_fold(data->tree[14]);   /* the glass card: R1 has none */
        {   /* and the card's "NEXT SCREEN" frame: the panel's node 59 (found by folding the panel's nodes, hidden runs) */
            extern HSD_GObj* mu_menu_panel;
            HSD_JObj* frame = NULL;
            if (mu_menu_panel != NULL && mu_menu_panel->hsd_obj != NULL) lb_80011E24((HSD_JObj*) mu_menu_panel->hsd_obj, &frame, 59, -1);
            if (frame != NULL) lobby_panel_fold(frame);
        }
        r1_frame(row);
    } else {
        card_frame(row);
    }
    lobby_rows_place(data);
    if (lobby_desc_text != NULL && row + (lobby_party_focus + 1) * 256 == lobby_desc_row) return;
    if (lobby_desc_row >= 0 && (lobby_desc_row & 255) != row) lobby_desc_free();   /* another row: as before */
    if (lobby_desc_text != NULL) HSD_SisLib_803A5CC4(lobby_desc_text);
    lobby_desc_text = NULL;
    words = lobby_party_focus >= 0 ? "A: Invite friends     B: Back to the lobbies" : lobby_row_words(mu_slippi_menu_option(row));
    if (words == NULL) return;
    lobby_desc_text = HSD_SisLib_803A6754(0, mn_804D6BB4);
    if (lobby_desc_text == NULL) return;
    lobby_desc_text->pos_x = -9.5f;
    lobby_desc_text->pos_y = 9.1f;
    lobby_desc_text->pos_z = 17.0f;
    lobby_desc_text->box_size_x = 364.68332f;
    lobby_desc_text->box_size_y = 38.38772f;
    lobby_desc_text->font_size.x = 0.0521f;
    lobby_desc_text->font_size.y = 0.0521f;
    {
        /* The native help stream's 0x0E scale (mnmain.c's rogue description does the same). Tests may move it:
         * MELEE_TEST_LP_DESC=<alignment>,<x>,<y>,<x scale>,<y scale> (hidden runs, to match the native line). */
        float v[5] = { 1.0f, 182.34f, -14.0f, 0.55f, 0.5f };   /* centred in the bar (swept against the native line) */
        const char* s = mu_test_getenv("MELEE_TEST_LP_DESC");
        int k = 0;
        while (s != NULL && *s && k < 5) {
            float sign = 1.0f, whole = 0.0f, frac = 0.0f, div = 1.0f;
            if (*s == '-') { sign = -1.0f; ++s; }
            while (*s >= '0' && *s <= '9') whole = whole * 10.0f + (float) (*s++ - '0');
            if (*s == '.') { ++s; while (*s >= '0' && *s <= '9') { frac = frac * 10.0f + (float) (*s++ - '0'); div *= 10.0f; } }
            v[k++] = sign * (whole + frac / div);
            if (*s == ',') ++s; else break;
        }
        lobby_desc_text->default_kerning = 1;
        lobby_desc_text->default_alignment = (u8) v[0];
        if (lobby_style() == 0 && !mu_test_getenv("MELEE_TEST_LP_DESC")) { v[3] = 0.33f; v[4] = 0.4f; }   /* R1: the controls in the bar */
        lobby_desc_text->x34.x = v[3];
        lobby_desc_text->x34.y = v[4];
        HSD_SisLib_803A6B98(lobby_desc_text, v[1], v[2], words);
    }
    lobby_desc_row = row + (lobby_party_focus + 1) * 256;
}

/* ---- the card (owner's pick R8): the hovered lobby on the online menu's own glass card, right of the plates. Its
 * name, mode and seats, the seats' fighters as the game's own stock icons (the disc's HUD file, through the host:
 * CMD_YOUGAME_MENU 0x64 and 0x65), its rules and the party, in the game's text system (the description's letters).
 * The icons are drawn in the text's render callback, as the Pro AI's name tag draws its robot (mu_pro_tag_robot.c). */
#include <dolphin/gx.h>
enum { CARD_SEATS = 8, CARD_PARTY = 8, CARD_ICON = 24 };   /* a party of up to 8 (owner 11-29), as an Arena room */
static unsigned char card_icon[26][CARD_ICON * CARD_ICON * 4] __attribute__((aligned(32)));
static signed char card_icon_state[26];   /* 0 not asked, 1 here, -1 none on this disc */
static struct {
    char name[24], mode[32], rules[32];
    int seats, party;
    u8 seat_char[CARD_SEATS], party_char[CARD_PARTY];
    char seat_name[CARD_SEATS][16], party_name[CARD_PARTY][16];
} card;
static HSD_Text* card_text;
static int card_row = -1;
/* Where things go (MELEE_TEST_LP_CARD overrides in hidden runs): the card's top-left in menu units, the letters' size,
 * the line step and the name indent in letter units, the icon side in menu units, the letters' x and y scale. */
static float card_k[8] = { 7.3f, -5.6f, 0.036f, 25.0f, 1.0f, 36.0f, 0.55f, 0.5f };   /* fitted to the card from captures */

static void card_ask_icon(int c)
{
    u8 ask[3] = { 0x65, (u8) c, 0 };
    unsigned int got = 0;
    if (c < 0 || c > 25 || card_icon_state[c]) return;
    card_icon_state[c] = -1;
    if (mu_slippi_cmd(CMD_YOUGAME_MENU, ask, 3, card_icon[c], sizeof card_icon[c], &got) == 0 && got == sizeof card_icon[c])
        card_icon_state[c] = 1;
}

static void card_fetch(int row)
{
    static unsigned char buf[24 + 32 + 32 + 1 + CARD_SEATS * 17 + 1 + CARD_PARTY * 17];
    u8 ask[2] = { 0x64, (u8) row };
    unsigned int got = 0, at;
    int i, n;
    memset(&card, 0, sizeof card);
    if (mu_slippi_cmd(CMD_YOUGAME_MENU, ask, 2, buf, sizeof buf, &got) != 0 || got < 24 + 32 + 32 + 2) return;
    memcpy(card.name, buf, 23); memcpy(card.mode, buf + 24, 31); memcpy(card.rules, buf + 56, 31);
    at = 88;
    n = buf[at++];
    if (n > CARD_SEATS) n = CARD_SEATS;
    for (i = 0; i < n && at + 17 <= got; ++i, at += 17) {
        card.seat_char[i] = buf[at]; memcpy(card.seat_name[i], buf + at + 1, 15);
        card_ask_icon(card.seat_char[i]);
    }
    card.seats = i;
    if (at < got) {
        n = buf[at++];
        if (n > CARD_PARTY) n = CARD_PARTY;
        for (i = 0; i < n && at + 17 <= got; ++i, at += 17) {
            card.party_char[i] = buf[at]; memcpy(card.party_name[i], buf + at + 1, 15);
            card_ask_icon(card.party_char[i]);
        }
        card.party = i;
    }
}

static void card_quad(int c, float x, float y, float side, float z)
{
    static const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    const GXColor white = { 255, 255, 255, 255 };
    GXTexObj tex;
    int i;
    if (c < 0 || c > 25 || card_icon_state[c] != 1) return;
    GXInitTexObj(&tex, (void*) card_icon[c], CARD_ICON, CARD_ICON, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GXInitTexObjLOD(&tex, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GXLoadTexObj(&tex, GX_TEXMAP0);
    GXSetTevColor(GX_TEVREG0, white);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO);
    GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    for (i = 0; i < 4; i++) {
        GXPosition3f32(x + uv[i][0] * side, -(y + uv[i][1] * side), z);
        GXTexCoord2f32(uv[i][0], uv[i][1]);
    }
    GXEnd();
}

/* A text line's top in menu units: the card's top plus `line` steps (letter units times the letter size). */
static float card_line_y(float line) { return card_k[1] + line * card_k[3] * card_k[2]; }

/* The text's render callback: the seats' and the party's icons, beside the text's own lines. */
static void card_icons_draw(void* object)
{
    HSD_GObj* gobj = object;
    HSD_Text* text = gobj != NULL ? gobj->user_data : NULL;
    const float side = card_k[4];
    int i;
    if (text == NULL || !lobby_page) return;
    for (i = 0; i < card.seats; ++i)
        card_quad(card.seat_char[i], card_k[0], card_line_y(2.6f + i * 1.35f) - side * 0.05f, side, text->pos_z);
    for (i = 0; i < card.party; ++i)
        card_quad(card.party_char[i], card_k[0] + i * (side + 0.2f), card_line_y(2.6f + 4 * 1.35f + 2.15f), side, text->pos_z);
}

static void card_free(void)
{
    if (card_text != NULL) HSD_SisLib_803A5CC4(card_text);
    card_text = NULL;
    card_row = -1;
}

static void card_frame(int row)
{
    const int option = mu_slippi_menu_option(row);
    static GXColor title_ink = { 255, 255, 255, 255 }, dim = { 200, 232, 240, 255 }, open_ink = { 150, 190, 200, 255 };
    float step, indent, y;
    int i, id;
    if (!lobby_page || option < MU_SLP_OPT_LOBBY0 || option >= MU_SLP_OPT_LOBBY0 + lobby_n) { card_free(); return; }
    if (card_text != NULL && row == card_row) return;
    card_free();
    card_fetch(row);
    {   /* MELEE_TEST_LP_CARD=<x>,<y>,<size>,<step>,<icon>,<indent>,<sx>,<sy> (hidden runs: to fit the card) */
        const char* s = mu_test_getenv("MELEE_TEST_LP_CARD");
        int k = 0;
        while (s != NULL && *s && k < 8) {
            float sign = 1.0f, whole = 0.0f, frac = 0.0f, div = 1.0f;
            if (*s == '-') { sign = -1.0f; ++s; }
            while (*s >= '0' && *s <= '9') whole = whole * 10.0f + (float) (*s++ - '0');
            if (*s == '.') { ++s; while (*s >= '0' && *s <= '9') { frac = frac * 10.0f + (float) (*s++ - '0'); div *= 10.0f; } }
            card_k[k++] = sign * (whole + frac / div);
            if (*s == ',') ++s; else break;
        }
    }
    card_text = HSD_SisLib_803A6754(0, mn_804D6BB4);
    if (card_text == NULL) return;
    card_text->pos_x = card_k[0];
    card_text->pos_y = card_k[1];
    card_text->pos_z = 17.0f;
    card_text->font_size.x = card_k[2];
    card_text->font_size.y = card_k[2];
    card_text->default_kerning = 1;
    card_text->default_alignment = 0;
    card_text->x34.x = card_k[6];
    card_text->x34.y = card_k[7];
    card_text->render_callback = card_icons_draw;
    step = card_k[3];
    indent = card_k[5];
    y = 0.0f;
    id = HSD_SisLib_803A6B98(card_text, 0.0f, y, card.name);
    HSD_SisLib_803A7548(card_text, id, card_k[6] * 1.3f, card_k[7] * 1.3f);   /* a sub-text's scale replaces the text's own */
    HSD_SisLib_803A74F0(card_text, id, &title_ink);
    y += step * 1.25f;
    id = HSD_SisLib_803A6B98(card_text, 0.0f, y, card.mode);
    HSD_SisLib_803A74F0(card_text, id, &dim);
    y = step * 2.6f;
    for (i = 0; i < card.seats; ++i, y += step * 1.35f) {
        id = HSD_SisLib_803A6B98(card_text, indent, y, card.seat_name[i]);
        if (card.seat_char[i] == 0xFF) HSD_SisLib_803A74F0(card_text, id, &open_ink);
    }
    y = step * (2.6f + 4 * 1.35f);
    if (card.rules[0]) {
        id = HSD_SisLib_803A6B98(card_text, 0.0f, y, card.rules);
        HSD_SisLib_803A74F0(card_text, id, &dim);
    }
    {   /* "Party 2/8": its size out of eight (owner 11-29), the slash as the font's own full-width one (the text
         * encoder drops a plain "/"), left of the icons' row. */
        char count[32];
        int n = 0;
        const char* w = "Party ";
        while (*w) count[n++] = *w++;
        count[n++] = (char) ('0' + (card.party % 10));
        count[n++] = (char) 0x81; count[n++] = (char) 0x5E;
        count[n++] = (char) ('0' + CARD_PARTY);
        count[n] = 0;
        id = HSD_SisLib_803A6B98(card_text, 0.0f, step * (2.6f + 4 * 1.35f + 0.85f), count);
        HSD_SisLib_803A74F0(card_text, id, &dim);
    }
    {   /* The party's open places: two "+" after its members at most (owner 11-29: not all eight, no clutter). */
        const float icon_units = (card_k[4] + 0.2f) / card_k[2];   /* one icon's step, in letter units */
        const int open = card.party < CARD_PARTY ? (CARD_PARTY - card.party < 2 ? CARD_PARTY - card.party : 2) : 0;
        for (i = 0; i < open; ++i) {
            static const char plus[] = { (char) 0x81, (char) 0x7B, 0 };   /* the font's own full-width plus */
            id = HSD_SisLib_803A6B98(card_text, (card.party + i) * icon_units + icon_units * 0.25f, step * (2.6f + 4 * 1.35f + 2.25f), plus);
            HSD_SisLib_803A74F0(card_text, id, &open_ink);
        }
    }
    card_row = row;
}


/* ---- the owner's pick R1 (mock/out2 01, 11-29: "copy exactly the mockup style for everything except the banners"):
 * the lobbies on the game's own plates down the left, "FRIENDS' LOBBIES" over a friend's and "PUBLIC LOBBIES" over
 * the rest, on each plate the host's stock icon left of the name, the seats as small icons and open rings under it,
 * the mode and count on its right; right of them the party ("PARTY 2/8", each member's icon in its port's colour,
 * two "+" places at most) and the friends (icon, name, what they are doing). All in the game's text system and its
 * stock icons; the boxes are plain quads drawn with the icons. Where: the same 1440 x 1080 picture as the rows
 * (flat_k), so a layout knob moves everything together. MELEE_TEST_LP_STYLE=1 is the card (R8) instead. */
enum { R1_FRIENDS = 8 };
static struct {
    u8 host, seat_char[CARD_SEATS];
    int seats, have, size;
    char mode[24], code[4];   /* code: its short code (host 0x69), "" unknown */
} r1_row[LOBBY_ROWS];
static char r1_own_code[4];   /* this player's own lobby's short code */
static struct { u8 who; char name[16], status[16]; } r1_friend[R1_FRIENDS];
static int r1_friends, r1_party;
static u8 r1_party_char[CARD_PARTY];
static char r1_party_name[CARD_PARTY][16];
static HSD_Text *r1_text, *r1_rtext;
static int r1_row_shown = -2, r1_dirty = 1;
/* <px per menu unit>, <picture centre x>, <centre y>, <letters' size>, <label margin texels>, <party x px>, <style> */
/* ..., the mode's right edge in from the plate's right, its top from the row's centre, its letters' size (px) */
/* ..., the name's top from the row's centre (px), the name's and the seats' left from the plate's left (px) */
static float r1_k[16] = { 39.7f, 720.0f, 540.0f, 0.036f, 26.0f, 988.0f, 0.0f, 84.0f, -34.0f, 1.0f, -45.0f, 124.0f, 4.0f, -1.0f, 41.8f, 1.25f };   /* ..., the hovered plate's content size (it grows, as the game's own labels do) */   /* the last: px per unit up and down (measured: 39.7 drifted 11 px over 3 rows) */
static int r1_read;
static float flat_k[5];
static int flat_read;

static void lp_knobs(const char* name, float* k, int n)
{
    const char* s = mu_test_getenv(name);
    int i = 0;
    while (s != NULL && *s && i < n) {
        float sign = 1.0f, whole = 0.0f, frac = 0.0f, div = 1.0f;
        if (*s == '-') { sign = -1.0f; ++s; }
        while (*s >= '0' && *s <= '9') whole = whole * 10.0f + (float) (*s++ - '0');
        if (*s == '.') { ++s; while (*s >= '0' && *s <= '9') { frac = frac * 10.0f + (float) (*s++ - '0'); div *= 10.0f; } }
        if (*s != ',' && *s != 0) break;
        k[i++] = sign * (whole + frac / div);
        if (*s == ',') ++s;
    }
}
static void r1_read_knobs(void)
{
    if (r1_read) return;
    r1_read = 1;
    lp_knobs("MELEE_TEST_LP_R1", r1_k, 16);
    if (!flat_read) { flat_read = 1; lp_knobs("MELEE_TEST_LP_FLAT", flat_k, 5); }
}
static int lobby_style(void) { r1_read_knobs(); return (int) r1_k[6]; }

/* px in the picture to the text's units (y down) */
static float r1_x(float px) { return (px - r1_k[1]) / r1_k[0]; }
static float r1_y(float py) { return (py - r1_k[2]) / r1_k[14]; }
static int r1_friend_rows(void)
{
    int i, f = 0;
    for (i = 0; i < lobby_n; ++i) f += lobby_kind[i] == 0;
    return f;
}
/* a row's centre y in the picture: as flat_rows places it */
static float r1_row_y(int i)
{
    const int f = r1_friend_rows();
    return flat_k[1] + (float) i * flat_k[2] + (f > 0 && i >= f ? flat_k[4] : 0.0f);
}
/* the friends' column top: under the party's rows of four (the members and two open places) */
static int r1_party_shown(void) { return 1; }   /* owner 11-29: the party and friends always shown */
/* A row's content centre: the hovered plate grows downward as the menu selects it, so its content goes down with
 * it, the same margins on every plate (owner 11-29). MELEE_TEST_LP_R1's 13th value moves it. */
static int r1_sel = -1;
static float r1_cy(int i) { return r1_row_y(i) + r1_k[13] + (i == r1_sel ? r1_k[12] : 0.0f); }   /* the plate's body sits below its joint */
static float r1_friends_top(void)
{
    if (!r1_party_shown()) return flat_k[1] - 64.0f;   /* the friends at the top of the column */
    const int open = r1_party < CARD_PARTY ? (CARD_PARTY - r1_party < 2 ? CARD_PARTY - r1_party : 2) : 0;
    return flat_k[1] + (float) ((r1_party + open - 1) / 4) * 64.0f;
}
static int r1_party_open(void) { return r1_party < CARD_PARTY ? (CARD_PARTY - r1_party < 2 ? CARD_PARTY - r1_party : 2) : 0; }
int r1_dirty_mark(void) { r1_dirty = 1; return 0; }
static float r1_plate_left(void) { return flat_k[0] - 303.0f * flat_k[3]; }
static float r1_plate_right(void) { return flat_k[0] + 303.0f * flat_k[3]; }

/* each lobby's seats and the party, through the card's own request (0x64); the friends (0x66) */
static void r1_fetch(void)
{
    static unsigned char buf[1 + R1_FRIENDS * 33];
    u8 op = 0x66;
    unsigned int got = 0;
    int i, j;
    for (i = 0; i < lobby_n && i < LOBBY_ROWS; ++i) {
        const char* m;
        card_fetch(i);
        r1_row[i].seats = card.seats;
        for (j = 0; j < card.seats; ++j) r1_row[i].seat_char[j] = card.seat_char[j];
        r1_row[i].have = lobby_have[i];
        r1_row[i].size = lobby_size[i];
        r1_row[i].host = card.seats > 0 ? card.seat_char[0] : 0xFF;
        /* the mode's first word ("Doubles  3 of 4  Friends" -> "Doubles") */
        for (m = card.mode, j = 0; *m && *m != ',' && !(m[0] == ' ' && m[1] == ' ') && j < 23; ++m) r1_row[i].mode[j++] = *m;
        r1_row[i].mode[j] = 0;
        {
            u8 ask[2] = { 0x69, (u8) i };
            unsigned int n3 = 0;
            memset(r1_row[i].code, 0, sizeof r1_row[i].code);
            if (mu_slippi_cmd(CMD_YOUGAME_MENU, ask, 2, (u8*) r1_row[i].code, 3, &n3) != 0 || n3 != 3) r1_row[i].code[0] = 0;
        }
    }
    {
        u8 ask[2] = { 0x69, 0xFF };
        unsigned int n3 = 0;
        memset(r1_own_code, 0, sizeof r1_own_code);
        if (mu_slippi_cmd(CMD_YOUGAME_MENU, ask, 2, (u8*) r1_own_code, 3, &n3) != 0 || n3 != 3) r1_own_code[0] = 0;
        { static int told; if (told < 3) { ++told; OSReport("online menu: Lobbies page: own code %u bytes\n", n3); } }
    }
    card_fetch(0xFF);
    r1_party = card.party;
    for (i = 0; i < card.party; ++i) { r1_party_char[i] = card.party_char[i]; memcpy(r1_party_name[i], card.party_name[i], 16); r1_party_name[i][15] = 0; }
    card_row = -1;
    if (card_text != NULL) { HSD_SisLib_803A5CC4(card_text); card_text = NULL; }
    r1_friends = 0;
    if (mu_slippi_cmd(CMD_YOUGAME_MENU, &op, 1, buf, sizeof buf, &got) == 0 && got >= 1) {
        const int n = buf[0] > R1_FRIENDS ? R1_FRIENDS : buf[0];
        for (i = 0; i < n && 1u + (unsigned) (i + 1) * 33u <= got; ++i) {
            const unsigned char* f = buf + 1 + i * 33;
            r1_friend[i].who = f[0];
            memcpy(r1_friend[i].name, f + 1, 15); r1_friend[i].name[15] = 0;
            memcpy(r1_friend[i].status, f + 17, 15); r1_friend[i].status[15] = 0;
            card_ask_icon(f[0]);
        }
        r1_friends = i;
    }
    /* No party and no friends to show: the list in the middle of the panel (unless a test places it) */
    if (!mu_test_getenv("MELEE_TEST_LP_FLAT")) flat_k[0] = 500.0f;   /* the party and friends beside the list */
    r1_dirty = 1;
}

static void r1_fill(float x, float y, float w, float h, GXColor c, float z)
{
    GXSetTevColor(GX_TEVREG0, c);
    GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0);
    GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A0);
    GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(x, -y, z); GXTexCoord2f32(0, 0);
    GXPosition3f32(x + w, -y, z); GXTexCoord2f32(1, 0);
    GXPosition3f32(x + w, -(y + h), z); GXTexCoord2f32(1, 1);
    GXPosition3f32(x, -(y + h), z); GXTexCoord2f32(0, 1);
    GXEnd();
}
static void r1_frame_box(float px, float py, float side, float line, GXColor c, float z)
{
    const float x = r1_x(px), y = r1_y(py), s = side / r1_k[0], l = line / r1_k[0];
    r1_fill(x, y, s, l, c, z);
    r1_fill(x, y + s - l, s, l, c, z);
    r1_fill(x, y, l, s, c, z);
    r1_fill(x + s - l, y, l, s, c, z);
}
static void r1_icon(int c, float px, float py, float side, float z)
{
    card_quad(c, r1_x(px), r1_y(py), side / r1_k[0], z);
}

static const GXColor r1_port[8] = { { 230, 52, 52, 255 }, { 52, 110, 240, 255 }, { 240, 200, 40, 255 }, { 50, 190, 80, 255 },
                                    { 240, 130, 40, 255 }, { 160, 80, 220, 255 }, { 60, 200, 210, 255 }, { 240, 110, 170, 255 } };

static void r1_draw(void* object)
{
    HSD_GObj* gobj = object;
    HSD_Text* text = gobj != NULL ? gobj->user_data : NULL;
    const float z = text != NULL ? text->pos_z : 17.0f, left = r1_plate_left(), s = flat_k[3];
    const GXColor open_line = { 170, 180, 200, 255 };
    int i, j;
    if (text == NULL || !lobby_page) return;
    for (i = 0; i < lobby_n && i < LOBBY_ROWS; ++i) {
        const float cy = r1_cy(i);
        const float g = s * (i == r1_sel ? r1_k[15] : 1.0f);   /* the hovered plate's content grows with it */
        r1_icon(r1_row[i].host, left + 56.0f * s, cy - 29.0f * g, 58.0f * g, z);
        for (j = 0; j < r1_row[i].seats; ++j)
            if (r1_row[i].seat_char[j] != 0xFF) r1_icon(r1_row[i].seat_char[j], left + (56.0f + (r1_k[11] - 56.0f) * g / s + j * 31.0f * g / s) * s, cy + 3.0f * g, 26.0f * g, z);   /* the players only (owner 11-29: no empty boxes) */
    }
    if (r1_party_shown()) {   /* the party: members in their ports' colours, then the open places */
        const float px = r1_k[5], py = flat_k[1] - 46.0f, side = 56.0f, step = 64.0f;
        const int open = r1_party < CARD_PARTY ? (CARD_PARTY - r1_party < 2 ? CARD_PARTY - r1_party : 2) : 0;
        for (i = 0; i < r1_party; ++i) {
            const GXColor dark = { 12, 14, 30, 255 };
            const float bx = px + (i % 4) * step, by = py + (i / 4) * step;   /* four a row */
            r1_fill(r1_x(bx), r1_y(by), side / r1_k[0], side / r1_k[0], dark, z);
            r1_icon(r1_party_char[i], bx + 4.0f, by + 4.0f, side - 8.0f, z);
            r1_frame_box(bx, by, side, 3.0f, r1_port[i], z);
        }
        for (i = 0; i < open; ++i) {
            const float bx = px + ((r1_party + i) % 4) * step, by = py + ((r1_party + i) / 4) * step;
            if (i == lobby_party_focus) {   /* the cursor: the menu's own gold, filled under the "+" */
                const GXColor fill = { 255, 206, 60, 255 }, ring = { 255, 240, 170, 255 };
                r1_fill(r1_x(bx), r1_y(by), side / r1_k[0], side / r1_k[0], fill, z);
                r1_frame_box(bx - 3.0f, by - 3.0f, side + 6.0f, 3.0f, ring, z);
            } else {
                r1_frame_box(bx, by, side, 2.0f, open_line, z);
            }
        }
    }
    for (i = 0; i < r1_friends; ++i)
        r1_icon(r1_friend[i].who, r1_k[5] + 2.0f, r1_friends_top() + 82.0f + i * 52.0f, 36.0f, z);
}

static void r1_free(void)
{
    if (r1_text != NULL) HSD_SisLib_803A5CC4(r1_text);
    if (r1_rtext != NULL) HSD_SisLib_803A5CC4(r1_rtext);
    r1_text = r1_rtext = NULL;
    r1_row_shown = -2;
}

static HSD_Text* r1_new_text(int alignment)
{
    HSD_Text* t = HSD_SisLib_803A6754(0, mn_804D6BB4);
    if (t == NULL) return NULL;
    t->pos_x = 0.0f;
    t->pos_y = 0.0f;
    t->pos_z = 17.0f;
    t->font_size.x = r1_k[3];
    t->font_size.y = r1_k[3];
    t->default_kerning = 1;
    t->default_alignment = (u8) alignment;
    t->x34.x = 0.55f;
    t->x34.y = 0.5f;
    return t;
}
/* one line at a picture point (its top-left, or its top-right for the right-aligned text), letters at `scale` */
static void r1_put(HSD_Text* t, float px, float py, float scale, const char* words, const GXColor* ink)
{
    int id;
    if (t == NULL || words == NULL || !words[0]) return;
    id = HSD_SisLib_803A6B98(t, r1_x(px) / r1_k[3], r1_y(py) / r1_k[3], words);
    HSD_SisLib_803A7548(t, id, 0.55f * scale, 0.5f * scale);
    if (ink != NULL) HSD_SisLib_803A74F0(t, id, ink);
}
/* "<n>/<m>" with the font's own full-width slash (the encoder drops a plain one) */
static void r1_count(char* out, const char* head, int n, int m)
{
    int k = 0;
    while (*head) out[k++] = *head++;
    if (n >= 10) out[k++] = (char) ('0' + n / 10);
    out[k++] = (char) ('0' + n % 10);
    out[k++] = (char) 0x81; out[k++] = (char) 0x5E;
    out[k++] = (char) ('0' + m % 10);
    out[k] = 0;
}

static void r1_frame(int row)
{
    static const GXColor gold = { 255, 206, 60, 255 }, white = { 255, 255, 255, 255 }, ink_dark = { 30, 22, 0, 255 },
                         green = { 110, 230, 120, 255 }, amber = { 240, 196, 70, 255 };
    static const char apostrophe[] = { (char) 0x81, (char) 0x66, 0 };
    const float left = r1_plate_left(), right = r1_plate_right(), s = flat_k[3];
    const int f = r1_friend_rows();
    char words[48];
    int i, j;
    if (!lobby_page || lobby_style() != 0) { r1_free(); return; }
    if (!r1_dirty && row == r1_row_shown && r1_text != NULL) return;
    r1_free();
    r1_dirty = 0;
    r1_sel = row;
    r1_text = r1_new_text(0);
    r1_rtext = r1_new_text(2);
    if (r1_text == NULL) return;
    r1_text->render_callback = r1_draw;
    /* the sections' titles */
    if (f > 0) {
        int k = 0;
        const char* w = "FRIENDS";
        while (*w) words[k++] = *w++;
        words[k++] = apostrophe[0]; words[k++] = apostrophe[1];
        w = " LOBBIES";
        while (*w) words[k++] = *w++;
        words[k] = 0;
        r1_put(r1_text, left + 8.0f, r1_row_y(0) - 72.0f * s - 40.0f, 1.5f, words, &gold);
    }
    if (lobby_n > f) r1_put(r1_text, left + 8.0f, r1_row_y(f) - 72.0f * s - 40.0f, 1.5f, "PUBLIC LOBBIES", &gold);
    /* each plate: the open seats' rings under the name, the mode and count on the right */
    for (i = 0; i < lobby_n && i < LOBBY_ROWS; ++i) {
        const float cy = r1_cy(i), g = s * (i == r1_sel ? r1_k[15] : 1.0f);
        /* the name, left of the seats' icons' column start; the mode and count on the same line at the right */
        {   /* at most 13 letters: a long name never reaches the mode beside it */
            char name[24];
            int k;
            for (k = 0; k < 23 && lobby_name[i][k]; ++k) name[k] = lobby_name[i][k];
            name[k] = 0;
            /* "Blast's lobby" under the LOBBIES title says Blast: the host's name alone (a named lobby keeps its name) */
            if (k > 8 && strcmp(name + k - 8, "'s lobby") == 0) { k -= 8; name[k] = 0; }
            if (k > 13) { name[11] = '.'; name[12] = '.'; name[13] = 0; }
            r1_put(r1_text, left + (56.0f + (r1_k[11] - 56.0f) * g / s) * s, cy + r1_k[10] * g, 1.1f * g / s, name, i == row ? &ink_dark : &gold);
        }
        {
            int k = 0;
            const char* m = r1_row[i].mode;
            if (r1_row[i].code[0]) {   /* its short code first (owner 12-01: the code people type to join) */
                words[k++] = r1_row[i].code[0]; words[k++] = r1_row[i].code[1]; words[k++] = r1_row[i].code[2];
                words[k++] = ' '; words[k++] = ' ';
            }
            if (strcmp(r1_row[i].mode, lobby_name[i]) != 0) {   /* a lobby named for its mode says it once */
                while (*m && k < 24) words[k++] = *m++;
                words[k++] = ' ';
            }
            words[k] = 0;
            r1_count(words + k, "", r1_row[i].have, r1_row[i].size);
        }
        r1_put(r1_rtext, right - r1_k[7] * s, cy + r1_k[8] * g, r1_k[9] * g / s, words, i == row ? &ink_dark : &white);
    }
    /* the party (shown once there is one: more than this player) */
    if (r1_party_shown()) {
        const float px = r1_k[5], py = flat_k[1] - 46.0f;
        r1_count(words, "PARTY ", r1_party, CARD_PARTY);
        r1_put(r1_text, px, py - 52.0f, 1.5f, words, &gold);
        if (r1_own_code[0]) {   /* your lobby's code beside the party's boxes (owner 12-01: right of PARTY it ran over "1/8") */
            char own[16] = "CODE ";
            const int open = r1_party < CARD_PARTY ? (CARD_PARTY - r1_party < 2 ? CARD_PARTY - r1_party : 2) : 0;
            const int slots = r1_party + open < 4 ? r1_party + open : 4;
            own[5] = r1_own_code[0]; own[6] = r1_own_code[1]; own[7] = r1_own_code[2]; own[8] = 0;
            r1_put(r1_text, px + slots * 64.0f + 6.0f, py + 12.0f, 0.9f, own, &white);
        }
        for (j = 0; j < r1_party; ++j)   /* a member with no fighter known yet (this player, before a game): their box says so */
            if (r1_party_char[j] == 0xFF) {
                char who[5];
                int k;
                for (k = 0; k < 4 && r1_party_name[j][k]; ++k) who[k] = r1_party_name[j][k];
                who[k] = 0;
                r1_put(r1_text, px + (j % 4) * 64.0f + 12.0f, py + (j / 4) * 64.0f - 7.0f, 0.6f, r1_party == 1 || !who[0] ? "YOU" : who, &white);
            }
        {
            static const char plus[] = { (char) 0x81, (char) 0x7B, 0 };
            const int open = r1_party < CARD_PARTY ? (CARD_PARTY - r1_party < 2 ? CARD_PARTY - r1_party : 2) : 0;
            for (j = 0; j < open; ++j) r1_put(r1_text, px + ((r1_party + j) % 4) * 64.0f + 17.0f, py + ((r1_party + j) / 4) * 64.0f + 2.0f, 1.2f, plus, j == lobby_party_focus ? &ink_dark : &white);
        }
    }
    /* the friends */
    {
        static const GXColor dim = { 168, 175, 192, 255 };
        r1_put(r1_text, r1_k[5], r1_friends_top() + 32.0f, 1.5f, "FRIENDS", &gold);
        if (r1_friends == 0) r1_put(r1_text, r1_k[5], r1_friends_top() + 70.0f, 0.85f, "No friends online", &dim);
        for (i = 0; i < r1_friends; ++i) {
            const float y = r1_friends_top() + 76.0f + i * 52.0f;
            const int online = r1_friend[i].status[0] == 'O';
            r1_put(r1_text, r1_k[5] + 50.0f, y - 18.0f, 0.95f, r1_friend[i].name, &white);
            r1_put(r1_text, r1_k[5] + 50.0f, y + 2.0f, 0.7f, r1_friend[i].status, online ? &green : &amber);
        }
    }
    r1_row_shown = row;
}

/* The page's rows on one straight line (owner 11-29: the mockups' straight list, not the menu's zigzag): the menu's
 * own row joints (data->tree[4 + slot], fixed points of its 3D frame) moved to one x and depth and stepped evenly
 * down, at a scale. Their plates, labels, cursor ring and glow are theirs, so they stay the game's own.
 * MELEE_TEST_LP_ROWS=<x>,<first y>,<step>,<depth>,<scale x>,<scale y> (hidden runs, the variants to pick from). */
static float lobby_rows_k[8] = { 16.4f, -2.63f, 3.05f, -4.8f, 1.0f, 1.0f, -1.7f, 0.0f };   /* ..., x and depth steps a row (the camera's tilt) */
static int lobby_rows_read;
static void lobby_rows_place(MainMenuData* data)
{
    int i;
    if (!lobby_page) return;
    {   /* MELEE_TEST_LP_HIDE=<from>,<to> (hidden runs): hide the menu's joints tree[from..to] to find its parts */
        const char* s = mu_test_getenv("MELEE_TEST_LP_HIDE");
        if (s != NULL) {
            int from = 0, to = 0;
            while (*s >= '0' && *s <= '9') from = from * 10 + (*s++ - '0');
            if (*s == ',') { ++s; while (*s >= '0' && *s <= '9') to = to * 10 + (*s++ - '0'); } else to = from;
            for (i = from; i <= to && i < 42; ++i)
                if (data->tree[i] != NULL) HSD_JObjSetFlagsAll(data->tree[i], JOBJ_HIDDEN);
        }
    }
    if (!lobby_rows_read) {
        const char* s = mu_test_getenv("MELEE_TEST_LP_ROWS");
        int k = 0;
        lobby_rows_read = 1;
        while (s != NULL && *s && k < 8) {
            float sign = 1.0f, whole = 0.0f, frac = 0.0f, div = 1.0f;
            if (*s == '-') { sign = -1.0f; ++s; }
            while (*s >= '0' && *s <= '9') whole = whole * 10.0f + (float) (*s++ - '0');
            if (*s == '.') { ++s; while (*s >= '0' && *s <= '9') { frac = frac * 10.0f + (float) (*s++ - '0'); div *= 10.0f; } }
            lobby_rows_k[k++] = sign * (whole + frac / div);
            if (*s == ',') ++s; else break;
        }
    }
    {
        int friends = 0;
        for (i = 0; i < lobby_n; ++i) friends += lobby_kind[i] == 0;
        if (!mu_test_getenv("MELEE_TEST_LP_ROWS")) { flat_rows(data, friends); return; }
    }
    for (i = 0; i < mu_slippi_menu_count() && i < 8; ++i) {
        HSD_JObj* slot = data->tree[4 + mn_80229A04(MENU_KIND_8, i)];
        if (slot == NULL) continue;
        slot->translate.x = lobby_rows_k[0] + (float) i * lobby_rows_k[6];
        slot->translate.y = lobby_rows_k[1] + (float) i * lobby_rows_k[2];
        slot->translate.z = lobby_rows_k[3] + (float) i * lobby_rows_k[7];
        slot->scale.x = lobby_rows_k[4];
        slot->scale.y = lobby_rows_k[5];
        HSD_JObjSetMtxDirty(slot);
    }
}

/* ---- flat rows (owner 11-29: "copy exactly the mockup", the banners the game's own): each row's own plate model, its
 * joint given a matrix that faces the menu's camera, at the mockup's place on the screen and one size for all. The
 * plate, its label, its cursor ring and glow stay the game's; only where they stand changes. Camera space is the
 * camera's own (HSD_CObjGetViewingMtx); the row joint takes the matrix as its world matrix (JOBJ_USER_DEF_MTX).
 * MELEE_TEST_LP_FLAT=<left px>,<first row's centre y px>,<step px>,<size>,<gap px before public lobbies> in a 1440x1080
 * picture (hidden runs: the layouts to pick from). */
#include <dolphin/mtx.h>
#include <math.h>
extern HSD_CObj* mu_menu_cobj;
static float flat_k[5] = { 500.0f, 322.0f, 114.0f, 1.0f, 86.0f };   /* R1: plates x 197..803 */
static int flat_have;   /* reset with the page: the rows are made again */
static float flat_depth, flat_scale;   /* row 0's own depth and size in camera space, when the page opened */
static void flat_rows(MainMenuData* data, int friends)
{
    Mtx view, inv, cam, world;
    float tan_half, aspect, depth;
    int i;
    if (mu_menu_cobj == NULL) return;
    if (!flat_read) {
        const char* s = mu_test_getenv("MELEE_TEST_LP_FLAT");
        int k = 0;
        flat_read = 1;
        while (s != NULL && *s && k < 5) {
            float sign = 1.0f, whole = 0.0f, frac = 0.0f, div = 1.0f;
            if (*s == '-') { sign = -1.0f; ++s; }
            while (*s >= '0' && *s <= '9') whole = whole * 10.0f + (float) (*s++ - '0');
            if (*s == '.') { ++s; while (*s >= '0' && *s <= '9') { frac = frac * 10.0f + (float) (*s++ - '0'); div *= 10.0f; } }
            flat_k[k++] = sign * (whole + frac / div);
            if (*s == ',') ++s; else break;
        }
    }
    HSD_CObjGetViewingMtx(mu_menu_cobj, view);
    if (!PSMTXInverse(view, inv)) return;
    if (!flat_have) {   /* row 0 as the menu placed it: its depth and size seen from the camera */
        HSD_JObj* slot = data->tree[4 + mn_80229A04(MENU_KIND_8, 0)];
        if (slot == NULL) return;
        HSD_JObjSetupMatrix(slot);
        PSMTXConcat(view, slot->mtx, cam);
        flat_depth = -cam[2][3];
        flat_scale = sqrtf(cam[0][0] * cam[0][0] + cam[1][0] * cam[1][0] + cam[2][0] * cam[2][0]);
        if (flat_depth <= 0.0f || flat_scale <= 0.0f) return;
        flat_have = 1;
    }
    tan_half = tanf(HSD_CObjGetFov(mu_menu_cobj) * 0.5f * 3.14159265f / 180.0f);
    aspect = HSD_CObjGetAspect(mu_menu_cobj);
    depth = flat_depth;
    for (i = 0; i < mu_slippi_menu_count() && i < 8; ++i) {
        HSD_JObj* slot = data->tree[4 + mn_80229A04(MENU_KIND_8, i)];
        float px, py, u, v, s;
        if (slot == NULL) continue;
        px = flat_k[0];
        py = flat_k[1] + (float) i * flat_k[2] + (friends > 0 && i >= friends ? flat_k[4] : 0.0f);
        /* the game's picture: 1314 x 1080 from x 63 in the 1440 x 1080 frame */
        u = ((px - 63.0f) / 1314.0f) * 2.0f - 1.0f;
        v = 1.0f - (py / 1080.0f) * 2.0f;
        s = flat_scale * flat_k[3];
        cam[0][0] = s; cam[0][1] = 0; cam[0][2] = 0; cam[0][3] = u * depth * tan_half * aspect;
        cam[1][0] = 0; cam[1][1] = s; cam[1][2] = 0; cam[1][3] = v * depth * tan_half;
        cam[2][0] = 0; cam[2][1] = 0; cam[2][2] = s; cam[2][3] = -depth;
        PSMTXConcat(inv, cam, world);
        PSMTXCopy(world, slot->mtx);
        slot->flags |= JOBJ_USER_DEF_MTX;
        HSD_JObjSetMtxDirty(slot);
    }
}
static void lobby_flat_reset(void) { flat_have = 0; }

float r1_margin(void) { r1_read_knobs(); return r1_k[4]; }

/* The page's heading word ("Play with friends", owner's R1), made by the host in the native title's own format
 * (168x28 I4, CMD_YOUGAME_MENU 0x67); NULL keeps YouGame's. Asked once. */
const unsigned char* mu_lobby_heading(void)
{
    static unsigned char words[168 * 32 / 2] __attribute__((aligned(32)));
    static int state;   /* 0 not asked, 1 here, -1 none */
    if (!state) {
        u8 op = 0x67;
        unsigned int got = 0;
        state = mu_slippi_cmd(CMD_YOUGAME_MENU, &op, 1, words, sizeof words, &got) == 0 && got == sizeof words ? 1 : -1;
    }
    return state == 1 ? words : NULL;
}
