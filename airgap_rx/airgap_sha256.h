// AIRGAP authentication primitive: SHA-256, HMAC-SHA256, constant time compare.
// AIRGAP :: airgap_sha256.h :: v1.4.1
//
// No Arduino API here either. The K table goes to flash on AVR through a
// small shim so the identical file still compiles and runs on a host, where
// it is checked against the published NIST and RFC 4231 vectors.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#ifndef AIRGAP_SHA256_H
#define AIRGAP_SHA256_H

#include <stdint.h>
#include <stddef.h>

namespace airgap {

static const uint8_t SHA256_DIGEST = 32;
static const uint8_t SHA256_BLOCK  = 64;

// The key is a full 32 bytes. The tag on the wire is truncated, see
// AUTH_TAG_BYTES in airgap_core.h for the length and the reasoning.
static const uint8_t AUTH_KEY_BYTES = 32;

struct Sha256 {
  uint32_t state[8];
  uint32_t bitLenLo, bitLenHi;
  uint8_t  buf[SHA256_BLOCK];
  uint8_t  fill;
};

void sha256Init(Sha256& s);
void sha256Update(Sha256& s, const uint8_t* data, uint16_t len);
void sha256Final(Sha256& s, uint8_t out[SHA256_DIGEST]);
void sha256(const uint8_t* data, uint16_t len, uint8_t out[SHA256_DIGEST]);

// HMAC-SHA256 with a key of exactly AUTH_KEY_BYTES. Keeping the key at one
// fixed length shorter than the block means no key hashing step and no
// 64 byte pad buffer, which matters on a part with 2 kB of RAM: the pads are
// generated a byte at a time on the way into the hash.
void hmacSha256(const uint8_t key[AUTH_KEY_BYTES],
                const uint8_t* data, uint16_t len,
                uint8_t out[SHA256_DIGEST]);

// Streaming form, for hashing pieces that are not contiguous in memory.
// The key is borrowed rather than copied. On a part with 2 kB of RAM, a
// 32 byte copy on the stack inside the decoder is worth avoiding, and the
// caller already owns the key for as long as the verification runs.
struct Hmac {
  Sha256  inner;
  const uint8_t* key;
};
void hmacInit(Hmac& h, const uint8_t key[AUTH_KEY_BYTES]);
void hmacUpdate(Hmac& h, const uint8_t* data, uint16_t len);
void hmacFinal(Hmac& h, uint8_t out[SHA256_DIGEST]);

// Compares without leaking where the first difference was, because a compare
// that returns early tells an attacker how much of a forged tag was right,
// and that turns a 2^64 problem into an 8 step one.
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, uint8_t len);

// Four bytes of SHA-256 over the key, for confirming out loud that two ends
// hold the same key without either of them saying the key.
uint32_t keyFingerprint(const uint8_t key[AUTH_KEY_BYTES]);

}  // namespace airgap

#endif  // AIRGAP_SHA256_H
