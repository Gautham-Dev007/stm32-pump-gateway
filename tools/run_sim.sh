#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
ELF=cubemx/gateway/Release/gateway.elf
[ -f "$ELF" ] || { echo "no $ELF - run tools/build.sh first"; exit 1; }
HEADLESS=0
for a in "$@"; do
  case "$a" in
    --headless) HEADLESS=1 ;;
    --fresh) rm -f sim-data/eeprom.bin; echo "EEPROM erased (factory state)" ;;
    *) echo "unknown option $a"; exit 1 ;;
  esac
done
mkdir -p sim-data
PRE="include @renode/gateway.resc; include @renode/signals.resc; sysbus.i2c1.eeprom PersistFile @$PWD/sim-data/eeprom.bin"
if [ $HEADLESS = 1 ]; then
  exec renode --disable-gui --plain --port 12345 -e "$PRE; start"
else
  exec renode -e "$PRE; showAnalyzer sysbus.usart2; start"
fi
