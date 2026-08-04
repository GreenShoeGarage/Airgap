// AIRGAP acoustic front end: staggered Goertzel pair, ratio slicer, carrier gate.
// AIRGAP :: airgap_sound.h :: v1.4.1
//
// No Arduino API here. The sketch owns the ADC and hands raw counts in at
// 16000 Hz. Everything below is arithmetic.
//
// Numbers, which have to line up exactly with the transmitter:
//   sample rate  16000 Hz
//   Goertzel N   64 samples, 4 ms, bin spacing 250 Hz
//   mark         3500 Hz, k = 14
//   space        4500 Hz, k = 18
// Four Goertzel pairs run staggered by 16 samples each, so one window
// completes every 16 samples and the level stream comes out at 1000 Hz,
// the same rate the optical front end produces. That gives the shared
// symbol clock four level samples per 4 ms block to steer with, which is
// what makes SOUND-FAST survive resonator drift.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#ifndef AIRGAP_SOUND_H
#define AIRGAP_SOUND_H

#include <stdint.h>

namespace airgap {

static const uint16_t SOUND_FS      = 16000;
static const uint8_t  SOUND_N       = 64;
static const uint8_t  SOUND_HOP     = 16;
static const uint8_t  SOUND_LANES   = 4;     // SOUND_N / SOUND_HOP
static const uint16_t SOUND_MARK_HZ = 3500;  // k = 14
static const uint16_t SOUND_SPACE_HZ= 4500;  // k = 18

class SoundRx {
 public:
  SoundRx();
  void reset();

  // Push one ADC count (0..1023). Returns true once every 16 samples, when a
  // Goertzel window closes. level is the ratio of mark against space scaled
  // to plus or minus 256, so it is immune to speaker volume, mic gain and
  // distance. transition is the hysteresis slicer edge for the symbol clock.
  bool push(uint16_t adc, int16_t& level, bool& transition);

  uint32_t energy() const { return energy_; }        // mark plus space
  uint32_t floorEnergy() const { return floor_; }    // tracked noise floor
  uint32_t gate() const;
  bool     carrier() const { return energy_ > gate(); }
  void     setGateFloor(uint32_t g) { gateFloor_ = g; }

 private:
  int32_t  s1m_[SOUND_LANES], s2m_[SOUND_LANES];
  int32_t  s1s_[SOUND_LANES], s2s_[SOUND_LANES];
  uint8_t  n_[SOUND_LANES];
  uint8_t  next_;
  uint32_t energy_, floor_, gateFloor_;
  int16_t  env_;
  bool     state_;
};

}  // namespace airgap

#endif  // AIRGAP_SOUND_H
