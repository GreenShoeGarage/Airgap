#!/usr/bin/env python3
# AIRGAP :: airgap.py :: v1.4.1
"""AIRGAP desktop transmitter, calibrator and monitor.

Deliver data into a microcontroller that has no network, no radio and no free
USB port, by flashing this computer's screen at a light sensor or chirping
this computer's speaker at a microphone.

This is a provisioning channel, not a transport. The light channel moves
roughly one to two bytes per second. The sound channel moves tens of bytes
per second. Every screen in this tool is built around that reality.

Copyright (C) 2026 M. B. Parks. Licensed GPL-3.0. See README.md.
"""

import argparse
import hashlib
import hmac
import json
import math
import os
import random
import re
import struct
import sys
import time

VERSION = "1.4.1"

# ---------------------------------------------------------------------------
# Guarded imports. Every optional dependency names its own exact install line,
# and none of them are imported at module scope, because selftest has to run
# on a bare standard library Python.
# ---------------------------------------------------------------------------

_HINTS = {
    "numpy": "pip3 install numpy",
    "sounddevice": "pip3 install sounddevice",
    "serial": "pip3 install pyserial",
    "tkinter": "apt install python3-tk   (or install a Python built with Tk)",
    "pygame": "pip3 install pygame",
}


def need(name):
    """Import an optional module or exit with the exact command to install it."""
    try:
        if name == "serial":
            import serial  # noqa: F401
            return serial
        if name == "numpy":
            import numpy
            return numpy
        if name == "sounddevice":
            import sounddevice
            return sounddevice
        if name == "tkinter":
            import tkinter
            return tkinter
        if name == "pygame":
            import pygame
            return pygame
    except Exception as exc:
        sys.stderr.write(
            "AIRGAP needs the %s module for this command and could not import it.\n"
            "  reason:  %s\n"
            "  install: %s\n" % (name, exc, _HINTS.get(name, "pip3 install " + name))
        )
        raise SystemExit(2)
    raise SystemExit("unknown module " + name)


DEBUG = False


def dbg(*args):
    """Debug logging behind a runtime toggle, never a compile flag."""
    if DEBUG:
        sys.stderr.write("[dbg] " + " ".join(str(a) for a in args) + "\n")


# ---------------------------------------------------------------------------
# Protocol constants. These mirror airgap_core.h exactly and are checked
# against tests/vectors.json by selftest.
# ---------------------------------------------------------------------------

SFD_PATTERN = 0x4B7A
SFD_MAX_ERRORS = 1
PREAMBLE_SYMS = 32
HEADER_BYTES = 6
MAX_PAYLOAD = 32
CRC_BYTES = 2
FRAME_VER = 1
GAP_BITS = 16
LEVEL_RATE_HZ = 1000

FLAG_LAST = 0x01
FLAG_FEC = 0x02
# AUTH does not fit in the two flag bits of header byte zero, so it rides in
# bit 7 of the len byte, which was free because a length only runs 0 to 32.
# A v1.0.0 receiver sees a len over the ceiling and rejects the frame, which
# is the failure mode you want: it cannot be talked into treating an
# authenticated frame as an unauthenticated one.
FLAG_AUTH = 0x04

AUTH_KEY_BYTES = 32
AUTH_COUNTER_BYTES = 4
AUTH_TAG_BYTES = 8            # 64 bits, see README for why that is enough here
AUTH_TRAILER_BYTES = AUTH_COUNTER_BYTES + AUTH_TAG_BYTES


def hmac_sha256(key, data):
    return hmac.new(key, data, hashlib.sha256).digest()


def key_fingerprint(key):
    """Four bytes of SHA-256 over the key. Both ends can say this out loud to
    confirm they hold the same key without either of them saying the key."""
    return struct.unpack(">I", hashlib.sha256(key).digest()[:4])[0]


def key_load(spec):
    """Accepts 64 hex characters directly, or @path to read them from a file."""
    if spec.startswith("@"):
        with open(spec[1:], "r") as fh:
            spec = fh.read()
    spec = "".join(spec.split()).lower()
    if spec.startswith("0x"):
        spec = spec[2:]
    if len(spec) != AUTH_KEY_BYTES * 2:
        raise SystemExit("key must be %d hex characters, got %d" %
                         (AUTH_KEY_BYTES * 2, len(spec)))
    try:
        return bytes.fromhex(spec)
    except ValueError:
        raise SystemExit("key is not hex")

PHY_LIGHT = 0
PHY_SOUND = 1

SOUND_FS = 16000
SOUND_N = 64
SOUND_MARK_HZ = 3500       # k = 14
SOUND_SPACE_HZ = 4500      # k = 18

PROFILES = {
    "LIGHT-SLOW": {"phy": "light", "half_us": 66667, "units": "4 frames at 60 Hz",
                   "sensor": "LDR acceptable"},
    "LIGHT-STD":  {"phy": "light", "half_us": 33333, "units": "2 frames at 60 Hz",
                   "sensor": "phototransistor"},
    "LIGHT-FAST": {"phy": "light", "half_us": 16667, "units": "1 frame at 60 Hz",
                   "sensor": "phototransistor, stable vsync"},
    "SOUND-SLOW": {"phy": "sound", "half_us": 16000, "units": "4 blocks of 4 ms",
                   "sensor": "reverberant room, laptop speaker"},
    "SOUND-STD":  {"phy": "sound", "half_us": 8000, "units": "2 blocks of 4 ms",
                   "sensor": "default"},
    "SOUND-FAST": {"phy": "sound", "half_us": 4000, "units": "1 block of 4 ms",
                   "sensor": "quiet room, mic close to speaker"},
}

DEFAULT_PROFILE = {"light": "LIGHT-STD", "sound": "SOUND-STD"}


def frame_bits(payload_len, fec=False, auth=False):
    body = fec_encoded_bytes(payload_len) if fec else payload_len
    trailer = AUTH_TRAILER_BYTES if auth else 0
    return PREAMBLE_SYMS + 16 + 8 * HEADER_BYTES + 8 * body + 8 * trailer + 16


def raw_bps(name):
    return 1000000.0 / (2.0 * PROFILES[name]["half_us"])


def payload_bytes_per_sec(name, payload_len=MAX_PAYLOAD, fec=False, repeat=1,
                          auth=False, lanes=1):
    """Computed from the real profile numbers, never a table lookup."""
    if payload_len <= 0:
        return 0.0
    syms = frame_symbols(payload_len, fec, auth, lanes) + GAP_BITS
    seconds = syms * 2.0 * PROFILES[name]["half_us"] / 1e6 * repeat
    return payload_len / seconds


# ---------------------------------------------------------------------------
# CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final xor.
# ---------------------------------------------------------------------------

def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


# ---------------------------------------------------------------------------
# Manchester, IEEE 802.3: a 1 is low then high, a 0 is high then low.
# ---------------------------------------------------------------------------

def manchester_encode_byte(b):
    v = 0
    for i in range(7, -1, -1):
        bit = (b >> i) & 1
        v = (v << 2) | (0x1 if bit else 0x2)
    return bytes([(v >> 8) & 0xFF, v & 0xFF])


# ---------------------------------------------------------------------------
# Spatial multiplexing: several screen patches flashing at once, one frame
# striped across them. Nothing about the frame changes, only where the bits
# are put, so authentication, FEC and the CRC are all untouched by this.
# ---------------------------------------------------------------------------

MAX_LANES = 4
BROADCAST_BITS = PREAMBLE_SYMS + 16      # preamble and SFD go to every lane


def frame_bitlist(frame):
    """Frame bytes to a flat list of bits, MSB first."""
    out = []
    for b in frame:
        for i in range(7, -1, -1):
            out.append((b >> i) & 1)
    return out


def stripe_bits(frame, lanes):
    """One frame in, a list of per lane bit lists out.

    The preamble and the frame start delimiter are broadcast identically on
    every lane, so every sensor gets a clean acquisition signal and the
    receiver can compare what each of them is seeing against known content.
    Everything after that is striped round robin. That costs 48 symbols per
    frame, which is why the speedup approaches the lane count without ever
    quite reaching it.
    """
    if lanes < 1 or lanes > MAX_LANES:
        raise ValueError("lanes must be 1 to %d" % MAX_LANES)
    bits = frame_bitlist(frame)
    head, body = bits[:BROADCAST_BITS], bits[BROADCAST_BITS:]
    pad = (-len(body)) % lanes
    body = body + [0] * pad
    out = []
    for j in range(lanes):
        out.append(list(head) + body[j::lanes])
    return out


def stripe_halfsymbols(frame, lanes):
    """Per lane half symbol streams, ready to drive that many screen patches."""
    per_lane = []
    for bits in stripe_bits(frame, lanes):
        halves = []
        for b in bits:
            halves.extend((0, 1) if b else (1, 0))
        per_lane.append(halves)
    return per_lane


def frame_symbols(payload_len, fec=False, auth=False, lanes=1):
    """Symbols on the wire for one frame, which is what the time depends on."""
    total = frame_bits(payload_len, fec, auth)
    body = total - BROADCAST_BITS
    per_lane = (body + lanes - 1) // lanes
    return BROADCAST_BITS + per_lane


def manchester_halfsymbols(data):
    """Bytes in, list of 0/1 half symbols out, MSB first."""
    out = []
    for b in data:
        for i in range(7, -1, -1):
            if (b >> i) & 1:
                out.append(0)
                out.append(1)
            else:
                out.append(1)
                out.append(0)
    return out


def manchester_decode_pair(first, second):
    if first == second:
        return None
    return 1 if (first == 0 and second == 1) else 0


# ---------------------------------------------------------------------------
# Header
# ---------------------------------------------------------------------------

def header_pack(ver, phy, flags, seq, total, length, xferid):
    if ver > 0x0F or phy > 0x03 or flags > 0x07 or length > MAX_PAYLOAD:
        raise ValueError("header field out of range")
    len_byte = (length & 0x7F) | (0x80 if (flags & FLAG_AUTH) else 0x00)
    return bytes([(ver << 4) | (phy << 2) | (flags & 0x03), seq & 0xFF,
                  total & 0xFF, len_byte, (xferid >> 8) & 0xFF, xferid & 0xFF])


def header_unpack(raw):
    if len(raw) < HEADER_BYTES:
        raise ValueError("short header")
    return {
        "ver": raw[0] >> 4,
        "phy": (raw[0] >> 2) & 0x03,
        "flags": (raw[0] & 0x03) | (FLAG_AUTH if (raw[3] & 0x80) else 0),
        "seq": raw[1],
        "total": raw[2],
        "len": raw[3] & 0x7F,
        "xferid": (raw[4] << 8) | raw[5],
        "counter": 0,
    }


# ---------------------------------------------------------------------------
# Hamming(7,4) with transposition interleaving. Layout MSB first:
#   d3 d2 d1 d0 p2 p1 p0
# ---------------------------------------------------------------------------

_SYNDROME = [None, 0, 1, 5, 2, 3, 6, 4]


def hamming_encode_nibble(n):
    d0, d1 = n & 1, (n >> 1) & 1
    d2, d3 = (n >> 2) & 1, (n >> 3) & 1
    p0 = d0 ^ d1 ^ d2
    p1 = d1 ^ d2 ^ d3
    p2 = d0 ^ d1 ^ d3
    return (d3 << 6) | (d2 << 5) | (d1 << 4) | (d0 << 3) | (p2 << 2) | (p1 << 1) | p0


def hamming_decode_codeword(cw):
    p0, p1, p2 = cw & 1, (cw >> 1) & 1, (cw >> 2) & 1
    d0, d1 = (cw >> 3) & 1, (cw >> 4) & 1
    d2, d3 = (cw >> 5) & 1, (cw >> 6) & 1
    s0 = p0 ^ d0 ^ d1 ^ d2
    s1 = p1 ^ d1 ^ d2 ^ d3
    s2 = p2 ^ d0 ^ d1 ^ d3
    syn = (s2 << 2) | (s1 << 1) | s0
    corrected = 0
    if syn:
        pos = _SYNDROME[syn]
        if pos is not None:
            cw ^= 1 << pos
            corrected = 1
    return (cw >> 3) & 0x0F, corrected


def fec_encoded_bytes(payload_len):
    return (payload_len * 14 + 7) // 8


def fec_encode(payload):
    rows = len(payload) * 2
    nbytes = fec_encoded_bytes(len(payload))
    out = bytearray(nbytes)
    cws = []
    for b in payload:
        cws.append(hamming_encode_nibble(b >> 4))
        cws.append(hamming_encode_nibble(b & 0x0F))
    idx = 0
    for col in range(7):
        for r in range(rows):
            if (cws[r] >> (6 - col)) & 1:
                out[idx >> 3] |= 0x80 >> (idx & 7)
            idx += 1
    return bytes(out)


def fec_decode(raw, payload_len):
    rows = payload_len * 2
    if len(raw) != fec_encoded_bytes(payload_len):
        raise ValueError("fec length mismatch")
    cws = [0] * rows
    idx = 0
    for col in range(7):
        for r in range(rows):
            bit = (raw[idx >> 3] >> (7 - (idx & 7))) & 1
            cws[r] |= bit << (6 - col)
            idx += 1
    out = bytearray(payload_len)
    fixed = 0
    for r in range(rows):
        nib, c = hamming_decode_codeword(cws[r])
        fixed += c
        if r & 1:
            out[r >> 1] |= nib
        else:
            out[r >> 1] = nib << 4
    return bytes(out), fixed


# ---------------------------------------------------------------------------
# Frame construction. Preamble, SFD, header, payload, CRC.
# The CRC covers the header plus the ORIGINAL payload, never the FEC form.
# ---------------------------------------------------------------------------

def frame_build(seq, total, payload, xferid, phy, last=False, fec=False,
                key=None, counter=0):
    flags = ((FLAG_LAST if last else 0) | (FLAG_FEC if fec else 0) |
             (FLAG_AUTH if key else 0))
    hdr = header_pack(FRAME_VER, phy, flags, seq, total, len(payload), xferid)
    body = fec_encode(payload) if fec else payload
    trailer = b""
    if key:
        ctr = struct.pack(">I", counter & 0xFFFFFFFF)
        # The tag covers the packed header, the counter and the ORIGINAL
        # payload. Never the FEC encoded form, because the tag is a statement
        # about the data rather than about its wrapping.
        tag = hmac_sha256(key, hdr + ctr + payload)[:AUTH_TAG_BYTES]
        trailer = ctr + tag
    # The CRC covers the trailer too, so that noise landing on a tag reads as
    # a link failure and not as an accusation.
    crc = crc16(hdr + payload + trailer)
    return (b"\xAA\xAA\xAA\xAA" + struct.pack(">H", SFD_PATTERN) + hdr +
            body + trailer + struct.pack(">H", crc))


def popcount16(v):
    return bin(v & 0xFFFF).count("1")


def sfd_hit(shift):
    return popcount16(shift ^ SFD_PATTERN) <= SFD_MAX_ERRORS


# ---------------------------------------------------------------------------
# SoftDecoder: the Python mirror of airgap::Decoder, used by selftest so the
# frame builder is proven to round trip without any hardware present.
# ---------------------------------------------------------------------------

class SoftDecoder(object):
    def __init__(self):
        self.reset()

    def reset(self):
        self.shift = 0
        self.state = 0
        self.buf = bytearray()
        self.bit_acc = 0
        self.bit_n = 0
        self.need = 0
        self.hdr = None
        self.blocks = []
        self.bad = 0
        self.auth_bad = 0
        self.key = None
        self.require_auth = False

    def push_bit(self, bit):
        if self.state == 0:
            self.shift = ((self.shift << 1) | bit) & 0xFFFF
            if sfd_hit(self.shift):
                self.state = 1
                self.buf = bytearray()
                self.bit_acc = 0
                self.bit_n = 0
                self.need = HEADER_BYTES
            return
        self.bit_acc = ((self.bit_acc << 1) | bit) & 0xFF
        self.bit_n += 1
        if self.bit_n < 8:
            return
        self.bit_n = 0
        self.buf.append(self.bit_acc)
        self.bit_acc = 0
        if len(self.buf) < self.need:
            return
        if self.state == 1:
            h = header_unpack(self.buf)
            if h["ver"] != FRAME_VER or h["len"] > MAX_PAYLOAD:
                self._abort()
                return
            self.hdr = h
            body = fec_encoded_bytes(h["len"]) if (h["flags"] & FLAG_FEC) else h["len"]
            trailer = AUTH_TRAILER_BYTES if (h["flags"] & FLAG_AUTH) else 0
            self.need = HEADER_BYTES + body + trailer + CRC_BYTES
            self.state = 2
            return
        h = self.hdr
        body = fec_encoded_bytes(h["len"]) if (h["flags"] & FLAG_FEC) else h["len"]
        trailer = AUTH_TRAILER_BYTES if (h["flags"] & FLAG_AUTH) else 0
        raw = bytes(self.buf[HEADER_BYTES:HEADER_BYTES + body])
        try:
            payload = fec_decode(raw, h["len"])[0] if (h["flags"] & FLAG_FEC) else raw
        except ValueError:
            payload = b""
        tr = bytes(self.buf[HEADER_BYTES + body:HEADER_BYTES + body + trailer])
        got = struct.unpack(">H", bytes(self.buf[HEADER_BYTES + body + trailer:
                                                 HEADER_BYTES + body + trailer + 2]))[0]
        if crc16(bytes(self.buf[:HEADER_BYTES]) + payload + tr) != got:
            self.bad += 1
            self._abort()
            return
        if trailer:
            h["counter"] = struct.unpack(">I", tr[:AUTH_COUNTER_BYTES])[0]
            if self.key is not None:
                want = hmac_sha256(self.key,
                                   bytes(self.buf[:HEADER_BYTES]) +
                                   tr[:AUTH_COUNTER_BYTES] +
                                   payload)[:AUTH_TAG_BYTES]
                if not hmac.compare_digest(want, tr[AUTH_COUNTER_BYTES:]):
                    self.auth_bad += 1
                    self._abort()
                    return
        elif self.require_auth:
            self.auth_bad += 1
            self._abort()
            return
        self.blocks.append((h, payload))
        self._abort()

    def _abort(self):
        self.shift = 0
        self.state = 0
        self.buf = bytearray()
        self.bit_acc = 0
        self.bit_n = 0

    def is_hunting(self):
        return self.state == 0

    def push_halfsymbols(self, halves):
        """Two Manchester alignments in parallel, exactly like the sketch."""
        lanes = [SoftDecoder.__new__(SoftDecoder), SoftDecoder.__new__(SoftDecoder)]
        for ln in lanes:
            ln.reset()
            ln.key = self.key
            ln.require_auth = self.require_auth
        for n in range(1, len(halves)):
            bit = 1 if halves[n - 1] < halves[n] else 0
            lanes[n & 1].push_bit(bit)
        for ln in lanes:
            self.blocks.extend(ln.blocks)
            self.bad += ln.bad
            self.auth_bad += ln.auth_bad
        return self.blocks


class SpatialSoftRx(object):
    """The receiver side of striping, in Python, mirroring airgap_spatial.cpp
    step for step so the self test is checking the same state machine the
    board runs rather than a convenient approximation of it."""

    def __init__(self, lanes=1, key=None, require_auth=False, ref=0):
        self.lanes = lanes
        self.ref = ref
        self.dec = []
        for _ in range(2):
            d = SoftDecoder()
            d.key = key
            d.require_auth = require_auth
            self.dec.append(d)
        self.sfd = [0, 0]
        self.striping = [False, False]
        self.prev = None
        self.index = 0

    def _emit(self, align, cur):
        d = self.dec[align]
        if not self.striping[align]:
            bit = 1 if self.prev[self.ref] < cur[self.ref] else 0
            self.sfd[align] = ((self.sfd[align] << 1) | bit) & 0xFFFF
            d.push_bit(bit)
            if sfd_hit(self.sfd[align]):
                self.striping[align] = True
            return
        for i in range(self.lanes):
            d.push_bit(1 if self.prev[i] < cur[i] else 0)
        if d.is_hunting():
            self.striping[align] = False
            self.sfd[align] = 0

    def push_lane_halves(self, per_lane):
        n = len(per_lane[0])
        for j in range(n):
            cur = [per_lane[i][j] for i in range(self.lanes)]
            if self.prev is not None:
                self._emit(self.index & 1, cur)
            self.prev = cur
            self.index += 1
        return self.blocks()

    def blocks(self):
        out = []
        for d in self.dec:
            out.extend(d.blocks)
        return out

    def auth_bad(self):
        return sum(d.auth_bad for d in self.dec)

    def bad(self):
        return sum(d.bad for d in self.dec)


# ---------------------------------------------------------------------------
# Shared test vectors and the self test. Both this file and the C++ suite read
# tests/vectors.json. If the two implementations ever disagree on a byte, both
# suites fail. Nothing here imports anything outside the standard library.
# ---------------------------------------------------------------------------

def vectors_path(explicit=None):
    if explicit:
        return explicit
    here = os.path.dirname(os.path.abspath(__file__))
    for cand in (os.path.join(here, "tests", "vectors.json"),
                 os.path.join(os.getcwd(), "tests", "vectors.json"),
                 os.path.join(here, "vectors.json")):
        if os.path.exists(cand):
            return cand
    return os.path.join(here, "tests", "vectors.json")


class Assertions(object):
    def __init__(self):
        self.passed = 0
        self.failures = []

    def check(self, name, got, want):
        if got == want:
            self.passed += 1
        else:
            self.failures.append("%s: got %r want %r" % (name, got, want))

    def true(self, name, cond):
        self.check(name, bool(cond), True)

    def total(self):
        return self.passed + len(self.failures)


def selftest(vectors_file=None, verbose=False):
    a = Assertions()
    path = vectors_path(vectors_file)
    try:
        with open(path, "r") as fh:
            V = json.load(fh)
    except Exception as exc:
        sys.stderr.write("cannot read test vectors at %s: %s\n" % (path, exc))
        return 2

    # --- constants -----------------------------------------------------------
    c = V["constants"]
    a.check("const.sfd", SFD_PATTERN, c["sfd"])
    a.check("const.preamble_syms", PREAMBLE_SYMS, c["preamble_syms"])
    a.check("const.header_bytes", HEADER_BYTES, c["header_bytes"])
    a.check("const.max_payload", MAX_PAYLOAD, c["max_payload"])
    a.check("const.frame_ver", FRAME_VER, c["frame_ver"])
    a.check("const.gap_bits", GAP_BITS, c["gap_bits"])
    a.check("const.level_rate", LEVEL_RATE_HZ, c["level_rate_hz"])
    a.check("const.sound_fs", SOUND_FS, c["sound_fs"])
    a.check("const.sound_n", SOUND_N, c["sound_n"])
    a.check("const.mark_hz", SOUND_MARK_HZ, c["mark_hz"])
    a.check("const.space_hz", SOUND_SPACE_HZ, c["space_hz"])
    a.check("const.version", VERSION, c["version"])
    # The tones must sit exactly on Goertzel bin centres or they leak.
    a.check("bin.mark", SOUND_MARK_HZ * SOUND_N % SOUND_FS, 0)
    a.check("bin.space", SOUND_SPACE_HZ * SOUND_N % SOUND_FS, 0)
    a.check("bin.k_mark", SOUND_MARK_HZ * SOUND_N // SOUND_FS, 14)
    a.check("bin.k_space", SOUND_SPACE_HZ * SOUND_N // SOUND_FS, 18)

    # --- profiles ------------------------------------------------------------
    for p in V["profiles"]:
        name = p["name"]
        a.true("profile.known." + name, name in PROFILES)
        a.check("profile.half_us." + name, PROFILES[name]["half_us"], p["half_us"])
        a.check("profile.phy." + name, PROFILES[name]["phy"], p["phy"])
        a.check("profile.half_q8." + name,
                int(round(PROFILES[name]["half_us"] * LEVEL_RATE_HZ * 256 / 1000000.0)),
                p["half_q8"])
        a.check("profile.raw_bps." + name, round(raw_bps(name), 3), p["raw_bps"])
        a.check("profile.payload_bps." + name,
                round(payload_bytes_per_sec(name) * 8, 3), p["payload_bps_32"])
    a.check("profile.count", len(PROFILES), len(V["profiles"]))

    # --- CRC -----------------------------------------------------------------
    for t in V["crc"]:
        a.check("crc." + t["note"], crc16(bytes.fromhex(t["hex"])), t["crc"])

    # --- Manchester ----------------------------------------------------------
    for t in V["manchester"]:
        a.check("manch.enc.%02X" % t["byte"],
                manchester_encode_byte(t["byte"]).hex(), t["encoded"])
        halves = manchester_halfsymbols(bytes([t["byte"]]))
        a.check("manch.halves.%02X" % t["byte"], len(halves), 16)
        bits = []
        for i in range(0, 16, 2):
            bits.append(manchester_decode_pair(halves[i], halves[i + 1]))
        a.check("manch.round.%02X" % t["byte"],
                int("".join(str(b) for b in bits), 2), t["byte"])
    a.check("manch.violation", manchester_decode_pair(1, 1), None)
    a.check("manch.violation0", manchester_decode_pair(0, 0), None)

    # --- headers -------------------------------------------------------------
    for t in V["headers"]:
        packed = header_pack(t["ver"], t["phy"], t["flags"], t["seq"],
                             t["total"], t["len"], t["xferid"])
        a.check("hdr.pack." + t["note"], packed.hex(), t["hex"])
        u = header_unpack(packed)
        for k in ("ver", "phy", "flags", "seq", "total", "len", "xferid"):
            a.check("hdr.unpack.%s.%s" % (t["note"], k), u[k], t[k])

    # --- FEC -----------------------------------------------------------------
    for t in V["fec"]:
        enc = fec_encode(bytes.fromhex(t["payload"]))
        a.check("fec.enc." + t["note"], enc.hex(), t["encoded"])
        dec, fixed = fec_decode(enc, len(bytes.fromhex(t["payload"])))
        a.check("fec.round." + t["note"], dec.hex(), t["payload"])
        a.check("fec.clean." + t["note"], fixed, 0)
    a.check("fec.size.1", fec_encoded_bytes(1), 2)
    a.check("fec.size.4", fec_encoded_bytes(4), 7)
    a.check("fec.size.32", fec_encoded_bytes(32), 56)

    # Exhaustive single bit correction: 16 nibbles times 7 positions.
    for nib in range(16):
        cw = hamming_encode_nibble(nib)
        for pos in range(7):
            got, fixed = hamming_decode_codeword(cw ^ (1 << pos))
            a.check("hamming.%X.%d" % (nib, pos), (got, fixed), (nib, 1))

    # --- SFD correlator ------------------------------------------------------
    a.true("sfd.exact", sfd_hit(SFD_PATTERN))
    for bit in range(16):
        a.true("sfd.one_error.%d" % bit, sfd_hit(SFD_PATTERN ^ (1 << bit)))
    a.true("sfd.two_errors", not sfd_hit(SFD_PATTERN ^ 0x0003))
    a.true("sfd.zero", not sfd_hit(0x0000))

    # --- whole frames --------------------------------------------------------
    for t in V["frames"]:
        f = frame_build(t["seq"], t["total"], bytes.fromhex(t["payload"]),
                        t["xferid"], t["phy"], last=bool(t["last"]),
                        fec=bool(t["fec"]))
        a.check("frame." + t["note"], f.hex(), t["frame"])
        a.check("frame.bits." + t["note"],
                frame_bits(len(bytes.fromhex(t["payload"])), bool(t["fec"])),
                len(f) * 8)

    # --- authentication -------------------------------------------------------
    au = V["auth"]
    KEY = bytes.fromhex(au["key"])
    a.check("auth.key_bytes", AUTH_KEY_BYTES, au["key_bytes"])
    a.check("auth.counter_bytes", AUTH_COUNTER_BYTES, au["counter_bytes"])
    a.check("auth.tag_bytes", AUTH_TAG_BYTES, au["tag_bytes"])
    a.check("auth.flag", FLAG_AUTH, au["flag_auth"])
    a.check("auth.fingerprint", key_fingerprint(KEY), au["fingerprint"])
    for v in au["sha256"]:
        a.check("sha256." + v["note"],
                hashlib.sha256(bytes.fromhex(v["data"])).hexdigest(), v["digest"])
    for v in au["hmac"]:
        a.check("hmac." + v["note"],
                hmac_sha256(bytes.fromhex(v["key"]),
                            bytes.fromhex(v["data"])).hex(), v["tag"])

    for t in V["auth_frames"]:
        payload = bytes.fromhex(t["payload"])
        f = frame_build(t["seq"], t["total"], payload, t["xferid"], t["phy"],
                        last=bool(t["last"]), fec=bool(t["fec"]),
                        key=KEY, counter=t["counter"])
        a.check("authframe." + t["note"], f.hex(), t["frame"])
        a.check("authframe.bits." + t["note"],
                frame_bits(len(payload), bool(t["fec"]), True), len(f) * 8)
        h = header_unpack(f[6:12])
        a.true("authframe.flag." + t["note"], bool(h["flags"] & FLAG_AUTH))
        a.check("authframe.len." + t["note"], h["len"], len(payload))

    # The AUTH flag rides in the len byte, so an unauthenticated frame must
    # come out byte identical to what v1.0.0 produced. The frames section
    # above already proves that against stored vectors; this proves the flag
    # is the only difference.
    plain = frame_build(1, 2, b"AIRGAP", 0x1234, PHY_LIGHT, last=False)
    signed = frame_build(1, 2, b"AIRGAP", 0x1234, PHY_LIGHT, last=False,
                         key=KEY, counter=5)
    a.check("auth.plain_unchanged_len", len(signed) - len(plain),
            AUTH_TRAILER_BYTES)
    a.check("auth.header_len_byte_plain", plain[9], 6)
    a.check("auth.header_len_byte_signed", signed[9], 0x86)

    # A v1.0.0 receiver rejects an authenticated frame rather than
    # misreading it, because the len byte reads as 134.
    a.true("auth.old_receiver_rejects", (signed[9] & 0x7F) != signed[9] and
           signed[9] > MAX_PAYLOAD)

    # Round trip with the key, then the three ways it must fail.
    payload = bytes(range(24))
    f = frame_build(3, 4, payload, 0xABCD, PHY_LIGHT, last=False,
                    key=KEY, counter=99)
    halves = [0] * 8 + manchester_halfsymbols(f) + [0] * 8
    d = SoftDecoder()
    d.key = KEY
    d.require_auth = True
    d.push_halfsymbols(halves)
    a.check("auth.round.count", len(d.blocks), 1)
    if d.blocks:
        a.check("auth.round.payload", d.blocks[0][1], payload)
        a.check("auth.round.counter", d.blocks[0][0]["counter"], 99)

    # Wrong key: the tag fails, and it fails as an authentication problem
    # rather than as a CRC problem, because the CRC covers the trailer.
    d = SoftDecoder()
    d.key = bytes([b ^ 0xFF for b in KEY])
    d.require_auth = True
    d.push_halfsymbols(halves)
    a.check("auth.wrong_key.blocks", len(d.blocks), 0)
    a.check("auth.wrong_key.crc_clean", d.bad, 0)
    a.true("auth.wrong_key.counted", d.auth_bad >= 1)

    # A flipped payload bit under a valid tag: the CRC catches it first, which
    # is the right order. A link fault must never be reported as a forgery.
    bad = bytearray(f)
    bad[14] ^= 0x01
    d = SoftDecoder()
    d.key = KEY
    d.push_halfsymbols([0] * 8 + manchester_halfsymbols(bytes(bad)) + [0] * 8)
    a.check("auth.tampered.blocks", len(d.blocks), 0)
    a.true("auth.tampered.as_crc", d.bad >= 1)

    # Policy: an unauthenticated frame is refused when the receiver requires
    # authentication, and accepted when it does not.
    plainframe = frame_build(0, 1, b"hello", 0x0042, PHY_LIGHT, last=True)
    ph = [0] * 8 + manchester_halfsymbols(plainframe) + [0] * 8
    d = SoftDecoder()
    d.require_auth = True
    d.push_halfsymbols(ph)
    a.check("auth.policy.refuses_plain", len(d.blocks), 0)
    a.true("auth.policy.counted", d.auth_bad >= 1)
    d = SoftDecoder()
    d.push_halfsymbols(ph)
    a.check("auth.policy.allows_plain_when_off", len(d.blocks), 1)

    # The tag binds the header. A CRC alone would not prove this, since the
    # CRC covers the header too and would reject a tampered frame before the
    # tag was ever consulted. So the forgery here is done properly: change a
    # header field, recompute the CRC so the frame is internally consistent,
    # and leave the captured tag in place. That is what an attacker with a
    # recording and a soldering iron would actually send.
    for field, note in ((6, "flags"), (7, "seq"), (8, "total"), (10, "xferid")):
        moved = bytearray(f)
        moved[field] ^= 0x01
        hdr2 = bytes(moved[6:12])
        body2 = bytes(moved[12:12 + 24])
        tr2 = bytes(moved[12 + 24:12 + 24 + AUTH_TRAILER_BYTES])
        crc2 = crc16(hdr2 + body2 + tr2)
        moved[-2:] = struct.pack(">H", crc2)
        d = SoftDecoder()
        d.key = KEY
        d.push_halfsymbols([0] * 8 + manchester_halfsymbols(bytes(moved)) + [0] * 8)
        a.check("auth.binds." + note, len(d.blocks), 0)
        a.check("auth.binds.not_crc." + note, d.bad, 0)
        a.true("auth.binds.as_auth." + note, d.auth_bad >= 1)

    # Same treatment for the payload: a consistent frame with one byte of the
    # data changed and the original tag still attached.
    forged = bytearray(f)
    forged[12] ^= 0x80
    crc3 = crc16(bytes(forged[6:12]) + bytes(forged[12:36]) +
                 bytes(forged[36:36 + AUTH_TRAILER_BYTES]))
    forged[-2:] = struct.pack(">H", crc3)
    d = SoftDecoder()
    d.key = KEY
    d.push_halfsymbols([0] * 8 + manchester_halfsymbols(bytes(forged)) + [0] * 8)
    a.check("auth.forged_payload.blocks", len(d.blocks), 0)
    a.check("auth.forged_payload.not_crc", d.bad, 0)
    a.true("auth.forged_payload.as_auth", d.auth_bad >= 1)

    # And for the counter, which is the field a replay would want to move.
    rolled = bytearray(f)
    rolled[36:40] = struct.pack(">I", 100)
    crc4 = crc16(bytes(rolled[6:12]) + bytes(rolled[12:36]) +
                 bytes(rolled[36:36 + AUTH_TRAILER_BYTES]))
    rolled[-2:] = struct.pack(">H", crc4)
    d = SoftDecoder()
    d.key = KEY
    d.push_halfsymbols([0] * 8 + manchester_halfsymbols(bytes(rolled)) + [0] * 8)
    a.check("auth.rolled_counter.blocks", len(d.blocks), 0)
    a.true("auth.rolled_counter.as_auth", d.auth_bad >= 1)

    # Truncating or extending the tag changes the frame length, which the
    # decoder notices through the CRC rather than by trusting the header.
    short = bytes(f[:-3]) + f[-2:]
    d = SoftDecoder()
    d.key = KEY
    d.push_halfsymbols([0] * 8 + manchester_halfsymbols(short) + [0] * 8)
    a.check("auth.truncated.blocks", len(d.blocks), 0)

    # Key handling.
    a.check("auth.key_load.hex", key_load(au["key"]), KEY)
    a.check("auth.key_load.spaced", key_load(au["key"][:32] + " " +
                                             au["key"][32:]), KEY)
    a.check("auth.key_load.prefixed", key_load("0x" + au["key"]), KEY)
    a.true("auth.fingerprint_differs",
           key_fingerprint(KEY) != key_fingerprint(bytes(32)))

    # --- spatial multiplexing -------------------------------------------------
    sp = V["spatial"]
    a.check("spatial.max_lanes", MAX_LANES, sp["max_lanes"])
    a.check("spatial.broadcast_bits", BROADCAST_BITS, sp["broadcast_bits"])
    spframe = bytes.fromhex(sp["frame"])
    sppayload = bytes.fromhex(sp["payload"])
    for case in sp["cases"]:
        n = case["lanes"]
        got = ["".join(str(b) for b in lane) for lane in stripe_bits(spframe, n)]
        a.check("spatial.bits.%d" % n, got, case["bits"])
        a.check("spatial.symbols.%d" % n,
                frame_symbols(len(sppayload), False, False, n), case["symbols"])
        a.check("spatial.lane_length.%d" % n, len(got[0]), case["symbols"])

        # Every lane carries the same preamble and frame start, which is what
        # gives each sensor something known to acquire on.
        for j in range(1, n):
            a.check("spatial.broadcast_matches.%d.%d" % (n, j),
                    got[j][:BROADCAST_BITS], got[0][:BROADCAST_BITS])

        # And the striped part must put every body bit somewhere exactly once.
        body = frame_bitlist(spframe)[BROADCAST_BITS:]
        rebuilt = []
        for k in range(len(got[0]) - BROADCAST_BITS):
            for j in range(n):
                rebuilt.append(int(got[j][BROADCAST_BITS + k]))
        a.check("spatial.covers_body.%d" % n, rebuilt[:len(body)], body)

        # Round trip through the receiver state machine.
        lanes_h = [[0] * 8 + h + [0] * 8
                   for h in stripe_halfsymbols(spframe, n)]
        rx = SpatialSoftRx(lanes=n)
        blocks = rx.push_lane_halves(lanes_h)
        a.check("spatial.round.count.%d" % n, len(blocks), 1)
        if blocks:
            a.check("spatial.round.payload.%d" % n, blocks[0][1], sppayload)
            a.check("spatial.round.seq.%d" % n, blocks[0][0]["seq"], sp["seq"])
            a.check("spatial.round.xferid.%d" % n, blocks[0][0]["xferid"],
                    sp["xferid"])

    # One lane striping is the identity, so the two paths have to agree byte
    # for byte. If they ever stop agreeing, the single patch link has been
    # broken by a change that was only meant to touch the multi patch one.
    a.check("spatial.one_lane_identical",
            stripe_halfsymbols(spframe, 1)[0], manchester_halfsymbols(spframe))

    # A receiver set to the wrong lane count must fail to find a frame rather
    # than deliver a wrong one. There is no field in the header that says how
    # many patches were used, and this is why that is a limitation and not an
    # oversight.
    for sent, expect in ((2, 3), (4, 2)):
        lanes_h = [[0] * 8 + h + [0] * 8
                   for h in stripe_halfsymbols(spframe, sent)]
        while len(lanes_h) < expect:
            lanes_h.append(list(lanes_h[0]))
        rx = SpatialSoftRx(lanes=expect)
        blocks = rx.push_lane_halves(lanes_h[:expect])
        a.check("spatial.mismatch.%d_as_%d" % (sent, expect), len(blocks), 0)

    # Striping must not disturb authentication: the tag covers the header and
    # the payload, and the multiplexer only moves where bits sit on the glass.
    key = bytes.fromhex(V["auth"]["key"])
    signed = frame_build(1, 2, b"authed and striped", 0x3131, PHY_LIGHT,
                         last=True, key=key, counter=8080)
    for n in (2, 4):
        lanes_h = [[0] * 8 + h + [0] * 8 for h in stripe_halfsymbols(signed, n)]
        rx = SpatialSoftRx(lanes=n, key=key, require_auth=True)
        blocks = rx.push_lane_halves(lanes_h)
        a.check("spatial.auth.count.%d" % n, len(blocks), 1)
        if blocks:
            a.check("spatial.auth.payload.%d" % n, blocks[0][1],
                    b"authed and striped")
            a.check("spatial.auth.counter.%d" % n, blocks[0][0]["counter"], 8080)

    # Rate: more patches is faster, but never quite by the lane count, because
    # the preamble and the frame start are broadcast rather than striped.
    one = payload_bytes_per_sec("LIGHT-STD", 32, lanes=1)
    four = payload_bytes_per_sec("LIGHT-STD", 32, lanes=4)
    a.true("spatial.rate.faster", four > one * 2.5)
    a.true("spatial.rate.not_magic", four < one * 4.0)

    # --- the browser tool -----------------------------------------------------
    # airgap.html has to run opened straight from disk, where fetching a
    # sibling file is not allowed, so its copy of the vectors lives inside the
    # page. That copy can drift. This is where drift gets caught: if these two
    # disagree, the browser tool is being checked against something the other
    # two implementations are not. tools/embed_vectors.py puts them back.
    html_path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                             "airgap.html")
    if os.path.exists(html_path):
        with open(html_path, "r") as fh:
            page = fh.read()
        marker = '<script id="vectors" type="application/json">'
        at = page.find(marker)
        end = page.find("</script>", at) if at >= 0 else -1
        a.true("html.vectors_block_present", at >= 0 and end > at)
        if at >= 0 and end > at:
            try:
                embedded = json.loads(page[at + len(marker):end])
            except ValueError as exc:
                embedded = {"parse_error": str(exc)}
            a.check("html.vectors_match_disk", embedded, V)
        # The page also carries a compiled copy of the sketch so a board can
        # be programmed without a toolchain. Its own declared hash is checked
        # here every run: a firmware blob that has been half edited is a
        # bricked board, and this is the cheapest place to catch it.
        fw_marker = '<script id="firmware" type="application/json">'
        fat = page.find(fw_marker)
        fend = page.find("</script>", fat) if fat >= 0 else -1
        a.true("html.firmware_block_present", fat >= 0 and fend > fat)
        if fat >= 0 and fend > fat:
            try:
                fw = json.loads(page[fat + len(fw_marker):fend])
            except ValueError:
                fw = {}
            a.true("html.firmware_has_image", bool(fw.get("base64")))
            if fw.get("base64"):
                import base64 as _b64
                import hashlib as _hashlib
                blob = _b64.b64decode(fw["base64"])
                a.check("html.firmware_length", len(blob), fw.get("bytes"))
                a.check("html.firmware_sha256",
                        _hashlib.sha256(blob).hexdigest(), fw.get("sha256"))
                a.check("html.firmware_version", fw.get("version"), VERSION)
                a.check("html.firmware_mcu", fw.get("mcu"), "atmega328p")
                # An Uno has 32256 bytes of flash under the bootloader. A page
                # that offers to install something larger is offering to fail
                # halfway through.
                a.true("html.firmware_fits", len(blob) <= 32256)
                a.check("html.firmware_page_bytes", fw.get("page_bytes"), 128)

        # A script can only see what the parser has already passed, so the
        # embedded data has to sit above the code that reads it at startup.
        # This shipped wrong once and the page died before drawing anything.
        ui_at = page.find('<script id="ui">')
        a.true("html.ui_block_present", ui_at >= 0)
        if ui_at >= 0:
            a.true("html.firmware_before_ui", 0 <= fat < ui_at)
            a.true("html.vectors_before_ui", 0 <= at < ui_at)

            # Every element the interface asks for has to exist in the markup
            # above it, for the same reason.
            ui_end = page.find("</script>", ui_at)
            ui_src = page[ui_at:ui_end]
            markup = page[:ui_at]
            have = set(re.findall(r'\bid="([A-Za-z0-9_-]+)"', markup))
            wanted = set(re.findall(r'\$\("([A-Za-z0-9_-]+)"\)', ui_src))
            wanted |= set(re.findall(
                r'getElementById\("([A-Za-z0-9_-]+)"\)', ui_src))
            a.check("html.no_missing_elements", sorted(wanted - have), [])

        a.true("html.version_marker",
               ("AIRGAP :: airgap.html :: v%s" % VERSION) in page)
        a.true("html.declares_version", ('var VERSION = "%s"' % VERSION) in page)
        # The page must not reach for anything it cannot have from disk.
        for forbidden in ("http://", "cdn.", "<script src=", "import("):
            a.true("html.no_external.%s" % forbidden.strip("<:/."),
                   forbidden not in page.replace("https://buymeacoffee.com", ""))

    # --- end to end round trip through the soft decoder -----------------------
    for use_fec in (False, True):
        payload = bytes(range(32))
        f = frame_build(7, 12, payload, 0xBEEF, PHY_LIGHT, last=False, fec=use_fec)
        halves = [0] * 8 + manchester_halfsymbols(f) + [0] * 8
        d = SoftDecoder()
        d.push_halfsymbols(halves)
        a.check("round.count.fec%d" % use_fec, len(d.blocks), 1)
        if d.blocks:
            h, p = d.blocks[0]
            a.check("round.payload.fec%d" % use_fec, p, payload)
            a.check("round.seq.fec%d" % use_fec, h["seq"], 7)
            a.check("round.total.fec%d" % use_fec, h["total"], 12)
            a.check("round.xferid.fec%d" % use_fec, h["xferid"], 0xBEEF)

    # A corrupted payload byte must be caught by the CRC, not passed upward.
    f = bytearray(frame_build(1, 1, b"AIRGAP", 0x1234, PHY_SOUND, last=True))
    f[HEADER_BYTES + 8] ^= 0xFF
    d = SoftDecoder()
    d.push_halfsymbols(manchester_halfsymbols(bytes(f)))
    a.check("crc.rejects_corruption", len(d.blocks), 0)
    a.true("crc.counted_bad", d.bad >= 1)

    # Interleaving exists so that a burst of consecutive on air bit errors
    # lands one bit into each of eight different codewords, where Hamming can
    # repair every one of them. Flip a whole byte of the encoded stream and
    # the payload must come back intact.
    payload = b"provision"
    for burst_at in range(len(fec_encode(payload))):
        enc = bytearray(fec_encode(payload))
        enc[burst_at] ^= 0xFF
        dec, fixed = fec_decode(bytes(enc), len(payload))
        a.check("fec.repairs_burst.%d" % burst_at, dec, payload)
        # The final byte of the encoded stream can hold padding bits that
        # carry no codeword, so expect only the real ones.
        real = max(0, min(8, len(payload) * 14 - burst_at * 8))
        a.check("fec.burst_fixes.%d" % burst_at, fixed, real)

    # --- rate arithmetic -----------------------------------------------------
    a.check("rate.frame_bits.32", frame_bits(32, False), 368)
    a.check("rate.frame_bits.0", frame_bits(0, False), 112)
    a.true("rate.light_slower_than_sound",
           payload_bytes_per_sec("LIGHT-STD") < payload_bytes_per_sec("SOUND-STD"))
    a.true("rate.repeat_costs",
           payload_bytes_per_sec("LIGHT-STD", repeat=3) <
           payload_bytes_per_sec("LIGHT-STD", repeat=1))

    # --- transmit waveform shape ---------------------------------------------
    halves = manchester_halfsymbols(b"\x00")
    a.check("wave.zero_byte", halves[:4], [1, 0, 1, 0])
    halves = manchester_halfsymbols(b"\xFF")
    a.check("wave.ff_byte", halves[:4], [0, 1, 0, 1])
    a.check("wave.dc_balance", sum(manchester_halfsymbols(bytes(range(32)))),
            len(manchester_halfsymbols(bytes(range(32)))) // 2)

    if verbose:
        for f in a.failures:
            print("  FAIL " + f)
    if a.failures:
        print("FAIL %d/%d" % (a.passed, a.total()))
        for f in a.failures[:20]:
            print("  " + f)
        return 1
    print("PASS %d/%d" % (a.passed, a.total()))
    return 0


# ---------------------------------------------------------------------------
# Transfer planning. A transfer is a list of blocks, each of which carries its
# own preamble, so each block is a fresh clock acquisition for the receiver.
# ---------------------------------------------------------------------------

class Transfer(object):
    def __init__(self, data, phy, profile, fec=False, xferid=None,
                 key=None, counter=None, lanes=1):
        self.data = data
        self.phy = phy
        self.profile = profile
        self.fec = fec
        self.key = key
        if lanes > 1 and phy != "light":
            raise SystemExit(
                "spatial multiplexing is a light facility. A second "
                "microphone in the same room hears the same speaker, so it "
                "buys diversity and not throughput.")
        self.lanes = max(1, min(MAX_LANES, lanes))
        # Every block of one transfer carries the same counter, so repeats
        # inside a transfer stay acceptable while a recording of an older
        # transfer does not. Seconds since the epoch is the default because
        # it is monotonic, needs no state file, and two people on two
        # machines will not collide.
        self.counter = int(time.time()) if counter is None else counter
        self.xferid = xferid if xferid is not None else random.randint(1, 0xFFFF)
        self.blocks = [data[i:i + MAX_PAYLOAD]
                       for i in range(0, len(data), MAX_PAYLOAD)] or [b""]
        if len(self.blocks) > 255:
            raise SystemExit(
                "AIRGAP carries at most 255 blocks, which is 8160 bytes.\n"
                "This payload needs %d blocks. Split it, or wait for the "
                "streaming sequence numbering on the roadmap." % len(self.blocks))
        self.total = len(self.blocks)
        self.sent = [0] * self.total
        self.acked = [False] * self.total
        self.nakked = [0] * self.total

    def frame(self, i):
        return frame_build(i, self.total, self.blocks[i], self.xferid,
                           PHY_LIGHT if self.phy == "light" else PHY_SOUND,
                           last=(i == self.total - 1), fec=self.fec,
                           key=self.key, counter=self.counter)

    def halves(self, i):
        """Half symbols for a single patch link."""
        return manchester_halfsymbols(self.frame(i))

    def lane_halves(self, i):
        """One half symbol stream per patch. With one lane this is the same
        list the single patch path produces, which is the point: the one lane
        case is not a separate code path."""
        return stripe_halfsymbols(self.frame(i), self.lanes)

    def gap(self):
        return [0] * (GAP_BITS * 2)

    def block_seconds(self, i):
        n = len(self.lane_halves(i)[0]) + len(self.gap())
        return n * PROFILES[self.profile]["half_us"] / 1e6

    def pending(self):
        return [i for i in range(self.total) if not self.acked[i]]

    def grid(self, width=64):
        cells = []
        for i in range(self.total):
            if self.acked[i]:
                cells.append("+")
            elif self.nakked[i]:
                cells.append("x")
            elif self.sent[i]:
                cells.append(">")
            else:
                cells.append(".")
        rows = []
        for i in range(0, len(cells), width):
            rows.append("".join(cells[i:i + width]))
        return rows


def fmt_hms(seconds):
    seconds = int(max(0, round(seconds)))
    return "%d:%02d:%02d" % (seconds // 3600, (seconds % 3600) // 60, seconds % 60)


class Progress(object):
    """Terminal readout. Block level, because that is the honest unit here."""

    def __init__(self, xfer, repeat, assisted):
        self.x = xfer
        self.repeat = repeat
        self.assisted = assisted
        self.start = time.time()
        self.last = 0.0
        self.lines = 0
        self.link = ""
        self.half_ms = 0.0
        self.jitter_ms = 0.0
        self.current = 0
        self.total_halves = 0
        self.done_halves = 0

    def note_link(self, text):
        self.link = text

    def render(self, force=False):
        now = time.time()
        if not force and now - self.last < 0.25:
            return
        self.last = now
        rate = payload_bytes_per_sec(self.x.profile, MAX_PAYLOAD, self.x.fec)
        remaining = 0.0
        if self.total_halves:
            remaining = ((self.total_halves - self.done_halves) *
                         PROFILES[self.x.profile]["half_us"] / 1e6)
        out = []
        out.append("profile %s   %.2f B/s payload   %d byte%s in %d block%s" % (
            self.x.profile, rate, len(self.x.data),
            "" if len(self.x.data) == 1 else "s",
            self.x.total, "" if self.x.total == 1 else "s"))
        out.append("block %d of %d   elapsed %s   eta %s%s" % (
            self.current + 1, self.x.total, fmt_hms(now - self.start),
            fmt_hms(remaining),
            "   xferid %04X" % self.x.xferid))
        if self.half_ms:
            out.append("half symbol %.2f ms measured, worst jitter %.2f ms (%.0f%%)%s" % (
                self.half_ms, self.jitter_ms,
                100.0 * self.jitter_ms / (PROFILES[self.x.profile]["half_us"] / 1000.0),
                ("   link " + self.link) if self.link else ""))
        elif self.link:
            out.append("link " + self.link)
        for row in self.x.grid():
            out.append("  " + row)
        out.append("  legend  . pending   > sent   %s" % (
            "+ acknowledged   x refused" if self.assisted
            else "no acknowledgement path in SIMPLEX"))
        text = "\n".join(out)
        if self.lines:
            sys.stdout.write("\x1b[%dA\x1b[J" % self.lines)
        sys.stdout.write(text + "\n")
        sys.stdout.flush()
        self.lines = len(out)


# ---------------------------------------------------------------------------
# Serial assist. ASSISTED mode is the mode to develop and debug in. SIMPLEX is
# the mode the technique exists for.
# ---------------------------------------------------------------------------

class SerialAssist(object):
    def __init__(self, port, baud=115200):
        serial = need("serial")
        self.ser = serial.Serial(port, baud, timeout=0)
        self.buf = b""
        self.link = ""
        time.sleep(2.0)          # the classic AVR auto reset settling time
        self.ser.reset_input_buffer()

    def send_cmd(self, line):
        dbg("serial >", line)
        self.ser.write((line + "\n").encode("ascii"))
        self.ser.flush()

    def poll(self, xfer=None):
        """Drain whatever the sketch has said. Returns the list of lines."""
        try:
            data = self.ser.read(4096)
        except Exception as exc:
            dbg("serial read failed:", exc)
            return []
        if data:
            self.buf += data
        lines = []
        while b"\n" in self.buf:
            raw, self.buf = self.buf.split(b"\n", 1)
            line = raw.decode("ascii", "replace").strip()
            if not line:
                continue
            lines.append(line)
            dbg("serial <", line)
            parts = line.split()
            if xfer is None:
                continue
            if parts[0] == "ACK" and len(parts) >= 3:
                try:
                    seq, xid = int(parts[1]), int(parts[2], 16)
                except ValueError:
                    continue
                if xid == xfer.xferid and 0 <= seq < xfer.total:
                    xfer.acked[seq] = True
            elif parts[0] == "NAK" and len(parts) >= 3:
                try:
                    seq = int(parts[1])
                except ValueError:
                    continue
                if 0 <= seq < xfer.total:
                    xfer.nakked[seq] += 1
            elif parts[0] == "LINK" and len(parts) >= 2:
                self.link = " ".join(parts[1:])
        return lines

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass


# ---------------------------------------------------------------------------
# LIGHT transmitter
# ---------------------------------------------------------------------------

class LightWindow(object):
    """Full white against full black, on a clock driven by perf_counter.

    tkinter cannot guarantee vsync and this tool does not pretend otherwise.
    It measures the half symbol period it actually achieved and reports the
    mean and the worst case jitter, every transfer.
    """

    def __init__(self, half_us, mode="patch", size=220, backend="tkinter",
                 lanes=1, gap=None):
        self.half = half_us / 1e6
        self.mode = mode
        self.backend = backend
        self.lanes = max(1, min(MAX_LANES, lanes))
        # The dark gap between patches is the whole defence against crosstalk,
        # and crosstalk is what sets the ceiling on how many patches are worth
        # having. Default is a quarter of a patch width, which the simulator
        # says leaves plenty of margin at four lanes. Widen it if the board
        # reports the patches bleeding into each other.
        self.gap = gap
        self.on_tick = None
        self.jitter_max = 0.0
        self.jitter_sum = 0.0
        self.jitter_n = 0
        self.achieved = 0.0
        tk = need("tkinter")
        self.tk = tk
        self.root = tk.Tk()
        self.root.title("AIRGAP light transmitter v" + VERSION)
        self.root.configure(bg="black")
        width = size if self.lanes == 1 else self._row_width(size)
        self.canvas = tk.Canvas(self.root, bg="black", highlightthickness=0,
                                bd=0, width=width, height=size)
        self.patch_ids = []
        self.canvas.pack(fill="both", expand=True)
        if mode == "full":
            try:
                self.root.attributes("-fullscreen", True)
            except Exception:
                self.root.geometry("%dx%d+0+0" % (
                    self.root.winfo_screenwidth(), self.root.winfo_screenheight()))
        else:
            self.root.geometry("%dx%d+120+120" % (width, size))
            try:
                self.root.attributes("-topmost", True)
            except Exception:
                pass
            self.canvas.bind("<Button-1>", self._grab)
            self.canvas.bind("<B1-Motion>", self._drag)
            self.root.bind("<plus>", lambda e: self._resize(20))
            self.root.bind("<minus>", lambda e: self._resize(-20))
        self.root.bind("<Escape>", lambda e: self._abort())
        self.aborted = False
        self._white = None
        self._levels = None
        self.size = size
        if self.lanes > 1:
            self._build_patches()
        self._set(0)

    def _grab(self, ev):
        self._gx, self._gy = ev.x, ev.y

    def _drag(self, ev):
        x = self.root.winfo_x() + ev.x - getattr(self, "_gx", 0)
        y = self.root.winfo_y() + ev.y - getattr(self, "_gy", 0)
        self.root.geometry("+%d+%d" % (x, y))

    def _resize(self, delta):
        w = max(60, self.root.winfo_width() + delta)
        self.root.geometry("%dx%d" % (w, w))

    def _abort(self):
        self.aborted = True
        try:
            self.root.quit()
        except Exception:
            pass

    def _row_width(self, size):
        gap = self.gap if self.gap is not None else max(8, size // 4)
        return self.lanes * size + (self.lanes - 1) * gap

    def _build_patches(self):
        """A row of square patches with dark gaps between them. One sensor per
        patch, aimed at the middle of its own square."""
        gap = self.gap if self.gap is not None else max(8, self.size // 4)
        self.patch_ids = []
        for j in range(self.lanes):
            x0 = j * (self.size + gap)
            self.patch_ids.append(self.canvas.create_rectangle(
                x0, 0, x0 + self.size, self.size, fill="#000000", width=0))

    def _set(self, level):
        """Single patch: level is 0 or 1. Several patches: level is a list."""
        if self.lanes == 1:
            white = bool(level)
            if white is self._white:
                return
            self._white = white
            self.canvas.configure(bg="#FFFFFF" if white else "#000000")
            return
        vals = list(level) if hasattr(level, "__len__") else [level] * self.lanes
        if vals == self._levels:
            return
        self._levels = list(vals)
        for j, item in enumerate(self.patch_ids):
            self.canvas.itemconfigure(
                item, fill="#FFFFFF" if (j < len(vals) and vals[j]) else "#000000")

    def play(self, halves, on_tick=None):
        """Play half symbols. With one lane, halves is a flat list. With
        several, it is a list of per lane lists, all the same length, and each
        tick puts one half symbol on every patch at once."""
        if self.lanes > 1:
            n = len(halves[0])
            for lane in halves:
                if len(lane) != n:
                    raise ValueError("lane half symbol streams must match")
            halves = [[lane[k] for lane in halves] for k in range(n)]
        self.halves = halves
        self.idx = 0
        self.on_tick = on_tick
        self.t0 = time.perf_counter()
        self.first_flip = None
        self.last_flip = None
        self._tick()
        self.root.mainloop()
        return not self.aborted

    def _tick(self):
        if self.aborted:
            return
        now = time.perf_counter()
        advanced = False
        while self.idx < len(self.halves):
            due = self.t0 + self.idx * self.half
            if now < due:
                break
            self._set(self.halves[self.idx])
            err = abs(now - due)
            if err > self.jitter_max:
                self.jitter_max = err
            self.jitter_sum += err
            self.jitter_n += 1
            if self.first_flip is None:
                self.first_flip = now
            self.last_flip = now
            self.idx += 1
            advanced = True
            now = time.perf_counter()
        if advanced and self.idx > 1 and self.first_flip is not None:
            span = self.last_flip - self.first_flip
            if self.idx > 1:
                self.achieved = span / (self.idx - 1)
        if self.on_tick:
            self.on_tick(self.idx, len(self.halves))
        if self.idx >= len(self.halves):
            self._set(0)
            self.root.update_idletasks()
            self.root.quit()
            return
        self.root.after(1, self._tick)

    def close(self):
        try:
            self.root.destroy()
        except Exception:
            pass


# ---------------------------------------------------------------------------
# SOUND transmitter
# ---------------------------------------------------------------------------

def sound_render(halves, half_us, fs=SOUND_FS, ramp_ms=5.0):
    """Manchester on a 2-FSK tone pair, phase continuous across every symbol
    boundary. Independently generated tone bursts would click, splatter into
    the neighbouring bins and put a bit error exactly where the decoder is
    least able to recover."""
    np = need("numpy")
    spb = int(round(fs * half_us / 1e6))
    n = spb * len(halves)
    out = np.zeros(n, dtype=np.float32)
    phase = 0.0
    idx = 0
    for h in halves:
        f = SOUND_MARK_HZ if h else SOUND_SPACE_HZ
        step = 2.0 * math.pi * f / fs
        t = np.arange(spb, dtype=np.float64)
        out[idx:idx + spb] = np.sin(phase + step * t).astype(np.float32)
        phase = (phase + step * spb) % (2.0 * math.pi)
        idx += spb
    ramp = max(1, int(fs * ramp_ms / 1000.0))
    if n > 2 * ramp:
        w = 0.5 - 0.5 * np.cos(np.linspace(0.0, math.pi, ramp))
        out[:ramp] *= w.astype(np.float32)
        out[-ramp:] *= w[::-1].astype(np.float32)
    return out * 0.85


def sound_play(samples, fs=SOUND_FS):
    sd = need("sounddevice")
    sd.play(samples, fs, blocking=True)


# ---------------------------------------------------------------------------
# Environment checklist. Printed before every optical transfer, because most
# optical failures are a setting on the display and not a fault in the code.
# ---------------------------------------------------------------------------

LIGHT_CHECKLIST = """
Before an optical transfer, on this computer:
  1. disable automatic or adaptive brightness
  2. disable night light, true tone and any colour temperature shifting
  3. disable adaptive contrast and any battery saver that dims the panel
  4. disable the screen saver and any sleep timer shorter than the transfer
  5. set the display to its normal brightness and leave it alone
And in the room:
  6. keep overhead lighting off the sensor. Mains lighting flickers at 100 or
     120 Hz, which lands inside the passband at the faster profiles.
  7. park the sensor flat against the patch, close enough to exclude stray light
"""

SOUND_CHECKLIST = """
Before an acoustic transfer:
  1. set the output volume to about three quarters and leave it alone
  2. disable any equaliser, spatial audio or automatic volume levelling
  3. put the microphone close to the speaker. A close mic beats a loud speaker.
  4. a hard flat surface between the two reflects usefully, soft furnishing does not
"""


def read_input(spec):
    if spec == "-":
        return sys.stdin.buffer.read()
    with open(spec, "rb") as fh:
        return fh.read()


def cmd_keygen(args):
    key = os.urandom(AUTH_KEY_BYTES)
    hexkey = key.hex()
    print("AIRGAP v%s key" % VERSION)
    print(hexkey)
    print("fingerprint %08X" % key_fingerprint(key))
    print()
    print("On the board, once, over the USB serial console:")
    print("  /key %s" % hexkey)
    print("  /auth on")
    print("Then send with: airgap.py send --key %s ..." % hexkey)
    print()
    print("This key came from os.urandom. Nothing wrote it to disk. If you "
          "want it kept, redirect this output and treat that file as the "
          "secret it is.")
    if args.out:
        with open(args.out, "w") as fh:
            fh.write(hexkey + "\n")
        try:
            os.chmod(args.out, 0o600)
        except OSError:
            pass
        print("written to %s" % args.out)
    return 0


def cmd_send(args):
    data = read_input(args.file)
    if not data:
        raise SystemExit("nothing to send")
    prof = args.profile or DEFAULT_PROFILE[args.phy]
    if prof not in PROFILES:
        raise SystemExit("unknown profile %s. known: %s" %
                         (prof, ", ".join(sorted(PROFILES))))
    if PROFILES[prof]["phy"] != args.phy:
        raise SystemExit("profile %s is a %s profile" %
                         (prof, PROFILES[prof]["phy"]))

    key = key_load(args.key) if args.key else None
    lanes = max(1, min(MAX_LANES, getattr(args, "lanes", 1) or 1))
    xfer = Transfer(data, args.phy, prof, fec=args.fec, xferid=args.xferid,
                    key=key, counter=args.counter, lanes=lanes)
    assisted = bool(args.assisted)
    repeat = max(1, args.repeat)

    one = xfer.block_seconds(0)
    total_s = sum(xfer.block_seconds(i) for i in range(xfer.total)) * repeat
    print("AIRGAP v%s   %s   %s" % (VERSION, args.phy.upper(), prof))
    print("payload %d bytes in %d blocks, xferid %04X, %s%s" % (
        len(data), xfer.total, xfer.xferid,
        "FEC on" if args.fec else "FEC off",
        ", ASSISTED on %s" % args.assisted if assisted else ", SIMPLEX"))
    if key:
        print("authenticated, key fingerprint %08X, counter %d" %
              (key_fingerprint(key), xfer.counter))
        print("the board must hold the same key and be set to /auth on")
    else:
        print("NOT authenticated. Anything that can reach the sensor can "
              "write to the board.")
    print("computed rate %.2f B/s payload, one block %.1f s, worst case %s" % (
        payload_bytes_per_sec(prof, MAX_PAYLOAD, args.fec, 1, bool(key), lanes),
        one, fmt_hms(total_s)))
    if lanes > 1:
        plain = payload_bytes_per_sec(prof, MAX_PAYLOAD, args.fec, 1, bool(key), 1)
        got = payload_bytes_per_sec(prof, MAX_PAYLOAD, args.fec, 1, bool(key), lanes)
        print("%d patches, %.2fx a single patch. The preamble is broadcast "
              "rather than striped," % (lanes, got / plain))
        print("which is why it is not %dx. One sensor per patch, aimed at the "
              "middle of its own square." % lanes)
    print(LIGHT_CHECKLIST if args.phy == "light" else SOUND_CHECKLIST)

    assist = None
    if assisted:
        assist = SerialAssist(args.assisted)
        assist.send_cmd("/mode " + args.phy)
        assist.send_cmd("/profile " + prof)
        time.sleep(0.3)
        assist.poll(xfer)

    prog = Progress(xfer, repeat, assisted)
    prog.total_halves = sum(len(xfer.lane_halves(i)[0]) + len(xfer.gap())
                            for i in range(xfer.total)) * repeat
    win = None
    try:
        if args.phy == "light":
            win = LightWindow(PROFILES[prof]["half_us"], mode=args.window,
                              size=args.size, backend=args.backend,
                              lanes=lanes, gap=args.gap)
        for p in range(repeat):
            targets = xfer.pending() if assisted else list(range(xfer.total))
            if not targets:
                break
            for i in targets:
                prog.current = i
                if lanes > 1:
                    halves = [lane + xfer.gap()
                              for lane in xfer.lane_halves(i)]
                else:
                    halves = xfer.halves(i) + xfer.gap()
                base = prog.done_halves

                def tick(done, total, _i=i, _base=base):
                    prog.done_halves = _base + done
                    if assist:
                        assist.poll(xfer)
                        prog.note_link(assist.link)
                    if win:
                        prog.half_ms = win.achieved * 1000.0
                        prog.jitter_ms = win.jitter_max * 1000.0
                    prog.render()

                if args.phy == "light":
                    ok = win.play(halves, tick)
                    if not ok:
                        raise KeyboardInterrupt
                else:
                    samples = sound_render(halves, PROFILES[prof]["half_us"])
                    t0 = time.perf_counter()
                    sound_play(samples)
                    prog.half_ms = ((time.perf_counter() - t0) * 1000.0 /
                                    max(1, len(halves)))
                    prog.jitter_ms = abs(prog.half_ms -
                                         PROFILES[prof]["half_us"] / 1000.0)
                    tick(len(halves), len(halves))
                xfer.sent[i] += 1
                prog.done_halves = base + len(halves)
                prog.render(force=True)
            if assisted and not xfer.pending():
                break
    except KeyboardInterrupt:
        print("\ninterrupted")
    finally:
        if win:
            win.close()
        if assist:
            for _ in range(20):
                assist.poll(xfer)
                time.sleep(0.05)

    print("")
    nominal = PROFILES[prof]["half_us"] / 1000.0
    if prog.half_ms:
        pct = 100.0 * prog.jitter_ms / nominal
        print("half symbol: nominal %.2f ms, measured %.2f ms, worst jitter "
              "%.2f ms (%.0f percent)" % (nominal, prog.half_ms, prog.jitter_ms, pct))
        if pct > 20.0:
            slower = {"LIGHT-FAST": "LIGHT-STD", "LIGHT-STD": "LIGHT-SLOW",
                      "SOUND-FAST": "SOUND-STD", "SOUND-STD": "SOUND-SLOW"}.get(prof)
            print("WARNING: jitter is over 20 percent of the half symbol period.")
            if slower:
                print("         try --profile %s" % slower)
            else:
                print("         this is already the slowest profile for this PHY.")

    if assisted:
        missing = xfer.pending()
        if not missing:
            print("delivered: all %d blocks acknowledged by the receiver" % xfer.total)
        else:
            print("NOT delivered: %d of %d blocks never acknowledged" %
                  (len(missing), xfer.total))
            print("blocks never received: " +
                  ", ".join(str(i) for i in missing))
            return 1
    else:
        print("transmitted, delivery not verifiable in SIMPLEX mode")
        print("blocks never confirmed: all %d, because SIMPLEX has no return path"
              % xfer.total)
        print("run again with --assisted PORT to converge on a verified transfer")
    return 0


# ---------------------------------------------------------------------------
# Calibration
# ---------------------------------------------------------------------------

def cmd_calibrate(args):
    prof = args.profile or DEFAULT_PROFILE[args.phy]
    half_us = PROFILES[prof]["half_us"]
    print("AIRGAP v%s calibration, %s, %s" % (VERSION, args.phy.upper(), prof))
    print("On the board, open the serial console and run  /cal")
    print("It prints min, max, mean and peak to peak ten times a second.")
    print("Sequence: solid white, solid black, 1 Hz square, then the preamble.")
    print("Ctrl-C when the peak to peak is steady and large.")
    print(LIGHT_CHECKLIST if args.phy == "light" else SOUND_CHECKLIST)

    lanes = max(1, min(MAX_LANES, getattr(args, "lanes", 1) or 1))
    per = max(1, int(0.5 / (half_us / 1e6)))
    hold = max(1, int(3.0 / (half_us / 1e6)))

    steps = []
    steps.append(("solid white", [1] * hold))
    steps.append(("solid black", [0] * hold))
    sq = []
    for _ in range(6):
        sq += [1] * per + [0] * per
    steps.append(("1 Hz square", sq))
    steps.append(("preamble pattern", manchester_halfsymbols(b"\xAA" * 8) * 8))

    if lanes > 1:
        # Everything above, on every patch at once, then the two things that
        # only matter when there is more than one patch.
        steps = [(name, [list(h) for _ in range(lanes)]) for name, h in steps]

        # Identification. Patch j blinks j+1 times while the rest stay dark,
        # so the operator can write down which sensor is on which pin without
        # guessing from the geometry.
        ident = [[] for _ in range(lanes)]
        for j in range(lanes):
            blink = []
            for _ in range(j + 1):
                blink += [1] * (per // 2) + [0] * (per // 2)
            blink += [0] * per
            for k in range(lanes):
                ident[k] += blink if k == j else [0] * len(blink)
        steps.append(("patch identification, patch N blinks N times", ident))

        # Crosstalk walk. One patch lit, the rest dark, held long enough for
        # the board's readout to settle. Any peak to peak showing up on a lane
        # that is not the lit one IS the crosstalk, measured rather than
        # assumed. It has to stay well under 1/(lanes-1) of the wanted signal
        # or the striped decision starts losing votes.
        walk = [[] for _ in range(lanes)]
        for j in range(lanes):
            lit = []
            for _ in range(6):
                lit += [1] * per + [0] * per
            for k in range(lanes):
                walk[k] += lit if k == j else [0] * len(lit)
        steps.append(("crosstalk walk, one patch at a time", walk))

        print("With %d patches the sequence also identifies each patch and "
              "walks them" % lanes)
        print("one at a time. Watch the board's per lane peak to peak during "
              "the walk:")
        print("anything reading on a lane that is not the lit one is "
              "crosstalk.")

    if args.phy == "light":
        win = LightWindow(half_us, mode=args.window, size=args.size,
                          lanes=lanes, gap=args.gap)
        try:
            while True:
                for name, halves in steps:
                    print("  " + name)
                    if not win.play(halves):
                        raise KeyboardInterrupt
                if not args.loop:
                    break
        except KeyboardInterrupt:
            print("\ncalibration stopped")
        finally:
            print("worst jitter %.2f ms over %d flips" %
                  (win.jitter_max * 1000.0, win.jitter_n))
            win.close()
    else:
        try:
            while True:
                for name, halves in steps:
                    print("  " + name)
                    sound_play(sound_render(halves, half_us))
                if not args.loop:
                    break
        except KeyboardInterrupt:
            print("\ncalibration stopped")
    return 0


# ---------------------------------------------------------------------------
# THE EYE
#
# The signature readout. The vertical opening is the amplitude margin, the
# horizontal opening is the timing margin, and the thickness of the crossings
# is the jitter. A closing eye tells an operator who has never heard the words
# clock recovery that the sensor is too far away, or that the room lights are
# bleeding in, or that the profile is too fast for this display.
# ---------------------------------------------------------------------------

class EyeMonitor(object):
    BG = "#0B0E0C"
    FRAME = "#8A6A3B"
    TRACE = "#7FE07F"
    FADE = "#2E5B33"
    MASK = "#8C2F2F"
    TEXT = "#D9D2C3"

    def __init__(self, port, baud=115200, width=760, height=460):
        tk = need("tkinter")
        self.tk = tk
        self.assist = SerialAssist(port, baud)
        self.points = []
        self.limit = 6000
        self.scale = 128
        self.link = "waiting"
        self.stat = ""
        self.violations = 0
        self.root = tk.Tk()
        self.root.title("AIRGAP :: THE EYE :: v" + VERSION)
        self.root.configure(bg=self.BG)
        self.c = tk.Canvas(self.root, bg=self.BG, width=width, height=height,
                           highlightthickness=0)
        self.c.pack(fill="both", expand=True)
        self.w, self.h = width, height
        self.root.bind("<Escape>", lambda e: self.root.quit())
        self.root.bind("q", lambda e: self.root.quit())
        self.assist.send_cmd("/eye on")

    def plot(self, phase, level):
        x = 70 + phase * (self.w - 110)
        y = self.h / 2 - level * ((self.h - 130) / 2.0) / self.scale
        return x, max(50.0, min(self.h - 70.0, y))

    def draw(self):
        c = self.c
        c.delete("all")
        x0, x1 = 70, self.w - 40
        y0, y1 = 50, self.h - 70
        c.create_rectangle(x0 - 12, y0 - 12, x1 + 12, y1 + 12,
                           outline=self.FRAME, width=2)
        c.create_text(x0 - 12, 24, anchor="w", fill=self.TEXT,
                      font=("Courier", 12, "bold"),
                      text="THE EYE   one symbol period, every symbol overlaid")
        c.create_line(x0, (y0 + y1) / 2, x1, (y0 + y1) / 2, fill="#243024")
        for f in (0.0, 0.25, 0.5, 0.75, 1.0):
            x = x0 + f * (x1 - x0)
            c.create_line(x, y0, x, y1, fill="#1A231B")
        # mask: if the trace enters this box the link is not trustworthy
        mx0 = x0 + 0.32 * (x1 - x0)
        mx1 = x0 + 0.68 * (x1 - x0)
        my = (y1 - y0) * 0.16
        cy = (y0 + y1) / 2
        c.create_polygon(mx0, cy, (mx0 + mx1) / 2, cy - my, mx1, cy,
                         (mx0 + mx1) / 2, cy + my,
                         outline=self.MASK, fill="", width=2)
        c.create_text(mx1 + 8, cy, anchor="w", fill=self.MASK,
                      font=("Courier", 9), text="mask")

        pts = self.points[-self.limit:]
        fresh = len(pts) - 1200
        for i, (ph, lv) in enumerate(pts):
            x, y = self.plot(ph, lv)
            col = self.TRACE if i > fresh else self.FADE
            c.create_line(x, y, x + 1, y, fill=col)

        c.create_text(x0 - 12, self.h - 44, anchor="w", fill=self.TEXT,
                      font=("Courier", 11),
                      text="link %s" % (self.link or "?"))
        c.create_text(x0 - 12, self.h - 26, anchor="w", fill=self.TEXT,
                      font=("Courier", 10),
                      text="%s   samples %d   full scale %d   mask hits %d" %
                           (self.stat, len(self.points), self.scale, self.violations))
        c.create_text(x1 + 12, 24, anchor="e", fill=self.FRAME,
                      font=("Courier", 9), text="esc to close")

    def poll(self):
        for line in self.assist.poll():
            parts = line.split()
            if parts[0] == "E" and len(parts) >= 3:
                try:
                    ph = int(parts[1]) / 1000.0
                    lv = int(parts[2])
                except ValueError:
                    continue
                self.points.append((ph, lv))
                if abs(lv) > self.scale:
                    self.scale = min(1024, int(abs(lv) * 1.2))
                if 0.32 < ph < 0.68 and abs(lv) < self.scale * 0.16:
                    self.violations += 1
                if len(self.points) > self.limit * 2:
                    self.points = self.points[-self.limit:]
            elif parts[0] == "LINK":
                self.link = " ".join(parts[1:])
            elif parts[0] == "STAT":
                self.stat = " ".join(parts[1:])
        self.draw()
        self.root.after(100, self.poll)

    def run(self):
        self.poll()
        self.root.mainloop()
        try:
            self.assist.send_cmd("/eye off")
        except Exception:
            pass
        self.assist.close()


def cmd_monitor(args):
    print("AIRGAP v%s eye monitor on %s" % (VERSION, args.port))
    print("The sketch streams decimated samples while /eye is on.")
    EyeMonitor(args.port, args.baud).run()
    return 0


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def cmd_profiles(args):
    print("AIRGAP v%s profiles. Rates are computed, not tabulated." % VERSION)
    print("%-11s %-6s %-9s %-9s %-11s %s" %
          ("profile", "phy", "half sym", "raw bps", "payload B/s", "unit"))
    for name in ("LIGHT-SLOW", "LIGHT-STD", "LIGHT-FAST",
                 "SOUND-SLOW", "SOUND-STD", "SOUND-FAST"):
        p = PROFILES[name]
        print("%-11s %-6s %6.2f ms %8.1f %10.2f    %s" % (
            name, p["phy"], p["half_us"] / 1000.0, raw_bps(name),
            payload_bytes_per_sec(name), p["units"]))
    print("\npayload B/s assumes 32 byte blocks, no FEC, one pass. "
          "A 4 kB payload over LIGHT-STD is %s." %
          fmt_hms(4096 / payload_bytes_per_sec("LIGHT-STD")))
    return 0


def build_parser():
    p = argparse.ArgumentParser(
        prog="airgap.py",
        description="AIRGAP v%s: put data into a sealed device by flashing "
                    "this screen at a light sensor or chirping this speaker "
                    "at a microphone. This is a provisioning channel, not a "
                    "transport." % VERSION,
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""examples:
  airgap.py send creds.txt --phy light --profile LIGHT-STD --patch
  airgap.py send creds.txt --phy sound --assisted /dev/ttyUSB0
  echo -n "ssid,pass" | airgap.py send - --phy sound --repeat 5 --fec
  airgap.py calibrate --phy light
  airgap.py monitor --port /dev/ttyUSB0
  airgap.py selftest
""")
    p.add_argument("--version", action="version",
                   version="AIRGAP airgap.py v" + VERSION)
    p.add_argument("--debug", action="store_true",
                   help="runtime debug logging to stderr")
    p.add_argument("--selftest", action="store_true",
                   help="run the assertion suite and exit")
    p.add_argument("--vectors", help="path to tests/vectors.json")
    sub = p.add_subparsers(dest="cmd")

    s = sub.add_parser("send", help="send a file or stdin")
    s.add_argument("file", help="file to send, or - for stdin")
    s.add_argument("--phy", choices=("light", "sound"), required=True)
    s.add_argument("--profile", help="see the profiles command")
    s.add_argument("--patch", dest="window", action="store_const", const="patch",
                   help="small always on top patch (default)")
    s.add_argument("--full", dest="window", action="store_const", const="full",
                   help="fullscreen")
    s.add_argument("--size", type=int, default=220, help="patch size in pixels")
    s.add_argument("--backend", choices=("tkinter", "pygame"), default="tkinter")
    s.add_argument("--repeat", type=int, default=3,
                   help="passes over the block list, default 3")
    s.add_argument("--fec", action="store_true",
                   help="interleaved Hamming(7,4) on the payload")
    s.add_argument("--assisted", metavar="PORT",
                   help="serial port for ACK and NAK, turns this into a "
                        "converging transfer")
    s.add_argument("--lanes", type=int, default=1, choices=range(1, MAX_LANES + 1),
                   help="screen patches to stripe across, light only")
    s.add_argument("--gap", type=int, default=None,
                   help="dark pixels between patches, default a quarter width")
    s.add_argument("--key", metavar="HEX",
                   help="64 hex characters, or @file. Turns on authentication")
    s.add_argument("--counter", type=lambda v: int(v, 0), default=None,
                   help="replay counter, default is seconds since the epoch")
    s.add_argument("--xferid", type=lambda v: int(v, 0),
                   help="fix the transfer id instead of choosing one at random")
    s.set_defaults(window="patch")

    c = sub.add_parser("calibrate", help="position the sensor before a transfer")
    c.add_argument("--phy", choices=("light", "sound"), required=True)
    c.add_argument("--profile")
    c.add_argument("--patch", dest="window", action="store_const", const="patch")
    c.add_argument("--full", dest="window", action="store_const", const="full")
    c.add_argument("--size", type=int, default=220)
    c.add_argument("--loop", action="store_true", help="repeat the sequence")
    c.add_argument("--lanes", type=int, default=1, choices=range(1, MAX_LANES + 1),
                   help="patches to show, and walk one at a time for crosstalk")
    c.add_argument("--gap", type=int, default=None)
    c.set_defaults(window="patch")

    m = sub.add_parser("monitor", help="draw THE EYE from the sketch stream")
    m.add_argument("--port", required=True)
    m.add_argument("--baud", type=int, default=115200)

    k = sub.add_parser("keygen", help="make a 32 byte authentication key")
    k.add_argument("--out", metavar="PATH", help="also write the hex to a file")

    sub.add_parser("profiles", help="print the profile table")
    t = sub.add_parser("selftest", help="run the assertion suite")
    t.add_argument("--verbose", action="store_true")
    return p


def main(argv=None):
    global DEBUG
    parser = build_parser()
    args = parser.parse_args(argv)
    DEBUG = bool(getattr(args, "debug", False))
    if getattr(args, "selftest", False) or args.cmd == "selftest":
        return selftest(args.vectors, getattr(args, "verbose", False))
    if args.cmd == "send":
        return cmd_send(args)
    if args.cmd == "calibrate":
        return cmd_calibrate(args)
    if args.cmd == "monitor":
        return cmd_monitor(args)
    if args.cmd == "profiles":
        return cmd_profiles(args)
    if args.cmd == "keygen":
        return cmd_keygen(args)
    parser.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
