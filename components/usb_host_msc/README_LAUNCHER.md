# usb_host_msc (launcher copy)

Copy of Espressif's `espressif/usb_host_msc` **1.3.1** (esp-usb, `host/class/msc/usb_host_msc`,
commit c9789fb) with USB floppy drives added. `components/lx_usbdisk/idf_component.yml` points
to it with `override_path`. Redo these changes when moving to a newer upstream version.

## Changes

- **UFI command set (subclass 0x04)** accepted next to SCSI (0x06), over bulk-only (0x50) or
  CBI (Control/Bulk/Interrupt, protocol 0x00) (`msc_host.c`, interface search). The interface
  descriptor's subclass and protocol are kept in `msc_config_t`.
- **Endpoints found by type**: bulk IN/OUT plus, for CBI, the interrupt IN endpoint and its max
  packet size (`extract_config_from_descriptor`; upstream assumed exactly two bulk endpoints).
- **`msc_interrupt_transfer`** (`msc_host.c`): reads the CBI status, rounded up to whole packets
  of the interrupt endpoint (IDF refuses IN transfers that aren't).
- **CBI commands** (`msc_scsi_bot.c`, `cbi_execute_command`): command block sent with the ADSC
  class request (UFI blocks padded to 12 bytes), optional bulk data, then the 2-byte status on
  the interrupt endpoint. A stalled bulk stage clears that endpoint's halt; a timeout or a failed
  status read does the CBI Command Block Reset (SEND DIAGNOSTIC 1D 04 FF..) and clears both bulk
  halts, so one bad sector doesn't leave the drive stuck until it is replugged.
- **READ FORMAT CAPACITIES** for UFI drives (floppies may not answer READ CAPACITY without it).
- **READ(10) / WRITE(10)** send a 10-byte command block length to SCSI drives (upstream sent 12
  for READ(10)) and 12 to UFI drives. `SCSI_CMD_START_STOP Unit` typo fixed.
- The two "checking USB device" / "MSC candidate" log lines are `ESP_LOGD`.

`components/lx_usbdisk/lx_usbdisk.c` `is_drive()` (devices already plugged in at start-up)
accepts the same interfaces as the interface search above.
