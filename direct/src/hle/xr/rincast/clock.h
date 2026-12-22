#pragma once
// The clock of the bridge's *_ns fields, which is this runtime's XrTime:
// CLOCK_UPTIME_RAW on macOS, CLOCK_MONOTONIC on Linux and the performance
// counter on Windows (where both ends of the bridge are tests of AXRB's).

#include <cstdint>

namespace axrb::hle::rincast {

int64_t now_ns();
// Sleeps until the clock shows `time`, without spinning.
void sleep_until_ns(int64_t time);

}  // namespace axrb::hle::rincast
