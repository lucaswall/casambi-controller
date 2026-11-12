#pragma once
// The network document in flash (include/network_doc.h has its shape). One file, replaced whole:
// written beside the old one and renamed over it, so a power cut mid-write leaves the previous
// network in place rather than none.

#include <ArduinoJson.h>

namespace casambi::store {

bool begin();  // mounts the filesystem, formatting it on first use
bool load(JsonDocument &doc);
bool save(const JsonDocument &doc);
bool present();

struct Usage {
  bool mounted;
  size_t total, used;   // the filesystem's bytes
  size_t network_bytes; // the stored document's, 0 when none
};
Usage usage();

}  // namespace casambi::store
