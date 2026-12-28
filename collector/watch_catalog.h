#pragma once

#include <cstdint>
#include <stdexcept>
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

struct ElfIdentity {
    uint16_t machine = 0, type = 0;
    std::string buildId, debugLink;
    uint32_t debugCrc = 0;
    bool embedded = false;
};

struct NoStaticVariables : std::runtime_error { using std::runtime_error::runtime_error; };

// Read bounded metadata only. The build ID may exist without DWARF.
ElfIdentity identifyElf(int fd);

// Borrow the open executable. Read embedded DWARF only. No external files,
// subprocesses, memory access, writes, or changes to the caller's file offset.
// Throws std::runtime_error when discovery is unavailable or the input is invalid.
Catalog discover(int exeFd);

// symbolsFd must have been matched to exeFd. Only the executable's PT_LOAD
// entries may authorize a variable's storage, never the sidecar's entries.
Catalog discover(int exeFd, int symbolsFd);

} // namespace embwave::watch
