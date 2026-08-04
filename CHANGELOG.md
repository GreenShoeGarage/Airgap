# Changelog
<!-- AIRGAP :: CHANGELOG.md :: v1.4.1 -->

Every release states what it cost as well as what it added, because on a part
this size the cost is the interesting number.

## v1.4.1

**Fixes a page that would not start.** The interface script read its own
embedded data at startup, and the data blocks sat below it in the file. A
script tag can only see what the parser has already reached, so
`getElementById` handed back null and the page died before drawing anything:

```
Uncaught TypeError: Cannot read properties of null (reading 'textContent')
```

The data blocks now sit above the interface script, with a comment saying why.

**And a test that would have caught it.** `tools/jstest.js` now boots the
interface script against a stub DOM. The stub is deliberately strict about the
two things that bit: it only knows the ids that actually appear in the markup,
and only the ones the parser would have reached by the time the interface
script runs. Everything else comes back null, exactly as a browser does. It
also reports what a real select and a real input would report for their
values, because the boot path reads both.

`airgap.py selftest` additionally checks, without needing node, that the data
blocks precede the interface script and that every element the interface asks
for exists in the markup above it.

Suites: 139 browser plus a boot check, 469 Python, 422 protocol, 47 channel,
79 on device.

## v1.4.0

**Install the firmware from the page.** `airgap.html` now carries a compiled
copy of `airgap_rx` and can put it on a board over the same USB cable, with no
Arduino IDE, no avrdude and no toolchain installed.

- STK500v1 over Web Serial, the protocol the bootloader speaks and the one
  avrdude uses. The board is reset into its bootloader by dropping and raising
  DTR.
- Checks the chip signature before writing anything and refuses a board that
  is not an ATmega328P.
- Reads every page back and compares. A programmer that does not verify has
  only told you that it sent something.
- **Download .hex** produces the same image as a file for avrdude or the IDE.
  Records are framed differently from `avr-objcopy` output; the image is
  identical and the suite checks that on every build.
- You can install your own `.hex` instead, parsed and checksummed, refused on
  any bad record.
- CI rebuilds the firmware and fails if the copy inside the page has gone
  stale against the source next to it.

Not yet tested against hardware, and the README says so. The Arduino IDE
remains the trusted path until it has proved itself on a real board.

Suites: 139 browser, 465 Python, 422 protocol, 47 channel, 79 on device.

## v1.3.0

**The browser transmitter.** `airgap.html` is a single self contained page
that runs opened straight from disk. No server, no build step, no install, no
libraries. The protocol, SHA-256 and HMAC are written out in the page rather
than handed to `crypto.subtle`, which is only promised in a secure context and
a file opened from disk may not be one.

- Locks to the display refresh instead of chasing a timer. Each half symbol is
  held for a whole number of frames, which is why the light profiles were
  defined in frames in the first place.
- **Check this display** measures the real frame interval and says in words
  which light profiles the display can hold. On a 120 Hz panel it picks 8, 4
  and 2 frames instead of 4, 2 and 1.
- Retires the tkinter vsync limitation for anyone using the browser.
- Sends over light and sound, calibrates including the patch identification
  and crosstalk walk, makes keys, and talks to the board over Web Serial for
  ASSISTED mode and the eye.
- The page carries its own copy of `tests/vectors.json` because a file opened
  from disk cannot fetch a sibling. `airgap.py selftest` fails if the two have
  drifted, and `tools/embed_vectors.py` puts them back.

Suites: 127 browser, 457 Python, 422 protocol, 47 channel, 79 on device.

New limitations: the board link needs Chrome or Edge, because Web Serial is
Chromium only. Sending over light and sound works anywhere.

## v1.2.0

**Spatial multiplexing.** Several screen patches read at once by several
sensors, with the frame striped across them. Nothing about the frame format
changed: the preamble and frame start are broadcast to every patch and
everything after is striped round robin, so authentication, error correction
and the CRC are untouched.

- Rates over LIGHT-STD with 32 byte blocks: 1.25 B/s at one patch, 2.14 at
  two, 2.81 at three, 3.33 at four. Not four times, because the broadcast
  section is not striped.
- The crosstalk ceiling is predictable rather than empirical. An interfering
  patch does not average away, so the decision survives while crosstalk times
  the number of other patches stays under one. The ceiling is 1/(N-1), and it
  is a cliff rather than a slope.
- Calibration gained patch identification and a crosstalk walk, so the budget
  is measured on the bench rather than assumed from a table.

**What it cost:** the ATmega328P ran out of room. Four lanes leaves 218 bytes
of stack, and one HMAC verification wants 180 of them. The AVR build therefore
carries one lane and a part with room carries four. On device assertions went
from 92 to 79 to make space, keeping everything only the board can prove.

## v1.1.0

**HMAC-SHA256 authentication.** Every block carries a 64 bit tag over the
header, the counter and the payload.

- The AUTH flag rides in bit 7 of the length byte, because header byte zero
  had no bits left. A v1.0.0 receiver reads 134, decides the length is
  impossible and rejects the frame, so an old receiver cannot be talked into
  treating an authenticated frame as a plain one. Unauthenticated frames stay
  byte for byte identical to v1.0.0.
- The CRC covers the authentication trailer, so noise landing on a tag reads
  as a link fault and never as an accusation.
- Replay is refused with a 32 bit counter kept in EEPROM, written once per
  transfer rather than once per block.
- `/stat` reports a measured low water mark for free RAM, because the linker
  does not know how deep the stack goes when an HMAC runs inside the decoder
  while the sink is printing.

**What it cost:** about 9 kB of flash and 260 bytes of RAM. The board stopped
carrying a frame builder and an error correction encoder, since a receiver
needs neither, and the on device tests began decoding stored vectors instead
of building their own.

## v1.0.0

First working version. One way transfer into a microcontroller by flashing the
screen at a light sensor or chirping the speaker at a microphone.

- Manchester coded, CRC-16/CCITT-FALSE, 32 byte blocks, optional interleaved
  Hamming(7,4).
- SIMPLEX by default, which never claims a transfer arrived, and an ASSISTED
  mode over USB for development.
- Four worded link states with a named cause, and an eye diagram.
- Three findings that changed the design: overlapping Goertzel windows must
  not be double counted; interpolating the zero crossing between samples was
  the single largest improvement; and an LDR does not fail at a cliff, it
  costs about 9 dB.
