// AIRGAP spatial multiplexer: several screen patches, several sensors, one frame.
// AIRGAP :: airgap_spatial.cpp :: v1.4.1
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include "airgap_spatial.h"

namespace airgap {

SpatialRx::SpatialRx() : lanes_(1), ref_(0) {
  reset(1, 8533);
}

void SpatialRx::reset(uint8_t lanes, uint32_t halfQ8) {
  lanes_ = (lanes < 1) ? 1
         : (lanes > SPATIAL_LANES_BUILT ? SPATIAL_LANES_BUILT : lanes);
  if (ref_ >= lanes_) ref_ = 0;
  for (uint8_t i = 0; i < SPATIAL_LANES_BUILT; ++i) {
    rx_[i].reset();
    acc_[i] = 0;
    accN_[i] = 0;
    prev_[i] = 0;
  }
  // Stride is always 1 here. The acoustic front end is the only one that
  // produces overlapping windows, and there is no acoustic spatial case.
  clk_.reset(halfQ8, 1);
  halfIndex_ = 0;
  havePrev_ = false;
  sinceChoose_ = 0;
  refLevel_ = 0;
  sfdShift_[0] = sfdShift_[1] = 0;
  striping_[0] = striping_[1] = false;
}

void SpatialRx::setLanes(uint8_t n) {
  reset(n, clk_.halfQ8());
}

void SpatialRx::setLdr(bool on) {
  for (uint8_t i = 0; i < SPATIAL_LANES_BUILT; ++i) rx_[i].setLdr(on);
}

void SpatialRx::setGate(uint16_t counts) {
  for (uint8_t i = 0; i < SPATIAL_LANES_BUILT; ++i) rx_[i].setGate(counts);
}

uint16_t SpatialRx::weakestPkpk() const {
  uint16_t w = 0xFFFF;
  for (uint8_t i = 0; i < lanes_; ++i) {
    uint16_t v = rx_[i].pkpk();
    if (v < w) w = v;
  }
  return (w == 0xFFFF) ? 0 : w;
}

uint16_t SpatialRx::strongestPkpk() const {
  uint16_t s = 0;
  for (uint8_t i = 0; i < lanes_; ++i) {
    uint16_t v = rx_[i].pkpk();
    if (v > s) s = v;
  }
  return s;
}

void SpatialRx::chooseReference() {
  uint8_t best = 0;
  uint16_t bestV = 0;
  for (uint8_t i = 0; i < lanes_; ++i) {
    uint16_t v = rx_[i].pkpk();
    if (v > bestV) { bestV = v; best = i; }
  }
  ref_ = best;
}

// Bits for one alignment. In hunt mode only the reference lane speaks, because
// the preamble and frame start are broadcast and there is nothing to
// deinterleave yet. Once the correlator fires, every lane speaks in order.
void SpatialRx::emit(int8_t align, const int16_t* halves, Decoder& dec) {
  if (!striping_[align]) {
    bool bit = prev_[ref_] < halves[ref_];
    sfdShift_[align] = (uint16_t)((sfdShift_[align] << 1) | (bit ? 1u : 0u));
    dec.pushBitTo(align, bit);
    if (sfdHit(sfdShift_[align])) striping_[align] = true;
    return;
  }

  for (uint8_t i = 0; i < lanes_; ++i)
    dec.pushBitTo(align, prev_[i] < halves[i]);

  // The decoder went back to hunting, so the frame is over one way or another
  // and the next thing on the wire is a preamble again.
  if (dec.isHunting(align)) {
    striping_[align] = false;
    sfdShift_[align] = 0;
  }
}

void SpatialRx::push(const uint16_t* adc, Decoder& dec) {
  int16_t level[SPATIAL_LANES_BUILT];
  bool trans[SPATIAL_LANES_BUILT];

  for (uint8_t i = 0; i < lanes_; ++i) {
    level[i] = 0;
    trans[i] = false;
    rx_[i].push(adc[i], level[i], trans[i]);
    if (i != ref_) {
      acc_[i] += level[i];
      ++accN_[i];
    }
  }

  // While no frame is in flight, keep an eye on which lane has the widest eye.
  // Doing this mid frame would move the clock out from under the decoder.
  if (++sinceChoose_ >= 1024) {
    sinceChoose_ = 0;
    if (!striping_[0] && !striping_[1]) chooseReference();
  }

  refLevel_ = level[ref_];

  int16_t refHalf = 0;
  if (!clk_.push(level[ref_], trans[ref_], refHalf)) return;

  int16_t halves[SPATIAL_LANES_BUILT];
  for (uint8_t i = 0; i < lanes_; ++i) {
    if (i == ref_) {
      halves[i] = refHalf;
    } else {
      halves[i] = accN_[i] ? (int16_t)(acc_[i] / (int32_t)accN_[i]) : 0;
      acc_[i] = 0;
      accN_[i] = 0;
    }
  }

  if (havePrev_) {
    // Alignment index matches the single lane path exactly, so a one lane
    // SpatialRx and a bare SymbolClock plus Decoder produce identical bits.
    emit((int8_t)(halfIndex_ & 1), halves, dec);
  }
  for (uint8_t i = 0; i < lanes_; ++i) prev_[i] = halves[i];
  havePrev_ = true;
  ++halfIndex_;
}

}  // namespace airgap
