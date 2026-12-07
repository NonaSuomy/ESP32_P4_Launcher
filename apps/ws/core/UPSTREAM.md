# WonderSwan core provenance

- The PAPP2 port is adapted from Oswan revision 71 (source headers date it
  2009-10-30). The source project is [alekmaul/oswan](https://github.com/alekmaul/oswan),
  distributed under GPL-2.0. Its license text is included as `COPYING`.
- `cpu/` is synchronized with [gameblabla/oswan](https://github.com/gameblabla/oswan)
  at commit `efea1326dc4f0477a6a7b704f7f7f6f5a1cc6f33` (the `rs90` branch).
  That repository also declares GPL-2.0 and ships the same GPL-2.0 text.
- The PAPP2 frontend, direct ROM-memory mapping, and launcher display/audio/input
  adapters are local port changes. The Gameblabla source tree's minizip code is
  not included, so its separate zlib license does not apply to this app.
- The NEC V30MZ CPU source retains the upstream authorship comments, including
  Bryan McPhail, toshi, and dox. Gameblabla's README additionally credits
  NomadSwan, Alekmaul, and Mednafen contributors. The author credits remain in
  the source and app README. The Debian copyright record for Mednafen's V30MZ
  source identifies Bryan McPhail and records commercial and non-commercial
  use with credit: <https://sources.debian.org/src/mednafen/1.32.1%2Bdfsg-2/debian/copyright/>.

The `COPYING` file contains the full GPL-2.0 text required for redistribution.
