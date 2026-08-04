// AIRGAP spatial multiplexer: several screen patches, several sensors, one frame.
// AIRGAP :: airgap_spatial.h :: v1.4.1
//
// The only speedup available that does not cost robustness. Nothing about the
// frame changes: the same header, the same CRC, the same tag. What changes is
// where the bits are put. The preamble and the frame start are broadcast
// identically on every patch, so every lane gets a clean acquisition signal
// and the receiver can measure what each sensor is seeing against known
// content. Everything after that is striped, lane 0 taking bit 0, lane 1
// taking bit 1, and so on around.
//
// This is a LIGHT PHY facility only. Sound has no spatial dimension to use: a
// second microphone in the same room hears the same speaker, so it buys
// diversity and not throughput.
//
// No Arduino API here. The sketch owns the ADC and hands one sample per lane
// in at 1000 Hz.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#ifndef AIRGAP_SPATIAL_H
#define AIRGAP_SPATIAL_H

#include <stdint.h>

#include "airgap_core.h"
#include "airgap_light.h"

namespace airgap {

// Four is the protocol ceiling: the desktop tool will stripe across up to
// four patches and the frame layout is defined for all four.
static const uint8_t SPATIAL_MAX_LANES = 4;

// What THIS build can actually hold, which is a fact about the part and not
// about the idea. Each lane costs a light front end with its own gain
// tracker and its own flicker sniffer, and on an ATmega328P already carrying
// SHA-256 there is room for two of them and not four. Measured, not guessed:
// four lanes came out at 89 percent of RAM with 218 bytes left for a stack
// that an HMAC verification alone wants 180 of. That is not a margin, it is
// a fault waiting for a quiet afternoon.
//
// This is a platform fact rather than a feature switch. Nothing here can be
// turned on or off by an operator, and the board reports its own ceiling
// through /lanes and /stat.
//
// The numbers behind the one, measured with tools/size.sh on an Uno with the
// rest of v1.2.0 aboard:
//
//   1 lane    31150 bytes of flash, 1693 of RAM   (355 left for stack)
//   2 lanes   31716 bytes of flash, 1742 of RAM   (306 left for stack)
//   4 lanes   31798 bytes of flash, 1830 of RAM   (218 left for stack)
//
// The usable flash on an Uno is 32256 after the bootloader, so two lanes sits
// at 98 percent and four will not link without link time optimisation at all.
// An HMAC verification alone wants about 180 bytes of stack while the sink is
// printing. Two lanes would fit in the sense that the linker would not
// complain, and would leave nothing for a bad afternoon. So the ATmega328P
// carries one, and a part with room carries four.
#if defined(__AVR__)
static const uint8_t SPATIAL_LANES_BUILT = 1;
#else
static const uint8_t SPATIAL_LANES_BUILT = SPATIAL_MAX_LANES;
#endif

// Bits before striping starts: the preamble and the frame start delimiter are
// sent on every lane at once. They are not sped up, which costs 48 symbols per
// frame and is why the speedup approaches the lane count rather than reaching
// it.
static const uint8_t BROADCAST_BITS = (uint8_t)(PREAMBLE_SYMS + 16);

class SpatialRx {
 public:
  SpatialRx();

  // lanes of 1 is the ordinary single patch link, and the code path is the
  // same one, which is deliberate: the single lane case is not a special case
  // to be maintained separately.
  void reset(uint8_t lanes, uint32_t halfQ8);
  void setLanes(uint8_t n);
  uint8_t lanes() const { return lanes_; }

  void setLdr(bool on);
  void setGate(uint16_t counts);

  // One ADC sample per lane, taken at the same instant, oldest lane first.
  // Bits are delivered to the decoder as they are recovered.
  void push(const uint16_t* adc, Decoder& dec);

  LightRx&       rx(uint8_t i)       { return rx_[i < lanes_ ? i : 0]; }
  const LightRx& rx(uint8_t i) const { return rx_[i < lanes_ ? i : 0]; }
  SymbolClock&   clock()             { return clk_; }

  // The lane the symbol clock is taken from. Every patch is redrawn by the
  // same screen refresh, so their edges are simultaneous and any lane will
  // do for timing. The widest eye is chosen because it is the one whose
  // transitions are least likely to be noise.
  uint8_t reference() const { return ref_; }
  void    chooseReference();

  // Carrier is judged on the reference lane. A lane that has gone dark on its
  // own is a wiring problem and shows up in the per lane readout instead.
  bool     carrier() const { return rx_[ref_].carrier(); }
  bool     flicker() const { return rx_[ref_].flicker(); }
  bool     ldr() const { return rx_[0].ldr(); }
  uint16_t gate() const { return rx_[0].gate(); }
  // The DC removed level of the reference lane at the last sample, which is
  // what the eye diagram is drawn from: the phase belongs to that lane's
  // clock, so the amplitude has to belong to that lane too.
  int16_t  refLevel() const { return refLevel_; }
  uint16_t pkpk(uint8_t i) const { return rx_[i < lanes_ ? i : 0].pkpk(); }

  // Worst and best lane amplitude, which is the number that says whether the
  // patches are being seen evenly enough for striping to be worth it.
  uint16_t weakestPkpk() const;
  uint16_t strongestPkpk() const;

  bool striping() const { return striping_[0] || striping_[1]; }

 private:
  void emit(int8_t align, const int16_t* halves, Decoder& dec);

  LightRx  rx_[SPATIAL_LANES_BUILT];
  int32_t  acc_[SPATIAL_LANES_BUILT];
  uint16_t accN_[SPATIAL_LANES_BUILT];
  int16_t  prev_[SPATIAL_LANES_BUILT];
  SymbolClock clk_;
  uint8_t  lanes_;
  uint8_t  ref_;
  uint32_t halfIndex_;
  bool     havePrev_;
  uint32_t sinceChoose_;
  int16_t  refLevel_;

  // Per alignment: the frame start correlator and whether striping has begun.
  // The multiplexer runs the same sliding correlator the decoder runs, on the
  // same bits, so the two agree on where the frame started without either of
  // them having to tell the other.
  uint16_t sfdShift_[2];
  bool     striping_[2];
};

}  // namespace airgap

#endif  // AIRGAP_SPATIAL_H
