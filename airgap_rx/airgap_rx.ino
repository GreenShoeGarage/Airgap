// AIRGAP receiver: the thin end of the link, where the light or the sound
// AIRGAP :: airgap_rx.ino :: v1.4.1
// turns back into bytes. Everything interesting lives in airgap_core.cpp,
// airgap_light.cpp and airgap_sound.cpp, which contain no Arduino calls at
// all and are tested on a host machine in tests/. This file owns the ADC,
// the console and the sinks, and nothing else.
//
// Board floor: Arduino Uno or Nano, ATmega328P at 16 MHz.
// Measured on that floor with avr-gcc 7.3.0 and Arduino AVR core 1.8.6:
//
//   program storage   20768 bytes of 32256   (64 percent)
//   dynamic memory     1336 bytes of 2048    (65 percent, 712 left for stack)
//
// Those are real figures from a real link of this file, not an estimate.
// Rebuild them any time with tools/size.sh, which compiles the same way the
// IDE does and prints the same two numbers. The 256 byte sample ring and the
// two parallel decoder alignments are most of the RAM.
//
// Wiring:
//   A0   light sensor. Phototransistor to 5 V, 10k to ground, junction to A0.
//   A1   microphone module output. A bare electret straight into the ADC will
//        not work, it needs a preamp such as a MAX4466 or MAX9814.
//   D13  status LED, the one already on the board.
//   D2   optional mode button to ground, uses the internal pullup.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include <EEPROM.h>
#include "airgap_core.h"
#include "airgap_light.h"
#include "airgap_sound.h"
#include "airgap_sha256.h"
#include "airgap_spatial.h"

#if defined(__AVR__)
#include <avr/pgmspace.h>
#else
#define PROGMEM
#define pgm_read_word(p) (*(const uint16_t*)(p))
#endif

using namespace airgap;

// ---------------------------------------------------------------------------
// Pins and fixed sizes
// ---------------------------------------------------------------------------
// Lane 0 is A0, and the rest skip A1 because that is the microphone. One
// sensor per screen patch, aimed at the middle of its own square.
static const uint8_t PIN_LANE[SPATIAL_LANES_BUILT] = { A0 };
static const uint8_t PIN_LIGHT  = A0;
static const uint8_t PIN_SOUND  = A1;
static const uint8_t PIN_LED    = 13;
static const uint8_t PIN_BUTTON = 2;

static const uint16_t RING_SIZE = 128;        // power of two, 256 bytes of RAM

// EEPROM sink layout. The Uno has 1024 bytes of EEPROM. The first 16 are a
// header, the rest is payload, and 900 is the advertised ceiling so there is
// room left for anything a future version wants to remember.
static const uint16_t EEPROM_HEADER = 16;
static const uint16_t EEPROM_CAP    = 900;
static const uint16_t EEPROM_MAGIC  = 0x4147;  // "AG"

// The authentication block lives at the far end of the EEPROM, clear of the
// payload sink, and holds the key plus the replay window. Forty bytes:
//   0..1   magic
//   2..33  key
//   34..37 highest counter accepted
//   38..39 transfer id that counter belongs to
// The replay window is written once per transfer rather than once per block,
// which keeps the cell wear down where it belongs.
static const uint16_t AUTH_BASE  = 976;
static const uint16_t AUTH_MAGIC = 0x4B59;     // "KY"

// ---------------------------------------------------------------------------
// Sample ring, filled from the ADC interrupt, drained in loop().
// analogRead() never appears in loop(): it blocks for about 112 microseconds,
// which is longer than one whole sample period in sound mode.
// ---------------------------------------------------------------------------
static volatile uint16_t g_ring[RING_SIZE];
static volatile uint16_t g_head = 0;
static volatile uint16_t g_tail = 0;
static volatile uint32_t g_overruns = 0;
static volatile uint32_t g_samples = 0;

// With more than one lane the samples come off one converter in turn, so a
// dropped sample would not just lose data, it would rotate every lane by one
// and keep them rotated. Sets are therefore assembled in the interrupt and
// pushed whole or dropped whole.
static volatile uint16_t g_set[SPATIAL_LANES_BUILT];
static volatile uint8_t  g_setIdx = 0;
static volatile uint8_t  g_scanLanes = 1;

static inline void ringPush(uint16_t v) {
  uint16_t next = (uint16_t)((g_head + 1) & (RING_SIZE - 1));
  if (next == g_tail) { ++g_overruns; return; }
  g_ring[g_head] = v;
  g_head = next;
  ++g_samples;
}

// All of a set, or none of it.
static inline void ringPushSet() {
  uint16_t room = (uint16_t)((g_tail - g_head - 1) & (RING_SIZE - 1));
  if (room < g_scanLanes) { ++g_overruns; return; }
  for (uint8_t i = 0; i < g_scanLanes; ++i) ringPush(g_set[i]);
}

static inline bool ringPop(uint16_t& v) {
  if (g_tail == g_head) return false;
  v = g_ring[g_tail];
  g_tail = (uint16_t)((g_tail + 1) & (RING_SIZE - 1));
  return true;
}

#if defined(__AVR__)
ISR(ADC_vect) {
  uint8_t lo = ADCL;                 // ADCL first, it latches ADCH
  uint8_t hi = ADCH;
  TIFR1 |= _BV(OCF1B);               // clear the trigger flag or it refires
  uint16_t v = (uint16_t)((hi << 8) | lo);
  if (g_scanLanes <= 1) { ringPush(v); return; }
  g_set[g_setIdx] = v;
  if (++g_setIdx >= g_scanLanes) {
    g_setIdx = 0;
    ringPushSet();
  }
  // Point the multiplexer at the next lane while this conversion's result is
  // already in hand, which gives the sample and hold the whole trigger
  // interval to settle before the next one starts.
  ADMUX = (uint8_t)(_BV(REFS0) | (PIN_LANE[g_setIdx] - A0));
}
#endif

// ---------------------------------------------------------------------------
// Sampler. Timer1 in CTC mode sets the rate, compare match B triggers the ADC,
// the ADC completion interrupt moves the result into the ring. The prescaler
// is 64, which gives a 250 kHz ADC clock and a conversion every 54
// microseconds. The datasheet asks for 50 to 200 kHz for the full ten bits,
// so this trades some low order accuracy for the sample rate the acoustic
// front end needs. See Known Limitations in the README.
// ---------------------------------------------------------------------------
static void samplerStart(uint8_t pin, uint32_t rateHz, uint8_t lanes = 1) {
#if defined(__AVR__)
  noInterrupts();
  ADCSRA = 0;
  ADCSRB = 0;
  TCCR1A = 0;
  TCCR1B = 0;
  TCNT1  = 0;

  g_scanLanes = lanes;
  g_setIdx = 0;
  // N lanes means N conversions per level sample, so the trigger runs N times
  // faster. At four lanes that is 4000 conversions a second, which is about a
  // fifth of what this ADC can do at prescaler 64.
  uint16_t top = (uint16_t)((F_CPU / (rateHz * lanes)) - 1);
  OCR1A = top;
  OCR1B = (uint16_t)(top >> 1);
  TCCR1B = _BV(WGM12) | _BV(CS10);            // CTC on OCR1A, no prescale

  ADMUX  = _BV(REFS0) | (uint8_t)(pin - A0);  // AVcc reference, right adjusted
  ADCSRB = _BV(ADTS2) | _BV(ADTS0);           // trigger on timer1 compare B
  ADCSRA = _BV(ADEN) | _BV(ADATE) | _BV(ADIE) |
           _BV(ADPS2) | _BV(ADPS1);           // prescaler 64
  TIFR1 |= _BV(OCF1B);
  g_head = g_tail = 0;
  g_overruns = 0;
  g_samples = 0;
  interrupts();
#else
  // Portable fallback for boards without the AVR ADC block. It is paced in
  // loop() instead, which is good enough on parts that are ten times faster.
  (void)pin; (void)rateHz;
  g_head = g_tail = 0;
  g_overruns = 0;
  g_samples = 0;
#endif
}

static void samplerStop() {
#if defined(__AVR__)
  noInterrupts();
  ADCSRA = 0;
  ADCSRB = 0;
  TCCR1B = 0;
  interrupts();
#endif
}

#if !defined(__AVR__)
static uint32_t g_fallbackPeriodUs = 1000;
static uint32_t g_fallbackNext = 0;
static uint8_t  g_fallbackPin = A0;
static void samplerPoll() {
  uint32_t now = micros();
  if ((int32_t)(now - g_fallbackNext) < 0) return;
  g_fallbackNext += g_fallbackPeriodUs;
  ringPush((uint16_t)analogRead(g_fallbackPin));
}
#endif

// ---------------------------------------------------------------------------
// Runtime state. Debug is a runtime toggle, never a compile flag, so a board
// already glued inside an enclosure can still be asked what it is thinking.
// ---------------------------------------------------------------------------
static bool     g_debug   = false;
static bool     g_eye     = false;
static bool     g_cal     = false;
static bool     g_sinkEep = false;
static uint8_t  g_prof    = P_LIGHT_STD;
static bool     g_sound   = false;

static SpatialRx   g_light;    // one lane is the ordinary single patch link
static SoundRx     g_snd;
static SymbolClock g_clock;    // sound only: the light path owns its own
static Decoder     g_dec;
static uint8_t     g_lanes = 1;

static uint32_t g_lastBlockMs = 0;
static uint32_t g_recentBad   = 0;
static uint16_t g_eepWritten  = 0;
static uint16_t g_eepXferid   = 0;
static uint8_t  g_eyeSkip     = 0;
static uint8_t  g_key[AUTH_KEY_BYTES];
static bool     g_haveKey     = false;
static uint16_t g_authMicros  = 0;    // measured, not estimated. See /test.
static LinkReport g_link      = { LINK_DARK, CAUSE_NONE };

static void dbg(const __FlashStringHelper* s) {
  if (!g_debug) return;
  Serial.print(F("# "));
  Serial.println(s);
}

// ---------------------------------------------------------------------------
// Sinks. Serial streams every verified block as it lands. EEPROM keeps the
// payload for a board that will be unplugged before anyone reads it.
// ---------------------------------------------------------------------------
static void eepromBegin(uint16_t xferid) {
  g_eepXferid = xferid;
  g_eepWritten = 0;
  EEPROM.update(0, (uint8_t)(EEPROM_MAGIC >> 8));
  EEPROM.update(1, (uint8_t)(EEPROM_MAGIC & 0xFF));
  EEPROM.update(2, AIRGAP_VER_MAJOR);
  EEPROM.update(3, (uint8_t)(xferid >> 8));
  EEPROM.update(4, (uint8_t)(xferid & 0xFF));
  EEPROM.update(5, 0);
  EEPROM.update(6, 0);
}

static void eepromWrite(const uint8_t* p, uint8_t len) {
  for (uint8_t i = 0; i < len && g_eepWritten < EEPROM_CAP; ++i)
    EEPROM.update((int)(EEPROM_HEADER + g_eepWritten++), p[i]);
  EEPROM.update(5, (uint8_t)(g_eepWritten >> 8));
  EEPROM.update(6, (uint8_t)(g_eepWritten & 0xFF));
}

// ---------------------------------------------------------------------------
// Free RAM, measured rather than calculated.
//
// Authentication pushed this sketch close enough to the RAM ceiling that a
// figure from the linker is no longer good enough: the linker knows about
// globals, not about how deep the stack goes when an HMAC is verified inside
// the decoder while the sink is printing. So the gap between the globals and
// the stack is painted with a known byte at startup, and the low water mark
// is whatever is still unpainted later. That number is the truth about this
// board, and /stat prints it.
// ---------------------------------------------------------------------------
#if defined(__AVR__)
static const uint8_t RAM_CANARY = 0xC5;
extern uint8_t __heap_start;
extern void* __brkval;

static uint8_t* ramFloor() {
  return __brkval ? (uint8_t*)__brkval : (uint8_t*)&__heap_start;
}

static void ramPaint() {
  uint8_t* p = ramFloor();
  uint8_t* here = (uint8_t*)&p;          // close enough to the stack pointer
  if (here < p + 64) return;
  uint8_t* stop = here - 64;             // never paint the frame we are in
  while (p < stop) *p++ = RAM_CANARY;
}

static uint16_t ramLowWater() {
  uint8_t* p = ramFloor();
  uint16_t n = 0;
  while (p < (uint8_t*)RAMEND && *p == RAM_CANARY) { ++n; ++p; }
  return n;
}
#else
static void ramPaint() {}
static uint16_t ramLowWater() { return 0; }
#endif

// ---------------------------------------------------------------------------
// Key and replay window in EEPROM
// ---------------------------------------------------------------------------
static void authSave() {
  EEPROM.update(AUTH_BASE, (uint8_t)(AUTH_MAGIC >> 8));
  EEPROM.update(AUTH_BASE + 1, (uint8_t)(AUTH_MAGIC & 0xFF));
  for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i)
    EEPROM.update((int)(AUTH_BASE + 2 + i), g_key[i]);
}

static void replaySave() {
  uint32_t c = g_dec.lastCounter();
  uint16_t x = g_dec.lastXferid();
  EEPROM.update(AUTH_BASE + 34, (uint8_t)(c >> 24));
  EEPROM.update(AUTH_BASE + 35, (uint8_t)(c >> 16));
  EEPROM.update(AUTH_BASE + 36, (uint8_t)(c >> 8));
  EEPROM.update(AUTH_BASE + 37, (uint8_t)c);
  EEPROM.update(AUTH_BASE + 38, (uint8_t)(x >> 8));
  EEPROM.update(AUTH_BASE + 39, (uint8_t)x);
  g_dec.clearReplayDirty();
}

static void authLoad() {
  uint16_t magic = (uint16_t)((EEPROM.read(AUTH_BASE) << 8) |
                              EEPROM.read(AUTH_BASE + 1));
  if (magic != AUTH_MAGIC) { g_haveKey = false; return; }
  for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i)
    g_key[i] = EEPROM.read((int)(AUTH_BASE + 2 + i));
  g_haveKey = true;
  uint32_t c = ((uint32_t)EEPROM.read(AUTH_BASE + 34) << 24) |
               ((uint32_t)EEPROM.read(AUTH_BASE + 35) << 16) |
               ((uint32_t)EEPROM.read(AUTH_BASE + 36) << 8) |
               (uint32_t)EEPROM.read(AUTH_BASE + 37);
  uint16_t x = (uint16_t)((EEPROM.read(AUTH_BASE + 38) << 8) |
                          EEPROM.read(AUTH_BASE + 39));
  g_dec.setKey(g_key);
  g_dec.setReplayState(c, x);
}

static void authForget() {
  EEPROM.update(AUTH_BASE, 0xFF);
  EEPROM.update(AUTH_BASE + 1, 0xFF);
  for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i)
    EEPROM.update((int)(AUTH_BASE + 2 + i), 0xFF);
  for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i) g_key[i] = 0;
  g_haveKey = false;
  g_dec.setKey(0);
  g_dec.setRequireAuth(false);
}

class ConsoleSink : public BlockSink {
 public:
  void onBlock(const Header& h, const uint8_t* payload, uint8_t len) {
    g_lastBlockMs = millis();
    if (g_sinkEep) {
      if (h.xferid != g_eepXferid) eepromBegin(h.xferid);
      eepromWrite(payload, len);
    }
    Serial.print(F("D "));
    Serial.print(h.seq);
    Serial.print(' ');
    Serial.print(len);
    Serial.print(' ');
    for (uint8_t i = 0; i < len; ++i) {
      if (payload[i] < 16) Serial.print('0');
      Serial.print(payload[i], HEX);
    }
    Serial.println();
    // The ACK line the desktop tool parses in ASSISTED mode.
    Serial.print(F("ACK "));
    Serial.print(h.seq);
    Serial.print(' ');
    Serial.println(h.xferid, HEX);
    if (g_sinkEep && g_eepWritten >= EEPROM_CAP)
      Serial.println(F("# eeprom sink full at 900 bytes"));
  }

  void onBadBlock(uint8_t seq, uint16_t xferid) {
    ++g_recentBad;
    Serial.print(F("NAK "));
    Serial.print(seq);
    Serial.print(' ');
    Serial.print(xferid, HEX);
    Serial.println(F(" crc"));
  }

  // Deliberately not a NAK. A NAK says try again, and trying again is exactly
  // the wrong response to something that failed to prove who it was.
  void onAuthFail(uint8_t seq, uint16_t xferid, AuthFail why) {
    Serial.print(F("AUTHFAIL "));
    Serial.print(seq);
    Serial.print(' ');
    Serial.print(xferid, HEX);
    Serial.print(' ');
    Serial.println(authFailName(why));
  }
};

static ConsoleSink g_sink;

// ---------------------------------------------------------------------------
// Status LED. Four bands, four patterns, no numbers to read across a room.
//   LOCKED     solid
//   MARGINAL   fast blink, about five a second
//   SEARCHING  slow blink, about one a second
//   DARK/DEAF  one short flash every two seconds
// ---------------------------------------------------------------------------
static void ledUpdate(uint32_t now) {
  bool on = false;
  switch (g_link.state) {
    case LINK_LOCKED:    on = true; break;
    case LINK_MARGINAL:  on = ((now / 100) & 1) != 0; break;
    case LINK_SEARCHING: on = ((now / 500) & 1) != 0; break;
    default:             on = (now % 2000) < 60; break;
  }
  digitalWrite(PIN_LED, on ? HIGH : LOW);
}

static void linkPrint() {
  Serial.print(F("LINK "));
  Serial.print(linkStateName(g_link.state));
  if (g_link.cause != CAUSE_NONE) {
    Serial.print(' ');
    Serial.print(causeName(g_link.cause));
  }
  Serial.println();
}

static void statPrint() {
  const Profile* p = profile(g_prof);
  Serial.print(F("STAT "));
  Serial.print(p->name);
  Serial.print(F(" ok "));
  Serial.print(g_dec.blocksOk());
  Serial.print(F(" bad "));
  Serial.print(g_dec.blocksBad());
  Serial.print(F(" sfd "));
  Serial.print(g_dec.sfdHits());
  Serial.print(F(" eye "));
  Serial.print(g_dec.eyeOpen());
  Serial.print(F(" jit "));
  Serial.print(g_clock.jitterQ8());
  Serial.print(F(" fix "));
  Serial.print(g_dec.correctedBits());
  Serial.print(F(" over "));
  Serial.print(g_overruns);
  Serial.print(F(" auth "));
  if (!g_dec.requireAuth()) Serial.print(F("off"));
  else if (!g_haveKey)      Serial.print(F("on-nokey"));
  else                      Serial.print(F("on"));
  Serial.print(' ');
  Serial.print(g_dec.authOk());
  Serial.print('/');
  Serial.print(g_dec.authBad());
  Serial.print(F(" ctr "));
  Serial.print(g_dec.lastCounter());
  if (g_authMicros) {
    Serial.print(F(" verify_us "));
    Serial.print(g_authMicros);
  }
  if (!g_sound && g_lanes > 1) {
    Serial.print(F(" lanes "));
    Serial.print(g_lanes);
    Serial.print(F(" weakest "));
    Serial.print(g_light.weakestPkpk());
  }
  Serial.print(F(" ram_free "));
  Serial.print(ramLowWater());
  Serial.println();
}

// ---------------------------------------------------------------------------
// Front end plumbing
// ---------------------------------------------------------------------------
static void restartPhy() {
  const Profile* p = profile(g_prof);
  g_sound = (p->phy == PHY_SOUND);
  g_snd.reset();
  g_dec.reset();
  g_dec.setSink(&g_sink);
  if (g_sound) {
    g_clock.reset(p->halfQ8, SOUND_LANES);
  } else {
    g_light.reset(g_lanes, p->halfQ8);
  }
  g_recentBad = 0;
#if !defined(__AVR__)
  g_fallbackPin = g_sound ? PIN_SOUND : PIN_LIGHT;
  g_fallbackPeriodUs = g_sound ? (1000000UL / SOUND_FS) : 1000UL;
  g_fallbackNext = micros();
#endif
  samplerStart(g_sound ? PIN_SOUND : PIN_LANE[0],
               g_sound ? SOUND_FS : LEVEL_RATE_HZ,
               g_sound ? 1 : g_lanes);
  Serial.print(F("# phy "));
  Serial.print(g_sound ? F("sound") : F("light"));
  Serial.print(F(" profile "));
  Serial.print(p->name);
  if (!g_sound && g_lanes > 1) {
    Serial.print(F(" lanes "));
    Serial.print(g_lanes);
  }
  Serial.println();
}

static void eyeEmit(SymbolClock& clk, int16_t level) {
  if (!g_eye) return;
  if (++g_eyeSkip < 4) return;           // decimate to about 250 lines a second
  g_eyeSkip = 0;
  uint32_t half = clk.halfQ8();
  if (!half) return;
  uint32_t ph = (clk.phaseQ8() * 1000UL) / half;
  Serial.print(F("E "));
  Serial.print(ph);
  Serial.print(' ');
  Serial.println(level);
}

static void updateLink() {
  bool carrier = g_sound ? g_snd.carrier() : g_light.carrier();
  uint16_t mask = g_sound ? 90 : 40;
  SymbolClock& clk = g_sound ? g_clock : g_light.clock();
  g_link = assessLink(g_sound, carrier, g_dec.eyeOpen(), mask,
                      clk.jitterQ8(), clk.halfQ8(),
                      g_sound ? false : g_light.flicker(),
                      g_dec.samplesSinceSfd(), g_recentBad);
}

static void handleSound(uint16_t adc) {
  int16_t level = 0;
  bool transition = false;
  if (!g_snd.push(adc, level, transition)) return;
  eyeEmit(g_clock, level);
  int16_t half = 0;
  if (g_clock.push(level, transition, half)) g_dec.pushHalfSymbol(half);
  updateLink();
}

// One sample per lane, taken at the same instant. The multiplexer does the
// rest: with one lane it is the plain single patch path.
static void handleLightSet(const uint16_t* set) {
  g_light.push(set, g_dec);
  // The eye is drawn from the reference lane, which is the lane the symbol
  // clock is taken from and therefore the one the phase belongs to.
  eyeEmit(g_light.clock(), g_light.refLevel());
  updateLink();
}

// ---------------------------------------------------------------------------
// Calibration readout, ten times a second, so a sensor can be aimed by hand
// while watching numbers move.
// ---------------------------------------------------------------------------
static void calPrint() {
  if (g_sound) {
    Serial.print(F("CAL sound energy "));
    Serial.print(g_snd.energy());
    Serial.print(F(" floor "));
    Serial.print(g_snd.floorEnergy());
    Serial.print(F(" gate "));
    Serial.print(g_snd.gate());
    Serial.print(F(" carrier "));
    Serial.println(g_snd.carrier() ? F("yes") : F("no"));
  } else {
    // One line per lane, so a crosstalk walk can be read straight off the
    // console: with one patch lit, anything showing on another lane is
    // light landing where it should not.
    for (uint8_t i = 0; i < g_lanes; ++i) {
      const LightRx& r = g_light.rx(i);
      Serial.print(F("CAL light lane "));
      Serial.print(i);
      Serial.print(F(" min "));
      Serial.print(r.vmin());
      Serial.print(F(" max "));
      Serial.print(r.vmax());
      Serial.print(F(" pkpk "));
      Serial.print(r.pkpk());
      if (i == g_light.reference()) Serial.print(F(" ref"));
      Serial.println();
    }
    Serial.print(F("CAL light gate "));
    Serial.print(g_light.gate());
    Serial.print(F(" flicker "));
    Serial.println(g_light.flicker() ? F("yes") : F("no"));
  }
}

// ---------------------------------------------------------------------------
// On device self test. The host suite in tests/ is the thorough one, but a
// board in a drawer should still be able to prove its own arithmetic without
// a computer that has a compiler on it.
// ---------------------------------------------------------------------------
static const uint16_t kToneMark[32] PROGMEM = {
   512,  659,  569,  387,  406,  595,  651,  483,
   362,  483,  651,  595,  406,  387,  569,  659,
   512,  365,  455,  637,  618,  429,  373,  541,
   662,  541,  373,  429,  618,  637,  455,  365
};
static const uint16_t kToneSpace[32] PROGMEM = {
   512,  659,  455,  387,  618,  595,  373,  483,
   662,  483,  373,  595,  618,  387,  455,  659,
   512,  365,  569,  637,  406,  429,  651,  541,
   362,  541,  651,  429,  406,  637,  569,  365
};

// Stored vectors, lifted from tests/vectors.json so the board is checked
// against the other implementation rather than against itself.
static const uint8_t kShaAbc[32] PROGMEM = {
  0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,
  0x5d,0xae,0x22,0x23,0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,
  0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
};
static const uint8_t kShaEmpty[32] PROGMEM = {
  0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,
  0x99,0x6f,0xb9,0x24,0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,
  0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55
};
static const uint8_t kHmacRfc1[8] PROGMEM = {
  0x19,0x8a,0x60,0x7e,0xb4,0x4b,0xfb,0xc6
};
static const uint8_t kAuthKey[32] PROGMEM = {
  0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
  0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
  0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F
};
// seq 2 of 3, payload "provison", xferid 0x0BED, counter 1000, signed
static const uint8_t kSignedFrame[34] PROGMEM = {
  0xAA, 0xAA, 0xAA, 0xAA, 0x4B, 0x7A, 0x11, 0x02, 0x03, 0x88, 0x0B, 0xED,
  0x70, 0x72, 0x6F, 0x76, 0x69, 0x73, 0x6F, 0x6E, 0x00, 0x00, 0x03, 0xE8,
  0x9F, 0x43, 0x14, 0x26, 0x8E, 0xBD, 0xD9, 0x7D, 0x73, 0x1E
};
// "AIRGAP" through the Hamming encoder, from tests/vectors.json
static const uint8_t kFecWord[11] PROGMEM = {
  0x10, 0x0A, 0xBA, 0x05, 0x05, 0x96, 0x4C, 0x6B, 0xEA, 0xF7, 0xC0
};
static const uint8_t FRAME_MAX = 40;

static uint16_t loadFrame(const uint8_t* src, uint16_t n, uint8_t* out) {
  for (uint16_t i = 0; i < n; ++i) out[i] = pgm_read_byte(&src[i]);
  return n;
}

// A sink and a clean half symbol pusher, so the decoder can be exercised on
// device without any light or sound in the room.
class TestSink : public BlockSink {
 public:
  TestSink() : blocks(0), why(AUTHFAIL_NONE), counter(0), seq(0), n_(0) {}
  void onBlock(const Header& h, const uint8_t* p, uint8_t n) {
    ++blocks; counter = h.counter; seq = h.seq;
    n_ = (n > sizeof pl_) ? (uint8_t)sizeof pl_ : n;
    for (uint8_t i = 0; i < n_; ++i) pl_[i] = p[i];
  }
  void onAuthFail(uint8_t, uint16_t, AuthFail w) { why = w; }
  bool payloadIs(const char* want, uint8_t n) const {
    if (n != n_) return false;
    for (uint8_t i = 0; i < n; ++i) if (pl_[i] != (uint8_t)want[i]) return false;
    return true;
  }
  uint8_t  blocks;
  AuthFail why;
  uint32_t counter;
  uint8_t  seq;
 private:
  uint8_t pl_[MAX_PAYLOAD];
  uint8_t n_;
};

// Move the block to another sequence number and repair the CRC, which is
// what an attacker with a recording would send.
static void forgedFrame(uint8_t* f, uint16_t n) {
  f[7] ^= 0x01;
  uint16_t crc = 0xFFFF;
  for (uint16_t i = 6; i < (uint16_t)(n - 2); ++i) crc = crc16Update(crc, f[i]);
  f[n - 2] = (uint8_t)(crc >> 8);
  f[n - 1] = (uint8_t)(crc & 0xFF);
}

static void pushTestFrame(Decoder& d, const uint8_t* f, uint16_t n) {
  const int16_t HI = 400, LO = -400;
  d.pushHalfSymbol(LO); d.pushHalfSymbol(LO);
  for (uint16_t i = 0; i < n; ++i) {
    for (int8_t b = 7; b >= 0; --b) {
      if ((f[i] >> b) & 1) { d.pushHalfSymbol(LO); d.pushHalfSymbol(HI); }
      else                 { d.pushHalfSymbol(HI); d.pushHalfSymbol(LO); }
    }
  }
  d.pushHalfSymbol(LO); d.pushHalfSymbol(LO);
}

static uint16_t g_tPass = 0;
static uint16_t g_tFail = 0;

static void tck(const __FlashStringHelper* name, long got, long want) {
  if (got == want) { ++g_tPass; return; }
  ++g_tFail;
  Serial.print(F("  FAIL "));
  Serial.print(name);
  Serial.print(F(": got "));
  Serial.print(got);
  Serial.print(F(" want "));
  Serial.println(want);
}

static void tckTrue(const __FlashStringHelper* name, bool got) {
  tck(name, got ? 1 : 0, 1);
}

static int16_t toneLevel(const uint16_t* table, bool& carrierOut) {
  SoundRx rx;
  int16_t level = 0, last = 0;
  bool tr = false;
  for (uint16_t i = 0; i < 512; ++i) {
    uint16_t s = pgm_read_word(&table[i & 31]);
    if (rx.push(s, level, tr)) last = level;
  }
  carrierOut = rx.carrier();
  return last;
}

static void selfTest() {
  g_tPass = 0;
  g_tFail = 0;
  Serial.println(F("AIRGAP self test " AIRGAP_VERSION));

  // CRC-16/CCITT-FALSE against the vectors both implementations share.
  tck(F("crc.empty"), crc16((const uint8_t*)"", 0), 0xFFFF);
  tck(F("crc.A"), crc16((const uint8_t*)"A", 1), 0xB915);
  tck(F("crc.123456789"), crc16((const uint8_t*)"123456789", 9), 0x29B1);
  {
    uint8_t z[4] = { 0, 0, 0, 0 };
    tck(F("crc.zeros4"), crc16(z, 4), 0x84C0);
    uint8_t f[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    tck(F("crc.ones4"), crc16(f, 4), 0x1D0F);
    uint8_t a[3] = { 1, 2, 3 };
    uint8_t b[3] = { 1, 2, 4 };
    tckTrue(F("crc.differs"), crc16(a, 3) != crc16(b, 3));
    tckTrue(F("crc.update.matches"),
            crc16Update(crc16Update(crc16Update(0xFFFF, 1), 2), 3) == crc16(a, 3));
  }

  // Manchester round trip over a spread of byte values.
  {
    static const uint8_t vals[8] = { 0x00, 0xFF, 0xAA, 0x55, 0x01, 0x80, 0x3C, 0xA5 };
    for (uint8_t v = 0; v < 8; ++v) {
      uint8_t enc[2];
      manchesterEncodeByte(vals[v], enc);
      uint8_t out = 0;
      bool okAll = true;
      for (uint8_t i = 0; i < 8; ++i) {
        uint8_t idx = (uint8_t)(i * 2);
        bool first  = (enc[idx >> 3] >> (7 - (idx & 7))) & 1;
        bool second = (enc[(idx + 1) >> 3] >> (7 - ((idx + 1) & 7))) & 1;
        bool bit = false;
        if (!manchesterDecodePair(first, second, bit)) { okAll = false; break; }
        out = (uint8_t)((out << 1) | (bit ? 1 : 0));
      }
      tckTrue(F("manchester.roundtrip"), okAll && out == vals[v]);
    }
    bool bit = false;
    tckTrue(F("manchester.violation.low"), !manchesterDecodePair(false, false, bit));
    tckTrue(F("manchester.violation.high"), !manchesterDecodePair(true, true, bit));
    tckTrue(F("manchester.one"), manchesterDecodePair(false, true, bit) && bit);
    tckTrue(F("manchester.zero"), manchesterDecodePair(true, false, bit) && !bit);
  }

  // SFD correlator: exact, one bit wrong anywhere, two bits wrong nowhere.
  tckTrue(F("sfd.exact"), sfdHit(SFD_PATTERN));
  for (uint8_t b = 0; b < 16; b += 3)
    tckTrue(F("sfd.one.bit"), sfdHit((uint16_t)(SFD_PATTERN ^ (1u << b))));
  tckTrue(F("sfd.two.bits"), !sfdHit((uint16_t)(SFD_PATTERN ^ 0x0003)));
  tckTrue(F("sfd.inverted"), !sfdHit((uint16_t)~SFD_PATTERN));
  tckTrue(F("sfd.zero"), !sfdHit(0x0000));

  // Header pack and unpack, including the cases that must be refused.
  {
    Header h;
    h.ver = FRAME_VER; h.phy = PHY_SOUND; h.flags = FLAG_LAST;
    h.seq = 7; h.total = 9; h.len = 32; h.xferid = 0xBEEF;
    uint8_t raw[HEADER_BYTES];
    tckTrue(F("header.pack"), headerPack(h, raw));
    Header g;
    tckTrue(F("header.unpack"), headerUnpack(raw, g));
    tck(F("header.ver"), g.ver, FRAME_VER);
    tck(F("header.phy"), g.phy, PHY_SOUND);
    tck(F("header.flags"), g.flags, FLAG_LAST);
    tck(F("header.seq"), g.seq, 7);
    tck(F("header.total"), g.total, 9);
    tck(F("header.len"), g.len, 32);
    tck(F("header.xferid"), g.xferid, 0xBEEF);
    raw[3] = 33;                                  // payload longer than allowed
    tckTrue(F("header.reject.len"), !headerUnpack(raw, g));
    raw[3] = 32;
    raw[0] = (uint8_t)((15 << 4) | (PHY_LIGHT << 2));
    tckTrue(F("header.reject.ver"), !headerUnpack(raw, g));
  }

  // Hamming(7,4). The board decodes FEC and never encodes it, so the encoder
  // is not carried here either: the test works from a stored encoding of
  // "AIRGAP" out of tests/vectors.json and asks the decoder to get it back,
  // clean and then with a bit knocked out of every position in turn.
  {
    uint8_t enc[16], out[8];
    uint16_t fixed = 0;
    for (uint8_t i = 0; i < sizeof kFecWord; ++i) enc[i] = pgm_read_byte(&kFecWord[i]);
    tck(F("fec.size"), fecEncodedBytes(6), (long)sizeof kFecWord);
    tckTrue(F("fec.clean"),
            fecDecode(enc, sizeof kFecWord, 6, out, sizeof out, &fixed) &&
            out[0] == 'A' && out[1] == 'I' && out[2] == 'R' &&
            out[3] == 'G' && out[4] == 'A' && out[5] == 'P');

    bool allGood = true;
    for (uint8_t bit = 0; bit < 6 * 14; ++bit) {
      uint8_t tmp[16];
      for (uint8_t i = 0; i < sizeof kFecWord; ++i) tmp[i] = enc[i];
      tmp[bit >> 3] ^= (uint8_t)(1u << (7 - (bit & 7)));
      if (!fecDecode(tmp, sizeof kFecWord, 6, out, sizeof out, &fixed) ||
          out[0] != 'A' || out[5] != 'P')
        allGood = false;
    }
    tckTrue(F("fec.single.bit.repair"), allGood);

    // A burst, which the transposition interleaver is supposed to spread
    // across many codewords rather than concentrate in one.
    uint8_t burst[16];
    for (uint8_t i = 0; i < sizeof kFecWord; ++i) burst[i] = enc[i];
    burst[1] ^= 0xC0;
    tckTrue(F("fec.burst.repair"),
            fecDecode(burst, sizeof kFecWord, 6, out, sizeof out, &fixed) &&
            out[0] == 'A' && out[5] == 'P');
  }

  // Profile table. These numbers have to match the desktop tool exactly.
  for (uint8_t i = 0; i < P_COUNT; ++i) {
    const Profile* p = profile(i);
    tckTrue(F("profile.present"), p != 0 && p->halfMicros > 0 && p->halfQ8 > 0);
  }
  tck(F("profile.light.std.half"), (long)profile(P_LIGHT_STD)->halfMicros, 33333L);
  tck(F("profile.sound.std.half"), (long)profile(P_SOUND_STD)->halfMicros, 8000L);
  tck(F("profile.byname"), profileByName("SOUND-FAST"), P_SOUND_FAST);
  tck(F("profile.byname.bad"), profileByName("NOPE"), -1);

  // Goertzel against tones synthesised at build time and kept in flash.
  {
    bool carrier = false;
    int16_t mark = toneLevel(kToneMark, carrier);
    tckTrue(F("goertzel.mark.sign"), mark > 150);
    tckTrue(F("goertzel.mark.carrier"), carrier);
    int16_t space = toneLevel(kToneSpace, carrier);
    tckTrue(F("goertzel.space.sign"), space < -150);
    tckTrue(F("goertzel.space.carrier"), carrier);
    tckTrue(F("goertzel.separation"), (long)(mark - space) > 300);
  }

  // Silence must not look like a carrier.
  {
    SoundRx rx;
    int16_t level = 0;
    bool tr = false;
    for (uint16_t i = 0; i < 512; ++i) rx.push(512, level, tr);
    tckTrue(F("goertzel.silence"), !rx.carrier());
  }

  // The four worded bands, each reached on purpose.
  {
    LinkReport r = assessLink(false, false, 0, 40, 0, 8533, false, 9999, 0);
    tck(F("link.dark"), r.state, LINK_DARK);
    r = assessLink(true, false, 0, 90, 0, 2048, false, 9999, 0);
    tck(F("link.deaf"), r.state, LINK_DEAF);
    r = assessLink(false, true, 0, 40, 0, 8533, false, 9999, 0);
    tck(F("link.searching"), r.state, LINK_SEARCHING);
    r = assessLink(false, true, 200, 40, 100, 8533, false, 10, 0);
    tck(F("link.locked"), r.state, LINK_LOCKED);
    r = assessLink(false, true, 20, 40, 100, 8533, false, 10, 0);
    tck(F("link.marginal"), r.state, LINK_MARGINAL);
    tck(F("link.marginal.cause"), r.cause, CAUSE_LOW_CONTRAST);
    r = assessLink(false, true, 200, 40, 4000, 8533, false, 10, 0);
    tck(F("link.jitter.cause"), r.cause, CAUSE_TIMING_JITTER);
    r = assessLink(false, true, 200, 40, 100, 8533, true, 10, 0);
    tck(F("link.flicker.cause"), r.cause, CAUSE_AMBIENT_FLICKER);
  }

  // Frame layout, read off a stored vector. The board does not build frames,
  // so it does not carry a frame builder: that lives in airgap.py and is
  // checked against these same vectors by the host suites.
  {
    uint8_t frame[FRAME_MAX];
    uint16_t n = loadFrame(kSignedFrame, sizeof kSignedFrame, frame);
    tck(F("frame.preamble"), frame[0], 0xAA);
    tck(F("frame.sfd.hi"), frame[4], (long)(SFD_PATTERN >> 8));
    tck(F("frame.sfd.lo"), frame[5], (long)(SFD_PATTERN & 0xFF));
    tck(F("frame.bits"), frameBits(8, false, true), (long)(n * 8));
    Header h;
    tckTrue(F("frame.header.parses"), headerUnpack(frame + 6, h));
    tck(F("frame.header.seq"), h.seq, 2);
    tck(F("frame.header.len"), h.len, 8);
    tck(F("frame.header.auth"), (h.flags & FLAG_AUTH) ? 1 : 0, 1);
    tck(F("frame.header.xferid"), h.xferid, 0x0BED);
  }

  // Authentication. The host suites check the whole NIST and RFC 4231 lists
  // and compare the C++ against Python byte for byte. What matters here is
  // that THIS board, with its own compiler and its own word size, agrees.
  //
  // The frames below are lifted straight out of tests/vectors.json rather
  // than built here. That is deliberate twice over: the board is a receiver
  // and has no business carrying a transmitter around, and a test that
  // decodes a stored vector is checking against the other implementation
  // instead of against itself.
  {
    uint8_t d[SHA256_DIGEST];
    sha256((const uint8_t*)"abc", 3, d);
    bool same = true;
    for (uint8_t i = 0; i < 32; ++i)
      if (d[i] != pgm_read_byte(&kShaAbc[i])) same = false;
    tckTrue(F("sha256.abc"), same);

    sha256((const uint8_t*)"", 0, d);
    same = true;
    for (uint8_t i = 0; i < 32; ++i)
      if (d[i] != pgm_read_byte(&kShaEmpty[i])) same = false;
    tckTrue(F("sha256.empty"), same);

    // 65 bytes, because a block boundary is where a hash usually breaks, and
    // fed a byte at a time, because the buffering is the other place.
    uint8_t longer[65];
    for (uint8_t i = 0; i < 65; ++i) longer[i] = 'a';
    Sha256 s;
    sha256Init(s);
    for (uint8_t i = 0; i < 65; ++i) sha256Update(s, &longer[i], 1);
    uint8_t d2[SHA256_DIGEST];
    sha256Final(s, d2);
    sha256(longer, 65, d);
    tckTrue(F("sha256.bytewise.matches"), constantTimeEqual(d, d2, 32));

    uint8_t key[AUTH_KEY_BYTES];
    for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i) key[i] = 0x0b;
    uint32_t t0 = micros();
    hmacSha256(key, (const uint8_t*)"Hi There", 8, d);
    g_authMicros = (uint16_t)(micros() - t0);
    same = true;
    for (uint8_t i = 0; i < 8; ++i)
      if (d[i] != pgm_read_byte(&kHmacRfc1[i])) same = false;
    tckTrue(F("hmac.rfc4231.1"), same);

    tckTrue(F("ct.equal"), constantTimeEqual(d, d, 8));
    uint8_t flip[8];
    for (uint8_t i = 0; i < 8; ++i) flip[i] = d[i];
    flip[7] ^= 0x01;
    tckTrue(F("ct.last_byte"), !constantTimeEqual(d, flip, 8));
    flip[7] ^= 0x01; flip[0] ^= 0x80;
    tckTrue(F("ct.first_byte"), !constantTimeEqual(d, flip, 8));

    uint32_t fp = keyFingerprint(key);
    tckTrue(F("key.fingerprint.stable"), fp == keyFingerprint(key));
    key[0] ^= 0x01;
    tckTrue(F("key.fingerprint.differs"), fp != keyFingerprint(key));

    // Now the shared vectors, same key and same frame the host suites use.
    //
    // What is kept here and what is not was decided by flash, and the rule
    // used was: this board proves what only this board can prove. Its
    // compiler and its word size could get different arithmetic, so every
    // primitive is checked here. The decoder's behaviour is pure logic that
    // 422 host assertions already cover on the same source, so only the one
    // case worth seeing fail on real hardware is kept: a signed block is
    // accepted, and a forgery with the CRC repaired is not.
    for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i)
      key[i] = pgm_read_byte(&kAuthKey[i]);
    uint8_t frame[FRAME_MAX];
    uint16_t nF = loadFrame(kSignedFrame, sizeof kSignedFrame, frame);

    TestSink ts;
    Decoder dc;
    dc.setSink(&ts);
    dc.setKey(key);
    dc.setRequireAuth(true);
    pushTestFrame(dc, frame, nF);
    tckTrue(F("authvec.accepted"), ts.blocks == 1);
    tck(F("authvec.counter"), (long)ts.counter, 1000L);
    tckTrue(F("authvec.payload"), ts.payloadIs("provison", 8));
    tck(F("authvec.lenbyte"), frame[9], 0x88);

    // Header moved, CRC repaired, captured tag left in place. The case a CRC
    // cannot catch, and the only reason the tag is there at all.
    forgedFrame(frame, nF);
    TestSink ts2;
    Decoder d4;
    d4.setSink(&ts2);
    d4.setKey(key);
    pushTestFrame(d4, frame, nF);
    tckTrue(F("authvec.forgery_refused"), ts2.blocks == 0);
    tck(F("authvec.forgery_named"), ts2.why, AUTHFAIL_BAD_TAG);
    tck(F("authvec.forgery_not_crc"), (long)d4.blocksBad(), 0L);
  }

  // The sampler ring, which is the one piece of this file worth testing.
  {
    g_head = g_tail = 0;
    uint16_t v = 0;
    tckTrue(F("ring.empty"), !ringPop(v));
    ringPush(321);
    tckTrue(F("ring.roundtrip"), ringPop(v) && v == 321);
    for (uint16_t i = 0; i < RING_SIZE + 8; ++i) ringPush(i);
    tckTrue(F("ring.overrun.counted"), g_overruns > 0);
    g_head = g_tail = 0;
    g_overruns = 0;
  }

  if (g_authMicros) {
    Serial.print(F("one HMAC verification took "));
    Serial.print(g_authMicros);
    Serial.println(F(" microseconds on this board"));
  }
  Serial.print(F("self test "));
  Serial.print(g_tFail ? F("FAIL ") : F("PASS "));
  Serial.print(g_tPass);
  Serial.print('/');
  Serial.println(g_tPass + g_tFail);
}

// ---------------------------------------------------------------------------
// Console
// ---------------------------------------------------------------------------
static void help() {
  Serial.println(F("AIRGAP receiver " AIRGAP_VERSION));
  Serial.println(F("/mode light|sound      pick the PHY and restart the front end"));
  Serial.println(F("/profile <name>        LIGHT-SLOW STD FAST, SOUND-SLOW STD FAST"));
  Serial.println(F("/cal                   toggle the calibration readout"));
  Serial.println(F("/eye on|off            stream decimated samples for the eye"));
  Serial.println(F("/sink serial|eeprom    where verified payload goes"));
  Serial.println(F("/gate <counts>         carrier gate for the current PHY"));
  Serial.println(F("/ldr on|off            slow sensor policy, light only"));
  Serial.println(F("/lanes <n>             screen patches to read at once"));
  Serial.println(F("/key <64 hex>          store the authentication key"));
  Serial.println(F("/key clear             forget the key and turn auth off"));
  Serial.println(F("/key                   print the key fingerprint only"));
  Serial.println(F("/auth on|off           require authenticated blocks"));
  Serial.println(F("/authreset             reopen the replay window"));
  Serial.println(F("/debug on|off          runtime debug logging"));
  Serial.println(F("/stat                  one line of counters"));
  Serial.println(F("/dump                  print what the eeprom sink holds"));
  Serial.println(F("/test                  run the on device self test"));
  Serial.println(F("/help                  this"));
}

static int8_t hexNibble(char c) {
  if (c >= '0' && c <= '9') return (int8_t)(c - '0');
  if (c >= 'a' && c <= 'f') return (int8_t)(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return (int8_t)(c - 'A' + 10);
  return -1;
}

static bool argIsOn(const char* s) {
  return s && (s[0] == 'o' || s[0] == 'O') && (s[1] == 'n' || s[1] == 'N');
}

static void dumpEeprom() {
  uint16_t magic = (uint16_t)((EEPROM.read(0) << 8) | EEPROM.read(1));
  if (magic != EEPROM_MAGIC) {
    Serial.println(F("# eeprom holds nothing from AIRGAP"));
    return;
  }
  uint16_t xid = (uint16_t)((EEPROM.read(3) << 8) | EEPROM.read(4));
  uint16_t len = (uint16_t)((EEPROM.read(5) << 8) | EEPROM.read(6));
  if (len > EEPROM_CAP) len = EEPROM_CAP;
  Serial.print(F("# eeprom xferid "));
  Serial.print(xid, HEX);
  Serial.print(F(" bytes "));
  Serial.println(len);
  for (uint16_t i = 0; i < len; ++i) {
    uint8_t b = EEPROM.read((int)(EEPROM_HEADER + i));
    if (b < 16) Serial.print('0');
    Serial.print(b, HEX);
    if ((i & 31) == 31) Serial.println();
  }
  Serial.println();
}

static void command(char* line) {
  char* cmd = line;
  char* arg = strchr(line, ' ');
  if (arg) { *arg = 0; ++arg; while (*arg == ' ') ++arg; }

  if (!strcmp(cmd, "/help")) { help(); return; }
  if (!strcmp(cmd, "/test")) { samplerStop(); selfTest(); restartPhy(); return; }
  if (!strcmp(cmd, "/stat")) { statPrint(); linkPrint(); return; }
  if (!strcmp(cmd, "/dump")) { dumpEeprom(); return; }
  if (!strcmp(cmd, "/cal"))  {
    g_cal = !g_cal;
    Serial.println(g_cal ? F("# calibration on") : F("# calibration off"));
    return;
  }
  if (!strcmp(cmd, "/mode")) {
    if (!arg) { Serial.println(F("# /mode light|sound")); return; }
    bool wantSound = (arg[0] == 's' || arg[0] == 'S');
    g_prof = wantSound ? P_SOUND_STD : P_LIGHT_STD;
    restartPhy();
    return;
  }
  if (!strcmp(cmd, "/profile")) {
    if (!arg) { Serial.println(F("# /profile <name>")); return; }
    int8_t id = profileByName(arg);
    if (id < 0) { Serial.println(F("# unknown profile")); return; }
    if (profile((uint8_t)id)->phy == PHY_LIGHT && g_light.ldr() &&
        id != P_LIGHT_SLOW) {
      Serial.println(F("# LDR selected, refusing anything but LIGHT-SLOW"));
      return;
    }
    g_prof = (uint8_t)id;
    restartPhy();
    return;
  }
  if (!strcmp(cmd, "/eye")) {
    g_eye = argIsOn(arg);
    Serial.println(g_eye ? F("# eye on") : F("# eye off"));
    return;
  }
  if (!strcmp(cmd, "/sink")) {
    g_sinkEep = arg && arg[0] == 'e';
    if (g_sinkEep) {
      Serial.println(F("# sink eeprom, ceiling 900 bytes"));
      Serial.println(F("# warning: EEPROM cells are rated for about 100000"));
      Serial.println(F("# writes. This is for keeping a result, not for logging."));
      eepromBegin(0);
    } else {
      Serial.println(F("# sink serial"));
    }
    return;
  }
  if (!strcmp(cmd, "/gate")) {
    if (!arg) { Serial.println(F("# /gate <counts>")); return; }
    long v = atol(arg);
    if (g_sound) g_snd.setGateFloor((uint32_t)v); else g_light.setGate((uint16_t)v);
    Serial.println(F("# gate set"));
    return;
  }
  if (!strcmp(cmd, "/lanes")) {
    if (!arg) {
      Serial.print(F("# lanes "));
      Serial.print(g_lanes);
      Serial.print(F(" of "));
      Serial.print(SPATIAL_LANES_BUILT);
      Serial.println(F(" this build can hold"));
      return;
    }
    long v = atol(arg);
    if (v < 1 || v > SPATIAL_LANES_BUILT) {
      Serial.print(F("# this build carries "));
      Serial.print(SPATIAL_LANES_BUILT);
      Serial.println(F(" lane(s). See Known Limitations."));
      return;
    }
    g_lanes = (uint8_t)v;
    restartPhy();
    return;
  }
  if (!strcmp(cmd, "/ldr")) {
    bool on = argIsOn(arg);
    g_light.setLdr(on);
    if (on && !g_sound && g_prof != P_LIGHT_SLOW) {
      g_prof = P_LIGHT_SLOW;
      restartPhy();
    }
    Serial.println(on ? F("# LDR policy on, LIGHT-SLOW only")
                      : F("# LDR policy off"));
    return;
  }
  if (!strcmp(cmd, "/key")) {
    if (!arg) {
      if (g_haveKey) {
        Serial.print(F("# key fingerprint "));
        Serial.println(keyFingerprint(g_key), HEX);
        Serial.println(F("# the key itself is never printed back"));
      } else {
        Serial.println(F("# no key held"));
      }
      return;
    }
    if (!strcmp(arg, "clear")) {
      authForget();
      Serial.println(F("# key forgotten, auth off"));
      return;
    }
    uint8_t tmp[AUTH_KEY_BYTES];
    uint8_t n = 0;
    for (uint8_t i = 0; arg[i] && arg[i + 1] && n < AUTH_KEY_BYTES; i += 2) {
      int8_t hi = hexNibble(arg[i]), lo = hexNibble(arg[i + 1]);
      if (hi < 0 || lo < 0) { n = 0; break; }
      tmp[n++] = (uint8_t)((hi << 4) | lo);
    }
    if (n != AUTH_KEY_BYTES || arg[AUTH_KEY_BYTES * 2] != 0) {
      Serial.println(F("# /key wants exactly 64 hex characters"));
      return;
    }
    for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i) g_key[i] = tmp[i];
    g_haveKey = true;
    g_dec.setKey(g_key);
    authSave();
    Serial.print(F("# key stored, fingerprint "));
    Serial.println(keyFingerprint(g_key), HEX);
    Serial.println(F("# it sits in plain EEPROM. Anyone holding the board"));
    Serial.println(F("# can read it back out. See Known Limitations."));
    return;
  }
  if (!strcmp(cmd, "/auth")) {
    bool on = argIsOn(arg);
    if (on && !g_haveKey) {
      Serial.println(F("# no key held, use /key first"));
      return;
    }
    g_dec.setRequireAuth(on);
    Serial.println(on ? F("# auth required, unsigned blocks refused")
                      : F("# auth not required, anything that reaches the "
                          "sensor can write"));
    return;
  }
  if (!strcmp(cmd, "/authreset")) {
    // Deliberately needs the serial console, which means physical access.
    // Reopening the replay window over the air would make the window useless.
    g_dec.setReplayState(0, 0);
    replaySave();
    Serial.println(F("# replay window reopened, counter back to zero"));
    return;
  }
  if (!strcmp(cmd, "/debug")) {
    g_debug = argIsOn(arg);
    Serial.println(g_debug ? F("# debug on") : F("# debug off"));
    return;
  }
  Serial.println(F("# unknown command, try /help"));
}

static void consolePoll() {
  static char buf[80];   // "/key " plus 64 hex characters plus room
  static uint8_t n = 0;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      buf[n] = 0;
      if (n) command(buf);
      n = 0;
      continue;
    }
    if (n < sizeof(buf) - 1) buf[n++] = c;
  }
}

// ---------------------------------------------------------------------------
void setup() {
  ramPaint();
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  Serial.println();
  Serial.println(F("AIRGAP receiver " AIRGAP_VERSION));
  Serial.println(F("A one way link. Nothing here can talk back over the air."));
  help();
  restartPhy();
  authLoad();
  if (g_haveKey) {
    Serial.print(F("# key held, fingerprint "));
    Serial.println(keyFingerprint(g_key), HEX);
    Serial.println(F("# use /auth on to require it"));
  }
  dbg(F("front end started"));
}

void loop() {
#if !defined(__AVR__)
  samplerPoll();
#endif
  uint8_t budget = 64;                   // bound the drain so the console lives
  if (g_sound) {
    uint16_t s;
    while (budget-- && ringPop(s)) handleSound(s);
  } else {
    uint16_t set[SPATIAL_LANES_BUILT];
    while (budget) {
      uint16_t avail = (uint16_t)((g_head - g_tail) & (RING_SIZE - 1));
      if (avail < g_lanes) break;
      for (uint8_t i = 0; i < g_lanes; ++i) ringPop(set[i]);
      handleLightSet(set);
      budget = (uint8_t)(budget - g_lanes);
    }
  }

  consolePoll();

  uint32_t now = millis();
  ledUpdate(now);

  static uint32_t lastCal = 0;
  if (g_cal && now - lastCal >= 100) { lastCal = now; calPrint(); }

  // The replay window is persisted when it moves, which is once per transfer
  // rather than once per block. A cell rated for 100000 writes should not be
  // asked to do arithmetic homework.
  if (g_dec.replayStateDirty()) replaySave();

  static uint32_t lastLink = 0;
  static LinkState lastState = LINK_DARK;
  if (g_link.state != lastState || now - lastLink >= 1000) {
    lastState = g_link.state;
    lastLink = now;
    linkPrint();
  }

  // The recent bad count decays, so one failed block early in a session does
  // not keep the link reading MARGINAL for the rest of the afternoon.
  static uint32_t lastDecay = 0;
  if (now - lastDecay >= 5000) {
    lastDecay = now;
    if (g_recentBad) --g_recentBad;
  }

  // The optional button steps through the profiles for the current PHY, for
  // a board with no serial console attached.
  static uint32_t lastBtn = 0;
  if (digitalRead(PIN_BUTTON) == LOW && now - lastBtn > 400) {
    lastBtn = now;
    uint8_t first = g_sound ? P_SOUND_SLOW : P_LIGHT_SLOW;
    g_prof = (uint8_t)(first + ((g_prof - first + 1) % 3));
    restartPhy();
  }
}
