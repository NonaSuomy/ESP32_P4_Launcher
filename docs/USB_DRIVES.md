# USB drives

A USB stick or card reader on the board's USB host port is mounted at `/usb`. FAT12/16/32 and exFAT
work (the launcher's FatFS copy, `components/fatfs`); NTFS and others show "not FAT32 or exFAT".
One drive at a time: the first one plugged in. Others wait until it is removed or ejected.

Status: **prototype, not yet tested on a board** (branch `feature/usb-drive`).

## What uses it

| Where | What |
|---|---|
| Apps | Nothing new: the FS service opens any path, so `/usb/roms/nes/game.nes` works in every app |
| File browser (`papp_ui_pick_file`, the emulators, Files) | A **USB** button in the footer (touch, or F2 on a keyboard) while a drive is mounted and the app's root is on the SD card: `/sd/roms/nes` becomes `/usb/roms/nes`, or `/usb` if the drive has no such folder. **SD card** goes back. Saves stay on the SD card (`save_dir`) |
| Home screen | The SD panel's third line shows `USB 12.3 GB free` (green), or why a drive isn't mounted (orange) |
| Settings | An info line (label, free space, high or full speed) and an **Eject USB** button |
| Launcher update | `/usb/update/launcher.bin` is offered like `/sd/update/launcher.bin` (the SD card's wins), at boot and when the drive is plugged in on the home screen |
| Wi-Fi file manager | **SD card** / **USB drive** buttons at the top |
| DevLink | `info` has `usb_drive` {present, mounted, high_speed, total, free, label, product, error}; `ls /usb`, `get`, `put` work as on the card |

## How it works

- `components/lx_usbdisk`: espressif/usb_host_msc 1.3.1 (pinned) finds mass-storage devices and speaks
  SCSI over bulk-only transport. The FatFS mount is our own instead of `msc_host_vfs_register`:
  - its disk read hands FatFS's whole multi-sector read to one USB transfer, whose buffer it grows to that
    size in internal DMA RAM (a 1 MB `fread` = a 1 MB internal allocation, which fails). Ours sends 16 KB at a time.
  - a pulled stick fails pending I/O at once (`s_gone`), and the volume is unmounted 300 ms later.
- Tasks: usb_host_msc's event task, and `lx_usbdisk`, which installs, mounts, unmounts and counts free space
  (FAT32 without a valid FSInfo sector reads the whole FAT for that: seconds at full speed; the screens show
  the last count meanwhile).
- `CONFIG_FATFS_VOLUME_COUNT` 3 (SD card, USB drive, one spare), `CONFIG_FATFS_USE_LABEL` for the volume name.

## Speed: high speed unless a hub is in use

IDF has no transaction translator, so pads behind a high-speed hub don't work; until now the port was held
at full speed (12 Mbit/s, about 1 MB/s for a drive) all the time. Now (`components/lx_input/lx_input_usb.c`):

1. The port starts at high speed (IDF's own setup).
2. `CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK`: the filter sees every device's descriptor, hubs included. A
   hub (class 9) arriving at high speed is turned away, `s_fs_mode` is set, and the port is power-cycled.
3. The hub enumerates again at full speed, with the pads behind it (the old settings: FS-only bit, 30000-clock
   frames, the PHY's FS end-of-packet and low-speed preamble bits).
4. When the port is empty again (ALL_FREE with nothing connected), the next device gets high speed. Going
   back restores IDF's values: FS-only bit off, 3750-clock microframes, the PHY bits as they were at start-up.

A stick behind a hub therefore runs at full speed. `/sd/config/usb_full_speed.txt` (any content) = full speed
always, as before this change.

## Testing checklist

Not done yet; all on the board:

- [ ] Boot with nothing on the port; pads, keyboard, the Bluetooth dongle straight on the port (high speed now: was full speed)
- [ ] Hub with pads (and a low-speed pad): log "high-speed hub ... full speed", then the pads work; unplug the hub,
      log "high speed allowed again"
- [ ] FAT32 stick straight on the port: home line, Settings line says high speed, `papp_dev.py info`, `ls /usb`
- [ ] exFAT stick, NTFS stick (orange "not FAT32 or exFAT"), a card reader with no card
- [ ] Stick in at boot (mounted by the address scan in `lx_usbdisk_start`)
- [ ] NES/GB ROM from `/usb/roms/...` through the browser's USB button; saves land on the SD card
- [ ] Large read: a GBA ROM (paged) and a Neo Geo set from the stick; speed at high and at full speed
- [ ] Media Player: a video from `/usb`
- [ ] Pull the stick while an app reads from it: the app gets errors, no panic; plug it back: mounted again
- [ ] Eject in Settings, then pull; files written by the web file manager are intact on a PC
- [ ] `/usb/update/launcher.bin` offered and installed
- [ ] Internal RAM: `papp_dev.py info` free_internal with and without a stick (one 16 KB transfer buffer expected)
- [ ] `usb_full_speed.txt` gives the old behaviour
