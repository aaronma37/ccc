#include "lua_wiring.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

namespace ccc {

namespace {

struct LuaParseCtx {
    SystemSpec* spec = nullptr;
    std::vector<std::string> plugin_dirs;
    int async_bridge_seq = 0;

    std::string resolve_plugin_path(const std::string& raw_path) const {
        std::filesystem::path p(raw_path);
        if (p.is_absolute() || plugin_dirs.empty()) return p.string();
        for (const auto& dir : plugin_dirs) {
            std::filesystem::path cand = std::filesystem::path(dir) / p;
            if (std::filesystem::exists(cand)) return cand.string();
        }
        // Fallback to first search dir so gatekeeper error shows a concrete expected path
        return (std::filesystem::path(plugin_dirs.front()) / p).string();
    }
};

uint32_t parse_cap_name(const std::string& name) {
    if (name == "CAP_VULKAN_COMPUTE") return CCC_CAP_VULKAN_COMPUTE;
    if (name == "CAP_RT_THREAD") return CCC_CAP_RT_THREAD;
    if (name == "CAP_NETWORK") return CCC_CAP_NETWORK;
    if (name == "CAP_FILESYSTEM") return CCC_CAP_FILESYSTEM;
    if (name == "CAP_DEVICE_IO") return CCC_CAP_DEVICE_IO;
    if (name == "CAP_WIRE_TAP") return CCC_CAP_WIRE_TAP;
    if (name == "CAP_LARGE_BINARY") return CCC_CAP_LARGE_BINARY;
    return 0;
}

bool parse_endpoint_str(const std::string& ref, std::string& out_node, std::string& out_port) {
    auto dot = ref.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= ref.size()) return false;
    out_node = ref.substr(0, dot);
    out_port = ref.substr(dot + 1);
    return true;
}

bool parse_endpoint_at(lua_State* L, int idx, std::string& out_node, std::string& out_port, std::string& err) {
    int abs_idx = (idx < 0) ? (lua_gettop(L) + idx + 1) : idx;
    if (lua_isstring(L, abs_idx)) {
        std::string s = lua_tostring(L, abs_idx);
        if (!parse_endpoint_str(s, out_node, out_port)) {
            err = "Invalid endpoint '" + s + "' (expected '<plugin_id>.<port_name>')";
            return false;
        }
        return true;
    }
    if (lua_istable(L, abs_idx)) {
        lua_rawgeti(L, abs_idx, 1);
        lua_rawgeti(L, abs_idx, 2);
        if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
            out_node = lua_tostring(L, -2);
            out_port = lua_tostring(L, -1);
            lua_pop(L, 2);
            return true;
        }
        lua_pop(L, 2);
        lua_getfield(L, abs_idx, "plugin");
        if (!lua_isstring(L, -1)) {
            lua_pop(L, 1);
            lua_getfield(L, abs_idx, "node");
        }
        lua_getfield(L, abs_idx, "port");
        if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
            out_node = lua_tostring(L, -2);
            out_port = lua_tostring(L, -1);
            lua_pop(L, 2);
            return true;
        }
        lua_pop(L, 2);
    }
    err = "Endpoint must be '<plugin_id>.<port_name>' or { '<plugin_id>', '<port_name>' }";
    return false;
}

// Helper: collect sorted string keys of a Lua map table at `idx`
std::vector<std::string> sorted_map_keys(lua_State* L, int idx) {
    int abs_idx = (idx < 0) ? (lua_gettop(L) + idx + 1) : idx;
    std::vector<std::string> keys;
    lua_pushnil(L);
    while (lua_next(L, abs_idx) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
            keys.emplace_back(lua_tostring(L, -2));
        }
        lua_pop(L, 1);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

bool parse_thread_entry(lua_State* L, int tbl_idx, const std::string& fallback_name,
                        ThreadSpec& ts, std::string& err) {
    int abs_idx = (tbl_idx < 0) ? (lua_gettop(L) + tbl_idx + 1) : tbl_idx;
    if (!lua_istable(L, abs_idx)) {
        err = "Each entry in 'threads' must be a table";
        return false;
    }

    lua_getfield(L, abs_idx, "id");
    if (!lua_isstring(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, abs_idx, "name");
    }
    if (lua_isstring(L, -1)) {
        ts.name = lua_tostring(L, -1);
    } else if (!fallback_name.empty()) {
        ts.name = fallback_name;
    } else {
        lua_pop(L, 1);
        err = "Thread entry must specify 'id' (or 'name')";
        return false;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "priority");
    if (lua_isnumber(L, -1)) ts.priority = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "cpu");
    if (lua_isnumber(L, -1)) ts.cpu = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "hz");
    if (lua_isnumber(L, -1)) ts.hz = lua_tonumber(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "allow_heap");
    if (lua_isboolean(L, -1)) ts.allow_heap = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "deterministic");
    if (lua_isboolean(L, -1)) ts.deterministic = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);

    return true;
}

bool parse_plugin_entry(lua_State* L, int tbl_idx, const std::string& fallback_id,
                        const LuaParseCtx& ctx, NodeSpec& ns, std::string& err) {
    int abs_idx = (tbl_idx < 0) ? (lua_gettop(L) + tbl_idx + 1) : tbl_idx;
    if (!lua_istable(L, abs_idx)) {
        err = "Each entry in 'plugins' must be a table";
        return false;
    }

    lua_getfield(L, abs_idx, "id");
    if (lua_isstring(L, -1)) {
        ns.id = lua_tostring(L, -1);
    } else if (!fallback_id.empty()) {
        ns.id = fallback_id;
    } else {
        lua_pop(L, 1);
        err = "Plugin entry must specify 'id'";
        return false;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "plugin");
    if (!lua_isstring(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, abs_idx, "so");
    }
    if (!lua_isstring(L, -1)) {
        lua_pop(L, 1);
        err = "Plugin '" + ns.id + "' must specify 'plugin = \"<name>.so\"'";
        return false;
    }
    ns.plugin_path = ctx.resolve_plugin_path(lua_tostring(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "thread");
    if (lua_isstring(L, -1)) {
        ns.thread_name = lua_tostring(L, -1);
    } else {
        lua_pop(L, 1);
        err = "Plugin '" + ns.id + "' must specify 'thread = \"<thread_id>\"'";
        return false;
    }
    lua_pop(L, 1);

    // caps = { "CAP_NETWORK", ... }
    lua_getfield(L, abs_idx, "caps");
    if (lua_istable(L, -1)) {
        size_t n = lua_objlen(L, -1);
        for (size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, static_cast<int>(i));
            if (lua_isstring(L, -1)) {
                std::string cap_str = lua_tostring(L, -1);
                uint32_t flag = parse_cap_name(cap_str);
                if (flag == 0) {
                    lua_pop(L, 2);
                    err = "Unknown capability '" + cap_str + "' on plugin '" + ns.id + "'";
                    return false;
                }
                ns.granted_caps |= flag;
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    // budget = { max_host_mb = 32 }
    lua_getfield(L, abs_idx, "budget");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "max_host_mb");
        if (lua_isnumber(L, -1)) {
            ns.max_host_mb = static_cast<size_t>(lua_tointeger(L, -1));
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    // deadline = { max_tick_ms = 10 }
    lua_getfield(L, abs_idx, "deadline");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "max_tick_ms");
        if (lua_isnumber(L, -1)) {
            ns.max_tick_ms = lua_tonumber(L, -1);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    // shadow = true (Live Shadow Mode / Ghost Node)
    lua_getfield(L, abs_idx, "shadow");
    if (lua_isboolean(L, -1)) {
        ns.shadow = (lua_toboolean(L, -1) != 0);
    }
    lua_pop(L, 1);

    // config = { key = val, ... }
    lua_getfield(L, abs_idx, "config");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING) {
                std::string k = lua_tostring(L, -2);
                int t = lua_type(L, -1);
                if (t == LUA_TBOOLEAN) {
                    ns.config[k] = (lua_toboolean(L, -1) != 0);
                } else if (t == LUA_TNUMBER) {
                    double d = lua_tonumber(L, -1);
                    if (std::floor(d) == d) ns.config[k] = static_cast<int64_t>(d);
                    else ns.config[k] = d;
                } else if (t == LUA_TSTRING) {
                    ns.config[k] = std::string(lua_tostring(L, -1));
                }
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    return true;
}

bool parse_wire_entry(lua_State* L, int tbl_idx, LuaParseCtx& ctx, std::string& err) {
    int abs_idx = (tbl_idx < 0) ? (lua_gettop(L) + tbl_idx + 1) : tbl_idx;
    if (!lua_istable(L, abs_idx)) {
        err = "Each entry in 'wires' must be a table";
        return false;
    }

    std::string src_node, src_port, dst_node, dst_port;

    // Source endpoint: [1] or `from` or `src`
    lua_rawgeti(L, abs_idx, 1);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, abs_idx, "from");
    }
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, abs_idx, "src");
    }
    if (!parse_endpoint_at(L, -1, src_node, src_port, err)) {
        lua_pop(L, 1);
        return false;
    }
    lua_pop(L, 1);

    // Destination endpoint: [2] or `to` or `dst`
    lua_rawgeti(L, abs_idx, 2);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, abs_idx, "to");
    }
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, abs_idx, "dst");
    }
    if (!parse_endpoint_at(L, -1, dst_node, dst_port, err)) {
        lua_pop(L, 1);
        return false;
    }
    lua_pop(L, 1);

    // Check if this is an async bridge wire (`bridge = "..."` or `async = true`)
    std::string bridge;
    lua_getfield(L, abs_idx, "bridge");
    if (lua_isstring(L, -1)) bridge = lua_tostring(L, -1);
    lua_pop(L, 1);

    bool is_async = !bridge.empty();
    lua_getfield(L, abs_idx, "async");
    if (lua_isboolean(L, -1) && lua_toboolean(L, -1) != 0) is_async = true;
    lua_pop(L, 1);

    if (is_async) {
        if (bridge.empty()) {
            err = "Async wire requires bridge = '<contract_bridge_name>'";
            return false;
        }

        std::string mode = "push";
        lua_getfield(L, abs_idx, "mode");
        if (lua_isstring(L, -1)) mode = lua_tostring(L, -1);
        lua_pop(L, 1);
        if (mode != "push" && mode != "pull") {
            err = "Async wire unknown mode '" + mode + "' (expected 'push' or 'pull')";
            return false;
        }

        size_t queue_depth = 16;
        lua_getfield(L, abs_idx, "queue_depth");
        if (lua_isnumber(L, -1)) queue_depth = static_cast<size_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);

        OverflowPolicy overflow = (mode == "pull") ? OverflowPolicy::OverwriteOldest : OverflowPolicy::DropNewest;
        lua_getfield(L, abs_idx, "overflow");
        if (lua_isstring(L, -1)) {
            std::string pol = lua_tostring(L, -1);
            if (pol == "drop_newest") overflow = OverflowPolicy::DropNewest;
            else if (pol == "overwrite_oldest") overflow = OverflowPolicy::OverwriteOldest;
            else {
                lua_pop(L, 1);
                err = "Async wire unknown overflow policy '" + pol + "'";
                return false;
            }
        }
        lua_pop(L, 1);

        std::string prov_thread;
        std::string cons_thread;
        for (const auto& n : ctx.spec->nodes) {
            if (n.id == src_node) prov_thread = n.thread_name;
            if (n.id == dst_node) cons_thread = n.thread_name;
        }
        if (prov_thread.empty()) {
            err = "Async wire: unknown provider plugin '" + src_node + "'";
            return false;
        }
        if (cons_thread.empty()) {
            err = "Async wire: unknown consumer plugin '" + dst_node + "'";
            return false;
        }

        int seq = ++ctx.async_bridge_seq;
        std::string tx_id = "__async_" + bridge + "_tx_" + std::to_string(seq);
        std::string rx_id = "__async_" + bridge + "_rx_" + std::to_string(seq);

        NodeSpec tx_node;
        tx_node.id = tx_id;
        tx_node.plugin_path = ctx.resolve_plugin_path(bridge + "_tx.so");

        NodeSpec rx_node;
        rx_node.id = rx_id;
        rx_node.plugin_path = ctx.resolve_plugin_path(bridge + "_rx.so");

        // Optional budget = { max_host_mb = N } override for async bridge nodes
        lua_getfield(L, abs_idx, "budget");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "max_host_mb");
            if (lua_isnumber(L, -1)) {
                size_t mb = static_cast<size_t>(lua_tointeger(L, -1));
                tx_node.max_host_mb = mb;
                rx_node.max_host_mb = mb;
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);

        if (mode == "push") {
            tx_node.thread_name = cons_thread;
            rx_node.thread_name = prov_thread;
            ctx.spec->nodes.push_back(std::move(tx_node));
            ctx.spec->nodes.push_back(std::move(rx_node));

            WireSpec w1;
            w1.src_node = tx_id; w1.src_port = "sink_in";
            w1.dst_node = dst_node; w1.dst_port = dst_port;

            WireSpec w2;
            w2.src_node = tx_id; w2.src_port = "wire_out";
            w2.dst_node = rx_id; w2.dst_port = "wire_in";
            w2.queue_depth = queue_depth;
            w2.overflow_policy = overflow;

            WireSpec w3;
            w3.src_node = src_node; w3.src_port = src_port;
            w3.dst_node = rx_id; w3.dst_port = "sink_out";

            ctx.spec->wires.push_back(std::move(w1));
            ctx.spec->wires.push_back(std::move(w2));
            ctx.spec->wires.push_back(std::move(w3));
        } else {
            tx_node.thread_name = prov_thread;
            rx_node.thread_name = cons_thread;
            ctx.spec->nodes.push_back(std::move(tx_node));
            ctx.spec->nodes.push_back(std::move(rx_node));

            WireSpec w1;
            w1.src_node = src_node; w1.src_port = src_port;
            w1.dst_node = tx_id; w1.dst_port = "source_in";

            WireSpec w2;
            w2.src_node = tx_id; w2.src_port = "wire_out";
            w2.dst_node = rx_id; w2.dst_port = "wire_in";
            w2.queue_depth = queue_depth;
            w2.overflow_policy = overflow;

            WireSpec w3;
            w3.src_node = rx_id; w3.src_port = "source_out";
            w3.dst_node = dst_node; w3.dst_port = dst_port;

            ctx.spec->wires.push_back(std::move(w1));
            ctx.spec->wires.push_back(std::move(w2));
            ctx.spec->wires.push_back(std::move(w3));
        }
        return true;
    }

    WireSpec ws;
    ws.src_node = src_node;
    ws.src_port = src_port;
    ws.dst_node = dst_node;
    ws.dst_port = dst_port;

    lua_getfield(L, abs_idx, "queue_depth");
    if (lua_isnumber(L, -1)) ws.queue_depth = static_cast<size_t>(lua_tointeger(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "overflow");
    if (lua_isstring(L, -1)) {
        std::string pol = lua_tostring(L, -1);
        if (pol == "drop_newest") {
            ws.overflow_policy = OverflowPolicy::DropNewest;
        } else if (pol == "overwrite_oldest") {
            ws.overflow_policy = OverflowPolicy::OverwriteOldest;
        } else {
            lua_pop(L, 1);
            err = "Unknown wire overflow policy '" + pol + "' (expected 'drop_newest' or 'overwrite_oldest')";
            return false;
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "allow_same_thread");
    if (lua_isboolean(L, -1)) ws.allow_same_thread = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "fallback");
    if (!lua_isnil(L, -1)) {
        if (!parse_endpoint_at(L, -1, ws.fallback_node, ws.fallback_port, err)) {
            lua_pop(L, 1);
            return false;
        }
    }
    lua_pop(L, 1);

    ctx.spec->wires.push_back(std::move(ws));
    return true;
}

bool parse_root_table(lua_State* L, int root_idx, LuaParseCtx& ctx, std::vector<std::string>& errors) {
    int abs_root = (root_idx < 0) ? (lua_gettop(L) + root_idx + 1) : root_idx;
    if (!lua_istable(L, abs_root)) {
        errors.push_back("Layer 4 Lua topology script must return a table: return { threads = ..., plugins = ..., wires = ... }");
        return false;
    }

    // 1. threads (array or map)
    lua_getfield(L, abs_root, "threads");
    if (lua_istable(L, -1)) {
        size_t arr_len = lua_objlen(L, -1);
        if (arr_len > 0) {
            for (size_t i = 1; i <= arr_len; ++i) {
                lua_rawgeti(L, -1, static_cast<int>(i));
                ThreadSpec ts;
                std::string err;
                if (!parse_thread_entry(L, -1, "", ts, err)) {
                    errors.push_back(err);
                    lua_pop(L, 2);
                    return false;
                }
                ctx.spec->threads.push_back(std::move(ts));
                lua_pop(L, 1);
            }
        } else {
            for (const auto& key : sorted_map_keys(L, -1)) {
                lua_getfield(L, -1, key.c_str());
                ThreadSpec ts;
                std::string err;
                if (!parse_thread_entry(L, -1, key, ts, err)) {
                    errors.push_back(err);
                    lua_pop(L, 2);
                    return false;
                }
                ctx.spec->threads.push_back(std::move(ts));
                lua_pop(L, 1);
            }
        }
    }
    lua_pop(L, 1);

    // 2. plugins (or alias `nodes`) — array (preserves exact order) or map (sorted by key)
    lua_getfield(L, abs_root, "plugins");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_getfield(L, abs_root, "nodes");
    }
    if (lua_istable(L, -1)) {
        size_t arr_len = lua_objlen(L, -1);
        if (arr_len > 0) {
            for (size_t i = 1; i <= arr_len; ++i) {
                lua_rawgeti(L, -1, static_cast<int>(i));
                NodeSpec ns;
                std::string err;
                if (!parse_plugin_entry(L, -1, "", ctx, ns, err)) {
                    errors.push_back(err);
                    lua_pop(L, 2);
                    return false;
                }
                ctx.spec->nodes.push_back(std::move(ns));
                lua_pop(L, 1);
            }
        } else {
            for (const auto& key : sorted_map_keys(L, -1)) {
                lua_getfield(L, -1, key.c_str());
                NodeSpec ns;
                std::string err;
                if (!parse_plugin_entry(L, -1, key, ctx, ns, err)) {
                    errors.push_back(err);
                    lua_pop(L, 2);
                    return false;
                }
                ctx.spec->nodes.push_back(std::move(ns));
                lua_pop(L, 1);
            }
        }
    }
    lua_pop(L, 1);

    // 3. wires (array)
    lua_getfield(L, abs_root, "wires");
    if (lua_istable(L, -1)) {
        size_t n = lua_objlen(L, -1);
        for (size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, static_cast<int>(i));
            std::string err;
            if (!parse_wire_entry(L, -1, ctx, err)) {
                errors.push_back(err);
                lua_pop(L, 2);
                return false;
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    // 4. deprecate (array of { contract, version } or map { contract = version })
    lua_getfield(L, abs_root, "deprecate");
    if (lua_istable(L, -1)) {
        size_t arr_len = lua_objlen(L, -1);
        if (arr_len > 0) {
            for (size_t i = 1; i <= arr_len; ++i) {
                lua_rawgeti(L, -1, static_cast<int>(i));
                if (lua_istable(L, -1)) {
                    lua_rawgeti(L, -1, 1);
                    lua_rawgeti(L, -2, 2);
                    if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
                        VersionPolicySpec vp;
                        vp.contract_name = lua_tostring(L, -2);
                        vp.version = lua_tostring(L, -1);
                        vp.is_min_version = false;
                        ctx.spec->version_policies.push_back(std::move(vp));
                    }
                    lua_pop(L, 2);
                }
                lua_pop(L, 1);
            }
        } else {
            for (const auto& key : sorted_map_keys(L, -1)) {
                lua_getfield(L, -1, key.c_str());
                if (lua_isstring(L, -1)) {
                    VersionPolicySpec vp;
                    vp.contract_name = key;
                    vp.version = lua_tostring(L, -1);
                    vp.is_min_version = false;
                    ctx.spec->version_policies.push_back(std::move(vp));
                }
                lua_pop(L, 1);
            }
        }
    }
    lua_pop(L, 1);

    // 5. min_version (array of { contract, version } or map { contract = version })
    lua_getfield(L, abs_root, "min_version");
    if (lua_istable(L, -1)) {
        size_t arr_len = lua_objlen(L, -1);
        if (arr_len > 0) {
            for (size_t i = 1; i <= arr_len; ++i) {
                lua_rawgeti(L, -1, static_cast<int>(i));
                if (lua_istable(L, -1)) {
                    lua_rawgeti(L, -1, 1);
                    lua_rawgeti(L, -2, 2);
                    if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
                        VersionPolicySpec vp;
                        vp.contract_name = lua_tostring(L, -2);
                        vp.version = lua_tostring(L, -1);
                        vp.is_min_version = true;
                        ctx.spec->version_policies.push_back(std::move(vp));
                    }
                    lua_pop(L, 2);
                }
                lua_pop(L, 1);
            }
        } else {
            for (const auto& key : sorted_map_keys(L, -1)) {
                lua_getfield(L, -1, key.c_str());
                if (lua_isstring(L, -1)) {
                    VersionPolicySpec vp;
                    vp.contract_name = key;
                    vp.version = lua_tostring(L, -1);
                    vp.is_min_version = true;
                    ctx.spec->version_policies.push_back(std::move(vp));
                }
                lua_pop(L, 1);
            }
        }
    }
    lua_pop(L, 1);

    // 6. fault_inject (array of { "plugin.port", drop_every = N, freeze_after = M })
    lua_getfield(L, abs_root, "fault_inject");
    if (lua_istable(L, -1)) {
        size_t n = lua_objlen(L, -1);
        for (size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, static_cast<int>(i));
            if (lua_istable(L, -1)) {
                FaultInjectSpec fi;
                lua_rawgeti(L, -1, 1);
                if (lua_isnil(L, -1)) {
                    lua_pop(L, 1);
                    lua_getfield(L, -1, "target");
                }
                std::string err;
                if (!parse_endpoint_at(L, -1, fi.src_node, fi.src_port, err)) {
                    errors.push_back("fault_inject: " + err);
                    lua_pop(L, 3);
                    return false;
                }
                lua_pop(L, 1);

                lua_getfield(L, -1, "drop_every");
                if (lua_isnumber(L, -1)) fi.drop_every = static_cast<int>(lua_tointeger(L, -1));
                lua_pop(L, 1);

                lua_getfield(L, -1, "freeze_after");
                if (lua_isnumber(L, -1)) fi.freeze_after = static_cast<int>(lua_tointeger(L, -1));
                lua_pop(L, 1);

                ctx.spec->fault_injectors.push_back(std::move(fi));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    // 7. break_if (array of { "plugin.port", field = "ax", op = ">=", value = 0.5, [offset = N, type = "f32", dump = "path"] })
    lua_getfield(L, abs_root, "break_if");
    if (lua_istable(L, -1)) {
        size_t n = lua_objlen(L, -1);
        for (size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, static_cast<int>(i));
            if (lua_istable(L, -1)) {
                BreakIfSpec bp;
                lua_rawgeti(L, -1, 1);
                if (lua_isnil(L, -1)) {
                    lua_pop(L, 1);
                    lua_getfield(L, -1, "target");
                }
                std::string err;
                if (!parse_endpoint_at(L, -1, bp.src_node, bp.src_port, err)) {
                    errors.push_back("break_if: " + err);
                    lua_pop(L, 3);
                    return false;
                }
                lua_pop(L, 1);

                lua_getfield(L, -1, "field");
                if (lua_isstring(L, -1)) bp.field_name = lua_tostring(L, -1);
                lua_pop(L, 1);

                lua_getfield(L, -1, "offset");
                if (lua_isnumber(L, -1)) {
                    bp.byte_offset = static_cast<size_t>(lua_tointeger(L, -1));
                    bp.has_explicit_offset = true;
                }
                lua_pop(L, 1);

                lua_getfield(L, -1, "type");
                if (lua_isstring(L, -1)) {
                    std::string ts = lua_tostring(L, -1);
                    bp.has_explicit_type = true;
                    if (ts == "f32") bp.field_type = BreakFieldType::F32;
                    else if (ts == "f64") bp.field_type = BreakFieldType::F64;
                    else if (ts == "u32") bp.field_type = BreakFieldType::U32;
                    else if (ts == "i32") bp.field_type = BreakFieldType::I32;
                    else if (ts == "u64") bp.field_type = BreakFieldType::U64;
                    else if (ts == "i64") bp.field_type = BreakFieldType::I64;
                    else if (ts == "u8")  bp.field_type = BreakFieldType::U8;
                    else if (ts == "i8")  bp.field_type = BreakFieldType::I8;
                    else if (ts == "u16") bp.field_type = BreakFieldType::U16;
                    else if (ts == "i16") bp.field_type = BreakFieldType::I16;
                    else {
                        errors.push_back("break_if: unknown field type '" + ts + "'");
                        lua_pop(L, 3);
                        return false;
                    }
                }
                lua_pop(L, 1);

                lua_getfield(L, -1, "op");
                if (lua_isstring(L, -1)) {
                    std::string op_s = lua_tostring(L, -1);
                    if (op_s == ">")       bp.op = BreakCompareOp::Gt;
                    else if (op_s == ">=") bp.op = BreakCompareOp::Ge;
                    else if (op_s == "<")  bp.op = BreakCompareOp::Lt;
                    else if (op_s == "<=") bp.op = BreakCompareOp::Le;
                    else if (op_s == "==") bp.op = BreakCompareOp::Eq;
                    else if (op_s == "!=") bp.op = BreakCompareOp::Ne;
                    else {
                        errors.push_back("break_if: unknown comparison op '" + op_s + "'");
                        lua_pop(L, 3);
                        return false;
                    }
                }
                lua_pop(L, 1);

                lua_getfield(L, -1, "value");
                if (lua_isnumber(L, -1)) {
                    bp.value = lua_tonumber(L, -1);
                } else {
                    errors.push_back("break_if: numeric 'value' is required");
                    lua_pop(L, 3);
                    return false;
                }
                lua_pop(L, 1);

                lua_getfield(L, -1, "dump");
                if (lua_isstring(L, -1)) bp.dump_path = lua_tostring(L, -1);
                lua_pop(L, 1);

                if (bp.field_name.empty() && !bp.has_explicit_offset) {
                    errors.push_back("break_if: must specify 'field' or explicit 'offset' + 'type'");
                    lua_pop(L, 2);
                    return false;
                }

                ctx.spec->breakpoints.push_back(std::move(bp));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    return true;
}

void open_sandboxed_libs(lua_State* L) {
    lua_pushcfunction(L, luaopen_base);   lua_pushstring(L, "");       lua_call(L, 1, 0);
    lua_pushcfunction(L, luaopen_math);   lua_pushstring(L, "math");   lua_call(L, 1, 0);
    lua_pushcfunction(L, luaopen_string); lua_pushstring(L, "string"); lua_call(L, 1, 0);
    lua_pushcfunction(L, luaopen_table);  lua_pushstring(L, "table");  lua_call(L, 1, 0);

    static const char* kBannedGlobals[] = {
        "dofile", "loadfile", "load", "loadstring", "require", "module",
        "getfenv", "setfenv", "rawget", "rawset", "collectgarbage",
        "os", "io", "package", "debug"
    };
    for (const char* name : kBannedGlobals) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
}

bool execute_and_parse(lua_State* L,
                       const std::vector<std::string>& plugin_search_dirs,
                       SystemSpec& out_spec,
                       std::vector<std::string>& errors) {
    if (lua_pcall(L, 0, 1, 0) != 0) {
        errors.push_back(std::string("Lua runtime/sandbox error: ") + lua_tostring(L, -1));
        return false;
    }
    LuaParseCtx ctx{&out_spec, plugin_search_dirs, 0};
    return parse_root_table(L, -1, ctx, errors);
}

} // namespace

bool load_lua_system(const std::string& lua_path,
                     const std::vector<std::string>& plugin_search_dirs,
                     SystemSpec& out_spec,
                     std::vector<std::string>& errors) {
    lua_State* L = luaL_newstate();
    if (!L) {
        errors.push_back("Failed to initialize Lua VM.");
        return false;
    }

    open_sandboxed_libs(L);

    bool ok = true;
    if (luaL_loadfile(L, lua_path.c_str()) != 0) {
        errors.push_back(std::string("Lua syntax error: ") + lua_tostring(L, -1));
        ok = false;
    } else {
        ok = execute_and_parse(L, plugin_search_dirs, out_spec, errors);
    }

    // Boot-only: immediately close Lua VM so it incurs zero runtime overhead.
    lua_close(L);
    return ok;
}

bool load_lua_system_from_string(const std::string& lua_source,
                                 const std::string& chunk_name,
                                 const std::vector<std::string>& plugin_search_dirs,
                                 SystemSpec& out_spec,
                                 std::vector<std::string>& errors) {
    lua_State* L = luaL_newstate();
    if (!L) {
        errors.push_back("Failed to initialize Lua VM.");
        return false;
    }

    open_sandboxed_libs(L);

    bool ok = true;
    if (luaL_loadbuffer(L, lua_source.data(), lua_source.size(), chunk_name.c_str()) != 0) {
        errors.push_back(std::string("Lua syntax error: ") + lua_tostring(L, -1));
        ok = false;
    } else {
        ok = execute_and_parse(L, plugin_search_dirs, out_spec, errors);
    }

    lua_close(L);
    return ok;
}

} // namespace ccc
