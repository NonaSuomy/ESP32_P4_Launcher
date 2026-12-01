# ESP-NOW for apps (ESPN interface, launcher 0.39)

ESP-NOW sends short packets straight between Espressif chips by MAC address: no access point, no
connection, no IP. An app on the board can talk to

- **smart home / IoT nodes**: an ESP32 / C3 / C6 / S3 with a sensor, a relay, a light or a button, on a
  battery for months (a node wakes, sends 20 bytes, sleeps);
- **remotes**: a hand-held ESP32 with buttons that drives an app on the board;
- **other boards** running the launcher: games for 2..20 players, chat, sharing a score table.

The interface is in `components/papp_abi/include/papp_abi.h` (ESPN), the design in `docs/ARCHITECTURE.md`
§7.12, the test app in `apps/espnow_test`. `apps/education/espnow_remote` (ESP-NOW Remote, in the Education
folder and the Store) is a complete example: every board on the channel shares one remote (mode, level, LED,
message), and a node can drive it with an 8-byte packet (the protocol is at the top of its main.c).

## What the board needs

ESP-NOW runs in the board's Wi-Fi chip (the ESP32-C6), whose stock esp_hosted firmware can't do it. The
launcher has its own build of that firmware, version **"2.12.13-lx1"**: Settings > Update offers it with
the launcher (it takes a minute, then the board restarts). `info()` says `present = 0` until then.

| board | ESP-NOW |
|-------|---------|
| Guition 7" (v1.x and v3.2 chips) | tested (the table below) |
| Guition 4.3" | the same C6 on SDIO and the same esp_hosted: expected to work, not tested yet |
| M5Stack Tab5 | the same esp_hosted 2.12.13 (Tab5 preset): not tested yet |
| Elecrow kit | its C6 is on SPI: no release C6 image yet |
| Waveshare 3.5" | esp_hosted 1.4: no |

## Using it

```c
const papp_if_espn_t *en = papp_espn();          // NULL before launcher 0.39
papp_espn_info_t ei;
if (!en || en->info(&ei) != PAPP_E_OK || !ei.present) { /* no ESP-NOW here */ }
en->start(1);                                     // channel 1 (ignored while on a Wi-Fi network)
en->send(NULL, "hello", 5);                       // broadcast: every board / node on the channel
papp_espn_rx_t rx; uint8_t buf[250];
int n = en->recv(&rx, buf, sizeof(buf), 100);     // n bytes from rx.mac, rx.rssi, rx.broadcast
int id = en->send(rx.mac, "hi", 2);               // unicast: the peer is added by itself
papp_espn_sent_t s;
while (en->sent(&s, 0) == 1) { /* s.id == id: s.status OK / NO_ACK / FAILED */ }
```

- **send** only queues the packet (16 places) and returns at once with an id; `sent()` later says
  whether a unicast packet was acknowledged. At most 6 packets are in flight on the C6 at a time.
- **recv** keeps the last 64 packets that came in (`stats.rx_dropped` counts what didn't fit).
- **Channel**: every board and node in a group must be on one Wi-Fi channel. A board on a Wi-Fi network
  uses the network's (`info.joined = 1`); boards in one home on one router are on the same one. A node
  that isn't on the network must use that channel too (or the boards leave Wi-Fi off and all use start(1)).
- **Encryption**: `set_pmk(16 bytes)` then `add_peer({.mac, .encrypt = 1, .lmk})` on both sides (at most
  6 encrypted peers). Broadcast is never encrypted.
- **Air rate**: 24 Mbps after `start()` (a 1470-byte packet ~0.6 ms on the air, no losses between boards a
  few metres apart). `set_rate(NULL or mac, PAPP_ESPN_RATE_*)` changes it: `PAPP_ESPN_RATE_1M` is ESP-NOW's
  own, with the longest range (nodes across the house or the garden) but ~12 ms for 1470 bytes; 54 Mbps
  lost packets even at 2 m. The receiver needs no setting.
- **Size**: up to 1470 bytes (ESP-NOW v2). Nodes on ESP-IDF before 5.4 or the Arduino core 2.x speak v1 and
  take 250 bytes: keep packets for them at `PAPP_ESPN_V1_LEN`.
- Teardown stops ESP-NOW and forgets the peers; the next app starts clean.

## An ESP32 node that talks to the board (ESP-IDF)

```c
// A sensor node: sends its reading to the board every 10 s on the router's channel (here 6)
#include "esp_now.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
static const uint8_t BOARD[6] = { 0x7c, 0x0c, 0x5f, 0xda, 0x99, 0x9c };   // info().mac of the board
void app_main(void)
{
    nvs_flash_init();
    esp_netif_init(); esp_event_loop_create_default();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg); esp_wifi_set_mode(WIFI_MODE_STA); esp_wifi_start();
    esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE);
    esp_now_init();
    esp_now_peer_info_t p = { .channel = 0, .ifidx = WIFI_IF_STA };
    memcpy(p.peer_addr, BOARD, 6);
    esp_now_add_peer(&p);
    for (;;) {
        char msg[32];
        int n = snprintf(msg, sizeof(msg), "T=%.1f", read_temperature());
        esp_now_send(BOARD, (uint8_t *)msg, n);
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
```

The board's app sees `recv()` return "T=21.5" with the node's MAC; it answers with `send(rx.mac, ...)`
(a node that sleeps between readings should wait ~50 ms for an answer after it sends).

A button node for ESP-NOW Remote needs no board address at all: it broadcasts a command and every board
running the app follows it (`esp_now_add_peer` with FF:FF:FF:FF:FF:FF first):

```c
static const uint8_t ALL[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
uint8_t cmd[8] = { 'L', 'X', 'R', 'C', 4 /* REMOTE_LED */, 0, 0, led_on };
esp_now_send(ALL, cmd, sizeof(cmd));                       // the LED on every board
uint8_t lvl[8] = { 'L', 'X', 'R', 'C', 2 /* REMOTE_LEVEL */, 0, 75, 0 };
esp_now_send(ALL, lvl, sizeof(lvl));                       // level 75
```

Any other packet (say "T=21.5") shows up on the app's Nodes screen with the node's MAC and signal.

## Measured (two Guition 7" boards, v3.2 sending, v1.x answering, one network on channel 1, 2 m apart)

`apps/espnow_test`: `pong` on one board, `ping` / `flood` on the other (`enc` = encrypted peers, `rate=0` = 1 Mbps, `rate=5` = 54 Mbps; these runs were before 24 Mbps became the default).

| test | 1 Mbps | 54 Mbps |
|------|------------------|---------|
| ping 32 bytes, round trip min / avg | 8.5 / 9.2 ms, 0 lost in 100 | 7.5 / 8.1 ms, 0 lost in 100 |
| ping 1470 bytes, round trip min / avg | 34 / 38 ms, 0 lost in 50 | 21.5 / 22.5 ms, 0 lost in 50 |
| flood 250 bytes (one way, acknowledged) | 297 packets/s = 72 KB/s, 0 lost | 560..610 packets/s = 140 KB/s, 0 lost |
| flood 1470 bytes | (~12 ms of air each) | 505..514 packets/s = 738 KB/s, 0 lost |
| encrypted (`enc`) | ping 9.5 ms | flood 1470 bytes 732 KB/s, 0 lost |
| a send to the C6 (RPC over SDIO) | ~1.7 ms on the v3.2 board, ~4.8 ms on the v1.x | |

The other way round (the v1.x board sending) a send takes ~5..6 ms: ping 32 bytes 10.8 ms, flood 250 bytes
at 54 Mbps 149 packets/s. Flood 1470 bytes from it: 1 Mbps 73 packets/s (the air time), 6 and 24 Mbps
~145 packets/s (its send time), all acknowledged; 54 Mbps 5..33 % not acknowledged, and exactly those
never arrived. 54 Mbps has the least margin: 24 Mbps is the safer fast rate between two boards.

With the 24 Mbps default (both ways, 0 not acknowledged): ping 32 bytes 7.3 ms (v3.2 sending) / 10.3 ms
(v1.x sending); flood 1470 bytes 539 packets/s = 773 KB/s (v3.2) / 146 packets/s = 209 KB/s (v1.x).

In every flood the receiving app got every packet (`rx dropped 0`). A plain packet sent to a board that
has the sender as an encrypted peer is dropped by ESP-NOW (0 of 30 answered), as it should be.

(A round trip is four messages between a P4 and its C6 and two flights on the air. esp_hosted's own log
of every RPC on the C6's console cost ~9 ms a packet until the extension turned it down; one SDIO message
per received packet overflowed the P4's receive at ~500 packets/s until the C6 packed them, see
ARCHITECTURE §7.12.)
