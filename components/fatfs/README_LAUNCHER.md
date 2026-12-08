# fatfs (copy of ESP-IDF v5.5.6 components/fatfs, with exFAT on and a 1-bit SD fallback)

This copy overrides IDF's component (it is in EXTRA_COMPONENT_DIRS) and differs from it in three places.

## exFAT (`src/ffconf.h`)

ESP-IDF builds FatFs with exFAT off (`FF_FS_EXFAT 0`, no Kconfig option), so cards of 64 GB and more,
which come formatted as exFAT, did not mount.

- `#define FF_FS_EXFAT 1`
- `FF_USE_LABEL` is 0 or 1 instead of `CONFIG_FATFS_USE_LABEL`, which is undefined when the option is
  off: the exFAT code in ff.c uses it in a C expression, where IDF's own build (exFAT off) never does.

## GPT partition tables (`src/ffconf.h`, `diskio/*.c`)

USB drives partitioned with GPT (as Windows and macOS format larger sticks) did not mount: FatFs reads
GPT only with 64-bit sector numbers (NonaSuomy, PR #115).

- `#define FF_LBA64 1` (needs exFAT, which is on). `LBA_t` becomes 64-bit; IDF's `ff_diskio_impl_t`
  still passes 32-bit sector numbers to the drivers, enough for 2 TB with 512-byte sectors.
- `GET_SECTOR_COUNT` in diskio_sdmmc.c, diskio_wl.c and diskio_rawflash.c writes an `LBA_t`, not a
  `DWORD`: FatFs reads 64 bits there (only f_mkfs / f_fdisk use it, and the launcher formats nothing,
  but half a value would make f_mkfs pick a wrong size and GPT).

## 1-bit fallback (`diskio/diskio_sdmmc.c`, `diskio/diskio_sdmmc.h`)

When a 4-bit read or write of an SD card fails with a timeout or CRC error, `ff_sdmmc_fall_back()`
moves the card to the 1-bit bus, which needs only D0, and repeats the transfer once. The card then
stays 1-bit until the next boot. `ff_sdmmc_bus_fell_back()` reports it; Settings and DevLink `info`
(`sd_1bit`) show it.

Seen on a Guition 7" with a v3.2 chip, probably a bad contact on D1–D3. After a multi-block write the
card doesn't answer the controller's automatic STOP and stays in the receive state. Every later write
then times out (0x107, card status 0x...d00) until a reboot. The recovery:

1. Send STOP (CMD12) by hand until CMD13 reports the transfer state.
2. Send ACMD6 for 1 bit.
3. Set the host slot to 1 bit.

A timeout on a card that is already 1-bit (fallen back, or wired that way) gets the same STOP and
wait, then the transfer is repeated on the same bus; a failed multi-block write is repeated sector by
sector. A card wired 1-bit from boot (the Elecrow AIO) always writes sector by sector (CMD24): its
CMD25 writes keep leaving it in the receive state (from NonaSuomy's #68).

It does neither a card re-init (CMD0) nor a controller reset: the controller is shared with the C6
on SDIO slot 1. A reset hit the C6's running transfers and hung the board. A re-init left the
controller "hardware locked" (0x1000) for every later command.

The fallback calls three functions from IDF's sdmmc component that its headers don't install
(`sdmmc_send_cmd`, `sdmmc_send_cmd_set_bus_width`, `sdmmc_send_cmd_send_status`, from
`sdmmc/sdmmc_common.h`). It declares them itself; check that they still exist after an IDF update.

## Moving to another ESP-IDF version

Copy the new version's `components/fatfs` here (without test_apps, host_test, test_fatfsgen), make the
two `ffconf.h` changes, and carry the diskio_sdmmc changes over (they are marked "launcher").
