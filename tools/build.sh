#!/usr/bin/env bash
set -u
cd "$(dirname "$0")/.."
L=build/logs/build; mkdir -p "$L"
fail() { echo "BUILD FAIL: $*"; exit 1; }
cmake -S tests/host -B build/host -DCMAKE_BUILD_TYPE=Debug > "$L/host_cmake.log" 2>&1 || fail "host tests cmake"
cmake --build build/host > "$L/host_build.log" 2>&1 || { tail -20 "$L/host_build.log"; fail "host tests build"; }
ctest --test-dir build/host --output-on-failure > "$L/host_tests.log" 2>&1 || { cat "$L/host_tests.log"; fail "host unit tests"; }
grep -E 'tests passed' "$L/host_tests.log"
rm -f cubemx/gateway/Release/gateway.elf   # a failed build must not leave an old one
W=$(mktemp -d)
timeout 600 /opt/stm32cubeide/headless-build.sh -data "$W" -import cubemx/gateway -build gateway/Release > "$L/build.log" 2>&1
rm -rf "$W"
[ -f cubemx/gateway/Release/gateway.elf ] && ! grep -q 'Build Failed' "$L/build.log" && grep -q 'Build Finished. 0 errors, 0 warnings' "$L/build.log" || { grep -E 'error|warning' "$L/build.log" | head -20; fail "build not clean"; }
grep -A1 'text' "$L/build.log" | tail -1
# what this firmware was built from, so that tests/run_all.sh can tell whether it is out of date
tools/source_hash.sh > cubemx/gateway/Release/gateway.srchash
echo "BUILD PASS"
