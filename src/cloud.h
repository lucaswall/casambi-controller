#pragma once
// The Casambi cloud: the only source of a network's keys, units and fixture types. Blocks for a
// few seconds of HTTPS, so it runs on the main loop, never the mesh task.

#include <ArduinoJson.h>

#include <cstddef>
#include <cstdint>

namespace casambi::cloud {

enum class Result : uint8_t { Updated, Unchanged, Failed };

// revision and held_id: the network already held, 0 and "" for none. On Updated, doc holds the
// network document (include/network_doc.h) ready to store.
Result fetch(const char *address, const char *password, uint32_t revision, const char *held_id, JsonDocument &doc,
             char *why, size_t why_len);

}  // namespace casambi::cloud
