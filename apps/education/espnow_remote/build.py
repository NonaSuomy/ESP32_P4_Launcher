#!/usr/bin/env python3
"""ESP-NOW Remote (education).
    python apps/education/espnow_remote/build.py  -> SDcard/apps/Education/espnow_remote/espnow_remote.papp"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import edubuild  # noqa: E402

edubuild.build("espnow_remote", ["main.c"], libc=True)
