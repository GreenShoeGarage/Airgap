// AIRGAP shared core implementation. Pure C++, no Arduino API, host testable.
// AIRGAP :: airgap_core.cpp :: v1.4.1
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include "airgap_core.h"

namespace airgap {

// ---------------------------------------------------------------------------
// Profiles
// ---------------------------------------------------------------------------
// halfQ8 is the half symbol period expressed in 1000 Hz level samples, Q8.
// LIGHT profiles assume a 60 Hz display: 4, 2 and 1 frames per half symbol.
// SOUND profiles are 4, 2 and 1 Goertzel blocks of 4 ms per half symbol.
static const Profile kProfiles[P_COUNT] = {
  { "LIGHT-SLOW", PHY_LIGHT, 66667, 17067 },
  { "LIGHT-STD",  PHY_LIGHT, 33333,  8533 },
  { "LIGHT-FAST", PHY_LIGHT, 16667,  4267 },
  { "SOUND-SLOW", PHY_SOUND, 16000,  4096 },
  { "SOUND-STD",  PHY_SOUND,  8000,  2048 },
  { "SOUND-FAST", PHY_SOUND,  4000,  1024 }
};

const Profile* profile(uint8_t id) {
  if (id >= P_COUNT) return 0;
  return &kProfiles[id];
}

static bool strEqualCI(const char* a, const char* b) {
  while (*a && *b) {
    char ca = *a, cb = *b;
    if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 32);
    if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 32);
    if (ca != cb) return false;
    ++a; ++b;
  }
  return *a == 0 && *b == 0;
}

int8_t profileByName(const char* name) {
  for (uint8_t i = 0; i < P_COUNT; ++i)
    if (strEqualCI(name, kProfiles[i].name)) return (int8_t)i;
  return -1;
}

uint16_t frameBits(uint8_t payloadLen, bool fec, bool auth) {
  uint16_t body = fec ? fecEncodedBytes(payloadLen) : payloadLen;
  uint16_t trailer = auth ? AUTH_TRAILER_BYTES : 0;
  return (uint16_t)(PREAMBLE_SYMS + 16 + 8u * HEADER_BYTES +
                    8u * body + 8u * trailer + 16u);
}

uint32_t rawBitsPerThousand(uint8_t id) {
  const Profile* p = profile(id);
  if (!p) return 0;
  // raw bps = 1e6 / (2 * halfMicros). Times 1000 for integer reporting.
  return (uint32_t)(1000000000UL / (2UL * p->halfMicros));
}

uint32_t payloadMillibytesPerSec(uint8_t id, uint8_t payloadLen) {
  const Profile* p = profile(id);
  if (!p || payloadLen == 0) return 0;
  uint32_t total = (uint32_t)frameBits(payloadLen, false) + GAP_BITS;
  // bytes per second times 1000:
  //   payloadLen bytes per (total bits * 2 * halfMicros) microseconds
  uint64_t us = (uint64_t)total * 2ULL * (uint64_t)p->halfMicros;
  return (uint32_t)(((uint64_t)payloadLen * 1000000000ULL) / us);
}

const char* linkStateName(LinkState s) {
  switch (s) {
    case LINK_DARK:      return "DARK";
    case LINK_DEAF:      return "DEAF";
    case LINK_SEARCHING: return "SEARCHING";
    case LINK_MARGINAL:  return "MARGINAL";
    case LINK_LOCKED:    return "LOCKED";
  }
  return "?";
}

const char* causeName(Cause c) {
  switch (c) {
    case CAUSE_NONE:            return "";
    case CAUSE_LOW_CONTRAST:    return "low contrast";
    case CAUSE_TIMING_JITTER:   return "timing jitter";
    case CAUSE_CARRIER_WEAK:    return "carrier weak";
    case CAUSE_AMBIENT_FLICKER: return "ambient flicker detected";
    case CAUSE_CRC_FAILURES:    return "CRC failures";
  }
  return "";
}

const char* authFailName(AuthFail f) {
  switch (f) {
    case AUTHFAIL_MISSING: return "not authenticated";
    case AUTHFAIL_NO_KEY:  return "no key held";
    case AUTHFAIL_BAD_TAG: return "tag did not verify";
    case AUTHFAIL_REPLAY:  return "counter already used";
    default:               return "none";
  }
}

// ---------------------------------------------------------------------------
// CRC-16/CCITT-FALSE
// ---------------------------------------------------------------------------
uint16_t crc16Update(uint16_t crc, uint8_t byte) {
  crc ^= (uint16_t)byte << 8;
  for (uint8_t i = 0; i < 8; ++i)
    crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
  return crc;
}

uint16_t crc16(const uint8_t* data, uint16_t len) {
  uint16_t crc = 0xFFFF;
  for (uint16_t i = 0; i < len; ++i) crc = crc16Update(crc, data[i]);
  return crc;
}

// ---------------------------------------------------------------------------
// Manchester, 802.3: a 1 is low then high, a 0 is high then low.
// ---------------------------------------------------------------------------
void manchesterEncodeByte(uint8_t b, uint8_t out[2]) {
  uint16_t v = 0;
  for (int8_t i = 7; i >= 0; --i) {
    bool bit = (b >> i) & 1;
    v <<= 2;
    v |= bit ? 0x1 : 0x2;   // 1 -> 01, 0 -> 10
  }
  out[0] = (uint8_t)(v >> 8);
  out[1] = (uint8_t)(v & 0xFF);
}

bool manchesterDecodePair(bool first, bool second, bool& bitOut) {
  if (first == second) return false;   // coding violation
  bitOut = (!first && second);         // low then high is a 1
  return true;
}

// ---------------------------------------------------------------------------
// Header pack and unpack
// ---------------------------------------------------------------------------
bool headerPack(const Header& h, uint8_t out[6]) {
  if (h.ver > 0x0F || h.phy > 0x03 || h.flags > 0x07) return false;
  if (h.len > MAX_PAYLOAD) return false;
  out[0] = (uint8_t)((h.ver << 4) | (h.phy << 2) | (h.flags & 0x03));
  out[1] = h.seq;
  out[2] = h.total;
  out[3] = (uint8_t)(h.len | ((h.flags & FLAG_AUTH) ? 0x80 : 0x00));
  out[4] = (uint8_t)(h.xferid >> 8);
  out[5] = (uint8_t)(h.xferid & 0xFF);
  return true;
}

bool headerUnpack(const uint8_t in[6], Header& h) {
  h.ver    = (uint8_t)(in[0] >> 4);
  h.phy    = (uint8_t)((in[0] >> 2) & 0x03);
  h.flags  = (uint8_t)(in[0] & 0x03);
  h.seq    = in[1];
  h.total  = in[2];
  h.len    = (uint8_t)(in[3] & 0x7F);
  if (in[3] & 0x80) h.flags |= FLAG_AUTH;
  h.xferid = (uint16_t)(((uint16_t)in[4] << 8) | in[5]);
  h.counter = 0;
  return (h.ver == FRAME_VER) && (h.len <= MAX_PAYLOAD);
}

// ---------------------------------------------------------------------------
// Hamming(7,4) with transposition interleaving
// ---------------------------------------------------------------------------
static uint8_t hammingEncodeNibble(uint8_t n) {
  uint8_t d0 = (n >> 0) & 1, d1 = (n >> 1) & 1;
  uint8_t d2 = (n >> 2) & 1, d3 = (n >> 3) & 1;
  uint8_t p0 = (uint8_t)(d0 ^ d1 ^ d2);
  uint8_t p1 = (uint8_t)(d1 ^ d2 ^ d3);
  uint8_t p2 = (uint8_t)(d0 ^ d1 ^ d3);
  return (uint8_t)((d3 << 6) | (d2 << 5) | (d1 << 4) | (d0 << 3) |
                   (p2 << 2) | (p1 << 1) | p0);
}

// syndrome value -> bit position in the codeword, 0xFF means no error
static const uint8_t kSyndrome[8] = { 0xFF, 0, 1, 5, 2, 3, 6, 4 };

static uint8_t hammingDecodeCodeword(uint8_t cw, uint8_t* corrected) {
  uint8_t p0 = (cw >> 0) & 1, p1 = (cw >> 1) & 1, p2 = (cw >> 2) & 1;
  uint8_t d0 = (cw >> 3) & 1, d1 = (cw >> 4) & 1;
  uint8_t d2 = (cw >> 5) & 1, d3 = (cw >> 6) & 1;
  uint8_t s0 = (uint8_t)(p0 ^ d0 ^ d1 ^ d2);
  uint8_t s1 = (uint8_t)(p1 ^ d1 ^ d2 ^ d3);
  uint8_t s2 = (uint8_t)(p2 ^ d0 ^ d1 ^ d3);
  uint8_t syn = (uint8_t)((s2 << 2) | (s1 << 1) | s0);
  if (syn) {
    uint8_t pos = kSyndrome[syn];
    if (pos != 0xFF) { cw ^= (uint8_t)(1u << pos); if (corrected) (*corrected)++; }
  }
  return (uint8_t)(((cw >> 3) & 0x0F));
}

uint16_t fecEncodedBytes(uint8_t payloadLen) {
  uint16_t bits = (uint16_t)payloadLen * 14u;
  return (uint16_t)((bits + 7u) / 8u);
}

uint16_t fecEncode(const uint8_t* in, uint8_t len, uint8_t* out, uint16_t cap) {
  uint16_t need = fecEncodedBytes(len);
  if (need > cap) return 0;
  for (uint16_t i = 0; i < need; ++i) out[i] = 0;
  uint16_t rows = (uint16_t)len * 2u;             // codewords
  uint16_t idx = 0;
  for (uint8_t col = 0; col < 7; ++col) {
    for (uint16_t r = 0; r < rows; ++r) {
      uint8_t nib = (r & 1) ? (uint8_t)(in[r >> 1] & 0x0F)
                            : (uint8_t)(in[r >> 1] >> 4);
      uint8_t cw = hammingEncodeNibble(nib);
      uint8_t bit = (uint8_t)((cw >> (6 - col)) & 1);
      if (bit) out[idx >> 3] |= (uint8_t)(0x80u >> (idx & 7));
      ++idx;
    }
  }
  return need;
}

bool fecDecode(const uint8_t* in, uint16_t inBytes, uint8_t len,
               uint8_t* out, uint16_t cap, uint16_t* correctedBits) {
  if (len > cap) return false;
  if (inBytes != fecEncodedBytes(len)) return false;
  uint16_t rows = (uint16_t)len * 2u;
  if (rows == 0) return true;
  // Rebuild codewords from the interleaved bit stream.
  uint8_t cw[MAX_PAYLOAD * 2];
  for (uint16_t r = 0; r < rows; ++r) cw[r] = 0;
  uint16_t idx = 0;
  for (uint8_t col = 0; col < 7; ++col) {
    for (uint16_t r = 0; r < rows; ++r) {
      uint8_t bit = (uint8_t)((in[idx >> 3] >> (7 - (idx & 7))) & 1);
      cw[r] = (uint8_t)(cw[r] | (bit << (6 - col)));
      ++idx;
    }
  }
  for (uint16_t r = 0; r < rows; ++r) {
    uint8_t corr = 0;
    uint8_t nib = hammingDecodeCodeword(cw[r], &corr);
    if (correctedBits) *correctedBits = (uint16_t)(*correctedBits + corr);
    if (r & 1) out[r >> 1] = (uint8_t)(out[r >> 1] | nib);
    else       out[r >> 1] = (uint8_t)(nib << 4);
  }
  return true;
}

// ---------------------------------------------------------------------------
// Frame construction
// ---------------------------------------------------------------------------
uint16_t frameBuild(const Header& h, const uint8_t* payload,
                    uint8_t* out, uint16_t cap, const uint8_t* key) {
  uint8_t hdr[HEADER_BYTES];
  if (!headerPack(h, hdr)) return 0;
  bool fec  = (h.flags & FLAG_FEC) != 0;
  bool auth = (h.flags & FLAG_AUTH) != 0;
  if (auth && !key) return 0;
  uint16_t body = fec ? fecEncodedBytes(h.len) : h.len;
  uint16_t trailer = auth ? AUTH_TRAILER_BYTES : 0;
  uint16_t total = (uint16_t)(4 + 2 + HEADER_BYTES + body + trailer + CRC_BYTES);
  if (total > cap) return 0;

  uint16_t i = 0;
  out[i++] = 0xAA; out[i++] = 0xAA; out[i++] = 0xAA; out[i++] = 0xAA;  // preamble
  out[i++] = (uint8_t)(SFD_PATTERN >> 8);
  out[i++] = (uint8_t)(SFD_PATTERN & 0xFF);
  for (uint8_t k = 0; k < HEADER_BYTES; ++k) out[i++] = hdr[k];

  if (fec) {
    if (fecEncode(payload, h.len, out + i, (uint16_t)(cap - i)) == 0 && h.len)
      return 0;
    i = (uint16_t)(i + body);
  } else {
    for (uint8_t k = 0; k < h.len; ++k) out[i++] = payload[k];
  }

  uint16_t trailerAt = i;
  if (auth) {
    uint8_t ctr[AUTH_COUNTER_BYTES];
    ctr[0] = (uint8_t)(h.counter >> 24); ctr[1] = (uint8_t)(h.counter >> 16);
    ctr[2] = (uint8_t)(h.counter >> 8);  ctr[3] = (uint8_t)(h.counter);
    for (uint8_t k = 0; k < AUTH_COUNTER_BYTES; ++k) out[i++] = ctr[k];

    // The tag covers the packed header, the counter and the ORIGINAL payload.
    // Never the FEC encoded form, for the same reason the CRC does not: the
    // tag is a statement about the data, not about its wrapping.
    uint8_t tag[SHA256_DIGEST];
    Hmac mac;
    hmacInit(mac, key);
    hmacUpdate(mac, hdr, HEADER_BYTES);
    hmacUpdate(mac, ctr, AUTH_COUNTER_BYTES);
    if (h.len) hmacUpdate(mac, payload, h.len);
    hmacFinal(mac, tag);
    for (uint8_t k = 0; k < AUTH_TAG_BYTES; ++k) out[i++] = tag[k];
  }

  // CRC is computed over the header, the ORIGINAL payload and the whole
  // authentication trailer, never the FEC encoded form. Including the
  // trailer matters: without it, noise landing on the tag would surface as
  // an authentication failure, and a link problem must never be reported as
  // somebody lying to you.
  uint16_t crc = 0xFFFF;
  for (uint8_t k = 0; k < HEADER_BYTES; ++k) crc = crc16Update(crc, hdr[k]);
  for (uint8_t k = 0; k < h.len; ++k)        crc = crc16Update(crc, payload[k]);
  for (uint16_t k = 0; k < trailer; ++k)     crc = crc16Update(crc, out[trailerAt + k]);
  out[i++] = (uint8_t)(crc >> 8);
  out[i++] = (uint8_t)(crc & 0xFF);
  return i;
}

// ---------------------------------------------------------------------------
// popcount
// ---------------------------------------------------------------------------
uint8_t popcount16(uint16_t v) {
  uint8_t c = 0;
  while (v) { v &= (uint16_t)(v - 1); ++c; }
  return c;
}

// ---------------------------------------------------------------------------
// SymbolClock
// ---------------------------------------------------------------------------
SymbolClock::SymbolClock() { reset(8533, 1); }

void SymbolClock::reset(uint32_t halfQ8, uint8_t stride) {
  half_ = halfQ8 ? halfQ8 : 1;
  phase_ = 0; acc_ = 0; accN_ = 0; lastErr_ = 0; jitter_ = 0; trans_ = 0;
  stride_ = stride ? stride : 1;
  prevLevel_ = 0;
  ringPos_ = 0;
  for (uint8_t i = 0; i < 16; ++i) ring_[i] = 0;
}

bool SymbolClock::push(int16_t level, bool transition, int16_t& halfOut) {
  acc_ += level;
  ++accN_;
  ring_[ringPos_] = level;
  ringPos_ = (uint8_t)((ringPos_ + 1) & 15);
  phase_ += 256;

  if (transition) {
    ++trans_;
    // A transition should land on a half symbol boundary, which is phase 0.
    // The crossing itself happened somewhere between the previous level
    // sample and this one, so interpolate it rather than rounding to the
    // sample grid. At the fastest profiles there are only four level samples
    // in a half symbol and that rounding would be a quarter of the budget.
    int32_t p = (int32_t)phase_;
    int32_t a = prevLevel_ < 0 ? -(int32_t)prevLevel_ : (int32_t)prevLevel_;
    int32_t b = level < 0 ? -(int32_t)level : (int32_t)level;
    if (a + b > 0) p -= (256 * b) / (a + b);
    int32_t err = (p > (int32_t)(half_ / 2)) ? (p - (int32_t)half_) : p;
    // First order loop: pull a quarter of the error out each time.
    int32_t corr = err / 4;
    int32_t np = (int32_t)phase_ - corr;
    if (np < 0) np += (int32_t)half_;
    if (np < 0) np = 0;
    phase_ = (uint32_t)np;
    lastErr_ = (int16_t)err;
    uint16_t mag = (uint16_t)(err < 0 ? -err : err);
    jitter_ = (uint16_t)(((uint32_t)jitter_ * 7u + mag) / 8u);
  }

  if (phase_ >= half_) {
    phase_ -= half_;
    if (stride_ <= 1) {
      halfOut = (int16_t)(accN_ ? (acc_ / (int32_t)accN_) : 0);
    } else {
      // Walk back from the boundary taking one sample per stride, so the
      // windows tile this half symbol instead of overlapping into the last one.
      // The walk starts half a window back rather than at the newest sample:
      // a front end that integrates over a window of stride samples carries a
      // group delay of half that window, so the transitions the clock locks to
      // arrive that much later than the symbol edge that caused them.
      int32_t sum = 0;
      uint8_t used = 0;
      for (uint8_t k = (uint8_t)(stride_ / 2); k < accN_ && k < 16;
           k = (uint8_t)(k + stride_)) {
        uint8_t idx = (uint8_t)((ringPos_ + 15 - k) & 15);
        sum += ring_[idx];
        ++used;
      }
      halfOut = (int16_t)(used ? (sum / (int32_t)used) : 0);
    }
    acc_ = 0; accN_ = 0;
    prevLevel_ = level;
    return true;
  }
  prevLevel_ = level;
  return false;
}

// ---------------------------------------------------------------------------
// Decoder
// ---------------------------------------------------------------------------
Decoder::Decoder() : sink_(0), key_(0), requireAuth_(false), dirty_(false),
                     lastCounter_(0), lastXferid_(0) {
  // Note what reset() does NOT touch: the key, the policy and the replay
  // window. Those are configuration and persistence, and losing them because
  // the front end restarted would be a security bug wearing a housekeeping
  // costume.
  reset();
}

void Decoder::laneReset(Lane& L) {
  L.state = 0; L.need = 0; L.got = 0; L.bitAcc = 0; L.bitN = 0;
}

void Decoder::reset() {
  for (uint8_t i = 0; i < 2; ++i) { lane_[i].sfdShift = 0; laneReset(lane_[i]); }
  prevHalf_ = 0; havePrev_ = false; n_ = 0; locked_ = -1;
  ok_ = 0; bad_ = 0; sfd_ = 0; sinceSfd_ = 0;
  eyeAcc_ = 0; eyeN_ = 0; eye_ = 0; fecFixed_ = 0;
  authOk_ = 0; authBad_ = 0; lastFail_ = AUTHFAIL_NONE;
}

void Decoder::pushBitTo(int8_t alignment, bool bit) {
  if (alignment < 0 || alignment > 1) return;
  laneBit(lane_[alignment], bit, alignment);
}

bool Decoder::isHunting(int8_t alignment) const {
  if (alignment < 0 || alignment > 1) return true;
  return lane_[alignment].state == 0;
}

void Decoder::laneBit(Lane& L, bool bit, int8_t which) {
  if (L.state == 0) {
    L.sfdShift = (uint16_t)((L.sfdShift << 1) | (bit ? 1u : 0u));
    if (sfdHit(L.sfdShift)) {
      ++sfd_;
      sinceSfd_ = 0;
      L.state = 1; L.need = HEADER_BYTES; L.got = 0; L.bitAcc = 0; L.bitN = 0;
    }
    return;
  }

  L.bitAcc = (uint8_t)((L.bitAcc << 1) | (bit ? 1u : 0u));
  if (++L.bitN < 8) return;
  L.bitN = 0;
  L.buf[L.got++] = L.bitAcc;
  L.bitAcc = 0;
  if (L.got < L.need) return;

  if (L.state == 1) {
    if (!headerUnpack(L.buf, L.hdr)) { L.sfdShift = 0; laneReset(L); return; }
    bool fec = (L.hdr.flags & FLAG_FEC) != 0;
    uint16_t body = fec ? fecEncodedBytes(L.hdr.len) : L.hdr.len;
    uint16_t trailer = (L.hdr.flags & FLAG_AUTH) ? AUTH_TRAILER_BYTES : 0;
    L.state = 2;
    L.need = (uint16_t)(HEADER_BYTES + body + trailer + CRC_BYTES);
    return;
  }

  // state 2: a complete block is in the buffer
  bool fec = (L.hdr.flags & FLAG_FEC) != 0;
  uint16_t body = fec ? fecEncodedBytes(L.hdr.len) : L.hdr.len;
  uint8_t payload[MAX_PAYLOAD];
  bool okBody = true;
  if (fec) {
    okBody = fecDecode(L.buf + HEADER_BYTES, body, L.hdr.len,
                       payload, MAX_PAYLOAD, &fecFixed_);
  } else {
    for (uint8_t k = 0; k < L.hdr.len; ++k) payload[k] = L.buf[HEADER_BYTES + k];
  }

  bool auth = (L.hdr.flags & FLAG_AUTH) != 0;
  uint16_t trailer = auth ? AUTH_TRAILER_BYTES : 0;
  const uint8_t* tr = L.buf + HEADER_BYTES + body;

  uint16_t crc = 0xFFFF;
  for (uint8_t k = 0; k < HEADER_BYTES; ++k) crc = crc16Update(crc, L.buf[k]);
  for (uint8_t k = 0; k < L.hdr.len; ++k)    crc = crc16Update(crc, payload[k]);
  for (uint16_t k = 0; k < trailer; ++k)     crc = crc16Update(crc, tr[k]);
  uint16_t got = (uint16_t)(((uint16_t)L.buf[HEADER_BYTES + body + trailer] << 8) |
                             L.buf[HEADER_BYTES + body + trailer + 1]);

  if (!okBody || crc != got) {
    // The link failed, not the sender. Say so, and say nothing about
    // authentication: a tag cannot be judged on bytes that arrived wrong.
    ++bad_;
    if (sink_) sink_->onBadBlock(L.hdr.seq, L.hdr.xferid);
    L.sfdShift = 0;
    laneReset(L);
    return;
  }

  AuthFail fail = AUTHFAIL_NONE;
  if (auth) {
    if (!key_) {
      fail = AUTHFAIL_NO_KEY;
    } else {
      uint32_t ctr = ((uint32_t)tr[0] << 24) | ((uint32_t)tr[1] << 16) |
                     ((uint32_t)tr[2] << 8) | (uint32_t)tr[3];
      uint8_t tag[SHA256_DIGEST];
      Hmac mac;
      hmacInit(mac, key_);
      hmacUpdate(mac, L.buf, HEADER_BYTES);
      hmacUpdate(mac, tr, AUTH_COUNTER_BYTES);
      if (L.hdr.len) hmacUpdate(mac, payload, L.hdr.len);
      hmacFinal(mac, tag);
      if (!constantTimeEqual(tag, tr + AUTH_COUNTER_BYTES, AUTH_TAG_BYTES)) {
        fail = AUTHFAIL_BAD_TAG;
      } else if (ctr < lastCounter_ ||
                 (ctr == lastCounter_ && L.hdr.xferid != lastXferid_)) {
        // A verified tag on a counter that has already been used is the
        // signature of a recording being played back, so it is called out
        // separately from a forgery.
        fail = AUTHFAIL_REPLAY;
      } else {
        if (ctr != lastCounter_ || L.hdr.xferid != lastXferid_) {
          lastCounter_ = ctr;
          lastXferid_ = L.hdr.xferid;
          dirty_ = true;         // the caller decides when to persist this
        }
        L.hdr.counter = ctr;
      }
    }
  } else if (requireAuth_) {
    fail = AUTHFAIL_MISSING;
  }

  if (fail == AUTHFAIL_NONE) {
    ++ok_;
    if (auth) ++authOk_;
    if (locked_ < 0) locked_ = which;
    if (sink_) sink_->onBlock(L.hdr, payload, L.hdr.len);
  } else {
    ++authBad_;
    lastFail_ = fail;
    if (sink_) sink_->onAuthFail(L.hdr.seq, L.hdr.xferid, fail);
  }
  L.sfdShift = 0;
  laneReset(L);
}

void Decoder::pushHalfSymbol(int16_t half) {
  ++sinceSfd_;
  uint16_t mag = (uint16_t)(half < 0 ? -half : half);
  eyeAcc_ += mag;
  if (++eyeN_ >= 64) { eye_ = (uint16_t)(eyeAcc_ / eyeN_); eyeAcc_ = 0; eyeN_ = 0; }

  if (havePrev_) {
    // The bit decision is the integrated first half against the integrated
    // second half, never a comparison against an absolute threshold.
    bool bit = (prevHalf_ < half);
    int8_t which = (int8_t)(n_ & 1);   // 0 pairs (0,1), 1 pairs (1,2)
    if (locked_ < 0 || locked_ == which) laneBit(lane_[which], bit, which);
  }
  prevHalf_ = half;
  havePrev_ = true;
  ++n_;
}

// ---------------------------------------------------------------------------
// Link assessment
// ---------------------------------------------------------------------------
LinkReport assessLink(bool soundPhy, bool carrier, uint16_t eyeOpen,
                      uint16_t eyeMask, uint16_t jitterQ8, uint32_t halfQ8,
                      bool flicker, uint32_t sinceSfd, uint32_t recentBad) {
  LinkReport r;
  r.cause = CAUSE_NONE;
  if (!carrier) { r.state = soundPhy ? LINK_DEAF : LINK_DARK; return r; }

  if (sinceSfd > 400) {          // carrier, but no framing for a while
    r.state = LINK_SEARCHING;
    if (eyeOpen < eyeMask) r.cause = CAUSE_LOW_CONTRAST;
    else if (flicker)      r.cause = CAUSE_AMBIENT_FLICKER;
    return r;
  }

  bool jittery = ((uint32_t)jitterQ8 * 5UL) > halfQ8;   // over 20 percent
  if (eyeOpen < eyeMask) {
    r.state = LINK_MARGINAL;
    r.cause = (eyeOpen < (uint16_t)(eyeMask / 2)) ? CAUSE_CARRIER_WEAK
                                                  : CAUSE_LOW_CONTRAST;
  } else if (jittery) {
    r.state = LINK_MARGINAL; r.cause = CAUSE_TIMING_JITTER;
  } else if (flicker) {
    r.state = LINK_MARGINAL; r.cause = CAUSE_AMBIENT_FLICKER;
  } else if (recentBad) {
    r.state = LINK_MARGINAL; r.cause = CAUSE_CRC_FAILURES;
  } else {
    r.state = LINK_LOCKED;
  }
  return r;
}

}  // namespace airgap
