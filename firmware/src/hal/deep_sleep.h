#pragma once

#include <ctime>

namespace hal {

// Logs the source which restarted the ESP after a deep-sleep cycle.
void logDeepSleepWakeCause();

// Configures every available wake source and enters deep sleep. The optional
// alarm epoch is used as a timer wake source with a small boot-time margin.
// This call returns only when no safe wake source could be configured.
bool enterDeepSleep(std::time_t next_alarm_epoch);

} // namespace hal
