// The voice message's bytes after its message id (NP_MSG_MU_VOICE). No I/O: shared with the tests.
//   'M' 'U' 'V', version 1, sender's in-game port (0..3), sequence (big endian, 2 bytes), flags,
//   then one 20 ms Opus frame (1..kMaxOpus bytes).
// flags bit 0: the last frame before the sender stopped talking. Any other bit: refused.
// Version 2 (1.0.49 on): frames up to 1275 bytes (Opus's largest, 320 kbps and more), and flags bit 1, the hello:
// "I take version 2", one byte that is not played. 1.0.48 and older refuse version 2, so a sender keeps to version 1
// frames of at most kMaxOpusV1 bytes (96 kbps) until every voice peer has said hello.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace host::voice::wire {
constexpr size_t kHeader = 8;
constexpr size_t kMaxOpus = 1275;
constexpr size_t kMaxOpusV1 = 255;
constexpr uint8_t kFlagEnd = 1;
constexpr uint8_t kFlagHello = 2;   // version 2 only
constexpr uint8_t kVersion = 1;
constexpr uint8_t kVersionBig = 2;

struct Frame {
  uint8_t player = 0, flags = 0, version = 1;
  uint16_t sequence = 0;
  const uint8_t* opus = nullptr;
  size_t size = 0;
};
// out must hold kHeader + size bytes. Returns the length written, 0 when the frame cannot be sent.
// big: version 2 (only to peers that said hello); otherwise version 1, at most kMaxOpusV1 bytes and no hello.
inline size_t encode(uint8_t* out, size_t capacity, uint8_t player, uint16_t sequence, uint8_t flags,
                     const uint8_t* opus, size_t size, bool big = false) {
  const uint8_t allowed = big ? (kFlagEnd | kFlagHello) : kFlagEnd;
  if (!out || !opus || size == 0 || size > (big ? kMaxOpus : kMaxOpusV1) || player > 3 || (flags & ~allowed) || capacity < kHeader + size) return 0;
  out[0] = 'M'; out[1] = 'U'; out[2] = 'V'; out[3] = big ? kVersionBig : kVersion; out[4] = player;
  out[5] = (uint8_t)(sequence >> 8); out[6] = (uint8_t)sequence; out[7] = flags;
  std::memcpy(out + kHeader, opus, size);
  return kHeader + size;
}
inline bool decode(const uint8_t* data, size_t size, Frame& frame) {
  if (!data || size <= kHeader || size > kHeader + kMaxOpus) return false;
  if (data[0] != 'M' || data[1] != 'U' || data[2] != 'V' || (data[3] != kVersion && data[3] != kVersionBig)) return false;
  const bool big = data[3] == kVersionBig;
  if (!big && size > kHeader + kMaxOpusV1) return false;
  if (data[4] > 3 || (data[7] & ~(big ? (kFlagEnd | kFlagHello) : kFlagEnd))) return false;
  frame.version = data[3];
  frame.player = data[4];
  frame.sequence = (uint16_t)((data[5] << 8) | data[6]);
  frame.flags = data[7];
  frame.opus = data + kHeader;
  frame.size = size - kHeader;
  return true;
}
}  // namespace host::voice::wire
