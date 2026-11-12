#include "restart.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>

#include <cstring>

namespace casambi::restart {
namespace {

constexpr uint32_t kMagic = 0x43617352;  // "CasR": RTC memory holds noise after a power-on
constexpr size_t kCauseLen = 64;

struct Kept {
  uint32_t magic;
  uint32_t boots;
  char cause[kCauseLen];
};

RTC_NOINIT_ATTR Kept g_kept;
char g_cause[kCauseLen] = "";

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
  }
  g_kept.cause[0] = '\0';
  g_kept.magic = kMagic;
}

const char *cause() { return g_cause; }

uint32_t boots() { return g_kept.boots; }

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
