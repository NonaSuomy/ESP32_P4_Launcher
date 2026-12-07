#!/usr/bin/env python3
"""Build the standalone Recipe PAPP2 with the P4 Launcher's pinned SDK."""
from __future__ import annotations

import json
import os
import sys
from pathlib import Path

APP = Path(__file__).resolve().parent
ROOT = APP.parents[1]
SRC = APP / "src"
SDK = ROOT / "papp-sdk"
BUILD = ROOT / "build" / "community" / "recipe"
GENERATED = BUILD / "generated"

sys.path.insert(0, str(SDK / "tools"))
import papp_build  # noqa: E402

sys.path.insert(0, str(ROOT / "apps" / "education"))
import edubuild  # noqa: E402


def c_string(value: str) -> str:
    return '"' + "".join(f"\\{byte:03o}" for byte in value.encode("utf-8")) + '"'


def generate_builtin_catalog() -> None:
    recipes = []
    for path in sorted((APP / "recipes").glob("*.json")):
        document = json.loads(path.read_text(encoding="utf-8"))
        app_id = document.get("app")
        title = document.get("title")
        if not isinstance(app_id, str) or not app_id or not isinstance(title, str) or not title:
            raise SystemExit(f"{path}: recipe must have app and title fields")
        if any(existing[0] == app_id for existing in recipes):
            raise SystemExit(f"{path}: duplicate recipe id {app_id}")
        # The community catalog uses app metadata at the JSON root. The legacy
        # extraction engine consumes the recipe body under `extract`; generate
        # that documented launch format when serializing a selected recipe.
        extract_keys = ("version", "archive_dir", "folders", "instructions", "media")
        extraction = {key: document[key] for key in extract_keys if key in document}
        if not all(key in extraction for key in ("version", "archive_dir", "instructions", "media")):
            raise SystemExit(f"{path}: recipe is missing extraction fields")
        launch_recipe = json.dumps(
            {"title": title, "extract": extraction},
            ensure_ascii=False,
            separators=(",", ":"),
        )
        recipes.append((app_id, title, launch_recipe))
    if not recipes:
        raise SystemExit("No built-in recipes found")

    GENERATED.mkdir(parents=True, exist_ok=True)
    lines = [
        "/* Generated recipe catalog. Regenerated from community/recipe/recipes by build.py. */",
        "#pragma once",
        "#include <stddef.h>",
        "typedef struct { const char *id; const char *title; const char *json; size_t json_size; } recipe_builtin_t;",
    ]
    for index, (_, _, data) in enumerate(recipes):
        lines.append(f"static const char recipe_json_{index}[] = {c_string(data)};")
    lines.append("static const recipe_builtin_t s_builtin_recipes[] = {")
    for index, (app_id, title, data) in enumerate(recipes):
        lines.append(f"    {{{c_string(app_id)}, {c_string(title)}, recipe_json_{index}, sizeof(recipe_json_{index}) - 1}},")
    lines.append("};")
    lines.append("#define RECIPE_BUILTIN_COUNT (sizeof(s_builtin_recipes) / sizeof(s_builtin_recipes[0]))")
    (GENERATED / "builtin_recipe_catalog.h").write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> int:
    lvgl_dir = ROOT / "launcher" / "managed_components" / "lvgl__lvgl"
    if not (lvgl_dir / "src" / "lvgl.h").is_file():
        raise SystemExit("LVGL is not installed; run `idf.py reconfigure` in launcher/ first")
    generate_builtin_catalog()

    miniz = APP / "miniz"
    sources = [
        SRC / "native" / "papp2_main.cpp",
        SRC / "main.c",
        APP / "launcher_ui" / "iso9660_extract.c",
        miniz / "miniz.c",
        miniz / "miniz_tdef.c",
        miniz / "miniz_tinfl.c",
        miniz / "miniz_zip.c",
    ]
    includes = [str(ROOT / "components" / "papp_abi" / "include"),
                str(SDK / "include"), str(SRC), str(SRC / "native"),
                str(APP), str(APP / "launcher_ui"), str(miniz), str(GENERATED)]
    flags = ["-DPAPP_APP_SIDE=1", "-DPAPP2_NATIVE=1", "-DLV_CONF_INCLUDE_SIMPLE=1",
             "-DMINIZ_NO_TIME=1", "-Wno-unused-function", "-Wno-unused-variable",
             "-Wno-sign-compare", "-Wno-missing-field-initializers"]
    cpp_flags = ["-std=gnu++17", "-D_Static_assert=static_assert", "-fno-exceptions",
                 "-fno-rtti", "-fno-threadsafe-statics", "-fno-use-cxa-atexit",
                 "-fno-unwind-tables", "-fno-asynchronous-unwind-tables"]
    cpp_source = str(SRC / "native" / "papp2_main.cpp")
    options = {
        "libc": True,
        "includes": includes,
        "app_cflags": flags,
        "extra_cflags": ["-Wno-cpp"],
        "per_file_cflags": {cpp_source: cpp_flags},
        "out_dir": str(BUILD),
        "version_dir": str(APP),
        "icon_dir": str(APP),
        "jobs": os.cpu_count() or 4,
    }
    sources = edubuild.lvgl([str(path) for path in sources], options)
    papp_build.build("recipe", [str(path) for path in sources], **options)
    output = BUILD / "recipe.papp"
    target = APP / "recipe.papp"
    target.write_bytes(output.read_bytes())
    print(f"Recipe PAPP2: {target} ({target.stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
