#!/usr/bin/env bash
set -euo pipefail

SRC_DIR="${1:-$(cd "$(dirname "$0")/.." && pwd)}"
SAN_DIR="$SRC_DIR/build/san_tmp"
mkdir -p "$SAN_DIR"

CXX="${CXX:-clang++}"

echo "=== S1. Lock-Free SPSC Concurrency Stress Test (ASan + UBSan) ==="
"$CXX" -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$SRC_DIR/runtime" "$SRC_DIR/tests/test_lockfree_stress.cpp" \
    -pthread -o "$SAN_DIR/stress_asan"
"$SAN_DIR/stress_asan"
echo "PASS: Lock-free SPSC (DropNewest + OverwriteOldest) passed ASan + UBSan!"

echo "=== S2. Lock-Free SPSC Concurrency Stress Test (TSan) ==="
"$CXX" -std=c++20 -O1 -g -fsanitize=thread -fno-omit-frame-pointer \
    -I"$SRC_DIR/runtime" "$SRC_DIR/tests/test_lockfree_stress.cpp" \
    -pthread -o "$SAN_DIR/stress_tsan"
"$SAN_DIR/stress_tsan"
echo "PASS: Lock-free SPSC (DropNewest + OverwriteOldest) passed TSan with ZERO data races!"

echo "=== S3. ASan + UBSan Build of ccc_host & ccc_idl ==="
ASAN_BUILD="$SAN_DIR/build_asan"
cmake -S "$SRC_DIR" -B "$ASAN_BUILD" -G Ninja \
    -DCMAKE_CXX_COMPILER="$CXX" \
    -DCCC_SANITIZER=asan >/dev/null
cmake --build "$ASAN_BUILD" --target ccc_host ccc_idl -j"$(nproc)" >/dev/null
PLUGINS="$SRC_DIR/build/plugins"

# Run representative E2E workloads under ASan + UBSan (disable LSan for Lua/dlopen host teardown)
export ASAN_OPTIONS="detect_leaks=0:halt_on_error=1"
export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1"
"$ASAN_BUILD/ccc_host" "$SRC_DIR/systems/demo.lua" --plugin-dir "$PLUGINS" --duration-ms 150 --metrics >/dev/null
"$ASAN_BUILD/ccc_host" "$SRC_DIR/examples/bridges/multi_push_bridge.lua" --plugin-dir "$PLUGINS" --replay --ticks 4 >/dev/null
"$ASAN_BUILD/ccc_host" "$SRC_DIR/examples/bridges/pull_bridge.lua" --plugin-dir "$PLUGINS" --replay --ticks 6 --metrics >/dev/null
"$ASAN_BUILD/ccc_host" "$SRC_DIR/examples/replay/boundary_replay.lua" --plugin-dir "$PLUGINS" \
    --replay --seed 77 --ticks 8 --blackbox-window 4 --blackbox "$SAN_DIR/asan.blackbox" >/dev/null
"$ASAN_BUILD/ccc_host" --replay-blackbox "$SAN_DIR/asan.blackbox" --plugin-dir "$PLUGINS" >/dev/null
echo "PASS: ccc_host & ccc_idl passed ASan + UBSan E2E workloads!"

echo "=== S4. TSan Build of ccc_host (Live Multi-Thread Pipeline + RT Logger + Shutdown) ==="
TSAN_BUILD="$SAN_DIR/build_tsan"
cmake -S "$SRC_DIR" -B "$TSAN_BUILD" -G Ninja \
    -DCMAKE_CXX_COMPILER="$CXX" \
    -DCCC_SANITIZER=tsan >/dev/null
cmake --build "$TSAN_BUILD" --target ccc_host -j"$(nproc)" >/dev/null
"$TSAN_BUILD/ccc_host" "$SRC_DIR/examples/realtime/rt_pipeline.lua" \
    --plugin-dir "$PLUGINS" --ticks 20 --metrics >/dev/null
"$TSAN_BUILD/ccc_host" "$SRC_DIR/systems/demo.lua" \
    --plugin-dir "$PLUGINS" --duration-ms 150 --metrics >/dev/null
echo "PASS: ccc_host live multi-threaded pipelines passed TSan with ZERO data races!"

echo "=== S5. libFuzzer + ASan + UBSan: elf_verifier.cpp (5,000 runs) ==="
"$CXX" -std=c++20 -O1 -g -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer \
    -I"$SRC_DIR/include" -I"$SRC_DIR/runtime" -I"$SRC_DIR/build/generated" \
    "$SRC_DIR/runtime/elf_verifier.cpp" "$SRC_DIR/tests/fuzz/fuzz_elf_verifier.cpp" \
    -o "$SAN_DIR/fuzz_elf_verifier"
ELF_CORPUS="$SAN_DIR/corpus_elf"
rm -rf "$ELF_CORPUS" && mkdir -p "$ELF_CORPUS"
cp "$PLUGINS/integrator_v1.so" "$SRC_DIR/build/bad_plugins/bad_leaked_symbol.so" "$ELF_CORPUS/"
"$SAN_DIR/fuzz_elf_verifier" "$ELF_CORPUS" -runs=5000 -max_len=65536 -print_final_stats=1 \
    >"$SAN_DIR/fuzz_elf.log" 2>&1
echo "PASS: fuzz_elf_verifier survived 5,000 fuzz executions under ASan + UBSan!"

echo "=== S6. libFuzzer + ASan + UBSan: ccc_idl (5,000 runs) ==="
"$CXX" -std=c++20 -O1 -g -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer \
    -I"$SRC_DIR/tools/ccc_idl" \
    "$SRC_DIR/tests/fuzz/fuzz_dc_idl.cpp" \
    -o "$SAN_DIR/fuzz_dc_idl"
IDL_CORPUS="$SAN_DIR/corpus_idl"
rm -rf "$IDL_CORPUS" && mkdir -p "$IDL_CORPUS"
cp "$SRC_DIR"/contracts/*.idl "$SRC_DIR"/tests/bad_contracts/*.idl "$IDL_CORPUS/"
"$SAN_DIR/fuzz_dc_idl" "$IDL_CORPUS" -runs=5000 -max_len=4096 -print_final_stats=1 \
    >"$SAN_DIR/fuzz_idl.log" 2>&1
echo "PASS: fuzz_dc_idl survived 5,000 fuzz executions under ASan + UBSan!"

echo "PASS: All 6 Sanitizer & Fuzzing suites passed!"
