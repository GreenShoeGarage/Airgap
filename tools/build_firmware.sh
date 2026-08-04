#!/bin/sh
# AIRGAP :: build_firmware.sh :: v1.4.1
# AIRGAP firmware build.
#
# Compiles airgap_rx for an Arduino Uno with avr-gcc and writes the elf, the
# raw binary and an Intel HEX into build/. tools/size.sh reads the elf for the
# budget gate and tools/embed_firmware.py reads the binary to put a copy
# inside airgap.html, so the page can flash a board without anybody having to
# install a toolchain.
#
# usage: tools/build_firmware.sh [/path/to/ArduinoCore-avr] [outdir]
#
# Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See LICENSE.
set -e
CORE=${1:-/tmp/ArduinoCore-avr-1.8.6}
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=${2:-$HERE/build}
MCU=atmega328p
mkdir -p "$OUT"
WORK=$(mktemp -d)

DEFS="-mmcu=$MCU -DF_CPU=16000000L -DARDUINO=10816 -DARDUINO_AVR_UNO -DARDUINO_ARCH_AVR"
INC="-I$CORE/cores/arduino -I$CORE/variants/standard -I$CORE/libraries/EEPROM/src -I$HERE/airgap_rx"
FLAGS="-Os -Wall -ffunction-sections -fdata-sections -flto"

for f in "$CORE"/cores/arduino/*.c; do
  avr-gcc $FLAGS -std=gnu11 $DEFS $INC -c "$f" -o "$WORK/$(basename "$f").o"
done
for f in "$CORE"/cores/arduino/*.cpp; do
  avr-g++ $FLAGS -std=gnu++11 -fno-exceptions -fno-threadsafe-statics $DEFS $INC \
    -c "$f" -o "$WORK/$(basename "$f").o"
done
avr-gcc-ar rcs "$WORK/core.a" "$WORK"/*.o

cp "$HERE/airgap_rx/airgap_rx.ino" "$WORK/airgap_rx.cpp"
sed -i '1i #include <Arduino.h>' "$WORK/airgap_rx.cpp"
for f in "$WORK/airgap_rx.cpp" "$HERE"/airgap_rx/*.cpp; do
  case "$f" in *airgap_rx.cpp) o="$WORK/sketch.o";; *) o="$WORK/$(basename "$f").o2";; esac
  avr-g++ $FLAGS -std=gnu++11 -fno-exceptions -fno-threadsafe-statics $DEFS $INC \
    -c "$f" -o "$o"
done
avr-gcc $FLAGS -mmcu=$MCU -Wl,--gc-sections -o "$OUT/airgap_rx.elf" \
  "$WORK/sketch.o" "$WORK"/*.o2 "$WORK/core.a" -lm

avr-objcopy -O ihex -R .eeprom "$OUT/airgap_rx.elf" "$OUT/airgap_rx.hex"
avr-objcopy -O binary -R .eeprom "$OUT/airgap_rx.elf" "$OUT/airgap_rx.bin"
rm -rf "$WORK"

echo "wrote $OUT/airgap_rx.elf, .hex and .bin"
ls -l "$OUT/airgap_rx.bin" | awk '{print "binary " $5 " bytes"}'
