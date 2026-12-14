#!/usr/bin/env python3
"""Descent (ChocolateDescent, github.com/InsanityBringer/ChocolateDescent @ chocolate/UPSTREAM_COMMIT)
on the PAPP SDK. Data: /sd/roms/descent/descent.hog + descent.pig (Descent 1, PC 1.0 / 1.4 / 1.5).
Music: the .hmq songs with the game's FM banks on an OPL-style FM synth (p4_music.cpp).
    python apps/descent/build.py"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "papp-sdk", "tools"))
import papp_build  # noqa: E402

CD = os.path.join(HERE, "chocolate")
SHARED = ['2d/bitblt.cpp', '2d/bitmap.cpp', '2d/box.cpp', '2d/canvas.cpp', '2d/circle.cpp', '2d/disc.cpp',
          '2d/gpixel.cpp', '2d/gr.cpp', '2d/ibitblt.cpp', '2d/lbitblt.cpp', '2d/line.cpp', '2d/palette.cpp',
          '2d/pcx.cpp', '2d/pixel.cpp', '2d/poly.cpp', '2d/rect.cpp', '2d/rle.cpp', '2d/roller.cpp',
          '2d/scanline2d.cpp', '3d/clipper.cpp', '3d/draw.cpp', '3d/globvars.cpp', '3d/horizon.cpp',
          '3d/instance.cpp', '3d/interp.cpp', '3d/matrix.cpp', '3d/points.cpp', '3d/rod.cpp', '3d/setup.cpp',
          'cfile/cfile.cpp', 'fix/fix.cpp', 'fix/tables.cpp', 'iff/iff.cpp', 'main_shared/effects.cpp',
          'main_shared/songs.cpp', 'main_shared/texmerge.cpp', 'main_shared/text.cpp', 'mem/mem.cpp',
          'misc/args.cpp', 'misc/byteswap.cpp', 'misc/error.cpp', 'misc/hash.cpp', 'misc/parsarg.cpp',
          'misc/rand.cpp', 'platform/joy.cpp', 'platform/key.cpp', 'platform/mono.cpp', 'platform/mouse.cpp',
          'platform/platform_config.cpp', 'platform/platform_filesys.cpp', 'platform/s_midi.cpp',
          'platform/s_sequencer.cpp',
          'platform/fileutil.cpp', 'platform/strutil.cpp', 'vecmat/vecmat.cpp']
# left out: misc/stb_vorbis.c + main_shared/hqmusic.cpp (OGG/CD music), platform/timer.cpp (std::chrono):
# p4_sound.cpp / p4_system.cpp stand in. s_midi.cpp: only its HMP parser ([P4] leaves out the std::thread player)
D1 = ['ai', 'aipath', 'aistruct', 'automap', 'bm', 'bmread', 'cntrlcen', 'collide', 'config', 'controls',
      'credits', 'digi', 'dumpmine', 'endlevel', 'fireball', 'fuelcen', 'fvi', 'game', 'gamefont', 'gamemine',
      'gamesave', 'gameseg', 'gameseq', 'gauges', 'hostage', 'hud', 'inferno', 'joydefs', 'kconfig', 'kmatrix',
      'laser', 'lighting', 'menu', 'mglobal', 'mission', 'morph', 'multi', 'multibot', 'netmisc', 'network',
      'newdemo', 'newmenu', 'object', 'paging', 'physics', 'piggy', 'player', 'playsave', 'polyobj', 'powerup',
      'render', 'robot', 'scores', 'slew', 'state', 'switch', 'terrain', 'titles', 'vclip', 'vfx', 'wall',
      'weapon']
D1_SRCS = ['main_d1/%s.cpp' % n for n in D1] + ['2d/font.cpp', '2d/scale.cpp',
           'texmap/ntmap.cpp', 'texmap/scanline.cpp', 'texmap/tmapflat.cpp']
GLUE = ['p4_main.cpp', 'p4_video.cpp', 'p4_input.cpp', 'p4_sound.cpp', 'p4_music.cpp', 'p4_system.cpp']
CXX_RT = os.path.join(ROOT, "apps", "common", "odroid", "cxx_papp.c")

HOT = ['texmap/ntmap.cpp', 'texmap/scanline.cpp', 'texmap/tmapflat.cpp', '3d/clipper.cpp', '3d/draw.cpp',
       '3d/points.cpp', '3d/interp.cpp', 'main_d1/render.cpp', 'fix/fix.cpp', 'vecmat/vecmat.cpp', '2d/bitblt.cpp']
HOT_GLUE = ['p4_music.cpp']

srcs = [os.path.join(HERE, f) for f in GLUE] + [CXX_RT] + [os.path.join(CD, f) for f in SHARED + D1_SRCS]
cxx = ['-fno-exceptions', '-fno-rtti', '-fno-threadsafe-statics', '-std=gnu++17']
defs = ['-DBUILD_DESCENT1', '-DP4_DESCENT', '-DNDEBUG', '-DRELEASE']
quiet = ['-w']
per_file = {os.path.join(CD, f): ['-O2'] for f in HOT}
per_file.update({os.path.join(HERE, f): ['-O2'] for f in HOT_GLUE})
for s in srcs:
    if s.endswith('.cpp'):
        per_file.setdefault(s, []).extend(cxx)

papp_build.build('descent', srcs, includes=[CD, HERE], libc=True,
                 app_cflags=defs + quiet + ['-Os'],
                 per_file_cflags=per_file,
                 extra_ldflags=['-Wl,--wrap=fopen', '-Wl,--wrap=remove'],
                 extra_libs=['-lstdc++', '-lsupc++'],
                 out_dir=os.path.join(ROOT, "build", "apps", "descent"), icon_dir=HERE, version_dir=HERE)
