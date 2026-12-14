#!/usr/bin/env python3
"""Rotation mapping, on the host.

    python tests/host/test_rotation.py

Three properties, checked for landscape and for both portrait turn directions:

  1. A 480x800 page covers the 800x480 panel exactly: every pixel written once, none missed.
  2. The page origin lands on the surface corner the mapping claims.
  3. unmap() inverts the mapping for an interior point, so a tap is read in page coordinates.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
APP = os.path.join(ROOT, "apps", "epub-reader")

SOURCES = [
    os.path.join(ROOT, "tests/host/rot_probe.c"),
    os.path.join(APP, "rdr.c"),
    os.path.join(ROOT, "papp-sdk/src/ui/ui.c"),
    os.path.join(ROOT, "tests/host/ui_stub.c"),
]
INCLUDES = [APP, os.path.join(ROOT, "papp-sdk/include"),
            os.path.join(ROOT, "components/papp_abi/include")]

# rotation -> (page w, page h, expected surface origin of page (0,0),
#              expected surface point for page (37,211))
EXPECT = {
    0: (800, 480, (0, 0), (37, 211)),
    1: (480, 800, (799, 0), (799 - 211, 37)),
    3: (480, 800, (0, 479), (211, 479 - 37)),
}

checks = 0
failures = []


def check(name, got, want):
    global checks
    checks += 1
    if got != want:
        failures.append(f"{name}: got {got!r}, want {want!r}")


def main():
    tmp = tempfile.mkdtemp()
    exe = os.path.join(tmp, "rot_probe")
    cmd = ["gcc", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-o", exe, *SOURCES]
    cmd += [f"-I{i}" for i in INCLUDES] + ["-lm"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print("BUILD FAILED\n" + r.stdout + r.stderr)
        sys.exit(1)

    out = subprocess.run([exe], capture_output=True, text=True).stdout
    if "-v" in sys.argv:
        print(out)

    rec = {}
    for line in out.splitlines():
        p = line.split("|")
        if len(p) == 4 and p[0] in ("page", "cover"):
            rec[(p[0], int(p[1]))] = tuple(int(x) for x in p[2:])
        elif len(p) == 6 and p[0] == "origin":
            rec[("origin", int(p[1]))] = tuple(int(x) for x in p[4:])
        elif len(p) == 6 and p[0] in ("map", "unmap"):
            rec[(p[0], int(p[1]))] = tuple(int(x) for x in p[2:])

    for rot, (pw, ph, origin, probe) in EXPECT.items():
        check(f"rot {rot} page width", rec[("page", rot)][0], pw)
        check(f"rot {rot} page height", rec[("page", rot)][1], ph)
        got = rec[("cover", rot)]
        check(f"rot {rot} page covers the panel once", got[0], got[1])
        check(f"rot {rot} page origin lands", rec[("origin", rot)], origin)
        got_map = rec[("map", rot)]
        check(f"rot {rot} page ({got_map[0]},{got_map[1]}) lands at", got_map[2:], probe)
        got_un = rec[("unmap", rot)]
        check(f"rot {rot} unmap inverts the mapping", got_un[2:], (37, 211))

    if failures:
        print(f"{len(failures)} of {checks} checks FAILED")
        for f in failures:
            print("  -", f)
        sys.exit(1)
    print(f"ok: {checks} checks passed")


if __name__ == "__main__":
    main()
