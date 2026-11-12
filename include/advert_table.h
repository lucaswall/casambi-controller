#pragma once
// What the scans heard, for the page's "Heard on the radio": one slot per advertiser address.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace casambi {

struct AdvSlot {
  char text[18];  // the address as NimBLE prints it
  int8_t rssi;
  int16_t unit;
  bool network;  // at the network's own address
  bool connectable;
  bool used;
  uint32_t seen;  // millis()
};

// The slot an advertiser's report goes in: its own, else a free one. A full table gives up the
// unit heard longest ago; the network's own row is never given up.
template <size_t N>
AdvSlot *slot_for(AdvSlot (&table)[N], const char *text, uint32_t now) {
  for (AdvSlot &s : table) {
    if (s.used && strcmp(s.text, text) == 0) return &s;
  }
  AdvSlot *oldest = nullptr;
  for (AdvSlot &s : table) {
    if (!s.used) return &s;
    if (!s.network && (!oldest || now - s.seen > now - oldest->seen)) oldest = &s;
  }
  return oldest;
}

}  // namespace casambi
