#pragma once
// Type 7: a stream of invocation frames, operations as the mesh carries them. Laid out as
// casambi-bt 0.4.0b5's parse_invocation_stream reads it (the official app's C1775b.Q). Nothing is
// decoded into events yet: the board logs the frames, for a capture of what a Casambi switch sends.

#include <cstddef>
#include <cstdint>

#include "casambi_protocol.h"
#include "timing.h"

namespace casambi {

constexpr size_t kFrameHeaderLen = 9;
// The app's names for the opcodes inputs send, eight of each (rankjie fork's network-events.md).
constexpr uint8_t kButtonEventOp = 29;
constexpr uint8_t kNotifyInputOp = 64;
// Target types the official app 3.21.1 requires of them: a button event goes to the switch's unit
// (6), an input event to 18.
constexpr uint8_t kButtonTarget = 6;
constexpr uint8_t kInputTarget = 18;

struct Frame {
  uint16_t flags;
  uint8_t opcode;
  uint16_t origin;  // the emitting unit in the high byte, its own counter in the low (rankjie fork)
  uint16_t target;  // unit << 8 | target type
  uint16_t age;
  int16_t handle;   // -1: absent
  const uint8_t *payload;
  uint8_t len;
  uint8_t lifetime;
};

// Frames until fewer than nine bytes remain. False when a frame's handle or payload runs past the
// end; the frames before it were emitted.
template <class Emit>
bool parse_invocations(const uint8_t *body, size_t n, Emit &&emit) {
  size_t pos = 0;
  while (n - pos >= kFrameHeaderLen) {
    const uint8_t *p = body + pos;
    Frame f{be16(p), p[2], be16(p + 3), be16(p + 5), be16(p + 7), -1, nullptr, 0, 0};
    pos += kFrameHeaderLen;
    if (f.flags & 0x0200) {
      if (pos >= n) return false;
      f.handle = body[pos++];
    }
    f.len = f.flags & 0x3F;
    if (pos + f.len > n) return false;
    f.payload = body + pos;
    pos += f.len;
    f.lifetime = (f.flags >> 11) & 15;
    emit(f);
  }
  return true;
}

// Sent by a client (this board, the app, another controller): no unit id in the origin.
inline bool is_client_frame(const Frame &f) { return f.origin >> 8 == 0; }

inline uint32_t fnv1a(const uint8_t *p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) {
    h ^= p[i];
    h *= 16777619u;
  }
  return h;
}

// The mesh floods a frame for its lifetime, and a release arrived twice 1.35 s apart, its age
// grown (fdebrus/casambi-ha PR #50): a copy matches on everything but the age.
class CopyFilter {
 public:
  // True when the frame was seen within max(5 s, twice its lifetime); remembered otherwise.
  bool copy(const Frame &f, uint32_t now) {
    const uint32_t hash = fnv1a(f.payload, f.len);
    Seen *slot = &seen_[0];  // a free one, else the oldest
    bool free = false;
    for (Seen &s : seen_) {
      const bool live = s.used && !elapsed(now, s.at, s.window);
      if (live && s.origin == f.origin && s.target == f.target && s.opcode == f.opcode && s.len == f.len &&
          s.hash == hash) {
        return true;
      }
      if (free) continue;
      if (!live) {
        slot = &s;
        free = true;
      } else if (now - s.at > now - slot->at) {
        slot = &s;
      }
    }
    const uint32_t life = 2000u * f.lifetime;
    *slot = {true, f.origin, f.target, f.opcode, f.len, hash, now, life > 5000 ? life : 5000};
    return false;
  }

 private:
  struct Seen {
    bool used;
    uint16_t origin, target;
    uint8_t opcode, len;
    uint32_t hash, at, window;
  };
  Seen seen_[16] = {};
};

}  // namespace casambi
