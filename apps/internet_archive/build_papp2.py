#!/usr/bin/env python3
"""Build Internet Archive as a standalone native PAPP2 app."""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

APP_DIR = Path(__file__).resolve().parent
P4_ROOT = Path.home() / "code/ESP32_P4_Launcher"
PAX_ROOT = Path.home() / "code/pax/pax-modules"
PAX_ESPHOME = Path.home() / "code/pax/pax-esphome"
UI_DIR = APP_DIR / "ui"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, default=P4_ROOT / "papp-sdk")
    parser.add_argument("--abi", type=Path, default=P4_ROOT / "components/papp_abi/include")
    parser.add_argument("--lvgl-dir", type=Path,
                        default=Path.home() / "code/pax/pax-modules/.cache/lvgl-85aa60d18b3d")
    parser.add_argument("--pax-modules", type=Path, default=PAX_ROOT)
    parser.add_argument("--pax-esphome", type=Path, default=PAX_ESPHOME)
    parser.add_argument("--out", type=Path, default=APP_DIR / "build/internet_archive.papp")
    parser.add_argument("--build-dir", type=Path, default=APP_DIR / "build/obj")
    parser.add_argument("--jobs", type=int, default=8)
    args = parser.parse_args()
    sdk, abi, lvgl = args.sdk.resolve(), args.abi.resolve(), args.lvgl_dir.resolve()
    pax_modules, pax_esphome = args.pax_modules.resolve(), args.pax_esphome.resolve()
    if not (sdk / "tools/papp_build.py").is_file(): parser.error(f"PAPP2 SDK missing at {sdk}")
    if not (abi / "papp_abi.h").is_file(): parser.error(f"PAPP2 ABI header missing at {abi}")
    if not (lvgl / "src/lvgl.h").is_file(): parser.error(f"Pinned LVGL source missing at {lvgl}")

    sources = [UI_DIR / "main.c", APP_DIR / "native/papp2_main.c", UI_DIR / "iso9660_extract.c"]
    sources.extend(c for c in sorted((lvgl / "src").rglob("*.c"))
                   if c.relative_to(lvgl / "src").parts[0] != "drivers")
    sys.path.insert(0, str(sdk / "tools"))
    from papp_build import build
    elf, _ = build(
        "internet-archive", [str(p) for p in sources],
        includes=[str(abi), str(sdk / "include"), str(pax_esphome / "components/pax_loader"),
                  str(pax_modules / "esphome/components/pax_loader"), str(UI_DIR),
                  str(lvgl), str(lvgl / "src")],
        libc=True, out_dir=str(args.build_dir.resolve()), version_dir=str(APP_DIR / "native"),
        extra_cflags=["-Wno-cpp"],
        app_cflags=["-O2", "-DPAPP_APP_SIDE=1", "-DPAX_APP_SIDE=1",
                    "-DINTERNET_ARCHIVE_STANDALONE=1",
                    "-DLAUNCHER_UI_PAPP2_NATIVE=1",
                    '-DPAPP_APP_ID="tool.internet_archive"',
                    '-DPAPP_APP_NAME="Internet Archive"',
                    "-DLV_CONF_INCLUDE_SIMPLE=1", "-Wno-unused-function",
                    "-Wno-unused-variable", "-Wno-sign-compare"],
        jobs=args.jobs)
    sys.path.insert(0, str(pax_modules / "tools"))
    import papp2_pack
    image = papp2_pack.build_image(elf)
    output = args.out.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(papp2_pack.serialize(image))
    print(f"Native PAPP2 Internet Archive: {output} ({output.stat().st_size:,} bytes)")
    print(f"manifest: {image.manifest}; imports: {image.imports_count}; relocs: {len(image.relocs)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
