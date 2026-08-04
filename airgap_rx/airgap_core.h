// AIRGAP shared core: frame format, CRC, Manchester, SFD, symbol clock, FEC.
// AIRGAP :: airgap_core.h :: v1.4.1
//
// Hard requirement: this header and airgap_core.cpp contain zero Arduino API
// calls and zero Arduino headers. They compile on a host g++ so the entire
// protocol can be tested without hardware.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#ifndef AIRGAP_CORE_H
#define AIRGAP_CORE_H

#include <stdint.h>
#include <stddef.h>

#include "airgap_sha256.h"

namespace airgap {

// ---------------------------------------------------------------------------
// Version
// ---------------------------------------------------------------------------
#define AIRGAP_VERSION "1.4.1"
static const uint8_t AIRGAP_VER_MAJOR = 1;
static const uint8_t AIRGAP_VER_MINOR = 4;
static const uint8_t AIRGAP_VER_PATCH = 1;

// ---------------------------------------------------------------------------
// Protocol constants
// ---------------------------------------------------------------------------
static const uint16_t SFD_PATTERN     = 0x4B7A;
static const uint8_t  SFD_MAX_ERRORS  = 1;      // sliding correlator tolerance
static const uint8_t  PREAMBLE_SYMS   = 32;     // alternating 1010...
static const uint8_t  HEADER_BYTES    = 6;
static const uint8_t  MAX_PAYLOAD     = 32;
static const uint8_t  CRC_BYTES       = 2;
static const uint8_t  FEC_MAX_BYTES   = 56;    // ceil(14 * 32 / 8)
static const uint8_t  FRAME_VER       = 1;
static const uint16_t GAP_BITS        = 16;     // idle bit times between blocks

// Header flag bits. LAST and FEC live in the bottom two bits of header byte
// zero, where they have always been. AUTH is newer than the byte allocation
// and rides in bit 7 of the len byte instead, which was free because a
// payload length only ever runs 0 to 32.
//
// That placement is deliberate rather than convenient: a v1.0.0 receiver
// unpacks the len byte, sees a value over MAX_PAYLOAD and rejects the frame.
// An old receiver therefore cannot be handed an authenticated frame and be
// talked into treating it as an unauthenticated one.
static const uint8_t FLAG_LAST = 0x01;
static const uint8_t FLAG_FEC  = 0x02;
static const uint8_t FLAG_AUTH = 0x04;

// The authentication trailer: a 32 bit counter and a truncated tag.
//
// Eight bytes of tag is 64 bits. The full 32 byte tag would cost more than
// the payload it protects and would push a block past the 32 byte ceiling
// that RAM and resonator drift set. Against 64 bits, a forger on this
// channel gets one attempt every 50 seconds over LIGHT-STD and has to be in
// the room to make it, so the work factor is nowhere near the binding
// constraint. The counter is what stops the same recorded block being
// played back tomorrow.
static const uint8_t AUTH_COUNTER_BYTES = 4;
static const uint8_t AUTH_TAG_BYTES     = 8;
static const uint8_t AUTH_TRAILER_BYTES = AUTH_COUNTER_BYTES + AUTH_TAG_BYTES;

// Why a block can be turned away. Kept apart from a CRC failure on purpose:
// a bad CRC means the link is poor and the answer is to try again, while an
// authentication failure means something claimed to be you and was not.
// Those two want different faces on the instrument.
enum AuthFail {
  AUTHFAIL_NONE = 0,
  AUTHFAIL_MISSING,    // policy demands authentication, frame carried none
  AUTHFAIL_NO_KEY,     // frame was authenticated, receiver holds no key
  AUTHFAIL_BAD_TAG,    // tag did not verify under the key held
  AUTHFAIL_REPLAY      // tag verified, but the counter has been seen before
};
const char* authFailName(AuthFail f);

enum Phy   { PHY_LIGHT = 0, PHY_SOUND = 1 };

// Four worded bands. No percentages anywhere.
enum LinkState {
  LINK_DARK = 0,      // light PHY, below carrier gate
  LINK_DEAF,          // sound PHY, below carrier gate
  LINK_SEARCHING,     // carrier present, no SFD correlation yet
  LINK_MARGINAL,      // decoding, but eye in the mask or CRC failures present
  LINK_LOCKED         // eye open past the mask, CRC passing
};

// Named suspected cause for MARGINAL. Measured, not guessed.
enum Cause {
  CAUSE_NONE = 0,
  CAUSE_LOW_CONTRAST,
  CAUSE_TIMING_JITTER,
  CAUSE_CARRIER_WEAK,
  CAUSE_AMBIENT_FLICKER,
  CAUSE_CRC_FAILURES
};

const char* linkStateName(LinkState s);
const char* causeName(Cause c);

// ---------------------------------------------------------------------------
// Profiles. One table, shared by both implementations and mirrored in
// tests/vectors.json so the Python side cannot silently drift.
// The level stream that feeds the symbol clock runs at 1000 Hz for BOTH PHYs.
// ---------------------------------------------------------------------------
static const uint16_t LEVEL_RATE_HZ = 1000;

enum ProfileId {
  P_LIGHT_SLOW = 0, P_LIGHT_STD, P_LIGHT_FAST,
  P_SOUND_SLOW,     P_SOUND_STD, P_SOUND_FAST,
  P_COUNT
};

struct Profile {
  const char* name;
  uint8_t     phy;
  uint32_t    halfMicros;   // half symbol period in microseconds
  uint32_t    halfQ8;       // half symbol period in level samples, Q8 fixed point
};

const Profile* profile(uint8_t id);
int8_t profileByName(const char* name);          // -1 if unknown

uint32_t rawBitsPerThousand(uint8_t id);         // raw bps times 1000, integer safe
uint32_t payloadMillibytesPerSec(uint8_t id, uint8_t payloadLen); // B/s times 1000
uint16_t frameBits(uint8_t payloadLen, bool fec, bool auth = false);

// ---------------------------------------------------------------------------
// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final xor.
// ---------------------------------------------------------------------------
uint16_t crc16(const uint8_t* data, uint16_t len);
uint16_t crc16Update(uint16_t crc, uint8_t byte);

// ---------------------------------------------------------------------------
// Manchester, IEEE 802.3 convention: a 1 is low then high, a 0 is high then low.
// encodeByte writes 16 half symbols MSB first into out[0..1].
// ---------------------------------------------------------------------------
void   manchesterEncodeByte(uint8_t b, uint8_t out[2]);
bool   manchesterDecodePair(bool first, bool second, bool& bitOut); // false on violation

// ---------------------------------------------------------------------------
// Header
// ---------------------------------------------------------------------------
struct Header {
  uint8_t  ver;      // 4 bits
  uint8_t  phy;      // 2 bits
  uint8_t  flags;    // 3 bits, see FLAG_ above: two on the wire in byte 0,
                     // AUTH in bit 7 of the len byte
  uint8_t  seq;      // 8 bits
  uint8_t  total;    // 8 bits, 0 means streaming or unknown
  uint8_t  len;      // 8 bits, payload bytes in THIS block, 0..32
  uint16_t xferid;   // 16 bits
  uint32_t counter;  // NOT part of the six packed bytes. Carried in the
                     // authentication trailer and covered by the tag.
};

bool headerPack(const Header& h, uint8_t out[6]);
bool headerUnpack(const uint8_t in[6], Header& h);

// ---------------------------------------------------------------------------
// Hamming(7,4) with bit interleaving, used only when FLAG_FEC is set.
// Layout of one codeword, MSB first: d3 d2 d1 d0 p2 p1 p0
//   p0 = d0 ^ d1 ^ d2
//   p1 = d1 ^ d2 ^ d3
//   p2 = d0 ^ d1 ^ d3
// Each payload byte becomes two codewords (high nibble first) so n bytes
// become 14n bits. The bits are then interleaved by transposition: the
// codewords are written as rows of 7 and read out column by column, which
// spreads a burst across many codewords.
// ---------------------------------------------------------------------------
uint16_t fecEncodedBytes(uint8_t payloadLen);            // ceil(14 * len / 8)
uint16_t fecEncode(const uint8_t* in, uint8_t len, uint8_t* out, uint16_t cap);
bool     fecDecode(const uint8_t* in, uint16_t inBytes, uint8_t len,
                   uint8_t* out, uint16_t cap, uint16_t* correctedBits);

// ---------------------------------------------------------------------------
// Frame construction. Layout, all fields big endian, bits sent MSB first:
//   PREAMBLE 32 alternating symbols (0xAAAAAAAA as bits)
//   SFD      16 bits 0x4B7A
//   HEADER   6 bytes
//   PAYLOAD  0..32 bytes, FEC encoded when FLAG_FEC is set
//   CRC      16 bits over HEADER plus the ORIGINAL (unencoded) payload
// Returns the number of bytes written, or 0 on failure.
// ---------------------------------------------------------------------------
// key must be supplied when h.flags carries FLAG_AUTH and is ignored
// otherwise. The tag covers the six packed header bytes, then the counter,
// then the ORIGINAL payload, so it binds the sequence number, the transfer
// id, the flags and the length as well as the data.
uint16_t frameBuild(const Header& h, const uint8_t* payload,
                    uint8_t* out, uint16_t cap,
                    const uint8_t* key = 0);

// ---------------------------------------------------------------------------
// SFD sliding correlator helper
// ---------------------------------------------------------------------------
uint8_t popcount16(uint16_t v);
inline bool sfdHit(uint16_t shift) {
  return popcount16((uint16_t)(shift ^ SFD_PATTERN)) <= SFD_MAX_ERRORS;
}

// ---------------------------------------------------------------------------
// SymbolClock: turns a stream of DC removed level samples into a stream of
// integrated half symbol levels, with a first order phase locked loop driven
// by the transition flag the PHY supplies.
// ---------------------------------------------------------------------------
class SymbolClock {
 public:
  SymbolClock();
  // stride is how many level samples apart two INDEPENDENT measurements are.
  // The optical front end produces one independent sample per ADC sample, so
  // its stride is 1. The acoustic front end runs overlapping Goertzel windows
  // four hops long, so only every fourth window is independent: pass 4. The
  // overlapping windows are still used for transition timing, they are just
  // not double counted in the bit decision.
  void reset(uint32_t halfQ8, uint8_t stride = 1);
  // Returns true when a half symbol completed. halfOut is the mean level over
  // that half symbol. phaseAtSample is exposed for the eye diagram.
  bool push(int16_t level, bool transition, int16_t& halfOut);

  uint32_t phaseQ8() const { return phase_; }
  uint32_t halfQ8()  const { return half_; }
  int16_t  lastPhaseErrorQ8() const { return lastErr_; }
  uint16_t jitterQ8() const { return jitter_; }   // smoothed mean absolute error
  uint32_t transitions() const { return trans_; }

 private:
  uint32_t half_;
  uint32_t phase_;
  int32_t  acc_;
  uint16_t accN_;
  int16_t  lastErr_;
  uint16_t jitter_;
  uint32_t trans_;
  uint8_t  stride_;
  int16_t  prevLevel_;
  int16_t  ring_[16];
  uint8_t  ringPos_;
};

// ---------------------------------------------------------------------------
// Decoder: half symbol levels in, verified blocks out.
// Runs two Manchester alignments in parallel until one of them produces a
// frame whose CRC passes, then locks to that alignment.
// ---------------------------------------------------------------------------
class BlockSink {
 public:
  virtual ~BlockSink() {}
  virtual void onBlock(const Header& h, const uint8_t* payload, uint8_t len) = 0;
  virtual void onBadBlock(uint8_t seq, uint16_t xferid) { (void)seq; (void)xferid; }
  virtual void onAuthFail(uint8_t seq, uint16_t xferid, AuthFail why) {
    (void)seq; (void)xferid; (void)why;
  }
};

class Decoder {
 public:
  Decoder();
  void reset();
  void setSink(BlockSink* s) { sink_ = s; }
  void pushHalfSymbol(int16_t half);

  // Authentication. The key is borrowed, not copied: the caller owns the 32
  // bytes and the decoder only reads them, which keeps one copy of the key
  // in RAM instead of two.
  void setKey(const uint8_t* key32) { key_ = key32; }
  bool haveKey() const { return key_ != 0; }
  // Policy lives here rather than in the frame, because a frame cannot be
  // trusted to say whether it should have been trusted. With this set, an
  // unauthenticated block is refused no matter how clean it arrived.
  void setRequireAuth(bool on) { requireAuth_ = on; }
  bool requireAuth() const { return requireAuth_; }

  // Replay window. A transfer stamps every one of its blocks with the same
  // counter, so repeats within a transfer must be accepted while anything
  // from an earlier one must not. The rule: a strictly higher counter is
  // always accepted, an equal counter is accepted only while the transfer id
  // still matches. The caller persists these across power cycles.
  void setReplayState(uint32_t counter, uint16_t xferid) {
    lastCounter_ = counter; lastXferid_ = xferid;
  }
  uint32_t lastCounter() const { return lastCounter_; }
  uint16_t lastXferid()  const { return lastXferid_; }
  bool     replayStateDirty() const { return dirty_; }
  void     clearReplayDirty() { dirty_ = false; }

  // Entry points for a front end that has already turned half symbols into
  // bits, which is what the spatial multiplexer does: with several patches
  // read at once the bits arrive interleaved and cannot be handed over as a
  // single half symbol stream. alignment is 0 or 1 and selects which of the
  // two Manchester phase candidates the bit belongs to.
  void pushBitTo(int8_t alignment, bool bit);
  // True while that alignment is still hunting for a frame start, which is
  // how the multiplexer knows to stop striping and go back to looking.
  bool isHunting(int8_t alignment) const;

  uint32_t authOk()   const { return authOk_; }
  uint32_t authBad()  const { return authBad_; }
  AuthFail lastAuthFail() const { return lastFail_; }

  // statistics and readouts
  uint32_t blocksOk()   const { return ok_; }
  uint32_t blocksBad()  const { return bad_; }
  uint32_t sfdHits()    const { return sfd_; }
  uint16_t eyeOpen()    const { return eye_; }   // mean absolute half level
  int8_t   lockedAlignment() const { return locked_; }
  uint32_t samplesSinceSfd() const { return sinceSfd_; }
  uint16_t correctedBits() const { return fecFixed_; }

 private:
  struct Lane {
    uint16_t sfdShift;
    uint8_t  state;        // 0 hunt, 1 header, 2 body
    uint8_t  buf[HEADER_BYTES + FEC_MAX_BYTES + AUTH_TRAILER_BYTES + CRC_BYTES];
    uint16_t need;         // bytes wanted in current state
    uint16_t got;
    uint8_t  bitAcc;
    uint8_t  bitN;
    Header   hdr;
  };
  void laneBit(Lane& L, bool bit, int8_t which);
  void laneReset(Lane& L);

  Lane     lane_[2];
  int16_t  prevHalf_;
  bool     havePrev_;
  uint32_t n_;
  int8_t   locked_;
  BlockSink* sink_;
  uint32_t ok_, bad_, sfd_, sinceSfd_;
  uint32_t eyeAcc_;
  uint16_t eyeN_, eye_, fecFixed_;
  const uint8_t* key_;
  bool     requireAuth_, dirty_;
  uint32_t lastCounter_;
  uint16_t lastXferid_;
  uint32_t authOk_, authBad_;
  AuthFail lastFail_;
};

// ---------------------------------------------------------------------------
// LinkMonitor: turns measurements into one of the four worded bands.
// ---------------------------------------------------------------------------
struct LinkReport {
  LinkState state;
  Cause     cause;
};

LinkReport assessLink(bool soundPhy,
                      bool carrier,        // above the carrier gate
                      uint16_t eyeOpen,    // mean absolute half level
                      uint16_t eyeMask,    // mask threshold for this PHY
                      uint16_t jitterQ8,   // from the symbol clock
                      uint32_t halfQ8,
                      bool flicker,        // measured mains flicker, light only
                      uint32_t sinceSfd,   // half symbols since last SFD
                      uint32_t recentBad); // CRC failures in the recent window

}  // namespace airgap

#endif  // AIRGAP_CORE_H
