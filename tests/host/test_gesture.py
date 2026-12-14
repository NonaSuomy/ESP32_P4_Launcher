#!/usr/bin/env python3
"""Touch gestures, on the host.

    python tests/host/test_gesture.py

gesture_classify() turns the displacement of a finished touch into an action. These checks pin the
three things that matter to a reader:

  1. A still touch is a tap — and so is a small wobble, because a finger is not a mouse.
  2. A mostly-sideways drag is a page turn, even when it is somewhat diagonal.
  3. A mostly-vertical drag is a list scroll; a short, slow movement is nothing at all.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
APP = os.path.join(ROOT, "apps", "epub-reader")

HARNESS = r"""
#include <stdio.h>
#include "gesture.h"
int main(void)
{
    int dx[] = { 0, 5, -9, 13, -13, 40, -60, 61, -61, 120, -200, 70, -70, 30, 200, -200 };
    int dy[] = { 0, 4, 9, -12, 13, 30, 20, -10, 10, 15, -15, -80, 80, 90, -41, 41 };
    for (unsigned i = 0; i < sizeof dx / sizeof dx[0]; i++)
        printf("%d %d %d\n", dx[i], dy[i], (int)gesture_classify(dx[i], dy[i]));
    return 0;
}
"""

G_NONE, G_TAP, G_LEFT, G_RIGHT, G_UP, G_DOWN = range(6)

# (dx, dy) -> what the reader should do, written out independently of the C thresholds
EXPECT = [
    ((0, 0), G_TAP),          # a still finger
    ((5, 4), G_TAP),          # a small wobble
    ((-9, +9), G_TAP),
    ((13, -12), G_TAP),
    ((-13, 13), G_TAP),       # at the tap limit, still a tap
    ((40, 30), G_NONE),       # moved, but neither far enough nor in one direction
    ((-60, 20), G_LEFT),      # sideways with some drift
    ((61, -10), G_RIGHT),
    ((-61, 10), G_LEFT),
    ((120, 15), G_RIGHT),
    ((-200, -15), G_LEFT),
    ((70, -80), G_UP),        # nearly diagonal; the vertical axis still wins
    ((-70, 80), G_DOWN),
    ((30, 90), G_DOWN),
    ((200, -41), G_RIGHT),    # horizontal beats a larger vertical
    ((-200, 41), G_LEFT),
]

checks = 0
failures = []


def check(name, ok, detail=""):
    global checks
    checks += 1
    if not ok:
        failures.append(f"{name}: {detail}")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "gesture_probe.c")
        exe = os.path.join(tmp, "gesture_probe")
        with open(src, "w") as f:
            f.write(HARNESS)
        cc = os.environ.get("CC", "cc")
        r = subprocess.run([cc, "-O1", "-o", exe, src,
                            os.path.join(APP, "gesture.c"),
                            "-I", APP],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stderr)
            sys.exit(1)
        out = subprocess.run([exe], capture_output=True, text=True).stdout

    for line in out.strip().splitlines():
        dx, dy, got = (int(v) for v in line.split())
        want = dict(EXPECT)[(dx, dy)]
        check(f"({dx},{dy})", got == want, f"got {got}, want {want}")

    check("cases covered", len(out.strip().splitlines()) == len(EXPECT),
          f"{len(out.strip().splitlines())} results for {len(EXPECT)} cases")

    print("ok: %d checks passed" % checks if not failures else
          "FAIL:\n  " + "\n  ".join(failures))
    sys.exit(0 if not failures else 1)


if __name__ == "__main__":
    main()
