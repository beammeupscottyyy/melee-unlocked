// One talker's packets, put back in order and played out a few frames behind arrival. No I/O and no
// clock: the caller pulls one 20 ms frame at a time. Shared with the tests.
//
// Playback starts once kStart frames wait (60 ms), so ordinary network jitter never runs it dry. A lost
// frame is rebuilt from the copy the next packet carries (Opus in-band FEC) or concealed. A buffer that
// ran dry stretches (conceals without skipping) so the depth comes back; one that fell far behind real
// time skips ahead.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "voice_wire.h"
#include <cstdint>
#include <cstring>

namespace host::voice {
class Jitter {
 public:
  static constexpr int kSlots = 32;        // power of two
  static constexpr int kStart = 3;         // frames queued before playback starts
  static constexpr int kMaxQueued = 12;    // more than this behind real time: skip ahead
  static constexpr int kConcealMax = 3;    // dry frames concealed before the talker counts as stopped
  static constexpr int kStartWait = 8;     // idle pulls a short burst waits before it plays anyway
  enum class Pull { Idle, Frame, Fec, Conceal };
  struct Out {
    bool restart = false;                  // first frame of a new burst: reset the decoder
    uint8_t flags = 0;
    size_t size = 0;
    uint8_t data[wire::kMaxOpus];
  };

  void reset() {
    for (auto& s : slots_) s.used = false;
    queued_ = 0; playing_ = false; conceal_ = 0; waited_ = 0;
  }
  bool playing() const { return playing_; }
  int queued() const { return queued_; }

  void push(uint16_t sequence, uint8_t flags, const uint8_t* data, size_t size) {
    if (!data || size == 0 || size > wire::kMaxOpus) return;
    if (playing_ || queued_ > 0) {
      const int16_t distance = (int16_t)(sequence - (playing_ ? next_ : newest_));
      if (distance >= kSlots / 2 || distance < -kSlots / 2) reset();   // another burst entirely
      else if (playing_ && distance < 0) return;                       // its turn already passed
    }
    Slot& s = slots_[sequence & (kSlots - 1)];
    if (!s.used) ++queued_;
    s.used = true; s.sequence = sequence; s.flags = flags; s.size = (uint16_t)size;
    std::memcpy(s.data, data, size);
    if (queued_ == 1 || (int16_t)(sequence - newest_) > 0) newest_ = sequence;
  }

  Pull pull(Out& out) {
    out.restart = false; out.flags = 0; out.size = 0;
    if (!playing_) {
      if (queued_ == 0) { waited_ = 0; return Pull::Idle; }
      bool end_waits = false;
      for (const auto& s : slots_) if (s.used && (s.flags & wire::kFlagEnd)) end_waits = true;
      if (queued_ < kStart && !end_waits && ++waited_ < kStartWait) return Pull::Idle;
      bool first = true;
      for (const auto& s : slots_)
        if (s.used && (first || (int16_t)(s.sequence - next_) < 0)) { next_ = s.sequence; first = false; }
      playing_ = true; conceal_ = 0; waited_ = 0;
      out.restart = true;
    }
    if (queued_ > kMaxQueued) {
      for (int i = 0; i < kSlots && queued_ > kStart; ++i) { release(next_); ++next_; }
      if (queued_ > kStart) { reset(); return Pull::Idle; }   // slots out of the window: start over
    }
    Slot& s = slots_[next_ & (kSlots - 1)];
    if (s.used && s.sequence != next_ && (int16_t)(s.sequence - next_) < 0) { s.used = false; --queued_; }   // stale
    if (s.used && s.sequence == next_) {
      out.flags = s.flags; out.size = s.size;
      std::memcpy(out.data, s.data, s.size);
      s.used = false; --queued_; ++next_; conceal_ = 0;
      if (out.flags & wire::kFlagEnd) playing_ = false;
      return Pull::Frame;
    }
    if (queued_ > 0) {
      ++next_;                                           // lost on the way: later frames are here
      const Slot& following = slots_[next_ & (kSlots - 1)];
      if (following.used && following.sequence == next_) {
        out.size = following.size;
        std::memcpy(out.data, following.data, following.size);
        return Pull::Fec;                                // its low-rate copy of the lost frame; it stays queued
      }
      return Pull::Conceal;
    }
    if (++conceal_ <= kConcealMax) return Pull::Conceal; // ran dry: stretch, do not skip
    playing_ = false;
    return Pull::Idle;
  }

 private:
  struct Slot { bool used = false; uint16_t sequence = 0; uint8_t flags = 0; uint16_t size = 0; uint8_t data[wire::kMaxOpus]; };
  void release(uint16_t sequence) {
    Slot& s = slots_[sequence & (kSlots - 1)];
    if (s.used && s.sequence == sequence) { s.used = false; --queued_; }
  }
  Slot slots_[kSlots];
  int queued_ = 0, conceal_ = 0, waited_ = 0;
  bool playing_ = false;
  uint16_t next_ = 0, newest_ = 0;
};
}  // namespace host::voice
