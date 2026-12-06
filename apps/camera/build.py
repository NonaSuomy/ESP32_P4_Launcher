#!/usr/bin/env python3
"""Camera app (CAM interface, launcher 0.39+), with the education apps' touch UI (edu_ui) at 1024x600.
    python apps/camera/build.py         -> build/apps/camera/camera.papp"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "papp-sdk", "tools"))
import papp_build  # noqa: E402

UI = os.path.join(HERE, "..", "education", "common")
papp_build.build("camera", [os.path.join(HERE, "main.c"), os.path.join(UI, "edu_ui.c")], libc=True,
                 includes=[UI], extra_cflags=["-DUI_W=1024", "-DUI_H=600"])
