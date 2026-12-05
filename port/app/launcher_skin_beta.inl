// "Beta: new lobby system" (launcher_beta.h, owner 12-04): the Brawl Online look's Play page and rail as the owner's
// picks RS7 (rooms with open seats and coloured settings, a chat column with join cards) and PF2 (your party on top
// of the rail, friends then everyone, a right-click menu on a player). Included by launcher_skin.cpp inside its
// namespace; nothing here runs unless the beta is on. Data is the same lobby feed as the stable page: rooms, players
// and your game's room (User/lobby-now.json). Public chat needs YouGame (not live yet): the typing line says so.
// SPDX-License-Identifier: GPL-2.0-or-later

// g_beta, g_chat_times and the player menu's g_pmenu are declared at the top of launcher_skin.cpp.
// The chat's join cards: each public room the first time this launcher saw it open, in that order.
struct SeenRoom { std::wstring code; SYSTEMTIME at{}; };
std::vector<SeenRoom> g_seen_rooms;

// LR5: every setting as a coloured word, each once (mode purple, seats and format cyan, 20XX orange, items green,
// tap jump blue, stocks pink).
const COLORREF kWordMode = RGB(0xB1, 0x9C, 0xFF), kWordSeats = RGB(0x6C, 0xD6, 0xEA), kWord20xx = RGB(0xF2, 0xA6, 0x5A),
               kWordItems = RGB(0x7F, 0xDB, 0x8B), kWordTap = RGB(0x80, 0xB8, 0xFF), kWordStocks = RGB(0xFF, 0x93, 0xCB);
COLORREF word_colour(const std::wstring& w0) {
  std::wstring w = w0; for (auto& c : w) c = (wchar_t)towlower(c);
  if (w.find(L"20xx") != std::wstring::npos) return kWord20xx;
  if (w.find(L"item") != std::wstring::npos) return kWordItems;
  if (w.find(L"tap jump") != std::wstring::npos) return kWordTap;
  if (w.find(L"stock") != std::wstring::npos) return kWordStocks;
  if (w.find(L"seat") != std::wstring::npos || w.find(L"bo") == 0 || w.find(L"ft") == 0 || w.find(L"v") == 1) return kWordSeats;
  return kWordSeats;
}
std::wstring mode_word(const launcher::yglobby::Room& r) {
  if (r.native_mode == L"squad") return L"Squad Strike";
  if (r.native_mode == L"triples" || r.size == 6) return r.mode == 1 ? L"3v3" : L"FFA";
  return r.mode == 1 ? L"Teams" : r.mode == 2 ? L"FFA" : L"1v1";
}
// The room's rules, split into words ("Items off, Tap jump off" -> two), "Standard" dropped (it says nothing).
std::vector<std::wstring> rule_words(const std::wstring& rules) {
  std::vector<std::wstring> out; std::wstring cur;
  auto push = [&] { while (!cur.empty() && cur.front() == L' ') cur.erase(0, 1); while (!cur.empty() && cur.back() == L' ') cur.pop_back();
                    if (!cur.empty() && cur != L"Standard") out.push_back(cur); cur.clear(); };
  for (wchar_t c : rules) { if (c == L',' || c == L';' || c == L'·' || c == L'|') push(); else cur += c; }
  push(); return out;
}
// One line of coloured words after `x`, each once; cut where the room ends. Returns the end.
double words_line(HDC dc, const std::vector<std::pair<std::wstring, COLORREF>>& words, double x, double y, double right) {
  for (size_t i = 0; i < words.size(); ++i) {
    if (i) { if (x + 12 > right) break; x += tx(dc, kDot, x, y, g_f12, P.dim) * 96.0 / dpi(); }
    const double w = text_w(dc, g_f12, words[i].first) * 96.0 / dpi();
    if (x + w > right) { tx(dc, words[i].first, x, y, g_f12, words[i].second, std::max(8.0, right - x)); return right; }
    x += tx(dc, words[i].first, x, y, g_f12, words[i].second) * 96.0 / dpi();
  }
  return x;
}
// An open seat: a dashed ring (RS6), in mockup coordinates.
void open_seat(HDC dc, double x, double y, double d) {
  Gdiplus::Graphics g(dc); g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias); g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
  const double k = dpi() / 96.0; Gdiplus::Pen pen(gc(P.dim, 200), (float)(1.2 * k)); pen.SetDashStyle(Gdiplus::DashStyleDash);
  g.DrawEllipse(&pen, (float)((x + 0.6) * k), (float)((y + 0.6) * k), (float)((d - 1.2) * k), (float)((d - 1.2) * k));
}
// Who is in, then a ring per open seat; "vs" between the sides of a team room.
double seats(HDC dc, const launcher::yglobby::Room& r, double x, double y, double px, double right) {
  const int size = std::clamp(r.size, 1, 6), in = std::clamp(r.players, 0, size);
  const int half = r.mode == 1 || size == 6 ? size / 2 : 0;
  for (int k = 0; k < size && x + px <= right; ++k) {
    if (half && k == half) { x += 3; x += tx(dc, L"vs", x, y + (px - 15) / 2, g_f12, P.dim) * 96.0 / dpi() + 3; }
    if (k < in) {
      const int main = k < (int)r.members.size() ? r.members[k] : -1;
      avatar(dc, main, x, y, px, std::string(), main < 0 && k == 0 ? (r.host.empty() ? r.name : r.host) : std::wstring());
    } else open_seat(dc, x, y, px);
    x += px + 3;
  }
  return x;
}
std::wstring clock_text(const SYSTEMTIME& t) { const int h = t.wHour % 12 == 0 ? 12 : t.wHour % 12; wchar_t b[16]; swprintf_s(b, L"%d:%02d", h, t.wMinute); return b; }
void note_rooms(const launcher::yglobby::Data& d) {
  for (const auto& r : d.rooms) {
    if (r.code.empty() || std::any_of(g_seen_rooms.begin(), g_seen_rooms.end(), [&](const SeenRoom& s) { return s.code == r.code; })) continue;
    SeenRoom s; s.code = r.code; GetLocalTime(&s.at); g_seen_rooms.push_back(s);
  }
  if (g_seen_rooms.size() > 60) g_seen_rooms.erase(g_seen_rooms.begin(), g_seen_rooms.begin() + (g_seen_rooms.size() - 60));
}
const launcher::yglobby::Room* room_by_code(const launcher::yglobby::Data& d, const std::wstring& code, int* index = nullptr) {
  for (size_t i = 0; i < d.rooms.size(); ++i) if (d.rooms[i].code == code) { if (index) *index = (int)i; return &d.rooms[i]; }
  return nullptr;
}
// The row's Join / Watch / Full, as the stable page decides it.
void room_button(HDC dc, const launcher::yglobby::Room& r, int i, double x, double y, double w, double h) {
  if (r.in_game) outline_button(dc, x, y, w, h, L"Watch", false, false, A_ROOM, i);
  else if (r.players >= r.size) { line_box(dc, x, y, w, h, 6, P.line_strong); tx(dc, L"Full", x, y + (h - 17) / 2, g_f13, P.dim, w, DT_CENTER); }
  else outline_button(dc, x, y, w, h, L"Join", true, false, A_ROOM, i);
}

// ---------------------------------------------------------------- RS7: rooms (left) and chat (right)
constexpr double kRoomsL = 244, kRoomsW = 425, kChatL = 681, kChatW = 283;
void beta_rooms(HDC dc, const launcher::yglobby::Data& d, double rt, double rb) {
  line_box(dc, kRoomsL, rt, kRoomsW, rb - rt, 10, P.line_strong);
  mt(dc, L"Public rooms", 261, rt + 21, 23, RGB(255, 255, 255));
  const bool in_room = !launcher::room::current().code.empty();
  const wchar_t* room_label = in_room ? L"Leave room" : L"Create room";
  const double cw = mw(dc, room_label, 21) * 96.0 / dpi() + 30, cx = kRoomsL + kRoomsW - 18 - cw;
  frame_button(dc, cx, rt + 14, cw, 32, room_label, 21, in_room ? A_LEAVE_ROOM : A_CREATE);
  hline(dc, kRoomsL + 1, rt + 59, kRoomsW - 2, P.soft_page);
  // The code box lives in the chat's typing line on this page (OJ: a name, a room code or a link).
  double y = rt + 60;
  if (!d.known || d.rooms.empty()) {
    RECT r = R(kRoomsL + 20, y + 30, kRoomsW - 40, 60); HGDIOBJ o = SelectObject(dc, g_f13); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, P.dim);
    const std::wstring s = d.known ? L10(L"No public rooms right now. Create one!") : status_line(L"public rooms");
    DrawTextW(dc, s.c_str(), -1, &r, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX); SelectObject(dc, o);
    return;
  }
  Scroll& s = g_list_scroll; s.area = R(kRoomsL, y, kRoomsW, rb - y); s.total = (int)d.rooms.size(); s.skip = std::clamp(s.skip, 0, std::max(0, s.total - 1)); s.fit = 0;
  const double row_h = 57.5, right = kRoomsL + kRoomsW;
  for (int i = s.skip; i < (int)d.rooms.size(); ++i) {
    const auto& r = d.rooms[i]; if (y + row_h > rb - 2) break;
    ++s.fit;
    if (i > s.skip) hline(dc, kRoomsL + 1, y - 1, kRoomsW - 2, P.soft_page);
    // the name and the seats stop 8 px short of the count (owner 12-04: "Luna's Friends room" ran over "4/6"); a
    // six-seat room keeps all its rings (they stopped at x 400)
    mt(dc, r.name, 261, y + 11, 19, RGB(240, 240, 240), right - 118 - 8 - 261);
    double sx = seats(dc, r, 261, y + 30, 18, right - 124) + 5;
    std::vector<std::pair<std::wstring, COLORREF>> words;
    words.push_back({r.host.empty() ? r.code : r.host, P.dim});
    if (r.build > 0 && r.build < 4) words.push_back({kBuild[r.build], kBuildCol[r.build]});
    words.push_back({mode_word(r), kWordMode});
    if (r.size > 2 && r.size != 4 && r.mode != 1) words.push_back({std::to_wstring(r.size) + L" seats", kWordSeats});
    for (const auto& w : rule_words(r.rules)) words.push_back({w, word_colour(w)});
    words_line(dc, words, sx, y + 31, right - 124);
    tx(dc, std::to_wstring(r.players) + L"/" + std::to_wstring(r.size), right - 118, y + 20, g_f13, P.text2, 34, DT_RIGHT);
    dot(dc, right - 76, y + 29, 7, r.in_game ? kAmber : kOk);
    room_button(dc, r, i, right - 67, y + 15, 52, 26);
    y += row_h;
  }
  scrollbar(dc, s, right - 7, rt + 64, rb - rt - 70);
}
// One join card (OM11 / RS7): when, who hosts, the room, its settings, its seats and Join.
double join_card(HDC dc, const launcher::yglobby::Data& d, const SeenRoom& seen, double y) {
  int index = -1; const auto* r = room_by_code(d, seen.code, &index); if (!r) return y;
  const double x = kChatL + 9, w = kChatW - 18, h = 96;
  box(dc, x, y, w, h, 7, &P.raised, &P.accent);
  double hx = x + 10;
  if (g_chat_times) hx += tx(dc, clock_text(seen.at), hx, y + 8, g_f12, P.dim) * 96.0 / dpi() + 6;
  const std::wstring host = r->host.empty() ? r->name : r->host;
  hx += tx(dc, host, hx, y + 8, g_f13b, RGB(255, 255, 255), x + w - 10 - hx) * 96.0 / dpi();
  tx(dc, L" is hosting", hx, y + 8, g_f13, P.text2, std::max(1.0, x + w - 10 - hx));
  tx(dc, r->name, x + 10, y + 26, g_f13b, RGB(255, 255, 255), w - 20);
  std::vector<std::pair<std::wstring, COLORREF>> words{{mode_word(*r), kWordMode}};
  for (const auto& wd : rule_words(r->rules)) words.push_back({wd, word_colour(wd)});
  words_line(dc, words, x + 10, y + 45, x + w - 10);
  double dx = x + 12;
  for (int k = 0; k < std::clamp(r->size, 1, 6); ++k, dx += 10) dot(dc, dx, y + 77, 6, k < r->players ? kOk : P.line_strong);
  tx(dc, std::to_wstring(r->players) + L"/" + std::to_wstring(r->size), dx + 4, y + 69, g_f12, P.text2);
  if (r->in_game) outline_button(dc, x + w - 116, y + 64, 106, 24, L"Watch", false, false, A_ROOM, index);
  else if (r->players >= r->size) { line_box(dc, x + w - 116, y + 64, 106, 24, 6, P.line_strong); tx(dc, L"Full", x + w - 116, y + 67, g_f13, P.dim, 106, DT_CENTER); }
  else outline_button(dc, x + w - 116, y + 64, 106, 24, L"Join", true, false, A_ROOM, index);
  return y + h + 8;
}
void beta_chat(HDC dc, const launcher::yglobby::Data& d, double rt, double rb) {
  line_box(dc, kChatL, rt, kChatW, rb - rt, 10, P.line_strong);
  mt(dc, L"Chat", 697, rt + 21, 23, RGB(255, 255, 255));
  if (d.known) tx(dc, fill(L"{} online", std::to_wstring(d.online)), 697 + mw(dc, L"Chat", 23) * 96.0 / dpi() + 14, rt + 23, g_f12, P.dim);
  hline(dc, kChatL + 1, rt + 59, kChatW - 2, P.soft_page);
  // Owner 12-04: the Join bar at the top (OJ1F's place), the chat's own line at the bottom; no Times switch.
  const double jy = rt + 68;
  box(dc, kChatL + 11, jy, kChatW - 22, 32, 7, &P.page, &P.line_strong);
  const double jw = text_w(dc, g_f13b, L"Join") * 96.0 / dpi() + 16, jx = kChatL + kChatW - 15 - jw;
  { const RECT j = R(jx, jy + 3, jw, 26); hit(j, A_JOIN_CODE); if (is_hot(A_JOIN_CODE, 0)) fill_box(dc, jx, jy + 3, jw, 26, 5, P.raised);
    tx(dc, L"Join", jx + 8, jy + 7.5, g_f13b, P.accent); }
  if (g_code) {
    place_edit(g_code, RECT{X(kChatL + 21), X(jy + 8), X(jx - 4), X(jy + 8) + X(17)});
    SendMessageW(g_code, EM_SETCUEBANNER, TRUE, (LPARAM)L10(L"Name, code or invite link").c_str());
  }
  const double iy = rb - 42;
  box(dc, kChatL + 11, iy, kChatW - 22, 32, 7, &P.page, &P.line_strong);
  const double tagw = text_w(dc, g_f13b, L"[All]") * 96.0 / dpi();
  tx(dc, L"[All]", kChatL + 21, iy + 7.5, g_f13b, RGB(255, 255, 255));
  tx(dc, L10(L"Chat opens when YouGame turns it on"), kChatL + 27 + tagw, iy + 8, g_f12, P.dim);
  // Join cards, newest at the bottom, as many as fit above the typing line.
  note_rooms(d);
  const double top = jy + 40, room = iy - 8 - top;
  std::vector<const SeenRoom*> live;
  for (const auto& s : g_seen_rooms) if (room_by_code(d, s.code)) live.push_back(&s);
  const int fit = std::max(0, (int)(room / 104));
  if (live.empty()) {
    RECT r = R(kChatL + 18, top + 20, kChatW - 36, 120); HGDIOBJ o = SelectObject(dc, g_f13); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, P.dim);
    const std::wstring s = L10(L"Rooms people open show up here with a Join button. Public chat opens here when YouGame turns it on.");
    DrawTextW(dc, s.c_str(), -1, &r, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX); SelectObject(dc, o);
    return;
  }
  double y = iy - 8 - std::min<int>(fit, (int)live.size()) * 104;
  for (size_t k = live.size() - std::min<size_t>(fit, live.size()); k < live.size(); ++k) y = join_card(dc, d, *live[k], y);
}
void beta_play_page(HDC dc, const launcher::yglobby::Data& d, double bottom) {
  // The heading, Play Melee, the queues and your rank are the stable page's (RS7 keeps them as they are).
  const double rt = 226, rb = bottom - (g_cb.status ? 50 : 18);
  beta_rooms(dc, d, rt, rb);
  beta_chat(dc, d, rt, rb);
}

// ---------------------------------------------------------------- PF2: your party on top of the rail
// The party is your room in the game until YouGame's parties are live: the same members the room shows.
double beta_party(HDC dc, const launcher::yglobby::Data& d, double x0, double y) {
  const auto lobby = launcher::yglobby::game_lobby();
  if (!lobby.active) return y;
  auto w = [](const std::string& v) { std::wstring out; const int n = MultiByteToWideChar(CP_UTF8, 0, v.data(), (int)v.size(), nullptr, 0);
    if (n > 0) { out.resize(n); MultiByteToWideChar(CP_UTF8, 0, v.data(), (int)v.size(), out.data(), n); } return out; };
  const double bx = x0, bw = 247, bh = 122;
  box(dc, bx, y, bw, bh, 9, &P.raised, &P.accent);
  mt(dc, L"Your party", bx + 13, y + 12, 18, kOk);
  const int cap = lobby.capacity > 0 ? lobby.capacity : 6;
  tx(dc, std::to_wstring(lobby.members.size()) + L"/" + std::to_wstring(cap), bx + 13 + mw(dc, L"Your party", 18) * 96.0 / dpi() + 6, y + 13, g_f12, P.dim);
  outline_button(dc, bx + bw - 76, y + 9, 64, 24, L"Leave", false, false, A_LEAVE_ROOM, 0);
  double mx = bx + 12; const double my = y + 44;
  const std::string host = lobby.host.empty() ? std::string() : lobby.host;
  int shown = 0;
  for (const auto& m : lobby.members) {
    if (shown == 3) break;
    const std::wstring name = w(m.name);
    int main = -1; std::string pic;   // their main and picture when the online list knows them (you included)
    auto same = [&](const std::wstring& a) { return _wcsicmp(a.c_str(), name.c_str()) == 0; };
    if (d.me_known && (same(d.me.name) || same(d.me.code))) { main = d.me.main; pic = d.me.avatar; }
    else for (const auto& pl : d.players) if (same(pl.name) || same(pl.code)) { main = pl.main; pic = pl.avatar; break; }
    avatar(dc, main, mx + 12, my, 32, pic, name);
    if (!host.empty() && m.name == host) tx(dc, L"★", mx + 40, my - 6, g_f12, kTier[2]);
    tx(dc, name, mx, my + 36, g_f12, P.text, 56, DT_CENTER);
    const bool leader = !host.empty() && m.name == host;
    tx(dc, leader ? L"Leader" : lobby.in_match ? L"In a match" : m.ready ? L"Ready" : L"Waiting", mx, my + 52, g_f11, leader || m.ready ? kOk : kAmber, 56, DT_CENTER);
    mx += 60; ++shown;
  }
  if (shown < 4 && (int)lobby.members.size() < cap) {   // Invite: your room's code to paste to a friend (the game's invite opens there)
    open_seat(dc, mx + 12, my, 32); tx(dc, L"+", mx + 12, my + 6, g_f15, P.accent, 32, DT_CENTER);
    tx(dc, L"Invite", mx, my + 36, g_f12, P.accent, 56, DT_CENTER);
    hit(R(mx + 4, my - 2, 48, 54), A_COPY_ROOM, 0);
  }
  return y + bh + 10;
}

// ---------------------------------------------------------------- PF2: the player menu
enum { PMI_INVITE = 1, PMI_MESSAGE, PMI_JOIN, PMI_WATCH, PMI_PROFILE, PMI_REMOVE, PMI_ADD, PMI_ACCEPT };
struct PItem { int id; const wchar_t* label; bool on; bool red; };
std::vector<PItem> pmenu_items(const launcher::yglobby::Player& pl) {
  std::vector<PItem> v;
  v.push_back({PMI_INVITE, L"Invite to party", true, false});
  v.push_back({PMI_MESSAGE, L"Message", !pl.code.empty(), false});
  v.push_back({PMI_JOIN, L"Join their room", !pl.party.empty(), false});
  v.push_back({PMI_WATCH, L"Watch", pl.in_match, false});
  v.push_back({PMI_PROFILE, L"View profile", !pl.code.empty(), false});
  if (pl.link == 1) v.push_back({PMI_REMOVE, L"Remove friend", !pl.code.empty(), true});
  else if (pl.link == 3) v.push_back({PMI_ACCEPT, L"Accept friend request", true, false});
  else if (pl.link == 0) v.push_back({PMI_ADD, L"Add friend", !pl.code.empty(), false});
  return v;
}
void beta_player_menu(HDC dc, const launcher::yglobby::Data& d, int W, int H) {
  if (g_pmenu < 0 || g_pmenu >= (int)d.players.size()) { g_pmenu = -1; return; }
  const auto& pl = d.players[g_pmenu];
  const auto items = pmenu_items(pl);
  const double mw_ = 184, ih = 31, hh = 50, mh = hh + ih * items.size() + 8;
  const double right = W * 96.0 / dpi(), bottom = H * 96.0 / dpi();
  const double x = std::clamp(g_pmenu_x, 8.0, right - mw_ - 8), y = std::clamp(g_pmenu_y, 8.0, bottom - mh - 8);
  hit(R(0, 0, right, bottom), A_PMENU_CLOSE);   // a click anywhere else closes it (hits later in the list win)
  box(dc, x + 2, y + 3, mw_, mh, 9, &P.shell, nullptr);   // its shadow
  box(dc, x, y, mw_, mh, 9, &P.raised, &P.accent);
  hit(R(x, y, mw_, mh), A_PMENU_KEEP);
  avatar(dc, pl.main, x + 11, y + 11, 26, pl.avatar, pl.name);
  tx(dc, pl.name, x + 44, y + 9, g_f13b, RGB(255, 255, 255), mw_ - 52);
  tx(dc, !pl.party.empty() ? L"In a room" : pl.in_match ? L"In a match" : L"In menus", x + 44, y + 26, g_f12, pl.in_match ? kAmber : kOk);
  hline(dc, x + 1, y + hh - 4, mw_ - 2, P.line_strong);
  double iy = y + hh;
  for (const auto& it : items) {
    if (it.on && is_hot(A_PMENU_ITEM, it.id)) fill_box(dc, x + 4, iy, mw_ - 8, ih, 5, P.soft_page);
    tx(dc, it.label, x + 13, iy + 7, g_f13, !it.on ? P.dim : it.red ? RGB(0xFF, 0x6B, 0x6B) : P.text);
    if (it.on) hit(R(x + 4, iy, mw_ - 8, ih), A_PMENU_ITEM, it.id);
    iy += ih;
  }
}
void beta_player_action(int id) {
  const auto d = launcher::yglobby::current();
  if (g_pmenu < 0 || g_pmenu >= (int)d.players.size()) { g_pmenu = -1; return; }
  const auto pl = d.players[g_pmenu]; g_pmenu = -1;
  const std::string user(pl.code.begin(), pl.code.end());
  const std::wstring page = L"https://yougame.co/u/" + std::wstring(user.begin(), user.end());
  switch (id) {
    case PMI_INVITE: { if (launcher::yglobby::repeat_press()) return; std::wstring say; launcher::yglobby::challenge(user, &say); toast(say); return; }
    case PMI_MESSAGE: ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL); toast(fill(L"Opening {}'s YouGame page: press Message there.", pl.name)); return;
    case PMI_PROFILE: ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL); return;
    case PMI_REMOVE: ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL); toast(fill(L"Remove {} on their YouGame page.", pl.name)); return;
    case PMI_JOIN: if (!pl.party.empty() && !launcher::yglobby::repeat_press()) { launcher::yglobby::join(pl.party); toast(L"Starting the game: you go into their room."); } return;
    case PMI_WATCH: toast(L"Watching in the game needs YouGame's match list and watch tickets. Not out yet."); return;
    case PMI_ADD: case PMI_ACCEPT:
      launcher::yglobby::friend_action(user, id == PMI_ACCEPT, [](const std::wstring& say) { if (g_window) PostMessageW(g_window, WM_APP + 3, 0, (LPARAM)new std::wstring(say)); });
      return;
  }
}
