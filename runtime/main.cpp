#include "blackbox.hpp"
#include "confinement.hpp"
#include "elf_verifier.hpp"
#include "engine.hpp"
#include "lua_wiring.hpp"
#include "rtos_codegen.hpp"
#include "stub_gen.hpp"

#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

static void print_usage() {
    std::cerr << "Usage:\n"
              << "  ccc_host <system.lua> [options]\n"
              << "    --plugin-dir <dir>            Search directory for relative plugin .so paths (repeatable)\n"
              << "    --ticks <N>                   Stop after N ticks\n"
              << "    --duration-ms <M>             Stop after M milliseconds\n"
              << "    --validate-only               Run ELF + topology gatekeeper only\n"
              << "    --replay                      Run deterministic virtual-clock barrier scheduler\n"
              << "    --replay-pace-ms <M>          Optional per-tick pacing in ms during --replay (for visual playback)\n"
              << "    --fast-forward-to <T>         Run at max CPU speed until tick T before applying --replay-pace-ms\n"
              << "    --seed <U64>                  Deterministic PRNG seed\n"
              << "    --record-log <file>           Record all port traffic to binary POD log\n"
              << "    --replay-log <file>           Replay recorded POD log (supports Boundary Replay)\n"
              << "    --blackbox <out.blackbox>     Record .blackbox crash/post-mortem bundle (async-signal-safe)\n"
              << "    --blackbox-window <N>         Rolling snapshot/packet window in ticks (default 16)\n"
              << "    --blackbox-at-tick <T>        Write .blackbox bundle explicitly at tick T\n"
              << "    --save-at-tick <N> <file>     Save Tier-1/Tier-2 state snapshot at tick N\n"
              << "    --load-snapshot <file>        Restore state snapshot after init()\n"
              << "    --rewind <at_tick> <back>     Rewind ring-buffer save state at tick by <back> ticks\n"
              << "    --hot-reload <id> <so> <tick> Live dlopen hot-reload of node <id> at <tick>\n"
              << "    --max-plugin-bytes <B>        Override .text+.rodata cap (default 4MB)\n"
              << "    --seccomp                     Install per-thread seccomp-bpf filter matching granted_caps\n"
              << "    --rt                          Enable PREEMPT_RT boot hooks (SCHED_FIFO, CPU affinity, mlockall)\n"
              << "    --metrics                     Print zero-alloc runtime health metrics summary at shutdown\n"
              << "    --verify-sig-key <pub.pem>    Require valid Ed25519 .sig pre-dlopen\n"
              << "    --contracts-lock <file>       Load additional approved contracts from contracts.lock (repeatable)\n"
              << "    --emit-rtos-c <out.c>         Emit standalone zero-dlopen C99 RTOS topology\n"
              << "    --rtos-target <mode>          baremetal (default) | freertos | zephyr\n"
              << "  ccc_host --replay-blackbox <file.blackbox> --plugin-dir <dir> [--ticks <N>]\n"
              << "  ccc_host --gen-lua-stubs <plugin_dir> -o <stubs.lua>\n"
              << "  ccc_host --verify-leaf <lib.a> [--max-leaf-bytes <B>]\n"
              << "  ccc_host --sign-plugin <priv.pem> <plugin.so>\n";
}

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 1;
    }

    std::string first = argv[1];
    if (first == "--gen-lua-stubs") {
        if (argc != 5 || std::string(argv[3]) != "-o") {
            print_usage();
            return 1;
        }
        return ccc::generate_lua_stubs(argv[2], argv[4]) ? 0 : 1;
    }

    if (first == "--verify-leaf") {
        if (argc < 3) {
            print_usage();
            return 1;
        }
        size_t cap = ccc::kDefaultMaxLeafBytes;
        if (argc == 5 && std::string(argv[3]) == "--max-leaf-bytes") {
            cap = std::stoull(argv[4]);
        }
        auto res = ccc::verify_leaf_archive(argv[2], cap);
        if (!res.ok) {
            for (const auto& e : res.errors) std::cerr << "[LEAF GATEKEEPER REJECTED] " << e << "\n";
            return 3;
        }
        std::cout << "[LEAF GATEKEEPER PASSED] " << argv[2]
                  << " (.text+.rodata=" << res.code_rodata_bytes << " bytes)\n";
        return 0;
    }

    if (first == "--sign-plugin") {
        if (argc != 4) {
            print_usage();
            return 1;
        }
        std::string err;
        if (!ccc::sign_plugin_ed25519(argv[2], argv[3], err)) {
            std::cerr << "[SIGN ERROR] " << err << "\n";
            return 1;
        }
        std::cout << "[SIGNED] Wrote Ed25519 signature: " << argv[3] << ".sig\n";
        return 0;
    }

    if (first == "--replay-blackbox") {
        if (argc < 3) {
            print_usage();
            return 1;
        }
        std::string bb_path = argv[2];
        std::vector<std::string> plugin_dirs;
        ccc::RunOptions opts;
        opts.deterministic_replay = true;
        int override_ticks = 0;

        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--plugin-dir" && i + 1 < argc) {
                plugin_dirs.push_back(argv[++i]);
            } else if (a == "--ticks" && i + 1 < argc) {
                override_ticks = std::stoi(argv[++i]);
            } else if (a == "--replay-pace-ms" && i + 1 < argc) {
                opts.replay_pace_ms = std::stoi(argv[++i]);
            } else if (a == "--fast-forward-to" && i + 1 < argc) {
                opts.fast_forward_to_tick = std::stoi(argv[++i]);
            } else if (a == "--metrics") {
                opts.print_metrics = true;
            } else if (a == "--contracts-lock" && i + 1 < argc) {
                opts.contracts_lock_paths.push_back(argv[++i]);
            } else {
                std::cerr << "Unknown argument for --replay-blackbox: " << a << "\n";
                return 1;
            }
        }

        ccc::BlackboxBundle bundle;
        std::string bberr;
        if (!ccc::read_blackbox_file(bb_path, bundle, bberr)) {
            std::cerr << "[BLACKBOX ERROR] " << bberr << "\n";
            return 2;
        }

        ccc::SystemSpec spec;
        std::vector<std::string> errors;
        if (!ccc::load_lua_system_from_string(bundle.lua_topology, bb_path, plugin_dirs, spec, errors)) {
            for (const auto& e : errors) std::cerr << "[LAYER 4 ERROR] " << e << "\n";
            return 2;
        }

        // Verify plugin .so SHA-256 hashes match the .blackbox manifest before running
        for (const auto& ph : bundle.plugins) {
            std::string found_path;
            for (const auto& ns : spec.nodes) {
                if (ns.id == ph.node_id) {
                    found_path = ns.plugin_path;
                    break;
                }
            }
            if (found_path.empty()) {
                std::cerr << "[BLACKBOX ERROR] Node '" << ph.node_id
                          << "' from manifest not found in embedded topology.\n";
                return 3;
            }
            uint8_t actual_hash[32]{};
            std::string herr;
            if (!ccc::sha256_file(found_path, actual_hash, herr)) {
                std::cerr << "[BLACKBOX ERROR] " << herr << "\n";
                return 3;
            }
            if (std::memcmp(actual_hash, ph.sha256, 32) != 0) {
                std::cerr << "[BLACKBOX ERROR] Plugin SHA-256 mismatch for node '" << ph.node_id
                          << "' (" << found_path << ")! Rebuild exact plugin binary to reproduce.\n";
                return 3;
            }
        }

        ccc::Engine engine;
        if (!engine.load_and_validate(spec, errors, opts.max_plugin_bytes,
                                      opts.verify_sig_pubkey, opts.contracts_lock_paths)) {
            for (const auto& e : errors) std::cerr << "[GATEKEEPER REJECTED] " << e << "\n";
            return 3;
        }

        const uint64_t replay_span = (bundle.trigger_tick > bundle.base_snapshot.tick)
                                         ? (bundle.trigger_tick - bundle.base_snapshot.tick)
                                         : 0ull;
        opts.rng_seed = bundle.rng_seed;
        opts.replay_blackbox = &bundle;
        opts.max_ticks = (override_ticks > 0) ? override_ticks : static_cast<int>(replay_span);

        std::cout << "[BLACKBOX] Replaying '" << bb_path << "' (reason=" << bundle.reason
                  << ", sig=" << bundle.trigger_signal
                  << ", base_tick=" << bundle.base_snapshot.tick
                  << ", trigger_tick=" << bundle.trigger_tick
                  << ", plugins=" << bundle.plugins.size()
                  << ", packets=" << bundle.packets.size() << ")\n";

        if (!engine.run(opts, errors)) {
            for (const auto& e : errors) std::cerr << "[RUNTIME ERROR] " << e << "\n";
            return 4;
        }
        return 0;
    }

    std::string lua_path = first;
    std::vector<std::string> plugin_dirs;
    std::string emit_rtos_c_path;
    ccc::RtosTarget rtos_target = ccc::RtosTarget::Baremetal;
    ccc::RunOptions opts;

    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--plugin-dir" && i + 1 < argc) {
            plugin_dirs.push_back(argv[++i]);
        } else if (a == "--ticks" && i + 1 < argc) {
            opts.max_ticks = std::stoi(argv[++i]);
        } else if (a == "--duration-ms" && i + 1 < argc) {
            opts.duration_ms = std::stoi(argv[++i]);
        } else if (a == "--validate-only") {
            opts.validate_only = true;
        } else if (a == "--replay") {
            opts.deterministic_replay = true;
        } else if (a == "--replay-pace-ms" && i + 1 < argc) {
            opts.replay_pace_ms = std::stoi(argv[++i]);
        } else if (a == "--fast-forward-to" && i + 1 < argc) {
            opts.fast_forward_to_tick = std::stoi(argv[++i]);
        } else if (a == "--seed" && i + 1 < argc) {
            opts.rng_seed = std::stoull(argv[++i]);
        } else if (a == "--record-log" && i + 1 < argc) {
            opts.record_log_path = argv[++i];
        } else if (a == "--replay-log" && i + 1 < argc) {
            opts.replay_log_path = argv[++i];
            opts.deterministic_replay = true;
        } else if (a == "--blackbox" && i + 1 < argc) {
            opts.blackbox_out_path = argv[++i];
        } else if (a == "--blackbox-window" && i + 1 < argc) {
            opts.blackbox_window_ticks = std::stoull(argv[++i]);
        } else if (a == "--blackbox-at-tick" && i + 1 < argc) {
            opts.blackbox_at_tick = std::stoi(argv[++i]);
        } else if (a == "--save-at-tick" && i + 2 < argc) {
            opts.save_at_tick = std::stoi(argv[++i]);
            opts.save_snapshot_path = argv[++i];
        } else if (a == "--load-snapshot" && i + 1 < argc) {
            opts.load_snapshot_path = argv[++i];
        } else if (a == "--rewind" && i + 2 < argc) {
            opts.rewind_at_tick = std::stoi(argv[++i]);
            opts.rewind_ticks_back = std::stoi(argv[++i]);
        } else if (a == "--hot-reload" && i + 3 < argc) {
            opts.hot_reload.node_id = argv[++i];
            opts.hot_reload.new_so_path = argv[++i];
            opts.hot_reload.at_tick = std::stoi(argv[++i]);
        } else if (a == "--max-plugin-bytes" && i + 1 < argc) {
            opts.max_plugin_bytes = std::stoull(argv[++i]);
        } else if (a == "--seccomp") {
            opts.enable_seccomp = true;
        } else if (a == "--rt") {
            opts.enable_rt = true;
        } else if (a == "--metrics") {
            opts.print_metrics = true;
        } else if (a == "--verify-sig-key" && i + 1 < argc) {
            opts.verify_sig_pubkey = argv[++i];
        } else if (a == "--contracts-lock" && i + 1 < argc) {
            opts.contracts_lock_paths.push_back(argv[++i]);
        } else if (a == "--emit-rtos-c" && i + 1 < argc) {
            emit_rtos_c_path = argv[++i];
        } else if (a == "--rtos-target" && i + 1 < argc) {
            std::string mode = argv[++i];
            if (mode == "baremetal") rtos_target = ccc::RtosTarget::Baremetal;
            else if (mode == "freertos") rtos_target = ccc::RtosTarget::FreeRTOS;
            else if (mode == "zephyr") rtos_target = ccc::RtosTarget::Zephyr;
            else {
                std::cerr << "Unknown --rtos-target: " << mode << " (expected baremetal|freertos|zephyr)\n";
                return 1;
            }
        } else {
            std::cerr << "Unknown argument: " << a << "\n";
            print_usage();
            return 1;
        }
    }

    if (!opts.blackbox_out_path.empty()) {
        std::ifstream lua_ifs(lua_path);
        if (lua_ifs) {
            std::ostringstream oss;
            oss << lua_ifs.rdbuf();
            opts.lua_topology_source = oss.str();
        }
    }

    ccc::SystemSpec spec;
    std::vector<std::string> errors;
    if (!ccc::load_lua_system(lua_path, plugin_dirs, spec, errors)) {
        for (const auto& e : errors) std::cerr << "[LAYER 4 ERROR] " << e << "\n";
        return 2;
    }

    ccc::Engine engine;
    if (!engine.load_and_validate(spec, errors, opts.max_plugin_bytes,
                                  opts.verify_sig_pubkey, opts.contracts_lock_paths)) {
        for (const auto& e : errors) std::cerr << "[GATEKEEPER REJECTED] " << e << "\n";
        return 3;
    }

    if (!emit_rtos_c_path.empty()) {
        if (!ccc::emit_rtos_static_c(spec, emit_rtos_c_path, errors, rtos_target)) {
            for (const auto& e : errors) std::cerr << "[RTOS CODEGEN ERROR] " << e << "\n";
            return 5;
        }
        std::cout << "[RTOS CODEGEN] Emitted standalone C99 topology: " << emit_rtos_c_path << "\n";
        return 0;
    }

    if (opts.validate_only) {
        std::cout << "[CCC] Validation passed (" << spec.threads.size() << " threads, "
                  << spec.nodes.size() << " nodes, " << spec.wires.size() << " wires).\n";
        return 0;
    }

    if (!engine.run(opts, errors)) {
        for (const auto& e : errors) std::cerr << "[RUNTIME ERROR] " << e << "\n";
        return 4;
    }

    return 0;
}
