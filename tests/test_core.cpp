// AIRGAP host test: CRC, Manchester, SFD, framing, FEC, profiles.
// AIRGAP :: test_core.cpp :: v1.4.1
//
// Reads tests/vectors.json, the same file airgap.py selftest reads. If the
// two implementations ever disagree on a byte, both suites fail. This is the
// single most valuable test in the project.
//
// Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <map>

#include "../airgap_rx/airgap_core.h"
#include "../airgap_rx/airgap_spatial.h"

using namespace airgap;

// ---------------------------------------------------------------------------
// A minimal JSON reader. No dependency, because the harness has to build with
// nothing but g++ and make.
// ---------------------------------------------------------------------------
struct JV {
  enum T { NUL, BOOL, NUM, STR, ARR, OBJ } t;
  bool b;
  double num;
  std::string str;
  std::vector<JV> arr;
  std::map<std::string, JV> obj;
  JV() : t(NUL), b(false), num(0) {}

  const JV& operator[](const char* k) const {
    static JV nul;
    std::map<std::string, JV>::const_iterator it = obj.find(k);
    return (it == obj.end()) ? nul : it->second;
  }
  const JV& operator[](size_t i) const {
    static JV nul;
    return (i < arr.size()) ? arr[i] : nul;
  }
  int i() const { return (int)llround(num); }
  unsigned u() const { return (unsigned)llround(num); }
  double d() const { return num; }
  const std::string& s() const { return str; }
  size_t size() const { return arr.size(); }
};

struct JParser {
  const char* p;
  explicit JParser(const char* src) : p(src) {}
  void ws() { while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') ++p; }
  JV value() {
    ws();
    JV v;
    if (*p == '{') {
      v.t = JV::OBJ; ++p; ws();
      if (*p == '}') { ++p; return v; }
      for (;;) {
        ws();
        JV key = value();
        ws();
        if (*p == ':') ++p;
        v.obj[key.str] = value();
        ws();
        if (*p == ',') { ++p; continue; }
        if (*p == '}') { ++p; break; }
        break;
      }
    } else if (*p == '[') {
      v.t = JV::ARR; ++p; ws();
      if (*p == ']') { ++p; return v; }
      for (;;) {
        v.arr.push_back(value());
        ws();
        if (*p == ',') { ++p; continue; }
        if (*p == ']') { ++p; break; }
        break;
      }
    } else if (*p == '"') {
      v.t = JV::STR; ++p;
      while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
          ++p;
          char c = *p++;
          if (c == 'n') v.str += '\n';
          else if (c == 't') v.str += '\t';
          else v.str += c;
        } else {
          v.str += *p++;
        }
      }
      if (*p == '"') ++p;
    } else if (!strncmp(p, "true", 4)) { v.t = JV::BOOL; v.b = true; p += 4; }
    else if (!strncmp(p, "false", 5)) { v.t = JV::BOOL; v.b = false; p += 5; }
    else if (!strncmp(p, "null", 4)) { v.t = JV::NUL; p += 4; }
    else {
      v.t = JV::NUM;
      char* end = 0;
      v.num = strtod(p, &end);
      p = end ? end : p + 1;
    }
    return v;
  }
};

// ---------------------------------------------------------------------------
// Assertions
// ---------------------------------------------------------------------------
static int g_pass = 0;
static std::vector<std::string> g_fail;

static void ck(const char* name, long got, long want) {
  if (got == want) { ++g_pass; return; }
  char buf[256];
  snprintf(buf, sizeof buf, "%s: got %ld want %ld", name, got, want);
  g_fail.push_back(buf);
}

static void cks(const char* name, const std::string& got, const std::string& want) {
  if (got == want) { ++g_pass; return; }
  char buf[512];
  snprintf(buf, sizeof buf, "%s: got %s want %s", name, got.c_str(), want.c_str());
  g_fail.push_back(buf);
}

static void ckd(const char* name, double got, double want, double tol) {
  if (fabs(got - want) <= tol) { ++g_pass; return; }
  char buf[256];
  snprintf(buf, sizeof buf, "%s: got %.4f want %.4f", name, got, want);
  g_fail.push_back(buf);
}

static std::string hex(const uint8_t* d, size_t n) {
  static const char* H = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) { s += H[d[i] >> 4]; s += H[d[i] & 15]; }
  return s;
}

static std::vector<uint8_t> unhex(const std::string& s) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) {
    char b[3] = { s[i], s[i + 1], 0 };
    out.push_back((uint8_t)strtol(b, 0, 16));
  }
  return out;
}

// ---------------------------------------------------------------------------
// A software decoder harness fed with clean half symbols, so the frame parser
// is exercised without any channel in the way.
// ---------------------------------------------------------------------------
struct Catch1 : public BlockSink {
  bool got; Header h; std::vector<uint8_t> pl; uint32_t bad;
  Catch1() : got(false), bad(0), authFails(0), why(AUTHFAIL_NONE) {}
  void onBlock(const Header& hh, const uint8_t* p, uint8_t n) {
    got = true; h = hh; pl.assign(p, p + n);
  }
  void onBadBlock(uint8_t, uint16_t) { ++bad; }
  uint32_t authFails; AuthFail why;
  void onAuthFail(uint8_t, uint16_t, AuthFail w) { ++authFails; why = w; }
};

static void pushFrame(Decoder& d, const uint8_t* f, uint16_t n) {
  const int16_t HI = 400, LO = -400;
  d.pushHalfSymbol(LO); d.pushHalfSymbol(LO);
  for (uint16_t i = 0; i < n; ++i) {
    for (int8_t b = 7; b >= 0; --b) {
      if ((f[i] >> b) & 1) { d.pushHalfSymbol(LO); d.pushHalfSymbol(HI); }
      else                 { d.pushHalfSymbol(HI); d.pushHalfSymbol(LO); }
    }
  }
  d.pushHalfSymbol(LO); d.pushHalfSymbol(LO);
}

int main(int argc, char** argv) {
  const char* path = (argc > 1) ? argv[1] : "vectors.json";
  FILE* fh = fopen(path, "rb");
  if (!fh) { fprintf(stderr, "cannot open %s\n", path); return 2; }
  std::string src;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, fh)) > 0) src.append(buf, n);
  fclose(fh);
  JParser jp(src.c_str());
  JV V = jp.value();

  // --- constants -----------------------------------------------------------
  const JV& C = V["constants"];
  ck("const.sfd", SFD_PATTERN, C["sfd"].i());
  ck("const.sfd_max_errors", SFD_MAX_ERRORS, C["sfd_max_errors"].i());
  ck("const.preamble", PREAMBLE_SYMS, C["preamble_syms"].i());
  ck("const.header_bytes", HEADER_BYTES, C["header_bytes"].i());
  ck("const.max_payload", MAX_PAYLOAD, C["max_payload"].i());
  ck("const.crc_bytes", CRC_BYTES, C["crc_bytes"].i());
  ck("const.frame_ver", FRAME_VER, C["frame_ver"].i());
  ck("const.gap_bits", GAP_BITS, C["gap_bits"].i());
  ck("const.level_rate", LEVEL_RATE_HZ, C["level_rate_hz"].i());
  cks("const.version", AIRGAP_VERSION, C["version"].s());

  // --- profiles ------------------------------------------------------------
  const JV& P = V["profiles"];
  ck("profile.count", (long)P.size(), P_COUNT);
  for (size_t i = 0; i < P.size(); ++i) {
    const JV& p = P[i];
    int8_t id = profileByName(p["name"].s().c_str());
    ck(("profile.lookup." + p["name"].s()).c_str(), id, (long)i);
    if (id < 0) continue;
    const Profile* pr = profile((uint8_t)id);
    cks(("profile.name." + p["name"].s()).c_str(), pr->name, p["name"].s());
    ck(("profile.half_us." + p["name"].s()).c_str(), pr->halfMicros,
       p["half_us"].i());
    ck(("profile.half_q8." + p["name"].s()).c_str(), pr->halfQ8, p["half_q8"].i());
    ck(("profile.phy." + p["name"].s()).c_str(), pr->phy,
       p["phy"].s() == "light" ? PHY_LIGHT : PHY_SOUND);
    ckd(("profile.raw_bps." + p["name"].s()).c_str(),
        rawBitsPerThousand((uint8_t)id) / 1000.0, p["raw_bps"].d(), 0.02);
    ckd(("profile.payload_bps." + p["name"].s()).c_str(),
        payloadMillibytesPerSec((uint8_t)id, MAX_PAYLOAD) * 8.0 / 1000.0,
        p["payload_bps_32"].d(), 0.05);
  }

  // --- CRC -----------------------------------------------------------------
  const JV& CR = V["crc"];
  for (size_t i = 0; i < CR.size(); ++i) {
    std::vector<uint8_t> d = unhex(CR[i]["hex"].s());
    ck(("crc." + CR[i]["note"].s()).c_str(),
       crc16(d.empty() ? (const uint8_t*)"" : &d[0], (uint16_t)d.size()),
       CR[i]["crc"].i());
  }
  ck("crc.incremental", crc16Update(crc16Update(0xFFFF, 'h'), 'i'),
     crc16((const uint8_t*)"hi", 2));

  // --- Manchester ----------------------------------------------------------
  const JV& M = V["manchester"];
  for (size_t i = 0; i < M.size(); ++i) {
    uint8_t b = (uint8_t)M[i]["byte"].i();
    uint8_t enc[2];
    manchesterEncodeByte(b, enc);
    char nm[64];
    snprintf(nm, sizeof nm, "manch.enc.%02X", b);
    cks(nm, hex(enc, 2), M[i]["encoded"].s());
    // round trip through the pair decoder
    uint8_t rebuilt = 0;
    uint16_t v = (uint16_t)((enc[0] << 8) | enc[1]);
    bool ok = true;
    for (int8_t k = 7; k >= 0; --k) {
      bool first = (v >> (2 * k + 1)) & 1;
      bool second = (v >> (2 * k)) & 1;
      bool bit = false;
      if (!manchesterDecodePair(first, second, bit)) ok = false;
      rebuilt = (uint8_t)((rebuilt << 1) | (bit ? 1 : 0));
    }
    snprintf(nm, sizeof nm, "manch.round.%02X", b);
    ck(nm, rebuilt, b);
    snprintf(nm, sizeof nm, "manch.legal.%02X", b);
    ck(nm, ok ? 1 : 0, 1);
  }
  {
    bool bit = false;
    ck("manch.violation.11", manchesterDecodePair(true, true, bit) ? 1 : 0, 0);
    ck("manch.violation.00", manchesterDecodePair(false, false, bit) ? 1 : 0, 0);
    ck("manch.one_is_low_high", manchesterDecodePair(false, true, bit) && bit ? 1 : 0, 1);
    ck("manch.zero_is_high_low", manchesterDecodePair(true, false, bit) && !bit ? 1 : 0, 1);
  }

  // --- headers -------------------------------------------------------------
  const JV& H = V["headers"];
  for (size_t i = 0; i < H.size(); ++i) {
    Header h;
    h.ver = (uint8_t)H[i]["ver"].i();
    h.phy = (uint8_t)H[i]["phy"].i();
    h.flags = (uint8_t)H[i]["flags"].i();
    h.seq = (uint8_t)H[i]["seq"].i();
    h.total = (uint8_t)H[i]["total"].i();
    h.len = (uint8_t)H[i]["len"].i();
    h.xferid = (uint16_t)H[i]["xferid"].i();
    uint8_t packed[HEADER_BYTES];
    ck(("hdr.packok." + H[i]["note"].s()).c_str(), headerPack(h, packed) ? 1 : 0, 1);
    cks(("hdr.pack." + H[i]["note"].s()).c_str(), hex(packed, HEADER_BYTES),
        H[i]["hex"].s());
    Header u;
    ck(("hdr.unpackok." + H[i]["note"].s()).c_str(), headerUnpack(packed, u) ? 1 : 0, 1);
    ck(("hdr.ver." + H[i]["note"].s()).c_str(), u.ver, h.ver);
    ck(("hdr.phy." + H[i]["note"].s()).c_str(), u.phy, h.phy);
    ck(("hdr.flags." + H[i]["note"].s()).c_str(), u.flags, h.flags);
    ck(("hdr.seq." + H[i]["note"].s()).c_str(), u.seq, h.seq);
    ck(("hdr.total." + H[i]["note"].s()).c_str(), u.total, h.total);
    ck(("hdr.len." + H[i]["note"].s()).c_str(), u.len, h.len);
    ck(("hdr.xferid." + H[i]["note"].s()).c_str(), u.xferid, h.xferid);
  }
  {
    Header h; h.ver = 1; h.phy = 0; h.flags = 0; h.seq = 0; h.total = 1;
    h.len = 33; h.xferid = 0;
    uint8_t packed[HEADER_BYTES];
    ck("hdr.reject_oversize", headerPack(h, packed) ? 1 : 0, 0);
    uint8_t bad[6] = { 0x20, 0, 0, 0, 0, 0 };   // version 2
    Header u;
    ck("hdr.reject_version", headerUnpack(bad, u) ? 1 : 0, 0);
    uint8_t bad2[6] = { 0x10, 0, 0, 99, 0, 0 }; // len 99
    ck("hdr.reject_len", headerUnpack(bad2, u) ? 1 : 0, 0);
  }

  // --- SFD -----------------------------------------------------------------
  ck("sfd.exact", sfdHit(SFD_PATTERN) ? 1 : 0, 1);
  for (int b = 0; b < 16; ++b) {
    char nm[32];
    snprintf(nm, sizeof nm, "sfd.one_error.%d", b);
    ck(nm, sfdHit((uint16_t)(SFD_PATTERN ^ (1u << b))) ? 1 : 0, 1);
  }
  ck("sfd.two_errors", sfdHit((uint16_t)(SFD_PATTERN ^ 0x0003)) ? 1 : 0, 0);
  ck("sfd.inverted", sfdHit((uint16_t)~SFD_PATTERN) ? 1 : 0, 0);
  ck("sfd.zero", sfdHit(0) ? 1 : 0, 0);
  ck("popcount.0", popcount16(0), 0);
  ck("popcount.ffff", popcount16(0xFFFF), 16);
  ck("popcount.sfd", popcount16(SFD_PATTERN), 9);

  // --- FEC -----------------------------------------------------------------
  const JV& F = V["fec"];
  for (size_t i = 0; i < F.size(); ++i) {
    std::vector<uint8_t> pl = unhex(F[i]["payload"].s());
    uint8_t enc[128];
    uint16_t got = fecEncode(pl.empty() ? (const uint8_t*)"" : &pl[0],
                             (uint8_t)pl.size(), enc, sizeof enc);
    ck(("fec.size." + F[i]["note"].s()).c_str(), got,
       (long)(F[i]["encoded"].s().size() / 2));
    cks(("fec.enc." + F[i]["note"].s()).c_str(), hex(enc, got),
        F[i]["encoded"].s());
    uint8_t dec[MAX_PAYLOAD];
    uint16_t fixed = 0;
    ck(("fec.decok." + F[i]["note"].s()).c_str(),
       fecDecode(enc, got, (uint8_t)pl.size(), dec, MAX_PAYLOAD, &fixed) ? 1 : 0, 1);
    cks(("fec.round." + F[i]["note"].s()).c_str(), hex(dec, pl.size()),
        F[i]["payload"].s());
    ck(("fec.clean." + F[i]["note"].s()).c_str(), fixed, 0);
  }
  ck("fec.bytes.1", fecEncodedBytes(1), 2);
  ck("fec.bytes.4", fecEncodedBytes(4), 7);
  ck("fec.bytes.32", fecEncodedBytes(32), 56);

  // Every single bit error in every codeword must be repaired.
  {
    const uint8_t pl[4] = { 0x00, 0xFF, 0x5A, 0xA5 };
    uint8_t enc[16];
    uint16_t nEnc = fecEncode(pl, 4, enc, sizeof enc);
    for (uint16_t bit = 0; bit < 4u * 14u; ++bit) {
      uint8_t corrupt[16];
      memcpy(corrupt, enc, nEnc);
      corrupt[bit >> 3] ^= (uint8_t)(0x80u >> (bit & 7));
      uint8_t dec[MAX_PAYLOAD];
      uint16_t fixed = 0;
      fecDecode(corrupt, nEnc, 4, dec, MAX_PAYLOAD, &fixed);
      char nm[48];
      snprintf(nm, sizeof nm, "fec.repair_bit.%u", bit);
      ck(nm, memcmp(dec, pl, 4) == 0 && fixed == 1 ? 1 : 0, 1);
    }
    // A burst of eight consecutive on air bits lands one bit into each of
    // eight different codewords. That is the whole point of interleaving.
    for (uint16_t byteAt = 0; byteAt + 1 < nEnc; ++byteAt) {
      uint8_t corrupt[16];
      memcpy(corrupt, enc, nEnc);
      corrupt[byteAt] ^= 0xFF;
      uint8_t dec[MAX_PAYLOAD];
      uint16_t fixed = 0;
      fecDecode(corrupt, nEnc, 4, dec, MAX_PAYLOAD, &fixed);
      char nm[48];
      snprintf(nm, sizeof nm, "fec.repair_burst.%u", byteAt);
      ck(nm, memcmp(dec, pl, 4) == 0 ? 1 : 0, 1);
    }
  }

  // --- whole frames --------------------------------------------------------
  const JV& FR = V["frames"];
  for (size_t i = 0; i < FR.size(); ++i) {
    Header h;
    h.ver = FRAME_VER;
    h.phy = (uint8_t)FR[i]["phy"].i();
    h.flags = (uint8_t)((FR[i]["last"].i() ? FLAG_LAST : 0) |
                        (FR[i]["fec"].i() ? FLAG_FEC : 0));
    h.seq = (uint8_t)FR[i]["seq"].i();
    h.total = (uint8_t)FR[i]["total"].i();
    std::vector<uint8_t> pl = unhex(FR[i]["payload"].s());
    h.len = (uint8_t)pl.size();
    h.xferid = (uint16_t)FR[i]["xferid"].i();
    uint8_t frame[128];
    uint16_t nF = frameBuild(h, pl.empty() ? (const uint8_t*)"" : &pl[0],
                             frame, sizeof frame);
    cks(("frame." + FR[i]["note"].s()).c_str(), hex(frame, nF),
        FR[i]["frame"].s());
    ck(("frame.bits." + FR[i]["note"].s()).c_str(),
       frameBits(h.len, (h.flags & FLAG_FEC) != 0), nF * 8);

    // and it must decode straight back out
    Decoder d;
    Catch1 c;
    d.setSink(&c);
    pushFrame(d, frame, nF);
    ck(("frame.decoded." + FR[i]["note"].s()).c_str(), c.got ? 1 : 0, 1);
    if (c.got) {
      cks(("frame.payload." + FR[i]["note"].s()).c_str(),
          hex(c.pl.empty() ? (const uint8_t*)"" : &c.pl[0], c.pl.size()),
          FR[i]["payload"].s());
      ck(("frame.dseq." + FR[i]["note"].s()).c_str(), c.h.seq, h.seq);
      ck(("frame.dxfer." + FR[i]["note"].s()).c_str(), c.h.xferid, h.xferid);
      ck(("frame.dflags." + FR[i]["note"].s()).c_str(), c.h.flags, h.flags);
      ck(("frame.dcrcpass." + FR[i]["note"].s()).c_str(), d.blocksOk(), 1);
    }
  }

  // --- authentication ------------------------------------------------------
  {
    const JV& AU = V["auth"];
    std::vector<uint8_t> key = unhex(AU["key"].s());
    ck("auth.key_bytes", (long)AUTH_KEY_BYTES, AU["key_bytes"].i());
    ck("auth.counter_bytes", (long)AUTH_COUNTER_BYTES, AU["counter_bytes"].i());
    ck("auth.tag_bytes", (long)AUTH_TAG_BYTES, AU["tag_bytes"].i());
    ck("auth.flag", (long)FLAG_AUTH, AU["flag_auth"].i());
    ck("auth.fingerprint", (long)keyFingerprint(&key[0]),
       (long)(uint32_t)AU["fingerprint"].i());

    // SHA-256 against the published NIST vectors, carried in the shared file
    // so the Python side is checked against the identical list.
    const JV& SH = AU["sha256"];
    for (size_t i = 0; i < SH.size(); ++i) {
      std::vector<uint8_t> data = unhex(SH[i]["data"].s());
      uint8_t d[SHA256_DIGEST];
      sha256(data.empty() ? (const uint8_t*)"" : &data[0],
             (uint16_t)data.size(), d);
      cks(("sha256." + SH[i]["note"].s()).c_str(), hex(d, SHA256_DIGEST),
          SH[i]["digest"].s());
    }
    // The same digests again, one byte at a time, because the buffering in
    // sha256Update is where a hash implementation usually goes wrong.
    for (size_t i = 0; i < SH.size(); ++i) {
      std::vector<uint8_t> data = unhex(SH[i]["data"].s());
      Sha256 s;
      sha256Init(s);
      for (size_t k = 0; k < data.size(); ++k) sha256Update(s, &data[k], 1);
      uint8_t d[SHA256_DIGEST];
      sha256Final(s, d);
      cks(("sha256.bytewise." + SH[i]["note"].s()).c_str(),
          hex(d, SHA256_DIGEST), SH[i]["digest"].s());
    }

    const JV& HM = AU["hmac"];
    for (size_t i = 0; i < HM.size(); ++i) {
      std::vector<uint8_t> k = unhex(HM[i]["key"].s());
      std::vector<uint8_t> data = unhex(HM[i]["data"].s());
      uint8_t tag[SHA256_DIGEST];
      hmacSha256(&k[0], data.empty() ? (const uint8_t*)"" : &data[0],
                 (uint16_t)data.size(), tag);
      cks(("hmac." + HM[i]["note"].s()).c_str(), hex(tag, SHA256_DIGEST),
          HM[i]["tag"].s());
      // and through the streaming form, split at an awkward place
      Hmac h;
      hmacInit(h, &k[0]);
      size_t cut = data.size() / 3;
      if (cut) hmacUpdate(h, &data[0], (uint16_t)cut);
      if (data.size() > cut) hmacUpdate(h, &data[cut],
                                        (uint16_t)(data.size() - cut));
      uint8_t tag2[SHA256_DIGEST];
      hmacFinal(h, tag2);
      cks(("hmac.streamed." + HM[i]["note"].s()).c_str(),
          hex(tag2, SHA256_DIGEST), HM[i]["tag"].s());
    }

    ck("auth.ct.equal", constantTimeEqual((const uint8_t*)"abcdefgh",
                                          (const uint8_t*)"abcdefgh", 8) ? 1 : 0, 1);
    ck("auth.ct.first_differs", constantTimeEqual((const uint8_t*)"Xbcdefgh",
                                                  (const uint8_t*)"abcdefgh", 8) ? 1 : 0, 0);
    ck("auth.ct.last_differs", constantTimeEqual((const uint8_t*)"abcdefgX",
                                                 (const uint8_t*)"abcdefgh", 8) ? 1 : 0, 0);

    // Whole authenticated frames against the shared vectors.
    const JV& AF = V["auth_frames"];
    for (size_t i = 0; i < AF.size(); ++i) {
      Header h;
      h.ver = FRAME_VER;
      h.phy = (uint8_t)AF[i]["phy"].i();
      h.flags = (uint8_t)((AF[i]["last"].i() ? FLAG_LAST : 0) |
                          (AF[i]["fec"].i() ? FLAG_FEC : 0) | FLAG_AUTH);
      h.seq = (uint8_t)AF[i]["seq"].i();
      h.total = (uint8_t)AF[i]["total"].i();
      std::vector<uint8_t> pl = unhex(AF[i]["payload"].s());
      h.len = (uint8_t)pl.size();
      h.xferid = (uint16_t)AF[i]["xferid"].i();
      h.counter = (uint32_t)AF[i]["counter"].i();
      uint8_t frame[160];
      uint16_t nF = frameBuild(h, pl.empty() ? (const uint8_t*)"" : &pl[0],
                               frame, sizeof frame, &key[0]);
      cks(("authframe." + AF[i]["note"].s()).c_str(), hex(frame, nF),
          AF[i]["frame"].s());
      ck(("authframe.bits." + AF[i]["note"].s()).c_str(),
         frameBits(h.len, (h.flags & FLAG_FEC) != 0, true), nF * 8);

      Decoder d;
      Catch1 c;
      d.setSink(&c);
      d.setKey(&key[0]);
      d.setRequireAuth(true);
      pushFrame(d, frame, nF);
      ck(("authframe.decoded." + AF[i]["note"].s()).c_str(), c.got ? 1 : 0, 1);
      if (c.got) {
        ck(("authframe.counter." + AF[i]["note"].s()).c_str(),
           (long)c.h.counter, (long)h.counter);
        ck(("authframe.authok." + AF[i]["note"].s()).c_str(), d.authOk(), 1);
        ck(("authframe.dirty." + AF[i]["note"].s()).c_str(),
           d.replayStateDirty() ? 1 : 0, 1);
      }
    }

    // frameBuild must refuse to sign without a key rather than quietly
    // emitting an unauthenticated frame with the flag set.
    {
      Header h;
      h.ver = FRAME_VER; h.phy = PHY_LIGHT; h.flags = FLAG_AUTH;
      h.seq = 0; h.total = 1; h.len = 4; h.xferid = 1; h.counter = 1;
      uint8_t frame[64];
      ck("auth.no_key_no_frame",
         frameBuild(h, (const uint8_t*)"data", frame, sizeof frame, 0), 0);
    }

    // A forgery that is internally consistent: header changed, CRC repaired,
    // captured tag left in place. This is the case a CRC cannot catch and the
    // whole reason the tag exists.
    {
      Header h;
      h.ver = FRAME_VER; h.phy = PHY_LIGHT; h.flags = FLAG_AUTH;
      h.seq = 5; h.total = 9; h.len = 8; h.xferid = 0x4242; h.counter = 1000;
      const uint8_t pl[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
      uint8_t frame[64];
      uint16_t nF = frameBuild(h, pl, frame, sizeof frame, &key[0]);

      uint8_t forged[64];
      for (uint16_t k = 0; k < nF; ++k) forged[k] = frame[k];
      forged[7] ^= 0x01;                       // move it to another sequence
      uint16_t crc = 0xFFFF;
      for (uint16_t k = 6; k < (uint16_t)(nF - 2); ++k)
        crc = crc16Update(crc, forged[k]);
      forged[nF - 2] = (uint8_t)(crc >> 8);
      forged[nF - 1] = (uint8_t)(crc & 0xFF);

      Decoder d;
      Catch1 c;
      d.setSink(&c);
      d.setKey(&key[0]);
      pushFrame(d, forged, nF);
      ck("auth.forgery.refused", c.got ? 1 : 0, 0);
      ck("auth.forgery.not_a_crc_fault", d.blocksBad(), 0);
      ck("auth.forgery.named", c.why, AUTHFAIL_BAD_TAG);

      // Noise on the tag itself must read as a link fault, not an accusation.
      uint8_t noisy[64];
      for (uint16_t k = 0; k < nF; ++k) noisy[k] = frame[k];
      noisy[nF - 4] ^= 0x02;
      Decoder d2;
      Catch1 c2;
      d2.setSink(&c2);
      d2.setKey(&key[0]);
      pushFrame(d2, noisy, nF);
      ck("auth.noisy_tag.is_crc", d2.blocksBad(), 1);
      ck("auth.noisy_tag.not_auth", c2.authFails, 0);
    }

    // Replay: same counter twice inside a transfer is fine, an older counter
    // never is, and a fresh transfer at the same counter is not either.
    {
      Header h;
      h.ver = FRAME_VER; h.phy = PHY_LIGHT; h.flags = FLAG_AUTH;
      h.total = 4; h.len = 4; h.xferid = 0x1111; h.counter = 500;
      const uint8_t pl[4] = { 9, 9, 9, 9 };
      uint8_t f1[64], f2[64], fOld[64], fOther[64];
      h.seq = 0; uint16_t n1 = frameBuild(h, pl, f1, sizeof f1, &key[0]);
      h.seq = 1; uint16_t n2 = frameBuild(h, pl, f2, sizeof f2, &key[0]);
      h.seq = 0; h.counter = 499;
      uint16_t nOld = frameBuild(h, pl, fOld, sizeof fOld, &key[0]);
      h.counter = 500; h.xferid = 0x2222;
      uint16_t nOther = frameBuild(h, pl, fOther, sizeof fOther, &key[0]);

      Decoder d;
      Catch1 c;
      d.setSink(&c);
      d.setKey(&key[0]);
      pushFrame(d, f1, n1);
      ck("replay.first_accepted", d.blocksOk(), 1);
      ck("replay.state_counter", (long)d.lastCounter(), 500L);
      ck("replay.state_xferid", d.lastXferid(), 0x1111);
      d.clearReplayDirty();
      pushFrame(d, f2, n2);
      ck("replay.same_transfer_ok", d.blocksOk(), 2);
      ck("replay.no_new_write", d.replayStateDirty() ? 1 : 0, 0);
      pushFrame(d, f1, n1);
      ck("replay.repeat_ok", d.blocksOk(), 3);
      pushFrame(d, fOld, nOld);
      ck("replay.older_refused", d.blocksOk(), 3);
      ck("replay.older_named", c.why, AUTHFAIL_REPLAY);
      pushFrame(d, fOther, nOther);
      ck("replay.same_counter_new_transfer_refused", d.blocksOk(), 3);

      // Persistence: a decoder that comes back with the stored window still
      // refuses what the previous session had already used.
      Decoder d3;
      Catch1 c3;
      d3.setSink(&c3);
      d3.setKey(&key[0]);
      d3.setReplayState(500, 0x1111);
      pushFrame(d3, fOld, nOld);
      ck("replay.survives_power_cycle", d3.blocksOk(), 0);
      pushFrame(d3, f1, n1);
      ck("replay.window_still_open_for_same", d3.blocksOk(), 1);
    }

    // Policy, and the two ways a key can be missing.
    {
      Header h;
      h.ver = FRAME_VER; h.phy = PHY_LIGHT; h.flags = FLAG_LAST;
      h.seq = 0; h.total = 1; h.len = 4; h.xferid = 7; h.counter = 0;
      const uint8_t pl[4] = { 'p', 'l', 'a', 'n' };
      uint8_t plain[64];
      uint16_t nP = frameBuild(h, pl, plain, sizeof plain);

      Decoder d;
      Catch1 c;
      d.setSink(&c);
      d.setRequireAuth(true);
      pushFrame(d, plain, nP);
      ck("policy.plain_refused", c.got ? 1 : 0, 0);
      ck("policy.named", c.why, AUTHFAIL_MISSING);

      Decoder d2;
      Catch1 c2;
      d2.setSink(&c2);
      pushFrame(d2, plain, nP);
      ck("policy.plain_ok_when_open", c2.got ? 1 : 0, 1);

      h.flags = (uint8_t)(FLAG_LAST | FLAG_AUTH);
      h.counter = 3;
      uint8_t signedF[64];
      uint16_t nS = frameBuild(h, pl, signedF, sizeof signedF, &key[0]);
      Decoder d3;
      Catch1 c3;
      d3.setSink(&c3);
      pushFrame(d3, signedF, nS);      // no key set
      ck("policy.no_key_refused", c3.got ? 1 : 0, 0);
      ck("policy.no_key_named", c3.why, AUTHFAIL_NO_KEY);
      ck("policy.haveKey_false", d3.haveKey() ? 1 : 0, 0);
    }

    // Configuration must survive a front end restart, since losing the key or
    // the replay window on reset would be a security bug in housekeeping
    // clothing.
    {
      Decoder d;
      d.setKey(&key[0]);
      d.setRequireAuth(true);
      d.setReplayState(12345, 0x9999);
      d.reset();
      ck("auth.reset_keeps_key", d.haveKey() ? 1 : 0, 1);
      ck("auth.reset_keeps_policy", d.requireAuth() ? 1 : 0, 1);
      ck("auth.reset_keeps_counter", (long)d.lastCounter(), 12345L);
      ck("auth.reset_keeps_xferid", d.lastXferid(), 0x9999);
    }
  }

  // --- spatial multiplexing, at the bit layer ------------------------------
  // The analog side of this is exercised in test_channel with real patches
  // and real crosstalk. What is checked here is the contract: that the bits
  // the desktop tool puts on N patches are the bits this decoder expects to
  // get back, in the order it expects them.
  {
    const JV& SP = V["spatial"];
    ck("spatial.max_lanes", (long)SPATIAL_MAX_LANES, SP["max_lanes"].i());
    ck("spatial.broadcast_bits", (long)BROADCAST_BITS, SP["broadcast_bits"].i());
    std::vector<uint8_t> want = unhex(SP["payload"].s());

    const JV& CS = SP["cases"];
    for (size_t c = 0; c < CS.size(); ++c) {
      int lanes = (int)CS[c]["lanes"].i();
      const JV& B = CS[c]["bits"];
      std::vector<std::string> lane;
      for (size_t i = 0; i < B.size(); ++i) lane.push_back(B[i].s());

      char nm[64];
      snprintf(nm, sizeof nm, "spatial.lanes.%d.count", lanes);
      ck(nm, (long)lane.size(), lanes);
      snprintf(nm, sizeof nm, "spatial.lanes.%d.symbols", lanes);
      ck(nm, (long)lane[0].size(), CS[c]["symbols"].i());

      // Deinterleave exactly the way airgap_spatial.cpp does it: one bit per
      // symbol from the reference lane until the frame start correlator
      // fires, then every lane in order.
      Decoder d;
      Catch1 got;
      d.setSink(&got);
      uint16_t sfdShift = 0;
      bool striping = false;
      for (size_t k = 0; k < lane[0].size(); ++k) {
        if (!striping) {
          bool bit = lane[0][k] == '1';
          sfdShift = (uint16_t)((sfdShift << 1) | (bit ? 1u : 0u));
          d.pushBitTo(0, bit);
          if (sfdHit(sfdShift)) striping = true;
          continue;
        }
        for (int i = 0; i < lanes; ++i) d.pushBitTo(0, lane[i][k] == '1');
        if (d.isHunting(0)) { striping = false; sfdShift = 0; }
      }
      snprintf(nm, sizeof nm, "spatial.lanes.%d.decoded", lanes);
      ck(nm, got.got ? 1 : 0, 1);
      if (got.got) {
        snprintf(nm, sizeof nm, "spatial.lanes.%d.payload", lanes);
        cks(nm, hex(&got.pl[0], got.pl.size()), SP["payload"].s());
        snprintf(nm, sizeof nm, "spatial.lanes.%d.seq", lanes);
        ck(nm, got.h.seq, SP["seq"].i());
        snprintf(nm, sizeof nm, "spatial.lanes.%d.xferid", lanes);
        ck(nm, got.h.xferid, SP["xferid"].i());
      }
      snprintf(nm, sizeof nm, "spatial.lanes.%d.back_to_hunting", lanes);
      ck(nm, d.isHunting(0) ? 1 : 0, 1);
    }

    // The bit level entry point must refuse an alignment that does not exist
    // rather than walk off the end of the lane array.
    {
      Decoder d;
      Catch1 c2;
      d.setSink(&c2);
      d.pushBitTo(-1, true);
      d.pushBitTo(2, true);
      ck("spatial.bad_alignment.no_block", c2.got ? 1 : 0, 0);
      ck("spatial.bad_alignment.hunting", d.isHunting(7) ? 1 : 0, 1);
    }
  }

  // --- decoder behaviour ---------------------------------------------------
  {
    // A flipped payload bit must be refused, not delivered.
    Header h;
    h.ver = FRAME_VER; h.phy = PHY_LIGHT; h.flags = FLAG_LAST;
    h.seq = 3; h.total = 4; h.len = 8; h.xferid = 0x55AA;
    const uint8_t pl[8] = { 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h' };
    uint8_t frame[64];
    uint16_t nF = frameBuild(h, pl, frame, sizeof frame);
    frame[10] ^= 0x01;
    Decoder d;
    Catch1 c;
    d.setSink(&c);
    pushFrame(d, frame, nF);
    ck("decoder.rejects_corruption", c.got ? 1 : 0, 0);
    ck("decoder.counts_bad", d.blocksBad(), 1);
    ck("decoder.counts_sfd", d.sfdHits() >= 1 ? 1 : 0, 1);
  }
  {
    // Pure noise must not manufacture a block.
    Decoder d;
    Catch1 c;
    d.setSink(&c);
    uint32_t s = 12345;
    for (int i = 0; i < 60000; ++i) {
      s ^= s << 13; s ^= s >> 17; s ^= s << 5;
      d.pushHalfSymbol((int16_t)((s % 800) - 400));
    }
    ck("decoder.noise_no_blocks", d.blocksOk(), 0);
  }
  {
    // Three blocks back to back, all recovered, alignment locked after one.
    Decoder d;
    Catch1 c;
    d.setSink(&c);
    for (uint8_t k = 0; k < 3; ++k) {
      Header h;
      h.ver = FRAME_VER; h.phy = PHY_SOUND;
      h.flags = (uint8_t)(k == 2 ? FLAG_LAST : 0);
      h.seq = k; h.total = 3; h.len = 16; h.xferid = 0x0F0F;
      uint8_t pl[16];
      for (uint8_t j = 0; j < 16; ++j) pl[j] = (uint8_t)(k * 16 + j);
      uint8_t frame[64];
      uint16_t nF = frameBuild(h, pl, frame, sizeof frame);
      pushFrame(d, frame, nF);
    }
    ck("decoder.three_blocks", d.blocksOk(), 3);
    ck("decoder.locked_alignment", d.lockedAlignment() >= 0 ? 1 : 0, 1);
    ck("decoder.no_phantoms", d.blocksBad(), 0);
  }

  // --- symbol clock --------------------------------------------------------
  {
    SymbolClock clk;
    clk.reset(profile(P_LIGHT_STD)->halfQ8);
    ck("clock.half_q8", clk.halfQ8(), 8533);
    int halves = 0;
    for (int i = 0; i < 1000; ++i) {
      int16_t out = 0;
      if (clk.push(100, false, out)) ++halves;
    }
    // 1000 samples at 33.33 ms per half symbol is 30 halves
    ck("clock.rate", halves, 30);
  }
  {
    // A late transition must pull the phase, not be ignored.
    SymbolClock clk;
    clk.reset(2560);   // 10 samples per half symbol
    int16_t out = 0;
    for (int i = 0; i < 25; ++i) clk.push(0, false, out);
    uint32_t before = clk.phaseQ8();
    clk.push(0, true, out);
    ck("clock.phase_pulled", clk.phaseQ8() != before + 256 ? 1 : 0, 1);
    ck("clock.counted_transition", clk.transitions(), 1);
  }

  // --- link bands ----------------------------------------------------------
  {
    LinkReport r = assessLink(false, false, 0, 60, 0, 8533, false, 0, 0);
    ck("link.dark", r.state, LINK_DARK);
    r = assessLink(true, false, 0, 60, 0, 2048, false, 0, 0);
    ck("link.deaf", r.state, LINK_DEAF);
    r = assessLink(false, true, 300, 60, 0, 8533, false, 5000, 0);
    ck("link.searching", r.state, LINK_SEARCHING);
    r = assessLink(false, true, 300, 60, 0, 8533, false, 10, 0);
    ck("link.locked", r.state, LINK_LOCKED);
    r = assessLink(false, true, 40, 60, 0, 8533, false, 10, 0);
    ck("link.marginal_contrast", r.state, LINK_MARGINAL);
    ck("link.cause_contrast", r.cause, CAUSE_LOW_CONTRAST);
    r = assessLink(false, true, 10, 60, 0, 8533, false, 10, 0);
    ck("link.cause_weak", r.cause, CAUSE_CARRIER_WEAK);
    r = assessLink(false, true, 300, 60, 3000, 8533, false, 10, 0);
    ck("link.cause_jitter", r.cause, CAUSE_TIMING_JITTER);
    r = assessLink(false, true, 300, 60, 0, 8533, true, 10, 0);
    ck("link.cause_flicker", r.cause, CAUSE_AMBIENT_FLICKER);
    r = assessLink(false, true, 300, 60, 0, 8533, false, 10, 4);
    ck("link.cause_crc", r.cause, CAUSE_CRC_FAILURES);
    cks("link.name_locked", linkStateName(LINK_LOCKED), "LOCKED");
    cks("link.name_dark", linkStateName(LINK_DARK), "DARK");
    cks("link.name_deaf", linkStateName(LINK_DEAF), "DEAF");
    cks("link.name_searching", linkStateName(LINK_SEARCHING), "SEARCHING");
    cks("link.name_marginal", linkStateName(LINK_MARGINAL), "MARGINAL");
  }

  // --- rate arithmetic -----------------------------------------------------
  ck("rate.frame_bits.32", frameBits(32, false), 368);
  ck("rate.frame_bits.0", frameBits(0, false), 112);
  ck("rate.frame_bits.fec32", frameBits(32, true), 560);
  ck("rate.light_slower",
     payloadMillibytesPerSec(P_LIGHT_STD, 32) <
     payloadMillibytesPerSec(P_SOUND_STD, 32) ? 1 : 0, 1);

  printf("\n");
  if (!g_fail.empty()) {
    for (size_t i = 0; i < g_fail.size(); ++i)
      printf("  FAIL %s\n", g_fail[i].c_str());
    printf("test_core: FAIL %d/%d\n", g_pass, (int)(g_pass + g_fail.size()));
    return 1;
  }
  printf("test_core: PASS %d/%d\n", g_pass, g_pass);
  return 0;
}
