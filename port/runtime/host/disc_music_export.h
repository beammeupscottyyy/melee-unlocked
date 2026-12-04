// SPDX-License-Identifier: GPL-2.0-or-later
// A mod disc's own music as a music pack (Zion 12-03: "make 20XX Hack Pack compatible with online, the music in
// the pack is too kino"). Every /audio song on the mod disc that differs from the standard disc is copied into the
// music packs folder (MusicPacks/audio/<name>.hps), which the game plays in every mode, online too: music never
// touches the match. A file the player already put there is never replaced.
#pragma once
#include "disc_image_reader.h"
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace host::disc_music {

struct Result { int copied = 0, kept = 0, same = 0; bool ok = false; };

// The /audio/*.hps names in a GameCube file table, lower case (the same walk as disc_fst_paths.cpp).
inline bool audio_songs(const std::vector<uint8_t>& fst, std::vector<std::string>* out) {
  const auto be32 = [&](size_t at) -> uint32_t {
    return at + 4 > fst.size() ? 0 : ((uint32_t)fst[at] << 24) | ((uint32_t)fst[at + 1] << 16) | ((uint32_t)fst[at + 2] << 8) | fst[at + 3];
  };
  if (fst.size() < 12) return false;
  const uint32_t entries = be32(8);
  const uint64_t strings = (uint64_t)entries * 12;
  if (!entries || strings > fst.size()) return false;
  std::vector<std::pair<uint32_t, std::string>> dirs{{entries, ""}};
  for (uint32_t i = 1; i < entries; ++i) {
    while (dirs.size() > 1 && i >= dirs.back().first) dirs.pop_back();
    const uint32_t entry = be32((size_t)i * 12);
    const uint64_t at = strings + (entry & 0xFFFFFFu);
    if (at >= fst.size()) return false;
    std::string name;
    for (size_t k = (size_t)at; k < fst.size() && fst[k]; ++k) name += (char)std::tolower(fst[k]);
    const std::string full = dirs.back().second + "/" + name;
    if (entry >> 24) {
      const uint32_t end = be32((size_t)i * 12 + 8);
      if (end <= i || end > entries) return false;
      dirs.push_back({end, full});
    } else if (full.rfind("/audio/", 0) == 0 && full.size() > 11 && full.compare(full.size() - 4, 4, ".hps") == 0) {
      out->push_back(full);
    }
  }
  return true;
}

inline Result export_music(const std::string& mod_iso, const std::string& standard_iso,
                           const std::filesystem::path& music_packs) {
  Result r;
  DiscImageReader mod(mod_iso), standard(standard_iso);
  std::vector<uint8_t> fst;
  std::vector<std::string> songs;
  if (!mod.file_table(&fst) || !audio_songs(fst, &songs)) return r;
  std::error_code ec;
  std::filesystem::create_directories(music_packs / "audio", ec);
  if (ec) return r;
  r.ok = true;
  for (const std::string& path : songs) {   // "/audio/name.hps", lower case
    const std::string name = path.substr(path.find_last_of('/') + 1);
    uint32_t at = 0, size = 0, std_at = 0, std_size = 0;
    if (!mod.find_file(name, &at, &size) || size == 0 || size > 64u * 1024 * 1024) continue;
    std::vector<uint8_t> song;
    if (!mod.read_file(name, size, song)) continue;
    std::vector<uint8_t> original;
    if (standard.find_file(name, &std_at, &std_size) && std_size == size && standard.read_file(name, std_size, original) &&
        original == song) { ++r.same; continue; }
    // A song that replaces a standard one keeps its name (that stage plays it); the disc's own new songs, which only
    // its own code ever picked (the Hack Pack's numbered songs), go to @stages, played at random on every stage.
    const bool replaces = std_size != 0;
    const std::filesystem::path folder = replaces ? music_packs / "audio" : music_packs / "audio" / "@stages";
    std::filesystem::create_directories(folder, ec);
    const std::filesystem::path target = folder / std::filesystem::u8path(name);
    if (std::filesystem::exists(target, ec)) { ++r.kept; continue; }
    const std::filesystem::path partial = target.string() + ".part";
    {
      std::ofstream out(partial, std::ios::binary | std::ios::trunc);
      if (!out.write(reinterpret_cast<const char*>(song.data()), (std::streamsize)song.size())) continue;
    }
    std::filesystem::rename(partial, target, ec);
    if (ec) { std::filesystem::remove(partial, ec); continue; }
    ++r.copied;
  }
  return r;
}

}  // namespace host::disc_music
