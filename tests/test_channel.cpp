// AIRGAP host test: channel models plus end to end frame recovery.
// AIRGAP :: test_channel.cpp :: v1.4.1
//
// Frames are pushed through a simulated screen, sensor, room and ADC and are
// recovered by the same front end code the sketch runs. The output includes a
// frame error rate against SNR table, which goes in the README.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "channel_model.h"

using namespace airgap;
using namespace airgap_test;

static int g_pass = 0;
static std::vector<std::string> g_fail;

static void ck(const char* name, long got, long want) {
  if (got == want) { ++g_pass; return; }
  char buf[256];
  snprintf(buf, sizeof buf, "%s: got %ld want %ld", name, got, want);
  g_fail.push_back(buf);
}

static void ckge(const char* name, long got, long floor) {
  if (got >= floor) { ++g_pass; return; }
  char buf[256];
  snprintf(buf, sizeof buf, "%s: got %ld, wanted at least %ld", name, got, floor);
  g_fail.push_back(buf);
}

static void ckle(const char* name, double got, double limit) {
  if (got <= limit) { ++g_pass; return; }
  char buf[256];
  snprintf(buf, sizeof buf, "%s: got %.3f, wanted no more than %.3f",
           name, got, limit);
  g_fail.push_back(buf);
}

// ---------------------------------------------------------------------------
// One trial: build a block, push it through the channel, see if the payload
// comes back byte for byte.
// ---------------------------------------------------------------------------
static std::vector<uint8_t> buildBlock(Rng& rng, uint8_t len, bool fec,
                                       std::vector<uint8_t>& payloadOut) {
  Header h;
  h.ver = FRAME_VER;
  h.phy = PHY_LIGHT;
  h.flags = (uint8_t)(FLAG_LAST | (fec ? FLAG_FEC : 0));
  h.seq = (uint8_t)(rng.next() & 0x7F);
  h.total = 1;
  h.len = len;
  h.xferid = (uint16_t)(rng.next() & 0xFFFF);
  payloadOut.resize(len);
  for (uint8_t i = 0; i < len; ++i) payloadOut[i] = (uint8_t)(rng.next() & 0xFF);
  uint8_t frame[128];
  uint16_t n = frameBuild(h, len ? &payloadOut[0] : (const uint8_t*)"",
                          frame, sizeof frame);
  return std::vector<uint8_t>(frame, frame + n);
}

static bool trialLight(uint8_t profId, const LightParams& base, Rng& rng,
                       uint8_t len, bool fec) {
  std::vector<uint8_t> payload;
  std::vector<uint8_t> frame = buildBlock(rng, len, fec, payload);
  std::vector<uint8_t> halves = toHalves(&frame[0], (uint16_t)frame.size());
  LightParams p = base;
  p.halfMs = profile(profId)->halfMicros / 1000.0;
  std::vector<uint16_t> adc = lightChannel(halves, p, rng);
  Caught c = receiveLight(adc, profId, p.sensorFallMs > 10.0);
  return c.got && c.payload == payload;
}

static bool trialSound(uint8_t profId, const SoundParams& base, Rng& rng,
                       uint8_t len, bool fec) {
  std::vector<uint8_t> payload;
  std::vector<uint8_t> frame = buildBlock(rng, len, fec, payload);
  std::vector<uint8_t> halves = toHalves(&frame[0], (uint16_t)frame.size());
  SoundParams p = base;
  p.halfMs = profile(profId)->halfMicros / 1000.0;
  std::vector<uint16_t> adc = soundChannel(halves, p, rng);
  Caught c = receiveSound(adc, profId);
  return c.got && c.payload == payload;
}

static double ferLight(uint8_t profId, double snrDb, int trials, bool ldr,
                       uint8_t len, bool fec, uint32_t seed) {
  Rng rng(seed);
  LightParams p = ldr ? LightParams::ldr(1.0) : LightParams::typical(1.0);
  p.snrDb = snrDb;
  int bad = 0;
  for (int i = 0; i < trials; ++i)
    if (!trialLight(profId, p, rng, len, fec)) ++bad;
  return (double)bad / trials;
}

static double ferSound(uint8_t profId, double snrDb, int trials,
                       uint8_t len, bool fec, uint32_t seed) {
  Rng rng(seed);
  SoundParams p = SoundParams::typical(1.0);
  p.snrDb = snrDb;
  int bad = 0;
  for (int i = 0; i < trials; ++i)
    if (!trialSound(profId, p, rng, len, fec)) ++bad;
  return (double)bad / trials;
}

// ---------------------------------------------------------------------------
// An authenticated block over a real channel. The trailer adds twelve bytes,
// which is twelve bytes more for the symbol clock to hold lock through, so it
// is worth proving on the wire rather than only in the parser.
// ---------------------------------------------------------------------------
static void authOverChannel() {
  uint8_t key[AUTH_KEY_BYTES];
  for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i) key[i] = (uint8_t)(i * 7 + 1);

  for (uint8_t id = P_LIGHT_STD; id <= P_SOUND_STD; id += 3) {
    bool sound = profile(id)->phy == PHY_SOUND;
    Rng rng((uint32_t)(4242 + id));
    int ok = 0;
    for (int i = 0; i < 6; ++i) {
      Header h;
      h.ver = FRAME_VER;
      h.phy = sound ? PHY_SOUND : PHY_LIGHT;
      h.flags = (uint8_t)(FLAG_LAST | FLAG_AUTH);
      h.seq = (uint8_t)i;
      h.total = 6;
      h.len = 32;
      h.xferid = 0x7A7A;
      h.counter = (uint32_t)(1000 + i);
      std::vector<uint8_t> pl(32);
      for (uint8_t k = 0; k < 32; ++k) pl[k] = (uint8_t)rng.next();
      uint8_t frame[160];
      uint16_t n = frameBuild(h, &pl[0], frame, sizeof frame, key);
      std::vector<uint8_t> halves = toHalves(frame, n);
      Caught c;
      if (sound) {
        SoundParams p = SoundParams::typical(profile(id)->halfMicros / 1000.0);
        p.snrDb = 20.0;
        p.echoGain = 0.15;
        c = receiveSound(soundChannel(halves, p, rng), id, key);
      } else {
        LightParams p = LightParams::typical(profile(id)->halfMicros / 1000.0);
        p.snrDb = 20.0;
        c = receiveLight(lightChannel(halves, p, rng), id, false, key);
      }
      if (c.got && c.payload == pl && c.hdr.counter == h.counter) ++ok;
    }
    char nm[64];
    snprintf(nm, sizeof nm, "auth.channel.%s", profile(id)->name);
    ckge(nm, ok, 5);
  }

  // And the forgery case with a channel in the way, so the tag is being asked
  // to do its job on bytes that really travelled.
  {
    Rng rng(99);
    Header h;
    h.ver = FRAME_VER; h.phy = PHY_LIGHT; h.flags = (uint8_t)(FLAG_LAST | FLAG_AUTH);
    h.seq = 1; h.total = 1; h.len = 16; h.xferid = 0x1000; h.counter = 77;
    std::vector<uint8_t> pl(16, 0x5A);
    uint8_t frame[160];
    uint16_t n = frameBuild(h, &pl[0], frame, sizeof frame, key);
    frame[7] ^= 0x01;                                   // another sequence
    uint16_t crc = 0xFFFF;
    for (uint16_t k = 6; k < (uint16_t)(n - 2); ++k) crc = crc16Update(crc, frame[k]);
    frame[n - 2] = (uint8_t)(crc >> 8);
    frame[n - 1] = (uint8_t)(crc & 0xFF);
    LightParams p = LightParams::typical(profile(P_LIGHT_STD)->halfMicros / 1000.0);
    p.snrDb = 20.0;
    Caught c = receiveLight(lightChannel(toHalves(frame, n), p, rng),
                            P_LIGHT_STD, false, key);
    ck("auth.channel.forgery_refused", c.got ? 1 : 0, 0);
  }
}

// ---------------------------------------------------------------------------
// Spatial multiplexing over real optics. The question the simulator exists to
// answer is not whether striping works, which is arithmetic, but how much
// light from the neighbouring patch a sensor can collect before it stops
// working.
// ---------------------------------------------------------------------------
static bool spatialTrial(uint8_t lanes, const SpatialParams& base, Rng& rng,
                         uint8_t len, const uint8_t* key) {
  Header h;
  h.ver = FRAME_VER;
  h.phy = PHY_LIGHT;
  h.flags = (uint8_t)(FLAG_LAST | (key ? FLAG_AUTH : 0));
  h.seq = (uint8_t)(rng.next() & 0x7F);
  h.total = 1;
  h.len = len;
  h.xferid = (uint16_t)(rng.next() & 0xFFFF);
  h.counter = 1;
  std::vector<uint8_t> pl(len);
  for (uint8_t i = 0; i < len; ++i) pl[i] = (uint8_t)rng.next();
  uint8_t frame[160];
  uint16_t n = frameBuild(h, len ? &pl[0] : (const uint8_t*)"", frame,
                          sizeof frame, key);
  std::vector<std::vector<uint8_t> > striped = stripeHalves(frame, n, lanes);
  SpatialParams p = base;
  p.lanes = lanes;
  std::vector<std::vector<uint16_t> > adc = spatialChannel(striped, p, rng);
  Caught c = receiveSpatial(adc, P_LIGHT_STD, lanes, key);
  return c.got && c.payload == pl;
}

static double spatialFer(uint8_t lanes, double crosstalk, int trials,
                         uint32_t seed) {
  Rng rng(seed);
  SpatialParams p = SpatialParams::typical(lanes,
                                           profile(P_LIGHT_STD)->halfMicros / 1000.0);
  p.base.snrDb = 20.0;
  p.crosstalk = crosstalk;
  int bad = 0;
  for (int i = 0; i < trials; ++i)
    if (!spatialTrial(lanes, p, rng, 32, 0)) ++bad;
  return (double)bad / trials;
}

static void spatialSuite() {
  // One lane through the spatial front end must behave exactly like the
  // single patch link, because it IS the single patch link.
  {
    SpatialParams p = SpatialParams::typical(1, profile(P_LIGHT_STD)->halfMicros / 1000.0);
    p.base.snrDb = 20.0;
    p.crosstalk = 0.0;
    Rng rng(31337);
    int ok = 0;
    for (int i = 0; i < 6; ++i) if (spatialTrial(1, p, rng, 32, 0)) ++ok;
    ckge("spatial.one_lane_still_works", ok, 6);
  }

  // Two, three and four patches with the crosstalk of a sensibly spaced row.
  for (uint8_t lanes = 2; lanes <= SPATIAL_MAX_LANES; ++lanes) {
    SpatialParams p = SpatialParams::typical(lanes,
                                             profile(P_LIGHT_STD)->halfMicros / 1000.0);
    p.base.snrDb = 20.0;
    p.crosstalk = 0.05;
    Rng rng((uint32_t)(900 + lanes));
    int ok = 0;
    for (int i = 0; i < 6; ++i) if (spatialTrial(lanes, p, rng, 32, 0)) ++ok;
    char nm[64];
    snprintf(nm, sizeof nm, "spatial.lanes%u.clean", lanes);
    ckge(nm, ok, 6);
  }

  // Sensors at different distances, which is what a hand built holder gives
  // you. Each lane runs its own gain tracker, so this should cost nothing.
  {
    SpatialParams p = SpatialParams::typical(4, profile(P_LIGHT_STD)->halfMicros / 1000.0);
    p.base.snrDb = 20.0;
    p.crosstalk = 0.05;
    p.laneGain[0] = 1.0; p.laneGain[1] = 0.55;
    p.laneGain[2] = 1.35; p.laneGain[3] = 0.75;
    Rng rng(4004);
    int ok = 0;
    for (int i = 0; i < 6; ++i) if (spatialTrial(4, p, rng, 32, 0)) ++ok;
    ckge("spatial.uneven_gain_tolerated", ok, 5);
  }

  // Authentication travels unchanged, because striping is a decision about
  // where bits sit on the glass and not about what the frame says.
  {
    uint8_t key[AUTH_KEY_BYTES];
    for (uint8_t i = 0; i < AUTH_KEY_BYTES; ++i) key[i] = (uint8_t)(i * 3 + 5);
    SpatialParams p = SpatialParams::typical(4, profile(P_LIGHT_STD)->halfMicros / 1000.0);
    p.base.snrDb = 20.0;
    p.crosstalk = 0.05;
    Rng rng(777);
    int ok = 0;
    for (int i = 0; i < 6; ++i) if (spatialTrial(4, p, rng, 32, key)) ++ok;
    ckge("spatial.authenticated", ok, 5);
  }

  // Crosstalk has to hurt, and it has to hurt more with more patches, or the
  // model is not modelling anything.
  {
    double two = spatialFer(2, 0.30, 12, 5150);
    double four = spatialFer(4, 0.30, 12, 5150);
    double clean4 = spatialFer(4, 0.02, 12, 5150);
    ckle("spatial.clean_is_clean", clean4, 0.0);
    ck("spatial.crosstalk_hurts", four > clean4 ? 1 : 0, 1);
    ck("spatial.more_lanes_more_hurt", four >= two ? 1 : 0, 1);
  }

  // The threshold is predictable rather than empirical, and this asserts the
  // prediction rather than the measurement.
  //
  // Every patch is Manchester coded and every patch is driven by the same
  // screen refresh, so an interfering patch does not average away over a
  // symbol: it contributes a fixed offset of plus or minus its crosstalk to
  // the same difference of halves the decision is made on. The decision
  // survives while the interference cannot outvote the wanted signal, which
  // is while crosstalk times (lanes minus one) stays under one. So the
  // ceiling is 1/(N-1): about 1.0 at two patches, 0.5 at three, 0.33 at four.
  //
  // Measured, the knee lands a little below each of those, because noise,
  // sensor lag and the gain tracker have already eaten some of the margin
  // before the interference alone would flip anything. Two patches never
  // fail in range at all, which is what the arithmetic says should happen.
  {
    ckle("spatial.knee.two_never_fails", spatialFer(2, 0.70, 10, 2024), 0.0);
    ckle("spatial.knee.three_clean_below", spatialFer(3, 0.30, 10, 2024), 0.0);
    ck("spatial.knee.three_broken_above",
       spatialFer(3, 0.50, 10, 2024) >= 0.9 ? 1 : 0, 1);
    ckle("spatial.knee.four_clean_below", spatialFer(4, 0.20, 10, 2024), 0.0);
    ck("spatial.knee.four_broken_above",
       spatialFer(4, 0.35, 10, 2024) >= 0.9 ? 1 : 0, 1);
  }
}

static void spatialTable() {
  printf("\nFrame error rate against patch crosstalk, LIGHT-STD, 32 byte\n");
  printf("payload, 20 dB, 16 frames per cell. Crosstalk is the fraction of\n");
  printf("EACH other patch's light landing on a sensor.\n");
  printf("The cliff sits just under 1/(lanes-1), which is where an\n");
  printf("interfering patch can outvote the wanted one.\n\n");
  static const double kX[] = { 0.00, 0.05, 0.10, 0.15, 0.20, 0.30, 0.40 };
  printf("| lanes |");
  for (int i = 0; i < 7; ++i) printf(" %5.2f |", kX[i]);
  printf("\n|-------|");
  for (int i = 0; i < 7; ++i) printf("-------|");
  printf("\n");
  for (uint8_t lanes = 2; lanes <= SPATIAL_MAX_LANES; ++lanes) {
    printf("| %5u |", lanes);
    for (int i = 0; i < 7; ++i) {
      printf(" %5.2f |", spatialFer(lanes, kX[i], 16, 2024));
      fflush(stdout);
    }
    printf("\n");
  }
}

// ---------------------------------------------------------------------------
static const double kSnr[] = { -6.0, -3.0, 0.0, 3.0, 6.0, 12.0, 20.0 };
static const int kSnrN = 7;

static void ferTable(int trials, uint8_t len) {
  printf("\nFrame error rate against SNR, %d byte payload, %d frames per cell,\n",
         len, trials);
  printf("no FEC, single transmission, deterministic noise seed.\n\n");
  printf("| profile    |");
  for (int i = 0; i < kSnrN; ++i) printf(" %5.0f dB |", kSnr[i]);
  printf("\n|------------|");
  for (int i = 0; i < kSnrN; ++i) printf("---------|");
  printf("\n");

  static const uint8_t lightIds[3] = { P_LIGHT_SLOW, P_LIGHT_STD, P_LIGHT_FAST };
  for (int k = 0; k < 3; ++k) {
    printf("| %-10s |", profile(lightIds[k])->name);
    for (int i = 0; i < kSnrN; ++i) {
      double f = ferLight(lightIds[k], kSnr[i], trials, false, len, false,
                          0xA1B2 + i * 7 + k * 101);
      printf("  %5.2f  |", f);
      fflush(stdout);
    }
    printf("\n");
  }
  static const uint8_t soundIds[3] = { P_SOUND_SLOW, P_SOUND_STD, P_SOUND_FAST };
  for (int k = 0; k < 3; ++k) {
    printf("| %-10s |", profile(soundIds[k])->name);
    for (int i = 0; i < kSnrN; ++i) {
      double f = ferSound(soundIds[k], kSnr[i], trials, len, false,
                          0xC3D4 + i * 13 + k * 211);
      printf("  %5.2f  |", f);
      fflush(stdout);
    }
    printf("\n");
  }
  printf("| %-10s |", "LIGHT-SLOW LDR");
  for (int i = 0; i < kSnrN; ++i) {
    double f = ferLight(P_LIGHT_SLOW, kSnr[i], trials, true, len, false,
                        0xE5F6 + i * 5);
    printf("  %5.2f  |", f);
    fflush(stdout);
  }
  printf("\n");
  printf("| %-10s |", "LIGHT-STD LDR");
  for (int i = 0; i < kSnrN; ++i) {
    double f = ferLight(P_LIGHT_STD, kSnr[i], trials, true, len, false,
                        0x1234 + i * 5);
    printf("  %5.2f  |", f);
    fflush(stdout);
  }
  LightParams cell = LightParams::ldr(1.0);
  printf("\n\nSNR is the swing at the sensor against the noise rms at the "
         "sensor.\nThe LDR rows use a sensor model with a %.0f ms rise and a "
         "%.0f ms fall, which\nis where the trailing edge smear comes from. "
         "That model also runs a faster\nenvelope tracker, because a cell "
         "that droops back toward dark never returns\nto the floor a slow "
         "tracker remembers.\n", cell.sensorRiseMs, cell.sensorFallMs);
}

int main(int argc, char** argv) {
  bool ferOnly = (argc > 1 && !strcmp(argv[1], "--fer-only"));
  int trials = 24;
  uint8_t len = 16;

  if (!ferOnly) {
    // --- every profile must carry a block in good conditions ---------------
    {
      LightParams p = LightParams::typical(1.0);
      p.snrDb = 20.0;
      for (uint8_t id = P_LIGHT_SLOW; id <= P_LIGHT_FAST; ++id) {
        // Each profile starts from its own known seed so a failure here is a
        // regression and not an unlucky draw. The same batch was run across
        // twenty five seeds during development at 200 of 200.
        Rng rng((uint32_t)(7 + id * 1000));
        // LIGHT-FAST names stable vsync as a precondition, so it is tested
        // with the timing jitter that precondition implies. The FER table
        // below holds the jitter constant instead, which is why LIGHT-FAST
        // gives up margin there.
        p.frameJitterMs = (id == P_LIGHT_FAST) ? 0.5 : 1.5;
        int ok = 0;
        for (int i = 0; i < 8; ++i) if (trialLight(id, p, rng, 32, false)) ++ok;
        char nm[64];
        snprintf(nm, sizeof nm, "light.clean.%s", profile(id)->name);
        ck(nm, ok, 8);
      }
    }
    {
      SoundParams p = SoundParams::typical(1.0);
      p.snrDb = 20.0;
      // The recommended setup is a close mic, which lowers the reflected
      // energy relative to the direct path. The reverberant case is tested
      // separately below and carried through the FER table.
      p.echoGain = 0.15;
      // Measured, and worth stating plainly: a good acoustic link is not a
      // perfect one. With a worst case ceramic resonator at half a percent
      // and a room that still answers back, about one block in twenty four
      // needs a second try even at 20 dB. Neither impairment does it alone.
      // That is the whole argument for repeat and for ASSISTED mode.
      int total = 0;
      for (uint8_t id = P_SOUND_SLOW; id <= P_SOUND_FAST; ++id) {
        Rng rng((uint32_t)(11 + id * 1000));
        int ok = 0;
        for (int i = 0; i < 8; ++i) if (trialSound(id, p, rng, 32, false)) ++ok;
        total += ok;
        char nm[64];
        snprintf(nm, sizeof nm, "sound.clean.%s", profile(id)->name);
        ckge(nm, ok, 7);
      }
      ckge("sound.clean.aggregate", total, 23);
    }

    // --- FEC must carry a block the plain path cannot ------------------------
    {
      Rng rng(23);
      LightParams p = LightParams::typical(1.0);
      p.snrDb = 20.0;
      int ok = 0;
      for (int i = 0; i < 8; ++i) if (trialLight(P_LIGHT_STD, p, rng, 32, true)) ++ok;
      ck("light.fec.clean", ok, 8);
    }
    {
      Rng rng(29);
      SoundParams p = SoundParams::typical(1.0);
      p.snrDb = 20.0;
      int ok = 0;
      for (int i = 0; i < 8; ++i) if (trialSound(P_SOUND_STD, p, rng, 32, true)) ++ok;
      ck("sound.fec.clean", ok, 8);
    }

    // --- what an LDR actually costs -----------------------------------------
    // The Manchester decision compares two integrated halves rather than
    // testing against a threshold, so an asymmetric sensor does not fall over
    // outright. What it does is eat margin, and it eats more of it the faster
    // the profile runs. That is the measured reason for gating an LDR to the
    // slowest profile, and it is worth more than an assertion that it fails.
    {
      Rng rng(31);
      LightParams p = LightParams::ldr(1.0);
      p.snrDb = 20.0;
      int slow = 0;
      for (int i = 0; i < 8; ++i)
        if (trialLight(P_LIGHT_SLOW, p, rng, 16, false)) ++slow;
      ck("ldr.slow_works", slow, 8);

      double marginal = 7.0;
      double photoFast = ferLight(P_LIGHT_FAST, marginal, 12, false, 16, false, 313);
      double ldrFast   = ferLight(P_LIGHT_FAST, marginal, 12, true, 16, false, 313);
      double ldrSlow   = ferLight(P_LIGHT_SLOW, marginal, 12, true, 16, false, 313);
      ck("ldr.costs_margin_when_fast", ldrFast > photoFast ? 1 : 0, 1);
      ck("ldr.slow_beats_fast", ldrSlow <= ldrFast ? 1 : 0, 1);

      // A genuinely slow cell in a dim room cannot hold the fast profile.
      Rng rng2(317);
      LightParams severe = LightParams::ldr(1.0, 120.0);
      severe.snrDb = 20.0;
      int sfast = 0, sslow = 0;
      for (int i = 0; i < 8; ++i) {
        if (trialLight(P_LIGHT_FAST, severe, rng2, 16, false)) ++sfast;
        if (trialLight(P_LIGHT_SLOW, severe, rng2, 16, false)) ++sslow;
      }
      ck("ldr.severe_fast_mostly_fails", sfast <= 2 ? 1 : 0, 1);
      ck("ldr.severe_slow_survives", sslow >= 6 ? 1 : 0, 1);
    }

    // --- transmitter jitter, which tkinter will certainly produce ------------
    {
      Rng rng(37);
      LightParams p = LightParams::typical(1.0);
      p.snrDb = 20.0;
      p.frameJitterMs = 4.0;      // 12 percent of a LIGHT-STD half symbol
      int ok = 0;
      for (int i = 0; i < 8; ++i) if (trialLight(P_LIGHT_STD, p, rng, 16, false)) ++ok;
      ck("light.jitter_tolerated", ok, 8);
    }

    // --- mains flicker straight onto the sensor ------------------------------
    {
      Rng rng(41);
      LightParams p = LightParams::typical(1.0);
      p.snrDb = 20.0;
      p.rippleCounts = 90.0;      // room lights aimed at the sensor
      int ok = 0;
      for (int i = 0; i < 8; ++i) if (trialLight(P_LIGHT_STD, p, rng, 16, false)) ++ok;
      ck("light.flicker_survivable_at_std", ok >= 6 ? 1 : 0, 1);

      // and the sniffer must actually see it
      std::vector<uint8_t> payload;
      std::vector<uint8_t> frame = buildBlock(rng, 16, false, payload);
      std::vector<uint8_t> halves = toHalves(&frame[0], (uint16_t)frame.size());
      p.halfMs = profile(P_LIGHT_STD)->halfMicros / 1000.0;
      std::vector<uint16_t> adc = lightChannel(halves, p, rng);
      LightRx rx;
      bool sawFlicker = false;
      for (size_t i = 0; i < adc.size(); ++i) {
        int16_t lv = 0; bool tr = false;
        rx.push(adc[i], lv, tr);
        if (rx.flicker()) sawFlicker = true;
      }
      ck("light.flicker_detected", sawFlicker ? 1 : 0, 1);
    }
    {
      // A clean channel must not raise a false flicker alarm.
      Rng rng(43);
      LightParams p = LightParams::typical(1.0);
      p.snrDb = 26.0;
      p.rippleCounts = 1.0;
      p.halfMs = profile(P_LIGHT_STD)->halfMicros / 1000.0;
      std::vector<uint8_t> payload;
      std::vector<uint8_t> frame = buildBlock(rng, 16, false, payload);
      std::vector<uint8_t> halves = toHalves(&frame[0], (uint16_t)frame.size());
      std::vector<uint16_t> adc = lightChannel(halves, p, rng);
      LightRx rx;
      int flickers = 0;
      for (size_t i = 0; i < adc.size(); ++i) {
        int16_t lv = 0; bool tr = false;
        rx.push(adc[i], lv, tr);
        if (rx.flicker()) ++flickers;
      }
      ck("light.no_false_flicker", flickers == 0 ? 1 : 0, 1);
    }

    // --- carrier gate --------------------------------------------------------
    {
      Rng rng(47);
      LightRx rx;
      for (int i = 0; i < 3000; ++i) {
        int16_t lv = 0; bool tr = false;
        rx.push((uint16_t)(400 + (int)(rng.gauss() * 1.0)), lv, tr);
      }
      ck("light.dark_when_static", rx.carrier() ? 1 : 0, 0);
      LinkReport r = assessLink(false, rx.carrier(), rx.pkpk(), 60, 0,
                                8533, false, 9999, 0);
      ck("light.reports_dark", r.state, LINK_DARK);
    }
    {
      Rng rng(53);
      SoundRx rx;
      for (int i = 0; i < 20000; ++i) {
        int16_t lv = 0; bool tr = false;
        rx.push((uint16_t)(512 + (int)(rng.gauss() * 2.0)), lv, tr);
      }
      ck("sound.deaf_on_silence", rx.carrier() ? 1 : 0, 0);
      LinkReport r = assessLink(true, rx.carrier(), 0, 40, 0, 2048, false, 9999, 0);
      ck("sound.reports_deaf", r.state, LINK_DEAF);
    }
    {
      // A real tone must open the gate.
      Rng rng(59);
      SoundParams p = SoundParams::typical(profile(P_SOUND_STD)->halfMicros / 1000.0);
      p.snrDb = 20.0;
      std::vector<uint8_t> payload;
      std::vector<uint8_t> frame = buildBlock(rng, 16, false, payload);
      std::vector<uint8_t> halves = toHalves(&frame[0], (uint16_t)frame.size());
      std::vector<uint16_t> adc = soundChannel(halves, p, rng);
      SoundRx rx;
      bool heard = false;
      for (size_t i = 0; i < adc.size(); ++i) {
        int16_t lv = 0; bool tr = false;
        if (rx.push(adc[i], lv, tr) && rx.carrier()) heard = true;
      }
      ck("sound.carrier_detected", heard ? 1 : 0, 1);
    }

    // --- resonator drift on the acoustic path --------------------------------
    {
      Rng rng(61);
      SoundParams p = SoundParams::typical(1.0);
      p.snrDb = 20.0;
      p.clockPpm = 10000.0;      // a full one percent, worse than the datasheet
      int ok = 0;
      for (int i = 0; i < 8; ++i) if (trialSound(P_SOUND_FAST, p, rng, 32, false)) ++ok;
      ck("sound.drift_tolerated", ok >= 7 ? 1 : 0, 1);
    }

    // --- a reverberant room ---------------------------------------------------
    {
      Rng rng(67);
      SoundParams p = SoundParams::typical(1.0);
      p.snrDb = 18.0;
      p.echoGain = 0.55;
      p.echoMs = 24.0;
      int slow = 0, fast = 0;
      for (int i = 0; i < 8; ++i) {
        if (trialSound(P_SOUND_SLOW, p, rng, 16, false)) ++slow;
        if (trialSound(P_SOUND_FAST, p, rng, 16, false)) ++fast;
      }
      ck("sound.reverb_slow_ok", slow >= 7 ? 1 : 0, 1);
      ck("sound.reverb_costs_speed", fast <= slow ? 1 : 0, 1);
    }

    // --- the channel must not manufacture a block out of nothing -------------
    {
      Rng rng(71);
      LightParams p = LightParams::typical(profile(P_LIGHT_STD)->halfMicros / 1000.0);
      p.snrDb = -20.0;
      std::vector<uint8_t> halves(4000, 0);
      for (size_t i = 0; i < halves.size(); ++i) halves[i] = (uint8_t)(rng.next() & 1);
      std::vector<uint16_t> adc = lightChannel(halves, p, rng);
      Caught c = receiveLight(adc, P_LIGHT_STD, false);
      ck("light.noise_no_phantom_block", c.got ? 1 : 0, 0);
    }

    // --- FER must improve with SNR, not wander -------------------------------
    {
      double low = ferLight(P_LIGHT_STD, -6.0, 16, false, 16, false, 991);
      double high = ferLight(P_LIGHT_STD, 20.0, 16, false, 16, false, 991);
      ck("fer.light_monotone", high <= low ? 1 : 0, 1);
      ckle("fer.light_std_good_snr", high, 0.0);
      double slow = ferSound(P_SOUND_SLOW, 0.0, 16, 16, false, 997);
      double fast = ferSound(P_SOUND_FAST, 0.0, 16, 16, false, 997);
      ck("fer.sound_slow_beats_fast", slow <= fast ? 1 : 0, 1);
    }

    authOverChannel();
    spatialSuite();

    printf("\n");
    if (!g_fail.empty()) {
      for (size_t i = 0; i < g_fail.size(); ++i)
        printf("  FAIL %s\n", g_fail[i].c_str());
      printf("test_channel: FAIL %d/%d\n", g_pass, (int)(g_pass + g_fail.size()));
      return 1;
    }
    printf("test_channel: PASS %d/%d\n", g_pass, g_pass);
  }

  ferTable(trials, len);
  spatialTable();
  return 0;
}
