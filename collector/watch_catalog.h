#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace embwave::watch {

enum class Kind { Signed, Unsigned, Float, Bool };

struct Variable {
    std::string name, type;
    uint64_t address; // ELF virtual address, before applying the process load bias.
    Kind kind;
    unsigned size;
};

struct Catalog {
    std::vector<Variable> variables;
    std::string note;
};

// Borrow the open executable. Read embedded DWARF only. No external files,
// subprocesses, memory access, writes, or changes to the caller's file offset.
// Throws std::runtime_error when discovery is unavailable or the input is invalid.
Catalog discover(int exeFd);

} // namespace embwave::watch
