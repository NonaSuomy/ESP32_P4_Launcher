#!/usr/bin/env python3
"""Build μedit as a native PAPP2 app with the repository's pinned LVGL."""
from __future__ import annotations

import os
import sys
from pathlib import Path

APP = Path(__file__).resolve().parent
ROOT = APP.parents[1]
SDK = ROOT / "papp-sdk"
sys.path.insert(0, str(SDK / "tools"))
import papp_build  # noqa: E402

sys.path.insert(0, str(ROOT / "apps" / "education"))
import edubuild  # noqa: E402


def main() -> int:
    kwargs = {
        "libc": True,
        "includes": [str(APP)],
        "app_cflags": ["-DPAPP_APP_SIDE=1", "-Wno-unused-function", "-Wno-unused-variable"],
        "out_dir": str(ROOT / "build" / "apps" / "muedit"),
        "icon_dir": str(APP),
        "version_dir": str(APP / "native"),
        "jobs": os.cpu_count() or 4,
    }
    sources = edubuild.lvgl([str(APP / "main.c")], kwargs)
    papp_build.build("muedit", sources, **kwargs)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
