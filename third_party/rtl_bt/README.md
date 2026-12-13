# Realtek RTL8761B(U) Bluetooth firmware

From linux-firmware (git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git,
commit 1de22a39246513ce431de0971a6376093a94c5c1), unmodified:

| File | From | SHA-256 |
|---|---|---|
| rtl8761bu_fw.bin | rtl_bt/rtl8761bu_fw.bin | 1d7a9597349ad89344fa16c1913d3e39e9a12e966e417ca16871bc79bbe59edb |
| rtl8761bu_config.bin | rtl_bt/rtl8761bu_config.bin | 6c28a3f07c6a30ed208c4b64862a23f02b7d93543ea980edd24df16bab45095f |
| LICENCE.rtlwifi-firmware.txt | LICENSES/LICENCE.rtlwifi-firmware.txt | |

Copyright (c) 2010, Realtek Semiconductor Corporation. Redistributable in binary form under
LICENCE.rtlwifi-firmware.txt (copied here; the notice is also in README.md, Credits and licensing).

The launcher embeds both .bin files (components/lx_loader, boards with Bluedroid) and sends the
patch for the dongle's ROM version to its RAM at every start (lx_bt_usb.c rtl_load, the same steps
as Linux's btrtl.c): RTL8761BU dongles (TP-Link UB500, ASUS USB-BT500, many no-name "BT 5.0/5.3"
sticks) run without it from ROM only. Nothing is written to the dongle's flash.
