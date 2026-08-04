// AIRGAP channel model: screen, optical sensor, room, speaker, mic and ADC.
// AIRGAP :: channel_model.h :: v1.4.1
//
// This is what makes the difference between "it worked on my desk" and a
// claim someone else can check. Frames go through a parameterised physical
// model and come out the other side of the real receiver code.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#ifndef AIRGAP_CHANNEL_MODEL_H
#define AIRGAP_CHANNEL_MODEL_H

#include <stdint.h>
#include <math.h>
#include <vector>
#include "../airgap_rx/airgap_core.h"
#include "../airgap_rx/airgap_light.h"
#include "../airgap_rx/airgap_sound.h"
#include "../airgap_rx/airgap_spatial.h"

namespace airgap_test {

// Deterministic noise. A fixed seed means a failing FER cell can be
// reproduced exactly instead of blamed on luck.
class Rng {
 public:
  explicit Rng(uint32_t seed = 1) : s_(seed ? seed : 1) {}
  uint32_t next() {
    s_ ^= s_ << 13; s_ ^= s_ >> 17; s_ ^= s_ << 5;
    return s_;
  }
  double uniform() { return (next() >> 8) / 16777216.0; }
  double gauss() {                       // Box Muller, cached half discarded
    double u1 = uniform(), u2 = uniform();
    if (u1 < 1e-12) u1 = 1e-12;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
  }
 private:
  uint32_t s_;
};

// ---------------------------------------------------------------------------
// Optical path
// ---------------------------------------------------------------------------
struct LightParams {
  double halfMs;            // half symbol period
  double amplitude;         // full swing at the sensor, in ADC counts
  double ambient;           // DC offset in ADC counts
  double screenRiseMs;      // panel response, symmetric
  double sensorRiseMs;      // sensor lag toward light
  double sensorFallMs;      // sensor lag toward dark, larger for an LDR
  double pwmDepth;          // backlight PWM ripple as a fraction of amplitude
  double pwmHz;
  double rippleCounts;      // mains lighting ripple at the sensor
  double rippleHz;
  double frameJitterMs;     // transmitter timing jitter, one sided
  double snrDb;             // amplitude over noise rms
  double adcNoise;          // extra ADC noise floor in counts rms
  uint8_t brightnessLevels; // screen quantisation

  static LightParams typical(double halfMs) {
    LightParams p;
    p.halfMs = halfMs;
    p.amplitude = 300.0;
    p.ambient = 340.0;
    p.screenRiseMs = 3.0;
    p.sensorRiseMs = 1.5;
    p.sensorFallMs = 3.0;
    p.pwmDepth = 0.03;
    p.pwmHz = 240.0;
    p.rippleCounts = 4.0;
    p.rippleHz = 120.0;
    p.frameJitterMs = 1.5;
    p.snrDb = 20.0;
    p.adcNoise = 1.0;
    p.brightnessLevels = 255;
    return p;
  }

  // A CdS photoresistor is fast to light and slow to dark. Datasheet decay
  // figures run from tens to hundreds of milliseconds depending on the
  // illumination step, so 60 ms is a fair middle and 120 ms is a real cell
  // in a dim room. This asymmetry is the trailing edge smear.
  static LightParams ldr(double halfMs, double fallMs = 60.0) {
    LightParams p = typical(halfMs);
    p.sensorRiseMs = 2.0;
    p.sensorFallMs = fallMs;
    return p;
  }
};

// Produce a 1000 Hz stream of ADC counts from a list of half symbols.
// The model runs internally at 10 kHz and averages down, which is closer to
// what an integrating photo front end actually does.
// The drive form takes a per half symbol brightness rather than a bit, which
// is what the spatial case needs: a sensor aimed at one patch also collects
// some light from its neighbours, so what it actually sees is a mixture.
inline std::vector<uint16_t> lightChannelDrive(const std::vector<double>& drive,
                                               const LightParams& p, Rng& rng,
                                               double leadMs = 400.0);

inline std::vector<uint16_t> lightChannel(const std::vector<uint8_t>& halves,
                                          const LightParams& p, Rng& rng,
                                          double leadMs = 400.0) {
  std::vector<double> drive(halves.size());
  for (size_t i = 0; i < halves.size(); ++i) drive[i] = halves[i] ? 1.0 : 0.0;
  return lightChannelDrive(drive, p, rng, leadMs);
}

inline std::vector<uint16_t> lightChannelDrive(const std::vector<double>& halves,
                                               const LightParams& p, Rng& rng,
                                               double leadMs) {
  const double fsHi = 10000.0;
  const int decim = 10;
  const double dt = 1.0 / fsHi;

  double noiseRms = p.amplitude / pow(10.0, p.snrDb / 20.0);

  // Per boundary timing jitter, applied to the transmitter's flip instants.
  std::vector<double> flip(halves.size() + 1, 0.0);
  for (size_t i = 0; i < halves.size(); ++i) {
    double j = (rng.uniform() * 2.0 - 1.0) * p.frameJitterMs;
    flip[i] = leadMs + i * p.halfMs + j;
  }
  flip[halves.size()] = leadMs + halves.size() * p.halfMs;

  double endMs = leadMs + halves.size() * p.halfMs + 200.0;
  size_t nHi = (size_t)(endMs / 1000.0 * fsHi);

  double screen = 0.0, sensor = 0.0;
  double aScreen = 1.0 - exp(-dt / (p.screenRiseMs / 1000.0));
  double aUp = 1.0 - exp(-dt / (p.sensorRiseMs / 1000.0));
  double aDn = 1.0 - exp(-dt / (p.sensorFallMs / 1000.0));

  std::vector<uint16_t> out;
  out.reserve(nHi / decim + 2);
  double acc = 0.0;
  int accN = 0;
  size_t idx = 0;

  for (size_t n = 0; n < nHi; ++n) {
    double tMs = n * 1000.0 / fsHi;
    while (idx < halves.size() && tMs >= flip[idx]) ++idx;
    double target = 0.0;
    if (idx > 0 && idx <= halves.size()) target = halves[idx - 1];
    // screen brightness quantisation
    target = floor(target * p.brightnessLevels + 0.5) / p.brightnessLevels;
    screen += (target - screen) * aScreen;

    double lit = screen * p.amplitude;
    // backlight PWM ripple rides on the emitted light, not on black
    lit *= (1.0 + p.pwmDepth * sin(2.0 * M_PI * p.pwmHz * n * dt));

    double a = (lit > sensor) ? aUp : aDn;
    sensor += (lit - sensor) * a;

    double v = sensor + p.ambient
             + p.rippleCounts * sin(2.0 * M_PI * p.rippleHz * n * dt)
             + rng.gauss() * noiseRms;

    acc += v;
    if (++accN >= decim) {
      double s = acc / accN + rng.gauss() * p.adcNoise;
      acc = 0.0; accN = 0;
      int q = (int)floor(s + 0.5);
      if (q < 0) q = 0;
      if (q > 1023) q = 1023;
      out.push_back((uint16_t)q);
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Acoustic path
// ---------------------------------------------------------------------------
struct SoundParams {
  double halfMs;
  double amplitude;     // peak in ADC counts at the mic
  double snrDb;
  double echoGain;      // single tap room reflection
  double echoMs;
  double dcOffset;      // mic bias point in counts
  double adcNoise;
  double clockPpm;      // transmitter against receiver sample clock error

  static SoundParams typical(double halfMs) {
    SoundParams p;
    p.halfMs = halfMs;
    p.amplitude = 260.0;
    p.snrDb = 20.0;
    p.echoGain = 0.28;
    p.echoMs = 11.0;
    p.dcOffset = 512.0;
    p.adcNoise = 1.5;
    p.clockPpm = 5000.0;    // half a percent, a ceramic resonator
    return p;
  }
};

// Phase continuous 2-FSK, exactly as airgap.py renders it, then a room.
inline std::vector<uint16_t> soundChannel(const std::vector<uint8_t>& halves,
                                          const SoundParams& p, Rng& rng,
                                          double leadMs = 250.0) {
  const double fs = (double)airgap::SOUND_FS;
  double spb = fs * p.halfMs / 1000.0 * (1.0 + p.clockPpm / 1e6);
  size_t lead = (size_t)(fs * leadMs / 1000.0);
  size_t body = (size_t)(spb * halves.size());
  size_t tail = (size_t)(fs * 150.0 / 1000.0);
  std::vector<double> clean(lead + body + tail, 0.0);

  double phase = 0.0;
  for (size_t n = 0; n < body; ++n) {
    size_t sym = (size_t)(n / spb);
    if (sym >= halves.size()) sym = halves.size() - 1;
    double f = halves[sym] ? airgap::SOUND_MARK_HZ : airgap::SOUND_SPACE_HZ;
    phase += 2.0 * M_PI * f / fs;
    if (phase > 2.0 * M_PI) phase -= 2.0 * M_PI;
    clean[lead + n] = sin(phase);
  }
  // raised cosine on the first and last 5 ms of the whole frame only
  size_t ramp = (size_t)(fs * 0.005);
  for (size_t i = 0; i < ramp && i < body; ++i) {
    double w = 0.5 - 0.5 * cos(M_PI * i / (double)ramp);
    clean[lead + i] *= w;
    clean[lead + body - 1 - i] *= w;
  }

  double noiseRms = 1.0 / pow(10.0, p.snrDb / 20.0);
  size_t echo = (size_t)(fs * p.echoMs / 1000.0);
  std::vector<uint16_t> out(clean.size());
  for (size_t n = 0; n < clean.size(); ++n) {
    double v = clean[n];
    if (n >= echo) v += p.echoGain * clean[n - echo];
    v = v * p.amplitude + rng.gauss() * noiseRms * p.amplitude
        + rng.gauss() * p.adcNoise + p.dcOffset;
    int q = (int)floor(v + 0.5);
    if (q < 0) q = 0;
    if (q > 1023) q = 1023;
    out[n] = (uint16_t)q;
  }
  return out;
}

// ---------------------------------------------------------------------------
// Receiver harness: the real front ends, the real symbol clock, the real
// decoder. Nothing here is a stand in.
// ---------------------------------------------------------------------------
struct Caught {
  Caught() : got(false), bad(0) { hdr.ver = 0; hdr.phy = 0; hdr.flags = 0;
                                 hdr.seq = 0; hdr.total = 0; hdr.len = 0;
                                 hdr.xferid = 0; }
  bool got;
  airgap::Header hdr;
  std::vector<uint8_t> payload;
  uint32_t bad;
};

class Catcher : public airgap::BlockSink {
 public:
  void onBlock(const airgap::Header& h, const uint8_t* p, uint8_t len) {
    if (r.got) return;
    r.got = true;
    r.hdr = h;
    r.payload.assign(p, p + len);
  }
  void onBadBlock(uint8_t, uint16_t) { ++r.bad; }
  Caught r;
};

inline Caught receiveLight(const std::vector<uint16_t>& adc, uint8_t profId,
                           bool ldr = false, const uint8_t* key = 0) {
  airgap::LightRx rx;
  rx.setLdr(ldr);
  airgap::SymbolClock clk;
  clk.reset(airgap::profile(profId)->halfQ8, 1);
  airgap::Decoder dec;
  Catcher cat;
  dec.setSink(&cat);
  if (key) { dec.setKey(key); dec.setRequireAuth(true); }
  for (size_t i = 0; i < adc.size(); ++i) {
    int16_t level = 0;
    bool trans = false;
    rx.push(adc[i], level, trans);
    int16_t half = 0;
    if (clk.push(level, trans, half)) dec.pushHalfSymbol(half);
  }
  return cat.r;
}

inline Caught receiveSound(const std::vector<uint16_t>& adc, uint8_t profId,
                           const uint8_t* key = 0) {
  airgap::SoundRx rx;
  airgap::SymbolClock clk;
  clk.reset(airgap::profile(profId)->halfQ8, airgap::SOUND_LANES);
  airgap::Decoder dec;
  Catcher cat;
  dec.setSink(&cat);
  if (key) { dec.setKey(key); dec.setRequireAuth(true); }
  for (size_t i = 0; i < adc.size(); ++i) {
    int16_t level = 0;
    bool trans = false;
    if (!rx.push(adc[i], level, trans)) continue;
    int16_t half = 0;
    if (clk.push(level, trans, half)) dec.pushHalfSymbol(half);
  }
  return cat.r;
}

// ---------------------------------------------------------------------------
// Spatial multiplexing. Several patches on the glass, several sensors, and the
// thing that decides whether any of it works: how much of each patch lands on
// the wrong sensor.
// ---------------------------------------------------------------------------
struct SpatialParams {
  airgap_test::LightParams base;
  double  crosstalk;                     // of EACH other patch, at each sensor
  double  laneGain[airgap::SPATIAL_MAX_LANES];   // relative sensitivity
  uint8_t lanes;

  static SpatialParams typical(uint8_t n, double halfMs) {
    SpatialParams s;
    s.base = LightParams::typical(halfMs);
    s.crosstalk = 0.05;
    for (uint8_t i = 0; i < airgap::SPATIAL_MAX_LANES; ++i) s.laneGain[i] = 1.0;
    s.lanes = n;
    return s;
  }
};

// Frame bytes to per lane half symbol streams, striped the way airgap.py
// stripes them: preamble and frame start broadcast to every lane, everything
// after that round robin.
inline std::vector<std::vector<uint8_t> > stripeHalves(const uint8_t* frame,
                                                       uint16_t n,
                                                       uint8_t lanes) {
  std::vector<uint8_t> bits;
  for (uint16_t i = 0; i < n; ++i)
    for (int8_t b = 7; b >= 0; --b) bits.push_back((frame[i] >> b) & 1);

  std::vector<uint8_t> head(bits.begin(), bits.begin() + airgap::BROADCAST_BITS);
  std::vector<uint8_t> body(bits.begin() + airgap::BROADCAST_BITS, bits.end());
  while (body.size() % lanes) body.push_back(0);

  std::vector<std::vector<uint8_t> > out(lanes);
  for (uint8_t j = 0; j < lanes; ++j) {
    std::vector<uint8_t> lane = head;
    for (size_t k = j; k < body.size(); k += lanes) lane.push_back(body[k]);
    std::vector<uint8_t> halves;
    halves.reserve(lane.size() * 2 + 32);
    for (size_t k = 0; k < 16; ++k) halves.push_back(0);
    for (size_t k = 0; k < lane.size(); ++k) {
      if (lane[k]) { halves.push_back(0); halves.push_back(1); }
      else         { halves.push_back(1); halves.push_back(0); }
    }
    for (size_t k = 0; k < 16; ++k) halves.push_back(0);
    out[j] = halves;
  }
  return out;
}

// Mix the patches into what each sensor actually collects, then run each
// sensor's own optical path.
inline std::vector<std::vector<uint16_t> > spatialChannel(
    const std::vector<std::vector<uint8_t> >& lanes,
    const SpatialParams& p, Rng& rng) {
  size_t n = lanes[0].size();
  std::vector<std::vector<uint16_t> > out(p.lanes);
  for (uint8_t i = 0; i < p.lanes; ++i) {
    std::vector<double> drive(n, 0.0);
    for (size_t k = 0; k < n; ++k) {
      double v = lanes[i][k] ? 1.0 : 0.0;
      for (uint8_t j = 0; j < p.lanes; ++j)
        if (j != i) v += p.crosstalk * (lanes[j][k] ? 1.0 : 0.0);
      drive[k] = v * p.laneGain[i];
    }
    LightParams lp = p.base;
    out[i] = lightChannelDrive(drive, lp, rng);
  }
  return out;
}

inline Caught receiveSpatial(const std::vector<std::vector<uint16_t> >& adc,
                             uint8_t profId, uint8_t lanes,
                             const uint8_t* key = 0) {
  airgap::SpatialRx sp;
  sp.reset(lanes, airgap::profile(profId)->halfQ8);
  airgap::Decoder dec;
  Catcher cat;
  dec.setSink(&cat);
  if (key) { dec.setKey(key); dec.setRequireAuth(true); }
  size_t n = adc[0].size();
  for (size_t i = 0; i < n; ++i) {
    uint16_t s[airgap::SPATIAL_MAX_LANES];
    for (uint8_t j = 0; j < lanes; ++j) s[j] = adc[j][i];
    sp.push(s, dec);
  }
  return cat.r;
}

// Frame bytes to half symbols, 802.3 Manchester.
inline std::vector<uint8_t> toHalves(const uint8_t* frame, uint16_t n,
                                     uint16_t leadIdle = 8) {
  std::vector<uint8_t> h;
  h.reserve(n * 16 + leadIdle * 2 + 16);
  for (uint16_t i = 0; i < leadIdle; ++i) h.push_back(0);
  for (uint16_t i = 0; i < n; ++i) {
    for (int8_t b = 7; b >= 0; --b) {
      if ((frame[i] >> b) & 1) { h.push_back(0); h.push_back(1); }
      else                     { h.push_back(1); h.push_back(0); }
    }
  }
  for (uint16_t i = 0; i < 8; ++i) h.push_back(0);
  return h;
}

}  // namespace airgap_test

#endif  // AIRGAP_CHANNEL_MODEL_H
