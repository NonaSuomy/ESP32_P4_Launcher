#!/usr/bin/env python3
"""Build the Internet Archive native PAPP2 app with this repository's toolchain."""
from __future__ import annotations

import os
import sys
from pathlib import Path

APP = Path(__file__).resolve().parent
ROOT = APP.parents[1]
SDK = ROOT / "papp-sdk"
UI = APP / "ui"
NATIVE = APP / "native"

sys.path.insert(0, str(SDK / "tools"))
import papp_build  # noqa: E402

# Reuse the repository's pinned LVGL 9.2.2 from ESP-IDF managed components.
sys.path.insert(0, str(ROOT / "apps" / "education"))
import edubuild  # noqa: E402


def main() -> int:
    lvgl_dir = ROOT / "launcher" / "managed_components" / "lvgl__lvgl"
    if not (lvgl_dir / "src" / "lvgl.h").is_file():
        raise SystemExit("LVGL is not installed; run `idf.py reconfigure` in launcher/ first")

    includes = [
        str(ROOT / "components" / "papp_abi" / "include"),
        str(SDK / "include"),
        str(UI / "include"),
        str(UI),
        str(APP),
    ]
    flags = [
        "-DPAPP_APP_SIDE=1",
        "-DPAX_APP_SIDE=1",
        "-DINTERNET_ARCHIVE_STANDALONE=1",
        '-DPAPP_APP_ID="tool.internet_archive"',
        '-DPAPP_APP_NAME="Internet Archive"',
        "-Wno-unused-function",
        "-Wno-unused-variable",
        "-Wno-sign-compare",
    ]
    options = {
        "libc": True,
        "includes": includes,
        "app_cflags": flags,
        "extra_cflags": ["-Wno-cpp"],
        "out_dir": str(ROOT / "build" / "apps" / "internet_archive"),
        "version_dir": str(NATIVE),
        "icon_dir": str(APP),
        "jobs": os.cpu_count() or 4,
    }
    sources = [
        str(NATIVE / "papp2_main.c"),
        str(UI / "main.c"),
        str(UI / "iso9660_extract.c"),
    ]
    sources = edubuild.lvgl(sources, options)
    papp_build.build("internet_archive", sources, **options)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
