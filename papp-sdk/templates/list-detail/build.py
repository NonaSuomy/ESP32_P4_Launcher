#!/usr/bin/env python3
"""List-detail template: a scrolling list and a detail pane.

    python papp-sdk/templates/tool/build.py     -> build/apps/tool/tool.papp

Copy the folder into apps/ to make it yours; this build script works from either place because it
finds the SDK relative to its own location.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "papp-sdk", "tools"))
import papp_build  # noqa: E402

UI_SRC = os.path.join(ROOT, "papp-sdk", "src", "ui", "ui.c")
papp_build.build("list-detail", [os.path.join(HERE, "main.c"), UI_SRC], libc=True)
