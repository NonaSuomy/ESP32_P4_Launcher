#!/usr/bin/env python3
"""
Builds the ESP32-C6 Wi-Fi chip firmware (esp_hosted "network_adapter") that matches a board's launcher,
from the esp_hosted copy the launcher build downloaded, so both sides run the same version.

    python tools/build_c6_fw.py [--board waveshare_p4_rpi_dsi]      (in the ESP-IDF environment: tools/idf_env.ps1)

The launcher's own extension goes in: c6_ext/ (ESP-NOW for apps, the ESPN interface), so the image's
version is the esp_hosted version + "-lx<n>" (n = LXEN_EXT_VERSION, components/lx_net/include/lx_espnow_proto.h).

Result: build/c6_fw/c6_<version>-lx<n>.bin. Settings > Update installs it from /sd/update/c6.bin, and
tools/make_release.py adds it to the release for every board whose launcher speaks that version.
The board's launcher must have been configured last (idf.py ... reconfigure), so
launcher/managed_components holds its esp_hosted.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOSTED = os.path.join(ROOT, "launcher", "managed_components", "espressif__esp_hosted")
OUT = os.path.join(ROOT, "build", "c6_fw")
EXT = os.path.join(ROOT, "c6_ext")
PROTO = os.path.join(ROOT, "components", "lx_net", "include", "lx_espnow_proto.h")


def ext_version():
    """The launcher extension's version (LXEN_EXT_VERSION)"""
    return int(re.search(r"#define\s+LXEN_EXT_VERSION\s+(\d+)", open(PROTO).read()).group(1))


# A launcher on esp_hosted 3.x keeps installing the C6 firmware built on this 2.x version (3.x hosts speak
# to 2.x co-processors; the extension in c6_ext/ is written for 2.12). Same value: LX_C6_FW_VERSION,
# components/lx_net/CMakeLists.txt.
C6_FW_FOR_3X = "2.12.13"


def c6_version(hosted):
    """The firmware version a launcher speaking esp_hosted <hosted> installs, e.g. "2.12.13-lx1" """
    return f"{hosted}-lx{ext_version()}"


def add_extension(work):
    """c6_ext/*.c + the protocol header into the slave's main component, started from app_main"""
    main = os.path.join(work, "main")
    srcs = []
    for f in sorted(os.listdir(EXT)):
        if f.endswith((".c", ".h")):
            shutil.copyfile(os.path.join(EXT, f), os.path.join(main, f))
            if f.endswith(".c"):
                srcs.append(f)
    shutil.copyfile(PROTO, os.path.join(main, os.path.basename(PROTO)))
    cm = os.path.join(main, "CMakeLists.txt")
    text = open(cm).read()
    anchor = '\t"esp_hosted_coprocessor.c"\n'
    if anchor not in text:
        raise SystemExit("slave/main/CMakeLists.txt changed: can't add the launcher extension")
    text = text.replace(anchor, anchor + "".join(f'\t"{s}"\n' for s in srcs), 1)
    open(cm, "w").write(text)
    cp = os.path.join(main, "esp_hosted_coprocessor.c")
    text = open(cp).read()
    anchor = "\tesp_hosted_coprocessor_init();\n"
    if text.count(anchor) != 1:
        raise SystemExit("slave/main/esp_hosted_coprocessor.c changed: can't start the launcher extension")
    text = text.replace(anchor, anchor + "\t{ extern void lx_espnow_c6_init(void); lx_espnow_c6_init(); }  /* launcher */\n")
    open(cp, "w").write(text)
    # esp_hosted 2.x sets PROJECT_VER from its version header: the image's version gets the suffix there
    pc = os.path.join(work, "CMakeLists.txt")
    text = open(pc).read()
    anchor = 'set(PROJECT_VER "${PROJECT_VERSION_MAJOR_1}.${PROJECT_VERSION_MINOR_1}.${PROJECT_VERSION_PATCH_1}")'
    if anchor in text:
        text = text.replace(anchor, anchor[:-2] + f'-lx{ext_version()}")')
        open(pc, "w").write(text)


def pinned_version(board):
    """esp_hosted version a board pins in its idf_component.yml ("x.y.z" or a version: line below it)"""
    text = open(os.path.join(ROOT, "boards", board, "board", "idf_component.yml")).read()
    m = re.search(r'espressif/esp_hosted:\s*(?:\n\s*version:\s*)?"?([0-9]+[.][0-9.]+)', text)
    return m.group(1) if m else None


def c6_hosted_version(board):
    """esp_hosted version of the C6 firmware a board's launcher installs (None: no esp_hosted)"""
    v = pinned_version(board)
    return C6_FW_FOR_3X if v and int(v.split(".")[0]) >= 3 else v


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", default="waveshare_p4_rpi_dsi")   # retired, still pins 2.12.13 (the 3.x boards keep that C6 firmware)
    args = ap.parse_args()
    want = c6_hosted_version(args.board)
    if not want:
        raise SystemExit(f"{args.board} doesn't use esp_hosted")
    have = None
    if os.path.isfile(os.path.join(HOSTED, "idf_component.yml")):
        have = re.search(r"^version:\s*([0-9.]+)", open(os.path.join(HOSTED, "idf_component.yml")).read(), re.M).group(1)
    if have != want:
        if want != pinned_version(args.board):      # a 3.x board: its C6 firmware is built from a 2.x copy
            raise SystemExit(f"{args.board} installs the C6 firmware on esp_hosted {want}; launcher/managed_components "
                             f"has {have}: configure a board that pins {want} first (e.g. waveshare_p4_rpi_dsi) and use --board with it")
        raise SystemExit(f"launcher/managed_components has esp_hosted {have}, {args.board} pins {want}: "
                         f"configure that board first (idf.py -B build_{args.board} -DLX_BOARD={args.board} reconfigure)")

    work = os.path.join(OUT, f"slave_{want}")
    if os.path.isdir(work):
        shutil.rmtree(work)
    shutil.copytree(os.path.join(HOSTED, "slave"), work)
    add_extension(work)
    full = c6_version(want)
    # The image's own version (esp_app_desc_t) is what the launcher checks before installing it;
    # esp_hosted 2.0 doesn't set it from its version file
    with open(os.path.join(work, "version.txt"), "w") as f:
        f.write(full + "\n")
    idf = shutil.which("idf.py") or shutil.which("idf.py.exe")
    cmd = [idf] if idf else [sys.executable, os.path.join(os.environ.get("IDF_PATH", ""), "tools", "idf.py")]
    subprocess.run(cmd + ["set-target", "esp32c6"], cwd=work, check=True)
    subprocess.run(cmd + ["build"], cwd=work, check=True)

    image = os.path.join(work, "build", "network_adapter.bin")
    data = open(image, "rb").read(400)
    version = data[48:80].split(b"\0")[0].decode()
    if data[0] != 0xE9 or (data[12] | data[13] << 8) != 13 or version != full:
        raise SystemExit(f"unexpected image: version {version!r}")
    dest = os.path.join(OUT, f"c6_{full}.bin")
    shutil.copyfile(image, dest)
    print(f"{dest}: {os.path.getsize(dest):,} bytes, esp_hosted {want} + launcher extension for the ESP32-C6")


if __name__ == "__main__":
    main()
