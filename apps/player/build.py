#!/usr/bin/env python3
"""Media Player (CODC v2 demuxer, launcher 0.40+), with the education apps' touch UI (edu_ui) at 1024x600.
    python apps/player/build.py         -> build/apps/player/player.papp"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "papp-sdk", "tools"))
import papp_build  # noqa: E402

UI = os.path.join(HERE, "..", "education", "common")
papp_build.build("player", [os.path.join(HERE, "main.c"), os.path.join(HERE, "cd_audio.c"),
                             os.path.join(HERE, "cd_data.c"),
                             os.path.join(HERE, "musicbrainz.c"),
                             os.path.join(UI, "edu_ui.c")], libc=True,
                 includes=[UI], extra_cflags=["-DUI_W=1024", "-DUI_H=600"])
