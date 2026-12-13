#!/usr/bin/env python3
"""hello-ui — build the UI template.

    python papp-sdk/templates/hello-ui/build.py
        -> build/apps/hello-ui/hello-ui.papp

Copy this folder to your own repo, change the id in PAPP_MANIFEST and the name here,
and build against the SDK.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SDK = os.path.dirname(os.path.dirname(HERE))          # papp-sdk/
sys.path.insert(0, os.path.join(SDK, "tools"))

import papp_build  # noqa: E402

papp_build.build(
    "hello-ui",
    [os.path.join(HERE, "main.c"), os.path.join(SDK, "src", "ui", "ui.c")],
    libc=True,
)
