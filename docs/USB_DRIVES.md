# USB drives

A USB stick, floppy drive or card reader on the board's USB host port is mounted at `/usb`, `/usb1`,
`/usb2` or `/usb3`. Apps may also call the first one `/usb0`: the services that take a path from an app
(FS, the file browser, `open_app`, the camera, the demuxer) treat `/usb0/...` as `/usb/...`. Up to four mass-storage devices can stay mounted at the same time. FAT12/16/32
and exFAT work (the launcher's FatFS copy, `components/fatfs`); NTFS and others show a mount error.
ISO9660 CDs and DVDs are exposed as read-only trees at the corresponding USB root.

Status: Multi-device mounts are implemented in this PR. The three-device floppy/flash/optical test is still required on hardware.

## What uses it

| Where | What |
|---|---|
| Apps | Nothing new: the FS service opens any path, e.g. `/usb/roms/nes/game.nes` or `/usb2/ATOMINST/DUKE3D.GRP` |
| File browser (`papp_ui_pick_file`, the emulators) | A **USB / Disc** button in the footer (touch, or F2 on a keyboard) while media is available and the app's root is on the SD card: `/sd/roms/nes` becomes `/usb/roms/nes`, or `/usb` if the drive has no such folder. **SD card** goes back. Saves stay on the SD card (`save_dir`) |
| Files app | Two independent panes with SD and per-device USB selectors. Each attached stick, floppy, CD or DVD appears separately, so the panes can browse/copy between different devices and SD. ISO9660 discs are read-only; writable FAT media allow copying in either direction. |
| Home screen | The SD panel's third line shows `USB 12.3 GB free` (green), or why a drive isn't mounted (orange) |
| Settings | An info line (label, free space, high or full speed), device count, and an **Eject USB media** button |
| Launcher update | `/usb/update/launcher.bin` is offered like `/sd/update/launcher.bin` (the SD card's wins), at boot and when the drive is plugged in on the home screen |
| Wi-Fi file manager | **SD card** / **USB drive** buttons at the top |
| DevLink | `info.usb_drive` remains as the primary-drive compatibility field; `info.usb_drives` lists each mounted/present device and its root path. `ls /usb2`, `get`, and `put` work like SD paths |

## How it works

- `components/lx_usbdisk`: espressif/usb_host_msc 1.3.1 (pinned) finds mass-storage devices and speaks
  SCSI over bulk-only transport. The FatFS mount is our own instead of `msc_host_vfs_register`:
  - its disk read hands FatFS's whole multi-sector read to one USB transfer, whose buffer it grows to that
    size in internal DMA RAM (a 1 MB `fread` = a 1 MB internal allocation, which fails). Ours sends 16 KB at a time.
  - a pulled stick fails pending I/O at once (`s_gone`), and the volume is unmounted 300 ms later.
- Tasks: usb_host_msc's event task, and `lx_usbdisk`, which installs, mounts, unmounts and counts free space
  (FAT32 without a valid FSInfo sector reads the whole FAT for that: seconds at full speed; the screens show
  the last count meanwhile).
- `CONFIG_FATFS_VOLUME_COUNT` 5 (SD card plus four USB volumes), `CONFIG_FATFS_USE_LABEL` for volume names.
- ISO9660 discs that do not mount as FAT are read through SCSI sectors without registering a writable VFS.
  The PAPP file service provides bounded directory listings, file sizes, seeking and read-only file handles.

## Speed: high speed unless a hub is in use

IDF has no transaction translator, so pads behind a high-speed hub don't work; until now the port was held
at full speed (12 Mbit/s, about 1 MB/s for a drive) all the time. Now (`components/lx_input/lx_input_usb.c`):

1. The port starts at high speed (IDF's own setup).
2. `CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK`: the filter sees every device's descriptor, hubs included. A
   hub (class 9) arriving at high speed is turned away and `s_fs_mode` is set; 0.5 s later the port is powered
   off, and the ALL_FREE that follows powers it on (powering on at once fails: the refused hub is still being
   released). For 3 s after that the empty port does not count as "hub gone".
3. The hub enumerates again at full speed, with the pads behind it (the old settings: FS-only bit, 30000-clock
   frames, the PHY's FS end-of-packet and low-speed preamble bits).
4. When the port is empty again (ALL_FREE with nothing connected), the next device gets high speed. Going
   back restores IDF's values: FS-only bit off, 3750-clock microframes, the PHY bits as they were at start-up.

A stick behind a hub therefore runs at full speed. `/sd/config/usb_full_speed.txt` (any content) = full speed
always, as before this change.

## Testing checklist

Results 2026-12-08: 7" v1.x (COM10, 16 GB Toshiba TransMemory FAT32 straight on the port) and 7" v3.2 (COM6,
on-board hub 214b:7260 with a low-speed keyboard + Xbox One pad).

- [x] Boot with a hub: hub turned away, port at full speed, keyboard (low speed) + Xbox pad behind it work. First
      try looped (the port counted as empty right after our own power cycle, so high speed came back): fixed
- [x] Stick straight on the port (v1.x): mounted at high speed; home line, `info`, `ls /usb`
- [x] Stick behind the hub (v3): mounted at full speed, the pads still work; Settings line says full speed
- [x] Speed, 16 MB file, 1 MB freads: high speed read 8.6 MB/s, write 2.9 MB/s (the SD card read 7.7 MB/s);
      full speed read 1.08 MB/s, write 1.19 MB/s. Copies match
- [x] Game Boy game from `/usb/roms/gb` through the browser's USB button (F2)
- [x] Pull the stick while an app reads it in a loop: the read fails at once, no panic, "drive removed"; plugged
      back it is mounted again and the app's next open works. (The interrupted pass ended as a short read,
      without ferror, in the app)
- [x] Pull/replug 3 times behind the hub: mounted every time (IDF's hub driver logs "EXT_PORT: Error on port" on
      some plugs, then enumerates). Once, the stick's first plug into the hub was not seen at all; a replug worked
- [x] Stick in at boot (v3, behind the hub): mounted at boot
- [x] Eject in Settings: "can be removed now", 10 KB internal RAM back
- [x] exFAT stick behind the hub (v3): mounted, works
- [ ] NTFS stick (orange "not FAT32 or exFAT"), a card reader with no card
- [ ] Bluetooth dongle straight on the port (high speed now)
- [ ] GBA (paged) / Neo Geo / Media Player from the stick
- [ ] Files written by the web file manager intact on a PC
- [ ] `/usb/update/launcher.bin` offered and installed
- [ ] `usb_full_speed.txt` gives the old behaviour
- [ ] USB floppy drive with a FAT12 disk: Files lists the disk and copies files in both directions
- [ ] USB CD/DVD drive with an ISO9660 disc: Files browses nested folders, shows details/previews text, and copies to SD; disc writes are rejected
- [ ] USB floppy, flash drive and CD/DVD drive connected together: each mounts at a different `/usb*` path, the Files selectors show all three, and copies work between panes/SD
