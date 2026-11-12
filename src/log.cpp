#include "log.h"

#include <Arduino.h>
#include <esp_timer.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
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

bool log_after(bool errors, uint32_t since, LogLine &out) {
  std::lock_guard<std::mutex> hold(g_lock);
  LogView v;
  if (!(errors ? faults.after(since, v) : lines.after(since, v))) return false;
  out.seq = v.seq;
  out.seconds = v.seconds;
  out.repeats = v.repeats;
  strncpy(out.text, v.message, sizeof out.text - 1);
  out.text[sizeof out.text - 1] = '\0';
  return true;
}

uint32_t log_last_seq(bool errors) {
  std::lock_guard<std::mutex> hold(g_lock);
  return errors ? faults.last_seq() : lines.last_seq();
}

uint32_t log_evicted_seq(bool errors) {
  std::lock_guard<std::mutex> hold(g_lock);
  return errors ? faults.evicted_seq() : lines.evicted_seq();
}

uint32_t errors_logged() {
  std::lock_guard<std::mutex> hold(g_lock);
  return g_errors;
}

}  // namespace casambi
