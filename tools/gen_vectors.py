#!/usr/bin/env python3
# AIRGAP :: gen_vectors.py :: v1.4.1
#
# Regenerates tests/vectors.json, the file all three implementations are held
# to. Run it after a protocol change, then tools/embed_vectors.py so the page
# carries the same copy, and commit both.
#
# Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See LICENSE.
import sys, json, os
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, HERE)
import airgap as A

def rnd(x): return round(x, 3)

V = {}
V["_marker"] = "AIRGAP :: vectors.json :: v1.4.1"
V["note"] = ("Shared test vectors. Read by tests/test_core.cpp and by "
             "airgap.py selftest. If the two implementations disagree on a "
             "byte, both suites fail.")
V["constants"] = dict(sfd=A.SFD_PATTERN, sfd_max_errors=A.SFD_MAX_ERRORS,
    preamble_syms=A.PREAMBLE_SYMS, header_bytes=A.HEADER_BYTES,
    max_payload=A.MAX_PAYLOAD, crc_bytes=A.CRC_BYTES, frame_ver=A.FRAME_VER,
    gap_bits=A.GAP_BITS, level_rate_hz=A.LEVEL_RATE_HZ, sound_fs=A.SOUND_FS,
    sound_n=A.SOUND_N, mark_hz=A.SOUND_MARK_HZ, space_hz=A.SOUND_SPACE_HZ,
    version=A.VERSION)

V["profiles"] = []
for name in ["LIGHT-SLOW","LIGHT-STD","LIGHT-FAST","SOUND-SLOW","SOUND-STD","SOUND-FAST"]:
    p = A.PROFILES[name]
    V["profiles"].append(dict(name=name, phy=p["phy"], half_us=p["half_us"],
        half_q8=int(round(p["half_us"]*A.LEVEL_RATE_HZ*256/1e6)),
        raw_bps=rnd(A.raw_bps(name)),
        payload_bps_32=rnd(A.payload_bytes_per_sec(name)*8),
        bytes_per_sec_32=rnd(A.payload_bytes_per_sec(name)),
        units=p["units"]))

crcs = [("empty", b""), ("check123456789", b"123456789"), ("zero", b"\x00"),
        ("ff", b"\xff"), ("airgap", b"AIRGAP"), ("aa55", b"\xaa\x55"),
        ("hdr_example", A.header_pack(1,0,1,3,9,4,0x4B7A)+b"\xde\xad\xbe\xef"),
        ("all32", bytes(range(32)))]
V["crc"] = [dict(note=n, hex=d.hex(), crc=A.crc16(d)) for n,d in crcs]

V["manchester"] = [dict(byte=b, encoded=A.manchester_encode_byte(b).hex())
                   for b in [0x00,0xFF,0xAA,0x55,0x4B,0x7A,0x01,0x80,0x3C]]

hdrs = [dict(note="first", ver=1, phy=0, flags=0, seq=0, total=8, len=32, xferid=0x0000),
        dict(note="last_light", ver=1, phy=0, flags=1, seq=7, total=8, len=5, xferid=0xBEEF),
        dict(note="fec_sound", ver=1, phy=1, flags=2, seq=200, total=0, len=32, xferid=0x1234),
        dict(note="both_flags", ver=1, phy=1, flags=3, seq=255, total=255, len=0, xferid=0xFFFF)]
for h in hdrs:
    h["hex"] = A.header_pack(h["ver"],h["phy"],h["flags"],h["seq"],h["total"],h["len"],h["xferid"]).hex()
V["headers"] = hdrs

fecs = [("one", b"\x00"), ("ff", b"\xff"), ("a", b"A"), ("word", b"AIRGAP"),
        ("full", bytes(range(32)))]
V["fec"] = [dict(note=n, payload=p.hex(), encoded=A.fec_encode(p).hex()) for n,p in fecs]

frames = [dict(note="light_first", seq=0, total=3, payload=bytes(range(32)).hex(),
               xferid=0x1234, phy=0, last=0, fec=0),
          dict(note="light_last", seq=2, total=3, payload=b"tail".hex(),
               xferid=0x1234, phy=0, last=1, fec=0),
          dict(note="sound_fec", seq=1, total=2, payload=b"AIRGAP".hex(),
               xferid=0xC0DE, phy=1, last=0, fec=1),
          dict(note="empty_payload", seq=9, total=0, payload="",
               xferid=0x0001, phy=1, last=1, fec=0)]
for f in frames:
    f["frame"] = A.frame_build(f["seq"], f["total"], bytes.fromhex(f["payload"]),
                               f["xferid"], f["phy"], last=bool(f["last"]),
                               fec=bool(f["fec"])).hex()
V["frames"] = frames

# --- authentication -------------------------------------------------------
KEY = bytes(range(32))                       # 000102...1f, printed in the tests
V["auth"] = {
    "key": KEY.hex(),
    "key_bytes": A.AUTH_KEY_BYTES,
    "counter_bytes": A.AUTH_COUNTER_BYTES,
    "tag_bytes": A.AUTH_TAG_BYTES,
    "flag_auth": A.FLAG_AUTH,
    "fingerprint": A.key_fingerprint(KEY),
    "sha256": [dict(note=n, data=d.hex(),
                    digest=__import__("hashlib").sha256(d).hexdigest())
               for n, d in [("empty", b""), ("abc", b"abc"),
                            ("nist_two_block",
                             b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
                            ("block_exact", b"a" * 64),
                            ("block_plus", b"a" * 65)]],
    "hmac": [dict(note=n, key=k.hex(), data=d.hex(),
                  tag=A.hmac_sha256(k, d).hex())
             for n, k, d in [("zeros", bytes(32), b""),
                             ("rfc4231_1", b"\x0b" * 32, b"Hi There"),
                             ("rfc4231_2", b"Jefe" + bytes(28),
                              b"what do ya want for nothing?"),
                             ("rfc4231_3", b"\xaa" * 32, b"\xdd" * 50),
                             ("airgap_key", KEY, bytes(range(48)))]],
}

auth_frames = [dict(note="auth_light", seq=0, total=2, payload=bytes(range(32)).hex(),
                    xferid=0x1234, phy=0, last=0, fec=0, counter=1),
               dict(note="auth_last", seq=1, total=2, payload=b"tail".hex(),
                    xferid=0x1234, phy=0, last=1, fec=0, counter=0x5EEDBEEF),
               dict(note="auth_fec_sound", seq=3, total=4, payload=b"AIRGAP".hex(),
                    xferid=0xC0DE, phy=1, last=0, fec=1, counter=7),
               dict(note="auth_empty", seq=9, total=0, payload="",
                    xferid=0x0001, phy=1, last=1, fec=0, counter=0xFFFFFFFF)]
for f in auth_frames:
    f["frame"] = A.frame_build(f["seq"], f["total"], bytes.fromhex(f["payload"]),
                               f["xferid"], f["phy"], last=bool(f["last"]),
                               fec=bool(f["fec"]), key=KEY,
                               counter=f["counter"]).hex()
V["auth_frames"] = auth_frames

# --- spatial multiplexing -------------------------------------------------
SPFRAME = A.frame_build(4, 6, b"striped!", 0x5A5A, A.PHY_LIGHT, last=False)
V["spatial"] = {
    "max_lanes": A.MAX_LANES,
    "broadcast_bits": A.BROADCAST_BITS,
    "frame": SPFRAME.hex(),
    "payload": b"striped!".hex(),
    "seq": 4,
    "total": 6,
    "xferid": 0x5A5A,
    "cases": [dict(lanes=n,
                   symbols=A.frame_symbols(8, False, False, n),
                   bits=["".join(str(b) for b in lane)
                         for lane in A.stripe_bits(SPFRAME, n)])
              for n in (1, 2, 3, 4)],
}

os.makedirs(os.path.join(HERE, 'tests'), exist_ok=True)
txt = json.dumps(V, indent=2)
# put the marker on the second line
open(os.path.join(HERE, 'tests', 'vectors.json'), 'w').write(txt + "\n")
print(txt[:400])
