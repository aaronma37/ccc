#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="${2:-$(cd "$SCRIPT_DIR/.." && pwd)}"
BUILD_DIR="$(cd "${1:-$SRC_DIR/build}" && pwd)"

IDL="$BUILD_DIR/ccc_idl"
HOST="$BUILD_DIR/ccc_host"
PLUGINS="$BUILD_DIR/plugins"
BAD_PLUGINS="$BUILD_DIR/bad_plugins"
LEAF_LIBS="$BUILD_DIR/leaf_libs"
RTOS_SEALED="$BUILD_DIR/rtos_sealed"
TMP_DIR="$BUILD_DIR/test_tmp"
mkdir -p "$TMP_DIR"

expect_fail() {
    local desc="$1"
    shift
    if "$@" >"$TMP_DIR/out.txt" 2>&1; then
        echo "FAIL: expected failure for [$desc], but command succeeded!"
        cat "$TMP_DIR/out.txt"
        exit 1
    else
        echo "PASS (rejected as expected): $desc"
        sed 's/^/  | /' "$TMP_DIR/out.txt"
    fi
}

echo "=== 1. Layer 2 IDL Compiler Guardrails & Pure C99 Cleanliness ==="
expect_fail "IDL cross-contract import"  "$IDL" "$SRC_DIR/tests/bad_contracts/has_import.idl"   -o "$TMP_DIR/bad1.h"
expect_fail "IDL void* tunneling"        "$IDL" "$SRC_DIR/tests/bad_contracts/has_void_ptr.idl" -o "$TMP_DIR/bad2.h"
expect_fail "IDL raw []u8 byte slice"    "$IDL" "$SRC_DIR/tests/bad_contracts/has_raw_bytes.idl" -o "$TMP_DIR/bad3.h"

# Strict C99 compilation check on generated contract headers
cat > "$TMP_DIR/c99_check.c" <<'EOF'
#include "point_cloud.h"
#include "imu_v1.h"
#include "imu_v2.h"
int check_sizes(void) { return (int)(sizeof(PointCloudFrame_v1) + sizeof(ImuSample_v1) + sizeof(ImuSample_v2)); }
EOF
cc -std=c99 -Wall -Wextra -Werror -I"$BUILD_DIR/generated/contracts" -c "$TMP_DIR/c99_check.c" -o "$TMP_DIR/c99_check.o"
echo "PASS: Generated contract headers compile cleanly under strict -std=c99 -Wall -Wextra -Werror"

echo "=== 2. Lightweight Core Footprint, Size Caps & Leaf Library Gatekeeper ==="
cp "$HOST" "$TMP_DIR/ccc_host_stripped"
strip "$TMP_DIR/ccc_host_stripped"
HOST_SIZE=$(stat -c%s "$TMP_DIR/ccc_host_stripped")
echo "  | Stripped ccc_host size: $HOST_SIZE bytes"
if [ "$HOST_SIZE" -gt 2097152 ]; then
    echo "FAIL: stripped ccc_host exceeds 2 MB budget ($HOST_SIZE bytes)"
    exit 1
fi
echo "PASS: Core host binary is lightweight (< 2 MB stripped)"

# Binary size cap enforcement & CAP_LARGE_BINARY waiver
expect_fail "ELF gatekeeper rejects plugin exceeding --max-plugin-bytes without CAP_LARGE_BINARY" \
    "$HOST" "$SRC_DIR/examples/save_load/arena_state.lua" --plugin-dir "$PLUGINS" --max-plugin-bytes 512 --validate-only
"$HOST" "$SRC_DIR/examples/heavy_service/heavy_svc.lua" --plugin-dir "$PLUGINS" --max-plugin-bytes 512 --validate-only
echo "PASS: CAP_LARGE_BINARY waiver allows isolated heavy service plugin"

# Leaf Library (.a) CI Gatekeeper
"$HOST" --verify-leaf "$LEAF_LIBS/libleaf_math.a"
expect_fail "Leaf gatekeeper rejects libbad_leaf_malloc.a" \
    "$HOST" --verify-leaf "$LEAF_LIBS/libbad_leaf_malloc.a"
expect_fail "Leaf gatekeeper rejects libbad_leaf_oversized.a (>256KB)" \
    "$HOST" --verify-leaf "$LEAF_LIBS/libbad_leaf_oversized.a"

echo "=== 3. Layer 1 ELF Gatekeeper Rejections (ABI, Symbols, Heap, Net, Determinism) ==="
for bad in bad_leaked_symbol bad_undeclared_heap bad_sneaky_dlopen bad_undeclared_net bad_stale_abi bad_nondet_clock; do
    cat > "$TMP_DIR/${bad}.lua" <<EOF
return {
    threads = { { id = "t", hz = 10, allow_heap = true } },
    plugins = { { id = "bad", plugin = "${bad}.so", thread = "t" } },
}
EOF
    expect_fail "ELF gatekeeper rejects ${bad}.so" \
        "$HOST" "$TMP_DIR/${bad}.lua" --plugin-dir "$BAD_PLUGINS" --validate-only
done

echo "=== 4. Core-Baked Versioning (contracts.lock, Coexistence, Adapter, Sunset) ==="
# Mutating a locked contract in place must fail ccc_idl immediately
sed 's/az: f32;/az: f64;/' "$SRC_DIR/contracts/imu_v1.idl" > "$TMP_DIR/mutated_imu_v1.idl"
expect_fail "ccc_idl --lock rejects in-place mutation of Imu@v1" \
    "$IDL" "$TMP_DIR/mutated_imu_v1.idl" -o "$TMP_DIR/mutated_imu_v1.h" --lock "$SRC_DIR/contracts/contracts.lock"

# Coexisting v1 and v2 on same thread
"$HOST" "$SRC_DIR/examples/versioning/coexist.lua" --plugin-dir "$PLUGINS" --replay --ticks 3 >"$TMP_DIR/coexist.txt" 2>&1
grep -q "v1 seq=3" "$TMP_DIR/coexist.txt"
grep -q "v2 seq=3" "$TMP_DIR/coexist.txt"
echo "PASS: Imu@v1 and Imu@v2 coexist cleanly on the same thread"

# Stateless v1 -> v2 Adapter + deprecate("Imu", "v1") warning
"$HOST" "$SRC_DIR/examples/versioning/adapter.lua" --plugin-dir "$PLUGINS" --replay --ticks 3 >"$TMP_DIR/adapter.txt" 2>&1
grep -q "\[DEPRECATION WARN\]" "$TMP_DIR/adapter.txt"
grep -q "v2 seq=3 az=9.81 temp=25.0" "$TMP_DIR/adapter.txt"
echo "PASS: Stateless Adapter bridges Imu@v1 -> Imu@v2 and deprecate() warns cleanly"

# Hard sunset policy min_version("Imu", "v2")
expect_fail "min_version('Imu', 'v2') rejects Imu@v1 topology" \
    "$HOST" "$SRC_DIR/examples/versioning/sunset.lua" --plugin-dir "$PLUGINS" --validate-only

echo "=== 5. Layer 4 Lua Sandbox & Thread Policy Rejections ==="
expect_fail "Lua sandbox blocks os.execute" \
    "$HOST" "$SRC_DIR/tests/bad_systems/sandbox_escape.lua" --plugin-dir "$PLUGINS" --validate-only
expect_fail "Thread policy blocks MEM_USES_HEAP on allow_heap=false thread" \
    "$HOST" "$SRC_DIR/tests/bad_systems/heap_on_rt_thread.lua" --plugin-dir "$PLUGINS" --validate-only
grep -q "Thread policy violation" "$TMP_DIR/out.txt"
expect_fail "Thread policy blocks DET_NON_DETERMINISTIC on deterministic=true thread" \
    "$HOST" "$SRC_DIR/tests/bad_systems/nondet_on_det_thread.lua" --plugin-dir "$PLUGINS" --validate-only
grep -q "Thread determinism violation" "$TMP_DIR/out.txt"
expect_fail "Engine blocks cross-thread synchronous service wire" \
    "$HOST" "$SRC_DIR/tests/bad_systems/cross_thread_service.lua" --plugin-dir "$PLUGINS" --validate-only
grep -q "Cross-thread service wire forbidden" "$TMP_DIR/out.txt"
expect_fail "Engine blocks accidental same-thread data queue wire" \
    "$HOST" "$SRC_DIR/tests/bad_systems/same_thread_queue.lua" --plugin-dir "$PLUGINS" --validate-only
grep -q "Same-thread data queue wire forbidden" "$TMP_DIR/out.txt"

echo "=== 6. Deterministic Virtual-Clock Replay & Boundary Replay ==="
"$HOST" "$SRC_DIR/examples/replay/sim_loop.lua" --plugin-dir "$PLUGINS" --replay --seed 42 --ticks 10 >"$TMP_DIR/rep1.txt"
"$HOST" "$SRC_DIR/examples/replay/sim_loop.lua" --plugin-dir "$PLUGINS" --replay --seed 42 --ticks 10 >"$TMP_DIR/rep2.txt"
diff -u "$TMP_DIR/rep1.txt" "$TMP_DIR/rep2.txt"
echo "PASS: Virtual-clock deterministic replay is bit-for-bit identical across runs"

"$HOST" "$SRC_DIR/examples/replay/boundary_replay.lua" --plugin-dir "$PLUGINS" --replay --seed 99 --ticks 8 --record-log "$TMP_DIR/boundary.ccclg" >"$TMP_DIR/brep1.txt"
"$HOST" "$SRC_DIR/examples/replay/boundary_replay.lua" --plugin-dir "$PLUGINS" --replay-log "$TMP_DIR/boundary.ccclg" --seed 99 --ticks 8 >"$TMP_DIR/brep2.txt"
diff -u "$TMP_DIR/brep1.txt" "$TMP_DIR/brep2.txt"
echo "PASS: Boundary Replay reproduces controller outputs bit-for-bit around DET_NON_DETERMINISTIC sensor"

echo "=== 7. Save/Load, Instant Rewind & Live dlopen Hot-Reload ==="
# Tier-1 MEM_STATIC_ONLY Save/Load
"$HOST" "$SRC_DIR/examples/save_load/arena_state.lua" --plugin-dir "$PLUGINS" --replay --ticks 10 --save-at-tick 5 "$TMP_DIR/arena_t5.cccsn" >"$TMP_DIR/sl_full.txt"
"$HOST" "$SRC_DIR/examples/save_load/arena_state.lua" --plugin-dir "$PLUGINS" --replay --ticks 5 --load-snapshot "$TMP_DIR/arena_t5.cccsn" >"$TMP_DIR/sl_resumed.txt"
tail -n 5 "$TMP_DIR/sl_full.txt" > "$TMP_DIR/sl_expected.txt"
diff -u "$TMP_DIR/sl_expected.txt" "$TMP_DIR/sl_resumed.txt"
echo "PASS: Tier-1 MEM_STATIC_ONLY arena save/load matches ticks 6-10 bit-for-bit"

# Ring-buffer Instant Rewind
"$HOST" "$SRC_DIR/examples/save_load/arena_state.lua" --plugin-dir "$PLUGINS" --replay --ticks 6 --rewind 5 2 >"$TMP_DIR/rewind.txt"
grep -q "\[REWIND\] Restoring ring-buffer save state from tick 3" "$TMP_DIR/rewind.txt"
echo "PASS: Ring-buffer instant rewind restored tick-3 arena state cleanly"

# Live dlopen Hot-Reload (Tier-1 zero-serialization arena preservation)
"$HOST" "$SRC_DIR/examples/save_load/arena_state.lua" --plugin-dir "$PLUGINS" --replay --ticks 6 \
    --hot-reload integ "$PLUGINS/integrator_v2.so" 4 >"$TMP_DIR/hotreload.txt"
grep -q "step=3 total=3 (gain=1)" "$TMP_DIR/hotreload.txt"
grep -q "\[HOT-RELOAD\] Node 'integ' swapped in-place (Tier-1 arena preserved)" "$TMP_DIR/hotreload.txt"
grep -q "step=4 total=13 (gain=10)" "$TMP_DIR/hotreload.txt"
echo "PASS: Live dlopen hot-reload swapped gain 1 -> 10 in-place with zero serialization (total 3 -> 13)"

# Tier-2 MEM_USES_HEAP Save/Load hooks
"$HOST" "$SRC_DIR/examples/save_load/heap_hooks.lua" --plugin-dir "$PLUGINS" --replay --ticks 6 --save-at-tick 3 "$TMP_DIR/heap_t3.cccsn" >"$TMP_DIR/hc_full.txt"
"$HOST" "$SRC_DIR/examples/save_load/heap_hooks.lua" --plugin-dir "$PLUGINS" --replay --ticks 3 --load-snapshot "$TMP_DIR/heap_t3.cccsn" >"$TMP_DIR/hc_resumed.txt"
tail -n 3 "$TMP_DIR/hc_full.txt" > "$TMP_DIR/hc_expected.txt"
diff -u "$TMP_DIR/hc_expected.txt" "$TMP_DIR/hc_resumed.txt"
echo "PASS: Tier-2 MEM_USES_HEAP save_state/load_state hooks match ticks 4-6 bit-for-bit"

echo "=== 8. Dual-Mode Symbol Isolation: Non-RTOS (dlopen) vs RTOS Static Mode ==="
# Non-RTOS Dynamic Mode (dlopen with conflicting static libs)
"$HOST" "$SRC_DIR/examples/isolation/conflict.lua" --plugin-dir "$PLUGINS" --replay --ticks 4 >"$TMP_DIR/iso_dlopen.txt"
grep -q "\[a\] tick=4 magic=111" "$TMP_DIR/iso_dlopen.txt"
grep -q "\[b\] tick=4 magic=222" "$TMP_DIR/iso_dlopen.txt"
echo "PASS: Non-RTOS dlopen(RTLD_LOCAL) isolates conflicting static symbols (111 vs 222)"

# RTOS Static Mode: emit standalone C99 topology_generated.c & link against ld -r / objcopy sealed .o files
"$HOST" "$SRC_DIR/examples/isolation/conflict.lua" --plugin-dir "$PLUGINS" --emit-rtos-c "$TMP_DIR/topology_generated.c"
cc -std=c99 -Wall -Wextra -I"$SRC_DIR/include" -I"$BUILD_DIR/generated" \
    "$TMP_DIR/topology_generated.c" "$RTOS_SEALED/iso_a_sealed.o" "$RTOS_SEALED/iso_b_sealed.o" \
    -o "$TMP_DIR/rtos_firmware_sim"
if ldd "$TMP_DIR/rtos_firmware_sim" | grep -qi "lua"; then
    echo "FAIL: RTOS static binary unexpectedly linked Lua!"
    exit 1
fi
if nm -u "$TMP_DIR/rtos_firmware_sim" | grep -qw "dlopen"; then
    echo "FAIL: RTOS static binary unexpectedly references dlopen!"
    exit 1
fi
"$TMP_DIR/rtos_firmware_sim" --ticks 4 >"$TMP_DIR/iso_rtos.txt"
diff -u "$TMP_DIR/iso_dlopen.txt" "$TMP_DIR/iso_rtos.txt"
echo "PASS: RTOS Static Mode (zero dlopen, zero Lua, ld -r + objcopy sealed) matches Linux dlopen bit-for-bit!"

echo "=== 9. Fault Tolerance, Fault Injection & Privileged CAP_WIRE_TAP ==="
"$HOST" "$SRC_DIR/examples/fault_tolerance/deadline_fallback.lua" --plugin-dir "$PLUGINS" --replay --ticks 5 >"$TMP_DIR/fallback.txt"
grep -q "\[WATCHDOG\] Node 'primary' missed deadline" "$TMP_DIR/fallback.txt"
grep -q "v1 seq=4 az=99.00" "$TMP_DIR/fallback.txt"
echo "PASS: Deadline watchdog atomically switched wire to fallback plugin (az=1.00 -> 99.00)"

"$HOST" "$SRC_DIR/examples/fault_tolerance/fault_inject.lua" --plugin-dir "$PLUGINS" --replay --ticks 6 >"$TMP_DIR/fault.txt"
RECV_LINES=$(grep -c "v1 seq=" "$TMP_DIR/fault.txt")
if [ "$RECV_LINES" -ne 3 ]; then
    echo "FAIL: expected 3 received packets with drop_every=2 over 6 ticks, got $RECV_LINES"
    exit 1
fi
echo "PASS: Wire-level fault_inject(drop_every=2) dropped 3/6 packets with zero Layer 3 code changes"

"$HOST" "$SRC_DIR/examples/diagnostics/wire_tap.lua" --plugin-dir "$PLUGINS" --replay --ticks 5 >"$TMP_DIR/tap.txt"
grep -q "wire_tap_rec captured 5 packets (zero Layer 2 imports)" "$TMP_DIR/tap.txt"
echo "PASS: Privileged CAP_WIRE_TAP captured all 5 packets with zero Layer 2 contract imports"

echo "=== 10. LuaLS Stubs & End-to-End Live Threaded Demo (Lock-Free SPSC Queues) ==="
"$HOST" --gen-lua-stubs "$PLUGINS" -o "$TMP_DIR/stubs.lua"
grep -q "lidar_sim.so" "$TMP_DIR/stubs.lua"
"$HOST" "$SRC_DIR/systems/demo.lua" --plugin-dir "$PLUGINS" --ticks 5 >"$TMP_DIR/demo_out.txt" 2>&1
grep -q "Received frame #" "$TMP_DIR/demo_out.txt"
grep -q "with 8 filtered points" "$TMP_DIR/demo_out.txt"
echo "PASS: Lock-free SPSC live threaded demo & LuaLS stubs passed"

echo "=== 11. Runtime Confinement (MEM_INIT_ONLY, max_host_mb, seccomp-bpf, Ed25519) ==="
cat > "$TMP_DIR/init_only.lua" <<EOF
return {
    threads = { { id = "t", hz = 10, allow_heap = true } },
    plugins = { { id = "bad_init_only", plugin = "init_only_bad.so", thread = "t" } },
}
EOF
expect_fail "MEM_INIT_ONLY traps heap allocation during tick()" \
    "$HOST" "$TMP_DIR/init_only.lua" --plugin-dir "$PLUGINS" --replay --ticks 2
grep -q "\[MEM TRAP\]" "$TMP_DIR/out.txt"

cat > "$TMP_DIR/heap_hog.lua" <<EOF
return {
    threads = { { id = "t", hz = 10, allow_heap = true } },
    plugins = { { id = "hog", plugin = "heap_hog.so", thread = "t", budget = { max_host_mb = 1 } } },
}
EOF
expect_fail "max_host_mb triggers 80% soft warn and 100% hard limit" \
    "$HOST" "$TMP_DIR/heap_hog.lua" --plugin-dir "$PLUGINS" --replay --ticks 5
grep -q "\[MEM SOFT WARN\]" "$TMP_DIR/out.txt"
grep -q "\[MEM HARD LIMIT\]" "$TMP_DIR/out.txt"

cat > "$TMP_DIR/seccomp.lua" <<EOF
return {
    threads = { { id = "t", hz = 50, allow_heap = false } },
    plugins = { { id = "probe", plugin = "seccomp_net_probe.so", thread = "t" } },
}
EOF
"$HOST" "$TMP_DIR/seccomp.lua" --plugin-dir "$PLUGINS" --ticks 1 --seccomp >"$TMP_DIR/seccomp_out.txt" 2>&1
grep -q "\[SECCOMP\] Installed per-thread BPF filter" "$TMP_DIR/seccomp_out.txt"
grep -q "seccomp blocked raw socket syscall with EPERM" "$TMP_DIR/seccomp_out.txt"
echo "PASS: Per-thread seccomp-bpf blocked unauthorized raw socket syscall with EPERM"

if command -v openssl >/dev/null 2>&1; then
    openssl genpkey -algorithm ED25519 -out "$TMP_DIR/ed25519_priv.pem" 2>/dev/null
    openssl pkey -in "$TMP_DIR/ed25519_priv.pem" -pubout -out "$TMP_DIR/ed25519_pub.pem" 2>/dev/null
    cp "$PLUGINS/integrator_v1.so" "$TMP_DIR/signed_integ.so"
    rm -f "$TMP_DIR/signed_integ.so.sig"
    cat > "$TMP_DIR/signed.lua" <<EOF
return {
    threads = { { id = "t", hz = 50, allow_heap = false } },
    plugins = { { id = "integ", plugin = "signed_integ.so", thread = "t" } },
}
EOF
    expect_fail "Ed25519 gatekeeper rejects unsigned plugin pre-dlopen" \
        "$HOST" "$TMP_DIR/signed.lua" --plugin-dir "$TMP_DIR" --verify-sig-key "$TMP_DIR/ed25519_pub.pem" --validate-only
    "$HOST" --sign-plugin "$TMP_DIR/ed25519_priv.pem" "$TMP_DIR/signed_integ.so" >/dev/null
    "$HOST" "$TMP_DIR/signed.lua" --plugin-dir "$TMP_DIR" --verify-sig-key "$TMP_DIR/ed25519_pub.pem" --validate-only >/dev/null
    echo "PASS: Ed25519 CI signature verification passed pre-dlopen"
fi

echo "=== 12. Interface-First 2D Robot, Layer 1.5 Primitives, Self-Describing .ccclg & FreeRTOS/Zephyr ==="
"$HOST" "$SRC_DIR/examples/robot_service/robot_service.lua" --plugin-dir "$PLUGINS" --replay --ticks 6 \
    --record-log "$TMP_DIR/robot_svc.ccclg" >"$TMP_DIR/robot_dlopen.txt"
grep -q "odom seq=6 pos=" "$TMP_DIR/robot_dlopen.txt"

"$HOST" "$SRC_DIR/examples/robot_service/robot_service.lua" --plugin-dir "$PLUGINS" --ticks 5 >"$TMP_DIR/robot_live.txt"
grep -q "odom seq=" "$TMP_DIR/robot_live.txt"

python3 "$SRC_DIR/tools/ccclg_decode.py" "$TMP_DIR/robot_svc.ccclg" >"$TMP_DIR/robot_decoded.txt"
grep -q "CCCL v2: 1 schema(s), 6 packet(s)" "$TMP_DIR/robot_decoded.txt"
grep -q "RobotState@v1 RobotOdom" "$TMP_DIR/robot_decoded.txt"
grep -q "'orient': {'w':" "$TMP_DIR/robot_decoded.txt"
echo "PASS: Interface-first 2D robot + cross-thread tx/rx bridge + self-describing .ccclg v2 decoded cleanly"

ROBOT_SEALED=(
    "$RTOS_SEALED/sim_sensor_svc_sealed.o"
    "$RTOS_SEALED/waypoint_ctrl_svc_sealed.o"
    "$RTOS_SEALED/motor_actuator_svc_sealed.o"
    "$RTOS_SEALED/control_loop_sealed.o"
    "$RTOS_SEALED/robot_state_tx_sealed.o"
    "$RTOS_SEALED/robot_state_rx_sealed.o"
    "$RTOS_SEALED/telemetry_logger_sealed.o"
)

# FreeRTOS static task generation (xTaskCreateStatic)
"$HOST" "$SRC_DIR/examples/robot_service/robot_service.lua" --plugin-dir "$PLUGINS" \
    --emit-rtos-c "$TMP_DIR/robot_freertos.c" --rtos-target freertos >/dev/null
grep -q "xTaskCreateStatic" "$TMP_DIR/robot_freertos.c"
cc -std=c99 -Wall -Wextra -Werror -I"$SRC_DIR/include" -I"$BUILD_DIR/generated" \
    -I"$SRC_DIR/examples/rtos_targets/freertos" \
    "$TMP_DIR/robot_freertos.c" "$SRC_DIR/examples/rtos_targets/freertos/freertos_shim.c" \
    "${ROBOT_SEALED[@]}" -lm -o "$TMP_DIR/robot_freertos_fw"
"$TMP_DIR/robot_freertos_fw" --ticks 6 >"$TMP_DIR/robot_freertos.txt"
diff -u "$TMP_DIR/robot_dlopen.txt" "$TMP_DIR/robot_freertos.txt"
echo "PASS: FreeRTOS xTaskCreateStatic firmware matches Linux dlopen bit-for-bit"

# Zephyr static thread generation (K_THREAD_DEFINE)
"$HOST" "$SRC_DIR/examples/robot_service/robot_service.lua" --plugin-dir "$PLUGINS" \
    --emit-rtos-c "$TMP_DIR/robot_zephyr.c" --rtos-target zephyr >/dev/null
grep -q "K_THREAD_DEFINE" "$TMP_DIR/robot_zephyr.c"
cc -std=c99 -Wall -Wextra -Werror -I"$SRC_DIR/include" -I"$BUILD_DIR/generated" \
    -I"$SRC_DIR/examples/rtos_targets/zephyr" \
    "$TMP_DIR/robot_zephyr.c" "$SRC_DIR/examples/rtos_targets/zephyr/zephyr_shim.c" \
    "${ROBOT_SEALED[@]}" -lm -o "$TMP_DIR/robot_zephyr_fw"
"$TMP_DIR/robot_zephyr_fw" --ticks 6 >"$TMP_DIR/robot_zephyr.txt"
diff -u "$TMP_DIR/robot_dlopen.txt" "$TMP_DIR/robot_zephyr.txt"
echo "PASS: Zephyr K_THREAD_DEFINE firmware matches Linux dlopen bit-for-bit"

echo "=== 13. Standalone Installable Core SDK (find_package(ccc)) ==="
SDK_PREFIX="$TMP_DIR/sdk_install"
EXT_BUILD="$TMP_DIR/ext_build"
rm -rf "$SDK_PREFIX" "$EXT_BUILD"
cmake --install "$BUILD_DIR" --prefix "$SDK_PREFIX" >/dev/null
cmake -S "$SRC_DIR/examples/external_pkg" -B "$EXT_BUILD" -DCMAKE_PREFIX_PATH="$SDK_PREFIX" >/dev/null
cmake --build "$EXT_BUILD" >/dev/null
"$SDK_PREFIX/bin/ccc_host" "$SRC_DIR/examples/external_pkg/system.lua" \
    --plugin-dir "$EXT_BUILD/plugins" \
    --contracts-lock "$SRC_DIR/examples/external_pkg/contracts/contracts.lock" \
    --replay --ticks 3 >"$TMP_DIR/ext_out.txt"
grep -q "external_pkg ping seq=3" "$TMP_DIR/ext_out.txt"
echo "PASS: Standalone installed Core SDK (find_package(ccc)) built & ran external package!"

echo "=== 14. Real-Time Safety (PREEMPT_RT, Lock-Free RT Log, Overflow Policies, Metrics, Ordered Shutdown) ==="
# 14a. Queue overflow policy: drop_newest (depth=2, burst=4 -> keeps seq 1,2 and drops 3,4)
"$HOST" "$SRC_DIR/examples/realtime/overflow_drop.lua" --plugin-dir "$PLUGINS" \
    --replay --ticks 1 --metrics >"$TMP_DIR/ov_drop.txt"
grep -q "recv seq=1" "$TMP_DIR/ov_drop.txt"
grep -q "recv seq=2" "$TMP_DIR/ov_drop.txt"
! grep -q "recv seq=3" "$TMP_DIR/ov_drop.txt"
grep -q "policy=drop_newest pushed=2 dropped=2" "$TMP_DIR/ov_drop.txt"
echo "PASS: Queue overflow policy 'drop_newest' preserved oldest frames and counted drops"

# 14b. Queue overflow policy: overwrite_oldest (depth=2, burst=4 -> keeps latest seq 3,4)
"$HOST" "$SRC_DIR/examples/realtime/overflow_latest.lua" --plugin-dir "$PLUGINS" \
    --replay --ticks 1 --metrics >"$TMP_DIR/ov_latest.txt"
! grep -q "recv seq=1" "$TMP_DIR/ov_latest.txt"
! grep -q "recv seq=2" "$TMP_DIR/ov_latest.txt"
grep -q "recv seq=3" "$TMP_DIR/ov_latest.txt"
grep -q "recv seq=4" "$TMP_DIR/ov_latest.txt"
grep -q "policy=overwrite_oldest pushed=4 dropped=2" "$TMP_DIR/ov_latest.txt"
echo "PASS: Queue overflow policy 'overwrite_oldest' retained latest frames lock-free"

# 14c. Live threaded PREEMPT_RT hooks, lock-free RT log writer, zero-alloc metrics & wave-ordered shutdown
"$HOST" "$SRC_DIR/examples/realtime/rt_pipeline.lua" --plugin-dir "$PLUGINS" \
    --rt --metrics --ticks 5 >"$TMP_DIR/rt_live.txt"
grep -q "\[RT\]" "$TMP_DIR/rt_live.txt"
grep -q "Thread 'prod_rt' pinned to CPU 0" "$TMP_DIR/rt_live.txt"
grep -q "shutdown_order: burst_sub total_recv=5" "$TMP_DIR/rt_live.txt"
grep -q "shutdown_order: burst_pub total_sent=5" "$TMP_DIR/rt_live.txt"
# Verify reverse-topological shutdown order: burst_sub shuts down before burst_pub
SUB_LINE=$(grep -n "shutdown_order: burst_sub" "$TMP_DIR/rt_live.txt" | head -n1 | cut -d: -f1)
PUB_LINE=$(grep -n "shutdown_order: burst_pub" "$TMP_DIR/rt_live.txt" | head -n1 | cut -d: -f1)
if [ "$SUB_LINE" -ge "$PUB_LINE" ]; then
    echo "FAIL: Expected burst_sub to shut down before burst_pub (sub=$SUB_LINE, pub=$PUB_LINE)"
    exit 1
fi
grep -q "\[METRICS\] thread=prod_rt ticks=5 overruns=" "$TMP_DIR/rt_live.txt"
grep -q "\[METRICS\] node=pub ticks=5 min_us=.* p99_us=.* max_us=.* deadline_misses=0" "$TMP_DIR/rt_live.txt"
grep -q "\[METRICS\] wire=pub.imu_out->sub.imu_in policy=drop_newest pushed=5 dropped=0" "$TMP_DIR/rt_live.txt"
echo "PASS: PREEMPT_RT hooks, lock-free RT logger, --metrics & wave-ordered safe shutdown passed!"

echo "=== 15. Self-Contained .blackbox Crash Bundles & Offline Deterministic Replay ==="
# 15a. Single-file .blackbox round-trip with Boundary Replay (snapshot + last N ticks + Lua + plugin hashes)
"$HOST" "$SRC_DIR/examples/replay/boundary_replay.lua" --plugin-dir "$PLUGINS" \
    --replay --seed 77 --ticks 8 --blackbox-window 4 \
    --blackbox "$TMP_DIR/roundtrip.blackbox" >"$TMP_DIR/bb_orig.txt"
"$HOST" --replay-blackbox "$TMP_DIR/roundtrip.blackbox" --plugin-dir "$PLUGINS" >"$TMP_DIR/bb_replay.txt"
grep -q "\[BLACKBOX\] Replaying .*base_tick=5, trigger_tick=8" "$TMP_DIR/bb_replay.txt"
grep "\[ctrl\]" "$TMP_DIR/bb_orig.txt" | tail -n 3 >"$TMP_DIR/bb_orig_tail.txt"
grep "\[ctrl\]" "$TMP_DIR/bb_replay.txt" >"$TMP_DIR/bb_replay_ctrl.txt"
diff -u "$TMP_DIR/bb_orig_tail.txt" "$TMP_DIR/bb_replay_ctrl.txt"
echo "PASS: Single-file .blackbox round-trip (Boundary Replay + embedded Lua + snapshot) matched bit-for-bit!"

# 15b. Async-signal-safe SIGSEGV crash dump -> offline reproduction
set +e
"$HOST" "$SRC_DIR/examples/blackbox/crash_demo.lua" --plugin-dir "$PLUGINS" \
    --replay --ticks 10 --blackbox-window 4 \
    --blackbox "$TMP_DIR/segv.blackbox" >"$TMP_DIR/bb_crash_out.txt" 2>"$TMP_DIR/bb_crash_err.txt"
CRASH_RC=$?
set -e
if [ "$CRASH_RC" -ne 139 ]; then
    echo "FAIL: Expected SIGSEGV exit code 139, got $CRASH_RC"
    cat "$TMP_DIR/bb_crash_err.txt"
    exit 1
fi
grep -q "\[BLACKBOX\] Async-signal-safe crash bundle written" "$TMP_DIR/bb_crash_err.txt"
"$HOST" --replay-blackbox "$TMP_DIR/segv.blackbox" --plugin-dir "$PLUGINS" >"$TMP_DIR/bb_segv_replay.txt"
grep -q "sig=11, base_tick=2, trigger_tick=5" "$TMP_DIR/bb_segv_replay.txt"
grep -q "tick=5 acc=150" "$TMP_DIR/bb_segv_replay.txt"
echo "PASS: Async-signal-safe SIGSEGV .blackbox crash dump reproduced pre-crash state bit-for-bit!"

# 15c. Plugin SHA-256 tamper rejection on --replay-blackbox
TAMPER_DIR="$TMP_DIR/tamper_plugins"
mkdir -p "$TAMPER_DIR"
cp "$PLUGINS/integrator_v1.so" "$TAMPER_DIR/crash_node.so"
expect_fail "Blackbox replay rejects tampered/mismatched plugin SHA-256" \
    "$HOST" --replay-blackbox "$TMP_DIR/segv.blackbox" --plugin-dir "$TAMPER_DIR"

echo "=== 16. Multi-Method Push Bridge, Latest-Snapshot Pull Bridge & Layer 4 wire_async Sugar ==="
# 16a. Multi-method push bridge (tagged-union POD envelope + switch dispatch via wire_async)
"$HOST" "$SRC_DIR/examples/bridges/multi_push_bridge.lua" --plugin-dir "$PLUGINS" \
    --replay --ticks 4 >"$TMP_DIR/multi_push.txt"
grep -q "set_velocity seq=3 lin=4.50 ang=0.25" "$TMP_DIR/multi_push.txt"
grep -q "set_led seq=3 rgb=(30,200,50)" "$TMP_DIR/multi_push.txt"
echo "PASS: Multi-method push bridge dispatched both set_velocity & set_led via wire_async!"

# 16b. Latest-snapshot pull bridge (ISensor2D::sample mut out-param across threads via wire_async mode='pull')
"$HOST" "$SRC_DIR/examples/bridges/pull_bridge.lua" --plugin-dir "$PLUGINS" \
    --replay --ticks 6 --metrics >"$TMP_DIR/pull_bridge.txt"
grep -q "policy=overwrite_oldest pushed=6" "$TMP_DIR/pull_bridge.txt"
grep -q "\[logger\] odom seq=5" "$TMP_DIR/pull_bridge.txt"
echo "PASS: Latest-snapshot pull bridge (ISensor2D) & wire_async(mode='pull') ran cleanly!"

echo "=== 17. Event-Driven Blocking I/O Threads (hz = 0 + eventfd stop_fd + Async Bridge) ==="
"$HOST" "$SRC_DIR/examples/event_io/udp_event_demo.lua" --plugin-dir "$PLUGINS" \
    --duration-ms 350 --metrics >"$TMP_DIR/udp_event.txt" &
HOST_PID=$!
python3 - <<'PY'
import socket, struct, time
time.sleep(0.08)
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for seq in (1, 2, 3):
    s.sendto(struct.pack('<Iff', seq, seq * 2.5, 0.5), ('127.0.0.1', 19876))
    time.sleep(0.02)
s.close()
PY
wait "$HOST_PID"
grep -q "set_velocity seq=1 lin=2.50 ang=0.50" "$TMP_DIR/udp_event.txt"
grep -q "set_velocity seq=2 lin=5.00 ang=0.50" "$TMP_DIR/udp_event.txt"
grep -q "set_velocity seq=3 lin=7.50 ang=0.50" "$TMP_DIR/udp_event.txt"
grep -q "clean shutdown after rx_count=3" "$TMP_DIR/udp_event.txt"
echo "PASS: hz=0 blocking UDP driver + eventfd stop_fd wakeup + async bridge passed!"

echo "=== 18. Ergonomics & Architecture Features (POD Arrays, Thread Hooks, Budget Attribution, Optional Uses, Lockfile CLI) ==="
# 18a. Fixed-size POD arrays [T; N] in ccc_idl + async tx/rx bridge generation
cat > "$TMP_DIR/scan_bundle.idl" <<'EOF'
contract ScanBundle @ v1 {
    opaque ScanSinkHandle;
    data RaySample {
        range_m: f32;
        intensity: f32;
    }
    data LidarScan {
        rays: [RaySample; 16];
        count: u32;
    }
    interface IScanSink {
        fn on_scan(self: ScanSinkHandle, scan: LidarScan) -> bool;
    }
}
EOF
cat > "$TMP_DIR/bad_slice_in_data.idl" <<'EOF'
contract BadSlice @ v1 {
    data Bad {
        rays: []f32;
    }
}
EOF
expect_fail "IDL still rejects dynamic slice []T inside data struct" \
    "$IDL" "$TMP_DIR/bad_slice_in_data.idl" -o "$TMP_DIR/bad_slice.h"

"$IDL" "$TMP_DIR/scan_bundle.idl" -o "$TMP_DIR/scan_bundle.h" \
    --emit-bridge-tx "$TMP_DIR/scan_bundle_tx.cpp" \
    --emit-bridge-rx "$TMP_DIR/scan_bundle_rx.cpp" \
    --header "scan_bundle.h"
grep -q "RaySample_v1 rays\[16\];" "$TMP_DIR/scan_bundle.h"
cat > "$TMP_DIR/scan_c99.c" <<'EOF'
#include "scan_bundle.h"
int check_scan_size(void) { return (int)sizeof(LidarScan_v1); }
EOF
cc -std=c99 -Wall -Wextra -Werror -I"$TMP_DIR" -c "$TMP_DIR/scan_c99.c" -o "$TMP_DIR/scan_c99.o"
c++ -std=c++20 -shared -fPIC -fvisibility=hidden -fno-exceptions -fno-rtti \
    -Wl,--version-script="$SRC_DIR/cmake/plugin_exports.map" \
    -I"$SRC_DIR/include" -I"$BUILD_DIR/generated" -I"$TMP_DIR" \
    "$TMP_DIR/scan_bundle_tx.cpp" -o "$TMP_DIR/scan_bundle_tx.so"
c++ -std=c++20 -shared -fPIC -fvisibility=hidden -fno-exceptions -fno-rtti \
    -Wl,--version-script="$SRC_DIR/cmake/plugin_exports.map" \
    -I"$SRC_DIR/include" -I"$BUILD_DIR/generated" -I"$TMP_DIR" \
    "$TMP_DIR/scan_bundle_rx.cpp" -o "$TMP_DIR/scan_bundle_rx.so"
echo "PASS: Fixed-size POD array [T; N] compiled to C99 struct + valid tx/rx async bridges!"

# 18b. ccc_idl --print-hash & --update-lock
HASH_LINE=$("$IDL" --print-hash "$TMP_DIR/scan_bundle.idl")
echo "$HASH_LINE" | grep -Eq '^ScanBundle v1 [0-9a-f]{64}$'
"$IDL" --update-lock "$TMP_DIR/test_contracts.lock" "$TMP_DIR/scan_bundle.idl" "$SRC_DIR/contracts/imu_v1.idl"
"$IDL" "$TMP_DIR/scan_bundle.idl" -o "$TMP_DIR/scan_bundle_verified.h" --lock "$TMP_DIR/test_contracts.lock"
sed 's/\[RaySample; 16\]/[RaySample; 32]/' "$TMP_DIR/scan_bundle.idl" > "$TMP_DIR/scan_bundle_mut.idl"
expect_fail "ccc_idl --lock rejects mutation against --update-lock generated lockfile" \
    "$IDL" "$TMP_DIR/scan_bundle_mut.idl" -o "$TMP_DIR/scan_bundle_mut.h" --lock "$TMP_DIR/test_contracts.lock"
"$IDL" --update-lock "$TMP_DIR/test_contracts.lock" "$TMP_DIR/scan_bundle_mut.idl"
"$IDL" "$TMP_DIR/scan_bundle_mut.idl" -o "$TMP_DIR/scan_bundle_mut.h" --lock "$TMP_DIR/test_contracts.lock"
grep -q "^Imu " "$TMP_DIR/test_contracts.lock"
echo "PASS: ccc_idl --print-hash and --update-lock authored and updated contracts.lock cleanly!"

# 18c. Worker-thread lifecycle hooks (on_thread_start / on_thread_stop) + ccc::uses_optional
cat > "$TMP_DIR/thread_opt_plugin.cpp" <<'EOF'
#include "ccc/plugin_cpp.hpp"
#include "robot_cmd.h"
#include <cstdio>

using namespace robot_cmd::v1;

static thread_local int g_tl_marker = 0;

struct ThreadOptPlugin {
    static constexpr const char* kName = "thread_opt_plugin";
    static constexpr CccMemoryTier kTier = CCC_MEM_STATIC_ONLY;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::uses_optional("opt_cmd", ROBOT_CMD_V1_CONTRACT_REF)
        );
    }

    IRobotCmdClient opt_cmd;
    uint32_t seq = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        g_tl_marker = 100;
        opt_cmd = ctx.use<IRobotCmdClient>("opt_cmd");
        ctx.info("init done");
        return true;
    }

    bool on_thread_start(ccc::Context& ctx) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "on_thread_start tl_was=%d", g_tl_marker);
        ctx.info(buf);
        g_tl_marker = 42;
        return true;
    }

    void tick(ccc::Context& ctx) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "tick tl=%d opt_valid=%d", g_tl_marker, opt_cmd.valid() ? 1 : 0);
        ctx.info(buf);
        if (opt_cmd.valid()) {
            VelocityCmd v{++seq, 1.5f, 0.25f};
            (void)opt_cmd.set_velocity(v);
        }
    }

    void on_thread_stop(ccc::Context& ctx) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "on_thread_stop tl=%d", g_tl_marker);
        ctx.info(buf);
    }
};

CCC_REGISTER_PLUGIN(ThreadOptPlugin)
EOF
c++ -std=c++20 -shared -fPIC -fvisibility=hidden -fno-exceptions -fno-rtti \
    -Wl,--version-script="$SRC_DIR/cmake/plugin_exports.map" \
    -I"$SRC_DIR/include" -I"$BUILD_DIR/generated" -I"$BUILD_DIR/generated/contracts" \
    "$TMP_DIR/thread_opt_plugin.cpp" -o "$TMP_DIR/thread_opt_plugin.so"
cp "$PLUGINS/cmd_receiver.so" "$TMP_DIR/cmd_receiver.so"

cat > "$TMP_DIR/opt_unwired.lua" <<'EOF'
return {
    threads = { { id = "worker", hz = 200, allow_heap = false } },
    plugins = { { id = "p", plugin = "thread_opt_plugin.so", thread = "worker" } },
}
EOF
"$HOST" "$TMP_DIR/opt_unwired.lua" --plugin-dir "$TMP_DIR" --ticks 2 >"$TMP_DIR/opt_unwired.txt"
grep -q "on_thread_start tl_was=0" "$TMP_DIR/opt_unwired.txt"
grep -q "tick tl=42 opt_valid=0" "$TMP_DIR/opt_unwired.txt"
grep -q "on_thread_stop tl=42" "$TMP_DIR/opt_unwired.txt"

"$HOST" "$TMP_DIR/opt_unwired.lua" --plugin-dir "$TMP_DIR" --replay --ticks 2 >"$TMP_DIR/opt_replay.txt"
grep -q "on_thread_start tl_was=100" "$TMP_DIR/opt_replay.txt"
grep -q "tick tl=42 opt_valid=0" "$TMP_DIR/opt_replay.txt"
grep -q "on_thread_stop tl=42" "$TMP_DIR/opt_replay.txt"

cat > "$TMP_DIR/opt_wired.lua" <<'EOF'
return {
    threads = { { id = "worker", hz = 200, allow_heap = false } },
    plugins = {
        { id = "recv", plugin = "cmd_receiver.so", thread = "worker" },
        { id = "p",    plugin = "thread_opt_plugin.so", thread = "worker" },
    },
    wires = {
        { from = "recv.cmd", to = "p.opt_cmd" },
    },
}
EOF
"$HOST" "$TMP_DIR/opt_wired.lua" --plugin-dir "$TMP_DIR" --ticks 2 >"$TMP_DIR/opt_wired.txt"
grep -q "tick tl=42 opt_valid=1" "$TMP_DIR/opt_wired.txt"
grep -q "set_velocity seq=1 lin=1.50 ang=0.25" "$TMP_DIR/opt_wired.txt"
echo "PASS: on_thread_start/on_thread_stop worker-thread hooks and ccc::uses_optional passed!"

# 18d. Memory budget attribution across `provides` boundaries (async bridge rx -> heap sink)
cat > "$TMP_DIR/budget_sink.cpp" <<'EOF'
#include "ccc/plugin_cpp.hpp"
#include "robot_cmd.h"
#include <cstdlib>
#include <cstring>
#include <cstdio>

using namespace robot_cmd::v1;

struct BudgetSink {
    static constexpr const char* kName = "budget_sink";
    static constexpr CccMemoryTier kTier = CCC_MEM_USES_HEAP;

    static constexpr auto interfaces() {
        return ccc::interfaces(
            ccc::provides("cmd_in", ROBOT_CMD_V1_CONTRACT_REF)
        );
    }

    void* big_buf = nullptr;
    uint32_t rx_count = 0;

    bool init(ccc::Context& ctx, ccc::Config&) {
        return ctx.provide<IRobotCmd>("cmd_in", this);
    }

    bool set_velocity(VelocityCmd cmd) {
        (void)cmd;
        ++rx_count;
        if (!big_buf) {
            constexpr size_t kBytes = 20u * 1024u * 1024u; // 20 MB > default 16 MB bridge budget
            big_buf = std::malloc(kBytes);
            if (!big_buf) return false;
            std::memset(big_buf, 0x5A, 4096);
        }
        return true;
    }

    bool set_led(LedCmd cmd) { (void)cmd; return true; }

    void shutdown(ccc::Context& ctx) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "budget_sink shutdown rx=%u allocated=%d",
                      rx_count, big_buf ? 1 : 0);
        ctx.info(buf);
        if (big_buf) {
            std::free(big_buf);
            big_buf = nullptr;
        }
    }
};

CCC_REGISTER_PLUGIN(BudgetSink)
EOF
c++ -std=c++20 -shared -fPIC -fvisibility=hidden -fno-exceptions -fno-rtti \
    -Wl,--version-script="$SRC_DIR/cmake/plugin_exports.map" \
    -I"$SRC_DIR/include" -I"$BUILD_DIR/generated" -I"$BUILD_DIR/generated/contracts" \
    "$TMP_DIR/budget_sink.cpp" -o "$TMP_DIR/budget_sink.so"
cp "$PLUGINS/cmd_sender.so" "$TMP_DIR/cmd_sender.so"
cp "$PLUGINS/robot_cmd_tx.so" "$TMP_DIR/robot_cmd_tx.so"
cp "$PLUGINS/robot_cmd_rx.so" "$TMP_DIR/robot_cmd_rx.so"

cat > "$TMP_DIR/budget_pass.lua" <<'EOF'
return {
    threads = {
        { id = "t_tx", hz = 200, allow_heap = false },
        { id = "t_rx", hz = 200, allow_heap = true },
    },
    plugins = {
        { id = "sender", plugin = "cmd_sender.so", thread = "t_tx" },
        { id = "sink",   plugin = "budget_sink.so", thread = "t_rx", budget = { max_host_mb = 64 } },
    },
    wires = {
        { from = "sink.cmd_in", to = "sender.cmd", bridge = "robot_cmd", queue_depth = 16 },
    },
}
EOF
"$HOST" "$TMP_DIR/budget_pass.lua" --plugin-dir "$TMP_DIR" --replay --ticks 3 >"$TMP_DIR/budget_pass.txt"
grep -Eq "budget_sink shutdown rx=[1-9][0-9]* allocated=1" "$TMP_DIR/budget_pass.txt"

cat > "$TMP_DIR/budget_fail.lua" <<'EOF'
return {
    threads = {
        { id = "t_tx", hz = 200, allow_heap = false },
        { id = "t_rx", hz = 200, allow_heap = true },
    },
    plugins = {
        { id = "sender", plugin = "cmd_sender.so", thread = "t_tx" },
        { id = "sink",   plugin = "budget_sink.so", thread = "t_rx", budget = { max_host_mb = 8 } },
    },
    wires = {
        { from = "sink.cmd_in", to = "sender.cmd", bridge = "robot_cmd", queue_depth = 16 },
    },
}
EOF
expect_fail "Sink callback exceeding its own max_host_mb=8 via async bridge is attributed to sink" \
    "$HOST" "$TMP_DIR/budget_fail.lua" --plugin-dir "$TMP_DIR" --replay --ticks 3
grep -q "\[MEM HARD LIMIT\] Node 'sink'" "$TMP_DIR/out.txt"
echo "PASS: Memory budget attribution across provides boundaries (including async *_rx bridge) passed!"

# ----------------------------------------------------------------------------
# 19. Live Shadow Mode (Ghost Node) + Shadow Capability Guardrail
# ----------------------------------------------------------------------------
echo "[19/20] Testing Live Shadow Mode (Ghost Node) & capability isolation..."
"$HOST" "$SRC_DIR/examples/shadow_mode/shadow_mode.lua" \
    --plugin-dir "$PLUGINS" --replay --ticks 5 >"$TMP_DIR/shadow_out.txt"
grep -q "\[SHADOW\] Ghost node 'ctrl_v2' active" "$TMP_DIR/shadow_out.txt"
grep -q "SHADOW_DIFF seq=1 live=0.20 shadow=0.20 delta=0.00 OK" "$TMP_DIR/shadow_out.txt"
grep -q "SHADOW_DIFF seq=3 live=0.60 shadow=0.60 delta=0.00 OK" "$TMP_DIR/shadow_out.txt"
grep -q "SHADOW_DIFF seq=4 live=0.80 shadow=1.30 delta=0.50 EXCEEDED" "$TMP_DIR/shadow_out.txt"
# Actuator receives only live v1 (az=0.80 at seq=4, never shadow v2's 1.30)
grep -q "v1 seq=4 az=0.80" "$TMP_DIR/shadow_out.txt"
! grep -q "v1 seq=4 az=1.30" "$TMP_DIR/shadow_out.txt"

expect_fail "Shadow/ghost node with CAP_DEVICE_IO rejected at boot" \
    "$HOST" "$SRC_DIR/tests/bad_systems/shadow_with_io_cap.lua" --plugin-dir "$PLUGINS" --validate-only
grep -q "Shadow mode violation" "$TMP_DIR/out.txt"
echo "PASS: Live Shadow Mode (Ghost Node) & capability isolation passed!"

# ----------------------------------------------------------------------------
# 20. Conditional Wire Breakpoint (break_if)
# ----------------------------------------------------------------------------
echo "[20/20] Testing conditional wire breakpoint (break_if)..."
"$HOST" "$SRC_DIR/examples/diagnostics/break_if.lua" \
    --plugin-dir "$PLUGINS" --replay --ticks 10 >"$TMP_DIR/break_out.txt"
grep -q "\[BREAKPOINT\] Triggered on prod.imu_out at tick=4 " "$TMP_DIR/break_out.txt"
grep -q "ax=0.4000 >= 0.3500" "$TMP_DIR/break_out.txt"
grep -q "\[BREAKPOINT\] Frozen port payload (" "$TMP_DIR/break_out.txt"
grep -q "\[BREAKPOINT\] Frozen arena state:" "$TMP_DIR/break_out.txt"
# Virtual clock froze before cons ran on tick 4 and before ticks 5..10
grep -q "v1 seq=3 az=9.81" "$TMP_DIR/break_out.txt"
! grep -q "v1 seq=4 " "$TMP_DIR/break_out.txt"
! grep -q "v1 seq=5 " "$TMP_DIR/break_out.txt"

# Also verify optional frozen snapshot dump on breakpoint
cat > "$TMP_DIR/break_dump.lua" <<EOF
return {
    threads = {
        { id = "sim", hz = 50, allow_heap = false, deterministic = true },
    },
    plugins = {
        { id = "prod", plugin = "imu_prod_v1.so", thread = "sim" },
        { id = "cons", plugin = "imu_cons_v1.so", thread = "sim" },
    },
    wires = {
        { "prod.imu_out", "cons.imu_in" },
    },
    break_if = {
        { "prod.imu_out", field = "seq", op = "==", value = 3, dump = "$TMP_DIR/frozen.snap" },
    },
}
EOF
"$HOST" "$TMP_DIR/break_dump.lua" --plugin-dir "$PLUGINS" --replay --ticks 10 >"$TMP_DIR/break_dump_out.txt"
grep -q "\[BREAKPOINT\] Triggered on prod.imu_out at tick=3 " "$TMP_DIR/break_dump_out.txt"
grep -q "\[BREAKPOINT\] Saved frozen snapshot to $TMP_DIR/frozen.snap" "$TMP_DIR/break_dump_out.txt"
test -s "$TMP_DIR/frozen.snap"
echo "PASS: Conditional wire breakpoint (break_if) passed!"

echo "PASS: All 20 test groups passed!"
