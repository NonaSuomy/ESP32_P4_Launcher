#!/usr/bin/env python3
"""
Write a board id into a family launcher image (docs/MULTI_BOARD_PLAN.md).

A family image (-DLX_BOARD=p4v1_sdio ...) links several boards; at start-up it runs the one its app
descriptor's project_name names: "launcher_<id>", or plain "launcher" for guition_p4_43 (components/bsp/
bsp_dispatch.c). The update checks compare the same name, so each board gets its own copy of the image:

    python tools/board_image.py launcher/build_p4v1_sdio/launcher_p4v1_sdio.bin m5stack_tab5 out.bin

Only the 32-byte project_name changes; the image checksum and the appended SHA-256 are recomputed.
`--show IMAGE` prints the name an image carries.
"""
import argparse
import hashlib
import struct
import sys

APP_DESC_OFF = 24 + 8            # image header + first segment header: esp_app_desc_t starts the first segment
APP_DESC_MAGIC = 0xABCD5432
NAME_OFF = APP_DESC_OFF + 48     # magic, secure_version, reserv1[2], version[32], then project_name[32]
NAME_LEN = 32


def project_name_for(board_id):
    return "launcher" if board_id == "guition_p4_43" else "launcher_" + board_id


def check(img):
    if len(img) < 0x100 or img[0] != 0xE9:
        sys.exit("not an ESP app image")
    if struct.unpack_from("<I", img, APP_DESC_OFF)[0] != APP_DESC_MAGIC:
        sys.exit("no app descriptor at the start of the first segment")
    if img[23] != 1:
        sys.exit("image has no appended SHA-256 (hash_appended = 0): not handled")
    if hashlib.sha256(img[:-32]).digest() != img[-32:]:
        sys.exit("the image's SHA-256 doesn't match: damaged or not a plain app image")


def name_of(img):
    return img[NAME_OFF:NAME_OFF + NAME_LEN].split(b"\0", 1)[0].decode("ascii", "replace")


def patch(img, board_id):
    name = project_name_for(board_id).encode("ascii")
    if len(name) >= NAME_LEN:
        sys.exit(f"name too long for project_name: {name.decode()}")
    out = bytearray(img)
    old = bytes(out[NAME_OFF:NAME_OFF + NAME_LEN])
    new = name + b"\0" * (NAME_LEN - len(name))
    out[NAME_OFF:NAME_OFF + NAME_LEN] = new
    # The checksum byte (0xEF ^ every segment data byte) sits just before the SHA-256: correct it for the bytes changed
    x = 0
    for a, b in zip(old, new):
        x ^= a ^ b
    out[-33] ^= x
    out[-32:] = hashlib.sha256(bytes(out[:-32])).digest()
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("board", nargs="?")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--show", action="store_true", help="print the image's project_name")
    a = ap.parse_args()
    img = open(a.image, "rb").read()
    check(img)
    if a.show or not a.board:
        print(name_of(img))
        return
    if not a.out:
        sys.exit("give the output file")
    out = patch(img, a.board)
    check(out)
    open(a.out, "wb").write(out)
    print(f"{a.out}: {name_of(img)} -> {name_of(out)}")


if __name__ == "__main__":
    main()
