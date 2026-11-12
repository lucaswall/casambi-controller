#include "restart.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_random.h>
#include <esp_system.h>

#include <cstring>

namespace casambi::restart {
namespace {

constexpr uint32_t kMagic = 0x43617352;  // "CasR": RTC memory holds noise after a power-on
constexpr size_t kCauseLen = 64;

constexpr uint32_t kFetchFirst = 0x46657443;  // "FetC"

struct Kept {
  uint32_t magic;
  uint32_t boots;
  char cause[kCauseLen];
  uint32_t fetch_first;
};

RTC_NOINIT_ATTR Kept g_kept;
char g_cause[kCauseLen] = "";
uint32_t g_boot_id = 0;
bool g_fetch_first = false;

}  // namespace

void begin() {
  const esp_reset_reason_t why = esp_reset_reason();
  const bool kept = g_kept.magic == kMagic && why != ESP_RST_POWERON && why != ESP_RST_BROWNOUT;
  if (!kept) {
    g_kept.boots = 0;
    g_kept.cause[0] = '\0';
  }
  g_kept.boots++;
  // Only a software restart was ours; after a crash or a watchdog a stored reason is stale.
  if (kept && why == ESP_RST_SW) {
    g_kept.cause[kCauseLen - 1] = '\0';
    strncpy(g_cause, g_kept.cause, kCauseLen - 1);
    g_fetch_first = g_kept.fetch_first == kFetchFirst;
  }
  g_kept.cause[0] = '\0';
  g_kept.fetch_first = 0;
  g_kept.magic = kMagic;
  g_boot_id = (esp_random() ^ (g_kept.boots << 24)) & 0x7FFFFFFF;  // the API reads it as a positive number
  if (!g_boot_id) g_boot_id = 1;
}

const char *cause() { return g_cause; }

uint32_t boots() { return g_kept.boots; }

uint32_t boot_id() { return g_boot_id; }

void fetch_first_next_boot() { g_kept.fetch_first = kFetchFirst; }

bool fetch_first() { return g_fetch_first; }

void note(const char *why) {
  strncpy(g_kept.cause, why, kCauseLen - 1);
  g_kept.cause[kCauseLen - 1] = '\0';
}

void now(const char *why) {
  note(why);
  Serial.flush();
  delay(200);
  esp_restart();
}

}  // namespace casambi::restart
