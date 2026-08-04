// AIRGAP acoustic front end implementation. Pure arithmetic, host testable.
// AIRGAP :: airgap_sound.cpp :: v1.4.1
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include "airgap_sound.h"

namespace airgap {

// Goertzel coefficient, Q14: 2 * cos(2 * pi * k / N).
//   k = 14 (3500 Hz): 2 * cos(1.374447) =  0.390181 ->  6393
//   k = 18 (4500 Hz): 2 * cos(1.767146) = -0.390181 -> -6393
// The tones sit either side of 4000 Hz, which is why the coefficients are a
// signed pair and one table entry does for both.
//
// Overflow headroom, computed and not guessed: the input is right shifted by
// one so it spans plus or minus 256. Goertzel resonant gain over N = 64 is
// N / 2 = 32, so the state stays under 8192. The magnitude squared term is
// then under 1.4e8 against an int32 ceiling of 2.1e9, roughly fifteen times
// headroom.
static const int32_t kCoefMark  =  6393;
static const int32_t kCoefSpace = -6393;

SoundRx::SoundRx() { reset(); }

void SoundRx::reset() {
  for (uint8_t i = 0; i < SOUND_LANES; ++i) {
    s1m_[i] = s2m_[i] = s1s_[i] = s2s_[i] = 0;
    n_[i] = (uint8_t)(i * SOUND_HOP);   // stagger the windows
  }
  next_ = 0;
  energy_ = 0;
  floor_ = 0xFFFFFFFFUL;
  gateFloor_ = 24000UL;    // documented default, see README bench procedure
  env_ = 0;
  state_ = false;
}

uint32_t SoundRx::gate() const {
  uint32_t f = (floor_ == 0xFFFFFFFFUL) ? 0 : floor_;
  uint32_t adaptive = (f > (0xFFFFFFFFUL / 4)) ? 0xFFFFFFFFUL : (f * 4u);
  return (adaptive > gateFloor_) ? adaptive : gateFloor_;
}

bool SoundRx::push(uint16_t adc, int16_t& level, bool& transition) {
  int32_t x = (((int32_t)adc) - 512) >> 1;
  bool produced = false;

  for (uint8_t i = 0; i < SOUND_LANES; ++i) {
    int32_t s0 = x + ((kCoefMark * s1m_[i]) >> 14) - s2m_[i];
    s2m_[i] = s1m_[i]; s1m_[i] = s0;
    s0 = x + ((kCoefSpace * s1s_[i]) >> 14) - s2s_[i];
    s2s_[i] = s1s_[i]; s1s_[i] = s0;

    if (++n_[i] < SOUND_N) continue;

    int32_t m = (s1m_[i] * s1m_[i]) + (s2m_[i] * s2m_[i])
              - (((kCoefMark * s1m_[i]) >> 14) * s2m_[i]);
    int32_t s = (s1s_[i] * s1s_[i]) + (s2s_[i] * s2s_[i])
              - (((kCoefSpace * s1s_[i]) >> 14) * s2s_[i]);
    if (m < 0) m = 0;
    if (s < 0) s = 0;

    s1m_[i] = s2m_[i] = s1s_[i] = s2s_[i] = 0;
    n_[i] = 0;

    uint32_t sum = (uint32_t)m + (uint32_t)s;
    int32_t  dif = m - s;
    energy_ = sum;

    if (sum < floor_) floor_ = sum;
    else floor_ += ((sum - floor_) >> 12);

    // Ratio decision, so speaker volume, mic gain and distance drop out.
    uint32_t sc = sum;
    int32_t  dc = dif;
    while (sc > 0x3FFFFUL) { sc >>= 1; dc >>= 1; }
    level = (int16_t)((dc * 256) / (int32_t)(sc + 1));

    int16_t mag = (int16_t)(level < 0 ? -level : level);
    env_ = (int16_t)(((int32_t)env_ * 7 + mag) / 8);
    int16_t hyst = (int16_t)((env_ * 15) / 200);
    if (hyst < 8) hyst = 8;
    bool prev = state_;
    if (level > hyst)       state_ = true;
    else if (level < -hyst) state_ = false;
    transition = (state_ != prev);
    produced = true;
  }
  return produced;
}

}  // namespace airgap
