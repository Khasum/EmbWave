#pragma once

#include <csignal>
#include <string_view>

namespace embwave::point {
// One authorized process per channel, with explicitly armed per-thread points.
// This endpoint never opens the process memory file or changes program code.
int serve(int pid, std::string_view ticks, std::string_view boot, volatile sig_atomic_t &stopping);
} // namespace embwave::point
