#pragma once

#include "watch_catalog.h"

#include <string_view>

namespace embwave::watch {

struct SymbolCatalog {
    Catalog catalog;
    // Comma-prefixed, escaped JSON fields to append to a Watch catalog.
    std::string metadata;
};

// exeFd is the already-opened executable of the authorized process.
SymbolCatalog discoverSymbols(int exeFd);

// Returns one JSON object. The caller supplies transport framing.
std::string inspectTarget(int pid, std::string_view ticks, std::string_view boot);

} // namespace embwave::watch
