#include "log.h"

#include <Arduino.h>
#include <esp_timer.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

#include "log_buffer.h"

namespace casambi {
namespace {

LogBuffer lines;
ErrorBuffer faults;
uint32_t g_errors = 0;
std::mutex g_lock;

void emit(bool fault, const char *tag, const char *fmt, va_list ap) {
  char body[LOG_LINE_LEN];
  vsnprintf(body, sizeof body, fmt, ap);
  char text[LOG_LINE_LEN + 16];
  snprintf(text, sizeof text, "%-7s %s", tag, body);
  const int64_t ms = esp_timer_get_time() / 1000;
  const uint32_t s = static_cast<uint32_t>(ms / 1000);
  std::lock_guard<std::mutex> hold(g_lock);
  Serial.printf("[%6lld.%03lld] %s\n", (long long)(ms / 1000), (long long)(ms % 1000), text);
  lines.push(s, text);
  if (fault) {
    faults.push(s, text);
    g_errors++;
  }
}

}  // namespace

void logline(const char *tag, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  emit(false, tag, fmt, ap);
  va_end(ap);
}

void logerror(const char *tag, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  emit(true, tag, fmt, ap);
  va_end(ap);
}

uint8_t log_count(bool errors) {
  std::lock_guard<std::mutex> hold(g_lock);
  return errors ? faults.count() : lines.count();
}

bool log_render(bool errors, uint8_t index, char *out, size_t len) {
  std::lock_guard<std::mutex> hold(g_lock);
  if (index >= (errors ? faults.count() : lines.count())) return false;
  if (errors) {
    faults.render(index, out, len);
  } else {
    lines.render(index, out, len);
  }
  return true;
}

uint32_t errors_logged() {
  std::lock_guard<std::mutex> hold(g_lock);
  return g_errors;
}

}  // namespace casambi
