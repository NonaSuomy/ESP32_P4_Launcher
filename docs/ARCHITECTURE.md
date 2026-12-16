# ESP32-P4 Launcher — Architecture

> Status: describes **launcher 0.44.0** (PAPP ABI 2.0). It started as the proposal (draft v0.1,
> 2026-10-29) derived from the PAPP implementation in `C:\ESPIDFprojects\RetroESP32_P4`; §2 and §12 keep
> that history, the rest follows the code. Where this text and the code differ, the code wins:
> `components/papp_abi/include/papp_abi.h` (format and interfaces), `components/lx_loader/lx_app.c` (loader,
> App Manager), `components/lx_loader/lx_services.c` (registry, tracking, teardown), `papp-sdk/`.
> Companion documents: [`WORKPLAN.md`](WORKPLAN.md) (history), [`ROADMAP.md`](ROADMAP.md),
> [`papp_concept.html`](papp_concept.html) (illustrated overview).

---

## 1. Goals

1. **Run applications straight from the SD card** — load, relocate, execute, return to the launcher.
   No flash partition, no reboot, no flash wear.
2. **A DLL-style service layer** — the launcher exports display (with scaling/rotation), audio, input
   (gamepads, keyboards, touch), memory, files, threads, PPA/2D acceleration, settings and UI dialogs.
3. **Binary portability** — the *same* `.papp` file runs unmodified on every ESP32-P4 board that has
   the launcher. Only the launcher is ported.
4. **Robustness** — an app can't leave the system broken: every resource it took is reclaimed on exit,
   forced quit always works, crashes are reported instead of mysterious reboots.
5. **Performance good enough to host emulators** — so that, eventually, the OTA "one firmware per
   emulator + reboot" model is no longer needed.

First target: the reference board (Guition ESP32-P4 4.3″ 480×800 MIPI-DSI + GT911 + ES8311), plus its
HDMI variant (LT8912 bridge) as a second board configuration.

---

## 2. What we keep from the reference PAPP, and what we change

The reference implementation proved the hard part: **PSRAM execute-in-place on the P4 works**
(page-aligned PSRAM buffer → D-cache writeback → second `esp_mmu_map(EXEC|READ|32BIT)` mapping →
I-cache invalidate → call). Four large engines (Doom, Quake, Duke3D, OpenTyrian) and LVGL run that
way. We keep that mechanism. What needs to change is everything around it:

| # | Limitation in the reference design | Consequence | New design |
|---|---|---|---|
| 1 | Apps are linked at a **fixed address `0x4A000000`** and the loader *hopes* `esp_mmu_map()` returns it | Breaks as soon as the launcher maps anything else first, or on a board with a different PSRAM size; can't place code in internal SRAM | **Relocatable images**: link with `--emit-relocs`, host tool emits a compact relocation table, loader patches at any base (§5) |
| 2 | **One flat `app_services_t`** of ~45 fn pointers, append-only, `NULL`-checks for anything new | Silent `NULL` call = crash; can't version a subsystem independently; every board must fake every service | **Named, individually versioned interfaces** imported by the app at load time, with required/optional semantics (§6) |
| 3 | **Board details leak into the ABI**: 800×480 native FB, "rotate 270°" baked in, touch in 800×480 landscape space, `png_load` swaps R↔B "for MIPI", `MALLOC_CAP_*` values copied verbatim, input enum = odroid layout | An app written for this board is wrong on any other board (the guide already notes HDMI is 640×480 and there's no "get FB size") | **Logical surfaces**: app declares its canvas; the launcher compositor owns rotation/scale/letterbox/colour-order; touch arrives in canvas coordinates (§7.3) |
| 4 | **Apps drive hardware directly** through thin wrappers (`audio_init` reconfigures I2S, app audio task blocks inside `i2s_channel_write`) | The documented I2S-mutex deadlock on the next launch; per-app audio rate juggling | **Launcher owns every driver.** Apps talk to queues/ring buffers. Audio is mixed and resampled by the launcher (§7.4) |
| 5 | **No resource ownership**: plain `malloc`, raw `xTaskCreate`, raw `FILE*` | 155–220 KB leaked per run; forced exit impossible; app must clean up perfectly | **Per-run resource tracking** (allocations, files, threads, surfaces, streams, sockets…); everything reclaimed in one shot (§8) |
| 6 | **Every port re-implements libc glue** (`papp_syscalls.c` ×4 ≈ 1 700 lines; malloc `--wrap`, fd tables, `_fstat` bug fixed per app) | Bugs fixed in one app and not the others; high porting cost | **SDK runtime** (`papp-sdk/runtime`, compiled into each app by `papp_build.py`): crt0, constructors, newlib syscalls, malloc routing, retarget locks, stdio — written once (§9) |
| 7 | **Manual `.bss` sizing** (`--bss-size` computed in each build script; forgetting it corrupts the heap) | Easy-to-make, hard-to-debug corruption | Packer reads section sizes from the ELF; impossible to get wrong (§5) |
| 8 | No metadata: no name/version/icon/file-associations; no integrity check | Launcher can only list files; no "open `.nes` with NES app" | **Manifest** embedded in the `.papp` + CRC (§5.2) |
| 9 | Code runs only from PSRAM (through 16 KB L1 I$ + 128 KB L2) | Hot emulator loops are slower than in the OTA builds (which pin hot paths to IRAM) | Optional **FAST region in internal SRAM** for `.fast.*` code/data (§5.3) |
| 10 | Exit = engine-specific (setjmp/longjmp, MENU-hold watchdog task per app) | Inconsistent UX, duplicated code | Launcher **overlay menu** (HOME) + exit request flag + forced quit (§8.2) |

---

## 3. Layered architecture

```
┌──────────────────────────────────────────────────────────────────────────────┐
│  PAPP applications  (/sd/apps/<dir>/<name>.papp)    — board-agnostic, binary  │
│  ┌──────────────────────┐  ┌──────────────────────────────────────────────┐  │
│  │ app code (C / C++)   │  │ papp SDK runtime (compiled into the app):    │  │
│  │ + optional libs      │  │ crt0 · interface wrappers · libc glue        │  │
│  └──────────────────────┘  └──────────────────────────────────────────────┘  │
╞════  PAPP ABI 2.0: SYS MEM FS DISP AUDI INPT THRD UI NET BLE USBH PWR HIDD  ═╡
│                       IRQ CODC CAM ESPN (interfaces, §6)                     │
│  LAUNCHER CORE  (board-agnostic, ESP-IDF application in an OTA slot)        │
│  ┌────────────┐ ┌──────────────┐ ┌────────────┐ ┌───────────┐ ┌───────────┐  │
│  │ Loader /   │ │ App Manager  │ │ Service    │ │ Home      │ │ DevLink   │  │
│  │ Relocator  │ │ run / stop / │ │ registry + │ │ (LVGL) +  │ │ USB / TCP │  │
│  │ + importer │ │ teardown     │ │ tracking   │ │ Store     │ │           │  │
│  └────────────┘ └──────────────┘ └────────────┘ └───────────┘ └───────────┘  │
│  ┌───────────┐ ┌──────────┐ ┌───────────┐ ┌────────┐ ┌──────┐ ┌───────────┐  │
│  │Compositor │ │Audio     │ │Input mgr  │ │lx_ui   │ │Net / │ │Codecs,    │  │
│  │surfaces,  │ │mixer,    │ │USB/BT pads│ │browser,│ │BT /  │ │camera,    │  │
│  │PPA scale  │ │resampler │ │keys, touch│ │dialogs │ │USB   │ │JPEG       │  │
│  └───────────┘ └──────────┘ └───────────┘ └────────┘ └──────┘ └───────────┘  │
╞═════════════════════  BSP contract (components/bsp/bsp.h)  ══════════════════╡
│  BOARD SUPPORT PACKAGE — one component per board (boards/<board_id>/board/)  │
│  panel + backlight · touch · codec + amp · buttons/ADC · SD · power · camera │
╞══════════════════════════════════════════════════════════════════════════════╡
│  ESP-IDF 5.5.x · FreeRTOS · esp_lcd · PPA · JPEG · I2S · USB host · esp_hosted│
└──────────────────────────────────────────────────────────────────────────────┘
```

**Rules that make portability work**

- An app only ever sees the ABI. It never includes an ESP-IDF header and never sees a board name
  (`SYS.board_id()` gives the id string for logs, not for behaviour).
- The launcher core only ever sees `bsp.h`. A board is chosen at configure time (`-DLX_BOARD=<id>`);
  there is no board `#ifdef` in the core.
- Capabilities are *queried*, not assumed: `papp_disp_info()` gives the display size, `papp_input_*` say
  what is connected, and an interface a board can't offer is absent or returns `PAPP_E_UNSUPPORTED`.

---

## 4. Execution model

| Task | Core | Priority | Role |
|---|---|---|---|
| `papp_main` | 0 | 5 | the app's main thread (stack from the manifest: internal SRAM up to 32 KB, else PSRAM) |
| app threads (THRD) | either, or the one asked for | 3 / 5 / 6 (`PAPP_PRIO_LOW/NORMAL/HIGH`) | tracked, at most 16 |
| `lx_mixer` | 1 | 20 | audio: stream rings → resample → mix → BSP codec |
| `lx_present` | any | 15 | scales and flips a 2-buffer surface while the app draws its next frame |
| `usb_host`, `lx_hid`, `lx_xinput`, `lx_btn`, `lx_padout` | 0 / 1 | 5-19 | input: USB host, HID and XInput pads, board buttons, rumble and lights |
| `devlink`, `devlink_tcp` | 1 | 4 | the development link (§7.8) |
| `home` | 0 | 4 | the LVGL home screen, out of the way while an app runs |

- While an app runs, the launcher's own tasks keep running; they are the only code that touches drivers.
  An app thread can only block on something the launcher owns (a ring, a queue, a semaphore), never inside a
  driver, which is what makes the forced stop safe (§8.2).
- Apps choose an abstract priority class, mapped by the launcher so apps can't starve system tasks.
- One app at a time (no multitasking): "the current app" owns everything created through the ABI.

---

## 5. The `.papp` v2 image format

### 5.1 Build pipeline

```
 .c/.cpp ──gcc──▶ .o ──ld (-T papp.ld, -Wl,-q, --no-relax, base 0)──▶ app.elf ──papp_pack.py──▶ app.papp
                                     ▲                                          │
     SDK runtime: crt0.c (module_crt0.c), papp_api.c,                           ├─ header (64 B)
     libc_glue.c with --libc, mini_libc.c without                               ├─ SLOW image (+ .bss size)
                                                                                ├─ FAST image (+ .fast.bss size)
                                                                                └─ relocation records
```

`papp-sdk/tools/papp_build.py` does all of it. It compiles the app's sources and the runtime with
`-march=rv32imafc_zicsr_zifencei -mabi=ilp32f -mcmodel=medany -Os -ffunction-sections -fdata-sections`,
links with `-nostartfiles -Wl,--gc-sections -Wl,--no-relax -Wl,-q` (newlib with `--libc`, else
`-nostdlib`), and calls `papp_pack.py` (host side, pyelftools) to produce the image. `-Wl,-q`
(`--emit-relocs`) keeps the relocations in the final ELF. Section sizes, the entry point, the import table
and the manifest all come from the ELF, so the `.bss` sizing bug class is gone.

### 5.2 Container layout

```
 [papp2_header_t, 64 B][SLOW image: image_size B][FAST image: fast_image_size B][relocs: relocs_count x 8 B]
```

| Header field | Meaning |
|---|---|
| `magic`, `fmt_version`, `header_size` | `"PAP2"` (0x32504150), 1, 64 |
| `flags`, `reserved[2]` | 0 |
| `image_size`, `bss_size` | SLOW bytes stored; zero-filled bytes after them |
| `entry_off` | `_papp_start` |
| `imports_off`, `imports_count` | the `papp_import_t` table (in SLOW `.data`) |
| `manifest_off` | the `papp_manifest_t` (in SLOW `.rodata`) |
| `relocs_count`, `relocs_crc32` | relocation records and their CRC32 |
| `image_crc32` | CRC32 of the SLOW then FAST image bytes |
| `fast_image_size`, `fast_bss_size` | FAST bytes stored; zero-filled bytes after them |

All `*_off` fields are offsets into the SLOW image. The import table and the manifest are ordinary data in
the image (`papp.ld` keeps `.papp_manifest` in `.rodata` and `.papp_imports` at the start of `.data`), so
they are relocated and loaded with the rest.

The manifest is a fixed struct, not a TLV list:

```c
typedef struct {
    uint32_t magic;           /* "MANF" */
    uint32_t sdk_version;     /* PAPP_SDK_VERSION the app was built with */
    char     id[32];          /* "demo.hello" */
    char     name[32];        /* "Hello" */
    char     version[16];     /* PAPP_APP_VERSION, from the app's version.txt */
    uint32_t main_stack;      /* bytes; 0 = 16 KB */
    uint32_t flags;           /* PAPP_MF_STACK_PSRAM, PAPP_MF_HIDDEN */
    uint32_t reserved[8];
} papp_manifest_t;
```

What an app needs from the launcher is in its import table (§6.1), not in the manifest. Icons and
resources stay as files in the app folder (`/sd/apps/<dir>/icon.png`) so they're editable without
rebuilding.

### 5.3 Memory regions

| Region | Physical memory | Contents | Mapping |
|---|---|---|---|
| **SLOW** | PSRAM | all code + data by default | page-aligned buffer, D-cache writeback, second EXEC mapping (today's proven path) |
| **FAST** | internal SRAM (L2MEM) | functions/data the app tags `PAPP_FAST` / `PAPP_FAST_DATA` | a `MALLOC_CAP_EXEC` SRAM block allocated for each run |

The FAST region is what makes emulators viable as PAPPs (the OTA builds depended on putting hot loops in
IRAM). It needs executable internal RAM, so the launcher runs with `CONFIG_ESP_SYSTEM_PMP_IDRAM_SPLIT`
off (decision D3, §11). FAST is optional per app. The loader puts it in `MALLOC_CAP_EXEC` internal SRAM, up
to `CONFIG_LX_APP_FAST_MAX_KB` (default 192 KB). If it is bigger, or no executable SRAM is free, it goes
right after SLOW in the same PSRAM block (correct, just slower).

**Implemented (launcher 0.6.0):** option (a). Apps tag code `PAPP_FAST` and data `PAPP_FAST_DATA` /
`PAPP_FAST_BSS`; `papp.ld` links FAST at `0x10000000` (so a short jump across regions is a link error);
the packer stores the FAST image after SLOW and emits region-tagged relocations, including
`PCREL_HI20/LO12` for cross-region calls and address loads and `DIFF32` for switch jump tables whose
labels are in FAST while the table is in SLOW `.rodata`. Note that on the P4 internal SRAM is also
reached through the L1 caches, so the loader writes back / invalidates it like PSRAM.

L2 cache size (`CONFIG_CACHE_L2_CACHE_128KB` today) trades SRAM for PSRAM-XIP speed; benchmark 128 vs
256 KB in Spike B.

### 5.4 Relocation

Because the two regions land at independent addresses, the loader patches two kinds of site: absolute
words, and the instruction pairs that cross between SLOW and FAST. References *within* a region are
PC-relative under `medany` and need nothing. Each record is 8 bytes (`papp2_reloc_t`):

- `off_type`: the site's offset (bits 0..26), a site-in-FAST bit (27) and the type (bits 28..31).
- `value`: the link-time target S + A as an offset into its region, with bit 31 = target in FAST.

| Type | When | Patch |
|---|---|---|
| `ABS32` (1) | absolute pointers in data (vtables, string tables, function-pointer arrays, `.init_array`) | word = region base + value |
| `HI20` / `LO12_I` / `LO12_S` (2-4) | `lui` + `addi`/load/store absolute addressing | %hi / %lo of region base + value |
| `PCREL_HI20` (5) | an `auipc` whose target is in the other region (cross-region calls, address loads) | delta = target − site, `%pcrel_hi(delta)` |
| `PCREL_LO12_I` / `_S` (6-7) | the paired low part; `value` names the `auipc`'s site | `%pcrel_lo` of that delta |
| `DIFF32` (8) | switch jump tables in SLOW `.rodata` whose labels are in FAST | ± how far the regions moved apart: `(fast_base − 0x10000000) − slow_base` |

`papp_pack.py` resolves this from the ELF `.rela.*` sections. It emits each `PCREL_HI20` before its
`PCREL_LO12` records; the loader keeps recent deltas in a small ring keyed by the `auipc` site. It rejects
anything it can't express. A `JAL` or branch across regions never gets that far: FAST is linked at
`0x10000000`, so it is already a link error. `tests/host/test_reloc.py` checks a relocated image against a
real link at other addresses. Espressif's `elf_loader` does on-device ELF relocation; we pre-process on the
host instead, to keep the loader small and fast (decision D1).

### 5.5 Load sequence

`load_image()` and `lx_app_launch()` in `components/lx_loader/lx_app.c`:

1. Read the header; check magic, format version, header size and sizes (image + .bss ≤ 24 MB, FAST sizes
   word-aligned).
2. Place FAST: `heap_caps_aligned_alloc(64, …, MALLOC_CAP_EXEC | MALLOC_CAP_INTERNAL)` if it fits
   `CONFIG_LX_APP_FAST_MAX_KB`, else after SLOW in PSRAM (logged).
3. Allocate SLOW (+ FAST if it fell back) in PSRAM, aligned to a 64 KB MMU page; stream the images from
   the SD card (`lx_file_fast_io`); zero `.bss`; check `image_crc32`.
4. `esp_mmu_map(EXEC | READ | 32BIT)` the same physical pages a second time: the loader writes through the
   data view, the CPU runs the executable alias.
5. Stream the relocation records in batches of 512 and apply them against the runtime bases; check
   `relocs_crc32`.
6. Resolve imports. For each `{id, min_version, flags}`, `lx_svc_find()` returns the launcher's table if it
   exports `id` at `version >= min_version`. A missing `REQUIRED` import stops the load with "app requires
   interface 'XXXX' vN, not provided by this launcher". A missing `OPTIONAL` one stays `NULL`.
7. Write back the data view's D-cache and invalidate the alias in the I-cache. For FAST in SRAM, the same
   plus `fence.i` (internal SRAM is reached through the L1 caches too).
8. Read the manifest and allocate the main stack: 16 KB by default, in internal SRAM up to 32 KB, in PSRAM
   above that or with `PAPP_MF_STACK_PSRAM`.
9. Write the crash record (§8.3) and create `papp_main` (core 0, priority 5). It calls
   `_papp_start(argc, argv)` → `papp_rt_init` → `.init_array` → `main()` → `.fini_array`.
   `argv[0]` is the app's path, `argv[1]` the optional argument (a ROM, a hand-off's `arg`).

For scale, Quake loads in about 70 ms: read 50 ms, relocate 20 ms for 2,332 relocations.

---

## 6. ABI v2: interfaces ("DLL" model)

### 6.1 Mechanism

Each service is an **interface**: a struct whose first fields are `papp_iface_hdr_t { uint32_t id;
uint16_t version; uint16_t size; }`, followed by function pointers. The launcher keeps the ones it exports
in `s_registry[]` (`lx_services.c`). The app carries an import table of `papp_import_t { id, min_version,
flags (REQUIRED | OPTIONAL), iface }`, and the loader writes each `iface` pointer (§5.5). The SDK hides all
of this behind ordinary C functions:

```c
/* papp-sdk/runtime/papp_api.c, abridged */
__attribute__((section(".papp_imports"), used))
papp_import_t __papp_imports[] = {
    { PAPP_IF_SYS,  1, PAPP_IMPORT_REQUIRED, 0 },
    { PAPP_IF_MEM,  1, PAPP_IMPORT_REQUIRED, 0 },
    { PAPP_IF_FS,   1, PAPP_IMPORT_OPTIONAL, 0 },
    { PAPP_IF_DISP, 3, PAPP_IMPORT_OPTIONAL, 0 },
    /* ... every other interface OPTIONAL ... */
};
#define UI ((const papp_if_ui_t *)__papp_imports[7].iface)

int papp_ui_open_app(const char *target, const char *arg)
{
    if (!UI || UI->hdr.version < 5 || !UI->open_app) return PAPP_E_UNSUPPORTED;
    ...
}
```

Versioning rules:

- **Minor evolution** = append functions to an interface and bump `version`. Old apps keep working.
  An app that can't work without a function imports at that `min_version`, and the loader refuses it
  cleanly. The SDK instead imports low versions and checks `hdr.version` (and the pointer) at call time.
  One `.papp` then runs on older launchers, and calls that are missing there return `PAPP_E_UNSUPPORTED`,
  `false` or `NULL`.
- **Breaking change** = a new interface ID. The launcher may export both for a while.
- A board without a feature leaves the interface out of the registry (BLE is compiled in only with a
  Bluetooth stack), or its calls return `PAPP_E_UNSUPPORTED` (no camera fitted, no launcher C6 firmware).
- Every service entry point brackets its work with `SVC_ENTER()` / `SVC_LEAVE()` (a busy count) and tracks
  what it creates. A forced stop then never cuts a call in half, and teardown can reclaim everything (§8).

This gives DLL-like behaviour (link-by-name, load-time resolution, clear errors) with
function-pointer-table speed and no symbol strings on the device. `SYS.abi_version` reports 2.0
("preview"); the interfaces version independently under it.

### 6.2 Interface catalogue (launcher 0.44.0)

| ID | Ver. | Interface | Key functions | Notes |
|---|---|---|---|---|
| `SYS ` | 5 | System | ABI version, log, `time_us`, `delay_ms`, `exit_requested`, `board_id`; v2 `local_time`, v3 `utc_time`, v4 `chip_rev`, v5 `random` (hardware RNG) | always present |
| `MEM ` | 3 | Memory | `alloc(size, caps, align)`, `realloc`, `free`, `free_size(caps)` | caps are **abstract**: `FAST` (internal), `DMA`, `LARGE` (PSRAM); v2 (launcher 0.29.1) `code_alloc` / `code_free` / `code_sync`: executable PSRAM for JITs (64 KB-aligned block mapped a second time with EXEC; the app writes code through the data address and runs it at the returned one after `code_sync` = cache write-back + I-cache invalidate + `fence.i`); since 0.29.2 `code_sync` also takes executable internal SRAM (the app's FAST region, e.g. a JIT's hot code buffer; older launchers return `PAPP_E_ARG`); leftover blocks are freed at exit |
| `THRD` | 1 | Threads & sync | thread create/join/exit/self (stack size + location, `PAPP_PRIO_LOW/NORMAL/HIGH`, core), yield, TLS slot, `app_exit`, mutex (recursive or not), semaphore, queue | all tracked; at most 16 threads besides main; no event flags or timers (IRQ has hardware timers) |
| `FS  ` | 3 | Files | open/close/read/write/seek/tell/size/remove/mkdir; v2 `stat`, `rename`, `rmdir`, `opendir`/`readdir`/`closedir` (8 open); v3 `space` | plain mount paths (`/sd`, `/usb`; `/usb0` = `/usb`), not sandboxed (§7.6); a missing `X.nes` opens from `X.zip`; handles closed at teardown |
| `DISP` | 5 | Display / compositor | `info()`, surface create/destroy (RGB565, scale mode, 1 or 2 buffers), `lock`, `present` (vsync), `touch_read`; v3 `present_ext` (app's own buffer; since launcher 0.29.1 copied into the surface's spare buffer); since 0.29.1 a present on a 2-buffer surface returns at once and a launcher task scales and flips while the app draws its next frame (1-buffer surfaces stay synchronous); v4 `blit` (PPA into the surface: RGB565 / ARGB8888 / A8 pictures, scaled in 1/16 steps, quarter turns, mirrors via an SRM pass into a launcher buffer, then blended with colour key and alpha) and `fill` (PPA fill); v5 (launcher 0.37) `blit_yuv` (planar YUV 4:2:0 video frame -> RGB565, scaled, by the PPA; §7.11) | §7.3 |
| `CODC` | 2 | Codecs | Decoders: open / send / receive / flush / close on a container's packets, out comes YUV 4:2:0 (for `blit_yuv`) or 16-bit PCM; MP3 + AAC built in (esp_audio_codec 2.5.0), H.264 = codec module from the SD card (`/sd/launcher/codecs/h264.papp`, FFmpeg), cores 1 or 2; JPEG info / decode / encode in RGB565 on the P4's JPEG engine | v1 (launcher 0.37); §7.11; H.264 hardware encode later |
| `AUDI` | 1 | Audio | `output_rate`, stream `open` (rate, channels, format), `write` (blocks while the ring is full), `pause`, `set_gain`, `clear`, `stats` | push only; the launcher mixes + resamples (§7.4) |
| `MICR` | 1 | Microphone capture | capability/rate hint, exclusive on-demand `open` (reports actual rate), mono S16 `read`, `close` | onboard PDM / codec mic or USB Audio Class 1; automatically closed at app exit; `docs/PAPP_MICROPHONE.md` |
| `INPT` | 6 | Input | gamepad state (4 players, standard layout), key state + modifiers, event queue; v2 analog, v3 keyboard present, v4 joystick / motion / rumble, v5 wheel range + force feedback, v6 mouse | §7.5 |
| `UI  ` | 5 | Launcher dialogs | **content browser** (`pick_file`: extensions, start dir, saves), message box; v2 menu; v3 volume; v4 **Wi-Fi picker** (the network chosen becomes the board's saved one; the app never sees the password); v5 `open_app` / `open_store` hand-off (§8.2) | drawn by the launcher (`lx_ui`) over the app |
| `PWR ` | 1 | Power | battery voltage, current, charge; pause charging (back on at teardown) | boards that measure it (Tab5) |
| `NET ` | 1 | Network | Wi-Fi (up with the saved network, info, scan, join for the run, SoftAP, events), DNS, TCP/UDP sockets with poll, TLS client, HTTP/1.1 client | v1 (launcher 0.29); the first call keeps Wi-Fi on for the run; `docs/NET_BLE_PROPOSAL.md` |
| `BLE ` | 2 | Bluetooth LE | scan, connect, GATT client (discover, read, write, subscribe), GATT server (one table, values kept by the launcher, notify/indicate), advertising, events | v1 (launcher 0.29), Guition boards and Tab5; the stack (Bluedroid since 0.35, NimBLE before) runs only while used; §7.10; `docs/NET_BLE_PROPOSAL.md` |
| `IRQ ` | 1 | Pins, timers, interrupts | free-pin mask, pin config/read/write, pin and timer interrupts on a chosen core, deferred (`wait`) or direct (app's FAST function in the interrupt) | v1 (launcher 0.35); §7.9 |
| `CAM ` | 2 | Camera | info, open (YUV420 / RGB565 frames), frame / release, `blit` (PPA preview onto a surface), `photo` (hardware JPEG), `record_start` / `stop` / `status` (H.264 hardware encoder -> MP4 on the launcher's tasks, `cfg.audio` = + the microphone as AAC-LC (`info.mic`, bsp_audio_in_*); v1 `papp_rec_cfg_t.w/h` = a smaller recording, PPA-scaled); v2 `control_set` / `control_get` = picture controls (auto / manual exposure, EV, white balance auto / hold, warmth, brightness, contrast, saturation, hue, sharpness: drivers/lx_camdrv/lx_camctl.c in esp_video's ISP pipeline hook) | v2 (launcher 0.39), the Guition 7"; `docs/CAMERA_PLAN.md` |
| `ESPN` | 1 | ESP-NOW | info (present, MAC, channel), start / stop, set_pmk, add_peer / del_peer (encrypted with an LMK), `send` (queued, returns an id; unicast peers added by themselves, NULL = broadcast), `recv`, `sent` (delivery reports), stats | v1 (launcher 0.39), boards whose C6 runs the launcher's firmware (`...-lx1`); §7.12 |
| `USBH` | 3 | USB host | open a device the launcher's pad drivers don't hold, claim interfaces, control / bulk / interrupt transfers, `clear_halt`, `gone`; v2 `claim_endpoint`; v3 per-packet isochronous transfers | at most 4 devices; closed at teardown |
| `HIDD` | 1 | USB HID device | the board's USB-C as the app's own keyboard / mouse | DevLink paused meanwhile; given back at teardown |

Proposed in the first draft and not built: `GFX` (PPA blits and fills became DISP v4 `blit` / `fill`),
`IMG` (JPEG is in `CODC`; apps decode PNG themselves), `KV` (apps keep settings in files), `BTHD`.

---

## 7. Launcher services in detail

### 7.1 Board Support Package (BSP) interface

`components/bsp/include/bsp.h` is the whole contract. Each board implements it in
`boards/<board_id>/board/` (component `board`, chosen with `-DLX_BOARD=<id>`, plus its
`sdkconfig.board`). Optional parts have weak defaults in `components/bsp` (Ethernet, the app GPIO mask…).

```c
typedef struct {
    const char *id;            /* "guition_p4_43" */
    const char *name;
    uint32_t    caps;          /* BSP_CAP_SDCARD | DISPLAY | TOUCH | AUDIO | GPIO_PAD | PADDLE | USB_HOST |
                                  BATTERY | RTC | KEYBOARD | CHARGE | CAMERA | MIC */
    uint16_t    display_w, display_h;   /* native orientation */
    uint16_t    display_rot;            /* 0 / 90 / 270: how landscape content maps onto the panel */
} bsp_info_t;
```

| Group | Functions |
|---|---|
| Board | `bsp_init`, `bsp_info`, `bsp_sdcard_mount` / `_mounted` |
| Display | `bsp_display_init`, `_fb_count`, `_fb` (RGB565 framebuffers in DMA-capable PSRAM), `_show` (flip at the next refresh), `_visible`, `_wait_vsync`, `_wait_flip`, `_backlight`, `_scanout` |
| Touch | `bsp_touch_init`, `bsp_touch_read` (panel coordinates) |
| Audio | `bsp_audio_init`, `_rate` (one fixed rate), `_write` (stereo), `_volume`; microphone `bsp_audio_in_start` / `_stop` / `_read` / `_gain` |
| Input | `bsp_buttons_init`, `bsp_buttons_read`, `bsp_analog_read`, `bsp_keyboard_read` (a board's own keyboard) |
| Clock, power | `bsp_rtc_init` / `_get` / `_set`, `bsp_battery_mv`, `bsp_power_read`, `bsp_set_charge` |
| Network | `bsp_ethernet_init` / `_info` |
| Camera | `bsp_camera_init` / `_start` / `_stop` / `_get` / `_put` / `_set_sink` / `_stats`, H.264 `bsp_camera_enc_*`, `bsp_camera_control_set` / `_get` |
| Pins | `bsp_app_gpio_mask` (free header pins for IRQ, §7.9) |

Porting a board: `docs/PORTING_GUIDE.md`; which boards qualify: `docs/BOARD_SUPPORT.md`.

### 7.2 Memory layout (32 MB PSRAM, 768 KB SRAM)

There are no fixed arenas: the launcher and the app share the IDF heaps, and the app's share is tracked.

| Area | Where | Owner |
|---|---|---|
| Launcher | IDF, drivers, system task stacks and DMA buffers in SRAM; framebuffers, LVGL and caches in PSRAM | launcher |
| App SLOW image + .bss | one 64 KB-aligned PSRAM block (≤ 24 MB), mapped twice | current app |
| App FAST region | one `MALLOC_CAP_EXEC` SRAM block, ≤ `CONFIG_LX_APP_FAST_MAX_KB` (192 KB) | current app |
| App allocations | MEM (see below) | current app, tracked |
| L2 cache | 128 KB (decision D4) | hardware |

MEM placement:

- `FAST` goes to internal SRAM and `LARGE` to PSRAM.
- With no preference, blocks under 1 KB go to internal SRAM and larger ones to PSRAM; if that pool is
  full, the other one is tried.
- `DMA` blocks are aligned and sized to the PSRAM cache line (64 or 128 bytes, `LX_CACHE_LINE`; apps align their own DMA buffers to `PAPP_CACHE_LINE` = 128). `LPRAM` is the P4's LP SRAM, given out only on request (MEM v3).
- With `--libc`, `malloc` goes through MEM, or through a TLSF arena in PSRAM when the app is built with
  `-DPAPP_HEAP_ARENA_MB`.

Every block the app gets is recorded in a per-run pointer table; whatever is left at exit is freed and
logged as a leak (§8.2). Internal SRAM is short: an app that fills it can leave the SD driver without DMA
buffers.

### 7.3 Display compositor

The app never sees the panel. It creates a **surface** (one for now):

```c
papp_surface_cfg_t cfg = {
    .width = 320, .height = 240, .format = PAPP_PIXFMT_RGB565,   /* RGB565 only */
    .scale = PAPP_SCALE_FIT_ASPECT,      /* FIT_ASPECT | INTEGER | STRETCH | NONE (1:1, centred) */
    .buffers = 2,                        /* 1: content persists; 2: lock() alternates */
};
papp_surface_t *s = papp_disp_surface_create(&cfg);
int stride; uint16_t *px = papp_disp_lock(s, &stride);  /* draw */  papp_disp_present(s);
```

The compositor (`components/lx_comp`) computes the transform once per surface: the panel rotation from
`bsp_info()->display_rot` (a portrait 480×800 panel → 270°), the scale, the letterbox. It applies it with
one PPA SRM operation per frame into a panel framebuffer, then flips.

- With 2 buffers, `present` returns at once and the `lx_present` task scales and flips while the app draws
  the next frame. With 1 buffer it is synchronous.
- `present_ext` (DISP v3) shows the app's own buffer, copied into the spare buffer since 0.29.1.
- DISP v4 adds PPA `blit` and `fill` into the surface, and v5 `blit_yuv` (§7.11).
- `papp_disp_info()` gives the display's landscape size, for apps that want native resolution
  (`PAPP_SCALE_NONE`).

**Touch** arrives **in surface coordinates** (`touch_read(s)`; `NULL` = display coordinates, v2).

The launcher's screens over an app (content browser, menu, volume, Wi-Fi picker, the HOME menu) are drawn
by `lx_ui` with the light `lx_gfx` renderer into the panel buffer, and the app's frame is put back after.

### 7.4 Audio engine

- The codec runs at **one fixed rate** chosen by the BSP (`bsp_audio_rate()`). I2S is configured once at
  boot and never reconfigured → the "I2S mutex deadlock on second launch" bug class is gone.
- Apps open **streams** at any rate/format. Each stream has a launcher-owned ring. The `lx_mixer` task
  (core 1) pulls, resamples, mixes, applies master volume and writes to the codec, or to a Bluetooth
  speaker through `lx_audio_set_tap` (§7.10).
- **Push** model only: `papp_audio_write` blocks while the ring is full, so a loop of writes is paced by
  playback (matches emulators). There is no pull callback; SDL-style engines run their callback on a thread
  of their own.
- Underrun → silence, never a stall; `stats()` (queued frames, underruns) supports emulator rate control.
- Streams are closed at teardown.

### 7.5 Input manager

- Sources: board buttons (BSP), USB HID gamepads, USB HID keyboards (and mice), touch, analog
  (paddle). Merged into **logical devices**.
- **Gamepad**: standard layout (A/B/X/Y, L1/R1/L2/R2, L3/R3, Start/Select, D-pad, 2 sticks, analog
  triggers), up to 4 players. Sources: USB HID, XInput / GIP (Xbox) and Bluetooth pads, plus the board's
  buttons (merged into player 1). Mappings are text on the card: `/sd/config/gamepads_mine.txt` (made by
  Settings → Map controller) wins over `/sd/config/gamepads.txt` (shared database, downloaded by the Store).
- **Keyboard**: HID usage codes + modifiers + translated text events (keymap selectable).
- **Reserved system input**: HOME (or Select+Start held 1 s) always goes to the launcher. It asks for the
  overlay menu, which the app's next `present` opens ("Paused": Resume / Volume / Screenshot / Quit to home;
  `lx_svc_ui.c`). An app that never presents, or one already in a launcher screen, is asked to exit instead
  (`papp_exit_requested()`). Apps get no pause/resume events: the menu runs inside their `present` call.
- Both polling (`papp_input_gamepad(0, &st)`) and an event queue.
- **Mouse** (INPT v6, launcher 0.40): USB mice and trackballs, and the mouse part of touchpads, keyboards and
  wireless receivers (`hid_mouse_parse`: the first Mouse collection with relative X/Y, wheel, AC Pan, 8 buttons;
  a boot-protocol mouse whose descriptor doesn't read is switched to boot reports). All merged into one:
  `papp_input_mouse(&m)` returns the movement, wheel steps and clicks since the last call (`clicks` keeps a
  press shorter than the app's frame). Dropped at the start of each run. DevLink `input mouse dx,dy[,wheel][,LEFT]`
  injects one (counts as attached for 10 s). Bluetooth mice are not read yet.

### 7.6 Storage & paths

```
/sd/apps/<dir>/<name>.papp            app (+ icon.png); a <dir> without a .papp is a folder of apps:
/sd/apps/<folder>/<dir>/<name>.papp   one level deep (Emulators, Games, Education, Community…)
/sd/roms/...                          shared content, opened via the UI content browser
/sd/config/                           wifi.txt, gamepads*.txt, autostart.txt, bt_*.txt, devlink.txt…
/sd/launcher/                         codecs/ (codec modules), store/ (icon cache), zipcache/
/sd/update/                           launcher.bin / c6.bin for updates, apps_url.txt
```

- FS calls take plain paths. They are **not sandboxed**, and apps choose their own data folders (the
  emulators keep saves in `/sd/odroid/data/<emu>`).
- All file and directory handles are tracked per run. `stat` returns real sizes.
- A read-only open of a missing `dir/X.nes` gets the `.nes` member of `dir/X.zip` (`lx_zip`).
- FATFS with LFN and exFAT (`components/fatfs`).

### 7.7 Launcher application

- **UI**: LVGL 9.2 home screen (`launcher/main/home.c`): app tiles and folders, search over all folders (a
  USB keyboard letter opens it), and Settings (Wi-Fi, Bluetooth speaker and pads, controller mapping,
  update…). Each tile has a menu with the version, Move to folder and Delete. The **Store** (`store.c`,
  catalogue in `components/lx_update/lx_appstore`) is the first tile.
- **No index cache**: the home screen reads `/sd/apps` and each app's manifest when it starts.
- **No file associations**: an app opens its content with the content browser (`UI.pick_file`); the
  emulators start in it when they get no arguments. A path reaches an app as `argv[1]` from DevLink `run` or
  from a hand-off (UI v5, §8.2).
- **Overlay** (the HOME menu, §7.5): Resume, Volume, Screenshot, Quit to home. Apps can't add items. The
  emulators have their own in-game menu (`odroid_menu.h`), drawn by the launcher like the HOME menu.
- **Developer mode**: the DevLink service (§7.8).
- **Start at boot**: Settings → "At boot" picks an app with the search screen ("None" turns it off);
  the path is in `/sd/config/autostart.txt`. After boot a "Starting X" screen counts 2.5 s; a touch
  held 300 ms, a pad button or a key opens a box "Quit to launcher" / "Start X". Skipped after a crash
  notice or a panic/watchdog reset, so a crashing app can't lock the board in a loop; moving the app
  to another folder updates the file.
- **Self-update**: launcher A/B OTA from `/sd/update/launcher.bin` (the OTA partitions are no longer
  needed for emulators once they are PAPPs).
- **Flash layout** (`launcher/partitions.csv`, since 0.38): nvs, otadata, ota_0 0x20000 and ota_1 0x6A0000
  (6.5 MB each), coredump 0xD20000; 0xD60000.. free. Before 0.38: factory 0x20000 + ota_0/ota_1 of 3 MB,
  coredump 0x920000. `lx_layout.c` (lx_update) moves an old board once, from the home task after the 10 s
  confirm: copy the running image to 0x20000 if it runs from an update slot (hash checked there), erase the new
  coredump area, erase otadata (the old table then boots 0x20000), then erase + write the table sector (its MD5
  entry built like gen_esp32part, read back; `esp_flash_set_dangerous_write_protection` off for it) and restart:
  no otadata + no factory = ota_0 = 0x20000. Only a power cut during the table write needs a USB reflash.
  `tests/host/test_layout.py` checks that `k_new[]` matches partitions.csv.
  Updates across the move: latest.json has `boards` (read by every launcher) and `boards_big` (read by 0.38+ on
  the new layout). While images fit 3 MB both name the same files; for a bigger image `make_release.py
  --bridge <latest.json of a <= 3 MB 0.38+ release>` puts that bridge in `boards` (and the top level), so a
  pre-0.38 board goes old -> bridge -> move -> newest. Without --bridge make_release refuses such an image.
  Two files since 0.48: launchers up to 0.38 read only the first 4 KB of latest.json, and with every image over
  3 MB (family images) the file outgrew that. Launchers 0.48+ read `latest2.json` first (same shape, every board
  and C6 offer, up to 64 KB) and `latest.json` only when the release has none (404 or not JSON; not when the
  server is out of reach). latest.json keeps the boards of launchers up to 0.47 (`OLD_LAUNCHER_BOARDS`), drops
  C6 offers to stay under 4095 bytes, and never gets a new board.

### 7.8 DevLink — remote development service

A launcher service that lets a developer (or an automated agent) drive the device **without touching
it**: put an app on the SD card, run it, watch its logs, see the screen, press buttons, read crash
reports, iterate. It replaces and extends the reference `PAPU`/`RUNR` serial protocol. It is always on
in development builds and can be switched off in release builds.

**Transport**: USB-Serial-JTAG on most boards, UART0 for the Elecrow AIO's CH340 bridge, or
authenticated TCP on the network (Wi-Fi or Ethernet, port 3234 by default). TCP listens only while
Settings → Wi-Fi → DevLink is on (off by default, kept in `/sd/config/devlink.txt`). It uses a device
pairing PIN stored in NVS, shown on that screen and printed to the local serial console at boot. A new
connection has 10 s to send the PIN; after five wrong ones it is refused for a minute, each next lockout
doubling up to an hour. While it is on, network DevLink keeps Wi-Fi available while an app runs, so a host can continue to monitor or control it. Only enable it
on trusted networks; the TCP stream is not encrypted, so the PIN and device traffic can be observed
by a peer able to capture traffic on that network. Do not expose the port to the public internet.
The existing serial transports remain available.

**Framing** (binary, CRC-protected, so logs and data never get mixed up):

```
 0xA5 'D' | type u8 | flags u8 | seq u16 | len u32 | payload[len] | crc32 u32 (over type..payload)
```

Requests carry a sequence number; the response echoes it. The device also sends unsolicited frames
(`LOG`, `EVENT`) with `seq = 0`. All `ESP_LOG` output and the app's log calls go out as `LOG` frames;
when no host is reading they are dropped (never block the device).

| Command | Purpose |
|---|---|
| `AUTH` (TCP only), `PING` / `INFO` | pair to the device; launcher version, ABI version, board id + caps, free memory, uptime, app state |
| `LS`, `STAT`, `MKDIR`, `RM`, `RENAME` | SD card file management |
| `PUT` (begin / data chunks / end + CRC32) | upload any file; written to a temp name and renamed only after the CRC matches |
| `GET` | download a file (saves, logs, screenshots, crash files) |
| `RUN path [args]`, `STOP`, `STATUS` | start an app, request exit / force-stop it, query state; `EVENT app_exit(code)` when it ends |
| `SHOT` | capture the composited screen (RGB565, optionally PNG) — lets the host *see* what the app draws |
| `INPUT` | inject gamepad buttons / key presses / touch points into the input manager |
| `CRASH` | last crash record (+ core dump from the `coredump` partition) |
| `REBOOT` | reboot; for launcher updates, upload `/sd/update/launcher.bin` with `PUT` and use the normal updater prompt |

**Host tool** `tools/papp_dev.py`: every command works over serial or TCP (`--host IP`): `info`, `ls`, `put`, `get`, `rm`, `run`, `stop`, `log`, `shot`,
`input`, `crash`, `reboot`, and **`deploy`** = build-output → `PUT` → `RUN` → stream logs until the app
exits or a timeout, returning the app's exit code as the process exit code. This makes the
edit → build → deploy → observe loop scriptable end to end, which is what allows autonomous work.

For example, read the PIN over a serial connection once, then use any command over Wi-Fi:

```sh
python tools/papp_dev.py --port /dev/ttyUSB0 pin
python tools/papp_dev.py --host 192.168.1.50 --token 123456 info
python tools/papp_dev.py --host 192.168.1.50 --token 123456 deploy build/apps/hello/hello.papp
```

Set `PAPP_DEVLINK_TOKEN` to avoid putting the PIN in shell history; when neither is supplied, the
tool prompts for it. To reset the PIN, erase the launcher's NVS partition. The TCP listener accepts
one client at a time and applies a one-minute lockout after five failed PIN attempts.

---

### 7.9 Pins, timers and interrupts (IRQ)

Apps get the board's free header pins and the P4's hardware timers, with interrupts on the core they pick
(`components/lx_loader/lx_svc_irq.c`, interface in `papp_abi.h`, test `apps/irq_test`).

**Which pins.** Each board says which GPIOs are free for apps: `bsp_app_gpio_mask()` (weak, 0 = none), asked
at every app start so a board can leave out pins an add-on it found uses (the Guition 4.3" GPIO gamepad).
Only pins on a header or port that nothing on the board uses; strapping pins (34-38: BOOT and the console)
and the USB-Serial-JTAG pins stay out. From the boards' schematics:

| Board | Free pins (header) |
|---|---|
| Guition 4.3" | 28-33, 49-52 (JP1); with the GPIO gamepad fitted only 31 |
| Guition 7" | 1-5, 32, 33, 45-47 ("Expand IO" JP1; its GPIO 20 is the amplifier enable) |
| M5Stack Tab5 | 2-7, 16-19, 45, 47, 48, 51, 52 (M5-Bus), 49 (Ext.Port1; G0/G1/G50 are the keyboard's), 53, 54 (Grove Port A) |
| Waveshare 3.5" | 2-5, 30-33, 46-48, 51, 52 (J6) |
| Elecrow kit | 47, 48 (UART connector, level-shifted); 45, 46 (I2C2) are the camera's bus |

**Interrupt per core.** The P4's GPIO block has four interrupt lines, each with its own per-pin enable bit and
status register; IDF's GPIO ISR service uses line 0 only (IDF-7995), e.g. for esp_hosted's SPI handshake. Apps
get line 1 on core 0 and line 2 on core 1, with dispatchers of ours, so app pins never meet IDF's. Timers are
gptimers (1 MHz). An interrupt is allocated on the core of the task that allocates it, so every allocation and
free runs on a short-lived task pinned to that core; that task runs only while its core is in no interrupt,
so a pin or timer removed there is never in the middle of its handler.

**Deferred and direct.** Deferred (default): the dispatcher queues an event (time, count, level, events
dropped before it) in the handle's ring and gives its semaphore; an app thread takes it with `wait()`
(`papp_irq_thread` makes one that calls a function per event). Direct: the app's function runs inside the
interrupt. Everything an interrupt touches is IRAM code and internal RAM, so it works while the caches are
off (flash writes; `code_alloc` maps memory): a direct handler is accepted only if it is in the app's FAST
region and that region is in SRAM, and it gets what it may call in a `papp_irq_ctx_t` (pin read/write, signal
another handle, re-arm a timer, all IRAM). The timers need `CONFIG_GPTIMER_ISR_CACHE_SAFE` and
`CONFIG_GPTIMER_CTRL_FUNC_IN_IRAM` (launcher sdkconfig.defaults). Level interrupts disable themselves after
firing until `enable()`.

**Measured on the Tab5** (`irq_test`, the pin toggled by the app as an output sees its own edges; the
Guition 7" with a v1.x chip gives the same, the v3.2 7" ~3 µs on an idle core too):

| | Core busy | Core idle | `PAPP_IRQ_AWAKE` |
|---|---|---|---|
| pin write → direct handler | 3 µs (max ~10) | 20 µs (max ~70) | 3 µs (max ~40) |
| pin write → deferred event | 3 µs | 27 µs (max ~110) | |
| event → waiting thread | ~30 µs | ~130 µs | |
| 1 ms timer, interval at the interrupt | | 960-1045 µs | 984-1016 µs |
| 50 µs direct timer, 1 s, code_alloc every 2 ms | 19,765-19,812 of 20,000 (longest gap 100 µs) | | |

On v1.x chips an interrupt that finds its core in the idle task starts about 17 µs late (not on the v3.2
chip). It is not the sleep (WFI): an
idle hook that keeps the idle task spinning changes nothing, while any task above it removes it.
`PAPP_IRQ_AWAKE` therefore runs a priority-1 task on that core that spins while such an interrupt is
attached, giving the core up for a tick every 100 ms so the idle task still runs (task watchdog, freeing
deleted tasks); app threads (priority 3 and up) are not affected. Edges closer together than the latency merge
into one interrupt (GPIO status is one bit per pin).

**Teardown.** `lx_svc_irq_end_run` runs first in `lx_svc_end_run` (after the app's threads are gone, before
its memory is freed): every interrupt detached and freed on its core, the dispatchers freed, timers deleted,
configured pins reset to inputs without pulls. Checked with `irq_test leave` (left attached) and `hang`
(forced stop with two threads in `wait()`, a 50 µs direct timer and a toggling pin).

### 7.10 Bluetooth: Bluedroid, USB dongles, speaker, gamepads

The Bluedroid boards (Guition, Tab5, Elecrow; `CONFIG_BT_BLUEDROID_ENABLED` in `sdkconfig.board`) build the
dual-mode stack, because Bluetooth audio (A2DP) is Classic and NimBLE is LE only. It costs about 0.5 MB of
image; its memory comes from PSRAM first.

**One stack, two users** (`components/lx_loader/lx_bt.c`). Bluedroid has global state, so one core owns it:
`lx_bt_acquire(user, need_classic)` / `lx_bt_release(user)`, users = the app's BLE interface, the speaker and
the gamepads. Bluedroid takes one GAP BLE and one GATT client callback, so `lx_bt.c` registers its own and
fans every event out to slots (`lx_bt_ble_handlers`: app, pads, scan, test); each slot filters its own.
Start and stop run as jobs on the "lx_bt" task (internal stack: Bluedroid must not start on a PSRAM stack).
The stack stops when the last user lets go. Controller, chosen at start:

- a **USB Bluetooth dongle** if one is plugged in and has LE (Classic + LE: needed for the speaker);
- else the **C6** over esp_hosted VHCI (LE only; the C6 filter answers the two commands its controller
  lacks). `need_classic` then fails: the speaker says it needs a dongle.

**USB transport** (`lx_bt_usb.c`, a third client of the USB host after HID and XInput). Bluetooth USB class
E0/01/01: HCI commands as class control requests, events on the interrupt IN endpoint (reassembled from its
16-byte packets), ACL on the bulk pair; SCO is not used. Before Bluedroid starts, the transport resets the
dongle and reads its features. Bluedroid with BLE built in asserts on a dongle without LE (Bluetooth
1.x-3.0), so for one the transport answers LE itself: LE commands and Write LE Host Support complete with
zeros, the features say LE, page 1 is answered here. Such a dongle runs Classic only (speaker, Classic pads;
BLE pads never connect). An old one (genuine CSR, about Bluetooth 1.2: no SSP, legacy PIN pairing) refuses
Read Local Supported Commands and Read Local Extended Features with a Command Status, where Bluedroid waits
for a Command Complete and asserts on a failed one: refused controller / information / status commands are
answered as done (no supported commands, extended page 0 = its own features). The board takes the master
role on every link it accepts (Accept Connection Request, role 0): Bluedroid accepts the first incoming link
as slave, and a second one then put the board in two piconets. Counterfeit CSR8510 dongles (0A12:0001, HCI revision = LMP subversion 0x1d86) say
their last features page is 0 while setting the extended-features bit; Bluedroid reads LE host support from
page 1, so the transport reports page 1 and answers it itself (SSP, LE, LE + BR/EDR host bits). An unplugged
dongle gets every further command refused at once, so the stack shuts down without timeouts. A Realtek
RTL8761B(U) dongle starts from an incomplete ROM controller: after HCI Reset, `rtl_load` reads its version
(Realtek, LMP subversion 0x8761, HCI revision 0x000B = still on ROM), its ROM version (0xFC6D), picks that ROM's
patch from linux-firmware's `rtl8761bu_fw.bin` (epatch v1, as Linux's btrtl.c), appends `rtl8761bu_config.bin`
and sends it with 0xFC20 in 252-byte pieces, into the controller's RAM (every power-up). Other Realtek chips
need other files, not included.

**Speaker** (`lx_bt_speaker.c`, Settings → Speaker on the home screen). Scan (general inquiry, ~13 s; audio
devices by class of device first), pick, pair (SSP "just works", legacy PIN 0000), A2DP source with
Bluedroid's SBC encoder. The chosen speaker is kept in `/sd/config/bt_speaker.txt` (`addr=`, `name=`, `on=`);
while it is on and a dongle is present the launcher keeps the stack and calls it after 10, 20, 40, then every
60 s. The board is connectable but not discoverable, so a speaker switched on later can reconnect by itself. The home
status bar shows the Bluetooth symbol and the speaker's name while it is connected, and the "System ready"
line says "connected" / "disconnected" for 5 s on a change. While audio
streams, `lx_audio_set_tap` hands the mixer's 48 kHz blocks to the speaker (linear resampling to the A2DP rate,
usually 44.1 kHz; at most 60 ms queued: the codec clock runs a bit fast, so a deeper ring only adds delay; master volume applied in software) and the codec plays silence, which
still paces the mixer. Tested: counterfeit CSR8510 A10 with an A2DP speaker on the Guition 7"; with a
DualShock 4 and the speaker together, an old genuine CSR (Bluetooth ~1.2, 8 ACL buffers): pad ~230 reports/s,
longest gap < 100 ms, sound steady (its basic-rate radio keeps the audio channel congested, as expected).

**Gamepads** (`lx_bt_pads.c`, same Settings screen: the scan lists controllers too). Classic pads (DualShock 4,
DualSense, Switch Pro) go through Bluedroid's HID host and call the board when switched on. BLE pads (Xbox
Wireless, 8BitDo BLE mode) use a small HID-over-GATT client: encrypt, read the report map, PnP ID and report
references, subscribe; reports (prefixed with the report id when the map has ids) go to `lx_input_hidpad`,
so a Bluetooth pad is a player like a USB one. Bluedroid has no background LE connections, so one low-duty
direct connection request (scan window 12.5 %) stays pending, rotating over the saved BLE pads, ~30 s each.
Saved in `/sd/config/bt_pads.txt` (`addr name`, BLE: `addr le<type> name`); bonds in Bluedroid's NVS store.

**Speaker and pads together.** Nothing is switched off while a device is connected. The one conflict: while
the CSR8510 pages an absent speaker it carries no LE data at all, so every BLE pad's reports stop for the whole
page (links stay up). With a pad connected a call therefore pages 2.56 s instead of 5.12 s, comes every 30,
60, then 120 s, and only once no pad input has changed for 20 s (`lx_input_hidpad_still_ms`: buttons, or a
stick / trigger moved past its noise): a missing speaker never freezes a game. A speaker switched on reconnects
by itself anyway (the board stays connectable). AFH: the Classic and LE channel maps leave out the Wi-Fi channel
±11 MHz (checked every 10 s, from `lx_net_channel`, which does not wait for the C6 the way `lx_net_info` does).

**BLE pad encryption.** A bonded pad asks for security when it connects and Bluedroid encrypts the link by
itself; asking as well gets the request queued, and when it runs on the already encrypted link it fails ("No
key available") and Bluedroid deletes the bond. So `lx_bt_pads.c` asks only when pairing, or for a saved pad
that started nothing within 5 s. Bluedroid's per-notification warnings (reports before the client registers
again, 60+ a second per pad) are turned off (`BT_APPL`, `BT_GATT` at error level): on the console they blocked
its task and stalled the pads' set-up. `CONFIG_BT_BLE_SMP_REMOVE_BOND_ON_PAIR_FAIL_AS_CENTRAL` is off (Bluedroid
deleted a pad's bond on any failed encryption, a timeout at start-up included): a saved pad's keys go after 3
failures in a row (`lx_bt_pads.c`), an app's outgoing link keeps the old rule (`lx_svc_ble_bd.c`).

**CSR8510 quirks** (`lx_bt_usb.c`). It reports no LE buffers (LE Read Buffer Size = 0): its 10 ACL buffers are
shared, and Bluedroid then gives all LE links together one transmit credit. The dongle sometimes holds an LE
packet for seconds, and with one credit every pad's requests (MTU, service search, pairing) waited. The
transport splits the buffers by adjusting the two replies: 4 for LE, 6 for Classic (given all 10 to
Classic, the speaker's stream stopped for good when a DualShock 4 connected, and the dongle reset with
hardware error 0x28). It does not run a speaker and a Classic pad together reliably: while the speaker
streams it hears no pad calling (PS button), however long its page scan; a speaker joining a connected pad
often dropped the pad's link (supervision timeout) or reset the dongle (0x28). Use another dongle for both.
Sniff mode stays off: the "sniff allowed" bit is cleared from the link policies Bluedroid writes. An LE link it sets up while
it pages comes up broken (encrypted, nothing sent gets through), so a pad's connection request is cancelled
before each speaker call and none is made while it pages. `bt status` shows `acl_unacked` (packets the dongle
has not completed, per link) to spot a stuck one.

**Test aids.** DevLink `bt` (`papp_dev.py bt status|scan --wait|results|pair ADDR|speaker ADDR [NAME]|speaker
on|off|forget-speaker|forget-pads`; `pair ADDR` of a saved pad pairs it again): `status` = JSON with each pad's
reports, longest gap, stalls (gaps >= 100 ms) and stalls while in use (within 2 s of an input change) since the
last read. A launcher built with `-DLX_BT_TESTPAD=1` (`lx_bt_testpad.c`) poses as a BLE gamepad on its C6
("LX Test Pad XXXX", report every 15 ms once the host has subscribed, as a real pad: esp_hidd notifies
before that, and a pad streaming during the host's service search slowed its answers past the 20 s set-up
limit; 50 s playing with X = counter, 40 s resting; after two failed
encryptions in a row it drops its keys, as a pad put in pairing mode would) for testing pads without one in hand.
A Windows PC cannot stand in for the speaker: the counterfeit CSR8510 reports hardware error 0x28 a few seconds
into any link with the PC's Intel adapter, and Bluedroid resets it.

### 7.11 Video, audio and JPEG: DISP v5 `blit_yuv`, CODC

The P4 has no video decoder: its H.264 block only encodes. So the decoders are software behind one interface
(CODC), which picks the implementation: hardware where a chip has it (JPEG now; a later chip's H.264 decoder
would slot in with no change to apps), else code built into the launcher, else a **codec module** from the SD
card. Espressif's `esp_h264` decoder is Baseline only (tinyH264, ~9 fps at 640x480), useless for ordinary MP4s,
so H.264 is FFmpeg's decoder: too big for the 3 MB launcher slot of the time, hence a module.

- **`blit_yuv` (DISP v5, `lx_comp_blit_yuv`)**: a decoder's planar YUV 4:2:0 frame (I420 / FFmpeg's yuv420p:
  three planes with strides) is repacked by the CPU into the P4's own YUV420 layout and turned into RGB565 and
  scaled by the PPA's SRM straight into the surface's buffer. The P4 layout is packed, 12 bits a pixel, every
  line holding Y pairs after one chroma sample: U on even lines, V on odd ones (line 2k = `U Y Y U Y Y ..`,
  line 2k+1 = `V Y Y ..`); `codec_test` confirms it against a CPU model. BT.601 / BT.709, limited or full
  range. The scaled frame must lie inside the surface (no clipping), at even coordinates. Before the SRM the
  surface buffer is written back (`esp_cache_msync` C2M): the SRM only invalidates its output, which would drop
  the CPU's drawing in the lines it shares with the frame. Cost on the v3.2 7": 640x360 ~9 ms repack + ~6.5 ms
  SRM to 800x450; 1280x720 ~38 + ~17 ms. Both are bound by PSRAM (about 100 MB/s for a copy; the repack reads
  and writes ~1.5 bytes a pixel), so neither a word-wide loop nor running it from IRAM changed it. For video:
  make the surface the frame's size, blit at scale 1, and let present() scale in the background.
- **CODC v1 decoders (`lx_svc_codec.c`)**: `open(cfg)` (codec, cores 0/1/2, thread priority, the container's
  set-up data: an MP4's avcC or AudioSpecificConfig), `send(packet, pts)` (copied; `PAPP_E_LIMIT` = output is
  waiting, receive it and send the packet again; `NULL` = end of stream), `receive_frame` (planar 4:2:0 in the
  decoder's memory, valid until the next call, with pts, keyframe and `PAPP_YUV_*` flags for `blit_yuv`) /
  `receive_audio` (PCM, interleaved stereo; the first output of a packet carries its pts, the rest
  `PAPP_PTS_NONE`), `flush` (seek), `close`; `codec_info` says what is there without loading anything. Up to 8
  decoders per app, all closed when it ends. A decoder is used by one thread at a time.
  - Built in: **MP3 and AAC** (AAC-LC + HE-AAC; ADTS, or raw MP4 frames with the AudioSpecificConfig) on
    esp_audio_codec 2.5.0's simple decoder, which finds frames in any split of the data (Espressif Modified MIT
    licence; ~200 KB of the launcher image). 10 s of 44.1 kHz stereo: MP3 ~480 ms, AAC ~360 ms on one core
    (3.6-4.8 %). Built-in decoders run inside service calls.
  - **Codec modules** (`/sd/launcher/codecs/<codec>.papp`, e.g. `h264.papp`): PAPP v2 images built with
    `papp_build --module`; their entry `_papp_start(PAPP_MODULE_ARGC, argv)` (module_crt0.c: runs the
    constructors, no main) fills `argv[0]` with a `papp_codec_module_t` (magic `CMOD`, `max_cores`, name and the
    decoder functions). The Store installs them (launcher 0.37.1): the catalogue's `codecs` section lists them
    (`codec_<name>.papp` on the apps release), an app's `"needs": ["h264"]` (apps/store.json, or a community
    app.json) puts them on the card with the app, and reading the catalogue updates copies already there. The
    launcher loads one on an app's first `open` of its codec (`lx_module_load` in
    lx_app.c: the app loader's `load_image` into launcher memory, on a helper task with an internal stack because
    of `esp_mmu_map`) and unloads it when the app ends. Its imports resolve to the same interfaces as the app's, so
    its memory and threads are the app's (tracked, reclaimed at teardown: its decoders are not closed then, the
    module is just unmapped) and its code runs on the app's threads outside `SVC_ENTER`, like app code. It has a
    newlib of its own: `libc_glue.c` built with `-DPAPP_MODULE` keeps the module's `struct _reent` per thread in
    a table keyed by `thread_self` (the THRD TLS slot holds the app's). A crash inside a module is not decoded by
    `papp_dev.py crash` (the record knows the app's image only): the load line in the log gives its address.
  - **H.264 module** (`apps/codecs/h264`): FFmpeg 7.1.1's decoder (LGPL 2.1+; all profiles FFmpeg decodes as
    8-bit 4:2:0), Annex B in pieces of any size (FFmpeg's parser cuts access units) or MP4 access units with the
    avcC; cores = 2 is frame threading (pthreads on THRD: `pthread_shim.c`, 32 KB internal stacks). Every FFmpeg
    call runs on a thread of the decoder's own (the "runner", the caller waits on a semaphore): FFmpeg needs ~20 KB
    of stack in places (the Annex B parser, VLC tables at open) and an app's main thread has 16 KB. One FFmpeg file
    is patched (`patches/libavcodec/h264_slice.c`: a 34 KB `H264SliceContext` swap on the stack done in pieces);
    `aom_film_grain.c` is in the file list for an upstream h264-only build bug. ~1 MB image at -O2 (-O3: 1.5 MB, no
    faster), loads in ~0.35 s. 640x360 Main profile (Windows Media Foundation's encoder, CABAC): 36 fps on one
    core, 43-45 fps on two, v3.2 and v1.x alike; frame threading overlaps little for this clip (pinning the
    workers to separate cores changed nothing): profiling it is open.
- **CODC v1 JPEG**: `jpeg_info`, `jpeg_decode` (RGB565 into the app's buffer with a stride) and
  `jpeg_encode` (RGB565, 4:2:0, quality 1..100) on `esp_driver_jpeg`. The engine's output buffer must be
  cache-line aligned and sized and the decoder writes whole MCUs (16x16 for 4:2:0), so the launcher decodes and
  encodes through its own buffers (`jpeg_alloc_*_mem`, grown as needed) and copies. Engines are made on the first
  call and deleted, with the buffers, in `lx_svc_end_run`; one picture at a time (a mutex). The decoder refuses
  sizes that are not multiples of 8 (`PAPP_E_UNSUPPORTED`; decode those in software). 640x360: decode ~14 ms
  (72 fps), 1280x720 ~51 ms (software MJPEG in the media player: ~37 ms at 640x360).

### 7.12 ESP-NOW (ESPN) through the C6

The P4 has no radio: ESP-NOW runs in the C6, which esp_hosted only drives for Wi-Fi and Bluetooth (2.12.13
has no ESP-NOW calls). The launcher therefore builds its own C6 firmware: `tools/build_c6_fw.py` copies
esp_hosted's slave project, adds `c6_ext/lx_espnow_c6.c`, starts it from `app_main` and sets the version to
`<esp_hosted>-lx<LXEN_EXT_VERSION>` ("2.12.13-lx1"); `make_release.py` ships that image, so Settings > Update
offers it to a board on the stock "2.12.13" (DevLink: `papp_dev.py c6 update /sd/update/<file>`).

- **Transport**: esp_hosted's peer data messages (custom RPC, on by default on both sides), one message id
  each way (`components/lx_net/include/lx_espnow_proto.h`): `[cmd][seq][args]` to the C6, replies
  `[REPLY][seq][cmd][esp_err_t][data]`, received packets `[RECV][src][dst][rssi][channel][data]` and one
  `[SENT][id][mac][status]` per send. A stock C6 answers the message with ESP_ERR_NOT_FOUND at once, so
  `lx_c6_query` probes with HELLO at every radio start and appends "-lx1" to the version it shows.
- **C6 side**: commands on esp_hosted's RPC task (esp_now_init / add_peer / send / set_peer_rate_config ..);
  ESP-NOW's callbacks (Wi-Fi task) copy into a queue (32) that a task of its own sends to the P4, at most
  one message per 4 ms: a packet after a quiet spell goes at once, under load what arrives in the 4 ms is
  packed into one `LXEN_EV_BATCH` (up to 4 KB). One message per packet overflowed esp_hosted's SDIO receive
  on the P4 at ~500 packets/s ("task still writing Rx data to queue!"), and that error's console log then
  starved the app reading the packets (100 a second taken, the rest dropped). Send reports carry the P4's id (a FIFO of ids in flight, ESP-NOW reports in
  order).
- **P4 side**: `lx_espnow.c` (lx_net) = commands with a reply wait, sends, an event callback on esp_hosted's
  RPC task. `lx_svc_espn.c` (lx_loader) = the interface: every C6 call on the task `lx_espn` (internal
  stack), `send` only queues (16 slots in PSRAM) and the task keeps at most 6 packets in flight on the C6
  (a counting semaphore given by each send report; more overflowed ESP-NOW's own queue: "failed"), received
  packets in a 64-slot ring, the last 32 send reports in another; `recv` / `sent` wait in 100 ms slices and `send` (a full queue) in 10 ms ones, all giving up on exit (an app sending in a loop must be caught outside a call by the forced stop). The first call holds the radio
  (NET's hold); teardown stops ESP-NOW on the C6 before NET's teardown releases the radio.
- **Channel**: ESP-NOW talks on the Wi-Fi channel in use. A board on a network uses the network's
  (`info.joined`); start(channel) sets it otherwise (not while the station scans or joins: a channel change
  would break the join). Boards on different networks can't hear each other.
- **Speed** (two 7" boards, same network, channel 1): see docs/ESPNOW.md. Every packet is one RPC to the
  C6 over SDIO; esp_hosted logged three lines per RPC on the C6's 115200 baud console (~9 ms), so the
  extension sets the "slave_rpc" tag (and the P4 "rpc_core") to warnings, only while ESP-NOW is on: with
  the quieter log at boot one 7" board often got no DHCP address (stock timing: 5 of 5 joins fine).

## 8. App lifecycle & robustness

### 8.1 What the launcher keeps per run

`lx_app.c` holds the loaded image (`app_t`: path, header, data view `buf`, exec alias `exec`, FAST block,
stack, TCB, argv). `lx_services.c` and the `lx_svc_*.c` files track everything the app creates through the
ABI:

- MEM blocks (a pointer table) and code blocks (MEM v2)
- open files and directories
- the compositor's surfaces and the audio streams
- THRD threads, mutexes, semaphores and queues
- NET sockets and the radio hold, and BLE state
- USB devices, IRQ pins and timers
- decoders, codec modules and JPEG engines
- the camera and ESP-NOW

### 8.2 Exit paths

1. `main()` returns or `papp_exit(code)` is called (from a worker thread through `THRD.app_exit`) →
   destructors → the App Manager (`manager_task`) tears down.
2. A stop request: HOME when no menu can open, the menu's **Quit to home**, or DevLink `stop`.
   `lx_app_stop(grace)` raises the exit flag, so `papp_exit_requested()` turns true and blocking calls
   return `PAPP_E_EXIT`. It then waits the grace period (2 s from the menu); if the app hasn't exited by
   then, the teardown is forced.
3. Teardown (`teardown()` in `lx_app.c`) runs in this order:
   - Suspend the app's tasks at a moment when the service busy count is 0. This is tried every 5 ms, up to
     400 times; an app stuck inside a service call reboots the board.
   - Delete the tasks.
   - `lx_svc_end_run()` frees what the app left, in this order: IRQ first (no interrupt may run app code
     after this), rumble off, tracked allocations and code blocks, directories and files, surfaces, audio
     streams, threads and sync objects, ESP-NOW, NET, BLE, USB host, PWR, camera, codecs, USB device.
   - Unmap the alias and free the image, the FAST block and the stack.

   The log reports what was reclaimed ("reclaimed N allocations (B bytes) and F files left by the app") and
   the free memory after it. An exit code of `PAPP_EXIT_RELAUNCH` ('RELA') starts the same app again, fresh
   and without arguments (an emulator's "Exit game").
4. Hand-off (UI v5, PR #106): `papp_ui_open_app(target, arg)` checks and queues the next app (an app id,
   looked up by manifest in `/sd/apps/<dir>` and `/sd/apps/<folder>/<dir>`, or a `/sd/apps/...papp` path)
   and exits with `PAPP_EXIT_OPEN_APP`; the app manager tears the app down (exit code 0) and starts the
   target with `arg` as argv[1], the home screen staying away meanwhile. A target that then fails to load
   is reported in a message box on the home screen. `papp_ui_open_store(id)` exits the same way and the
   home screen opens the Store on that app's page. Errors (`PAPP_E_ARG`, `PAPP_E_NOT_FOUND`,
   `PAPP_E_LIMIT`) come back before anything happens, so the app keeps running.

### 8.3 Crashes

A fault in app code goes through the ESP-IDF panic handler (unrecoverable). It is made *diagnosable*:

- At launch the loader fills a crash record in `.noinit` memory: the app's path, the exec base, and the
  SLOW and FAST bases and sizes. The panic writes a core dump to the `coredump` partition.
- After the reset the home screen names the app that crashed, and start-at-boot is skipped.
- `papp_dev.py crash --elf app.elf` reads the record and the dump over DevLink and turns the addresses into
  `function:line` with `addr2line`. Apps are linked at 0, so an offset is a link address.
- A crash inside a codec module isn't decoded that way: the record knows the app's image only.

---

## 9. SDK (`papp-sdk/`)

```
papp-sdk/
  include/papp/papp.h  the one header apps include (manifest macro, PAPP_FAST tags, the API of every
                       interface); it includes components/papp_abi/include/papp_abi.h
  runtime/crt0.c       _papp_start: papp_rt_init → .init_array → main(argc, argv) → .fini_array; papp_exit
          module_crt0.c entry of a codec module: constructors, fills a papp_codec_module_t, no main
          papp_api.c   the import table and the C wrappers around each interface
          libc_glue.c  --libc: newlib syscalls on FS/MEM/THRD (stdio on the card, malloc → MEM, retarget
                       locks, per-thread reent; -DPAPP_HEAP_ARENA_MB = TLSF heap arena in PSRAM)
          mini_libc.c  without --libc: a small libc (memory and string functions, formatting)
          tlsf/        TLSF allocator (BSD)
  ld/papp.ld           SLOW at 0 (.text .rodata .init/.fini_array .data .bss), FAST at 0x10000000
  tools/papp_build.py  compile + link + pack (--name --src --inc --libc --module --out); reads version.txt,
                       copies icon.png
        papp_pack.py   ELF → .papp v2 (sections, imports, manifest, relocations, CRCs, validation)
```

Only the `riscv32-esp-elf` toolchain and Python with pyelftools are needed, not an ESP-IDF project. Larger
apps have a `build.py` that calls `papp_build.build()`; `apps/build_all.py` builds every app that has one.

Two compatibility layers sit on the SDK: `apps/common/odroid` (the RetroESP32 emulator cores) and
`apps/common/v1compat` (the v1 games). Apps are deployed and debugged with `tools/papp_dev.py` (§7.8).

Minimal app:

```c
#include "papp/papp.h"

PAPP_MANIFEST(.id = "demo.bounce", .name = "Bounce", .version = PAPP_APP_VERSION, .main_stack = 16384);

int main(int argc, char **argv)
{
    papp_surface_t *s = papp_disp_surface_create(&(papp_surface_cfg_t){
        .width = 320, .height = 240, .format = PAPP_PIXFMT_RGB565,
        .scale = PAPP_SCALE_FIT_ASPECT, .buffers = 2 });
    while (!papp_exit_requested()) {
        papp_gamepad_t pad; papp_input_gamepad(0, &pad);
        int stride; uint16_t *fb = papp_disp_lock(s, &stride);
        draw(fb, stride, &pad);
        papp_disp_present(s);
    }
    return 0;   /* everything is reclaimed by the launcher anyway */
}
```

```
python papp-sdk/tools/papp_build.py --name bounce --src apps/bounce/main.c
python tools/papp_dev.py --port COM9 deploy build/apps/bounce/bounce.papp
```

---

## 10. Compatibility with existing `.papp` v1 binaries

v1 apps were linked at absolute `0x4A000000` with no relocations, and there is no binary v1 loader (D10).
The four v1 games (Doom, Quake, Duke Nukem 3D, OpenTyrian) were rebuilt instead. `apps/common/v1compat`
implements the v1 `app_services_t` table on the SDK, so their glue code builds unchanged and they run as
PAPP v2 apps (frames go to the PPA without a copy, through DISP v3 `present_ext`).

---

## 11. Key decisions

| # | Decision | Outcome |
|---|---|---|
| D1 | Relocation on host (custom format) vs on-device ELF loading | **Host**: `papp_pack.py` + a small loader (§5.4) |
| D2 | Interface vtables + import table vs per-symbol dynamic linking | **Interfaces** (§6) |
| D3 | Executable internal SRAM (FAST region) mechanism | **Spike B:** `ESP_SYSTEM_PMP_IDRAM_SPLIT=n` + a `MALLOC_CAP_EXEC` block per app (cap `CONFIG_LX_APP_FAST_MAX_KB`, default 192 KB); FAST that doesn't fit goes to PSRAM. Cost: no W^X on internal RAM |
| D4 | L2 cache 128 KB vs 256 KB | **128 KB.** 256 KB speeds PSRAM-heavy work like FAST does (128 KB/frame streaming case: 2.45 → 1.74 ms/frame) but costs 130 KB internal SRAM (490 → 360 KB free) |
| D5 | Forced kill of app threads | **Allowed**, between service calls (busy count), because drivers are behind launcher queues |
| D6 | libc in apps: toolchain newlib (static) vs launcher-exported libc | **Static newlib** + the SDK's `libc_glue.c` |
| D7 | Fixed codec rate + mixer vs per-app I2S rate | **Fixed rate + resampler** (§7.4) |
| D8 | Launcher UI toolkit | **LVGL 9.2** for the home screen (0.9.0); app-facing screens (browser, menus) on the light `lx_gfx` renderer so they draw over apps cheaply |
| D9 | Emulators: PAPP vs keep OTA | **PAPP**: every emulator, from NES to Neo Geo and GBA with a JIT, runs as an app; there are no emulator OTA images |
| D10 | v1 binary compatibility | **No**: the ports were rebuilt on `v1compat` (§10) |

---

## 12. Risks

| Risk | Impact | Mitigation |
|---|---|---|
| PSRAM-XIP + FAST region not fast enough for SNES/Genesis/NeoGeo | Emulators stay on OTA | Spike B early; keep OTA path as fallback "native firmware" app type |
| Executable SRAM requires weakening PMP W^X | Less memory protection | Only the reserved arena is RWX; rest unchanged |
| Cross-region relocation edge cases (relaxation, `JAL` across regions) | Load-time crashes | `--no-relax`; packer rejects unsupported relocs at build time; conformance tests |
| Forced kill while app holds a launcher-owned mutex | Launcher deadlock | Tracked mutexes are force-released/destroyed at teardown; launcher never shares mutexes with apps |
| Second board has a very different display (SPI, RGB, no DSI) | Compositor assumptions break | BSP `display_info` + compositor path without flip (copy) from day one; port board #2 before freezing ABI |
| ABI frozen too early | Painful v3 | Keep ABI "v2-preview" until second board + four ports + one emulator run on it |
