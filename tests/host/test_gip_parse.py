#!/usr/bin/env python3
"""Host test for the GIP parser (components/lx_input/lx_gip.c).

Compiles the parser with the system compiler and feeds it packets, so the byte layout can
be checked without a pad or a board. Run from the repo root:

    python3 tests/host/test_gip_parse.py

The vectors below encode the layout the driver was brought up against; if a real capture
disagrees, the capture wins and these get updated.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# papp_abi.h button bits
A, B, X, Y = 1 << 0, 1 << 1, 1 << 2, 1 << 3
L1, R1, L2, R2 = 1 << 4, 1 << 5, 1 << 6, 1 << 7
SELECT, START = 1 << 8, 1 << 9
L3, R3, HOME = 1 << 10, 1 << 11, 1 << 12
UP, DOWN, LEFT, RIGHT = 1 << 16, 1 << 17, 1 << 18, 1 << 19


def le16(v):
    v &= 0xFFFF
    return bytes([v & 0xFF, (v >> 8) & 0xFF])


def input_packet(b0=0, b1=0, lt=0, rt=0, lx=0, ly=0, rx=0, ry=0, length=18):
    pkt = bytes([0x20, 0x00, 0x01, 0x0E, b0, b1])
    pkt += le16(lt) + le16(rt) + le16(lx) + le16(ly) + le16(rx) + le16(ry)
    return pkt[:length]


def vkey_packet(code):
    return bytes([0x07, 0x00, 0x02, 0x01, code])


def header_only(cmd, flags, seq, plen):
    return bytes([cmd, flags, seq, plen])


CASES = []


def case(name, packet, expect):
    CASES.append((name, packet, expect))


# --- buttons ---------------------------------------------------------------
case("all face buttons, start, select", input_packet(b0=0xFC, b1=0x00),
     "buttons=%08X" % (A | B | X | Y | START | SELECT))
# 0x04 is Menu (START) and 0x08 is View (SELECT). Mapping 0x04 to HOME made the START button open
# the launcher overlay instead of reaching the game, so no game could use its own pause menu.
case("menu button is START, never HOME", input_packet(b0=0x04),
     "buttons=%08X" % START)
case("view button is SELECT", input_packet(b0=0x08),
     "buttons=%08X" % SELECT)
case("dpad and shoulders", input_packet(b0=0x00, b1=0xFF),
     "buttons=%08X" % (UP | DOWN | LEFT | RIGHT | L1 | R1 | L3 | R3))
case("no buttons", input_packet(), "buttons=00000000")

# --- triggers and sticks ---------------------------------------------------
# The pad's triggers are 10-bit; apps get 0..65535 like from a 360 pad. Missing this scaling made a
# fully pressed trigger read as 1.5 %, and without the button bits L2/R2 never registered at all.
case("triggers are scaled to 0..65535", input_packet(lt=1023, rt=0), "lt=65535 rt=0")
case("half-pressed trigger is scaled", input_packet(lt=0, rt=512), "lt=0 rt=32800")
case("triggers past half travel press L2 / R2", input_packet(lt=1023, rt=600),
     "buttons=%08X" % (L2 | R2))
case("triggers at half travel are not pressed", input_packet(lt=511, rt=511), "buttons=00000000")
case("deadzone zeroes a resting stick", input_packet(lx=1000, rx=-1000), "lx=0 ly=0 rx=0 ry=0")
case("beyond the deadzone is kept", input_packet(lx=8000), "lx=8000")
case("Y is flipped: raw negative means down", input_packet(ly=-10000), "ly=10000")
case("Y is flipped: raw positive means up", input_packet(ly=10000), "ly=-10000")
case("Y at INT16_MIN does not overflow", input_packet(ly=-32768), "ly=32767")

# --- framing ---------------------------------------------------------------
case("a short INPUT is not parsed", input_packet(length=10), "hdr cmd=20")
case("guide key held", vkey_packet(0x01), "vkey home=1")
case("guide key released", vkey_packet(0x00), "vkey home=0")
case("ack is built for flagged packets",
     header_only(0x02, 0x10, 0x05, 0x00),
     "acklen=13 01 20 05 09 00 02 10 00 00 00 00 00 00")
case("no ack for unflagged packets",
     header_only(0x20, 0x00, 0x01, 0x0E), "acklen=0")
case("one byte is not a packet", b"\x20", "none")


def build(tmp):
    exe = os.path.join(tmp, "gip_parse")
    cmd = [
        os.environ.get("CC", "gcc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-I", os.path.join(ROOT, "components", "lx_input"),
        "-I", os.path.join(ROOT, "components", "papp_abi", "include"),
        os.path.join(ROOT, "components", "lx_input", "lx_gip.c"),
        os.path.join(ROOT, "tests", "host", "gip_parse_main.c"),
        "-o", exe,
    ]
    subprocess.run(cmd, check=True)
    return exe


def main():
    tmp = tempfile.mkdtemp(prefix="gip-test-")
    try:
        exe = build(tmp)
        stdin = "".join(p.hex() + "\n" for _, p, _ in CASES)
        out = subprocess.run([exe], input=stdin, capture_output=True, text=True, check=True).stdout.splitlines()
        if len(out) != len(CASES):
            print("FAIL: %d lines out for %d cases" % (len(out), len(CASES)))
            return 1
        failures = 0
        for (name, _, expect), got in zip(CASES, out):
            ok = expect in got
            print("%s %-38s %s" % ("ok  " if ok else "FAIL", name, got))
            failures += not ok
        print("\n%d/%d passed" % (len(CASES) - failures, len(CASES)))
        return 1 if failures else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
