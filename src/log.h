#pragma once
// One console line per event, also kept in a ring the page serves once USB is out of reach;
// faults in a second ring routine lines cannot evict. Safe from any task.

#include <cstddef>
#include <cstdint>

namespace casambi {

void logline(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void logerror(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

uint8_t log_count(bool errors);
// Line `index` (0 is the oldest held) rendered into out; false past the end.
bool log_render(bool errors, uint8_t index, char *out, size_t len);
uint32_t errors_logged();

}  // namespace casambi
