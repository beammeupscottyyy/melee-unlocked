// A stage skin drawn over the original stage's gameplay. The served file is the original archive with
// only the meshes changed: every joint, transform, animation, collision line, gameplay table and
// pointer the game simulates with stays the original's, and each joint shows the skin's mesh (its
// display lists, materials and textures) with its rendering flags. Paired envelope bindings use
// the original bones. Supported trailing scenery and visual-only models are copied too.
// The result is checked against the
// original by stage_safety::matches, the same strict gameplay comparison every online stage passes,
// so it can only be used when the simulation provably cannot tell it from the original.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "stage_dat_safety.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

namespace host::cosmetics::stage_safety {

namespace graft_detail {
inline void put(std::vector<uint8_t>& v, size_t at, uint32_t x) {
  v[at] = uint8_t(x >> 24); v[at + 1] = uint8_t(x >> 16); v[at + 2] = uint8_t(x >> 8); v[at + 3] = uint8_t(x);
}
// Joints carry their behaviour, not a mesh, at +16 when they are particle or spline joints.
constexpr uint32_t kBehaviourJoint = 0x20u | 0x4000u;
// The transform part of a joint (+20..+56: rotation, scale, translation) and its non-drawing flags:
// what pairs a skin joint with an original one when the skin removed some of their siblings.
constexpr uint32_t kDrawFlags = 0x6u | 0x80u | 0x100u | 0x10000u | 0x1C0000u | 0x70000000u;
inline float joint_float(const Archive& z, uint32_t at) {
  const uint32_t w = z.get(at);
  float f;
  std::memcpy(&f, &w, 4);
  return f;
}
// No rotation, unit scale, no translation (+20..+56), signed zeros included.
inline bool identity_transform(const Archive& z, uint32_t joint) {
  for (uint32_t k = 0; k < 9; ++k) {
    const float f = joint_float(z, joint + 20 + k * 4);
    if (std::fabs(f - ((k >= 3 && k < 6) ? 1.0f : 0.0f)) > 1e-6f) return false;
  }
  return true;
}
// Every line of the original's collision is in the skin's: both ends and the middle of each original
// line lie within 2.5 units (a corner rounded off) of one of the skin's lines (MapCollData: vertices +0/+4 as x,y floats,
// 8 bytes each; lines +8/+C, 16 bytes, starting with their two vertex numbers). Lines are compared in
// their joints' own coordinates, as stored; a skin that split a line in two still covers it.
inline bool collision_covers(const Archive& a, uint32_t ca, const Archive& b, uint32_t cb) {
  struct P { float x, y; };
  auto read = [](const Archive& z, uint32_t c, std::vector<std::pair<P, P>>* out) {
    const uint32_t nv = z.get(c + 4), nl = z.get(c + 12);
    if (nv > 65536 || nl > 65536 || !z.pointers.count(c) || !z.pointers.count(c + 8)) return nv == 0 && nl == 0;
    const uint32_t vp = z.get(c), lp = z.get(c + 8);
    if (!z.bounds(vp, uint64_t(nv) * 8) || !z.bounds(lp, uint64_t(nl) * 16)) return false;
    for (uint32_t i = 0; i < nl; ++i) {
      const uint8_t* l = z.bytes.data() + 32ull + lp + i * 16ull;
      const uint32_t v0 = uint32_t((l[0] << 8) | l[1]), v1 = uint32_t((l[2] << 8) | l[3]);
      if (v0 >= nv || v1 >= nv) return false;
      out->push_back({{joint_float(z, vp + v0 * 8), joint_float(z, vp + v0 * 8 + 4)},
                      {joint_float(z, vp + v1 * 8), joint_float(z, vp + v1 * 8 + 4)}});
    }
    return true;
  };
  std::vector<std::pair<P, P>> la, lb;
  if (!read(a, ca, &la) || !read(b, cb, &lb) || la.empty() || lb.empty()) return false;
  auto on_skin = [&](P p) {
    for (const auto& [s, e] : lb) {
      const float dx = e.x - s.x, dy = e.y - s.y, len = dx * dx + dy * dy;
      float t = len > 0 ? ((p.x - s.x) * dx + (p.y - s.y) * dy) / len : 0.0f;
      t = std::clamp(t, 0.0f, 1.0f);
      const float qx = s.x + t * dx - p.x, qy = s.y + t * dy - p.y;
      if (qx * qx + qy * qy <= 6.25f) return true;
    }
    return false;
  };
  for (const auto& [s, e] : la)
    if (!on_skin(s) || !on_skin(e) || !on_skin({(s.x + e.x) * 0.5f, (s.y + e.y) * 0.5f})) return false;
  return true;
}
}  // namespace graft_detail

// Stage models the game only draws: the stage's code starts each one's animation and does nothing
// more with it (no joint looked up by index, no check for the animation's end, which on some stages
// draws a random number, no collision). From the stage code (gr*.c in the decomp). A skin's own
// version of such a model, with the scenery and animations it added, can be drawn whole.
inline std::set<uint32_t> visual_only_models(std::string stage_file) {
  for (char& c : stage_file) c = (char)std::tolower((unsigned char)c);
  const size_t slash = stage_file.find_last_of("/\\");
  if (slash != std::string::npos) stage_file = stage_file.substr(slash + 1);
  // Model 0 is never one: its joints are the stage's points (spawns, camera and blast lines).
  if (stage_file == "griz.dat" || stage_file == "griz.usd") return {1};       // Fountain of Dreams, grizumi.c
  // Yoshi's Story, grstory.c: 1 starts its animation and sets a drawing flag on its materials
  // (grStory_801E31C0, a null joint is skipped), and its updates are empty. 2 and 3 carry collision.
  if (stage_file == "grst.dat" || stage_file == "grst.usd") return {1};
  // Final Destination, grlast.c: 1 and 2 are the backdrop. 4 to 9 are not: the match's map init
  // (grLast_8021A9C4 -> grLast_8021B920) makes 4 to 8, the background transformation makes 9, plays
  // their animations 0 to 8 and waits for each to end (animate_all) before the next step, which draws
  // random numbers. A skin's copy with other animations crashed the swap (0.9.991 crash report).
  if (stage_file == "grnla.dat" || stage_file == "grnla.usd") return {1, 2};
  // Dream Land, groldpupupu.c: 3 (backdrop: animation 0 and a material flag, grOldPupupu_80211110),
  // 4 (animation 0, grOldPupupu_80210B04) and 6 (the flowers along the front: animation 0 or 1 when
  // Whispy blows, grOldPupupu_80211C1C) have empty or animation-only updates, no collision and no
  // random draws; nothing else finds them by index. A skin that sank the flowers below the ground
  // had them back on top online when its joints took the original's places (ImpX's disc, 11-23).
  if (stage_file == "grop.dat" || stage_file == "grop.usd") return {3, 4, 6};
  return {};
}

// Stage models whose code reads only the root joint's place and otherwise waits on the model's own
// animations: taken whole only when the skin's root joint and every animation slot of the model entry
// are the original's byte for byte, so the timing and the root stay the same. Then the joints under
// the root may sit where the skin put them.
// Dream Land, groldpupupu.c: 7 is Whispy. His update (grOldPupupu_802113E0) reads the root's
// translation (the side he blows to) and waits for the model's animation to end (grAnime_801C83D0);
// no collision. A skin that sank the flower patches in his model had them back online (ImpX, 11-23).
inline std::set<uint32_t> same_motion_models(std::string stage_file) {
  for (char& c : stage_file) c = (char)std::tolower((unsigned char)c);
  const size_t slash = stage_file.find_last_of("/\\");
  if (slash != std::string::npos) stage_file = stage_file.substr(slash + 1);
  if (stage_file == "grop.dat" || stage_file == "grop.usd") return {7};
  return {};
}

// `out` gets the grafted file; `note` says what was done or why it could not be. False leaves `out`
// empty: the caller serves the original stage, as before. `whole` (visual_only_models) are the
// models taken from the skin whole instead of joint by joint.
inline bool graft_visuals(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& skin,
                          std::vector<uint8_t>* out, std::string* note, const std::set<uint32_t>& whole_in = {},
                          const std::set<uint32_t>& same_motion = {}) {
  using namespace graft_detail;
  out->clear();
  Archive a{clean}, b{skin};
  if (!a.parse()) { *note = "the original stage file is not one this reads"; return false; }
  if (!b.parse()) { *note = "the skin's stage tables are malformed or unsupported"; return false; }
  std::string collision_note;
  // A skin that changes the collision or the stage's parameters is another stage, not a new look:
  // drawn over the original's collision its platforms would sit where nobody stands. Compared by
  // content (MapCollData in mp/types.h: vertices, lines, line ranges, collision joints), not by file
  // layout, which a stage editor that saves the file again changes without changing the stage.
  {
    const uint32_t ca = a.roots.at("coll_data"), cb = b.roots.at("coll_data");
    auto same_bytes = [&](uint32_t x, uint32_t y, uint64_t n) {
      return a.bounds(x, n) && b.bounds(y, n) && !std::memcmp(a.bytes.data() + 32ull + x, b.bytes.data() + 32ull + y, n);
    };
    auto array = [&](uint32_t field, uint64_t stride) {   // the array a header field points at, by count
      const uint32_t count = a.get(ca + field + 4);
      if (count != b.get(cb + field + 4)) return false;
      if (!count) return true;
      if (!a.pointers.count(ca + field) || !b.pointers.count(cb + field)) return false;
      return same_bytes(a.get(ca + field), b.get(cb + field), count * stride);
    };
    // The collision groups by their line ranges and joint (+0..+20, +36..+40), not their bounding boxes
    // (+20..+36): the online form keeps the original's collision whole, so a skin saved with a larger
    // box (20XX's Battlefield alt 8AT) lines up exactly. Header +0x2C is not compared for the same
    // reason: 20XX's Yoshi's Story files store that header one field longer, with every point, line
    // and group the same.
    auto groups = [&]() {
      const uint32_t count = a.get(ca + 0x28);
      if (count != b.get(cb + 0x28)) return false;
      if (!count) return true;
      if (!a.pointers.count(ca + 0x24) || !b.pointers.count(cb + 0x24)) return false;
      const uint32_t ga = a.get(ca + 0x24), gb = b.get(cb + 0x24);
      for (uint32_t i = 0; i < count; ++i)
        if (!same_bytes(ga + i * 0x28, gb + i * 0x28, 20) || !same_bytes(ga + i * 0x28 + 36, gb + i * 0x28 + 36, 4))
          return false;
      return true;
    };
    const bool same = a.bounds(ca, 0x30) && b.bounds(cb, 0x30) &&
                      same_bytes(ca + 0x10, cb + 0x10, 0x14) &&
                      array(0x00, 8) && array(0x08, 16) && groups();
    // A skin whose collision differs from the original's but still has every original line in it (a
    // remade stage that kept the original's floors, walls and ceilings and added its own: Melee 3D's
    // Corneria, Mute City, Dream Land, Fountain of Dreams, Pokemon Stadium) was built on the original's
    // layout. The online form keeps the original's collision whole, so play is the original's; the
    // skin's art is drawn over it and floor_art_fits (stage_online_form) still checks that its floors
    // are drawn where the original's are. A skin that moved or removed an original line stays refused.
    if (!same && !collision_covers(a, ca, b, cb)) { *note = "the skin changes the stage's collision"; return false; }
    if (!same) collision_note = "; the skin's added collision is not used online";
    std::string why;
    Compare param{a, b, &why}; param.allow_visual = false;
    if (!param.object(a.roots.at("grGroundParam"), b.roots.at("grGroundParam"))) {
      *note = "the skin changes the stage's parameters: " + why;
      return false;
    }
  }
  const uint32_t ha = a.roots.at("map_head"), hb = b.roots.at("map_head");
  const uint32_t count = a.get(ha + 12);
  if (count != b.get(hb + 12)) { *note = "the skin has a different number of stage models"; return false; }
  // same_motion_models: whole only with the original's root joint and animations, byte for byte.
  std::set<uint32_t> whole = whole_in;
  for (uint32_t i : same_motion) {
    if (i >= count) continue;
    const uint32_t pa = a.get(ha + 8) + i * 52, pb = b.get(hb + 8) + i * 52;
    if (!a.pointers.count(pa) || !b.pointers.count(pb)) continue;
    const uint32_t ra = a.get(pa), rb = b.get(pb);
    bool same = a.bounds(ra, 56) && b.bounds(rb, 56) && a.get(ra + 4) == b.get(rb + 4) &&
                !std::memcmp(a.bytes.data() + 32ull + ra + 20, b.bytes.data() + 32ull + rb + 20, 36);
    for (uint32_t k = 4; same && k < 52; k += 4) {
      const bool pointer_a = a.pointers.count(pa + k) != 0, pointer_b = b.pointers.count(pb + k) != 0;
      if (pointer_a != pointer_b) { same = false; break; }
      if (!pointer_a) { same = a.get(pa + k) == b.get(pb + k); continue; }
      std::string why;
      Compare motion{a, b, &why}; motion.allow_visual = false;
      same = motion.object(a.get(pa + k), b.get(pb + k));
    }
    if (same) whole.insert(i);
  }

  // 1. Pair the joints: each original joint with the skin joint at the same place, children matched by
  //    transform and flags so a removed sibling does not shift the rest. 0 = no counterpart.
  //    `tail`: nothing of the model comes after this joint's subtree but its later siblings. A skin
  //    branch hung after the last of them is added scenery (Compare::scenery), carried over below.
  std::map<uint32_t, uint32_t> pairs;
  std::set<uint32_t> tail_joints;   // original joints whose subtree nothing of the model follows but later siblings
  std::map<uint32_t, uint32_t> scenery;   // original joint -> the skin's branch hung after it
  std::function<void(uint32_t, uint32_t, unsigned, bool)> walk = [&](uint32_t ja, uint32_t jb, unsigned depth, bool tail) {
    if (depth > 256 || pairs.size() > 16384 || pairs.count(ja)) return;
    pairs[ja] = jb;
    if (tail) tail_joints.insert(ja);
    if (tail && jb && !a.pointers.count(ja + 12) && !a.get(ja + 12) && b.pointers.count(jb + 12))
      scenery[ja] = b.get(jb + 12);   // the skin's siblings after its counterpart of the last original joint here
    auto children = [](const Archive& z, uint32_t j) {
      std::vector<uint32_t> list;
      if (!j || !z.pointers.count(j + 8)) return list;
      for (uint32_t c = z.get(j + 8); list.size() < 4096; ) {
        list.push_back(c);
        if (!z.pointers.count(c + 12)) break;
        c = z.get(c + 12);
      }
      return list;
    };
    const std::vector<uint32_t> ca = children(a, ja), cb = children(b, jb);
    std::vector<bool> used(cb.size(), false);
    auto same = [&](uint32_t x, uint32_t y, bool flags) {
      const uint32_t mask = flags ? ~kDrawFlags : kBehaviourJoint;
      return (a.get(x + 4) & mask) == (b.get(y + 4) & mask) &&
             !std::memcmp(a.bytes.data() + 32ull + x + 20, b.bytes.data() + 32ull + y + 20, 36);
    };
    // A transform within a hair of the original's (a rebuilt stage saves -0.0 for 0.0, or moves a
    // platform's art half a unit to sit on its line): the same joint. The grafted file keeps the
    // original's transform, so the skin's mesh is drawn exactly where the collision is.
    auto near = [&](uint32_t x, uint32_t y) {
      if ((a.get(x + 4) & kBehaviourJoint) != (b.get(y + 4) & kBehaviourJoint)) return false;
      // A leaf is never the same joint as a parent: Melee 3D's Fountain of Dreams moved a mesh joint,
      // and the loose match then paired the original's mesh joint with the next parent and shifted
      // every later pairing by one (20 of its meshes found no place).
      if (a.pointers.count(x + 8) != b.pointers.count(y + 8)) return false;
      for (uint32_t k = 0; k < 9; ++k) {
        const float fa = joint_float(a, x + 20 + k * 4), fb = joint_float(b, y + 20 + k * 4);
        const float tolerance = k < 6 ? 0.02f : 1.0f;   // rotation and scale, then translation
        if (!(std::fabs(fa - fb) <= tolerance)) return false;
      }
      return true;
    };
    const bool child_tail = tail && !a.pointers.count(ja + 12);
    // Pair the children in order, the best pairing over the whole list: an exact match scores 3, the
    // same transform with other drawing flags 2, a transform within a hair 1. A greedy pass took the
    // first exact twin further on and skipped everything between: Fountain of Dreams has two identical
    // mesh joints (12 and 35), Melee 3D moved the first, and its original paired with the skin's 35,
    // leaving 23 joints and 20 meshes without a place.
    std::vector<uint32_t> match_of(ca.size(), 0);
    std::vector<size_t> skin_index(ca.size(), SIZE_MAX);
    if (!ca.empty() && !cb.empty() && ca.size() * cb.size() <= 4u * 1024 * 1024) {
      const size_t n = ca.size(), m = cb.size();
      auto score = [&](size_t i, size_t k) { return same(ca[i], cb[k], true) ? 3 : same(ca[i], cb[k], false) ? 2 : near(ca[i], cb[k]) ? 1 : 0; };
      std::vector<uint8_t> sc(n * m);
      for (size_t i = 0; i < n; ++i) for (size_t k = 0; k < m; ++k) sc[i * m + k] = (uint8_t)score(i, k);
      std::vector<uint32_t> best((n + 1) * (m + 1), 0);   // best[i][k]: ca[i..] with cb[k..]
      for (size_t i = n; i-- > 0;)
        for (size_t k = m; k-- > 0;) {
          uint32_t v = std::max(best[(i + 1) * (m + 1) + k], best[i * (m + 1) + k + 1]);
          if (sc[i * m + k]) v = std::max(v, sc[i * m + k] + best[(i + 1) * (m + 1) + k + 1]);
          best[i * (m + 1) + k] = v;
        }
      for (size_t i = 0, k = 0; i < n && k < m;) {
        const uint32_t here = best[i * (m + 1) + k];
        if (sc[i * m + k] && here == sc[i * m + k] + best[(i + 1) * (m + 1) + k + 1]) {
          match_of[i] = cb[k]; skin_index[i] = k; used[k] = true; ++i; ++k;
        } else if (here == best[(i + 1) * (m + 1) + k]) {
          ++i;
        } else {
          ++k;
        }
      }
    }
    for (size_t i = 0; i < ca.size(); ++i) {
      const uint32_t x = ca[i];
      uint32_t match = match_of[i];
      // The same place in a branch of the same shape: a skin that moved a joint further than `near`
      // allows (a custom Onett lowered two groups by 7 units, 11-23) still sits on it. The grafted file
      // keeps the original's transform, so its mesh is drawn where the original's is, over the
      // original's gameplay; only the sibling counts and the non-drawing flags have to agree, and the
      // pairing stays in order.
      if (!match && ca.size() == cb.size() && !used[i] &&
          ((a.get(x + 4) & ~kDrawFlags) == (b.get(cb[i] + 4) & ~kDrawFlags))) {
        bool in_order = true;
        for (size_t j = 0; j < ca.size() && in_order; ++j)
          if (skin_index[j] != SIZE_MAX && ((j < i && skin_index[j] > i) || (j > i && skin_index[j] < i))) in_order = false;
        if (in_order) { match = cb[i]; used[i] = true; skin_index[i] = i; }
      }
      walk(x, match, depth + 1, child_tail);
    }
  };
  // 0. Models taken whole: everything the skin's model entry reaches, as long as none of it is a
  //    joint that spawns particles (a random number draw), a gameplay table, a slot filled from
  //    another file, or a joint of a model kept from the original. Otherwise that model is paired
  //    joint by joint like the rest.
  const std::set<uint32_t> gameplay_b = {b.roots.at("coll_data"), b.roots.at("grGroundParam")};
  // Image descriptors the stage code finds by their address: Stadium's jumbotron is the texture whose
  // descriptor is the file's GrdPStadiumBG_OVDummy..._image_desc root (grStadium_801D3138 compares the
  // pointers). A skin mesh using its own copy of such a root uses the original's, or the screen never
  // shows the picture the stage draws into it.
  std::map<uint32_t, uint32_t> shared_root;   // skin root object -> the original's root of that name
  for (const auto& [name, at] : b.roots) {
    static const std::string kDesc = "_image_desc";
    if (name.size() > kDesc.size() && name.compare(name.size() - kDesc.size(), kDesc.size(), kDesc) == 0 && a.roots.count(name))
      shared_root[at] = a.roots.at(name);
  }
  std::set<uint32_t> whole_joints;   // the skin's joints under the models asked for whole
  std::function<void(const Archive&, uint32_t, std::set<uint32_t>&, unsigned)> tree =
      [&](const Archive& z, uint32_t j, std::set<uint32_t>& into, unsigned depth) {
        for (; j && depth < 256 && into.size() < 16384 && into.insert(j).second; j = z.pointers.count(j + 12) ? z.get(j + 12) : 0)
          if (z.pointers.count(j + 8)) tree(z, z.get(j + 8), into, depth + 1);
      };
  for (uint32_t i : whole) {
    const uint32_t pb = b.get(hb + 8) + i * 52;
    if (i < count && b.pointers.count(pb)) tree(b, b.get(pb), whole_joints, 0);
  }
  // A model whose joints hold the stage's points (map header +0: spawns, camera, blast lines) is
  // gameplay whatever a table says.
  std::set<uint32_t> point_roots;
  for (const Archive* z : {&a, &b}) {
    const uint32_t h = z->roots.at("map_head");
    if (!z->pointers.count(h)) continue;
    const uint32_t sets = z->get(h), n = z->get(h + 4);
    for (uint32_t i = 0; i < n && i < 64; ++i)
      if (z->pointers.count(sets + i * 12)) point_roots.insert((z == &a ? 0x80000000u : 0u) | z->get(sets + i * 12));
  }
  std::map<uint32_t, uint32_t> whole_from;   // model index -> the skin's model entry
  std::set<uint32_t> copy;                   // skin objects to copy (their start offsets)
  for (uint32_t i : whole) {
    if (i >= count) continue;
    const uint32_t pa = a.get(ha + 8) + i * 52, pb = b.get(hb + 8) + i * 52;
    if ((a.pointers.count(pa) && point_roots.count(0x80000000u | a.get(pa))) || (b.pointers.count(pb) && point_roots.count(b.get(pb)))) continue;
    std::set<uint32_t> reach;
    std::vector<uint32_t> pending;
    for (uint32_t k = 0; k < 52; k += 4) if (b.pointers.count(pb + k)) pending.push_back(b.get(pb + k));
    bool ok = !pending.empty();
    while (!pending.empty() && ok) {
      const uint32_t at = pending.back(); pending.pop_back();
      if (gameplay_b.count(at) || at >= b.size || (b.joint_offsets.count(at) && !whole_joints.count(at))) { ok = false; break; }
      if (shared_root.count(at)) continue;
      if (!reach.insert(at).second) continue;
      if (whole_joints.count(at) && (b.get(at + 4) & kBehaviourJoint)) { ok = false; break; }
      const uint32_t n = b.extent(at);
      if (b.externs.lower_bound(at) != b.externs.end() && b.externs.lower_bound(at)->first < uint64_t(at) + n) { ok = false; break; }
      for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p) pending.push_back(b.get(*p));
      if (reach.size() > 200000) ok = false;
    }
    if (!ok) continue;
    copy.insert(reach.begin(), reach.end());
    whole_from[i] = pb;
  }

  for (uint32_t i = 0; i < count; ++i) {
    if (whole_from.count(i)) continue;
    const uint32_t pa = a.get(ha + 8) + i * 52, pb = b.get(hb + 8) + i * 52;
    if (!a.pointers.count(pa)) continue;
    walk(a.get(pa), b.pointers.count(pb) ? b.get(pb) : 0, 0, true);
  }

  // 2. Skin meshes may bind to joints, as envelope-weighted stage geometry does.
  // Redirect those bindings to their paired original joints; never copy the skin's
  // gameplay skeleton. Unpaired bones and gameplay tables remain unsupported.
  std::map<uint32_t, uint32_t> original_joint;
  std::set<uint32_t> ambiguous_joints;
  for (const auto& [ja, jb] : pairs) if (jb) {
    if (!original_joint.emplace(jb, ja).second) ambiguous_joints.insert(jb);
  }
  for (uint32_t jb : ambiguous_joints) original_joint.erase(jb);
  std::map<uint32_t, uint32_t> mesh_of;   // original joint -> skin mesh offset, or UINT32_MAX for none
  std::set<uint32_t> paired_skin;
  for (const auto& [ja, jb] : pairs) if (jb) paired_skin.insert(jb);
  // A skin joint that moved its parent's mesh onto a new child of its own: the child has no
  // transform, no children and no behaviour, so its mesh drawn by the parent is the same picture
  // (Animelee's Yoshi's Story). Only when the parent has no mesh of its own in the skin.
  std::map<uint32_t, uint32_t> folded;   // original joint -> the skin child whose mesh it shows
  for (const auto& [ja, jb] : pairs) {
    if (!jb || (a.get(ja + 4) & kBehaviourJoint) || (b.get(jb + 4) & kBehaviourJoint) || b.pointers.count(jb + 16) ||
        !b.pointers.count(jb + 8))
      continue;
    uint32_t found = 0;
    int candidates = 0;
    for (uint32_t c = b.get(jb + 8), guard = 0; guard < 4096; ++guard) {
      if (!paired_skin.count(c) && !(b.get(c + 4) & kBehaviourJoint) && b.pointers.count(c + 16) &&
          !b.pointers.count(c + 8) && identity_transform(b, c)) {
        found = c; ++candidates;
      }
      if (!b.pointers.count(c + 12)) break;
      c = b.get(c + 12);
    }
    if (candidates == 1) folded[ja] = found;
  }
  for (const auto& [ja, jb] : pairs) {
    if (a.get(ja + 4) & kBehaviourJoint) continue;   // behaviour, not a mesh: untouched
    const uint32_t from = folded.count(ja) ? folded.at(ja) : jb;
    if (!from || (b.get(from + 4) & kBehaviourJoint) || !b.pointers.count(from + 16)) { mesh_of[ja] = UINT32_MAX; continue; }
    std::set<uint32_t> reach;
    std::vector<uint32_t> pending{b.get(from + 16)};
    bool ok = true;
    while (!pending.empty() && ok) {
      const uint32_t at = pending.back(); pending.pop_back();
      if (gameplay_b.count(at) || at >= b.size) { ok = false; break; }
      if (b.joint_offsets.count(at)) {
        if (!original_joint.count(at)) ok = false;
        continue;
      }
      if (shared_root.count(at)) continue;
      if (!reach.insert(at).second) continue;
      const uint32_t n = b.extent(at);
      // A slot the loader fills in from another file would arrive empty in the copy.
      if (b.externs.lower_bound(at) != b.externs.end() && b.externs.lower_bound(at)->first < uint64_t(at) + n) { ok = false; break; }
      for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p)
        pending.push_back(b.get(*p));
      if (reach.size() > 200000) ok = false;
    }
    if (!ok) continue;   // keeps the original mesh
    mesh_of[ja] = b.get(from + 16);
    copy.insert(reach.begin(), reach.end());
  }

  // 2b. Added scenery: the skin's branch, its joints and their meshes, as long as it reaches no joint
  //     paired above, no particle or spline joint, no gameplay table and no slot filled from another
  //     file. Otherwise it is left out, as before.
  std::set<uint32_t> paired_b;
  for (const auto& [ja, jb] : pairs) if (jb) paired_b.insert(jb);
  std::set<uint32_t> scenery_joints;
  for (auto it = scenery.begin(); it != scenery.end();) {
    std::set<uint32_t> reach;
    std::vector<uint32_t> pending{it->second};
    bool ok = true;
    while (!pending.empty() && ok) {
      const uint32_t at = pending.back(); pending.pop_back();
      if (paired_b.count(at) || gameplay_b.count(at) || whole_joints.count(at) || at >= b.size) { ok = false; break; }
      if (shared_root.count(at)) continue;
      if (!reach.insert(at).second) continue;
      if (b.joint_offsets.count(at) && (b.get(at + 4) & kBehaviourJoint)) { ok = false; break; }
      const uint32_t n = b.extent(at);
      if (b.externs.lower_bound(at) != b.externs.end() && b.externs.lower_bound(at)->first < uint64_t(at) + n) { ok = false; break; }
      for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p) pending.push_back(b.get(*p));
      if (reach.size() > 200000) ok = false;
    }
    if (!ok) { it = scenery.erase(it); continue; }
    for (uint32_t at : reach) if (b.joint_offsets.count(at)) scenery_joints.insert(at);
    copy.insert(reach.begin(), reach.end());
    ++it;
  }
  // 2c. Moved meshes: a skin joint with a mesh, no children and no behaviour that pairs with no
  //     original joint (the skin moved it), under a parent that does pair. Its own joint is copied
  //     and hung after the original parent's last child, so it is drawn where the skin put it; the
  //     original's joint there shows nothing (the skin has no mesh on it). Only where the parent's
  //     subtree is the last of its model: nothing that follows in the model moves along by one, so
  //     the stage code's and the collision's joint numbers stay the original's.
  std::map<uint32_t, std::vector<uint32_t>> moved_leaves;   // original parent -> skin joints hung under it
  std::set<uint32_t> folded_children;   // already drawn by their parent (folded above): not again
  for (const auto& [ja, child] : folded) folded_children.insert(child);
  std::set<uint32_t> point_joints;   // the original's joints in models holding the stage's points: never changed
  for (uint32_t r : point_roots) if (r & 0x80000000u) tree(a, r & 0x7FFFFFFFu, point_joints, 0);
  for (const auto& [ja, jb] : pairs) {
    if (!jb || !tail_joints.count(ja) || !b.pointers.count(jb + 8) || !a.pointers.count(ja + 8)) continue;
    if (point_joints.count(ja)) continue;
    if ((a.get(ja + 4) & kBehaviourJoint) || (b.get(jb + 4) & kBehaviourJoint)) continue;
    for (uint32_t c = b.get(jb + 8), guard = 0; guard < 4096; ++guard) {
      if (!paired_b.count(c) && !scenery_joints.count(c) && !whole_joints.count(c) && !folded_children.count(c) &&
          !(b.get(c + 4) & kBehaviourJoint) &&
          !b.pointers.count(c + 8) && b.pointers.count(c + 16)) {
        std::set<uint32_t> reach{c};
        std::vector<uint32_t> pending;
        for (uint32_t k = 0; k < 0x40; k += 4)
          if (k != 8 && k != 12 && b.pointers.count(c + k)) pending.push_back(b.get(c + k));
        bool ok = true;
        while (!pending.empty() && ok) {
          const uint32_t at = pending.back(); pending.pop_back();
          if (gameplay_b.count(at) || at >= b.size) { ok = false; break; }
          if (b.joint_offsets.count(at)) { if (!original_joint.count(at)) ok = false; continue; }
          if (shared_root.count(at)) continue;
          if (!reach.insert(at).second) continue;
          const uint32_t n = b.extent(at);
          if (b.externs.lower_bound(at) != b.externs.end() && b.externs.lower_bound(at)->first < uint64_t(at) + n) { ok = false; break; }
          for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p) pending.push_back(b.get(*p));
          if (reach.size() > 200000) ok = false;
        }
        if (ok && b.extent(c) >= 0x40) {
          moved_leaves[ja].push_back(c);
          scenery_joints.insert(c);
          copy.insert(reach.begin(), reach.end());
        }
      }
      if (!b.pointers.count(c + 12)) break;
      c = b.get(c + 12);
    }
  }

  // 3. Lay the copied objects out after the original data: contiguous runs stay together, and each
  //    keeps its position modulo 32 (texture data must stay 32-byte aligned).
  std::vector<uint8_t> data(clean.begin() + 32, clean.begin() + 32 + a.size);
  std::map<uint32_t, uint32_t> moved;   // skin offset -> new offset
  for (auto it = copy.begin(); it != copy.end();) {
    const uint32_t run_start = *it;
    uint32_t run_end = run_start + b.extent(run_start);
    auto jt = std::next(it);
    while (jt != copy.end() && *jt == run_end) { run_end += b.extent(*jt); ++jt; }
    size_t base = (data.size() + 31) & ~size_t(31);
    base += run_start & 31;
    data.resize(base, 0);
    data.insert(data.end(), b.bytes.begin() + 32 + run_start, b.bytes.begin() + 32 + run_end);
    for (auto kt = it; kt != jt; ++kt) moved[*kt] = uint32_t(base + (*kt - run_start));
    it = jt;
  }
  data.resize((data.size() + 31) & ~size_t(31), 0);

  // 4. Relocations: the original's, the copied objects' own (moved), and each joint's new mesh.
  std::set<uint32_t> relocs(a.pointers.begin(), a.pointers.end());
  std::set<uint32_t> leaf_joints;   // 2c's joints: their child and next links are set below
  for (const auto& [parent, leaves] : moved_leaves) leaf_joints.insert(leaves.begin(), leaves.end());
  for (const auto& [from, to] : moved) {
    const uint32_t n = b.extent(from);
    for (auto p = b.pointers.lower_bound(from); p != b.pointers.end() && *p < uint64_t(from) + n; ++p) {
      const uint32_t at = to + (*p - from);
      if (leaf_joints.count(from) && (*p - from == 8 || *p - from == 12)) continue;
      const auto target = moved.find(b.get(*p));
      if (target != moved.end()) put(data, at, target->second);
      else if (shared_root.count(b.get(*p))) put(data, at, shared_root.at(b.get(*p)));
      else {
        const auto joint = original_joint.find(b.get(*p));
        if (joint == original_joint.end()) {
          if (std::getenv("MELEE_GRAFT_DEBUG")) std::fprintf(stderr, "graft: object %u (+%u) points at %u, not copied\n", from, *p - from, b.get(*p));
          *note = "a skin mesh points outside what was copied"; return false;
        }
        put(data, at, joint->second);
      }
      relocs.insert(at);
    }
  }
  unsigned shown = 0, hidden = 0, kept = 0;
  std::set<uint32_t> unhooked;   // original objects whose pointer is overwritten below
  for (const auto& [ja, jb] : pairs) {
    if (a.get(ja + 4) & kBehaviourJoint) continue;
    const auto m = mesh_of.find(ja);
    if (m == mesh_of.end()) { ++kept; continue; }
    if (jb) {
      // Opaque/translucent draw masks and other render flags determine which
      // branches HSD traverses. Keeping the original masks drew scenery the
      // skin deliberately excluded, producing a mixture of both stages online.
      // HIDDEN, transform flags and every behavior flag remain the original's.
      const uint32_t draw = (b.get(jb + 4) | (folded.count(ja) ? b.get(folded.at(ja) + 4) : 0u)) & kDrawFlags;
      put(data, ja + 4, (a.get(ja + 4) & ~kDrawFlags) | draw);
    }
    if (a.pointers.count(ja + 16)) unhooked.insert(a.get(ja + 16));
    if (m->second == UINT32_MAX) {
      put(data, ja + 16, 0); relocs.erase(ja + 16); ++hidden;
    } else {
      put(data, ja + 16, moved.at(m->second)); relocs.insert(ja + 16); ++shown;
    }
  }
  for (const auto& [ja, branch] : scenery) { put(data, ja + 12, moved.at(branch)); relocs.insert(ja + 12); }
  for (const auto& [parent, leaves] : moved_leaves) {
    // The original parent's last child, and whatever scenery is already hung after it.
    uint32_t last = a.get(parent + 8);
    for (uint32_t guard = 0; guard < 4096 && a.pointers.count(last + 12); ++guard) last = a.get(last + 12);
    const auto after = scenery.find(last);
    for (size_t k = 0; k < leaves.size(); ++k) {
      const uint32_t at = moved.at(leaves[k]);
      put(data, at + 8, 0); relocs.erase(at + 8);
      if (k + 1 < leaves.size()) { put(data, at + 12, moved.at(leaves[k + 1])); relocs.insert(at + 12); }
      else if (after != scenery.end()) { put(data, at + 12, moved.at(after->second)); relocs.insert(at + 12); }
      else { put(data, at + 12, 0); relocs.erase(at + 12); }
    }
    put(data, last + 12, moved.at(leaves.front())); relocs.insert(last + 12);
  }
  // Models taken whole: the original's entry points at the skin's model (its pointer slots); the
  // entry's other words stay the original's.
  std::set<uint32_t> whole_models;
  for (const auto& [i, pb] : whole_from) {
    const uint32_t pa = a.get(ha + 8) + i * 52;
    for (uint32_t k = 0; k < 52; k += 4) {
      if (a.pointers.count(pa + k)) unhooked.insert(a.get(pa + k));
      if (b.pointers.count(pb + k)) { put(data, pa + k, moved.at(b.get(pb + k))); relocs.insert(pa + k); }
      else if (a.pointers.count(pa + k)) { put(data, pa + k, 0); relocs.erase(pa + k); }
    }
    whole_models.insert(i);
  }
  // Every original object that lost its pointer keeps one, in a table nothing reads: the archive's
  // object bounds (each object ends where the next pointed-to one starts) then stay the original's,
  // and the gameplay tables beside an unhooked model are measured as before.
  // The table's first word points at the table itself: an object ends where the next pointed-to one
  // starts, so without it the last copied object would seem to run on into the table, and added
  // scenery would seem to reach the original objects listed there.
  if (!unhooked.empty()) {
    data.resize((data.size() + 31) & ~size_t(31), 0);
    const size_t table = data.size();
    data.resize(table + 4, 0);
    put(data, table, (uint32_t)table);
    relocs.insert((uint32_t)table);
    for (uint32_t target : unhooked) {
      const size_t at = data.size();
      data.resize(at + 4, 0);
      put(data, at, target);
      relocs.insert((uint32_t)at);
    }
    data.resize((data.size() + 31) & ~size_t(31), 0);
  }

  // 5. The archive: header, data, relocation table, then the original's root, external and string
  //    tables unchanged (they name data offsets, which the original part keeps).
  const uint32_t np = word(clean.data() + 12);
  const size_t old_tables = 32ull + a.size + size_t(word(clean.data() + 8)) * 4;
  std::vector<uint8_t> file(32, 0);
  std::copy(clean.begin() + 16, clean.begin() + 32, file.begin() + 16);
  file.insert(file.end(), data.begin(), data.end());
  for (uint32_t r : relocs) { file.resize(file.size() + 4); put(file, file.size() - 4, r); }
  file.insert(file.end(), clean.begin() + old_tables, clean.end());   // roots (np entries) + strings
  put(file, 0, uint32_t(file.size()));
  put(file, 4, uint32_t(data.size()));
  put(file, 8, uint32_t(relocs.size()));
  put(file, 12, np);

  // 6. The proof: the grafted file must match the original in every gameplay respect.
  std::string why;
  if (!matches(clean, file, &why, whole_models)) { *note = "the grafted stage did not match the original's gameplay: " + why; return false; }
  // How much of the skin's look made it: its meshes that found a place, of all it has.
  std::set<uint32_t> used, all;
  for (const auto& [ja, m] : mesh_of) if (m != UINT32_MAX) used.insert(m);
  for (uint32_t j : b.joint_offsets)
    if (!(b.get(j + 4) & kBehaviourJoint) && b.pointers.count(j + 16)) all.insert(b.get(j + 16));
  for (const auto* joints : {&whole_joints, &scenery_joints})   // models taken whole and added scenery draw every mesh they have
    for (uint32_t j : *joints)
      if (moved.count(j) && b.joint_offsets.count(j) && !(b.get(j + 4) & kBehaviourJoint) && b.pointers.count(j + 16)) used.insert(b.get(j + 16));
  for (auto it = used.begin(); it != used.end();) {
    if (!all.count(*it)) it = used.erase(it);
    else ++it;
  }
  // Gameplay equivalence alone cannot establish that this is a usable skin.
  // Dropping unmatched geometry produced invisible floors/scenery online. Keep
  // the standard stage when this conversion cannot retain every skin mesh.
  // Offline the caller still serves the original, unconverted skin.
  if (used.size() != all.size() && std::getenv("MELEE_GRAFT_DEBUG")) {
    // Which skin meshes found no place, by the skin model that holds them (hidden test runs only).
    std::map<uint32_t, uint32_t> model_of;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t pb = b.get(hb + 8) + i * 52;
      if (!b.pointers.count(pb)) continue;
      std::set<uint32_t> joints;
      tree(b, b.get(pb), joints, 0);
      for (uint32_t j : joints) model_of.emplace(j, i);
    }
    for (uint32_t j : b.joint_offsets) {
      if ((b.get(j + 4) & kBehaviourJoint) || !b.pointers.count(j + 16) || used.count(b.get(j + 16))) continue;
      const auto m = model_of.find(j);
      std::fprintf(stderr, "graft: skin mesh at joint %u (model %d, flags %08X) %s\n", j,
                   m == model_of.end() ? -1 : (int)m->second, b.get(j + 4),
                   paired_b.count(j) ? "paired, but its mesh reaches something not copied" : "has no original joint to sit on");
    }
  }
  if (used.size() != all.size()) {
    *note = "incomplete visual conversion (" + std::to_string(used.size()) + " of the skin's " +
            std::to_string(all.size()) + " meshes retained); using the standard stage online";
    return false;
  }
  *out = std::move(file);
  *note = std::to_string(shown) + " joints show the skin, " + std::to_string(hidden) + " the skin removed, " +
          std::to_string(kept) + " keep the original mesh; " + std::to_string(used.size()) + " of the skin's " +
          std::to_string(all.size()) + " meshes drawn";
  if (!scenery_joints.empty()) *note += "; " + std::to_string(scenery_joints.size()) + " joints of added scenery";
  if (!whole_models.empty()) {
    *note += "; the skin's own model";
    for (uint32_t i : whole_models) *note += " " + std::to_string(i);
    *note += " drawn whole";
  }
  *note += collision_note;
  return true;
}

// A skin the joint-by-joint graft cannot place (its joints rebuilt, its collision or models changed:
// Melee 3D's remade stages) is still drawn online (owner, 11-28: no skin is held back). The served
// file is the original archive whole, every joint, animation, collision line and table the game
// simulates with; the original's meshes draw nothing (their shapes are unhooked); each skin model is
// copied and hung after the last joint of the original model of the same number (models the skin
// adds past the original's count after the last drawn one), where Compare::scenery allows added
// drawing. The copies carry no particle or spline behaviour and no animation (HSD_JObjAddAnimAll
// stops at the original's joints), so they stand where the skin put them. A skin model that reaches
// a gameplay table, a slot filled from another file or another model's joint keeps the original
// model's own meshes. matches() proves the result.
inline bool overlay_visuals(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& skin,
                            std::vector<uint8_t>* out, std::string* note) {
  using namespace graft_detail;
  out->clear();
  Archive a{clean}, b{skin};
  if (!a.parse()) { *note = "the original stage file is not one this reads"; return false; }
  if (!b.parse()) { *note = "the skin's stage tables are malformed or unsupported"; return false; }
  if (!a.roots.count("map_head") || !b.roots.count("map_head")) { *note = "a stage file without a model table"; return false; }
  const uint32_t ha = a.roots.at("map_head"), hb = b.roots.at("map_head");
  if (!a.bounds(ha, 16) || !b.bounds(hb, 16)) { *note = "the stage's model table is truncated"; return false; }
  const uint32_t count = a.get(ha + 12), skin_count = b.get(hb + 12);
  if (!count || count > 256 || skin_count > 256 || !a.pointers.count(ha + 8) || !b.pointers.count(hb + 8) ||
      !a.bounds(a.get(ha + 8), uint64_t(count) * 52) || !b.bounds(b.get(hb + 8), uint64_t(skin_count) * 52)) {
    *note = "the stage's model table is not one this reads"; return false;
  }
  std::function<void(const Archive&, uint32_t, std::set<uint32_t>&, unsigned)> tree =
      [&](const Archive& z, uint32_t j, std::set<uint32_t>& into, unsigned depth) {
        for (uint32_t guard = 0; j && depth < 256 && into.size() < 16384 && guard < 4096 && into.insert(j).second; ++guard) {
          if (z.pointers.count(j + 8)) tree(z, z.get(j + 8), into, depth + 1);
          if (!z.pointers.count(j + 12)) break;
          j = z.get(j + 12);
        }
      };
  // Models holding the stage's points (map header +0): never changed.
  std::set<uint32_t> point_a, point_b;
  for (const Archive* z : {&a, &b}) {
    const uint32_t h = z->roots.at("map_head");
    if (!z->pointers.count(h)) continue;
    const uint32_t sets = z->get(h), n = z->get(h + 4);
    for (uint32_t i = 0; i < n && i < 64; ++i)
      if (z->bounds(sets + i * 12, 4) && z->pointers.count(sets + i * 12)) (z == &a ? point_a : point_b).insert(z->get(sets + i * 12));
  }
  std::set<uint32_t> tables_b;   // the skin's named objects but images and palettes
  for (const auto& root : b.roots) if (!visual_root(root.first)) tables_b.insert(root.second);
  auto model_root = [](const Archive& z, uint32_t h, uint32_t i) -> uint32_t {
    const uint32_t p = z.get(h + 8) + i * 52;
    return z.pointers.count(p) ? z.get(p) : 0;
  };
  // The skin models to copy, each with everything it reaches.
  std::map<uint32_t, std::set<uint32_t>> reach_of;   // skin model -> objects
  for (uint32_t j = 0; j < skin_count; ++j) {
    const uint32_t rb = model_root(b, hb, j);
    if (!rb || point_b.count(rb) || !b.joint_offsets.count(rb)) continue;
    if (j < count) { const uint32_t ra = model_root(a, ha, j); if (!ra || point_a.count(ra) || !a.joint_offsets.count(ra)) continue; }
    std::set<uint32_t> joints; tree(b, rb, joints, 0);
    std::set<uint32_t> reach; std::vector<uint32_t> pending{rb};
    bool ok = true;
    while (!pending.empty() && ok) {
      const uint32_t at = pending.back(); pending.pop_back();
      if (at >= b.size || tables_b.count(at)) { ok = false; break; }
      if (!reach.insert(at).second) continue;
      if (reach.size() > 200000) { ok = false; break; }
      if (b.joint_offsets.count(at) && !joints.count(at)) { ok = false; break; }   // another model's joint
      const uint32_t n = b.extent(at);
      const auto e = b.externs.lower_bound(at);
      if (e != b.externs.end() && e->first < uint64_t(at) + n) { ok = false; break; }
      const bool behaviour = b.joint_offsets.count(at) && (b.get(at + 4) & kBehaviourJoint);
      for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p) {
        if (behaviour && *p == at + 16) continue;   // its particle or spline data is not copied
        pending.push_back(b.get(*p));
      }
    }
    if (ok) reach_of[j] = std::move(reach);
  }
  std::string refused;   // models the proof refused, each keeping the original's meshes
  for (unsigned attempt = 0; attempt < 64; ++attempt) {
  if (reach_of.empty()) { *note = "no model of the skin can be drawn on its own" + refused; return false; }
  // The original model each copy hangs after: its own number, or the last original model drawn.
  uint32_t last_model = UINT32_MAX;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t ra = model_root(a, ha, i);
    if (ra && !point_a.count(ra) && a.joint_offsets.count(ra)) last_model = i;
  }
  if (last_model == UINT32_MAX) { *note = "the original stage has no drawn model"; return false; }
  std::map<uint32_t, std::vector<uint32_t>> hung;   // original model -> skin models after it
  for (const auto& [j, r] : reach_of) hung[j < count ? j : last_model].push_back(j);

  std::set<uint32_t> copy;
  for (const auto& [j, r] : reach_of) copy.insert(r.begin(), r.end());
  // The skin model's first animation and material animation (model entry +4/+8, each a list of
  // trees), with its loop flag (+40, a byte per animation): played on the copies, whose joints no
  // stage code reads (game side, shim/mu_skin_visual.c mu_stage_skin_anims).
  struct Anim { uint32_t joint = 0, material = 0, loop = 0; };
  std::map<uint32_t, Anim> anim_of;
  for (const auto& [j, r] : reach_of) {
    const uint32_t pb = b.get(hb + 8) + j * 52;
    Anim an;
    for (uint32_t k : {4u, 8u}) {
      if (!b.pointers.count(pb + k)) continue;
      const uint32_t list = b.get(pb + k);
      if (!b.pointers.count(list)) continue;
      const uint32_t first = b.get(list);
      std::set<uint32_t> reach; std::vector<uint32_t> pending{first};
      bool ok = true;
      while (!pending.empty() && ok) {
        const uint32_t at = pending.back(); pending.pop_back();
        if (at >= b.size || tables_b.count(at) || b.joint_offsets.count(at)) { ok = false; break; }
        if (!reach.insert(at).second) continue;
        if (reach.size() > 200000) { ok = false; break; }
        const uint32_t n = b.extent(at);
        const auto e = b.externs.lower_bound(at);
        if (e != b.externs.end() && e->first < uint64_t(at) + n) { ok = false; break; }
        for (auto q = b.pointers.lower_bound(at); q != b.pointers.end() && *q < uint64_t(at) + n; ++q) pending.push_back(b.get(*q));
      }
      if (!ok) continue;
      copy.insert(reach.begin(), reach.end());
      (k == 4 ? an.joint : an.material) = first;
    }
    if (b.pointers.count(pb + 40) && b.bounds(b.get(pb + 40), 1)) an.loop = b.bytes[32ull + b.get(pb + 40)];
    if (an.joint || an.material) anim_of[j] = an;
  }
  std::vector<uint8_t> data(clean.begin() + 32, clean.begin() + 32 + a.size);
  std::map<uint32_t, uint32_t> moved;
  for (auto it = copy.begin(); it != copy.end();) {
    const uint32_t run_start = *it;
    uint32_t run_end = run_start + b.extent(run_start);
    auto jt = std::next(it);
    while (jt != copy.end() && *jt == run_end) { run_end += b.extent(*jt); ++jt; }
    size_t base = (data.size() + 31) & ~size_t(31);
    base += run_start & 31;
    data.resize(base, 0);
    data.insert(data.end(), b.bytes.begin() + 32 + run_start, b.bytes.begin() + 32 + run_end);
    for (auto kt = it; kt != jt; ++kt) moved[*kt] = uint32_t(base + (*kt - run_start));
    it = jt;
  }
  data.resize((data.size() + 31) & ~size_t(31), 0);
  std::set<uint32_t> relocs(a.pointers.begin(), a.pointers.end());
  for (const auto& [from, to] : moved) {
    const uint32_t n = b.extent(from);
    const bool joint = b.joint_offsets.count(from) != 0;
    const bool behaviour = joint && (b.get(from + 4) & kBehaviourJoint);
    for (auto p = b.pointers.lower_bound(from); p != b.pointers.end() && *p < uint64_t(from) + n; ++p) {
      const uint32_t at = to + (*p - from);
      const auto target = moved.find(b.get(*p));
      if ((behaviour && *p == from + 16) || target == moved.end()) { put(data, at, 0); continue; }
      put(data, at, target->second); relocs.insert(at);
    }
    if (behaviour) put(data, to + 4, b.get(from + 4) & ~kBehaviourJoint);
  }
  // Each copy hangs after the last joint of the original model's root chain; a skin model's own root
  // siblings come along, and the next copy follows the last of them.
  unsigned copies = 0;
  struct Played { uint32_t model, position, length; Anim anim; };
  std::vector<Played> played;
  for (const auto& [i, list] : hung) {
    uint32_t tail = model_root(a, ha, i), position = 1;   // position: links from the model's root
    for (uint32_t guard = 0; guard < 4096 && a.pointers.count(tail + 12); ++guard) { tail = a.get(tail + 12); ++position; }
    for (uint32_t j : list) {
      const uint32_t rb = model_root(b, hb, j);
      put(data, tail + 12, moved.at(rb)); relocs.insert(tail + 12);
      uint32_t end = rb, length = 1;
      for (uint32_t guard = 0; guard < 4096 && b.pointers.count(end + 12) && moved.count(b.get(end + 12)); ++guard) { end = b.get(end + 12); ++length; }
      if (anim_of.count(j)) played.push_back({i, position, length, anim_of.at(j)});
      position += length;
      tail = moved.at(end);
      ++copies;
    }
  }
  // The table the game reads them from: {model, position, length, joint animation, material
  // animation, loop} per copy, ended by model 0xFFFFFFFF. Named mu_skin_anim (a drawing root).
  uint32_t anim_table = 0;
  if (!played.empty()) {
    data.resize((data.size() + 31) & ~size_t(31), 0);
    anim_table = (uint32_t)data.size();
    data.resize(data.size() + (played.size() + 1) * 24, 0);
    for (size_t k = 0; k < played.size(); ++k) {
      const uint32_t at = anim_table + (uint32_t)k * 24;
      put(data, at, played[k].model); put(data, at + 4, played[k].position); put(data, at + 8, played[k].length);
      if (played[k].anim.joint) { put(data, at + 12, moved.at(played[k].anim.joint)); relocs.insert(at + 12); }
      if (played[k].anim.material) { put(data, at + 16, moved.at(played[k].anim.material)); relocs.insert(at + 16); }
      put(data, at + 20, played[k].anim.loop);
    }
    put(data, anim_table + (uint32_t)played.size() * 24, 0xFFFFFFFFu);
  }
  // The original meshes of every model the skin replaced draw nothing: each display object of each
  // of its joints loses its shapes (materials and textures stay, for any stage code that reads them).
  std::set<uint32_t> unhooked;
  unsigned emptied = 0;
  for (const auto& [j, r] : reach_of) {
    if (j >= count) continue;
    std::set<uint32_t> joints; tree(a, model_root(a, ha, j), joints, 0);
    for (uint32_t ja : joints) {
      if ((a.get(ja + 4) & kBehaviourJoint) || !a.pointers.count(ja + 16)) continue;
      for (uint32_t d = a.get(ja + 16), guard = 0; guard < 4096 && a.bounds(d, 16); ++guard) {
        if (a.pointers.count(d + 12)) { unhooked.insert(a.get(d + 12)); put(data, d + 12, 0); relocs.erase(d + 12); ++emptied; }
        if (!a.pointers.count(d + 4)) break;
        d = a.get(d + 4);
      }
    }
  }
  if (!unhooked.empty()) {
    data.resize((data.size() + 31) & ~size_t(31), 0);
    const size_t table = data.size();
    data.resize(table + 4, 0);
    put(data, table, (uint32_t)table);
    relocs.insert((uint32_t)table);
    for (uint32_t target : unhooked) {
      const size_t at = data.size();
      data.resize(at + 4, 0);
      put(data, at, target);
      relocs.insert((uint32_t)at);
    }
    data.resize((data.size() + 31) & ~size_t(31), 0);
  }
  const uint32_t np = word(clean.data() + 12);
  const size_t old_tables = 32ull + a.size + size_t(word(clean.data() + 8)) * 4;
  std::vector<uint8_t> file(32, 0);
  std::copy(clean.begin() + 16, clean.begin() + 32, file.begin() + 16);
  file.insert(file.end(), data.begin(), data.end());
  for (uint32_t r : relocs) { file.resize(file.size() + 4); put(file, file.size() - 4, r); }
  const uint32_t ne = word(clean.data() + 16);
  file.insert(file.end(), clean.begin() + old_tables, clean.begin() + old_tables + size_t(np) * 8);
  const size_t strings_old = old_tables + size_t(np + ne) * 8;
  if (anim_table) {
    file.resize(file.size() + 8, 0);
    put(file, file.size() - 8, anim_table);
    put(file, file.size() - 4, uint32_t(clean.size() - strings_old));
  }
  file.insert(file.end(), clean.begin() + old_tables + size_t(np) * 8, clean.end());
  if (anim_table) { static const char kName[] = "mu_skin_anim"; file.insert(file.end(), kName, kName + sizeof(kName)); }
  file.resize((file.size() + 3) & ~size_t(3), 0);
  put(file, 0, uint32_t(file.size()));
  put(file, 4, uint32_t(data.size()));
  put(file, 8, uint32_t(relocs.size()));
  put(file, 12, np + (anim_table ? 1 : 0));
  std::string why;
  if (!matches(clean, file, &why)) {
    // "model N: ...": that model keeps the original's meshes, and the rest are tried again.
    unsigned bad = 0;
    if (std::sscanf(why.c_str(), "model %u:", &bad) == 1 && reach_of.erase(bad)) {
      refused += "; model " + std::to_string(bad) + " kept (" + why + ")";
      continue;
    }
    *note = "the drawn-over stage did not match the original's gameplay: " + why + refused;
    return false;
  }
  *out = std::move(file);
  *note = "the skin's " + std::to_string(copies) + " models drawn over the original stage (" +
          std::to_string(emptied) + " original shapes hidden, " + std::to_string(played.size()) +
          " animated); its collision is not used online" + refused;
  return true;
  }
  *note = "the drawn-over stage did not match the original's gameplay" + refused;
  return false;
}

}  // namespace host::cosmetics::stage_safety
