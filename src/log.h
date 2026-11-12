#pragma once
// One console line per event, also kept in a ring the page serves once USB is out of reach;
// faults in a second ring routine lines cannot evict. Safe from any task.

#include <cstddef>
#include <cstdint>

#include "log_buffer.h"

namespace casambi {

void logline(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void logerror(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

uint32_t errors_logged();

// For the API's JSON log: the oldest line held with a seq above since, copied out; false when none.
struct LogLine {
  uint32_t seq;
  uint32_t seconds;
  uint16_t repeats;
  char text[LOG_LINE_LEN];
};
bool log_after(bool errors, uint32_t since, LogLine &out);
uint32_t log_last_seq(bool errors);
uint32_t log_evicted_seq(bool errors);

}  // namespace casambi
