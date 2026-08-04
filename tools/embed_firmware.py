#!/usr/bin/env python3
# AIRGAP :: embed_firmware.py :: v1.4.1
#
# Puts a compiled copy of the sketch inside airgap.html, so somebody who has
# only the page and a board can put firmware on it without installing a
# toolchain, an IDE or avrdude.
#
# The binary goes in as base64 rather than as Intel HEX: it is 40 percent of
# the size, and the page generates the HEX itself when you ask to download it,
# which is checked against the real avr-objcopy output by the test suite.
#
# usage: tools/embed_firmware.py [/path/to/ArduinoCore-avr]
#
# Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See LICENSE.
import base64
import hashlib
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(HERE, "build")
HTML = os.path.join(HERE, "airgap.html")


def version():
    with open(os.path.join(HERE, "airgap_rx", "airgap_core.h"), "r") as fh:
        m = re.search(r'#define AIRGAP_VERSION "([^"]+)"', fh.read())
    if not m:
        raise SystemExit("cannot find AIRGAP_VERSION in airgap_core.h")
    return m.group(1)


def toolchain():
    try:
        out = subprocess.check_output(["avr-gcc", "--version"],
                                      stderr=subprocess.STDOUT).decode()
        return out.splitlines()[0].strip()
    except Exception:
        return "unknown"


def main():
    core = sys.argv[1] if len(sys.argv) > 1 else "/tmp/ArduinoCore-avr-1.8.6"
    subprocess.check_call([os.path.join(HERE, "tools", "build_firmware.sh"),
                           core, BUILD])
    with open(os.path.join(BUILD, "airgap_rx.bin"), "rb") as fh:
        binary = fh.read()

    block = {
        "name": "airgap_rx",
        "version": version(),
        "mcu": "atmega328p",
        "boards": "Arduino Uno, Nano and anything else on a 16 MHz ATmega328P",
        "bytes": len(binary),
        "page_bytes": 128,
        "sha256": hashlib.sha256(binary).hexdigest(),
        "toolchain": toolchain(),
        "core": "Arduino AVR core 1.8.6",
        "base64": base64.b64encode(binary).decode("ascii"),
    }

    with open(HTML, "r") as fh:
        page = fh.read()
    body = json.dumps(block, indent=1)
    pattern = re.compile(
        r'(<script id="firmware" type="application/json">\n).*?(\n</script>)',
        re.S)
    if not pattern.search(page):
        raise SystemExit("no firmware block found in airgap.html")
    page = pattern.sub(lambda m: m.group(1) + body + m.group(2), page)
    with open(HTML, "w") as fh:
        fh.write(page)
    print("embedded %d bytes of firmware (%s) into airgap.html"
          % (len(binary), block["sha256"][:16]))


if __name__ == "__main__":
    main()
