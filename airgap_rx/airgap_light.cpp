// AIRGAP optical front end implementation. Pure arithmetic, host testable.
// AIRGAP :: airgap_light.cpp :: v1.4.1
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include "airgap_light.h"

namespace airgap {

// ---------------------------------------------------------------------------
// FlickerSniffer
// Goertzel coefficients, Q12: 2 * cos(2 * pi * k / N).
//   k = 5,  N = 50 -> 100 Hz -> 1.6180 -> 6627
//   k = 6,  N = 50 -> 120 Hz -> 1.4579 -> 5972
// Input is the AC coupled level, magnitude at most about 512, so s stays
// under 512 * 25 = 12800 and the squares stay under 3.3e8, comfortably
// inside int32 with roughly six times headroom.
// ---------------------------------------------------------------------------
static const int32_t kCoefA = 6627;   // 100 Hz
static const int32_t kCoefB = 5972;   // 120 Hz
static const uint8_t kFlickN = 50;

FlickerSniffer::FlickerSniffer() { reset(); }

void FlickerSniffer::reset() {
  s1a_ = s2a_ = s1b_ = s2b_ = 0; n_ = 0; mag_ = 0;
}

static uint16_t isqrt32(uint32_t v) {
  uint32_t rem = 0, root = 0;
  for (int8_t i = 0; i < 16; ++i) {
    root <<= 1;
    rem = (rem << 2) | (v >> 30);
    v <<= 2;
    if (root < rem) { rem -= root | 1; root += 2; }
  }
  return (uint16_t)(root >> 1);
}

void FlickerSniffer::push(int16_t x) {
  int32_t s0 = (int32_t)x + ((kCoefA * s1a_) >> 12) - s2a_;
  s2a_ = s1a_; s1a_ = s0;
  s0 = (int32_t)x + ((kCoefB * s1b_) >> 12) - s2b_;
  s2b_ = s1b_; s1b_ = s0;

  if (++n_ >= kFlickN) {
    int32_t a = ((s1a_ >> 4) * (s1a_ >> 4)) + ((s2a_ >> 4) * (s2a_ >> 4))
              - (((kCoefA * (s1a_ >> 4)) >> 12) * (s2a_ >> 4));
    int32_t b = ((s1b_ >> 4) * (s1b_ >> 4)) + ((s2b_ >> 4) * (s2b_ >> 4))
              - (((kCoefB * (s1b_ >> 4)) >> 12) * (s2b_ >> 4));
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    int32_t best = (a > b) ? a : b;
    // Convert the magnitude squared back to an amplitude estimate. The
    // Goertzel resonant gain over N samples is N / 2, so divide it out.
    uint32_t amp = isqrt32((uint32_t)best);
    amp = (amp * 16u * 2u) / kFlickN;
    mag_ = (uint16_t)(amp > 65535u ? 65535u : amp);
    s1a_ = s2a_ = s1b_ = s2b_ = 0;
    n_ = 0;
  }
}

// ---------------------------------------------------------------------------
// LightRx
// Trackers are kept in Q4 so the slow decay does not quantize to zero.
// Attack is instant, decay pulls the envelope back toward the midpoint by a
// settable fraction of the current excursion per sample. See setDecayShift
// for why the default is as slow as it is.
// ---------------------------------------------------------------------------
LightRx::LightRx() { reset(); }

void LightRx::reset() {
  min_ = 1023 << 4; max_ = 0; mean_ = 512 << 4;
  gate_ = 18;                 // ADC counts of peak to peak, documented default
  decay_ = 10;                // about one second at the 1000 Hz level rate
  state_ = false; primed_ = false; ldr_ = false;
  flick_.reset();
}

uint16_t LightRx::pkpk() const {
  int32_t d = (max_ - min_) >> 4;
  if (d < 0) d = 0;
  return (uint16_t)(d > 1023 ? 1023 : d);
}

bool LightRx::push(uint16_t adc, int16_t& level, bool& transition) {
  int32_t x = (int32_t)adc << 4;

  if (!primed_) { min_ = max_ = mean_ = x; primed_ = true; }

  if (x > max_) max_ = x; else max_ -= (max_ - mean_) >> decay_;
  if (x < min_) min_ = x; else min_ += (mean_ - min_) >> decay_;
  mean_ += (x - mean_) >> (decay_ - 2);

  int32_t midQ4 = (min_ + max_) >> 1;
  level = (int16_t)((x - midQ4) >> 4);

  flick_.push(level);

  // Slicer with hysteresis of 15 percent of the current peak to peak,
  // split either side of the midpoint. The slicer exists for transition
  // detection and for the link readout only. The actual bit decision is
  // made later by comparing the two integrated halves of a symbol.
  int16_t hyst = (int16_t)((pkpk() * 15) / 200);
  if (hyst < 2) hyst = 2;
  bool prev = state_;
  if (level > hyst)       state_ = true;
  else if (level < -hyst) state_ = false;
  transition = (state_ != prev);
  return true;
}

bool LightRx::flicker() const {
  uint16_t p = pkpk();
  if (p < gate_) return false;
  // Ripple counts as interference once it reaches 40 percent of the signal.
  return flick_.magnitude() > (uint16_t)((p * 4) / 10);
}

}  // namespace airgap
