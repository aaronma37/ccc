# Standalone Core SDK, Hardening & Static MCU RTOS Targets

## 1. Standalone Installable Core SDK (`find_package(ccc)`)

ccc installs as a self-contained CMake package so independent plugin repos and integration repos can build against a pinned Core SDK with zero monorepo coupling.

### Installing the Core SDK

```bash
cmake -B build -G Ninja
cmake --build build
cmake --install build --prefix /opt/ccc
```

This installs:
- `bin/ccc_idl` and `bin/ccc_host` (`ccc::ccc_idl`, `ccc::ccc_host`)
- `include/ccc/{core_api.h, plugin_cpp.hpp, primitives.h}` and pinned `include/core_api_hash.h` (`ccc::sdk`)
- `lib/cmake/ccc/{cccConfig.cmake, cccTargets.cmake, ccc.cmake, plugin_exports.map}`

### Consuming in an External Repository

See [examples/external_pkg/](../examples/external_pkg/):

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_robot_pkg LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)

find_package(ccc REQUIRED)

ccc_add_contract(ping contracts/ping.idl)
ccc_add_plugin(ping_node SOURCES src/ping_node.cpp CONTRACTS ping)
```

Build and run against your repo's `contracts.lock`:

```bash
cmake -S . -B build -DCMAKE_PREFIX_PATH=/opt/ccc
cmake --build build
/opt/ccc/bin/ccc_host system.lua \
    --plugin-dir build/plugins \
    --contracts-lock contracts/contracts.lock
```

---

## 2. Production Hardening (CI Signing & `seccomp-bpf`)

### Ed25519 CI Plugin Signing

```bash
# Generate an Ed25519 keypair once in CI
openssl genpkey -algorithm ED25519 -out ci_priv.pem
openssl pkey -in ci_priv.pem -pubout -out ci_pub.pem

# Sign each built plugin (.so -> .so.sig)
ccc_host --sign-plugin ci_priv.pem build/plugins/control_loop.so

# Enforce pre-dlopen signature verification at runtime
ccc_host system.lua --plugin-dir build/plugins --verify-sig-key ci_pub.pem
```

### Per-Thread `seccomp-bpf` Syscall Confinement

Pass `--seccomp` in live threaded mode to install a Linux BPF filter on each worker thread matching the union of `caps = { ... }` granted to plugins on that thread. Unauthorized `socket`, `openat`, `ioctl`, and `execve` syscalls fail with `EPERM`.

---

## 3. Self-Describing `.ccclg` Logs & Offline Python Decoder

When recording with `--record-log out.ccclg`, `ccc_host` writes each contract's canonical IDL schema text and SHA-256 **once into the `.ccclg` v2 header** while keeping runtime packet recording pure raw `memcpy` (zero overhead on POD structs).

Decode any `.ccclg` file offline with zero third-party Python dependencies:

```bash
python3 tools/ccclg_decode.py out.ccclg
python3 tools/ccclg_decode.py out.ccclg --json
```

---

## 4. Static MCU RTOS Mode (FreeRTOS & Zephyr)

`MEM_STATIC_ONLY` plugins compile into **sealed `.o` objects** via `ccc_add_rtos_sealed_plugin(...)` (`ld -r --force-group-allocation` + `objcopy --keep-global-symbol=<plugin>_describe`), giving full symbol isolation without `dlopen()`.

Emit standalone C99 topology code (zero `dlopen`, zero Lua VM, zero heap):

```bash
# Baremetal deterministic loop
ccc_host system.lua --plugin-dir build/plugins --emit-rtos-c topology.c

# FreeRTOS static tasks (StaticTask_t / StackType_t / xTaskCreateStatic)
ccc_host system.lua --plugin-dir build/plugins --emit-rtos-c topology_freertos.c --rtos-target freertos

# Zephyr static threads (K_THREAD_DEFINE)
ccc_host system.lua --plugin-dir build/plugins --emit-rtos-c topology_zephyr.c --rtos-target zephyr
```

Ready-to-use target files live in:
- [examples/rtos_targets/freertos/](../examples/rtos_targets/freertos/) (`arm-cortex-m4.cmake` toolchain + host CI shim)
- [examples/rtos_targets/zephyr/](../examples/rtos_targets/zephyr/) (`prj.conf` + host CI shim)
