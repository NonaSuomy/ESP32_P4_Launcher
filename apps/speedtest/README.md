# Speedtest

A native PAPP2 network diagnostic for the ESP32-P4 Launcher. **Mode: Ookla**
discovers nearby Ookla Speedtest servers. **Mode: Local** finds the Python test
server on the same LAN and measures the P4-to-computer path without relying on a
remote test server. Both modes measure latency, download throughput, and upload
throughput using one connection per direction.

## Controls

- **A / touch:** Activate the focused control, including the storage target selector.
- **D-pad / left stick:** Move focus.
- **Retries:** The on-screen selector cycles through 0–3 additional attempts for transient discovery, network, and server failures. Storage, space, and memory errors stop immediately.
- **B:** Cancel a running test or close the server picker.
- **X:** Exit to the launcher.
- **Change Server:** The button beside Mode opens the Ookla server picker and is hidden in Local mode, where the local server is discovered automatically.
- **Y:** Also opens the Ookla server picker.

## Local LAN mode

Run the included helper on a computer on the same LAN as the P4:

```sh
python3 tools/speedtest_local_server.py
```

Use `--trace-upload` to log host-side upload receive rates in 500 ms windows
while diagnosing throughput variation.

In the app, select **Mode: Local**, then start the test. The app locates the
server with a UDP broadcast and sends both download and upload traffic to it.
The helper listens on TCP port 8765 and UDP port 8766 by default; allow both
ports through the computer's firewall. Use `--port` and `--discovery-port` to
change them. The helper serves generated test bytes in memory and discards
upload bodies; it does not save test data. If the router blocks broadcast
traffic between wireless clients, Local mode may not find the computer.

## I/O target

The **I/O** button cycles through **PSRAM**, **SD card**, **SRAM**, and **USB drive**. Downloads and uploads use the selected target. SD and USB tests use a temporary hidden file under `/sd` or `/usb`, capped at a 16 MiB rolling download buffer. Before opening the upload connection, the app reads the payload into PSRAM, then sends it continuously in 4 KiB chunks. The storage read time is included in the upload result, while preloading prevents slow storage reads from pausing an active network request. They require 17 MiB free (including 1 MiB headroom). The app checks available space when a target is selected and again before a test. USB testing requires the launcher’s USB-drive support and a mounted FAT32 or exFAT drive.

The PSRAM option uses a rolling receive buffer and a generated upload buffer. The SRAM option uses a 16 KiB rolling buffer in internal SRAM for both directions; it repeats that small generated payload to fill the upload request, so it tests SRAM-backed transfers without reserving a large block of scarce internal memory. The app checks that at least 24 KiB of internal SRAM is free before starting and reports the available amount. Network and selected-target access are included in the measured throughput.

During a test, a compact progress dial shows 0–100% and elapsed time. Server discovery and connection checks are variable, so the dial advances by completed phases rather than promising an exact finish time.
The live throughput graphs use half-second windows to make short TCP send bursts
less visually abrupt while still showing sustained stalls.
Uploads send 16 KiB chunks to reduce per-call overhead on the hosted Wi-Fi path.
The speed needle is smoothed for display and uses a continuous scale; the measured
number and test calculations remain unchanged.

The final upload rate uses the payload-send interval; the wait for the server's HTTP response is recorded separately and does not lower the Mbps result. SD/USB tests also include the time to read the prepared payload from the selected storage target. The app displays the launcher-selected interface as soon as it can read network status and refreshes it while open. On boards with Ethernet, the launcher prefers wired Ethernet when it has a DHCP address.

If an Ookla server's upload endpoint rejects TLS, the app reports whether the
certificate or TLS handshake failed. Diagnostics include the connection phase
and numeric error only; server-identifying details are omitted from logs. Upload
connections follow the scheme and port advertised for that test endpoint.

Ookla mode needs Internet access. Local mode only needs the P4 and computer on
the same LAN. Local mode uploads 8 MiB for a longer sustained-path check;
Ookla mode keeps the 512 KiB request size. Neither mode sends results to a PAX
or project server.

For device validation, `--autotest-local-usb` and `--autotest-local-psram` start
Local mode directly with the respective I/O target selected.
