#!/usr/bin/env python3
"""Unpack the pinned esp_hosted 3.x package into third_party/espressif__esp_hosted (not in git).

Why: the component manager can't unpack esp_hosted 3.x on Windows (its examples have paths over 260
characters), so boards on 3.x point their idf_component.yml at this copy with override_path. The copy
leaves out examples (but the BT host stack adapter), tests and docs. launcher/CMakeLists.txt runs this before configuring; it does
nothing when the right version is already there.

Then the patches in third_party/esp_hosted_patches/*.patch are applied in name order (git apply). The stamp holds the
version and a hash of the patches, so a changed patch set unpacks the package again (the zip is kept in
third_party/.esp_hosted_cache, so that needs no download).
"""
import hashlib
import io
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile

VERSION = "3.1.0"
URL = f"https://components-file.espressif.com/components/espressif/esp_hosted/{VERSION}/espressif__esp_hosted-v{VERSION}.zip"
SHA256 = "6879c4babc9c1b8888dec9a019c497980f660395950cbb0a342f95d1cbc591f0"

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEST = os.path.join(ROOT, "third_party", "espressif__esp_hosted")
STAMP = os.path.join(DEST, ".lx_version")
PATCHES = os.path.join(ROOT, "third_party", "esp_hosted_patches")
CACHE = os.path.join(ROOT, "third_party", ".esp_hosted_cache", f"espressif__esp_hosted-v{VERSION}.zip")
SKIP_TOP = ("examples/", "tests/", "docs/")


def wanted(name: str) -> bool:
    if name.startswith("examples/common_components/esp_hosted_bt_host_stack/"):
        return True                                  # BT adapter: the host build includes its header
    return not name.startswith(SKIP_TOP) and "/test/" not in name and "/tests/" not in name


def patch_files() -> list:
    if not os.path.isdir(PATCHES):
        return []
    return sorted(os.path.join(PATCHES, f) for f in os.listdir(PATCHES) if f.endswith(".patch"))


def stamp_text(patches: list) -> str:
    h = hashlib.sha256()
    for p in patches:
        h.update(os.path.basename(p).encode() + b"\0" + open(p, "rb").read())
    return VERSION + (" patches " + h.hexdigest()[:16] if patches else "")


def package() -> bytes:
    if os.path.exists(CACHE):
        data = open(CACHE, "rb").read()
        if hashlib.sha256(data).hexdigest() == SHA256:
            return data
    print(f"fetch_esp_hosted: downloading esp_hosted {VERSION}")
    data = urllib.request.urlopen(URL, timeout=120).read()
    got = hashlib.sha256(data).hexdigest()
    if got != SHA256:
        raise RuntimeError(f"checksum mismatch ({got})")
    os.makedirs(os.path.dirname(CACHE), exist_ok=True)
    with open(CACHE, "wb") as f:
        f.write(data)
    return data


def main() -> int:
    patches = patch_files()
    want = stamp_text(patches)
    if os.path.exists(STAMP) and open(STAMP).read().strip() == want:
        return 0
    try:
        data = package()
    except Exception as e:
        print(f"fetch_esp_hosted: {e}", file=sys.stderr)
        return 1
    if os.path.exists(DEST):                     # empty it (the folder itself may be a shell's cwd)
        for e in os.listdir(DEST):
            p = os.path.join(DEST, e)
            shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
    z = zipfile.ZipFile(io.BytesIO(data))
    n = 0
    for info in z.infolist():
        if info.is_dir() or not wanted(info.filename):
            continue
        z.extract(info, DEST)
        n += 1
    # git apply on a plain folder: the ceiling keeps git from finding this repository above it
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=os.path.dirname(DEST))
    for p in patches:
        r = subprocess.run(["git", "apply", "--whitespace=nowarn", p], cwd=DEST, env=env,
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(f"fetch_esp_hosted: {os.path.basename(p)} does not apply:\n{r.stderr}", file=sys.stderr)
            return 1
    with open(STAMP, "w") as f:
        f.write(want + "\n")
    print(f"fetch_esp_hosted: {n} files in {os.path.relpath(DEST, ROOT)}, {len(patches)} patch(es)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
