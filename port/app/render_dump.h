// slp2mp4 support (GitHub #119): a replay rendered to <dir>/framedump0.avi (MJPEG, 60 fps) beside the sound the game
// already writes as WAV (--audio-dump <dir>/dspdump.wav), the two files slp2mp4 reads from Slippi Dolphin.
// The renderer saves each presented frame as <dir>/fd_<n>.ppm (--capture, every frame); this streamer turns each
// one into a JPEG frame of the AVI and deletes it at once, so a long replay never fills the disk.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "stb/stb_image_write.h"

namespace render_dump {

struct Avi {
  FILE* f = nullptr;
  int w = 0, h = 0;
  uint32_t frames = 0, max_chunk = 0;
  long movi_at = 0;                       // offset of the "movi" list's size field
  std::vector<std::pair<uint32_t, uint32_t>> index;   // offset from movi's fourcc, size
};

inline void put32(FILE* f, uint32_t v) { std::fwrite(&v, 4, 1, f); }
inline void put16(FILE* f, uint16_t v) { std::fwrite(&v, 2, 1, f); }
inline void tag(FILE* f, const char* t) { std::fwrite(t, 4, 1, f); }

// RIFF AVI header for one MJPEG video stream; sizes and counts are written again at the end.
inline void write_header(Avi& a) {
  FILE* f = a.f;
  std::fseek(f, 0, SEEK_SET);
  tag(f, "RIFF"); put32(f, 0); tag(f, "AVI ");
  tag(f, "LIST"); put32(f, 4 + 64 + 8 + 116); tag(f, "hdrl");   // avih chunk 64, strl list 8 + 116
  tag(f, "avih"); put32(f, 56);
  put32(f, 16667); put32(f, 0); put32(f, 0); put32(f, 0x10);   // us per frame, max bytes/s, padding, AVIF_HASINDEX
  put32(f, a.frames); put32(f, 0); put32(f, 1); put32(f, a.max_chunk);
  put32(f, (uint32_t)a.w); put32(f, (uint32_t)a.h); put32(f, 0); put32(f, 0); put32(f, 0); put32(f, 0);
  tag(f, "LIST"); put32(f, 4 + 64 + 48); tag(f, "strl");
  tag(f, "strh"); put32(f, 56);
  tag(f, "vids"); tag(f, "MJPG"); put32(f, 0); put16(f, 0); put16(f, 0); put32(f, 0);
  put32(f, 1); put32(f, 60); put32(f, 0); put32(f, a.frames); put32(f, a.max_chunk); put32(f, 0xFFFFFFFFu); put32(f, 0);
  put16(f, 0); put16(f, 0); put16(f, (uint16_t)a.w); put16(f, (uint16_t)a.h);
  tag(f, "strf"); put32(f, 40);
  put32(f, 40); put32(f, (uint32_t)a.w); put32(f, (uint32_t)a.h); put16(f, 1); put16(f, 24); tag(f, "MJPG");
  put32(f, (uint32_t)(a.w * a.h * 3)); put32(f, 0); put32(f, 0); put32(f, 0); put32(f, 0);
  tag(f, "LIST"); a.movi_at = std::ftell(f); put32(f, 4); tag(f, "movi");
}

inline void jpg_out(void* ctx, void* data, int size) {
  auto* v = static_cast<std::vector<uint8_t>*>(ctx);
  v->insert(v->end(), (uint8_t*)data, (uint8_t*)data + size);
}

// A binary PPM (P6, 8-bit) as RGB, or false.
inline bool read_ppm(const std::filesystem::path& p, int& w, int& h, std::vector<uint8_t>& rgb) {
  FILE* f = std::fopen(p.string().c_str(), "rb");
  if (!f) return false;
  int maxv = 0;
  const bool ok = std::fscanf(f, "P6 %d %d %d", &w, &h, &maxv) == 3 && w > 0 && h > 0 && maxv == 255 && std::fgetc(f) != EOF;
  if (ok) { rgb.resize((size_t)w * h * 3); if (std::fread(rgb.data(), 1, rgb.size(), f) != rgb.size()) rgb.clear(); }
  std::fclose(f);
  return ok && !rgb.empty();
}

inline std::atomic<bool> g_on{false}, g_stop{false};
inline std::atomic<bool> g_cout{false};   // --cout: [GAME_END_FRAME] / [CURRENT_FRAME] lines on stdout
inline std::thread g_thread;
inline std::filesystem::path g_dir;
inline Avi g_avi;

inline void append(const std::vector<uint8_t>& rgb, int w, int h) {
  Avi& a = g_avi;
  if (!a.f) {
    a.f = std::fopen((g_dir / "framedump0.avi").string().c_str(), "wb+");
    if (!a.f) return;
    a.w = w; a.h = h;
    write_header(a);
  }
  if (w != a.w || h != a.h) return;   // a resize mid-replay: the frame is left out rather than breaking the file
  std::vector<uint8_t> jpg;
  stbi_write_jpg_to_func(jpg_out, &jpg, w, h, 3, rgb.data(), 90);
  if (jpg.size() & 1) jpg.push_back(0);
  const long at = std::ftell(a.f);
  tag(a.f, "00dc"); put32(a.f, (uint32_t)jpg.size()); std::fwrite(jpg.data(), 1, jpg.size(), a.f);
  a.index.push_back({(uint32_t)(at - (a.movi_at + 4)), (uint32_t)jpg.size()});
  if (jpg.size() > a.max_chunk) a.max_chunk = (uint32_t)jpg.size();
  ++a.frames;
}

// Every saved frame in order, oldest first; `all` also takes the newest (the renderer is done with it).
inline void drain(bool all) {
  std::vector<std::filesystem::path> ready;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(g_dir, ec))
    if (e.path().extension() == ".ppm" && e.path().filename().string().rfind("fd_", 0) == 0) ready.push_back(e.path());
  std::sort(ready.begin(), ready.end());
  if (!all && !ready.empty()) ready.pop_back();   // the newest may still be being written
  for (const auto& p : ready) {
    int w = 0, h = 0; std::vector<uint8_t> rgb;
    if (read_ppm(p, w, h, rgb)) append(rgb, w, h);
    std::filesystem::remove(p, ec);
  }
}

inline void start(const std::string& dir) {
  g_dir = std::filesystem::u8path(dir);
  std::error_code ec;
  std::filesystem::create_directories(g_dir, ec);
  g_on = true;
  g_thread = std::thread([] {
    while (!g_stop.load()) { drain(false); std::this_thread::sleep_for(std::chrono::milliseconds(15)); }
  });
}

// At exit: the last frames, the index and the counts. framedump0.avi is complete after this.
inline void finish() {
  if (!g_on.exchange(false)) return;
  g_stop = true;
  if (g_thread.joinable()) g_thread.join();
  drain(true);
  Avi& a = g_avi;
  if (!a.f) return;
  const long movi_end = std::ftell(a.f);
  tag(a.f, "idx1"); put32(a.f, (uint32_t)(a.index.size() * 16));
  for (const auto& [off, size] : a.index) { tag(a.f, "00dc"); put32(a.f, 0x10); put32(a.f, off); put32(a.f, size); }
  const long end = std::ftell(a.f);
  write_header(a);   // the counts, now known (the header's size is fixed, so movi stays where it is)
  std::fseek(a.f, a.movi_at, SEEK_SET); put32(a.f, (uint32_t)(movi_end - (a.movi_at + 4)));
  std::fseek(a.f, 4, SEEK_SET); put32(a.f, (uint32_t)(end - 8));
  std::fclose(a.f); a.f = nullptr;
}

}  // namespace render_dump
