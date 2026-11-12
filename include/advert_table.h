#pragma once
// What the scans heard, for the page's "Heard on the radio" and the choice of what to dial: one
// slot per advertiser address.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace casambi {

// A row heard this recently is current; older, its signal starts over.
constexpr uint32_t kFreshMs = 30000;

struct AdvSlot {
  char text[18];  // the address as NimBLE prints it
  uint8_t addr[6];  // as NimBLE holds it, least significant byte first
  uint8_t addr_type;
  int8_t rssi;  // smoothed
  uint8_t samples;
  int16_t unit;
  uint8_t len;  // manufacturer data after the company id
  uint8_t protocol;
  bool network;  // at the network's own address
  bool connectable;
  bool used;
  uint32_t seen;  // millis()
  uint16_t scan_responses;  // answers to this board's scan requests in the last active survey
};

// The slot an advertiser's report goes in: its own, else a free one, cleared. A full table gives
// up the unit heard longest ago; the network's own row is never given up.
template <size_t N>
AdvSlot *slot_for(AdvSlot (&table)[N], const char *text, uint32_t now) {
  for (AdvSlot &s : table) {
    if (s.used && strcmp(s.text, text) == 0) return &s;
  }
  AdvSlot *pick = nullptr;
  for (AdvSlot &s : table) {
    if (!s.used) {
      pick = &s;
      break;
    }
    if (!s.network && (!pick || now - s.seen > now - pick->seen)) pick = &s;
  }
  if (pick) {
    *pick = AdvSlot{};
    snprintf(pick->text, sizeof pick->text, "%s", text);
    pick->used = true;
  }
  return pick;
}

// A quarter of each new report, rounded: one fade does not reorder the units.
inline void note_rssi(AdvSlot &s, int8_t sample, uint32_t now) {
  if (s.samples == 0 || now - s.seen > kFreshMs) {
    s.rssi = sample;
    s.samples = 1;
  } else {
    s.rssi = static_cast<int8_t>((3 * s.rssi + sample - 2) / 4);
    if (s.samples < 255) s.samples++;
  }
  s.seen = now;
}

}  // namespace casambi
