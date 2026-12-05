/* The lobby beta's YouGame page (owner's pick NF4, 12-04), included at the end of mu_slippi_menu.c after the Lobbies
 * page (it shares that file's state and mu_lobby_page.inc's picture-point helpers r1_x / r1_y).
 *
 * On YouGame's page of the online menu, with the launcher's "Beta: new lobby system" on (host: MELEE_LOBBY_BETA), the
 * glass preview card goes and pictures made by the host (port/runtime/hle/yg_panel.cpp, CMD_YOUGAME_MENU 0x70..0x75)
 * take the places NF4 gives them on a 1440 x 1080 screen: the panel on the right (friends, rooms on two tabs, chat
 * with a join card), the players-online line at the top left, the party chip at the top right, and with more than
 * three friends the friends carousel (owner's pick C2, the Ring, endless) over the panel's friends row. Only the
 * pictures and the help line change: the five rows stay the menu's own.
 *
 * Buttons: X steps into the panel (the friends first, else the rooms). There Up and Down go between the friends and
 * the rooms, Left and Right turn the carousel, A joins (a friend's game, else their room; a room), B or X go back.
 * L and R switch All | Friends' rooms in the panel and on every row but Unranked (its L and R move its YouGame | Both |
 * Slippi slider). Y opens the chat as everywhere. */

enum { YG_IMAGES = 5 };
static unsigned char yg_buf_panel[492 * 700 * 4] __attribute__((aligned(32)));
static unsigned char yg_buf_top[448 * 40 * 4] __attribute__((aligned(32)));
static unsigned char yg_buf_party[372 * 56 * 4] __attribute__((aligned(32)));
static unsigned char yg_buf_car[492 * 116 * 4] __attribute__((aligned(32)));
static unsigned char yg_buf_list[424 * 464 * 4] __attribute__((aligned(32)));
static unsigned char yg_reply[4 + 492 * 700 * 4] __attribute__((aligned(32)));
static struct {
    unsigned char* buf; unsigned int cap;
    int w, h, ok;
    float x, y, qw, qh;   /* where on a 1440 x 1080 capture (the picture 1314 wide from x 63), NF4 measured */
} yg_img[YG_IMAGES] = {
    /* owner 12-04: "too big, overlaps the mode buttons": NF4's panel at 0.92, clear of the plates (Ranked's reaches x 885) */
    /* owner 12-04 night: "move down and to the right, a little smaller": 0.87 of that, its top at Ranked's plate,
     * its bottom at Squad Strike's, 80 clear of Ranked's lit plate */
    { yg_buf_panel, sizeof yg_buf_panel, 0, 0, 0, 965.0f, 290.0f, 360.0f, 510.0f },
    { yg_buf_top, sizeof yg_buf_top, 0, 0, 0, 108.0f, 32.0f, 409.0f, 36.5f },
    { yg_buf_party, sizeof yg_buf_party, 0, 0, 0, 987.0f, 26.0f, 336.0f, 50.6f },
    /* the carousel: the panel's texels 39..155 (of 700) across its whole width */
    { yg_buf_car, sizeof yg_buf_car, 0, 0, 0, 965.0f, 290.0f + 39.0f * 510.0f / 700.0f, 360.0f, 116.0f * 510.0f / 700.0f },
    /* NC3: every player online, over the menu's left side while open (its place in the owner's mockup) */
    { yg_buf_list, sizeof yg_buf_list, 0, 0, 0, 104.0f, 234.0f, 423.0f, 463.0f },
};
/* Capture pixels to the menu's units across: 38.1 a unit, measured on this page's own captures (the Lobbies page's
 * 39.7 drew the panel 4% wide); up and down mu_lobby_page.inc's r1_y is right. */
static float yg_x(float px) { return (px - 720.0f) / 38.1f; }
static u32 yg_serial, yg_car_serial;
static int yg_active;        /* shown this frame */
static int yg_focus = -1;    /* the room under the cursor, -1 none */
static int yg_area;          /* 0 the menu's rows, 1 the friends, 2 the rooms */
static int yg_rooms;         /* rooms in the tab */
static int yg_folded;
static int yg_layout;        /* 0 friends, rooms, chat (NF); 1 the YouGame style (OJ1F: Join bar, lobbies, chat) */
static int yg_typed_sound;   /* the Join bar's Enter: 1 joining, 2 nothing to join */
static HSD_Text* yg_text;
/* The mouse (Beta, owner 12-04): the host's pointer at a place of a 1440 x 1080 capture, what its clicks did on the
 * pictures, and what is left for the rows (their A, B, Up and Down). */
static int yg_mouse_have, yg_mouse_x, yg_mouse_y, yg_mouse_hover;
static int yg_mouse_sound, yg_mouse_joined = -1, yg_mouse_left, yg_mouse_right, yg_mouse_wheel;

static int yg_ask(u8 op, int arg, void* out, unsigned int cap)
{
    u8 ask[2] = { op, (u8) arg };
    unsigned int got = 0;
    /* Straight to the host with the page's own large buffer (mu_slippi_cmd copies through a small one, and the host
     * wants a buffer of its minimum size every time), then the asked part of it. */
    if (mu_online_abi_command(CMD_YOUGAME_MENU, ask, arg < 0 ? 1 : 2, yg_reply, sizeof yg_reply, &got) != 0) return -1;
    if (out != NULL && out != (void*) yg_reply) memcpy(out, yg_reply, got < cap ? got : cap);
    return (int) got;
}

/* Picture `i` from the host into its buffer; 1 when it came whole. */
static int yg_fetch(int i)
{
    const int n = yg_ask(0x71, i, yg_reply, sizeof yg_reply);
    const int w = n >= 4 ? (yg_reply[0] << 8) | yg_reply[1] : 0, h = n >= 4 ? (yg_reply[2] << 8) | yg_reply[3] : 0;
    yg_img[i].ok = 0;
    if (n < 4 || w <= 0 || h <= 0 || (unsigned int) (w * h * 4) > yg_img[i].cap || n != 4 + w * h * 4) return 0;
    memcpy(yg_img[i].buf, yg_reply + 4, (size_t) (w * h * 4));
    yg_img[i].w = w; yg_img[i].h = h; yg_img[i].ok = 1;
    return 1;
}

static void yg_draw(void* object)
{
    HSD_GObj* gobj = object;
    HSD_Text* text = gobj != NULL ? gobj->user_data : NULL;
    const GXColor white = { 255, 255, 255, 255 };
    int i;
    if (text == NULL || !yg_active) return;
    for (i = 0; i < YG_IMAGES; ++i) {
        GXTexObj tex;
        float x, y, w, h;
        if (!yg_img[i].ok || (i == 3 && !yg_img[0].ok)) continue;
        x = yg_x(yg_img[i].x); y = r1_y(yg_img[i].y);
        w = yg_img[i].qw / 38.1f; h = yg_img[i].qh / r1_k[14];
        GXInitTexObj(&tex, (void*) yg_img[i].buf, (u16) yg_img[i].w, (u16) yg_img[i].h, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GXInitTexObjLOD(&tex, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
        GXLoadTexObj(&tex, GX_TEXMAP0);
        GXSetTevColor(GX_TEVREG0, white);
        GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO);
        GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO);
        GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
        GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
        GXBegin(GX_QUADS, GX_VTXFMT0, 4);
        GXPosition3f32(x, -y, text->pos_z); GXTexCoord2f32(0, 0);
        GXPosition3f32(x + w, -y, text->pos_z); GXTexCoord2f32(1, 0);
        GXPosition3f32(x + w, -(y + h), text->pos_z); GXTexCoord2f32(1, 1);
        GXPosition3f32(x, -(y + h), text->pos_z); GXTexCoord2f32(0, 1);
        GXEnd();
    }
}

static void yg_hide(void)
{
    if (yg_text != NULL) HSD_SisLib_803A5CC4(yg_text);
    yg_text = NULL;
    if (yg_folded) { lobby_panel_unfold(); yg_folded = 0; }
    if (yg_active) yg_ask(0x75, -1, NULL, 0);
    yg_active = 0;
    yg_focus = -1;
    yg_area = 0;
}

/* Every frame of the online menu's drawing (mu_online_pages.inc): shown on YouGame's page only, while idle. */
static void yg_beta_frame(MainMenuData* data, int idle)
{
    unsigned char poll[24];
    int i, got;
    const int want = idle && !lobby_page && !slippi_submenu && split_layout() && mn_804A04F0.cur_menu == MENU_KIND_8 &&
                     data->state != MENU_STATE_EXIT_FROM && data->state != MENU_STATE_ENTER_FROM;
    if (!want) { if (yg_active || yg_text != NULL) yg_hide(); return; }
    got = yg_ask(0x70, -1, poll, sizeof poll);
    if (got < 12 || poll[0] != 1) { if (yg_active || yg_text != NULL) yg_hide(); return; }   /* the beta is off */
    {
        const u32 serial = ((u32) poll[1] << 24) | ((u32) poll[2] << 16) | ((u32) poll[3] << 8) | poll[4];
        const u32 car = ((u32) poll[8] << 24) | ((u32) poll[9] << 16) | ((u32) poll[10] << 8) | poll[11];
        yg_focus = (signed char) poll[5];
        yg_rooms = poll[6];
        yg_area = poll[7];
        if (got >= 22) {   /* the mouse: added up until the menu's think takes it */
            if (poll[12] != 0) { yg_mouse_sound = poll[12]; yg_mouse_joined = (signed char) poll[13]; }
            yg_mouse_left += poll[14]; yg_mouse_right += poll[15]; yg_mouse_wheel += (signed char) poll[16];
            yg_mouse_have = poll[17] & 1;
            if (poll[17] & 2) yg_mouse_hover = 1;
            yg_mouse_x = (short) ((poll[18] << 8) | poll[19]);
            yg_mouse_y = (short) ((poll[20] << 8) | poll[21]);
        }
        if (got >= 24) {
            /* The YouGame style (owner's OJ1F, a 400 x 484 panel): the same place and width, 500 tall; its players
             * line under the page's tab, inside the frame (96, 176 of the mockup's 1280 x 960). */
            yg_layout = poll[22];
            yg_img[0].qh = yg_layout ? 436.0f : 510.0f;
            yg_img[1].y = yg_layout ? 198.0f : 32.0f;
            if (poll[23] != 0) yg_typed_sound = poll[23];
        }
        if (serial != 0 && serial != yg_serial) {
            for (i = 0; i < 3; ++i) yg_fetch(i);
            if (yg_area == 3) yg_fetch(4); else yg_img[4].ok = 0;   /* the players list, while open */
            yg_serial = serial;
            OSReport("online menu: YouGame page (beta): pictures %u (panel %d, players line %d, party %d)\n",
                     (unsigned) serial, yg_img[0].ok, yg_img[1].ok, yg_img[2].ok);
        }
        /* the carousel: only its own picture, each frame while it turns */
        if (car != yg_car_serial) { if (car == 0) yg_img[3].ok = 0; else yg_fetch(3); yg_car_serial = car; }
    }
    /* Settings > Online > Online HUD hides each picture on its own: the page shows whatever is left */
    if (!yg_img[0].ok && !yg_img[1].ok && !yg_img[2].ok) { if (yg_active || yg_text != NULL) yg_hide(); return; }
    yg_active = 1;
    if (!yg_img[0].ok && yg_folded) { lobby_panel_unfold(); yg_folded = 0; }   /* no panel: the glass card is back */
    /* NF4 has no glass card: the card and its "NEXT SCREEN" frame are put away while the panel shows */
    if (yg_img[0].ok && !yg_folded) {
        extern HSD_GObj* mu_menu_panel;
        HSD_JObj* frame = NULL;
        if (data->tree[14] != NULL) lobby_panel_fold(data->tree[14]);
        if (mu_menu_panel != NULL && mu_menu_panel->hsd_obj != NULL) lb_80011E24((HSD_JObj*) mu_menu_panel->hsd_obj, &frame, 59, -1);
        if (frame != NULL) lobby_panel_fold(frame);
        yg_folded = 1;
    }
    if (yg_text == NULL) {
        static const GXColor clear = { 0, 0, 0, 0 };
        yg_text = r1_new_text(0);
        if (yg_text == NULL) return;
        yg_text->render_callback = yg_draw;
        r1_put(yg_text, 0.0f, 0.0f, 0.1f, ".", &clear);   /* the text draws (and calls back) only with a line in it */
    }
}

/* The help line under the rows while the panel shows: the owner's words (12-04) "L / R: All | Friends rooms, A: join,
 * Y: chat". The slash and the bar are Melee's own glyphs (Shift-JIS 81 5E and 81 62 in the font table lbl_8040C8C0),
 * passed through as raw pairs by the description's encoder (HSD_SisLib_803A67EC). */
#define YG_SL "\x81\x5E"
#define YG_BAR "\x81\x62"
static const char* yg_beta_line(int row)
{
    if (!yg_active || slippi_submenu || !yg_img[0].ok) return NULL;   /* the rows' own words without the panel */
    if (yg_layout == 1) {   /* the owner's OJ1F / OJ2F lines; the brackets and the plus are the font's own glyphs */
        if (yg_area == 5) return "A: join   \x81\x69" "pasted links work too\x81\x6A";
        if (yg_area == 2) return "Up: Join.  Type a name or code, or paste a link \x81\x69" "Ctrl\x81\x7B" "V\x81\x6A.";
        if (yg_area == 3) return "Up " YG_SL " Down: players, A: join, B: close";
        if (yg_area == 4) return "A: everyone online, B: back";
        return "X: lobbies and Join, Y: chat";
    }
    if (yg_area == 3) return "Up " YG_SL " Down: players, A: join, B: close";
    if (yg_area == 4) return "A: everyone online, Down: friends, B: back";
    if (yg_area == 1) return yg_img[3].ok ? "Left " YG_SL " Right: friends, Up: everyone online, A: join" : "Up: everyone online, A: join, B: back";
    if (mu_slippi_menu_option(row) == MU_SLP_MODE_UNRANKED && yg_area == 0) return "X: friends and rooms, Y: chat";
    return "L " YG_SL " R: All " YG_BAR " Friends rooms, A: join, Y: chat";
}

/* The row under the hand: the nearest row centre within half a row's step (rows in screen units, the hand in a 1440 x
 * 1080 capture's), left of the panel; -1 none. */
static int yg_mouse_row(void)
{
    int i, best = -1;
    float best_d = 1e9f;
    const float y = (float) yg_mouse_y * 480.0f / 1080.0f;
    const float half = yg_row_n >= 2 ? (yg_row_sy[1] - yg_row_sy[0]) * 0.5f : 24.0f;
    if (!yg_mouse_have || yg_mouse_x >= 900 || yg_mouse_x < 60) return -1;
    for (i = 0; i < yg_row_n; ++i) {
        const float d = y > yg_row_sy[i] ? y - yg_row_sy[i] : yg_row_sy[i] - y;
        if (d < best_d) { best_d = d; best = i; }
    }
    return best >= 0 && best_d <= (half < 0 ? -half : half) ? best : -1;
}

/* What the mouse asks of the menu this frame, as its own buttons: a click left over is A, a right click B, a wheel
 * notch Up or Down, and the hand over another row walks the cursor there a row a frame (the rows' own move, sound and
 * Coming soon skips). The page's own sounds and its "Joining" line for clicks the host took on the pictures. */
static u32 yg_mouse_buttons(void)
{
    static int logged;
    if (!yg_active) { yg_mouse_left = yg_mouse_right = yg_mouse_wheel = yg_mouse_hover = 0; yg_mouse_sound = 0; return 0; }
    if (!logged && yg_row_n > 0 && mu_test_getenv("MELEE_TEST_MOUSE") != NULL) {
        logged = 1;
        OSReport("online menu: YouGame page (beta): %d rows on screen at y %.1f %.1f %.1f %.1f %.1f\n", yg_row_n, yg_row_sy[0],
                 yg_row_sy[1], yg_row_sy[2], yg_row_sy[3], yg_row_sy[4]);
    }
    if (yg_mouse_sound != 0) {
        if (yg_mouse_sound == 1) sfxMove();
        else if (yg_mouse_sound == 2) {
            sfxForward();
            if (yg_mouse_joined == 1 || yg_mouse_joined == 2 || yg_mouse_joined == 3)
                pages_notice_show(yg_mouse_joined == 1 ? "Joining your friend..." : yg_mouse_joined == 3 ? "Joining their game..." : "Joining the room...");
        } else sfxBack();
        yg_mouse_sound = 0;
        yg_mouse_joined = -1;
    }
    if (yg_mouse_left > 0) { --yg_mouse_left; OSReport("online menu: YouGame page (beta): mouse A\n"); return MenuInput_Confirm; }
    if (yg_mouse_right > 0) { --yg_mouse_right; return MenuInput_Back; }
    if (yg_mouse_wheel != 0) {
        const u32 b = yg_mouse_wheel > 0 ? MenuInput_Up : MenuInput_Down;
        yg_mouse_wheel += yg_mouse_wheel > 0 ? -1 : 1;
        return b;
    }
    if (yg_mouse_hover && yg_area == 0) {
        const int row = yg_mouse_row(), at = mn_804A04F0.hovered_selection;
        if (row < 0 || row == at || !cursor_stops(row) || !mn_80229938(MENU_KIND_8, row)) { yg_mouse_hover = 0; return 0; }
        return row < at ? MenuInput_Up : MenuInput_Down;
    }
    yg_mouse_hover = 0;
    return 0;
}

/* The menu's buttons first: 1 when the panel took them. */
static int yg_beta_think(u32 buttons)
{
    unsigned char back[2];
    if (!yg_active || !yg_img[0].ok) return 0;
    if (yg_typed_sound != 0) {   /* Enter on the Join bar */
        if (yg_typed_sound == 1) { sfxForward(); pages_notice_show("Joining..."); } else sfxBack();
        yg_typed_sound = 0;
    }
    if (yg_area != 0) {
        if (buttons & (MenuInput_Up | MenuInput_Down)) {
            if (yg_ask(0x73, (buttons & MenuInput_Up) ? 1 : 2, back, sizeof back) >= 2) { yg_focus = (signed char) back[0]; yg_area = back[1]; }
            sfxMove();
        } else if (buttons & (MenuInput_Left | MenuInput_Right)) {
            if (yg_area == 1) { yg_ask(0x73, (buttons & MenuInput_Left) ? 4 : 5, back, sizeof back); sfxMove(); }
            else if ((buttons & MenuInput_Left) && yg_area != 3) {
                /* owner 12-04: every part reachable with a GameCube controller: Left goes back to the menu's rows */
                if (yg_ask(0x73, 0, back, sizeof back) >= 2) { yg_focus = (signed char) back[0]; yg_area = back[1]; } else { yg_focus = -1; yg_area = 0; }
                sfxBack();
            }
        } else if (buttons & (MenuInput_Confirm | MenuInput_AButton)) {
            const int was = yg_area;
            if (yg_ask(0x74, -1, back, sizeof back) >= 1 && back[0] == 1) { sfxForward(); if (was != 4) pages_notice_show(was == 5 ? "Joining..." : was == 1 ? "Joining your friend..." : was == 3 ? "Joining their game..." : "Joining the room..."); }
            else sfxBack();
            mn_804D6BC8.cooldown = 20;
        } else if (buttons & (MenuInput_Back | MenuInput_XButton)) {
            /* B: the players list closes first (back to its line), else out of the panel */
            if (yg_ask(0x73, 0, back, sizeof back) >= 2) { yg_focus = (signed char) back[0]; yg_area = back[1]; } else { yg_focus = -1; yg_area = 0; }
            sfxBack();
        } else if (buttons & (MenuInput_LTrigger | MenuInput_RTrigger)) {
            yg_ask(0x72, 0xFF, NULL, 0);
            sfxMove();
        }
        return 1;   /* the rows stay where they are while the cursor is in the panel */
    }
    /* owner 12-04: Right (stick or D-pad) walks from the rows into the panel, as X does; Ranked's and Unranked's rows
     * keep Left / Right for their sliders (X still opens the panel there) */
    if ((buttons & MenuInput_XButton) ||
        ((buttons & MenuInput_Right) && mn_804A04F0.hovered_selection != pages_ranked_row() &&
         mu_slippi_menu_option(mn_804A04F0.hovered_selection) != MU_SLP_MODE_UNRANKED)) {
        if (yg_ask(0x73, 3, back, sizeof back) >= 2) { yg_focus = (signed char) back[0]; yg_area = back[1]; }
        if (yg_area != 0) sfxForward(); else sfxBack();
        return 1;
    }
    if ((buttons & (MenuInput_LTrigger | MenuInput_RTrigger)) && mu_slippi_menu_option(mn_804A04F0.hovered_selection) != MU_SLP_MODE_UNRANKED) {
        yg_ask(0x72, 0xFF, NULL, 0);
        sfxMove();
        return 1;
    }
    return 0;
}
