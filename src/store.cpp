#include "store.h"

#include <LittleFS.h>

#include "log.h"

namespace casambi::store {
namespace {

constexpr const char *kPath = "/network.json";
constexpr const char *kTemp = "/network.tmp";
bool g_mounted = false;

}  // namespace

bool begin() {
  g_mounted = LittleFS.begin(true);
  if (!g_mounted) logerror("store", "filesystem would not mount or format");
  return g_mounted;
}

bool present() { return g_mounted && LittleFS.exists(kPath); }

Usage usage() {
  Usage u{g_mounted, 0, 0, 0};
  if (!g_mounted) return u;
  u.total = LittleFS.totalBytes();
  u.used = LittleFS.usedBytes();
  if (LittleFS.exists(kPath)) {
    File f = LittleFS.open(kPath, "r");
    if (f) u.network_bytes = f.size();
  }
  return u;
}

bool load(JsonDocument &doc) {
  if (!present()) return false;
  File f = LittleFS.open(kPath, "r");
  if (!f) return false;
  const DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) {
    logerror("store", "stored network unreadable: %s", err.c_str());
    return false;
  }
  return true;
}

bool save(const JsonDocument &doc) {
  if (!g_mounted) return false;
  File f = LittleFS.open(kTemp, "w");
  if (!f) {
    logerror("store", "cannot open %s for writing", kTemp);
    return false;
  }
  const size_t want = measureJson(doc);
  const size_t wrote = serializeJson(doc, f);
  f.close();
  if (wrote != want) {
    logerror("store", "short write: %u of %u bytes", (unsigned)wrote, (unsigned)want);
    LittleFS.remove(kTemp);
    return false;
  }
  if (!LittleFS.rename(kTemp, kPath)) {
    logerror("store", "rename over %s failed", kPath);
    return false;
  }
  logline("store", "network saved, %u bytes", (unsigned)wrote);
  return true;
}

}  // namespace casambi::store
