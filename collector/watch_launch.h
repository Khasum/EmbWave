#pragma once

#include <csignal>
#include <string_view>

namespace embwave::watch {

// A local opt-in launcher only. There is no program-start command on SSH.
using Serve = int (*)(int pid, std::string_view ticks, std::string_view boot, int channel);
int launch(char **command, Serve serve, volatile sig_atomic_t &stop, void (*signals)());
// Returns -1 if this process was not started by a local Watch parent.
int relay(int pid, std::string_view ticks, std::string_view boot, volatile sig_atomic_t &stop);
} // namespace embwave::watch
