#!/bin/sh
# AIRGAP :: size.sh :: v1.4.1
# AIRGAP build size check.
#
# Compiles airgap_rx for an Arduino Uno with avr-gcc and prints the real
# program storage and dynamic memory figures that appear in the sketch header.
# The Arduino IDE prints the same two numbers after a verify. This script
# exists so they can be checked without opening the IDE.
#
# Usage: tools/size.sh /path/to/ArduinoCore-avr
#
# Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.
set -e
CORE=${1:-/tmp/ArduinoCore-avr-1.8.6}
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(mktemp -d)
MCU=atmega328p

"$HERE/tools/build_firmware.sh" "$CORE" "$OUT" >/dev/null

avr-size -C --mcu=$MCU "$OUT/airgap_rx.elf"

# Budget gate. An Uno has 32256 bytes of flash after the bootloader and 2048
# of RAM, and this sketch has been close to both since v1.1.0. Failing here is
# the point: a change that no longer fits should stop a build rather than be
# discovered by somebody flashing a board.
FLASH_MAX=32256
RAM_MAX=2048
FLASH=$(avr-size -A "$OUT/airgap_rx.elf" | awk '/^\.text|^\.data/ {n += $2} END {print n}')
RAM=$(avr-size -A "$OUT/airgap_rx.elf" | awk '/^\.data|^\.bss|^\.noinit/ {n += $2} END {print n}')
rm -rf "$OUT"

echo "flash $FLASH of $FLASH_MAX, $((FLASH_MAX - FLASH)) spare"
echo "ram   $RAM of $RAM_MAX, $((RAM_MAX - RAM)) left for the stack"

STATUS=0
if [ "$FLASH" -gt "$FLASH_MAX" ]; then
  echo "OVER BUDGET: the sketch no longer fits in an Uno's flash."
  STATUS=1
fi
if [ "$RAM" -gt "$RAM_MAX" ]; then
  echo "OVER BUDGET: the sketch no longer fits in an Uno's RAM."
  STATUS=1
fi
# One HMAC verification wants about 180 bytes of stack while the sink is
# printing, so anything under 256 free is a fault waiting for a quiet
# afternoon rather than a tight fit.
if [ "$((RAM_MAX - RAM))" -lt 256 ]; then
  echo "WARNING: under 256 bytes left for the stack. See Known Limitations."
fi
exit $STATUS
