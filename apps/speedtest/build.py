#!/usr/bin/env python3
"""Build the native PAPP2 Ookla-compatible network speed test."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "papp-sdk", "tools"))
import papp_build  # noqa: E402

COMMON = os.path.join(ROOT, "apps", "education", "common")
UI_SRC = os.path.join(ROOT, "papp-sdk", "src", "ui", "ui.c")
papp_build.build(
    "speedtest",
    [os.path.join(HERE, "main.c"), UI_SRC],
    libc=True,
    includes=[COMMON],
    out_dir=os.path.join(ROOT, "build", "apps", "speedtest"),
)
