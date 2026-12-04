// Tap jump off and tilt stick in a network match: the messages and the one decision every machine
// takes from them. Pure, no host state: the same messages give the same bytes everywhere.
//
// Version 1 carries four player slots and remains the protocol for ordinary matches. Version 2 carries
// the same per-player offers and answers for all six Triples seats. It is selected only after every
// player advertises MU_BUILD_CAPS5_CONTROLS6; a v1 peer never receives a v2 message.
// Every person offers their own choices and answers each other person's latest offer. A requested
// option is used only when every other person says yes; until then, or after one no, all play defaults.
// Offers and answers are sent before the lock-in on the ordered channel. The version-specific decision
// is folded into the setup hash, so peers with different decisions cannot start the same match.
//
// offer:  'M' 'U' 'C' version, kind 0, sender port, offer sequence, bits
// answer: 'M' 'U' 'C' version, kind 1, sender port, about port, offer sequence, 1 yes / 0 no
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../abi/mu_controls.h"
#include "../abi/mu_setup_hash.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace controls::wire {

constexpr uint8_t kVersion = 1;
constexpr uint8_t kVersion6 = 2;
constexpr uint8_t kOffer = 0, kAnswer = 1;
constexpr size_t kOfferSize = 8, kAnswerSize = 9;
constexpr int kPorts = 4;       // version 1 ABI
constexpr int kPorts6 = 6;      // version 2 ABI

inline int ports(uint8_t version) { return version == kVersion6 ? kPorts6 : version == kVersion ? kPorts : 0; }

struct Message {
  uint8_t version = 0;
  uint8_t kind = 0xFF;
  uint8_t sender = 0;   // sender's player port
  uint8_t about = 0;    // answer: whose offer it answers
  uint8_t seq = 0;      // offer sequence (offer: its own; answer: the one answered)
  uint8_t bits = 0;     // offer: MU_CONTROL_* bits, normalized
  bool yes = false;     // answer
};

inline std::vector<uint8_t> encode_offer(uint8_t version, uint8_t sender, uint8_t seq, unsigned bits) {
  return {'M', 'U', 'C', version, kOffer, sender, seq, (uint8_t)mu_controls_normalize(bits)};
}
inline std::vector<uint8_t> encode_offer(uint8_t sender, uint8_t seq, unsigned bits) {
  return encode_offer(kVersion, sender, seq, bits);
}
inline std::vector<uint8_t> encode_answer(uint8_t version, uint8_t sender, uint8_t about, uint8_t seq, bool yes) {
  return {'M', 'U', 'C', version, kAnswer, sender, about, seq, (uint8_t)(yes ? 1 : 0)};
}
inline std::vector<uint8_t> encode_answer(uint8_t sender, uint8_t about, uint8_t seq, bool yes) {
  return encode_answer(kVersion, sender, about, seq, yes);
}

// Exactly one of the two layouts, a supported version, valid ports, an answer never about its sender,
// and only known bits (unnormalized bits are refused, not repaired). False: nothing is used.
inline bool decode(const uint8_t* data, size_t size, Message* out) {
  if (!data || !out || size < 6 || data[0] != 'M' || data[1] != 'U' || data[2] != 'C') return false;
  const int port_count = ports(data[3]);
  if (!port_count) return false;
  Message m;
  m.version = data[3];
  m.kind = data[4];
  m.sender = data[5];
  if (m.sender >= port_count) return false;
  if (m.kind == kOffer) {
    if (size != kOfferSize) return false;
    m.seq = data[6];
    m.bits = data[7];
    if (m.bits != mu_controls_normalize(m.bits)) return false;
  } else if (m.kind == kAnswer) {
    if (size != kAnswerSize) return false;
    m.about = data[6];
    m.seq = data[7];
    if (m.about >= port_count || m.about == m.sender || data[8] > 1) return false;
    m.yes = data[8] == 1;
  } else {
    return false;
  }
  *out = m;
  return true;
}

// Everything every machine has heard (its own messages included), by player port.
struct State {
  uint8_t version = kVersion;
  bool player[kPorts6] = {};
  bool have_offer[kPorts6] = {};
  uint8_t seq[kPorts6] = {}, bits[kPorts6] = {};
  bool have_answer[kPorts6][kPorts6] = {};    // [who answered][whose offer]
  uint8_t answer_seq[kPorts6][kPorts6] = {};
  bool yes[kPorts6][kPorts6] = {};
};

inline void apply(State& s, const Message& m) {
  const int port_count = ports(s.version);
  if (!port_count || m.version != s.version || m.sender >= port_count || !s.player[m.sender]) return;
  if (m.kind == kOffer) {
    s.have_offer[m.sender] = true;
    s.seq[m.sender] = m.seq;
    s.bits[m.sender] = m.bits;
  } else if (m.kind == kAnswer && m.about < port_count && s.player[m.about]) {
    s.have_answer[m.sender][m.about] = true;
    s.answer_seq[m.sender][m.about] = m.seq;
    s.yes[m.sender][m.about] = m.yes;
  }
}

// The match word (one byte per port): every player's offer when all is agreed, else 0.
inline uint64_t decide(const State& s) {
  const int port_count = ports(s.version);
  if (!port_count) return 0;
  int players = 0;
  bool anything = false;
  for (int p = 0; p < port_count; ++p) {
    if (!s.player[p]) continue;
    ++players;
    if (!s.have_offer[p]) return 0;
    if (s.bits[p]) anything = true;
  }
  if (players < 2 || !anything) return 0;
  for (int t = 0; t < port_count; ++t) {
    if (!s.player[t] || !(s.bits[t] & (MU_CONTROL_TAPJUMP_OFF | MU_CONTROL_TILT_STICK | MU_CONTROL_AUTO_LCANCEL | MU_CONTROL_20XX103))) continue;
    for (int p = 0; p < port_count; ++p) {
      if (p == t || !s.player[p]) continue;
      if (!s.have_answer[p][t] || s.answer_seq[p][t] != s.seq[t] || !s.yes[p][t]) return 0;
    }
  }
  uint64_t word = 0;
  for (int p = 0; p < port_count; ++p)
    if (s.player[p]) word = mu_controls_with_slot64(word, p, s.bits[p]);
  return word;
}

inline bool settled(const State& s) {
  const int port_count = ports(s.version);
  if (!port_count) return false;
  for (int p = 0; p < port_count; ++p)
    if (s.player[p] && !s.have_offer[p]) return false;
  for (int t = 0; t < port_count; ++t) {
    if (!s.player[t] || !(s.bits[t] & (MU_CONTROL_TAPJUMP_OFF | MU_CONTROL_TILT_STICK | MU_CONTROL_AUTO_LCANCEL | MU_CONTROL_20XX103))) continue;
    for (int p = 0; p < port_count; ++p)
      if (p != t && s.player[p] && (!s.have_answer[p][t] || s.answer_seq[p][t] != s.seq[t])) return false;
  }
  return true;
}

// Version 1 deliberately preserves the old hash byte-for-byte. Version 2 has a distinct tag and folds
// all six slots, so four-port and six-port peers can never silently agree on different layouts.
inline uint64_t fold_inputs(uint64_t inputs, bool exchanging, uint8_t version, uint64_t word) {
  if (!exchanging) return inputs;
  if (version == kVersion) return mu_fnv64_u32(mu_fnv64_bytes(inputs, "mu-controls-1", 13), (uint32_t)word);
  if (version == kVersion6) return mu_fnv64_u64(mu_fnv64_bytes(inputs, "mu-controls-2", 13), word);
  return inputs;
}
inline uint64_t fold_inputs(uint64_t inputs, bool exchanging, uint32_t word) {
  return fold_inputs(inputs, exchanging, kVersion, word);
}

}  // namespace controls::wire
