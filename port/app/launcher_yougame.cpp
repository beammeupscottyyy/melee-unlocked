// SPDX-License-Identifier: GPL-2.0-or-later
#include "launcher_yougame.h"
#include "launcher_yougame_app.h"
#include "launcher_yougame_web.h"
#include "../runtime/hle/yougame_friends_room_contract.h"
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#ifdef _WIN32
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#endif
#include <bcrypt.h>
#include <winhttp.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#endif

using json = nlohmann::json;

namespace launcher::yougame {
namespace {

constexpr const char* kSlug = "melee-unlocked";
constexpr size_t kMaxRequest = 1u << 20;

const Env kProduction{"production", "https://yougame.co"};
const Env kStaging{"staging", "https://staging.yougame.co"};

struct Session {
  // Signed in on YouGame's own page in the launcher's browser view (launcher_yougame_web.h): the view
  // holds the session and makes the requests. The launcher keeps no password, token or cookie: only who
  // it is (the account's id, name and connect code).
  bool web = false;
  // Signed in through the YouGame app (sign_in_app): who the app's player is, as the app said. The session
  // is the app's; this launcher can make no request with it (the game asks the app itself).
  bool app = false;
  // Signed in by code (OAuth device code, owner 11-30): requests carry its token (token_site). Same route as web.
  bool token = false;
  std::string user_id, name, code;
};
std::wstring g_web_base;   // the browser view's folder; each YouGame site has its own under it
// launcher.ini yougame_app: 1 this launcher connected through the YouGame app (it then starts the app quietly
// when it starts), 0 Disconnect from an account the app gave, -1 neither.
int g_app_choice = -1;

std::mutex g_mutex;
// Production (owner 11-20: YouGame moved Melee Unlocked to production; staging had no test build of a new
// release, so its searches said "Test build not available"). launcher.ini yougame_env=staging switches back.
Env g_env = kProduction;
bool g_env_named = false;   // launcher.ini has a yougame_env line: the player's choice stands
Session g_session;
std::string g_build_json = "{}";
// The first GitHub release whose YouGame rows play in YouGame's pools: none older can be restarted into.
const char* const kFirstYouGameRelease = "0.9.212";
std::vector<Allowed> g_allowed;     // the builds YouGame allows, as last read
Allowed g_listed_older;             // this build not listed: the newest listed release older than it (listed_older)
Allowed g_behind;                    // the release to offer, version empty when none
std::function<std::string(const Allowed&, const std::string&)> g_restart_older;
std::function<void()> g_open_connect;   // muOpenConnect (set_open_connect)
std::function<std::string(const std::string&, bool*)> g_resolve;   // muResolve (set_resolve)
std::function<std::string()> g_lobby_view;   // muLobbyView (set_lobby_view)
std::string g_search_label;   // searching_now(): the queue of the last search ticket
ULONGLONG g_search_at = 0;
std::deque<std::string> g_tokens;   // newest first; a few, so a game still running keeps its own
uint16_t g_port = 0;
std::atomic<bool> g_bridge_up{false};

int64_t now_s() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::wstring wide(const std::string& s) {
  if (s.empty()) return {};
  std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
  return w;
}

// Tests only (MELEE_LAUNCHER_TEST): the site may be a local stand-in.
Env effective_env(Env e) {
  if (!std::getenv("MELEE_LAUNCHER_TEST")) return e;
  if (const char* v = std::getenv("MELEE_YOUGAME_SITE")) e.site = v;
  return e;
}

// ---- base64 / DPAPI for the saved session

std::string b64(const std::string& in, bool url) {
  static const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  int val = 0, bits = -6;
  for (unsigned char c : in) {
    val = (val << 8) + c; bits += 8;
    while (bits >= 0) { out.push_back(a[(val >> bits) & 0x3F]); bits -= 6; }
  }
  if (bits > -6) out.push_back(a[((val << 8) >> (bits + 8)) & 0x3F]);
  if (url) {
    for (char& c : out) c = c == '+' ? '-' : c == '/' ? '_' : c;
  } else {
    while (out.size() % 4) out.push_back('=');
  }
  return out;
}
std::string unb64(const std::string& in) {
  std::string out;
  int val = 0, bits = -8;
  for (char c : in) {
    int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 :
            c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
    if (d < 0) continue;
    val = (val << 6) + d; bits += 6;
    if (bits >= 0) { out.push_back(char((val >> bits) & 0xFF)); bits -= 8; }
  }
  return out;
}
#ifndef _WIN32
// Linux has no per-user encryption service here: the session is kept as text in launcher.ini, which
// the launcher writes readable by its owner only (0600).
std::string protect(const std::string& plain) { return "p:" + b64(plain, false); }
std::string unprotect(const std::string& text) { return text.rfind("p:", 0) == 0 ? unb64(text.substr(2)) : std::string(); }
#else
std::string protect(const std::string& plain) {
  DATA_BLOB in{(DWORD)plain.size(), (BYTE*)plain.data()}, out{};
  if (!CryptProtectData(&in, L"Melee Unlocked YouGame", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
  std::string s((const char*)out.pbData, out.cbData);
  LocalFree(out.pbData);
  return b64(s, false);
}
std::string unprotect(const std::string& text) {
  const std::string raw = unb64(text);
  DATA_BLOB in{(DWORD)raw.size(), (BYTE*)raw.data()}, out{};
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
  std::string s((const char*)out.pbData, out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return s;
}
#endif

// ---- HTTP client (WinHTTP)

struct Reply { int status = 0; std::string body; };

Reply http(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
           const std::string& body, int timeout_ms = 15000) {
#ifdef _WIN32
  URL_COMPONENTSW c{};
#else
  URL_COMPONENTS c{};   // the Linux WinHTTP stand-in's name
#endif
  c.dwStructSize = sizeof c;
  c.dwHostNameLength = c.dwUrlPathLength = c.dwExtraInfoLength = (DWORD)-1;
  std::wstring w = wide(url);
  if (!WinHttpCrackUrl(w.c_str(), 0, 0, &c)) throw std::runtime_error("|YouGame's address is invalid");
  const bool secure = c.nScheme == INTERNET_SCHEME_HTTPS;
  const std::wstring host(c.lpszHostName, c.dwHostNameLength);
  // Plain http only to this computer (the tests' stand-in).
  if (!secure && host != L"127.0.0.1" && host != L"localhost") throw std::runtime_error("|YouGame needs a secure connection");
  const std::wstring path = std::wstring(c.lpszUrlPath, c.dwUrlPathLength) + std::wstring(c.lpszExtraInfo ? c.lpszExtraInfo : L"", c.dwExtraInfoLength);
  HINTERNET session = WinHttpOpen(L"MeleeUnlockedLauncher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) throw std::runtime_error("|Networking is unavailable");
  HINTERNET conn = WinHttpConnect(session, host.c_str(), c.nPort, 0);
  HINTERNET req = conn ? WinHttpOpenRequest(conn, wide(method).c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0) : nullptr;
  Reply r;
  bool ok = false;
  if (req) {
    WinHttpSetTimeouts(req, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    std::string h;
    for (const auto& line : headers) h += line + "\r\n";
    const std::wstring wh = wide(h);
    ok = WinHttpSendRequest(req, wh.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wh.c_str(), wh.empty() ? 0 : (DWORD)-1,
                            (LPVOID)(body.empty() ? nullptr : body.data()), (DWORD)body.size(), (DWORD)body.size(), 0) &&
         WinHttpReceiveResponse(req, nullptr);
    if (ok) {
      DWORD status = 0, size = sizeof status;
      WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
      r.status = (int)status;
      char buf[8192];
      DWORD got = 0;
      while (WinHttpReadData(req, buf, sizeof buf, &got) && got) {
        r.body.append(buf, got);
        if (r.body.size() > kMaxRequest) { ok = false; break; }
      }
    }
    WinHttpCloseHandle(req);
  }
  if (conn) WinHttpCloseHandle(conn);
  WinHttpCloseHandle(session);
  if (!ok) throw std::runtime_error("|YouGame is not answering. Check your connection.");
  return r;
}

json parse_or_empty(const std::string& s) {
  json j = json::parse(s, nullptr, false);
  return j.is_discarded() ? json::object() : j;
}

// A string field of a site answer, or "" when it is missing or not a string.
std::string string_or_empty(const json& j, const char* key) {
  return j.is_object() && j.count(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

// The site's error as "code|message" for the bridge (ticket_error reads the code).
[[noreturn]] void site_error(const Reply& r, const char* fallback) {
  const json j = parse_or_empty(r.body);
  const std::string code = j.is_object() && j.count("code") && j["code"].is_string() ? j["code"].get<std::string>() : "";
  std::string message = j.is_object() && j.count("error") && j["error"].is_string() ? j["error"].get<std::string>() : fallback;
  if (j.is_object() && j.count("error_description") && j["error_description"].is_string()) message = j["error_description"];
  throw std::runtime_error(code + "|" + message);
}

// ---- the account

std::function<void()> g_on_change;   // launcher.cpp: save launcher.ini
std::atomic<bool> g_expired{false};   // YouGame said the browser view's session ended: the launcher asks for a new sign-in
bool g_old_session_line = false;      // launcher.ini still held a session of the removed password sign-in: saved again without it
void changed() { if (g_on_change) g_on_change(); }

void use_web_folder() {
  std::wstring folder;
  { std::lock_guard<std::mutex> lock(g_mutex); if (!g_web_base.empty()) folder = g_web_base + L"\\" + wide(g_env.id); }
  web::set_folder(folder);
}

// A request made by a page of YouGame's site in the launcher's browser view, with that page's session.
Reply web_site(const Env& e, const std::string& method, const std::string& path, const std::string& body) {
  use_web_folder();
  web::Reply r = web::request(e.site, method, path, body);
  // 401 right after the view opened can be the site's page still renewing its session: once more.
  if (r.status == 401) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    r = web::request(e.site, method, path, body);
  }
  if (r.status == 0) throw std::runtime_error("|YouGame is not answering. Check your connection.");
  if (r.status == 401) {
    // The site says this browser view is signed out (signed out on the site, or the session ended).
    bool was;
    { std::lock_guard<std::mutex> lock(g_mutex); was = g_session.web; if (was) g_session = Session{}; }
    if (was) { g_expired = true; changed(); }
    throw std::runtime_error("signed_out|Connect YouGame in the launcher to play YouGame modes.");
  }
  return Reply{r.status, r.body};
}

// ---- sign-in by code (launcher_yougame.h)
std::mutex g_token_mx;
std::function<std::string(bool)> g_token_source;
void set_token_source_impl(std::function<std::string(bool)> source) { std::lock_guard<std::mutex> lock(g_token_mx); g_token_source = std::move(source); }
std::string current_token(bool force) {
  std::function<std::string(bool)> f;
  { std::lock_guard<std::mutex> lock(g_token_mx); f = g_token_source; }
  return f ? f(force) : std::string();
}
// A request with the code sign-in's token. 401: the token is renewed once; still 401, the sign-in has ended.
Reply token_site(const Env& e, const std::string& method, const std::string& path, const std::string& body) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    const std::string t = current_token(attempt == 1);
    if (t.empty()) break;
    std::vector<std::string> h = {"Authorization: Bearer " + t, "Accept: application/json"};
    if (!body.empty()) h.push_back("Content-Type: application/json");
    const Reply r = http(method, e.site + path, h, body);
    if (r.status == 0) throw std::runtime_error("|YouGame is not answering. Check your connection.");
    if (r.status != 401) return r;
  }
  bool was;
  { std::lock_guard<std::mutex> lock(g_mutex); was = g_session.token && !g_session.web; if (was) g_session = Session{}; }
  if (was) { g_expired = true; changed(); }
  throw std::runtime_error("signed_out|Connect YouGame in the launcher to play YouGame modes.");
}

bool resume_token_impl(std::string* why) {
  std::string local;
  if (!why) why = &local;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_session.web || g_session.token) { *why = "already connected"; return false; }
  }
  if (current_token(false).empty()) { *why = "no saved sign-in by code"; return false; }
  Env e;
  { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
  Reply r;
  try { r = token_site(e, "GET", "/api/multiplayer/code", ""); } catch (const std::exception& x) { *why = x.what(); return false; }
  const json j = parse_or_empty(r.body);
  if (r.status != 200 || !j.is_object() || !j.count("code") || !j["code"].is_string()) {
    *why = "YouGame answered " + std::to_string(r.status) + " to the sign-in by code";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_session.web || g_session.token) return true;
    g_session = Session{};   // a code sign-in replaces an account only borrowed from the YouGame app
    g_session.token = true;
    g_session.code = j["code"];
    g_session.user_id = j.value("account", std::string());
    g_session.name = string_or_empty(j, "name");
  }
  changed();
  return true;
}

// The portable code flow (Linux). The refresh token lives in a file only this user can read.
namespace codeflow {
std::mutex mx;
std::string client, device_code, refresh, access;
std::chrono::steady_clock::time_point access_until{}, code_until{};
int interval_s = 5;
bool loaded = false;
std::string form_part(const std::string& v) {
  static const char* hexd = "0123456789ABCDEF";
  std::string o;
  for (unsigned char c : v) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else { o += '%'; o += hexd[c >> 4]; o += hexd[c & 15]; }
  }
  return o;
}
std::filesystem::path file() {
#ifdef _WIN32
  return {};
#else
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  const char* home = std::getenv("HOME");
  std::filesystem::path base = xdg && *xdg ? std::filesystem::path(xdg) : std::filesystem::path(home ? home : ".") / ".config";
  return base / "melee-unlocked" / "yougame-signin";
#endif
}
void save(const std::string& r) {
  const auto f = file();
  if (f.empty()) return;
  std::error_code ec;
  if (r.empty()) { std::filesystem::remove(f, ec); return; }
  std::filesystem::create_directories(f.parent_path(), ec);
  { std::ofstream o(f, std::ios::binary | std::ios::trunc); o << r; }
  std::filesystem::permissions(f, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::replace, ec);
}
std::string site_base() { Env e; { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); } return e.site; }
Reply post(const std::string& path, const std::string& form) {
  return http("POST", site_base() + path, {"Content-Type: application/x-www-form-urlencoded", "Accept: application/json"}, form);
}
std::string client_id() {
  if (!client.empty()) return client;
  const Reply r = http("GET", site_base() + "/oauth/game-client?game=melee-unlocked", {"Accept: application/json"}, "");
  client = parse_or_empty(r.body).value("client_id", std::string());
  return client;
}
void take(const json& t) {
  const std::string a = t.value("access_token", std::string()), r = t.value("refresh_token", std::string());
  if (!r.empty()) { refresh = r; save(r); }
  access = a;
  access_until = std::chrono::steady_clock::now() + std::chrono::seconds(std::max(60, t.value("expires_in", 3600)) - 60);
}
std::string token(bool force) {
  std::lock_guard<std::mutex> lock(mx);
  if (!loaded) {
    loaded = true;
    std::ifstream in(file(), std::ios::binary);
    std::getline(in, refresh);
  }
  if (!force && !access.empty() && std::chrono::steady_clock::now() < access_until) return access;
  if (refresh.empty()) return {};
  try {
    const std::string id = client_id();
    if (id.empty()) return {};
    const Reply r = post("/oauth/token", "grant_type=refresh_token&refresh_token=" + form_part(refresh) + "&client_id=" + form_part(id));
    const json t = parse_or_empty(r.body);
    if (r.status == 200 && t.is_object() && t.count("access_token")) { take(t); return access; }
    if (r.status == 400 && t.value("error", std::string()) == "invalid_grant") { refresh.clear(); access.clear(); save({}); }
  } catch (...) {}
  return {};
}
}  // namespace codeflow

CodePrompt code_start_impl() {
  CodePrompt p;
  try {
    std::lock_guard<std::mutex> lock(codeflow::mx);
    const std::string id = codeflow::client_id();
    if (id.empty()) { p.error = "YouGame did not answer (no game client)"; return p; }
    const Reply r = codeflow::post("/oauth/device_authorization",
        "client_id=" + codeflow::form_part(id) + "&scope=player&device_label=" + codeflow::form_part("Melee Unlocked launcher"));
    const json a = parse_or_empty(r.body);
    if (r.status != 200 || !a.is_object()) { p.error = "YouGame answered " + std::to_string(r.status); return p; }
    codeflow::device_code = a.value("device_code", std::string());
    codeflow::interval_s = std::max(2, a.value("interval", 5));
    codeflow::code_until = std::chrono::steady_clock::now() + std::chrono::seconds(std::max(60, a.value("expires_in", 600)));
    p.user_code = a.value("user_code", std::string());
    p.link = a.value("verification_uri_complete", a.value("verification_uri", std::string()));
    p.ok = !codeflow::device_code.empty() && !p.user_code.empty();
    if (!p.ok) p.error = "YouGame gave no code";
  } catch (const std::exception& x) { p.error = x.what(); }
  return p;
}
bool code_wait_impl(std::string* why) {
  std::string local;
  if (!why) why = &local;
  for (;;) {
    std::string dc, id;
    int wait_s;
    {
      std::lock_guard<std::mutex> lock(codeflow::mx);
      if (codeflow::device_code.empty()) { *why = "no code started"; return false; }
      if (std::chrono::steady_clock::now() > codeflow::code_until) { *why = "the code ran out: start again"; codeflow::device_code.clear(); return false; }
      dc = codeflow::device_code; id = codeflow::client; wait_s = codeflow::interval_s;
    }
    std::this_thread::sleep_for(std::chrono::seconds(wait_s));
    Reply r;
    try {
      r = codeflow::post("/oauth/token", "grant_type=" + codeflow::form_part("urn:ietf:params:oauth:grant-type:device_code") +
                                            "&device_code=" + codeflow::form_part(dc) + "&client_id=" + codeflow::form_part(id));
    } catch (...) { continue; }
    const json t = parse_or_empty(r.body);
    if (r.status == 200 && t.is_object() && t.count("access_token")) {
      { std::lock_guard<std::mutex> lock(codeflow::mx); codeflow::take(t); codeflow::device_code.clear(); codeflow::loaded = true; }
      set_token_source_impl([](bool force) { return codeflow::token(force); });
      return resume_token_impl(why) || [&] { std::lock_guard<std::mutex> lock(g_mutex); return g_session.token; }();
    }
    const std::string err = t.is_object() ? t.value("error", std::string()) : std::string();
    if (err == "authorization_pending") continue;
    if (err == "slow_down") { std::lock_guard<std::mutex> lock(codeflow::mx); codeflow::interval_s += 5; continue; }
    *why = err.empty() ? "YouGame answered " + std::to_string(r.status) : "YouGame said " + err;
    std::lock_guard<std::mutex> lock(codeflow::mx);
    codeflow::device_code.clear();
    return false;
  }
}
void code_forget_impl() {
  std::lock_guard<std::mutex> lock(codeflow::mx);
  codeflow::refresh.clear(); codeflow::access.clear(); codeflow::save({});
}
// Linux: the code flow's saved sign-in is the token source from the start.
void use_codeflow_source_impl() { set_token_source_impl([](bool force) { return codeflow::token(force); }); }

Reply site(const std::string& method, const std::string& path, const std::string& body) {
  Session s;
  Env e;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    s = g_session;
    e = effective_env(g_env);
  }
  if (s.token && !s.web) return token_site(e, method, path, body);
  if (!s.web) throw std::runtime_error("signed_out|Connect YouGame in the launcher to play YouGame modes.");
  return web_site(e, method, path, body);
}

// {"code": the connect code, "account": the account's id (the site's own page gets both)}
json fetch_identity() {
  const Reply r = site("GET", "/api/multiplayer/code", "");
  const json j = parse_or_empty(r.body);
  if (r.status != 200 || !j.count("code") || !j["code"].is_string()) site_error(r, "YouGame did not give a connect code");
  return j;
}
std::string fetch_code() { return fetch_identity()["code"]; }

std::string hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
  return s;
}
std::string sha256_file(const std::wstring& path) {
  std::ifstream f(std::filesystem::path(path), std::ios::binary);
  if (!f) return {};
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE h = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
  std::string out;
  if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
    std::vector<char> buf(1 << 20);
    while (f) {
      f.read(buf.data(), buf.size());
      if (f.gcount() > 0) BCryptHashData(h, (PUCHAR)buf.data(), (ULONG)f.gcount(), 0);
    }
    uint8_t digest[32];
    if (BCryptFinishHash(h, digest, sizeof digest, 0) == 0) out = hex(digest, sizeof digest);
    BCryptDestroyHash(h);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return out;
}

// "1.0.12" > "1.0.9": compared number by number.
bool newer(const std::string& a, const std::string& b) {
  size_t i = 0, j = 0;
  while (i < a.size() || j < b.size()) {
    long x = 0, y = 0;
    while (i < a.size() && a[i] != '.') x = x * 10 + (std::isdigit((unsigned char)a[i]) ? a[i] - '0' : 0), ++i;
    while (j < b.size() && b[j] != '.') y = y * 10 + (std::isdigit((unsigned char)b[j]) ? b[j] - '0' : 0), ++j;
    if (x != y) return x > y;
    ++i; ++j;
  }
  return false;
}

Backend real_backend() {
  Backend b;
  b.behind = [] { return behind(); };
  b.listed_older = [] { return listed_older(); };
  b.restart_older = [](const std::string& mode) {
    Allowed target;
    std::function<std::string(const Allowed&, const std::string&)> handler;
    { std::lock_guard<std::mutex> lock(g_mutex); target = g_behind.version.empty() ? g_listed_older : g_behind; handler = g_restart_older; }
    if (target.version.empty()) return std::string("YouGame allows this version now. Search again.");
    if (!target.restart) return std::string("That version cannot be started from here.");
    return handler ? handler(target, mode) : std::string("This launcher cannot switch versions.");
  };
  // The bridge asks YouGame with the launcher's own (web) session only: an account the YouGame app gave can make
  // no request here, so the game hears "not signed in" and says to connect in the launcher.
  b.account = [] { Account a = account(); if (a.app) a.signed_in = false; return a; };
  b.open_connect = [] {
    std::function<void()> handler;
    { std::lock_guard<std::mutex> lock(g_mutex); handler = g_open_connect; }
    if (!handler) return false;
    handler();
    return true;
  };
  b.lobby_view = [] {
    std::function<std::string()> handler;
    { std::lock_guard<std::mutex> lock(g_mutex); handler = g_lobby_view; }
    return handler ? handler() : std::string();
  };
  b.resolve = [](const std::string& typed, bool* lobby) {
    std::function<std::string(const std::string&, bool*)> handler;
    { std::lock_guard<std::mutex> lock(g_mutex); handler = g_resolve; }
    return handler ? handler(typed, lobby) : std::string();
  };
  b.player_id = [] { std::lock_guard<std::mutex> lock(g_mutex); return g_session.user_id; };
  b.code = [] {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      if (!g_session.code.empty()) return json{{"code", g_session.code}}.dump();
    }
    const json identity = fetch_identity();
    const std::string code = identity["code"];
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_session.code = code;
      if (g_session.user_id.empty()) g_session.user_id = identity.value("account", std::string());
    }
    changed();
    return json{{"code", code}}.dump();
  };
  b.rank = [](const std::string& mode) {
    const Reply r = site("GET", std::string("/api/multiplayer/rank?slug=") + kSlug + "&mode=" + mode + "&self=1", "");
    if (r.status != 200) site_error(r, "Could not load your YouGame rank");
    return r.body;
  };
  b.ticket = [](const std::string& body) {
    const Reply r = site("POST", "/api/multiplayer/ticket", body);
    const json j = parse_or_empty(r.body);
    if (r.status != 200 || (j.is_object() && j.count("error"))) site_error(r, "YouGame could not find a match");
    return r.body;
  };
  return b;
}

// ---- the bridge server

std::string http_response(const BridgeReply& r) {
  return "HTTP/1.1 " + std::to_string(r.status) + (r.status == 200 ? " OK" : " Error") +
         "\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
         std::to_string(r.body.size()) + "\r\n\r\n" + r.body;
}

void serve(SOCKET s) {
#ifdef _WIN32
  DWORD timeout = 5000;
#else
  timeval timeout{5, 0};
#endif
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof timeout);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof timeout);
  std::string data;
  HttpRequest req;
  int state = 0;
  char buf[8192];
  while (state == 0) {
    const int n = recv(s, buf, sizeof buf, 0);
    if (n <= 0) break;
    data.append(buf, n);
    state = parse_request(data, req);
  }
  BridgeReply reply;
  if (state == 1) {
    std::vector<std::string> tokens;
    std::string build;
    uint16_t port;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      tokens.assign(g_tokens.begin(), g_tokens.end());
      build = g_build_json;
      port = g_port;
    }
    reply = handle(req, tokens, port, real_backend(), build);
  } else {
    reply = {400, R"({"ok":false,"error":"Bad request"})"};
  }
  const std::string out = http_response(reply);
  send(s, out.data(), (int)out.size(), 0);
  shutdown(s, SD_SEND);
  closesocket(s);
}

json error_json(const std::string& code_and_message) {
  const size_t bar = code_and_message.find('|');
  json j{{"ok", false}};
  if (bar == std::string::npos) { j["error"] = code_and_message; return j; }
  j["error"] = code_and_message.substr(bar + 1);
  if (bar > 0) j["code"] = code_and_message.substr(0, bar);
  return j;
}

}  // namespace

// The sign-in by code's public face (launcher_yougame.h).
void set_token_source(std::function<std::string(bool)> source) { set_token_source_impl(std::move(source)); }
bool resume_token(std::string* why) { return resume_token_impl(why); }
CodePrompt code_start() { return code_start_impl(); }
bool code_wait(std::string* why) { return code_wait_impl(why); }
void code_forget() { code_forget_impl(); }
void use_codeflow_source() { use_codeflow_source_impl(); }

// ---------------------------------------------------------------- public

const Env& env() { static thread_local Env e; std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); return e; }

void set_env(const std::string& id) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const Env& next = id == "staging" ? kStaging : kProduction;
  if (next.id != g_env.id) g_session = Session{};
  g_env = next;
}

bool g_extension = false;
bool extension() { std::lock_guard<std::mutex> lock(g_mutex); return g_extension; }
void set_extension(bool on) { std::lock_guard<std::mutex> lock(g_mutex); g_extension = on; }

bool load_line(const std::string& line) {
  if (line.rfind("yougame_extension=", 0) == 0) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_extension = line.substr(18) == "1";
    return true;
  }
  if (line.rfind("yougame_env=", 0) == 0) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_env = line.substr(12) == "staging" ? kStaging : kProduction;
    g_env_named = true;
    return true;
  }
  if (line.rfind("yougame_app=", 0) == 0) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_app_choice = line.substr(12) == "0" ? 0 : line.substr(12) == "1" ? 1 : -1;
    return true;
  }
  if (line.rfind("yougame_session=", 0) == 0) {
    const json j = parse_or_empty(unprotect(line.substr(16)));
    std::lock_guard<std::mutex> lock(g_mutex);
    // Only a browser-view sign-in is a session. A line saved by the removed password sign-in (its tokens)
    // is not used and is not written back: the next save of launcher.ini drops it.
    if (j.is_object() && j.value("web", false) && j.value("env", "") == g_env.id) {
      g_session.web = true;
      g_session.user_id = j.value("user", "");
      g_session.name = j.value("name", "");
      g_session.code = j.value("code", "");
    } else {
      g_old_session_line = true;
    }
    return true;
  }
  return false;
}

std::string ini_lines() {
  std::lock_guard<std::mutex> lock(g_mutex);
  std::string out;
  if (g_env.id != "production" || g_env_named) out += "yougame_env=" + g_env.id + "\n";   // a named site stays named
  if (g_extension) out += "yougame_extension=1\n";
  if (g_app_choice >= 0) out += "yougame_app=" + std::to_string(g_app_choice) + "\n";
  // An account the YouGame app gave is not kept: the launcher asks the app again when it starts.
  if (g_session.web) {
    // The browser view holds the session: only who it is goes here.
    const json j{{"env", g_env.id}, {"web", true}, {"user", g_session.user_id}, {"name", g_session.name}, {"code", g_session.code}};
    const std::string sealed = protect(j.dump());
    if (!sealed.empty()) out += "yougame_session=" + sealed + "\n";
  }
  return out;
}

Account account() {
  std::lock_guard<std::mutex> lock(g_mutex);
  Account a;
  a.signed_in = g_session.web || g_session.app || g_session.token;
  a.app = g_session.app && !g_session.web && !g_session.token;
  a.code = g_session.code;
  // The name opponents see: the account's own, else the tag of its connect code.
  a.name = !g_session.name.empty() ? g_session.name
         : !g_session.code.empty() ? g_session.code.substr(0, g_session.code.find('#')) : std::string("Player");
  return a;
}

void set_web_folder(const std::wstring& base) {
  { std::lock_guard<std::mutex> lock(g_mutex); g_web_base = base; }
  use_web_folder();
}

bool web_sign_in_available() { return web::supported(); }
bool install_web_runtime(std::string* why) { return web::install_runtime(why); }

bool take_expired() { return g_expired.exchange(false); }

bool sign_in_web(void* owner_window, std::string* error, const std::string& test_script, bool again,
                 const std::wstring& title) {
  Env e;
  { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
  use_web_folder();
  g_expired = false;
  // Signed in is what the site's own page is told: the connect code route answers it.
  if (!web::sign_in(owner_window, e.site, "/api/multiplayer/code", error, test_script,
                    !title.empty() ? title : again ? L"Your YouGame sign-in ended. Sign in again" : L"Sign in to YouGame")) return false;
  try {
    const web::Reply r = web::request(e.site, "GET", "/api/multiplayer/code", "");
    const json j = parse_or_empty(r.body);
    if (r.status != 200 || !j.count("code") || !j["code"].is_string()) {
      if (error) *error = "YouGame did not sign you in. Try again.";
      return false;
    }
    Session s;
    s.web = true;
    s.code = j["code"];
    s.user_id = j.value("account", std::string());
    s.name = string_or_empty(j, "name");
    { std::lock_guard<std::mutex> lock(g_mutex); g_session = s; }
    changed();
    return true;
  } catch (const std::exception&) {
    if (error) *error = "YouGame did not sign you in. Try again.";
    return false;
  }
}

void warm() {
  { std::lock_guard<std::mutex> lock(g_mutex); if (!g_session.web) return; }
  use_web_folder();
  std::thread([] {
    try {
      // The site's own answer for this session: the connect code (it also says when the session ended).
      const json identity = fetch_identity();
      bool differs;
      {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_session.web) return;
        const std::string code = identity["code"];
        differs = g_session.code != code;
        g_session.code = code;
        if (identity.count("account") && identity["account"].is_string()) g_session.user_id = identity["account"];
        // The gamer tag (a site older than this field sends none: the name stays as it was).
        const std::string name = string_or_empty(identity, "name");
        if (!name.empty()) { differs = differs || g_session.name != name; g_session.name = name; }
      }
      if (differs) changed();
    } catch (const std::exception&) {
    }
  }).detach();
}

bool app_expected() {
  bool staging;
  { std::lock_guard<std::mutex> lock(g_mutex); staging = g_env.id == "staging"; }
  return app::running(staging) || app::installed(staging);
}

bool start_app_quietly(std::string* detail) {
  auto say = [&](const std::string& s) { if (detail) *detail = s; };
  if (std::getenv("MELEE_LAUNCHER_TEST") && !std::getenv("MELEE_LAUNCHER_TEST_YOUGAME_APP")) { say("test run: the YouGame app is not started"); return false; }
  bool staging;
  { std::lock_guard<std::mutex> lock(g_mutex); staging = g_env.id == "staging"; }
  const std::string name = staging ? "YouGame Staging" : "YouGame";
  if (app::running(staging)) { say("the " + name + " app is running"); return true; }
  if (!app::installed(staging)) { say("the " + name + " app is not installed, so the extension has nothing to show"); return false; }
  const auto t0 = std::chrono::steady_clock::now();
  const bool up = app::start(staging, 25000);
  const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  say("the " + name + " app was started quietly (tray); its channel " + (up ? "came up after " : "did not come up in ") + std::to_string(ms) + " ms");
  return up;
}

// This launcher's YouGame app is running (its channel's pipe is there); never the other environment's.
bool app_running() {
  bool staging;
  { std::lock_guard<std::mutex> lock(g_mutex); staging = g_env.id == "staging"; }
  return app::running(staging);
}

// The extension's app for this launcher's YouGame is neither installed nor running: what the launcher tells the
// player (empty when the app is there). Player report 11-21: a computer with only the YouGame Staging app got no
// extension and no word why; since 0.9.993 the launcher and game use YouGame (production) only, so the other
// environment's app is never used for the extension.
std::string extension_app_missing() {
  bool staging;
  { std::lock_guard<std::mutex> lock(g_mutex); staging = g_env.id == "staging"; }
  if (app::installed(staging) || app::running(staging)) return {};
  const std::string name = staging ? "YouGame Staging" : "YouGame";
  const bool other = app::installed(!staging) || app::running(!staging);
  return "Launch with YouGame extension needs the " + name + " app" +
         (other ? std::string(". This computer has only ") + (staging ? "YouGame" : "YouGame Staging") + ", which this version does not use."
                : ", which is not installed.") +
         " YouGame matches work without it.\n\nOpen the page where the " + name + " app downloads?";
}

bool adopt_staging_app() {
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_env_named || g_env.id != "production") return false;
  }
  // Test runs only (MELEE_LAUNCHER_TEST): MELEE_LAUNCHER_TEST_YG_APPS=staging|production|both|none says which
  // YouGame apps this computer has, instead of the registry.
  const char* apps = std::getenv("MELEE_LAUNCHER_TEST") ? std::getenv("MELEE_LAUNCHER_TEST_YG_APPS") : nullptr;
  const std::string a = apps ? apps : "";
  const bool production = apps ? (a == "production" || a == "both") : (app::installed(false) || app::running(false));
  const bool staging = apps ? (a == "staging" || a == "both") : (app::installed(true) || app::running(true));
  if (production || !staging) return false;
  set_env("staging");
  std::lock_guard<std::mutex> lock(g_mutex);
  g_env_named = true;
  return true;
}

bool app_declined() { std::lock_guard<std::mutex> lock(g_mutex); return g_app_choice == 0; }
bool app_used_before() { std::lock_guard<std::mutex> lock(g_mutex); return g_app_choice == 1; }

bool resume_web(std::string* why) {
  std::string local;
  if (!why) why = &local;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_session.web || g_session.app) { *why = "already connected"; return false; }
  }
  use_web_folder();
  if (!web::supported()) { *why = "Microsoft Edge WebView2 is not available on this computer"; return false; }
  if (!web::remembered()) { *why = "no saved sign-in in the launcher's browser view (Connect signs in)"; return false; }
  Env e;
  { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
  // The site's own answer for the view's saved session (as warm() asks it): 200 with a code is signed in.
  const web::Reply r = web::request(e.site, "GET", "/api/multiplayer/code", "");
  const json j = parse_or_empty(r.body);
  if (r.status != 200 || !j.is_object() || !j.count("code") || !j["code"].is_string()) {
    // The answer's first line only (an error page can be long); never the session itself.
    std::string body = r.body.substr(0, r.body.find('\n')).substr(0, 160);
    *why = r.status == 0 ? "YouGame did not answer (no connection, or no answer within the time limit" +
                               (body.empty() ? std::string(")") : ": " + body + ")")
         : r.status == 401 || r.status == 403 ? "YouGame answered " + std::to_string(r.status) +
                                                    ": the saved sign-in has ended (Connect signs in again)"
         : r.status == 200 ? "YouGame answered 200 without an account code"
         : "YouGame answered " + std::to_string(r.status) + (body.empty() ? std::string() : ": " + body);
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_session.web || g_session.app) return true;
    g_session = Session{};
    g_session.web = true;
    g_session.code = j["code"];
    g_session.user_id = j.value("account", std::string());
    g_session.name = string_or_empty(j, "name");
  }
  changed();
  return true;
}

// A read with the launcher's own YouGame sign-in (its web view), for the Multiplayer Lobby page. Never throws.
int site_get(const std::string& path, std::string* body) {
  try { const Reply r = site("GET", path, ""); if (body) *body = r.body; return r.status; } catch (...) { return 0; }
}
int site_public_get(const std::string& path, std::string* body) {
  try {
    Env e;
    { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
    const Reply r = http("GET", e.site + path, {"Accept: application/json"}, "");
    if (body) *body = r.body;
    return r.status;
  } catch (...) { return 0; }
}
bool staging_env() { std::lock_guard<std::mutex> lock(g_mutex); return g_env.id == "staging"; }
std::string site_url() { std::lock_guard<std::mutex> lock(g_mutex); return g_env.site; }

AppSignIn sign_in_app(bool may_start, const std::string& version, std::string* detail) {
  // Every step goes into *detail ("; " between), for the launcher's log.
  std::string steps;
  auto step = [&](const std::string& s) { steps += (steps.empty() ? "" : "; ") + s; if (detail) *detail = steps; };
  Env e;
  { std::lock_guard<std::mutex> lock(g_mutex); e = g_env; }
  // Test runs (MELEE_LAUNCHER_TEST) never ask the player's own app unless MELEE_LAUNCHER_TEST_YOUGAME_APP=1.
  if (std::getenv("MELEE_LAUNCHER_TEST") && !std::getenv("MELEE_LAUNCHER_TEST_YOUGAME_APP")) { step("test run"); return AppSignIn::kNoApp; }
  const bool staging = e.id == "staging";
  const char* app_name = staging ? "YouGame Staging" : "YouGame";
  if (app::running(staging)) {
    step(std::string(app_name) + " app running");
  } else {
    if (!app::installed(staging)) { step(std::string(app_name) + " app not installed"); return AppSignIn::kNoApp; }
    if (!may_start) { step(std::string(app_name) + " app installed, not running (not started)"); return AppSignIn::kNoApp; }
    step(std::string(app_name) + " app installed, not running: starting it quietly (tray)");
    const auto t0 = std::chrono::steady_clock::now();
    const bool up = app::start(staging, 25000);
    const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    if (!up) { step("its channel did not come up in " + std::to_string(ms) + " ms"); return AppSignIn::kNoAnswer; }
    step("its channel came up after " + std::to_string(ms) + " ms");
  }
  const app::Answer a = app::ask(staging, version);
  switch (a.state) {
    case app::Answer::kSignedIn: {
      Session s;
      s.app = true;
      s.user_id = a.player_id;
      s.name = a.name;
      s.code = a.code;
      {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_session.web || g_env.id != e.id) { step("signed in on this launcher meanwhile"); return AppSignIn::kSignedIn; }
        if (!may_start && g_app_choice == 0) { step("Disconnect was chosen meanwhile"); return AppSignIn::kSignedOut; }
        g_session = s;
        g_app_choice = 1;   // the launcher starts the app quietly next time, to take this account again
      }
      changed();
      step(std::string("the app says signed in") + (a.code.empty() ? " (no connect code)" : ""));
      return AppSignIn::kSignedIn;
    }
    case app::Answer::kSignedOut: step("the app says signed out"); return AppSignIn::kSignedOut;
    case app::Answer::kNotRunning: step("the app's channel is gone"); return AppSignIn::kNoApp;
    case app::Answer::kRefused: step("the app refused (" + a.why + ")"); return AppSignIn::kNoAnswer;
    case app::Answer::kNoAnswer: break;
  }
  step("the app did not answer (" + a.why + ")");
  return AppSignIn::kNoAnswer;
}

void sign_out() {
  bool web_session, app_session;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    web_session = g_session.web;
    app_session = g_session.app && !g_session.web;
    // An account the app gave: the launcher stops taking it by itself (Connect takes it again).
    if (app_session) g_app_choice = 0;
    g_session = Session{};
  }
  changed();
  if (app_session) return;   // the app keeps its own sign-in; this launcher held nothing of it
  // The browser view's session goes with its folder (only when this launcher has one).
  use_web_folder();
  if (web_session || web::remembered()) web::sign_out();
}

void set_on_session_change(std::function<void()> callback) {
  g_on_change = std::move(callback);
  // launcher.ini is written again at once when it still held the removed password sign-in's session.
  bool old;
  { std::lock_guard<std::mutex> lock(g_mutex); old = g_old_session_line; g_old_session_line = false; }
  if (old) changed();
}

std::string game_page() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_env.site + "/g/" + kSlug;   // always the real site, never a test stand-in
}

// Open YouGame (owner 11-19: the app, not the site): the installed YouGame app for this environment
// (YouGame Staging for staging), at the Melee Unlocked page; without that app, the same site's desktop
// page, where the app downloads (staging.yougame.co/desktop for staging, as the game's Get YouGame).
std::string open_target() {
  std::string id, site;
  { std::lock_guard<std::mutex> lock(g_mutex); id = g_env.id; site = g_env.site; }
  const std::string scheme = id == "staging" ? "yougame-staging" : "yougame";
#ifdef _WIN32
  const std::string user = "Software\\Classes\\" + scheme + "\\shell\\open\\command", root = scheme + "\\shell\\open\\command";
  HKEY h = nullptr;
  if (RegOpenKeyExA(HKEY_CURRENT_USER, user.c_str(), 0, KEY_READ, &h) == ERROR_SUCCESS ||
      RegOpenKeyExA(HKEY_CLASSES_ROOT, root.c_str(), 0, KEY_READ, &h) == ERROR_SUCCESS) {
    RegCloseKey(h);
    return scheme + "://g/" + kSlug;
  }
#endif
  return site + "/desktop";   // Linux: the site's desktop page (no app registry to ask)
}

bool start_bridge(std::string* error) {
  if (g_bridge_up) return true;
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { if (error) *error = "networking unavailable"; return false; }
  SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) { if (error) *error = "no socket"; return false; }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
#ifdef _WIN32
  BOOL exclusive = TRUE;
  setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&exclusive, sizeof exclusive);
  int len = sizeof addr;
#else
  socklen_t len = sizeof addr;
#endif
  if (bind(listener, (sockaddr*)&addr, sizeof addr) != 0 || listen(listener, 16) != 0 ||
      getsockname(listener, (sockaddr*)&addr, &len) != 0) {
    closesocket(listener);
    if (error) *error = "cannot listen on this computer";
    return false;
  }
  { std::lock_guard<std::mutex> lock(g_mutex); g_port = ntohs(addr.sin_port); }
  g_bridge_up = true;
  std::thread([listener] {
    for (;;) {
      SOCKET s = accept(listener, nullptr, nullptr);
      if (s == INVALID_SOCKET) continue;
      std::thread(serve, s).detach();
    }
  }).detach();
  return true;
}

std::string bridge_url() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_port ? "http://127.0.0.1:" + std::to_string(g_port) : std::string();
}

std::string new_launch_token() {
  uint8_t bytes[24];
  BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  const std::string token = b64(std::string((const char*)bytes, sizeof bytes), true);
  std::lock_guard<std::mutex> lock(g_mutex);
  g_tokens.push_front(token);
  while (g_tokens.size() > 4) g_tokens.pop_back();
  return token;
}

// The builds YouGame allows. Assumed route until YouGame names its own: GET /api/native/builds
// ?slug=melee-unlocked -> {"allowed":[{"version","exe_sha256","game_sha256"}]}. Anything else
// (no route, an error, no list) means nothing is known, and the game offers no other version.
std::vector<Allowed> allowed_builds() {
  std::vector<Allowed> out;
  try {
    Env e;
    { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
    const Reply r = http("GET", e.site + "/api/native/builds?slug=" + kSlug, {"Accept: application/json"}, "", 8000);
    const json j = parse_or_empty(r.body);
    if (r.status != 200 || !j.count("allowed") || !j["allowed"].is_array()) return out;
    for (const json& a : j["allowed"])
      if (a.is_object() && a.count("version") && a["version"].is_string())
        out.push_back({a["version"], a.value("exe_sha256", ""), a.value("game_sha256", "")});
  } catch (const std::exception&) {
  }
  return out;
}

// Until the site has that route: the release YouGame's own Melee Unlocked build sits on, read from its
// public source releases (tags "v<our version>-yg<its build>", newest first). One entry, no hashes:
// the version alone says whether this build shares YouGame's pool (the pool key carries it).
// YouGame's own record of this release (its listing's buildId): the site takes a Doubles home only from a build
// it lists (native_build). Its passive sync lists every Melee Unlocked GitHub release; the public listing page
// names each record as {"buildId","version","platform"}, the version being ours or ours with a suffix
// ("0.9.217-online-test.122.24"). Empty until the listing has this release.
// The page's build records, read once: {"buildId","version","platform"} each, escaped inside its script.
std::vector<ListedBuild> listed_builds(const std::string& page) {
  std::string b;
  b.reserve(page.size());
  for (char c : page) if (c != '\\') b += c;
  std::vector<ListedBuild> out;
  static const std::string kId = "\"buildId\":\"", kVersion = "\",\"version\":\"", kPlatform = "\",\"platform\":\"";
  for (size_t at = b.find(kId); at != std::string::npos; at = b.find(kId, at + kId.size())) {
    const size_t id = at + kId.size();
    if (id + 36 + kVersion.size() > b.size()) break;
    if (b.compare(id + 36, kVersion.size(), kVersion) != 0) continue;
    const size_t v = id + 36 + kVersion.size(), v_end = b.find('"', v);
    if (v_end == std::string::npos || v_end - v > 48 || b.compare(v_end, kPlatform.size(), kPlatform) != 0) continue;
    const size_t p = v_end + kPlatform.size(), p_end = b.find('"', p);
    if (p_end == std::string::npos || p_end - p > 16) continue;
    out.push_back({b.substr(id, 36), b.substr(v, v_end - v), b.substr(p, p_end - p)});
  }
  return out;
}
// The native_build a ticket names, as the YouGame app's page names it: YouGame's record of this release for
// this platform, so app players and launcher players on one release meet in one queue. Never another
// build's record: a release YouGame does not list yet names none and meets launcher players only. "" then.
std::string native_build_from_listing(const std::string& page, const std::string& version, const char* platform) {
  std::string found;
  const std::vector<ListedBuild> builds = listed_builds(page);
  for (const ListedBuild& r : builds)   // the page lists oldest first: keep the newest
    if (r.platform == platform && (r.version == version || r.version.rfind(version + "-", 0) == 0)) found = r.id;
  if (!found.empty() || version.empty()) return found;
  // From 11-23 the page numbers YouGame's native builds ("103") instead of naming the release; only its newest
  // release is named ("latest":{..."title":"Melee Unlocked 1.0.19"}). This build is that release: the
  // platform's highest numbered build is its record. Any other release still names none.
  std::string b;
  for (char c : page) if (c != '\\') b += c;
  static const std::string kLatest = "\"latest\":{", kTitle = "\"title\":\"Melee Unlocked ";
  // 11-27: the page says "latest":null and names its current release as the game's version instead
  // ("version":"v1.0.34", the release tag); its numbered builds are still that release's records. Read only the
  // old way, every launcher Doubles home was refused as "not listed yet" (a player's 1.0.34 log, 11-27).
  const bool named_as_version = b.find("\"version\":\"v" + version + "\"") != std::string::npos;
  if (!named_as_version) {
    const size_t latest = b.find(kLatest);
    if (latest == std::string::npos) return found;
    const size_t close = b.find('}', latest), title = b.find(kTitle, latest);
    if (title == std::string::npos || (close != std::string::npos && title > close)) return found;
    const size_t v = title + kTitle.size(), v_end = b.find('"', v);
    if (v_end == std::string::npos || b.compare(v, v_end - v, version) != 0) return found;
  }
  long best = -1;
  for (const ListedBuild& r : builds) {
    if (r.platform != platform || r.version.empty() || r.version.size() > 9 ||
        r.version.find_first_not_of("0123456789") != std::string::npos)
      continue;
    const long n = std::atol(r.version.c_str());
    if (n > best) { best = n; found = r.id; }
  }
  return found;
}
std::string listed_build_id(const std::string& version) {
  static std::mutex m;
  static std::string cached_for, cached_id;
  static uint64_t cached_at = 0;
  const uint64_t now = (uint64_t)GetTickCount64();
  {
    std::lock_guard<std::mutex> lock(m);
    if (cached_for == version && now - cached_at < 60000) return cached_id;   // read again once a minute
  }
  std::string found;
  bool read = false;
  try {
    Env e;
    { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
    const Reply r = http("GET", e.site + "/g/" + kSlug, {"Accept: text/html", "User-Agent: MeleeUnlocked-Launcher"}, "", 8000);
    if (r.status == 200) {
#ifdef _WIN32
      found = native_build_from_listing(r.body, version, "windows");
#else
      found = native_build_from_listing(r.body, version, "linux");
#endif
      read = true;
    }
  } catch (const std::exception&) {
  }
  std::lock_guard<std::mutex> lock(m);
  if (read || cached_for != version) { cached_id = found; }   // a failed read keeps the last answer
  cached_for = version; cached_at = now;
  return cached_id;
}

// Dotted numbers, so 1.0.52 is newer than 1.0.9. A non-numeric piece compares as text after the numbers.
int version_rank(const std::string& a, const std::string& b) {
  size_t ia = 0, ib = 0;
  while (ia < a.size() || ib < b.size()) {
    long na = 0, nb = 0;
    bool da = false, db = false;
    while (ia < a.size() && std::isdigit((unsigned char)a[ia])) { da = true; na = na * 10 + (a[ia++] - '0'); }
    while (ib < b.size() && std::isdigit((unsigned char)b[ib])) { db = true; nb = nb * 10 + (b[ib++] - '0'); }
    if (da || db) {
      if (na != nb) return na < nb ? -1 : 1;
    } else {
      const unsigned char ca = ia < a.size() ? (unsigned char)a[ia] : 0;
      const unsigned char cb = ib < b.size() ? (unsigned char)b[ib] : 0;
      if (ca != cb) return ca < cb ? -1 : 1;
      if (!ca) return 0;
    }
    if (ia < a.size() && a[ia] == '.') ++ia;
    if (ib < b.size() && b[ib] == '.') ++ib;
  }
  return 0;
}

// The Windows (or Linux) build the listing page is handing out: the newest record for this platform.
// Used when this release is not listed yet. Ranked already searches that pool. Doubles used to refuse
// the home until this exact release appeared, so the select stayed on "Waiting for players".
std::string handed_out_build() {
  std::string page;
  try {
    Env e;
    { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
    const Reply r = http("GET", e.site + "/g/" + kSlug, {"Accept: text/html", "User-Agent: MeleeUnlocked-Launcher"}, "", 8000);
    if (r.status == 200) page = r.body;
  } catch (const std::exception&) {
  }
  if (page.empty()) return {};
#ifdef _WIN32
  const char* platform = "windows";
#else
  const char* platform = "linux";
#endif
  std::string best_id, best_ver;
  for (const ListedBuild& row : listed_builds(page)) {
    if (row.platform != platform || row.id.empty() || row.version.empty()) continue;
    if (best_ver.empty() || version_rank(row.version, best_ver) > 0) { best_ver = row.version; best_id = row.id; }
  }
  return best_id;
}

// This release's listed build, or the one the page is handing out when this release is not listed yet.
std::string doubles_listed_build(const std::string& version) {
  if (const std::string own = listed_build_id(version); !own.empty()) return own;
  return handed_out_build();
}

// The release whose pool this build's YouGame rows search (owner 11-19: a new release plays YouGame at once,
// with whoever is on the build YouGame hands out). YouGame's own builds before 0.9.990 key their rooms by
// their release ("mu-0.9.218-p2" for 0.9.218-online-test.122.31), so while the newest Windows build the site lists is one
// of those, this build searches under that version. From 0.9.990 on every release shares one key
// (yougame_compatibility.h pool_version): "" here, as when the page cannot be read.
// Test launchers only (MELEE_LAUNCHER_TEST): MELEE_LAUNCHER_TEST_YOUGAME_POOL names the version, "any" the shared key.
std::vector<int> version_numbers(const std::string& v) {
  std::vector<int> out;
  for (size_t i = 0; i < v.size();) {
    if (!std::isdigit((unsigned char)v[i])) { ++i; continue; }
    int n = 0;
    for (; i < v.size() && std::isdigit((unsigned char)v[i]); ++i) n = n * 10 + (v[i] - '0');
    out.push_back(n);
  }
  return out;
}
std::string pool_from_listing(const std::string& b) {
  std::string newest;
  for (size_t at = b.find("buildId"); at != std::string::npos; at = b.find("buildId", at + 7)) {
    std::string w;
    for (size_t i = at; i < b.size() && w.size() < 260; ++i) if (b[i] != '\\') w += b[i];
    auto field = [&](const char* key) {
      const std::string k = std::string("\"") + key + "\":\"";
      const size_t p = w.find(k);
      if (p == std::string::npos) return std::string();
      const size_t s = p + k.size(), e2 = w.find('"', s);
      return e2 == std::string::npos ? std::string() : w.substr(s, e2 - s);
    };
    const std::string v = field("version");
    // One pool for every platform of this build: the Windows listing names it.
    // (The window starts inside this record's "buildId" key, so only the fields after it are read.)
    if (w.find("\"version\":\"") > 60 || field("platform") != "windows" || v.empty() || v.size() > 48) continue;
    if (v.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") != std::string::npos) continue;
    if (version_numbers(v).size() < 3) continue;
    if (newest.empty() || version_numbers(newest) < version_numbers(v)) newest = v;
  }
  if (newest.empty()) return {};
  const std::vector<int> n = version_numbers(newest);
  const std::vector<int> shared{0, 9, 990};
  if (!(std::vector<int>(n.begin(), n.begin() + 3) < shared)) return {};   // 0.9.990 on: the shared key
  // Those builds key their rooms by the release alone ("mu-0.9.218-p2"): the label after it
  // ("-online-test.122.31") names the build, not the pool.
  return newest.substr(0, newest.find('-'));
}
// Whether the last listed_pool_version() read YouGame's page (a failed read also answers "").
std::atomic<bool> g_listing_read{false};
std::string listed_pool_version() {
  g_listing_read = false;
  if (const char* forced = std::getenv("MELEE_LAUNCHER_TEST") ? std::getenv("MELEE_LAUNCHER_TEST_YOUGAME_POOL") : nullptr) { g_listing_read = true; return std::string(forced) == "any" ? std::string() : forced; }
  try {
    Env e;
    { std::lock_guard<std::mutex> lock(g_mutex); e = effective_env(g_env); }
    const Reply r = http("GET", e.site + "/g/" + kSlug, {"Accept: text/html", "User-Agent: MeleeUnlocked-Launcher"}, "", 8000);
    if (r.status != 200) return {};
    g_listing_read = true;
    return pool_from_listing(r.body);
  } catch (const std::exception&) {
    return {};
  }
}

std::vector<Allowed> allowed_from_releases() {
  std::vector<Allowed> out;
  try {
    const Reply r = http("GET", "https://api.github.com/repos/yougame-co/melee-unlocked-public/releases?per_page=5",
                         {"Accept: application/vnd.github+json", "User-Agent: MeleeUnlocked-Launcher"}, "", 8000);
    const json j = parse_or_empty(r.body);
    if (r.status != 200 || !j.is_array()) return out;
    for (const json& rel : j) {
      if (!rel.is_object() || rel.value("draft", false)) continue;
      const std::string tag = rel.value("tag_name", "");
      const size_t cut = tag.find("-yg");
      if (tag.size() < 2 || tag[0] != 'v' || cut == std::string::npos) continue;
      const std::string version = tag.substr(1, cut - 1);
      if (version.empty() || version.find_first_not_of("0123456789.") != std::string::npos) continue;
      out.push_back({version, "", ""});
      break;   // the newest one is the one YouGame is on
    }
  } catch (const std::exception&) {
  }
  return out;
}

void pool_refresh();
void refresh_allowed(const std::string& current_version, const std::wstring& exe, const std::wstring& game_library) {
  pool_refresh();   // which pool this build's YouGame rows search
  std::vector<Allowed> allowed = allowed_builds();
  // Not the public mirror's newest tag: it stopped at 0.9.220 while YouGame plays every release since, and the Play page
  // said "YouGame has not added 1.0.47 yet ... plays on 0.9.220" (owner 11-30). With no list from YouGame itself,
  // nothing is assumed: the panel shows only when YouGame names its builds, and goes when it lists this one.
  (void)&allowed_from_releases;
  const std::string exe_hash = sha256_file(exe), game_hash = sha256_file(game_library);
  Allowed offer;
  bool current_ok = allowed.empty();   // nothing known: the search goes ahead as it is
  // A build newer than every version YouGame names searches too (owner 11-18: a new release plays at once).
  // The pool key carries the version, so it meets only players on this same release until YouGame's own
  // build catches up; nothing older is offered.
  bool newest = !allowed.empty();
  for (const Allowed& a : allowed) if (!newer(current_version, a.version)) newest = false;
  // YouGame refuses a release it does not list (player reports 11-29: Ranked and Unranked said "YouGame does not
  // list Melee Unlocked 1.0.46 yet"): the newest listed release older than this one is where its modes play now.
  Allowed listed_older;
  bool listed = false;
  for (const Allowed& a : allowed) {
    if (a.version == current_version) listed = true;
    if (!newer(current_version, a.version) || newer(kFirstYouGameRelease, a.version)) continue;
    if (listed_older.version.empty() || newer(a.version, listed_older.version)) listed_older = a;
  }
  if (listed) listed_older = Allowed{};
  if (!listed_older.version.empty()) listed_older.restart = true;
  if (newest) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_allowed = allowed;
    g_behind = Allowed{};
    g_listed_older = listed_older;
    return;
  }
  for (Allowed a : allowed) {
    // With hashes: this exact build. Without (the release list): this version.
    if (a.exe_sha256.empty() ? a.version == current_version : (a.exe_sha256 == exe_hash && a.game_sha256 == game_hash)) current_ok = true;
    if (a.version == current_version || !(offer.version.empty() || newer(a.version, offer.version))) continue;
    // Restart only into a GitHub release this launcher can fetch that plays YouGame the same way
    // (kFirstYouGameRelease and later) and is older than this one. Otherwise the game only says
    // which version YouGame is on.
    a.restart = !newer(kFirstYouGameRelease, a.version) && newer(current_version, a.version);
    offer = a;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  g_allowed = allowed;
  // Owner 11-19: every release shares one YouGame pool (yougame_compatibility.h pool_version), so a
  // version YouGame does not list still plays: nothing is reported behind.
  (void)current_ok; (void)offer;
  g_behind = Allowed{};
  g_listed_older = listed_older;
}

// The pool the game is told (bridge hello). Read when the launcher learns its build (refresh_allowed) and
// again in the background once a minute while hellos keep coming: YouGame can list a new build while the
// launcher stays open. Never read before refresh_allowed (unit tests serve hellos with no network).
std::mutex g_pool_mutex;
std::string g_pool;
uint64_t g_pool_at = 0;
bool g_pool_on = false, g_pool_busy = false;
bool g_pool_read = false;   // the pool came from a real read of YouGame's page (not a failed one)
void pool_refresh() {
  const std::string v = listed_pool_version();
  const bool read = g_listing_read.load();
  std::lock_guard<std::mutex> lock(g_pool_mutex);
  // A failed read keeps the last real answer; without one the pool stays "" (the shared key) but unread.
  if (read || !g_pool_read) g_pool = v;
  g_pool_read = g_pool_read || read;
  g_pool_at = (uint64_t)GetTickCount64(); g_pool_on = true; g_pool_busy = false;
}
std::string pool_now() {
  std::lock_guard<std::mutex> lock(g_pool_mutex);
  if (g_pool_on && !g_pool_busy && (uint64_t)GetTickCount64() - g_pool_at >= 60000) {
    g_pool_busy = true;
    std::thread(pool_refresh).detach();
  }
  return g_pool;
}
bool listing_known() {
  std::lock_guard<std::mutex> lock(g_pool_mutex);
  return g_pool_on;
}
bool listed_current() {
  (void)pool_now();   // a stale answer is read again in the background, as for the bridge's hello
  std::lock_guard<std::mutex> lock(g_pool_mutex);
  return g_pool_on && g_pool_read && g_pool.empty();   // unread is never "listed": app-backed would be refused
}

Allowed behind() { std::lock_guard<std::mutex> lock(g_mutex); return g_behind; }
Allowed listed_older() {
  // Test runs: MELEE_LAUNCHER_TEST_LISTED_OLDER=<version> shows the Play page as while YouGame has not listed this release.
  if (std::getenv("MELEE_LAUNCHER_TEST")) if (const char* t = std::getenv("MELEE_LAUNCHER_TEST_LISTED_OLDER")) return Allowed{t, "", ""};
  std::lock_guard<std::mutex> lock(g_mutex); return g_listed_older;
}
std::string file_sha256(const std::wstring& path) { return sha256_file(path); }

void set_restart_older(std::function<std::string(const Allowed&, const std::string&)> handler) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_restart_older = std::move(handler);
}
std::string searching_now() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return !g_search_label.empty() && GetTickCount64() - g_search_at < 90000 ? g_search_label : std::string();
}
void set_resolve(std::function<std::string(const std::string&, bool*)> handler) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_resolve = std::move(handler);
}
void set_lobby_view(std::function<std::string()> handler) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_lobby_view = std::move(handler);
}
void set_open_connect(std::function<void()> handler) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_open_connect = std::move(handler);
}

void set_build(const std::string& version, const std::wstring& exe, const std::wstring& game_library) {
  const json j{{"version", version}, {"exe_sha256", sha256_file(exe)}, {"game_sha256", sha256_file(game_library)}};
  std::lock_guard<std::mutex> lock(g_mutex);
  g_build_json = j.dump();
}

// A room code as YouGame's app makes them: 12 lowercase letters and digits, none that read alike.
std::string new_room_code() {
  static const char alphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
  uint8_t bytes[12];
  BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  std::string code;
  for (uint8_t b : bytes) code += alphabet[b % (sizeof alphabet - 1)];
  return code;
}

// ---------------------------------------------------------------- testable parts

int parse_request(const std::string& data, HttpRequest& out) {
  const size_t end = data.find("\r\n\r\n");
  if (end == std::string::npos) return data.size() > 16384 ? -1 : 0;
  out = HttpRequest{};
  size_t line_end = data.find("\r\n");
  const std::string first = data.substr(0, line_end);
  const size_t sp1 = first.find(' '), sp2 = first.find(' ', sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos || first.compare(sp2 + 1, 5, "HTTP/") != 0) return -1;
  out.method = first.substr(0, sp1);
  out.path = first.substr(sp1 + 1, sp2 - sp1 - 1);
  size_t pos = line_end + 2;
  while (pos < end) {
    const size_t e = data.find("\r\n", pos);
    const std::string h = data.substr(pos, e - pos);
    const size_t colon = h.find(':');
    if (colon == std::string::npos) return -1;
    std::string name = h.substr(0, colon), value = h.substr(colon + 1);
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    value.erase(0, value.find_first_not_of(" \t"));
    out.headers[name] = value;
    pos = e + 2;
  }
  size_t length = 0;
  if (out.headers.count("content-length")) {
    const std::string& v = out.headers["content-length"];
    if (v.empty() || v.find_first_not_of("0123456789") != std::string::npos || v.size() > 8) return -1;
    length = std::stoul(v);
  }
  if (out.headers.count("transfer-encoding")) return -1;
  if (length > kMaxRequest) return -1;
  if (data.size() - (end + 4) < length) return 0;
  out.body = data.substr(end + 4, length);
  return 1;
}

BridgeReply handle(const HttpRequest& request, const std::vector<std::string>& tokens, uint16_t port,
                   const Backend& backend, const std::string& build_json) {
  auto reply = [](int status, const json& j) { return BridgeReply{status, j.dump()}; };
  // Only programs on this computer reach a 127.0.0.1 listener; a web page could still try, so a
  // request with a browser's Origin, or addressed to another host name, is refused.
  if (request.headers.count("origin")) return reply(403, {{"ok", false}, {"error", "Forbidden"}});
  const auto host = request.headers.find("host");
  const std::string p = std::to_string(port);
  if (host == request.headers.end() || (host->second != "127.0.0.1:" + p && host->second != "localhost:" + p))
    return reply(403, {{"ok", false}, {"error", "Forbidden"}});
  std::string path = request.path, query;
  if (const size_t q = path.find('?'); q != std::string::npos) { query = path.substr(q + 1); path.resize(q); }
  if (request.method == "GET" && path == "/") return reply(200, {{"ok", true}, {"bridge", "yougame"}, {"version", 1}});
  if (request.method != "POST" || path != "/sdk") return reply(404, {{"ok", false}, {"error", "Not found"}});
  std::string token;
  if (const auto a = request.headers.find("authorization"); a != request.headers.end() && a->second.rfind("Bearer ", 0) == 0)
    token = a->second.substr(7);
  else if (query.rfind("token=", 0) == 0)
    token = query.substr(6);
  if (token.empty() || std::find(tokens.begin(), tokens.end(), token) == tokens.end())
    return reply(401, {{"ok", false}, {"error", "Unauthorized"}});
  const json q = json::parse(request.body, nullptr, false);
  if (!q.is_object() || !q.count("type") || !q["type"].is_string()) return reply(400, {{"ok", false}, {"error", "Bad request"}});
  const std::string type = q["type"];
  const Account a = backend.account();
  try {
    if (type == "hello") {
      json result = json::object();
      if (a.signed_in) {
        result["player"] = {{"id", backend.player_id()}, {"name", a.name}};
        result["nameShared"] = true;
      }
      // YouGame is on an older release than this one: the game offers to restart in it.
      if (backend.behind) {
        const Allowed older = backend.behind();
        if (!older.version.empty()) result["behind"] = {{"version", older.version}, {"restart", older.restart}};
      }
      // This release not listed yet: the release whose YouGame modes play now, for the game's words and Start.
      if (backend.listed_older) {
        const Allowed older = backend.listed_older();
        if (!older.version.empty()) result["listedOlder"] = {{"version", older.version}, {"restart", older.restart}};
      }
      // The version whose rooms the game searches ("" or absent: every release's shared key).
      if (const std::string pool = pool_now(); !pool.empty()) result["pool"] = pool;
      return reply(200, {{"ok", true}, {"result", result}});
    }
    // A YouGame row pressed while the launcher is not signed in: its own Connect opens (or comes to the front).
    // Needs only the launch token: the player has no YouGame sign-in here yet.
    if (type == "muOpenConnect") {
      if (a.signed_in) return reply(200, {{"ok", true}, {"result", {{"signedIn", true}}}});
      return reply(200, {{"ok", true}, {"result", {{"opening", backend.open_connect ? backend.open_connect() : false}}}});
    }
    if (type == "muResolve") {
      const std::string typed = q.value("text", std::string());
      bool lobby = false;
      const std::string code = backend.resolve && typed.size() <= 64 ? backend.resolve(typed, &lobby) : std::string();
      return reply(200, {{"ok", true}, {"result", {{"code", code}, {"lobby", lobby}}}});
    }
    // The lobby beta's YouGame page (owner 12-04): the launcher's lobby, signed in or not (the rooms are public).
    if (type == "muLobbyView") {
      const json view = json::parse(backend.lobby_view ? backend.lobby_view() : std::string(), nullptr, false);
      return reply(200, {{"ok", true}, {"result", view.is_object() ? view : json::object()}});
    }
    if (!a.signed_in && (type == "mpCode" || type == "mpTicket" || type == "mpRank"))
      return reply(200, {{"ok", false}, {"error", "Connect YouGame in the launcher to play YouGame modes."}, {"code", "signed_out"}});
    if (type == "mpCode") return reply(200, {{"ok", true}, {"result", parse_or_empty(backend.code())}});
    if (type == "mpRank") {
      const std::string mode = q.count("mode") && q["mode"].is_string() ? q["mode"].get<std::string>() : "singles";
      return reply(200, {{"ok", true}, {"result", parse_or_empty(backend.rank(mode))}});
    }
    // The ticket answer's parts the game reads, and nothing else of it.
    const auto ticket_result = [](const json& answer) {
      json result = json::object();
      for (const char* key : {"url", "ticket", "room", "queue", "rating", "rank", "ice", "server", "direct", "player",
                              "bestOf", "winsRequired", "rulesVersion", "reason"})
        if (answer.is_object() && answer.count(key)) result[key] = answer[key];
#ifdef MELEE_DOUBLES
      if (answer.is_object() && answer.count("md")) result["md"] = answer["md"];
#endif
      return result;
    };
    // The game's room report is for the YouGame app's own page (who is in the room); nothing shows it here.
    if (type == "mpRoom") return reply(200, {{"ok", true}, {"result", json::object()}});
    // Hold a room of the player's own: as the YouGame
    // app does, the launcher picks the room's 12-character code and asks YouGame for its private ticket.
    if (type == "mpFriend" && q.value("hold", json()) == true) {
      const int players = q.value("players", 4);
      const std::string compatibility = q.value("compatibility", std::string());
      const bool friends_v2 = players == 6 && compatibility.find("friends-lobby-2") != std::string::npos &&
                              q.count("friends") && q["friends"].is_object();
      if ((players != 2 && players != 4 && !friends_v2) || compatibility.empty() || compatibility.size() > 64)
        return reply(200, {{"ok", false}, {"error", "Bad request"}});
      // A Friends v2 hold names the player's own room (friends_room_contract::home_room): friends who type
      // this player's code or name join it. Any other hold gets a new code as before.
      const std::string asked = friends_v2 && q.count("room") && q["room"].is_string() ? q["room"].get<std::string>() : std::string();
      const std::string code = ::yougame::friends_room_contract::valid_code(asked) ? asked
                             : backend.room_code ? backend.room_code() : new_room_code();
      json body{{"slug", kSlug}, {"player_id", backend.player_id()}, {"name", a.name}, {"anonymous", false},
                {"players", players}, {"mode", players == 2 ? "teams" : "singles"}, {"queue", "private"}, {"room", code},
                {"lobby", {{"version", 1}, {"minPlayers", 2}, {"maxLocalPlayers", 1}, {"compatibility", compatibility}}},
                {"build", parse_or_empty(build_json)}};
      if (const std::string nb = listed_build_id(parse_or_empty(build_json).value("version", std::string())); !nb.empty())
        body["native_build"] = nb;
      if (friends_v2) {
        body["lobby"]["friends"] = q["friends"];
        // V2's first declared mode is the mode the held room opens in. Do not label its ticket with
        // the legacy "singles" mode: the room validates the ticket against the declaration.
        const auto modes = q["friends"].find("modes");
        if (modes != q["friends"].end() && modes->is_array() && !modes->empty() &&
            modes->front().is_object() && modes->front().count("id") && modes->front()["id"].is_string())
          body["mode"] = modes->front()["id"];
      }
      if (q.count("public") && q["public"].is_boolean()) body["public"] = q["public"];
      // Six seats (Triples, yougame_friends.h lobby_hold): passed on in the room's lobby for YouGame to grant or refuse.
      if (players == 4 && q.value("seats", 0) == 6) body["lobby"]["seats"] = 6;
      // Launcher copies have no YouGame links of their own (the app's): said on the ticket for YouGame, and by
      // the game to the other seats (its word), so every seat of its match connects over direct UDP.
      body["links"] = false;
      if (players == 2) {
        // The Doubles home is YouGame's native unranked home: a 4-seat teams room that starts with 2 and
        // takes up to 2 local players (the game's own yougame_doubles.h ticket(); a 2-seat one is refused
        // with bad_teams_lobby).
        body["players"] = 4;
        body["mode"] = "teams";
        body["teams_lobby"] = 1;
        body["mu_doubles"] = 1;
        body["lobby"] = {{"version", 1}, {"minPlayers", 2}, {"maxLocalPlayers", 2}, {"compatibility", compatibility}};
        // The site's native Doubles check (native-teams.ts, port/tests/doubles_wiring_test.py) names the build as native_build.
        const std::string version = parse_or_empty(build_json).value("version", std::string());
        body["native_build"] = doubles_listed_build(version);
        // Tests only (MELEE_LAUNCHER_TEST=1 with MELEE_LAUNCHER_TEST_DOUBLES_ANY_BUILD=1): ask YouGame anyway, so a hidden pair
        // still plays a Doubles home while YouGame has not listed this release yet (YouGame then decides).
        // MELEE_LAUNCHER_TEST_DOUBLES_BUILD_ID=<YouGame build id> names that listed build instead (YouGame refuses a Doubles home
        // with none: bad_teams_lobby).
        const bool any_build = std::getenv("MELEE_LAUNCHER_TEST") && std::getenv("MELEE_LAUNCHER_TEST_DOUBLES_ANY_BUILD");
        const char* test_build = std::getenv("MELEE_LAUNCHER_TEST") ? std::getenv("MELEE_LAUNCHER_TEST_DOUBLES_BUILD_ID") : nullptr;
        if (test_build && *test_build && body["native_build"].get<std::string>().empty()) body["native_build"] = std::string(test_build);
        if (any_build && body["native_build"].get<std::string>().empty()) body.erase("native_build");
        else if (body["native_build"].get<std::string>().empty())
          return reply(200, {{"ok", false}, {"error", "YouGame Doubles opens once YouGame lists Melee Unlocked " + version +
                                                      " (usually within two hours of a release). Try again later."}});
      }
      json result = ticket_result(parse_or_empty(backend.ticket(body.dump())));
      if (!result.count("room") || !result["room"].is_string()) result["room"] = code;
      return reply(200, {{"ok", true}, {"result", result}});
    }
    // The app's friends list has no place in the launcher: friends meet by connect code (Friends), and a
    // Doubles partner by the home's code.
    if (type == "mpFriend") return reply(200, {{"ok", false}, {"error", "Enter a connect code"}});
    // Launcher only, never sent on to YouGame: restart in the release YouGame is on.
    if (type == "muRestartOlder") {
      const std::string mode = q.value("mode", std::string("ranked"));
      const std::string why = backend.restart_older ? backend.restart_older(mode == "direct" ? "direct" : "ranked")
                                                    : std::string("This launcher cannot switch versions.");
      if (why.empty()) return reply(200, {{"ok", true}, {"result", json::object()}});
      return reply(200, {{"ok", false}, {"error", why}});
    }
    // The game's match opened (yg_match_state): no longer searching (searching_now).
    if (type == "matchState") {
      if (q.value("open", false)) { std::lock_guard<std::mutex> lock(g_mutex); g_search_label.clear(); }
      return reply(200, {{"ok", true}, {"result", json::object()}});
    }
    if (type == "mpTicket") {
      const bool ranked = q.value("ranked", false);
      // A queue's ticket (not a room by its code, a direct code or a world): this player searches it now.
      if (!q.count("room") && !q.count("direct") && !q.count("world") && !q.count("party_room")) {
        const bool teams = q.value("mode", std::string()) == "teams";
        std::lock_guard<std::mutex> lock(g_mutex);
        g_search_label = std::string(ranked ? "Ranked" : teams ? "" : "Unranked") + (teams ? (ranked ? " Doubles" : "Doubles") : "");
        g_search_at = GetTickCount64();
      }
      json body{{"slug", kSlug}, {"player_id", backend.player_id()}, {"name", a.name}, {"anonymous", false},
                {"players", q.value("players", 2)}, {"mode", q.value("mode", std::string("singles"))},
                {"queue", ranked ? "ranked" : "casual"}, {"build", parse_or_empty(build_json)}};
      if (const std::string nb = listed_build_id(parse_or_empty(build_json).value("version", std::string())); !nb.empty())
        body["native_build"] = nb;
      // Launcher copies have no YouGame links of their own (the app's): said on the ticket for YouGame, and by
      // the game to the other seats (its word), so every seat of its match connects over direct UDP.
      body["links"] = false;
      // A room named by its code is a private room (a friend's room, a held lobby or home), never a queue.
      if (!ranked && q.count("room") && q["room"].is_string() && !q.count("queue")) body["queue"] = "private";
      if (q.count("lobby")) body["lobby"] = q["lobby"];
      if (!ranked && q.value("public", false) && q.count("room") && q.count("lobby")) body["public"] = true;
      if (q.count("direct") && q["direct"].is_string()) body["direct"] = q["direct"];
      if (q.count("room") && q["room"].is_string()) body["room"] = q["room"];
      if (q.count("world") && q["world"].is_string()) body["world"] = q["world"];   // a persistent world (player-mains)
      if (q.value("afterMatch", std::string()) == "stay") body["after_match"] = "stay";
#ifdef MELEE_DOUBLES
      if (q.value("teamsLobby",json())==1) {
        body["teams_lobby"]=1;
        body["native_build"] = doubles_listed_build(parse_or_empty(build_json).value("version", std::string()));
        if (q.count("partySearch") && !q["partySearch"].is_null()) body["party_search"]=q["partySearch"];
        for (const char* key : {"mu_doubles","party_room","party","local_players","local_partner","lobby","queue"})
          if (q.count(key)) body[key]=q[key];
      } else if (ranked && q.value("mode", std::string()) == "teams" && q.count("partySearch") && q.count("party_room")) {
        // Ranked Doubles: the four-player search profile (no native-home marker, which the site keeps for unranked)
        // still names the home's search, or the home's queue closes it (teams_generation, production 12-03).
        body["party_search"] = q["partySearch"];
        for (const char* key : {"party_room","party","local_players","local_partner"})
          if (q.count(key)) body[key]=q[key];
      }
#endif
      const json answer = parse_or_empty(backend.ticket(body.dump()));
      json result = json::object();
      for (const char* key : {"url", "ticket", "room", "queue", "rating", "rank", "ice", "server", "direct", "player",
                              "bestOf", "winsRequired", "rulesVersion", "reason"})
        if (answer.is_object() && answer.count(key)) result[key] = answer[key];
#ifdef MELEE_DOUBLES
      if (answer.is_object() && answer.count("md")) result["md"]=answer["md"];
#endif
      return reply(200, {{"ok", true}, {"result", result}});
    }
  } catch (const std::exception& e) {
    return reply(200, error_json(e.what()));
  }
  return reply(200, {{"ok", false}, {"error", "Not supported by the Melee Unlocked launcher"}, {"code", "unsupported"}});
}

std::string sdk_request(const std::string& request_json, const std::string& version, int timeout_ms) {
  const json request = json::parse(request_json);
  if (account().app || request.value("type", std::string()) == "mpFriend") {
    const Account launcher_account = account();
    const bool invite = request.value("type", std::string()) == "mpFriend" && !launcher_account.app;
    const std::string expected_code = invite ? launcher_account.code : std::string();
    if (invite && expected_code.empty())
      throw std::runtime_error("Connect YouGame in the launcher before inviting a friend.");
    const auto response = app::social(staging_env(), version, {request}, timeout_ms, expected_code);
    if (invite) {
      if (response.hello.code.empty())
        throw std::runtime_error("Open the YouGame app and sign into the same account as the launcher to invite a friend.");
      std::string app_code = response.hello.code, launcher_code = expected_code;
      for (char& c : app_code) c = (char)std::tolower((unsigned char)c);
      for (char& c : launcher_code) c = (char)std::tolower((unsigned char)c);
      if (app_code != launcher_code)
        throw std::runtime_error("The YouGame app and launcher have different accounts. Sign into the launcher's account in the app, then invite again.");
    }
    const auto found = response.answers.find(request.value("type", std::string()));
    if (found == response.answers.end()) throw std::runtime_error("Open YouGame to invite a friend, or use Copy code to share this room.");
    // A room's Invite is YouGame's friend picker, which only the YouGame app has; its refusal ("the player didn't
    // approve this") was all the player saw (owner 11-27). The way that always works is said with it.
    if (!found->second.value("ok", false) && request.value("type", std::string()) == "mpFriend")
      throw std::runtime_error(found->second.value("error", std::string("YouGame refused the invite.")) +
                               " Or share the room code (Copy code): your friend types it in Join.");
    if (!found->second.value("ok", false))
      throw std::runtime_error(found->second.value("error", std::string("YouGame refused the room request.")));
    return found->second.value("result", json::object()).dump();
  }
  HttpRequest http;
  http.method = "POST"; http.path = "/sdk"; http.body = request_json;
  http.headers["authorization"] = "Bearer launcher-room";
  http.headers["host"] = "127.0.0.1:0";
  std::string build;
  { std::lock_guard<std::mutex> lock(g_mutex); build = g_build_json; }
  const json response = json::parse(handle(http, {"launcher-room"}, 0, real_backend(), build).body);
  if (!response.value("ok", false))
    throw std::runtime_error(response.value("error", std::string("YouGame refused the room request.")));
  return response.value("result", json::object()).dump();
}

}  // namespace launcher::yougame
