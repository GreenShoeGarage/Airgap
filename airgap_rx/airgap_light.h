// AIRGAP optical front end: sampler conditioning, AGC, slicer, flicker sniffer.
// AIRGAP :: airgap_light.h :: v1.4.1
//
// No Arduino API here. The sketch owns the ADC and hands raw counts in at
// 1000 Hz. Everything below is arithmetic, so the host channel harness can
// drive the identical code.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#ifndef AIRGAP_LIGHT_H
#define AIRGAP_LIGHT_H

#include <stdint.h>

namespace airgap {

// Mains ripple sniffer. Two Goertzel bins on the 1000 Hz level stream,
// N = 50 samples, so bin spacing is 20 Hz: k = 5 is 100 Hz, k = 6 is 120 Hz.
class FlickerSniffer {
 public:
  FlickerSniffer();
  void reset();
  void push(int16_t x);           // AC coupled sample
  uint16_t magnitude() const { return mag_; }   // scaled peak estimate

 private:
  int32_t s1a_, s2a_, s1b_, s2b_;
  uint8_t n_;
  uint16_t mag_;
};

class LightRx {
 public:
  LightRx();
  void reset();

  // Push one ADC count (0..1023). Returns the DC removed level and a
  // transition flag produced with 15 percent hysteresis on the current
  // peak to peak. Always returns true: the light PHY runs one level sample
  // per ADC sample.
  bool push(uint16_t adc, int16_t& level, bool& transition);

  void     setGate(uint16_t counts) { gate_ = counts; }
  // Envelope decay time constant, as a right shift on the excursion per
  // sample. The default of 10 is about one second at 1000 Hz, which is far
  // slower than the longest half symbol (66.7 ms at LIGHT-SLOW) and still
  // faster than a person repositioning a sensor. Anything quicker starts
  // eating the top of a long symbol and moving the midpoint under the
  // slicer. Attack is instantaneous, so nothing waits a second to settle.
  void     setDecayShift(uint8_t s) { decay_ = (s < 4) ? 4 : (s > 12 ? 12 : s); }
  uint8_t  decayShift() const { return decay_; }
  uint16_t gate()  const { return gate_; }
  uint16_t vmin()  const { return (uint16_t)(min_ >> 4); }
  uint16_t vmax()  const { return (uint16_t)(max_ >> 4); }
  uint16_t mid()   const { return (uint16_t)((min_ + max_) >> 5); }
  uint16_t pkpk()  const;
  uint16_t mean()  const { return (uint16_t)(mean_ >> 4); }
  bool     carrier() const { return pkpk() >= gate_; }
  bool     flicker() const;
  uint16_t flickerMag() const { return flick_.magnitude(); }

  // The LDR profile lock: an LDR is fast to light and slow to dark, so its
  // trailing edges smear. The sketch refuses anything but the slowest
  // profile when this is set. Kept here so the policy travels with the PHY.
  // Selecting the LDR also speeds the envelope tracker up. Measured, not
  // assumed: a CdS cell droops slowly back toward dark and never reaches the
  // floor the tracker remembers, so a slow tracker leaves the midpoint sitting
  // off centre under the slicer. A phototransistor has no such droop and
  // prefers the slow tracker. The harness sweep in tests/ is where this came
  // from and it is reproducible with make test.
  void setLdr(bool on) { ldr_ = on; setDecayShift(on ? 7 : 10); }
  bool ldr() const { return ldr_; }

 private:
  int32_t  min_, max_, mean_;    // Q4 trackers
  uint16_t gate_;
  uint8_t  decay_;
  bool     state_;               // last slicer output
  bool     primed_;
  bool     ldr_;
  FlickerSniffer flick_;
};

}  // namespace airgap

#endif  // AIRGAP_LIGHT_H
