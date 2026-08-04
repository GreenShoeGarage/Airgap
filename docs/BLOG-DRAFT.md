# Two Bytes a Second, and Worth Every One of Them
<!-- AIRGAP :: BLOG-DRAFT.md :: v1.4.1 -->

*Draft for Gears of Resistance*

There is a particular flavor of stuck that anyone who builds things knows.
The board is finished. The enclosure is closed. The firmware is good. And you
need to get eleven bytes into it, and there is no way in. No network yet,
because the network credentials are the eleven bytes. No spare USB port,
because the one on the board is doing something else. No console header,
because you did not stuff one, because you were sure you would not need it.

You are two feet from the device with a computer in your lap. The information
is right there. The gap is very small and completely impassable.

Except it is not, because the computer has a screen, and the screen is a
light source you can command a thousand times a second, and a light source
you can command is a transmitter.

## AIRGAP

So I built the receiver for it. AIRGAP takes data into a microcontroller by
flashing a patch of the screen at a phototransistor, or by chirping the
speaker at a microphone. There is a Python tool on the computer side and a
sketch on the Arduino side and nothing in between except air.

It moves about one to two bytes per second over light, and a few tens of
bytes per second over sound.

I want to sit with that number for a second, because the instinct is to
apologize for it. Two bytes a second is not a defect that a later version
optimizes away. It is what the channel is. A 60 Hz display gives you sixty
opportunities per second to change the state of a pixel. Manchester coding
spends half of them buying you a guaranteed transition every symbol, which is
what lets the receiver find the clock at all. Framing and CRC take their cut.
What is left is two bytes.

The right response to a slow channel is not to make it faster. It is to send
less. WiFi credentials are sixty bytes. A calibration constant is four. A
serial number is eight. AIRGAP is a provisioning channel, and provisioning is
measured in bytes.

## The same physics, pointed the other way

Screen flicker as a data path is not a new idea, and I am not the first
person to notice that a monitor is a transmitter. The literature on this is
mostly about covert exfiltration: getting data **out** of an isolated machine
without permission, below the noise floor, with nobody watching.

AIRGAP is the same physics with every property inverted on purpose. Data
goes in rather than out. The operator starts it and watches it run. It is as
loud and obvious as the room allows, because obvious is the goal. There is an
eye diagram and a link state and a calibration mode, because the point is to
understand the channel rather than to hide in it. And it runs on your own
bench, on your own hardware, with your own consent.

Same channel, opposite ethics. I think that distinction is worth stating out
loud rather than assuming everyone infers it.

## What the bench taught me that the plan did not

I had the whole thing designed on paper before I wrote a line of it. Manchester
coding, a sliding correlator for frame start, a Goertzel pair for the tones,
a symbol clock that pulls its phase from the transitions. Textbook parts,
assembled in a textbook way.

Then I built a channel simulator, because I did not have the hardware in
front of me and I wanted to know whether the thing worked before I believed
it did. Three findings came out of that which the paper design got wrong.

**The fastest acoustic profile did not work at all, and the reason was
embarrassing.** The Goertzel window at SOUND-FAST is four milliseconds, and
so is the half symbol. I was running the windows overlapping and averaging
all of them into the bit decision, which meant every decision included energy
from the symbol next door. The fix was to count only independent windows in
the decision while still letting the overlapping ones steer the clock. An
integrating detector also carries a group delay of half its window, so the
transitions arrive late, and the clock has to look half a window back to find
the edge that actually caused them. Neither of those is subtle once you see
it. Neither was in the plan.

**Rounding a zero crossing to the nearest sample burned a quarter of the
timing budget.** At the fast profiles there are only four level samples per
half symbol. Interpolating the crossing instant between two samples, weighted
by their magnitudes, moved the eye opening at SOUND-STD from 147 to 233. That
is a bigger improvement than anything else I did, and it is four lines of
arithmetic.

**And the light dependent resistor did not fail the way I predicted.** I
expected a cliff. A CdS cell is fast to light and slow to dark, tens to
hundreds of milliseconds slow, so I wrote a test asserting that the fast
optical profile would simply not work with one. It kept working. When I went
and looked at why, the answer was in a design decision I had made for an
entirely different reason: the Manchester decision compares two integrated
half symbols against each other rather than testing either one against a
threshold. A smeared trailing edge shifts both halves in the same direction
and mostly cancels. The cell does not break the link. It eats about nine
decibels of margin, and it eats more of it the faster you run.

I deleted the assertion I had written and wrote one that measures the margin
cost instead. The test now says what is true rather than what I assumed.

That is the part of this I want to press on. I had a plausible mental model,
I wrote a test that encoded it, and the test failed by passing. If I had not
built the simulator, I would have shipped a README paragraph confidently
explaining a cliff that does not exist.

## What it tells you when it is not working

The thing I am most pleased with is not the protocol. It is the eye diagram.

An eye diagram is what you get when you overlay every symbol period on top of
every other one. The open space in the middle is your margin, and its shape
tells you which margin you are short of. A short eye is amplitude: the screen
is too dim, the sensor is too far, the room is too bright. A narrow eye is
timing: the compositor will not hold vsync, or the resonator on the board is
drifting against the computer. Fuzzy crossings with a tall eye means flicker
or echo rather than weak signal.

Three different problems, three different shapes, one picture. Compare that
to a percentage. A percentage tells you things are bad and invites you to
stare at it while it changes.

The link state readout follows the same rule. Four words, no numbers: DARK,
SEARCHING, MARGINAL, LOCKED. When it says MARGINAL it names a suspected
cause, and the cause always comes from a measurement. Ambient flicker is not
a guess about the room, it is a pair of Goertzel bins at 100 and 120 Hz
watching for mains ripple.

## It never says done

There is no return path. The sending computer flashes its screen into the
room and has no idea whether anything received it. So AIRGAP repeats each
block three times by default and, at the end, reports which blocks it never
heard confirmed.

It does not print "done", because it does not know. There is an assisted mode
that runs acknowledgements back over a USB cable, and it is genuinely more
pleasant to work with, and it is also a different protocol over a different
channel. Use it to develop. Then prove the thing works without it.

Refusing to claim knowledge you do not have is a small piece of engineering
honesty that costs nothing and is skipped constantly. A progress bar that
reaches one hundred percent regardless of outcome is a lie with a nice
animation on it.

## Then I closed the hole I had just written down

Version 1.0.0 shipped with no authentication. Anything that could flash a
light at the sensor could hand the board a block, and a CRC only proves a
block arrived intact, not that it came from you. That was the first item in
the README's Known Limitations, and writing it down that plainly is a good way
to guarantee you go and fix it. So v1.1.0 is HMAC-SHA256.

The interesting parts were not the cryptography. SHA-256 is a solved problem
and the vectors are published, so you write it, you check it against the NIST
list and RFC 4231, and either it matches or you have a bug. Mine matched. The
interesting parts were the three decisions around it.

**Where to put the flag.** Header byte zero had no bits left. But the length
field only ever runs zero to thirty two, so bit 7 of the len byte was free. I
took it, and the placement turned out to be worth more than the space: a
v1.0.0 receiver reads that byte, sees 134, decides the length is impossible,
and rejects the frame. An old receiver cannot be handed an authenticated block
and talked into treating it as a plain one. Unauthenticated frames are still
byte for byte identical to what v1.0.0 emitted, and there are stored vectors
that prove it rather than a paragraph claiming it.

**What the CRC covers.** The obvious answer is header and payload, same as
before, and let the tag look after itself. That is wrong, and it is wrong in a
way that would only show up in front of a confused operator. If noise lands on
the tag, and the CRC does not cover the tag, then the frame passes its
integrity check and fails its authentication check, and the board tells the
person standing there that somebody just tried to forge a block at them. A
link problem must never be reported as an accusation. So the CRC covers the
trailer too, and there is a test for each side of that split: a flipped tag
bit reads as CRC, while a forgery with the CRC repaired reads as a bad tag.

**How long the tag should be.** A full tag is thirty two bytes, which is
longer than the payload it protects and would break the block size that RAM
and resonator drift already set. Truncated to eight, it costs twenty five
percent. Sixty four bits sounds thin until you remember the channel: a forger
has to be in the room, pointed at your sensor, and gets one attempt every
fifty seconds. The tag length was never the binding constraint. The comparison
is constant time anyway, because a compare that returns early tells an
attacker how much of a guess was right and turns a sixty four bit problem into
an eight step one.

Replay needed its own answer, since a tag does nothing about someone recording
your screen and playing it back next week. Every transfer stamps its blocks
with a counter, the board keeps the highest one it has accepted in EEPROM, and
the rule is narrow: strictly higher is always fine, equal is fine only while
the transfer id matches. That last clause is what lets SIMPLEX send every block
three times without the second copy looking like an attack.

## What it cost

Nine kilobytes of flash and two hundred and sixty bytes of RAM. The ATmega328P
went from sixty four percent full to ninety four.

That is a real cost and I want to name it rather than bury it in a changelog.
I got about a kilobyte and a half back, and the way I got it is the part worth
repeating: the board is a receiver, so it no longer carries a frame builder or
a forward error correction encoder, because it will never transmit. The on
device tests now decode frames stored from the shared vector file instead of
constructing their own. The suite got smaller and stronger at the same time,
because a test that decodes a stored vector is checking against the other
implementation, while a test that builds its own frame and then parses it is
checking against itself.

Even after that, four hundred and fifty one bytes of stack on paper is not a
number I wanted to trust. So the board now paints the gap between its globals
and its stack with a known byte at boot and reports the low water mark in
`/stat`. The linker knows about globals. It does not know how deep the stack
goes when an HMAC runs inside the decoder while the sink is printing a line.
The board does, and now it says so.

## Four patches instead of one

The next thing on the list was spatial multiplexing, which is a grand name for
an obvious idea: if one square of screen flashing at one sensor moves two bytes
a second, four squares flashing at four sensors should move most of eight.

It does. Nothing about the frame changes, which is the part I want to
emphasise, because it is what made the whole thing tractable. Same header,
same CRC, same authentication tag. The only decision is where the bits are
put. The preamble and the frame start go out identically on every patch, so
every sensor has known content to lock onto, and everything after that is
striped round robin. That broadcast section costs 48 symbols a frame, which is
why four patches gets you 2.67 times the rate rather than four.

The interesting question was never whether striping works. It is arithmetic.
The interesting question is how much light from the patch next door a sensor
can collect before it stops working, and this is where having a channel
simulator earns its keep for the third time.

Here is the thing I did not expect: the answer is predictable in advance, and
it is a cliff rather than a slope.

Every patch is Manchester coded and every patch is redrawn by the same screen
refresh, so an interfering patch does not average away over a symbol the way
noise does. It lands as a fixed offset on exactly the difference of halves the
decision is made from. The decision survives while the interference cannot
outvote the wanted signal, which is while crosstalk times the number of other
patches stays under one. So the ceiling is one over N minus one: about 1.0 at
two patches, 0.5 at three, 0.33 at four.

The simulator agrees, with the knee sitting a little under each of those,
because noise and sensor lag and the gain tracker have already spent some of
the margin before the interference alone would flip anything. Two patches
never failed at any crosstalk I tested, which is what the arithmetic says
should happen, and it is a good feeling when a model you wrote to find out an
answer reproduces one you can also derive.

Practically it means a fifth of the neighbouring patch's light is fine at any
patch count this thing supports. A dark gap of a quarter of a patch width sits
well inside that. It is a generous budget, and I would not have guessed that
before measuring.

## The part where the board says no

And then I could not use any of it.

The ATmega328P has 32 kB of flash, of which 32256 are usable after the
bootloader. Version 1.0.0 used 64 percent of it. Authentication took it to 94.
Adding the striping, the deinterleaver and a multi channel sampler took four
lanes to 1830 bytes of RAM, leaving 218 for a stack that one HMAC verification
wants 180 of while the serial sink is printing a line.

Two lanes would have linked. It would also have left nothing at all for a bad
afternoon, and shipping a build at 98 percent of flash means the next version
of somebody's toolchain breaks it. So the AVR build carries one lane, and a
part with room carries four, and the board reports its own ceiling when you
ask it.

I want to be plain about what that means, because it is easy to dress up. The
feature is finished. It is tested across two, three and four patches through a
simulated screen with crosstalk and uneven sensors. It works with
authentication on. And the board this project was built around cannot spend
it. That is not a partial success with a nice framing, it is a completed piece
of work sitting behind a hardware wall.

The wall has been getting closer for three versions and I have been writing it
down each time. This is the version where writing it down stopped being enough,
and the ESP32 port moved from a nice-to-have about audio quality to the thing
standing between the work and a board that can run it.

I also had to take assertions out of the on device self test to make room,
which I did not enjoy. The rule I used: this board proves what only this board
can prove. Its compiler and its word size could get arithmetic wrong, so every
primitive is still checked on the metal. Pure decoder logic that 422 host
assertions already cover, on the same source file, is not. Seventy nine
assertions instead of ninety two, and the ones that went are the ones that were
answering a question twice.

## Nothing to install

Then I did the thing I should probably have done first.

Every version of this so far has needed Python on the sending machine.
Not a lot of Python, and no libraries for the core of it, but enough that
handing the tool to somebody means handing them a paragraph about how to run
it. For a project whose entire premise is getting data into a device that has
no other way in, "first install this other thing" is a funny way to start.

So v1.3.0 is airgap.html. Double click it. No server, no build step, no
install, no libraries. The protocol, SHA-256 and HMAC are all written out in
the page, which is sixty lines more work than calling `crypto.subtle` and
avoids finding out on somebody else's laptop that subtle is only promised in a
secure context and a file opened from disk might not be one.

The two transmitters are not two implementations hoping to agree. Both are
held to the same tests/vectors.json the C++ suites read, and because a page
opened from disk cannot fetch a sibling file, the browser carries its own copy
of the vectors. That copy can drift, so `airgap.py selftest` compares the two
every run and fails if they have. The drift check is the interesting part: an
embedded copy of a shared file is a lie waiting to happen unless something is
checking, and the something has to be automatic.

## The browser is better at one thing, and it is the thing I complained about

Known Limitation 12, in every version so far, has been that tkinter cannot
guarantee vsync. The Python transmitter drives its own clock and honestly
reports the period it achieved, which is the right thing to do when you cannot
promise anything, but it is still a measurement after the fact.

A browser does not have to guess. requestAnimationFrame is handed to you by
the compositor at the display's actual refresh, so instead of chasing a
period, you hold each half symbol for a whole number of frames. That is
exactly why the light profiles were defined in frames in the first place, and
it took three versions and a different language to actually use it.

The page opens with a button that measures the real frame interval and then
says, in words, which profiles this display can hold:

    frame interval  16.667 ms  (60.0 Hz)
    LIGHT-STD    2 frames = 33.33 ms against 33.33   holds

On a 120 Hz panel it picks four frames instead and says so. On a display where
a profile does not land on a whole number of frames it tells you before you
spend an hour finding out. That readout is the best thing in this release, and
it exists because the browser knows something tkinter never can.

## Where it stops

The board link still needs Chrome or Edge, because Web Serial is Chromium
only. Sending over light and sound works anywhere; ASSISTED mode and the eye
diagram do not. That is a real limitation and I would rather name it than
discover it in somebody's bug report.

It still does not encrypt anything. The key sits in plain EEPROM on the board.
Authentication is opt in and off is the default. An Uno still gets one screen
patch rather than four, because the 328P ran out of room two versions ago and
has not grown since.

And it is still one to two bytes a second. That was never the thing to fix.
What has changed, over four versions, is that you can now hand somebody a
single file, they can double click it, and the thing works: it tells them what
their display can do, it signs what it sends, and it never once claims a
transfer arrived when it has no way of knowing.

Make. Hack. Learn. Share. Repeat.
