#!/usr/bin/env bash
# One hash over the firmware's C sources (used by tools/build.sh and tests/run_all.sh).
cd "$(dirname "$0")/.." && find cubemx/gateway/App cubemx/gateway/Src cubemx/gateway/Inc -name '*.[ch]' -print0 |
  LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -d' ' -f1
