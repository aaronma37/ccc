#pragma once

#include "engine.hpp"

#include <string>
#include <vector>

namespace ccc {

// Executes a Layer 4 Lua topology script inside a stripped, read-only Lua 5.1
// sandbox (no os, io, package, debug, dofile, loadfile, require), extracts the
// declarative SystemSpec, and immediately closes the Lua VM.
bool load_lua_system(const std::string& lua_path,
                     const std::vector<std::string>& plugin_search_dirs,
                     SystemSpec& out_spec,
                     std::vector<std::string>& errors);

bool load_lua_system_from_string(const std::string& lua_source,
                                 const std::string& chunk_name,
                                 const std::vector<std::string>& plugin_search_dirs,
                                 SystemSpec& out_spec,
                                 std::vector<std::string>& errors);

} // namespace ccc
