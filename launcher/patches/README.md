# ESP-IDF USB endpoint claim patch

The USB Host component in ESP-IDF v5.5.6 claims every endpoint on an interface
at once. On hosts with limited HCD channels, that can prevent a class driver
from opening the interface even when it only needs a subset of its endpoints.
This patch adds `usb_host_interface_claim_endpoint()` so a client can reserve
endpoints individually. The existing whole-interface API keeps its behavior.

The launcher USBH PAPP2 interface appends an optional `claim_endpoint` callback
that forwards to this API. Apps can test the interface size before using the
callback, preserving compatibility with launchers that predate it.

## Apply to ESP-IDF

This patch targets ESP-IDF v5.5.6. From the root of that ESP-IDF checkout, run:

```sh
git apply --unidiff-zero /path/to/ESP32_P4_Launcher/launcher/patches/usb-host-selective-endpoint-claim.patch
```

The patch applies to an unmodified v5.5.6 checkout. It is already applied if
`git apply --unidiff-zero --check --reverse` succeeds. The launcher firmware
and any PAPP2 app using selective endpoint claims must be built against the
patched ESP-IDF.
