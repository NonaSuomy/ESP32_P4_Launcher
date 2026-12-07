# WonderSwan

WonderSwan and WonderSwan Color emulator built as a native PAPP2 app using
P4 Launcher APIs for ROM selection, display, input, and audio.

## Build

From the repository root:

```sh
python apps/ws/build.py
```

This writes `build/apps/ws/ws.papp`.

## ROMs

Place `.ws` or `.wsc` ROMs under `/sd/roms/ws/`. The app opens the launcher's
file picker when started. ROMs are not included.

## Controls

- D-pad: WonderSwan directional controls
- A / B: game buttons
- Start / Select: console buttons
- X: pause menu; choose **EXIT GAME** to return to P4 Launcher
- Y: launcher volume control
- L3: return to P4 Launcher

## Source and license

The PAPP2 core is an adaptation of Oswan revision 71 (dated 2009-10-30),
whose source and GPL-2.0 license are available from
[alekmaul/oswan](https://github.com/alekmaul/oswan). The CPU files are
synchronized with Gameblabla's Oswan fork at commit
`efea1326dc4f0477a6a7b704f7f7f6f5a1cc6f33`. See [`core/UPSTREAM.md`](core/UPSTREAM.md)
for source and license provenance; the GPL-2.0 text is included at
[`core/COPYING`](core/COPYING).

The NEC V30MZ source retains its attribution to Bryan McPhail and the other
authors named in its header. Gameblabla's README credits NomadSwan, Alekmaul,
and Mednafen contributors. This app does not include the upstream minizip
directory or its separate zlib-licensed code.

The attribution condition for the Bryan McPhail V30MZ code is preserved. The
[Mednafen copyright record](https://sources.debian.org/src/mednafen/1.32.1%2Bdfsg-2/debian/copyright/)
records commercial and non-commercial use with credit to McPhail.
