# USB Host component (ESP-IDF v5.5.6 plus selective endpoint claims)

This is ESP-IDF v5.5.6's `components/usb` from upstream commit
`880a203ae603d08a94d06aa01e0d6761958e5e9e`, with the launcher change below. The
upstream `host_test/` and `test_apps/` trees are omitted. The launcher finds this
copy through `EXTRA_COMPONENT_DIRS` in `launcher/CMakeLists.txt`, so builds use it
without modifying the ESP-IDF installation.

## Launcher change

The stock `usb_host_interface_claim()` allocates a host endpoint channel for every
endpoint in an interface. `usb_host_interface_claim_endpoint()` lets a client claim
only the endpoint addresses it needs. The first call creates the interface claim;
additional calls can add endpoints on the same alternate setting. The existing
whole-interface call remains unchanged and claims all endpoints.

The interface's endpoint array is sparse for selective claims. Claim/release paths
therefore skip null entries when maintaining the host's idle endpoint list and when
checking or freeing the interface. The launcher USBH PAPP2 interface appends an
optional `claim_endpoint` callback and reports version 2; apps must check the
interface version/size before using it. The service records packet sizes only for
the claimed endpoints.

## Launcher change: channels lent between control and bulk pipes

`hcd_dwc.c`: the controller has a small fixed set of channels, and with several drives
behind a hub (each with control, bulk IN and bulk OUT pipes) plus pads and the hub itself,
they ran out. Control and bulk pipes now take a channel when an URB is submitted
(`pipe_channel_alloc` in `hcd_urb_enqueue`) and give it back when their last URB is dequeued
(`pipe_channel_free`), keeping the data toggle in `saved_pid`. Interrupt and isochronous pipes
(pads, mice, hubs) still take theirs in `hcd_pipe_alloc` and keep it until `hcd_pipe_free`:
they queue a new URB after every report, and setting up or freeing a periodic channel rewrites
the periodic frame list (synced with `CACHE_SYNC_FRAME_LIST` after each change). A bulk URB
that finds no free channel fails with `ESP_ERR_NOT_SUPPORTED`.

## Updating to another ESP-IDF version

1. Start with that version's clean `components/usb` source.
2. Copy it here, leaving out `host_test/`, `test_apps/`, and other test-only trees.
3. Port the channel lending in `hcd_dwc.c` (above) and the selective endpoint claim changes in `include/usb/usb_host.h`,
   `usb_host.c`, `components/lx_loader/lx_svc_usbh.c`, and
   `components/papp_abi/include/papp_abi.h`.
4. Update the upstream commit recorded above, then build the launcher against the
   target ESP-IDF and exercise both whole-interface and selective claims.

Do not apply a patch to a shared ESP-IDF installation. This vendored component is
the project-local override and should be the only copy changed for this feature.
