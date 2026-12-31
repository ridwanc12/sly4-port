// Short sleeps on the host. With MinGW, std::this_thread::sleep_for below a millisecond
// returns at once (Sleep(0)), which turns polling loops into busy loops and makes
// periodic clocks drift; these use a high-resolution waitable timer instead.
#pragma once

#include <chrono>
#include <cstdint>

namespace sly4 {

void host_sleep_us(uint64_t us);
// Sleeps until `deadline` (steady clock), to within the timer's resolution.
void host_sleep_until(std::chrono::steady_clock::time_point deadline);
// The tick after `last` of a periodic clock. A clock that is further behind than this, because the PC slept, goes on from `now` and does not catch up.
constexpr std::chrono::milliseconds kMaxCatchUp{250};
std::chrono::steady_clock::time_point next_tick(std::chrono::steady_clock::time_point last, std::chrono::nanoseconds period,
                                                std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

}  // namespace sly4
