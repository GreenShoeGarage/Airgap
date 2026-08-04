# AIRGAP
<!-- AIRGAP :: README.md :: v1.4.1 -->

Get data into a microcontroller that has no network, no radio, and no free
USB port, by flashing the computer's screen at a light sensor or chirping the
computer's speaker at a microphone.

It works. It is also slow: about one to two bytes per second over light, and
a few tens of bytes per second over sound. That is not a defect to be
optimized away in a later version. It is what the channel is.

## What this is for, and what it is not for

AIRGAP is a **provisioning channel**, not a transport. Good uses:

- WiFi credentials into a board with no console.
- A calibration constant, a device ID, a serial number, a short key.
- A configuration blob for a device that is already sealed in a box.
- Teaching what a physical layer actually consists of, with the pieces
  visible rather than hidden inside a radio module.

Bad uses: firmware images, log files, anything measured in kilobytes. A
4 kB payload over LIGHT-STD takes 54 minutes and 37 seconds. The tool will
tell you that before it starts.

## The inverse of a covert channel

Screen flicker and speaker tones as a data path are not a new idea. They are
a well studied family of covert exfiltration techniques for getting data
**out** of an isolated machine without permission, usually with the operator
unaware anything is happening.

AIRGAP is the same physics pointed the other way, and every property that
makes the covert version dangerous is inverted here on purpose:

| covert channel | AIRGAP |
| --- | --- |
| data leaves the trusted machine | data enters the untrusted device |
| the operator is not told | the operator starts it and watches it run |
| hidden below the noise floor | as loud and obvious as the room allows |
| no instrumentation | eye diagram, link state, calibration, self test |
| unconsented | consented, on your own bench, with your own hardware |

Same channel, opposite ethics. Keeping that distinction stated plainly is
part of the project, not decoration on it.

## Files

```
airgap.html               the browser tool: everything below, with nothing to install
airgap.py                 the desktop tool: transmitter, calibration, eye monitor
airgap_rx/airgap_rx.ino   the Arduino sketch, open this folder in the IDE
airgap_rx/airgap_core.*   frame format, CRC, Manchester, FEC, symbol clock, decoder
airgap_rx/airgap_light.*  optical front end: AGC, slicer, mains flicker sniffer
airgap_rx/airgap_sound.*  acoustic front end: staggered Goertzel pairs
airgap_rx/airgap_sha256.* SHA-256, HMAC, constant time compare
airgap_rx/airgap_spatial.* several patches read at once, and the deinterleaver
tests/Makefile            host test suites, plain g++ and make
tests/test_core.cpp       protocol tests against shared vectors
tests/test_channel.cpp    simulated screen, sensor, room and ADC, plus the FER table
tests/vectors.json        vectors both implementations are checked against
tools/size.sh             rebuild the flash and RAM figures in the sketch header
tools/jstest.js           run airgap.html's protocol core under node
tools/embed_vectors.py    copy tests/vectors.json into airgap.html
tools/build_firmware.sh   compile the sketch to elf, hex and raw binary
tools/embed_firmware.py   put a compiled copy of the sketch inside airgap.html
tools/gen_vectors.py      regenerate tests/vectors.json after a protocol change
docs/BLOG-DRAFT.md        the write up
CHANGELOG.md              what each version added, and what it cost
Makefile                  make test, make size, make fer, make embed
.github/workflows/ci.yml  runs every suite and checks the sketch still fits
```

The Arduino IDE wants the sketch folder and the file inside it to have the
same name, which is why `airgap_rx/` is called that. Open that folder, not
this one.

There is no build step for the operator. `python3 airgap.py` and the Arduino
IDE, nothing else. The `tests/` directory needs `g++` and `make`, and only if
you want to run the tests.

The core files contain zero Arduino API calls, which is what lets the host
test suites drive the exact code the sketch runs.

## Two transmitters, one protocol

There are two ways to put a frame on the glass, and they are checked against
each other rather than trusted to agree.

**airgap.html** needs nothing installed. Double click it. No Python, no
server, no build step, no libraries: the protocol, SHA-256 and HMAC are all
written out in the page. It sends over light and sound, calibrates, makes
keys, and talks to the board over Web Serial in Chrome or Edge for ASSISTED
mode and the eye.

**airgap.py** is the same tool for people who would rather stay in a terminal,
and it is the one to reach for when scripting a bench.

They are not two implementations trusted to match. Both are held to
`tests/vectors.json`, the same file the C++ suites read, and `airgap.py
selftest` fails if the copy embedded in the page has drifted from the file on
disk.

### The one thing the browser does better

The Python transmitter drives its own clock and measures what it achieved,
because tkinter cannot promise anything about vsync. A browser can lock to the
display refresh instead. Press **Check this display** and the page measures the
real frame interval, then says in words which light profiles this display can
hold:

```
  frame interval  16.667 ms  (60.0 Hz)
  worst spread    0.412 ms

  LIGHT-SLOW   4 frames = 66.67 ms against 66.67   holds
  LIGHT-STD    2 frames = 33.33 ms against 33.33   holds
  LIGHT-FAST   1 frame  = 16.67 ms against 16.67   holds
```

On a 120 Hz panel it picks 8, 4 and 2 frames instead and says so. On a display
where a profile does not land on a whole number of frames it tells you before
you spend an hour finding out. Each half symbol is then held for that many
frames, so the profile is locked to the display rather than chasing it.

## Putting the firmware on the board

Open `airgap.html`, plug the board in, press **Install firmware**. The page
carries a compiled copy of `airgap_rx`, resets the board into its bootloader
over the same USB cable, writes it a page at a time, then reads every page
back and compares. No Arduino IDE, no avrdude, no toolchain.

It refuses rather than guesses. It checks the chip signature before writing
anything and stops if the board is not an ATmega328P, and if a verify does not
match it says at which address and tells you the board is now in an unknown
state.

**This has not been tested against real hardware yet.** The protocol is
STK500v1, which is what the bootloader speaks and what avrdude uses, and every
page is verified by readback, but nobody has watched this put firmware on a
board. Keep the Arduino IDE available until it has proved itself on yours, and
tell me if it does not.

**Download .hex** gives you the same image as a file, for avrdude or the IDE:

```
avrdude -c arduino -p m328p -P /dev/ttyACM0 -b 115200 -U flash:w:airgap_rx-v1.4.0.hex:i
```

The records are framed differently from what `avr-objcopy` writes, because
objcopy breaks a record at each section boundary and the page writes uniform
sixteen byte records. The image the two encode is identical, and the test
suite checks exactly that on every build.

You can also install your own `.hex`, if you have built the sketch yourself
with changes. It is parsed, checksummed and refused if any record is wrong.

Installing needs Chrome or Edge, because it needs Web Serial. On any other
browser, download the hex.

## Quick start

Or open `airgap.html` and press Self test, Check this display, then Send.

```
python3 airgap.py selftest              # 469 assertions, needs nothing installed
python3 airgap.py profiles              # rates, computed from the profile table
python3 airgap.py calibrate --phy light # aim the sensor while numbers move
python3 airgap.py send --phy light hello.txt
python3 airgap.py keygen                # make an authentication key
```

Optional pieces, each named by the tool if you ask for something that needs
it: `pip install pyserial` for ASSISTED mode and the eye monitor,
`pip install numpy sounddevice` for the sound transmitter, and tkinter for
the flashing window, which ships with most Python builds.

## Wiring

```
A0    light sensor
        phototransistor collector to 5 V, 10k from emitter to ground,
        emitter to A0. A photodiode with a transimpedance amp is better.
        An LDR works but is limited to LIGHT-SLOW, see below.
A1     microphone module output
D13    status LED, the one already on the board
D2     optional mode button to ground, uses the internal pullup
```

**A bare electret capsule wired straight to the ADC will not work.** It puts
out a few millivolts and the ADC wants volts. Use a module with a preamp on
it. A MAX4466 gives you a gain trimmer, which is what you want on a bench. A
MAX9814 has automatic gain control, which is convenient in a room where the
level drifts and annoying when you are trying to measure something. Either is
fine. Set the bias point near the middle of the range and check it with
`/cal` before blaming the protocol.

## Bench procedure

This is written so a stranger can follow it and end with a transfer that
either worked or clearly did not.

1. Open `airgap_rx/airgap_rx.ino` in the Arduino IDE and upload it to an Uno
   or a Nano. Nothing needs to be wired up yet.
2. Open the serial monitor at 115200 with newline endings. You should see the
   banner and the command list.
3. Type `/test`. The board runs its own assertions and prints `self test
   PASS`. If it does not, stop here, since nothing downstream will make
   sense.
4. Wire the phototransistor to A0 as above.
5. Type `/mode light`, then `/cal`. Numbers start scrolling. Cover the sensor
   with your hand: `min` and `pkpk` should drop. Uncover it: they should
   climb. If nothing moves, the sensor is not connected the way you think.
6. On the computer, run `python3 airgap.py calibrate --phy light`. A window
   opens and cycles white, black, a 1 Hz square, and a preamble. Put the
   sensor against the window, roughly in the middle of the patch.
7. Watch `/cal` on the board during the 1 Hz square. You want `pkpk` of at
   least 60 counts. If it reads under 20 the board will call the link DARK
   and never try to decode. Raise screen brightness, shade the sensor from
   the room, or move it closer.
8. If `flicker yes` appears, the sensor is seeing mains ripple from room
   lighting at 100 or 120 Hz. Shade it or turn the lights off. The board
   measures this with a pair of Goertzel bins, so it is a measurement and not
   a guess.
9. Type `/cal` again on the board to stop the readout.
10. Make a 64 byte test file:
    `python3 -c "open('t.bin','wb').write(bytes(range(64)))"`
11. Send it: `python3 airgap.py send --phy light --profile LIGHT-STD t.bin`.
    Two blocks, about 51 seconds each pass, three passes by default.
12. The board prints a `D` line per verified block with the payload in hex,
    and the LED goes solid when the link is LOCKED. Two `D` lines with
    sequence 0 and 1 means it worked.

13. If you are on a board with room for more than one light front end, wire a
    sensor to A0 and another to A2, then run
    `python3 airgap.py calibrate --phy light --lanes 2` and use the
    identification and crosstalk steps to confirm each sensor is seeing its
    own patch and very little of the other. Then `/lanes 2` on the board and
    `--lanes 2` on the send. An Uno will answer `this build carries 1 lane`,
    which is the honest answer and not a fault.
14. To do the same transfer authenticated, run `python3 airgap.py keygen` and
    paste the `/key` line it prints into the board's serial console, then
    type `/auth on`. The board answers with a fingerprint. Send again with
    `--key` and the same hex string. `/stat` should show `auth on` and the
    ok count climbing.
15. Prove the refusal works, since a lock you have not tried is not a lock.
    Send the same file again without `--key`: every block should come back as
    `AUTHFAIL` with `not authenticated`, and no `D` lines. Then send with
    `--key` but add `--counter 1`: the board should answer `AUTHFAIL` with
    `counter already used`, because it has already seen a higher one.

If step 12 gives nothing, run the transfer again with the eye monitor open in
another terminal: `python3 airgap.py monitor --port /dev/ttyACM0`. The shape
of the eye tells you which knob to turn. See below.

For sound, the same sequence with `/mode sound`, `--phy sound`, and the mic
about a hand's width from the speaker. Turn the volume up until `/cal` shows
`carrier yes` and no further.

## Reading the eye

`python3 airgap.py monitor` draws an eye diagram from samples the sketch
streams while `/eye on` is set. It is the one readout that tells you *what*
is wrong rather than *that* something is wrong.

- **Vertical opening** is amplitude margin. A short eye means low contrast:
  screen too dim, sensor too far, room too bright, mic gain too low.
- **Horizontal opening** is timing margin. A narrow eye means the symbol
  clock is fighting something: a compositor that will not hold vsync, or a
  ceramic resonator drifting against the sending computer.
- **Thickness of the crossings** is jitter. Fuzzy crossings with a tall eye
  usually mean mains flicker or room echo rather than weak signal.

The shaded region in the middle is the mask. Samples inside it are counted
and shown. A clean link puts nothing there.

## Link states

Four words, no percentages, because a percentage invites you to watch the
number instead of fixing the problem.

| state | meaning | LED |
| --- | --- | --- |
| DARK or DEAF | below the carrier gate, nothing is arriving at all | one flash every 2 s |
| SEARCHING | carrier present, no frame start found yet | slow blink |
| MARGINAL | decoding, but the eye is in the mask or blocks are failing CRC | fast blink |
| LOCKED | eye open past the mask, CRC passing | solid |

MARGINAL always names a suspected cause: low contrast, timing jitter, weak
carrier, ambient flicker, or CRC failures. The cause comes from a
measurement, never from a guess.

## Profiles

```
profile     phy    half sym  raw bps   payload B/s unit
LIGHT-SLOW  light   66.67 ms      7.5       0.62    4 frames at 60 Hz
LIGHT-STD   light   33.33 ms     15.0       1.25    2 frames at 60 Hz
LIGHT-FAST  light   16.67 ms     30.0       2.50    1 frame at 60 Hz
SOUND-SLOW  sound   16.00 ms     31.2       2.60    4 blocks of 4 ms
SOUND-STD   sound    8.00 ms     62.5       5.21    2 blocks of 4 ms
SOUND-FAST  sound    4.00 ms    125.0      10.42    1 block of 4 ms
```

Every optical profile is a whole number of 60 Hz frames, so the transmitter
never asks the display for an edge it cannot put on the glass. Every acoustic
profile is a whole number of 4 ms Goertzel blocks, for the same reason on the
receiving end.

## Protocol

```
PREAMBLE  32 alternating symbols
SFD       16 bits, 0x4B7A, found by a sliding correlator that tolerates
          one wrong bit
HEADER    6 bytes: version 4b, phy 2b, flags 2b, seq 8b, total 8b,
          len 8b, xferid 16b
PAYLOAD   0 to 32 bytes
AUTH      12 bytes, only when authenticated: counter 32b, tag 64b
CRC       16 bits, CRC-16/CCITT-FALSE, poly 0x1021, init 0xFFFF,
          over HEADER, the ORIGINAL payload, and the AUTH trailer
```

Big endian, MSB first, Manchester line coded in the IEEE 802.3 convention: a
one is low then high, a zero is high then low. Manchester costs half the
raw rate and buys a guaranteed transition every symbol, which is what makes
clock recovery possible without a separate clock line, and what makes the
whole thing immune to slow drift in ambient light.

Blocks are 32 bytes because a 328P has 2 kB of RAM, because a ceramic
resonator drifts far enough over a long frame to cost the symbol clock its
lock, and because when a block fails you want to resend 32 bytes rather than
the whole file.

The CRC covers the original payload rather than the FEC encoded form, so it
stays an end to end check on the actual data even when FEC repaired
something on the way. It also covers the authentication trailer, which
matters more than it looks: without that, noise landing on a tag would
surface as an authentication failure, and a link problem must never be
reported to an operator as somebody lying to them.

The AUTH flag does not live with the other two flags. Header byte zero had
no bits left, so it rides in bit 7 of the len byte, which was free because a
length only ever runs 0 to 32. That placement was chosen rather than
tolerated: a v1.0.0 receiver reads the len byte, sees 134, and rejects the
frame. An old receiver cannot be handed an authenticated frame and talked
into treating it as an unauthenticated one. Unauthenticated frames are
byte for byte what v1.0.0 produced, and the test vectors prove it.

Optional Hamming(7,4) with transposition interleaving is available with
`--fec`. It repairs any single bit error in each codeword and, because the
interleaver spreads a burst across many codewords, it repairs short bursts
too. It costs 75 percent overhead. Whether that is a good trade depends on
whether your errors are single bits or lost lock, and the FER table below is
how you find out.

## Authentication

v1.0.0 had no authentication, and that was the first item in its Known
Limitations for good reason: anything that could flash a light at the sensor
could write to the board. v1.1.0 fixes it with HMAC-SHA256.

```
python3 airgap.py keygen                      # 32 bytes from os.urandom
# on the board, once, over USB serial:
/key 0011..ff
/auth on
# then, from anywhere:
python3 airgap.py send --phy light --key 0011..ff config.txt
```

Every block carries a 64 bit tag over the header, the counter and the
payload. A block that does not verify is refused and reported as AUTHFAIL,
which is deliberately not a NAK: a NAK means try again, and trying again is
the wrong response to something that failed to prove who it was.

### What it protects, and what it does not

It protects **integrity and origin**: nobody without the key can hand your
board a block it will accept, and nobody can move a captured block to
another sequence number, another transfer, or another payload, because the
tag covers all of it.

It does **not** provide confidentiality. The payload is in the clear, and
anyone pointing a photodiode at the same screen reads it. If what you are
provisioning is secret in transit, encrypt it before handing it to AIRGAP.

It does not solve key distribution. The key gets to the board over USB at
bench time, before the board goes anywhere. That is the honest shape of the
problem: AIRGAP authenticates the field channel using a secret placed during
a trusted session, and there is no version of this that bootstraps trust out
of nothing over a one way link.

### Replay

A tag alone does not stop somebody recording your screen flashing and
playing it back next week. So every transfer stamps its blocks with a 32 bit
counter, which the sender defaults to seconds since the epoch, and the board
keeps the highest counter it has accepted in EEPROM.

The rule is narrow on purpose. A strictly higher counter is always accepted.
An equal counter is accepted only while the transfer id still matches, which
is what lets SIMPLEX repeat each block three times without the second copy
looking like an attack. Anything older is refused as a replay and named as
one. The window is written to EEPROM once per transfer, not once per block.

If you send with a badly wrong clock, you can strand the board ahead of
yourself. `/authreset` reopens the window, and it is only available over the
serial console, because reopening a replay window over the air would make
the window pointless.

### Why the tag is 64 bits

A full SHA-256 tag is 32 bytes, which is longer than the payload it protects
and would push a block past the 32 byte ceiling that RAM and resonator drift
set. Truncated to 8 bytes it costs 25 percent overhead on a full block.

Against 64 bits, a forger has to be in the room, pointed at your sensor, and
gets one attempt every 50 seconds over LIGHT-STD. The work factor is nowhere
near the binding constraint here, and the tag comparison is constant time so
a wrong guess does not leak how much of it was right.

## Spatial multiplexing

One patch on the glass gives you one to two bytes per second. Several patches
side by side, one sensor each, give you very nearly that many times more, and
they do it without giving up anything: the decision is still a two level
decision, still needs no absolute calibration, and still tolerates whatever
the ambient light is doing.

```
python3 airgap.py send --phy light --lanes 4 config.txt
```

Nothing about the frame changes. Same header, same CRC, same tag. What
changes is where the bits are put. The preamble and the frame start delimiter
are broadcast identically on every patch, so every sensor has known content to
acquire on and the receiver can compare what each of them is seeing.
Everything after that is striped round robin, lane 0 taking bit 0.

That broadcast section costs 48 symbols per frame, which is why the speedup
approaches the patch count without reaching it. Over LIGHT-STD with 32 byte
blocks:

| patches | payload B/s | against one |
| --- | --- | --- |
| 1 | 1.25 | 1.00x |
| 2 | 2.14 | 1.71x |
| 3 | 2.81 | 2.25x |
| 4 | 3.33 | 2.67x |

### Crosstalk is the whole problem

A sensor aimed at one patch also collects light from its neighbours, and that
light carries somebody else's data. Every patch is Manchester coded and every
patch is redrawn by the same screen refresh, so an interfering patch does not
average away over a symbol. It lands as a fixed offset on the same difference
of halves the decision is made from.

The decision survives while the interference cannot outvote the wanted
signal, which is while crosstalk times (patches minus one) stays under one.
So the ceiling is 1/(N-1): about 1.0 at two patches, 0.5 at three, 0.33 at
four. Simulated frame error rate against crosstalk, LIGHT-STD, 32 byte
payload, 20 dB, 16 frames per cell, where crosstalk is the fraction of EACH
other patch's light landing on a sensor:

| lanes |  0.00 |  0.05 |  0.10 |  0.15 |  0.20 |  0.30 |  0.40 |
|-------|-------|-------|-------|-------|-------|-------|-------|
|     2 |  0.00 |  0.00 |  0.00 |  0.00 |  0.00 |  0.00 |  0.00 |
|     3 |  0.00 |  0.00 |  0.00 |  0.00 |  0.00 |  0.00 |  0.31 |
|     4 |  0.00 |  0.00 |  0.00 |  0.00 |  0.00 |  0.69 |  1.00 |

The measured knee sits a little under each predicted ceiling, because noise,
sensor lag and the gain tracker have already spent some of the margin before
the interference alone would flip anything. Two patches never fail in range
at all, which is what the arithmetic says should happen.

Practically: a fifth of the neighbouring patch's light is fine at any patch
count this tool supports. That is a generous budget, and a dark gap of a
quarter of a patch width between squares stays well inside it. The transmitter
draws that gap by default and `--gap` widens it.

### Setting it up

`python3 airgap.py calibrate --phy light --lanes 4` runs the ordinary
calibration on all four patches, then adds two steps that only exist when
there is more than one:

- **Patch identification.** Patch 0 blinks once, patch 1 twice, and so on, so
  you can write down which sensor ended up on which pin rather than inferring
  it from the geometry.
- **Crosstalk walk.** One patch lit at a time. With `/cal` running, the board
  prints peak to peak per lane. Anything reading on a lane that is not the lit
  one is crosstalk, measured on your bench rather than assumed from a table.

The lane count is a setting on both ends and nothing in the frame carries it.
A receiver set to the wrong number will simply never find a frame, which is a
safe failure and a documented limitation rather than an oversight.

## SIMPLEX and ASSISTED

**SIMPLEX is the point.** There is no return path. The sending computer
cannot know what arrived. It repeats each block `--repeat` times, three by
default, and at the end it reports which blocks it never heard confirmed
rather than claiming success. It never prints "done", because it does not
know.

**ASSISTED** is a debugging aid. With `--assisted /dev/ttyACM0` the sketch
sends ACK and NAK lines back over the USB serial console, and the transfer
converges: only missing blocks are resent, and it stops as soon as
everything is confirmed. This is enormously more pleasant to work with, and
it is also a different protocol running over a different channel. Use it to
develop, then prove the thing works without it.

## Measured performance

From `tests/test_channel`, which pushes real frames through a simulated
screen, sensor, room and ADC and recovers them with the same front end code
the sketch runs. Frame error rate, 16 byte payload, 24 frames per cell, no
FEC, single transmission, deterministic noise seed.

| profile    |    -6 dB |    -3 dB |     0 dB |     3 dB |     6 dB |    12 dB |    20 dB |
|------------|---------|---------|---------|---------|---------|---------|---------|
| LIGHT-SLOW |   1.00  |   1.00  |   1.00  |   0.25  |   0.00  |   0.00  |   0.00  |
| LIGHT-STD  |   1.00  |   1.00  |   1.00  |   0.17  |   0.00  |   0.00  |   0.00  |
| LIGHT-FAST |   1.00  |   1.00  |   1.00  |   0.21  |   0.00  |   0.00  |   0.00  |
| SOUND-SLOW |   1.00  |   0.75  |   0.00  |   0.00  |   0.00  |   0.00  |   0.00  |
| SOUND-STD  |   1.00  |   0.67  |   0.04  |   0.00  |   0.00  |   0.00  |   0.00  |
| SOUND-FAST |   1.00  |   1.00  |   0.33  |   0.00  |   0.04  |   0.00  |   0.00  |
| LIGHT-SLOW LDR |   1.00  |   1.00  |   1.00  |   1.00  |   1.00  |   0.75  |   0.00  |
| LIGHT-STD LDR |   1.00  |   1.00  |   1.00  |   1.00  |   1.00  |   0.88  |   0.00  |

SNR is the swing at the sensor against the noise rms at the sensor.

Three things worth reading out of that table:

1. The optical link falls off a cliff between 3 dB and 6 dB, and the cliff
   sits in almost the same place for all three profiles. Contrast is what
   matters optically, not speed.
2. The acoustic link works about 6 dB further down, because a ratio of two
   Goertzel bins is a much better detector than a slicer on an envelope.
3. The LDR rows cost roughly 9 dB against the same profile with a
   phototransistor. The cell does not fail outright, it eats margin, and it
   eats more of it the faster you run. That was measured rather than
   assumed: the decision compares two integrated half symbols instead of
   testing a threshold, so trailing edge smear degrades gracefully.

A separate finding from the same suite, stated because it changes what you
should expect on a bench: with a worst case ceramic resonator at half a
percent and a room that still answers back, roughly one acoustic block in
twenty four needs a second try even at 20 dB. Neither impairment does that
alone. That is the whole argument for `--repeat` and for ASSISTED mode.

## Tests

```
python3 airgap.py selftest     # 469 assertions, standard library only
cd tests && make test          # 422 protocol, 47 channel, 139 browser assertions
cd tests && make fer           # regenerate both tables above
node tools/jstest.js           # the browser core, and a boot of its interface
```

`jstest.js` also runs the interface script against a stub DOM that only knows
the elements the parser would have reached by then. That is not a substitute
for opening the page, but it catches the class of fault where the page dies
before it draws anything.

The Self test button in `airgap.html` runs those same 139 assertions in the
page, so a browser that behaves differently from node has somewhere to say
so.

On the board, `/test` runs 79 assertion sites, including the Goertzel front
end against tone tables synthesized at build time, SHA-256 against the NIST
vectors, HMAC against RFC 4231, and a stored authenticated frame that is
decoded and then forged and refused.

That is fewer than v1.1.0 ran, and the reason is flash rather than taste. The
rule used when cutting was: this board proves what only this board can prove.
Its compiler and its word size could get arithmetic wrong, so every primitive
is still checked on device. Pure decoder logic that 422 host assertions
already cover on the same source is not.

Both sides check themselves against `tests/vectors.json`, so the Python and
C++ implementations cannot silently drift apart. The board reads its test
frames from the same file, which means the on device suite is checking
against the other implementation rather than against itself.

## Console commands

```
/mode light|sound      pick the PHY and restart the front end
/profile <name>        LIGHT-SLOW STD FAST, SOUND-SLOW STD FAST
/cal                   toggle the calibration readout
/eye on|off            stream decimated samples for the eye monitor
/sink serial|eeprom    where verified payload goes
/gate <counts>         carrier gate for the current PHY
/ldr on|off            slow sensor policy, light only
/lanes <n>             screen patches to read at once
/key <64 hex>          store the authentication key
/key clear             forget the key and turn auth off
/key                   print the key fingerprint only
/auth on|off           require authenticated blocks
/authreset             reopen the replay window
/debug on|off          runtime debug logging
/stat                  one line of counters
/dump                  print what the eeprom sink holds
/test                  run the on device self test
/help                  the list
```

Debug logging is a runtime toggle, never a compile time flag, so a board
already glued inside an enclosure can still be asked what it is thinking.

`/key` with no argument prints a four byte fingerprint and never the key.
Both ends can say the fingerprint out loud to confirm they hold the same
secret without either of them saying the secret.

`/stat` reports a measured low water mark for free RAM, not the linker's
figure. With authentication on, the 328P is full enough that the difference
matters. See Known Limitations.

## Known Limitations

Read this section before deciding AIRGAP is broken.

1. **Authentication is opt in, and off is the default.** With `/auth off`,
   or with no key stored, the board accepts anything that reaches the sensor,
   exactly as v1.0.0 did. The protection only exists once you have run `/key`
   and `/auth on`. A board you have not configured is not a board that is
   protecting itself.
2. **The key sits in plain EEPROM.** Anyone holding the board can read it
   back out with a programmer, and there is no secure element and no key
   derivation in the way. AIRGAP authenticates the channel, not the board.
   Treat a provisioned receiver as something that holds a secret, because it
   does.
3. **The payload is in the clear.** The tag proves who sent a block and that
   nothing changed on the way. It does nothing to hide the contents, and
   anyone pointing a photodiode at the same screen reads them. Encrypt
   anything secret before handing it to AIRGAP.
4. **The replay window is a counter, not a clock.** The board refuses
   anything older than the highest counter it has accepted. Send with a badly
   wrong clock and you can strand the board ahead of yourself, and the only
   way back is `/authreset` over the serial console. That is on purpose:
   reopening a replay window over the air would make the window pointless.
5. **One to two bytes per second over light.** This is not tuning that was
   left undone. It is the channel. A 4 kB payload over LIGHT-STD takes 54
   minutes.
6. **An LDR smears the trailing edge.** A CdS cell is fast to light and slow
   to dark, tens to hundreds of milliseconds slow. It costs about 9 dB and
   the sketch refuses anything but LIGHT-SLOW when `/ldr on` is set. Use a
   phototransistor.
7. **Backlight PWM and adaptive brightness.** Many laptop displays dim by
   chopping the backlight, and the ripple lands right on top of the signal.
   Adaptive brightness is worse, because it moves the operating point during
   the transfer. Turn both off. The board reports measured flicker so you
   know when this is happening.
8. **Speaker rolloff and room reverb.** The 3500 and 4500 Hz tones are placed
   where small speakers still have output, but a laptop speaker rolls off
   fast and a hard room adds an echo that straddles a half symbol at
   SOUND-STD. A close mic beats a loud speaker every time.
9. **ADC prescaler 64 exceeds the datasheet.** The 328P wants a 50 to 200 kHz
   ADC clock for its full ten bits. Prescaler 64 gives 250 kHz, which is what
   the 16 kHz acoustic sample rate needs. The low order bits are worse than
   the datasheet promises. The protocol tolerates it, but do not use this
   sketch's ADC configuration for precision measurement.
10. **2 kB of RAM forces streaming.** Blocks are handed to the sink as they
   are verified. The board never holds the whole payload, so there is no
   reassembly and no reordering. The EEPROM sink stops at 900 bytes, and
   EEPROM cells are rated for about 100000 writes, which makes it a place to
   keep a result and not a place to log one.
11. **Resonator drift caps the block size.** A ceramic resonator is good to
   about half a percent. Over a 32 byte block the symbol clock tracks it. Over
   a much longer one it would not, which is why the block size is what it is.
12. **tkinter cannot guarantee vsync, so the Python transmitter measures
   instead of promising.** It reports the period it actually achieved and
   warns when jitter exceeds 20 percent of the half symbol, naming the next
   slower profile. On a busy compositor, LIGHT-FAST is optimistic there.
   `airgap.html` does not have this problem: it locks to the display refresh
   and holds each half symbol for a whole number of frames. If you are
   fighting timing, use the browser.
13. **The browser tool needs Chrome or Edge for the board link.** Sending over
   light and sound works in any modern browser. ASSISTED mode and the eye need
   Web Serial, which is Chromium only on the desktop. Everything else,
   including making keys, works without it.
14. **The page carries a compiled copy of the firmware, and it can go stale.**
   `airgap.html` embeds the built sketch so it can program a board with no
   toolchain present. That copy is a build artifact living in source, so it
   only matches the code next to it if somebody ran `make firmware`. CI runs
   it on every push and fails if the committed page does not match a fresh
   build. If you change the sketch and skip that step, the page will happily
   install the previous version.
15. **Installing firmware from the page has not been tested on hardware.**
   The programmer speaks STK500v1, resets the board over DTR, and verifies
   every page by reading it back, all of which is written from the protocol
   rather than proved on a bench. Until it has been run on a real board, treat
   the Arduino IDE as the trusted path and this as the convenient one.
16. **The page carries its own copy of the test vectors.** It has to, because
   a file opened from disk cannot fetch a sibling file. `airgap.py selftest`
   compares the two every run and fails if they have drifted, and
   `tools/embed_vectors.py` puts them back in step. If you edit
   tests/vectors.json and skip that step, the browser is being checked
   against something the other two implementations are not.
17. **The 328P is out of room, and this is the version where it stopped being
   a warning.** v1.2.0 uses 97 percent of the flash and 83 percent of the RAM
   on an Uno. `/stat` reports a measured low water mark for free RAM rather
   than the linker's figure, and you should trust the board's number over the
   IDE's.
18. **An Uno gets one patch, not four.** The striping, the deinterleaver and
   the multi channel sampler are all in the sketch. The room to use them is
   not. Measured with tools/size.sh, with the rest of v1.2.0 aboard:

   | lanes | flash of 32256 | RAM of 2048 | left for stack |
   | --- | --- | --- | --- |
   | 1 | 31150 | 1693 | 355 |
   | 2 | 31716 | 1742 | 306 |
   | 4 | 31798 | 1830 | 218 |

   One HMAC verification wants about 180 bytes of stack while the sink is
   printing a line. Two patches would link and would leave nothing for a bad
   afternoon, and four will not link at all without link time optimisation.
   So the AVR build carries one lane and a part with room carries four. The
   board reports its own ceiling through `/lanes`. This is a fact about the
   part rather than a switch anyone can flip, and it is the clearest argument
   yet for the ESP32 item on the roadmap: spatial multiplexing is finished
   and tested, and the floor board cannot spend it.

## Roadmap, deliberately not built

HMAC-SHA256 authentication was the first item and is what v1.1.0 is. Spatial
multiplexing was the third and is what v1.2.0 is, with the caveat above: the
protocol side is finished and the floor board cannot afford to use it. The
browser transmitter was the last item on the list and is what v1.3.0 is, and
it took the vsync limitation with it. What remains:

An ESP32 or Uno R4 port, which has stopped being about the acoustic front end
and is now the thing standing between the spatial work and a board that can
run it. A webcam return channel to make ASSISTED work without the USB cable.
Gray level signalling for more bits per symbol, which looks tempting and
probably is not: a two level decision needs no absolute calibration and a four
level decision does.

None of that is in v1.3.0, on purpose.

## Repository

```
make test     every suite: Python, C++, and the browser core under node
make size     compile the sketch for an Uno and fail if it no longer fits
make firmware compile the sketch and embed it in airgap.html
make vectors  regenerate the shared vectors and re-embed them
make fer      regenerate the frame error rate tables
make embed    copy tests/vectors.json into airgap.html after editing it
```

`make size` is a gate rather than a readout. The sketch has been close to the
ATmega328P's flash ceiling since v1.1.0, so a change that no longer fits stops
the build instead of being discovered by somebody flashing a board. It needs
`gcc-avr`, `avr-libc` and a copy of the Arduino AVR core, and CI installs both
on every push.

If you unzipped this rather than cloning it, check that `.github/` came with
it. Several GUI unzip tools silently skip folders whose names begin with a
dot. Command line `unzip` and 7-Zip both keep them.

## License

Copyright (C) 2026 M. B. Parks.

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version.

This program is distributed in the hope that it will be useful, but WITHOUT
ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
details.

The full text is in the LICENSE file at the root of this repository. The
license is published by the Free Software Foundation, Inc., 51 Franklin
Street, Fifth Floor, Boston, MA 02110-1301 USA.

Make. Hack. Learn. Share. Repeat.
