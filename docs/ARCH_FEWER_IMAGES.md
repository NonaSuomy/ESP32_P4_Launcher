# Fewer launcher images: architecture options

Status: **discussion, nothing decided or built** (written 2026-12-04, launcher 0.40.1).
Pick from here when deciding whether to move to a new architecture. ROADMAP.md links here (Platform).

## The problem

Today every board is its own build: `idf.py -DLX_BOARD=<id>` compiles `boards/<id>/board` (the BSP behind
`components/bsp/include/bsp.h`, about 48 functions) together with `boards/<id>/sdkconfig.board`. A release is
7 images, every change is built 7 times, and a new board means a new image in every future release.

The goal: one launcher, the same for every board, with only a small per-board part that is set up once.

What really differs per board today (from the `sdkconfig.board` files and `boards/*/board`):

| Difference | Where it lives now | Movable to runtime? |
|---|---|---|
| Chip generation v1.x / v3.x | `CONFIG_ESP32P4_SELECTS_REV_LESS_V3`, bootloader, PIE encodings | **No**: two images stay |
| Panel, touch, codec, buttons, backlight, expanders, power sequencing | board C code (~5,500 lines for all boards) | Yes (as code, see below) |
| Pins (LCD reset, SD, I2C, amp, app GPIO mask ...) | `board_pins.h` | Yes (data) |
| C6 link: SDIO vs SPI full duplex, its pins, reset polarity, queue sizes | esp_hosted Kconfig | Only by building both links in (esp_hosted patch or wrapper) |
| Flash mode (QIO on Elecrow, DIO on the Guitions) and size | bootloader image header | Yes: the flashing tool patches the header (`esptool --flash_mode/--flash_size`); size also picks the partition table |
| DevLink transport (UART on Elecrow, USB-Serial-JTAG elsewhere) | `CONFIG_LX_DEVLINK_UART` | Yes, with both built in |
| Camera sensor (SC202CS, SC2336) | esp_video Kconfig | Yes: build all in, they are found by chip ID |
| Wi-Fi buffer tuning, brownout level | sdkconfig | Mostly: one shared value or set at runtime |
| Bluetooth stack | Bluedroid on every board now | Keep it so; NimBLE would need its own image |
| Ethernet PHY (IP101) | `components/eth_ip101` + weak defaults | Yes |

So whatever the architecture, the target is **two launcher images** (v1.x and v3.x chips), and the work
listed under "Common groundwork" below is needed by every option.

---

## Option 1: config sector + drivers on the SD card (first proposal)

**Idea:** two images (v1.x, v3.x). A config sector in flash holds the board's description (LCD type, SDIO
pinout ...). Drivers per interface live on the SD card and are loaded when needed. A Python app with many
pre-defined boards lets the user describe his board and flashes the full image plus the config sector once.

**Feedback**
- **Board quirks are code, not data.** Pins and LCD timings cover most of a board, but not: the Tab5's power
  rails through two PI4IOE5V6408 expanders, the Waveshare ATTINY88 power/backlight, Elecrow's scan direction
  GPIOs, the 7" "New Panel" detection that changes the JD9165 table and moves the amp pin, the C6 reset
  polarity. Describing all of it as data turns the config sector into a scripting language.
- **Chicken and egg.** The SD driver can't come from the card, and the display shouldn't: a missing or
  corrupt card would give a black screen with no message, the worst failure for a new user. Keep at least
  the board code and the display driver in flash; the card holds optional extras.
- **Driver ABI.** Drivers calling ESP-IDF directly (structs, `esp_lcd_*`) break with every IDF upgrade. They
  need the launcher's own versioned import table, like apps ("apps never include IDF headers").
- **Version skew.** A launcher OTA and the driver files on the card must match; after a rollback an old
  launcher meets newer drivers. Each driver states the interface versions it supports; the launcher refuses others.
- **Interrupts**: see [Interrupt-driven devices](#interrupt-driven-devices).
- **Config sector placement.** "The last sector" moves with flash size (16 / 32 MB), and the 4.3" v3 shows
  fixed addresses can be bad flash (bad sector 0x67000, remapped table). Use a named partition (`boardcfg`),
  with magic, version, CRC and TLV fields so old launchers skip unknown ones. `erase_flash` wipes it: the
  tool reads and backs it up first; OTA never touches it.
- **Detect first, configure second.** Much can be probed: I2C scans (touch, expanders, codec), the DSI panel
  ID, the C6 answering (the 7" New Panel detection already works this way). The config then becomes
  "board family + overrides" that most users never edit.
- **The tool.** Most users flash with the ESP Tool web page, not Python. A WebSerial page (esptool-js) with
  the board picker reaches more people; keep the Python tool for developers. Tasmota "templates" (one
  firmware, a board as a small shared JSON) are a good precedent.
- **Trust.** A driver from the card runs with full rights. Fine for a hobby device; say so in the docs.

## Option 2: per-board base + common launcher on top (second proposal)

**Idea:** a base launcher per board holds the basic functionality and initializes what the board needs. On
top of it, also in flash, the "launcher", the same on every board: all development happens there and it is
updated as today. The base is flashed once per board.

Only one program runs after the bootloader; the other layer must be loaded by it (relocatable, like a .papp
module). So the key decision is **which layer holds ESP-IDF**.

**2a: base = the IDF program, launcher loaded on top.** The launcher uses lwIP, mbedTLS, Bluedroid,
esp_hosted, LVGL, fatfs, TinyUSB, esp_video and the codecs. The base would have to export all of that, so
it becomes nearly everything, and a new IDF / esp_hosted / Bluetooth fix means reflashing the base on every
board: the per-board work comes back. **Not recommended.**

**2b: launcher = the IDF program, base = small board layer in its own flash partition (recommended form).**
- The base holds only board code: the `bsp.h` implementation, panel init tables, power sequencing, panel
  detection, expanders, backlight. 100-300 KB.
- It exports the BSP contract as a versioned function table, and imports a small set of helpers from the
  launcher (I2C, GPIO, DSI commands, delays, logging).
- The launcher copies the partition into PSRAM at boot and relocates it with the existing module loader
  (`lx_module_load`, as the H.264 codec module); executing in place from flash is possible but harder.
- IDF and all development stay in the common part.

**Points to settle**
1. The build-time choices in the table above (C6 link, flash mode, DevLink transport, sensors) are compiled
   into the launcher, so the base can't change them: the launcher builds all variants in and asks the base.
2. Interface rules as for apps: append only, version bumps. A new launcher runs on an old base (use the
   existing `BSP_CAP_*` flags); an old launcher after a rollback refuses a too-new base.
3. Updating the base: the launcher can rewrite its partition during a normal update. Keep two slots (A/B)
   with a CRC: a bad base is a board that doesn't boot. The flashing tool writes it the first time.
4. Option 1's custom-board idea fits as a **generic base** that reads the `boardcfg` partition; the
   pre-defined boards ship their own base, so quirks stay code.
5. Migration: a partition-table change on every board, like the 0.38 move (`components/lx_update/lx_layout.c`).
   Space on 16 MB: two 6.5 MB launcher slots + 2 x 512 KB base + NVS fits; it must also fit the 4.3" v3's
   remapped table.
6. Crash reports: a crash inside the base needs that board's base ELF. The base reports name, version and
   build ID in DevLink `info`; `papp_dev.py crash` fetches the matching ELF.
7. Testing becomes "1 launcher x N bases": each release checked against every base in use.

## Option 3 (Claude's own idea): one image per chip with every board built in

**Idea:** don't split anything into a loadable layer yet. Build all board BSPs into each of the two
images and pick one at boot. This is how a Linux kernel carries many board files and picks one by device tree.

- **Size is not the problem.** All board code together is ~5,500 lines; the launcher slots are 6.5 MB. Each
  BSP becomes a `const bsp_ops_t` table instead of global `bsp_*` symbols (rename per board, or one
  `board_<id>.c` per board that fills the table; `bsp_optional.c` weak defaults become table defaults).
- **Selection at boot**, in order: the `boardcfg` partition if present (written by the flashing tool or by
  Settings), else probing (chip rev, I2C addresses, DSI panel ID, Tab5 expanders at their addresses, C6 on
  SDIO vs SPI), else a "pick your board" fallback on the console / DevLink.
- **No new ABI.** The board code is linked normally, so it can use IDF directly; nothing to version, nothing
  to relocate, crash decoding works with one ELF per chip generation.
- **Interrupts are a non-issue**: the board code is normal image code, IRAM rules as today.
- **Custom boards**: a "generic" entry in the table driven by `boardcfg` data (pins, panel family, touch
  family). Quirky boards still get a real C entry, by a PR, like a port today.

**Costs and risks**
- **Static internal RAM on v1.x.** Before the scheduler starts a v1.x chip has only the internal RAM below
  0x4ff3afc0; static data from all boards adds up (this is what stopped 0.39.0 on the 7" v1). Rule: board
  code keeps no large statics; buffers are allocated at init, only for the selected board. Measure `.bss`/
  `.data` growth per board added before committing to it.
- **A new board still needs a launcher release** (but one image per chip, and a community board can live
  as the "generic" entry until then). Option 2b removes this; Option 3 does not.
- **Wrong probe = wrong init.** Probing must be read-only and safe on every board (no writes to unknown I2C
  devices, no driving pins before the board is known). `boardcfg` always wins over probing.
- Component pinning: boards that pin different component versions (esp_hosted for the C6, per CLAUDE.md
  "managed_components/ differs per board") must agree on one version per chip image.

**Why I'd start here:** it gives the two images with the least new machinery, and it is the natural first
step of Option 2b anyway: once every BSP is a `bsp_ops_t` table selected at boot, moving a table out into a
loadable base partition later is a contained change. If the number of boards grows past what one image
should carry, or third parties need boards without a launcher release, take that next step.

---

## Common groundwork (needed by every option)

1. One sdkconfig per chip generation: both C6 links (SDIO + SPI), both DevLink transports, all camera
   sensors, shared Wi-Fi/brownout values, one esp_hosted version.
2. BSP as a function table (`bsp_ops_t`) instead of link-time `bsp_*` symbols.
3. `boardcfg` partition: magic, version, CRC, TLV; read-only for OTA; shown in DevLink `info` and Settings.
4. Flashing tool (web first, Python second): picks the board, patches the flash mode/size header, writes
   the full image once plus `boardcfg`; backs up `boardcfg` before writing.
5. Partition-table migration for boards already in the field, as in 0.38.

## Interrupt-driven devices

Applies to any code loaded at runtime (Option 1 drivers, Option 2b base). Loaded code runs from PSRAM (or
flash), reached through the cache. The caches are turned off during flash writes (NVS, OTA, the config
partition) and `esp_mmu_map` in MEM `code_alloc`; an interrupt whose handler is in PSRAM at that moment panics.

- **Peripheral interrupt handlers stay in the image**: I2S/DMA, SDMMC, DSI/DPI vsync, EMAC, USB, the GPIO
  ISR service. They are IDF drivers, in both images anyway. Loaded code is the protocol layer on top
  (register sequences over I2C/SPI/DSI commands).
- **Loaded code gets deferred events**: the core owns the ISR and wakes the driver's task, the same pattern
  as the IRQ service's deferred mode (`lx_svc_irq.c`). Enough for touch INT, keyboard, IMU, PHY link, codec;
  most could be polled.
- **A fast path when really needed**: copy the handler into internal SRAM, as PAPP_FAST does for IRQ direct
  mode, and register without `ESP_INTR_FLAG_IRAM` so it is held off while the caches are off.
- **No unloading** of code with registered callbacks: board code stays until reboot.

## Comparison

| | Images | New board needs a release | New machinery | Risk |
|---|---|---|---|---|
| Today | 7 | yes | none | none |
| 1: config + SD drivers | 2 | no (if data covers it) | driver ABI, loader, SD dependency at boot | high: black screen without card, quirks don't fit data |
| 2b: base partition + common launcher | 2 | no (new base only) | base ABI, A/B base partitions, crash ELF per base | medium |
| 3: all boards in each image | 2 | yes (or "generic" entry) | `bsp_ops_t` table, boot selection | low; watch v1.x static RAM |

Suggested path: common groundwork, then Option 3, then Option 2b if and when a new board shouldn't need a
release. Option 1's SD drivers can come last, as optional extras.
