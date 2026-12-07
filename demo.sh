#!/usr/bin/env bash
# One-command demo: broker, simulator, emulated modem / ESP32 / 20 LoRa nodes, dashboard section 0.
set -eu
cd "$(dirname "$0")"
[ -f cubemx/gateway/Release/gateway.elf ] || tools/build.sh
PY=.venv/bin/python; [ -x "$PY" ] || PY=python3
exec "$PY" tools/demo.py "$@"
