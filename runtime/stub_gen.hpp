#pragma once

#include <string>

namespace ccc {

// Scans all .so plugins in plugin_dir, verifies them via ELF gatekeeper,
// invokes plugin_describe(), and writes LuaLS type stubs to out_lua_path.
bool generate_lua_stubs(const std::string& plugin_dir, const std::string& out_lua_path);

} // namespace ccc
