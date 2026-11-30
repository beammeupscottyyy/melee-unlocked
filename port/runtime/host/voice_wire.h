// The voice message's bytes after its message id (NP_MSG_MU_VOICE). No I/O: shared with the tests.
//   'M' 'U' 'V', version 1, sender's in-game port (0..3), sequence (big endian, 2 bytes), flags,
//   then one 20 ms Opus frame (1..kMaxOpus bytes).
// flags bit 0: the last frame before the sender stopped talking. Any other bit: refused.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace host::voice::wire {
constexpr size_t kHeader = 8;
constexpr size_t kMaxOpus = 255;
constexpr uint8_t kFlagEnd = 1;
constexpr uint8_t kVersion = 1;

struct Frame {
  uint8_t player = 0, flags = 0;
  uint16_t sequence = 0;
  const uint8_t* opus = nullptr;
  size_t size = 0;
};
// out must hold kHeader + size bytes. Returns the length written, 0 when the frame cannot be sent.
inline size_t encode(uint8_t* out, size_t capacity, uint8_t player, uint16_t sequence, uint8_t flags,
                     const uint8_t* opus, size_t size) {
  if (!out || !opus || size == 0 || size > kMaxOpus || player > 3 || (flags & ~kFlagEnd) || capacity < kHeader + size) return 0;
  out[0] = 'M'; out[1] = 'U'; out[2] = 'V'; out[3] = kVersion; out[4] = player;
  out[5] = (uint8_t)(sequence >> 8); out[6] = (uint8_t)sequence; out[7] = flags;
  std::memcpy(out + kHeader, opus, size);
  return kHeader + size;
}
inline bool decode(const uint8_t* data, size_t size, Frame& frame) {
  if (!data || size <= kHeader || size > kHeader + kMaxOpus) return false;
  if (data[0] != 'M' || data[1] != 'U' || data[2] != 'V' || data[3] != kVersion) return false;
  if (data[4] > 3 || (data[7] & ~kFlagEnd)) return false;
  frame.player = data[4];
  frame.sequence = (uint16_t)((data[5] << 8) | data[6]);
  frame.flags = data[7];
  frame.opus = data + kHeader;
  frame.size = size - kHeader;
  return true;
}
}  // namespace host::voice::wire
