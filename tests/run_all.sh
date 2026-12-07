#!/usr/bin/env bash
set -u -o pipefail
cd "$(dirname "$0")/.."
PY=.venv/bin/python; [ -x "$PY" ] || PY=python3
L=build/test-logs; rm -rf "$L"; mkdir -p "$L"
failed=()

# Left-over simulators or brokers, or firmware older than its sources, would make the results meaningless.
"$PY" -c 'import sys; sys.path.insert(0, "tests"); import ports; ports.require_free(ports.ALL_PORTS)' || exit 2
ELF=cubemx/gateway/Release/gateway.elf
[ -f "$ELF" ] || { echo "no firmware: run tools/build.sh first"; exit 2; }
# same sources as at the last tools/build.sh, or (built from the CubeIDE window) no source newer than the firmware
newer=$(find cubemx/gateway/App cubemx/gateway/Src cubemx/gateway/Inc -name '*.[ch]' -newer "$ELF" | head -3)
[ "$(tools/source_hash.sh)" = "$(cat "${ELF%.elf}.srchash" 2>/dev/null)" ] || [ -z "$newer" ] || { echo "the firmware is older than these sources: run tools/build.sh first"; echo "$newer"; exit 2; }

echo "== host unit tests"
if cmake -S tests/host -B build/host > "$L/host.log" 2>&1 && cmake --build build/host >> "$L/host.log" 2>&1 &&
   ctest --test-dir build/host --output-on-failure >> "$L/host.log" 2>&1; then
  grep 'tests passed' "$L/host.log"
else
  tail -30 "$L/host.log"; failed+=("host unit tests")
fi

for a in "$@"; do [ -f "tests/system/test_$a.py" ] || { echo "no such test: $a"; exit 2; }; done
if [ $# -gt 0 ]; then tests=(); for a in "$@"; do tests+=("tests/system/test_$a.py"); done
else tests=(tests/system/test_*.py); fi
for t in "${tests[@]}"; do
  echo "== $t"
  log=$L/$(basename "$t" .py).log
  timeout 900 "$PY" "$t" > "$log" 2>&1
  rc=$?
  last=$(tail -1 "$log")
  echo "$last"
  # a pass needs exit status 0 AND a final "N/N checks passed" with the two numbers equal and not zero
  if [ $rc != 0 ] || ! [[ $last =~ ^([1-9][0-9]*)/([0-9]+)\ checks\ passed ]] || [ "${BASH_REMATCH[1]}" != "${BASH_REMATCH[2]}" ]; then
    failed+=("$t (exit $rc, log $log)")
    grep -E '^FAIL|Error' "$log" | head -8
  fi
done

if [ ${#failed[@]} = 0 ]; then echo "ALL TESTS PASSED"; exit 0; fi
echo "SOME TESTS FAILED:"; printf '  %s\n' "${failed[@]}"; exit 1
