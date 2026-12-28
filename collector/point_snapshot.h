#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace embwave::point {
// A location validated for a single instruction. reg is a Linux Perf GPR
// number. Only an address within this hit's SP-relative stack copy is usable.
struct Field {
    std::string name,type,location,reason;
    unsigned bytes=0;
    char kind='i';
    int reg=-1;
    bool stack=false;
    int64_t offset=0;
};

struct Catalogue {
    std::vector<Field> fields;
    std::string note;
};

Catalogue inspect(int exeFd,uint64_t fileOffset);
} // namespace embwave::point
