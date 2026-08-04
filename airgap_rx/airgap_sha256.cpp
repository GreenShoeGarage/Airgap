// AIRGAP authentication primitive: SHA-256, HMAC-SHA256, constant time compare.
// AIRGAP :: airgap_sha256.cpp :: v1.4.1
//
// FIPS 180-4 for SHA-256, RFC 2104 for HMAC. Checked against the NIST one
// block and two block vectors and against RFC 4231 in tests/test_core.cpp.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include "airgap_sha256.h"

#if defined(__AVR__)
#include <avr/pgmspace.h>
#define AG_TABLE PROGMEM
#define AG_READ32(p) pgm_read_dword(p)
#else
#define AG_TABLE
#define AG_READ32(p) (*(p))
#endif

namespace airgap {

static const uint32_t kK[64] AG_TABLE = {
  0x428a2f98UL, 0x71374491UL, 0xb5c0fbcfUL, 0xe9b5dba5UL,
  0x3956c25bUL, 0x59f111f1UL, 0x923f82a4UL, 0xab1c5ed5UL,
  0xd807aa98UL, 0x12835b01UL, 0x243185beUL, 0x550c7dc3UL,
  0x72be5d74UL, 0x80deb1feUL, 0x9bdc06a7UL, 0xc19bf174UL,
  0xe49b69c1UL, 0xefbe4786UL, 0x0fc19dc6UL, 0x240ca1ccUL,
  0x2de92c6fUL, 0x4a7484aaUL, 0x5cb0a9dcUL, 0x76f988daUL,
  0x983e5152UL, 0xa831c66dUL, 0xb00327c8UL, 0xbf597fc7UL,
  0xc6e00bf3UL, 0xd5a79147UL, 0x06ca6351UL, 0x14292967UL,
  0x27b70a85UL, 0x2e1b2138UL, 0x4d2c6dfcUL, 0x53380d13UL,
  0x650a7354UL, 0x766a0abbUL, 0x81c2c92eUL, 0x92722c85UL,
  0xa2bfe8a1UL, 0xa81a664bUL, 0xc24b8b70UL, 0xc76c51a3UL,
  0xd192e819UL, 0xd6990624UL, 0xf40e3585UL, 0x106aa070UL,
  0x19a4c116UL, 0x1e376c08UL, 0x2748774cUL, 0x34b0bcb5UL,
  0x391c0cb3UL, 0x4ed8aa4aUL, 0x5b9cca4fUL, 0x682e6ff3UL,
  0x748f82eeUL, 0x78a5636fUL, 0x84c87814UL, 0x8cc70208UL,
  0x90befffaUL, 0xa4506cebUL, 0xbef9a3f7UL, 0xc67178f2UL
};

static inline uint32_t ror(uint32_t x, uint8_t n) {
  return (uint32_t)((x >> n) | (x << (32 - n)));
}

// One 64 byte compression. The 64 word message schedule is kept in a rolling
// window of 16 words instead of a full array, which saves 192 bytes of stack
// on a part that does not have them to spare.
static void sha256Block(Sha256& s, const uint8_t* p) {
  uint32_t w[16];
  for (uint8_t i = 0; i < 16; ++i)
    w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
           ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];

  uint32_t a = s.state[0], b = s.state[1], c = s.state[2], d = s.state[3];
  uint32_t e = s.state[4], f = s.state[5], g = s.state[6], h = s.state[7];

  for (uint8_t i = 0; i < 64; ++i) {
    if (i >= 16) {
      uint32_t w15 = w[(i + 1) & 15];
      uint32_t w2  = w[(i + 14) & 15];
      uint32_t s0 = ror(w15, 7) ^ ror(w15, 18) ^ (w15 >> 3);
      uint32_t s1 = ror(w2, 17) ^ ror(w2, 19) ^ (w2 >> 10);
      w[i & 15] += s0 + w[(i + 9) & 15] + s1;
    }
    uint32_t S1 = ror(e, 6) ^ ror(e, 11) ^ ror(e, 25);
    uint32_t ch = (uint32_t)((e & f) ^ ((~e) & g));
    uint32_t t1 = h + S1 + ch + (uint32_t)AG_READ32(&kK[i]) + w[i & 15];
    uint32_t S0 = ror(a, 2) ^ ror(a, 13) ^ ror(a, 22);
    uint32_t mj = (uint32_t)((a & b) ^ (a & c) ^ (b & c));
    uint32_t t2 = S0 + mj;
    h = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }

  s.state[0] += a; s.state[1] += b; s.state[2] += c; s.state[3] += d;
  s.state[4] += e; s.state[5] += f; s.state[6] += g; s.state[7] += h;
}

void sha256Init(Sha256& s) {
  s.state[0] = 0x6a09e667UL; s.state[1] = 0xbb67ae85UL;
  s.state[2] = 0x3c6ef372UL; s.state[3] = 0xa54ff53aUL;
  s.state[4] = 0x510e527fUL; s.state[5] = 0x9b05688cUL;
  s.state[6] = 0x1f83d9abUL; s.state[7] = 0x5be0cd19UL;
  s.bitLenLo = 0; s.bitLenHi = 0; s.fill = 0;
}

void sha256Update(Sha256& s, const uint8_t* data, uint16_t len) {
  for (uint16_t i = 0; i < len; ++i) {
    s.buf[s.fill++] = data[i];
    if (s.fill == SHA256_BLOCK) {
      sha256Block(s, s.buf);
      s.fill = 0;
      uint32_t before = s.bitLenLo;
      s.bitLenLo += 512UL;
      if (s.bitLenLo < before) ++s.bitLenHi;
    }
  }
}

void sha256Final(Sha256& s, uint8_t out[SHA256_DIGEST]) {
  uint32_t lo = s.bitLenLo + (uint32_t)s.fill * 8UL;
  uint32_t hi = s.bitLenHi + (lo < s.bitLenLo ? 1UL : 0UL);

  uint8_t i = s.fill;
  s.buf[i++] = 0x80;
  if (i > 56) {
    while (i < SHA256_BLOCK) s.buf[i++] = 0;
    sha256Block(s, s.buf);
    i = 0;
  }
  while (i < 56) s.buf[i++] = 0;
  s.buf[56] = (uint8_t)(hi >> 24); s.buf[57] = (uint8_t)(hi >> 16);
  s.buf[58] = (uint8_t)(hi >> 8);  s.buf[59] = (uint8_t)hi;
  s.buf[60] = (uint8_t)(lo >> 24); s.buf[61] = (uint8_t)(lo >> 16);
  s.buf[62] = (uint8_t)(lo >> 8);  s.buf[63] = (uint8_t)lo;
  sha256Block(s, s.buf);

  for (uint8_t k = 0; k < 8; ++k) {
    out[k * 4]     = (uint8_t)(s.state[k] >> 24);
    out[k * 4 + 1] = (uint8_t)(s.state[k] >> 16);
    out[k * 4 + 2] = (uint8_t)(s.state[k] >> 8);
    out[k * 4 + 3] = (uint8_t)(s.state[k]);
  }
}

void sha256(const uint8_t* data, uint16_t len, uint8_t out[SHA256_DIGEST]) {
  Sha256 s;
  sha256Init(s);
  sha256Update(s, data, len);
  sha256Final(s, out);
}

// The pads are fed in a byte at a time rather than built in a 64 byte buffer.
// Past the key length the key is treated as zero, so the pad byte passes
// through unchanged, which is what the RFC says happens anyway.
static void feedPad(Sha256& s, const uint8_t key[AUTH_KEY_BYTES], uint8_t pad) {
  for (uint8_t i = 0; i < SHA256_BLOCK; ++i) {
    uint8_t k = (i < AUTH_KEY_BYTES) ? key[i] : 0;
    uint8_t b = (uint8_t)(k ^ pad);
    sha256Update(s, &b, 1);
  }
}

void hmacInit(Hmac& h, const uint8_t key[AUTH_KEY_BYTES]) {
  h.key = key;
  sha256Init(h.inner);
  feedPad(h.inner, h.key, 0x36);
}

void hmacUpdate(Hmac& h, const uint8_t* data, uint16_t len) {
  sha256Update(h.inner, data, len);
}

void hmacFinal(Hmac& h, uint8_t out[SHA256_DIGEST]) {
  uint8_t innerDigest[SHA256_DIGEST];
  sha256Final(h.inner, innerDigest);
  Sha256 outer;
  sha256Init(outer);
  feedPad(outer, h.key, 0x5c);
  sha256Update(outer, innerDigest, SHA256_DIGEST);
  sha256Final(outer, out);
}

void hmacSha256(const uint8_t key[AUTH_KEY_BYTES],
                const uint8_t* data, uint16_t len,
                uint8_t out[SHA256_DIGEST]) {
  Hmac h;
  hmacInit(h, key);
  hmacUpdate(h, data, len);
  hmacFinal(h, out);
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, uint8_t len) {
  uint8_t diff = 0;
  for (uint8_t i = 0; i < len; ++i) diff = (uint8_t)(diff | (a[i] ^ b[i]));
  return diff == 0;
}

uint32_t keyFingerprint(const uint8_t key[AUTH_KEY_BYTES]) {
  uint8_t d[SHA256_DIGEST];
  sha256(key, AUTH_KEY_BYTES, d);
  return ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) |
         ((uint32_t)d[2] << 8) | (uint32_t)d[3];
}

}  // namespace airgap
