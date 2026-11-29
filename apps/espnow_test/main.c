/*
 * ESPN test (ESP-NOW between two boards, launcher 0.39+ with the C6's launcher firmware). Args:
 *   info                                     what the board has
 *   pong [secs] [channel] [enc]              answers: every "P.." packet goes back to its sender as "R.."
 *                                            (unicast), "H" (hello, broadcast) gets "R" by broadcast
 *   ping [count] [size] [channel] [enc]      finds a pong board (broadcast hello), then count unicast pings
 *                                            of size bytes: round trip, lost, send reports. Exit 0 = < 5% lost
 *   flood [secs] [size] [channel] [enc]      sends unicast packets to the pong board as fast as send() takes
 *                                            them: delivered per second (the pong side doesn't answer "F")
 *   say <text> [count]                       broadcasts text count times (1 s apart): an IoT node for ESP-NOW Remote
 *   remote <what> <mode> <level> <led> [msg] broadcasts an ESP-NOW Remote command ("LXRC", what = 1 mode,
 *                                            2 level, 4 LED, 8 message)
 *   hang                                     broadcasts and waits in recv without ever looking at the exit
 *                                            request: the launcher's forced stop must end it and clean up
 *   enc = both sides use encrypted peers (the same PMK / LMK); rate=N = air rate PAPP_ESPN_RATE_N (0 = 1 .. 5 = 54 Mbps)
 */
#include "papp/papp.h"

PAPP_MANIFEST(.id = "test.espnow", .name = "ESP-NOW test", .version = PAPP_APP_VERSION, .main_stack = 16384,
              .flags = PAPP_MF_HIDDEN);

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const papp_if_espn_t *en;
static const uint8_t PMK[16] = "launcher-pmk-016";
static const uint8_t LMK[16] = "launcher-lmk-016";
static bool s_enc;
static int s_rate = -1;                  /* rate=N: PAPP_ESPN_RATE_N for broadcast and every peer */

static void mac_str(char *o, const uint8_t *m)
{
    snprintf(o, 18, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static int start(uint8_t channel)
{
    papp_espn_info_t ei;
    int r = en->info(&ei);
    char m[18];
    mac_str(m, ei.mac);
    papp_log("espn: info %d: present %u, mac %s, channel %u, joined %u, max %u\n", r, ei.present, m, ei.channel,
             ei.joined, ei.max_len);
    if (r != PAPP_E_OK || !ei.present) return -1;
    int64_t t = papp_time_us();
    r = en->start(channel);
    en->info(&ei);
    papp_log("espn: start(%u) -> %d in %lld ms, channel %u\n", channel, r, (papp_time_us() - t) / 1000, ei.channel);
    if (r != PAPP_E_OK) return -1;
    if (s_enc) papp_log("espn: set_pmk -> %d\n", en->set_pmk(PMK));
    if (s_rate >= 0) papp_log("espn: set_rate(%d) -> %d\n", s_rate, en->set_rate(NULL, (uint8_t)s_rate));
    return 0;
}

static void add_enc_peer(const uint8_t *mac)
{
    papp_espn_peer_t p = { .encrypt = 1, .rate = (uint8_t)(s_rate > 0 ? s_rate : 0) };
    memcpy(p.mac, mac, 6);
    memcpy(p.lmk, LMK, 16);
    char m[18];
    mac_str(m, mac);
    papp_log("espn: add encrypted peer %s -> %d\n", m, en->add_peer(&p));
}

static void report_stats(void)
{
    papp_espn_stats_t st;
    en->stats(&st);
    papp_log("espn: stats: sent %u, delivered %u, no ack %u, failed %u, received %u, rx dropped %u\n",
             (unsigned)st.sent, (unsigned)st.delivered, (unsigned)st.no_ack, (unsigned)st.failed,
             (unsigned)st.received, (unsigned)st.rx_dropped);
}

static int pong(int secs)
{
    static uint8_t buf[PAPP_ESPN_MAX_LEN];
    uint8_t known[8][6];
    int nknown = 0;
    uint32_t answered = 0, floods = 0, flood_bytes = 0;
    int64_t end = papp_time_us() + (int64_t)secs * 1000000;
    while (papp_time_us() < end) {
        papp_espn_rx_t rx;
        int n = en->recv(&rx, buf, sizeof(buf), 200);
        if (n == PAPP_E_EXIT) break;
        if (n <= 0) continue;
        if (buf[0] == 'F') {
            floods++;
            flood_bytes += (uint32_t)n;
            continue;
        }
        if (buf[0] != 'P' && buf[0] != 'H') continue;
        if (s_enc) {
            bool seen = false;
            for (int i = 0; i < nknown; i++) seen |= !memcmp(known[i], rx.mac, 6);
            if (!seen && nknown < 8) {
                add_enc_peer(rx.mac);
                memcpy(known[nknown++], rx.mac, 6);
            }
        }
        bool hello = buf[0] == 'H';
        if (hello) {
            char m[18];
            mac_str(m, rx.mac);
            papp_log("espn: hello from %s (rssi %d, ch %u)\n", m, rx.rssi, rx.channel);
        }
        buf[0] = 'R';
        /* a hello is answered by broadcast: never encrypted, so a pinger that hasn't added this board as an
         * encrypted peer yet can read it */
        int r = en->send(hello ? NULL : rx.mac, buf, (size_t)n);
        if (r > 0) answered++;
    }
    papp_log("espn: pong: answered %u, flood packets %u (%u bytes)\n", (unsigned)answered, (unsigned)floods,
             (unsigned)flood_bytes);
    report_stats();
    return 0;
}

/* Broadcast hellos until a pong board answers: its MAC into peer */
static bool find_peer(uint8_t *peer)
{
    static uint8_t buf[64];
    for (int tries = 0; tries < 50 && !papp_exit_requested(); tries++) {
        en->send(NULL, "H", 1);
        int64_t end = papp_time_us() + 200000;
        while (papp_time_us() < end) {
            papp_espn_rx_t rx;
            int n = en->recv(&rx, buf, sizeof(buf), 50);
            if (n >= 1 && buf[0] == 'R') {
                memcpy(peer, rx.mac, 6);
                char m[18];
                mac_str(m, peer);
                papp_log("espn: found %s after %d hellos (rssi %d)\n", m, tries + 1, rx.rssi);
                return true;
            }
        }
    }
    return false;
}

static int ping(int count, int size)
{
    static uint8_t buf[PAPP_ESPN_MAX_LEN], in[PAPP_ESPN_MAX_LEN];
    uint8_t peer[6];
    if (!find_peer(peer)) {
        papp_log("espn: no pong board answered\n");
        return 3;
    }
    if (s_enc) add_enc_peer(peer);
    if (size < 8) size = 8;
    if (size > PAPP_ESPN_MAX_LEN) size = PAPP_ESPN_MAX_LEN;
    for (int i = 0; i < size; i++) buf[i] = (uint8_t)(i * 7);
    int got = 0, bad = 0;
    int64_t rmin = 1 << 30, rmax = 0, rsum = 0;
    for (int i = 0; i < count && !papp_exit_requested(); i++) {
        buf[0] = 'P';
        memcpy(buf + 1, &i, 4);
        int64_t t0 = papp_time_us();
        int id = en->send(peer, buf, (size_t)size);
        if (id <= 0) {
            papp_log("espn: send %d -> %d\n", i, id);
            continue;
        }
        int64_t end = t0 + 300000;
        while (papp_time_us() < end) {
            papp_espn_rx_t rx;
            int n = en->recv(&rx, in, sizeof(in), 20);
            int seq;
            if (n < 5 || in[0] != 'R') continue;
            memcpy(&seq, in + 1, 4);
            if (seq != i) continue;
            int64_t rtt = papp_time_us() - t0;
            if (n != size || memcmp(in + 5, buf + 5, (size_t)size - 5)) bad++;
            got++;
            rsum += rtt;
            if (rtt < rmin) rmin = rtt;
            if (rtt > rmax) rmax = rtt;
            break;
        }
        papp_delay_ms(10);
    }
    papp_espn_sent_t s;
    int reports = 0, ok = 0;
    while (en->sent(&s, 0) == 1) {
        reports++;
        ok += s.status == PAPP_ESPN_SENT_OK;
    }
    papp_log("espn: ping %d x %d bytes%s: %d answered, %d lost, %d corrupt; rtt min %lld avg %lld max %lld us; "
             "%d send reports, %d ok\n", count, size, s_enc ? " (encrypted)" : "", got, count - got, bad,
             got ? rmin : 0, got ? rsum / got : 0, rmax, reports, ok);
    report_stats();
    return (count - got) * 20 <= count && !bad ? 0 : 1;
}

static int flood(int secs, int size)
{
    static uint8_t buf[PAPP_ESPN_MAX_LEN];
    uint8_t peer[6];
    if (!find_peer(peer)) {
        papp_log("espn: no pong board answered\n");
        return 3;
    }
    if (s_enc) add_enc_peer(peer);
    if (size < 1) size = 1;
    if (size > PAPP_ESPN_MAX_LEN) size = PAPP_ESPN_MAX_LEN;
    memset(buf, 0x5A, (size_t)size);
    buf[0] = 'F';
    papp_espn_stats_t a, b;
    en->stats(&a);
    int64_t t0 = papp_time_us(), end = t0 + (int64_t)secs * 1000000;
    int queued = 0, full = 0;
    while (papp_time_us() < end && !papp_exit_requested()) {
        int r = en->send(peer, buf, (size_t)size);
        if (r > 0) queued++;
        else if (r == PAPP_E_LIMIT) full++;
        papp_espn_sent_t s;
        while (en->sent(&s, 0) == 1) {}
    }
    papp_delay_ms(300);                         /* the last reports */
    en->stats(&b);
    double dt = (papp_time_us() - t0) / 1e6;
    uint32_t del = b.delivered - a.delivered;
    papp_log("espn: flood %d s x %d bytes%s: queued %d (%d times full), delivered %u = %.0f packets/s, %.1f KB/s, "
             "no ack %u, failed %u\n", secs, size, s_enc ? " (encrypted)" : "", queued, full, (unsigned)del,
             del / dt, del * (double)size / dt / 1024, (unsigned)(b.no_ack - a.no_ack), (unsigned)(b.failed - a.failed));
    report_stats();
    return del > 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "info";
    for (int i = 2; i < argc; i++) {
        s_enc |= !strcmp(argv[i], "enc");
        sscanf(argv[i], "rate=%d", &s_rate);
    }
    en = papp_espn();
    if (!en) {
        papp_log("espn: this launcher has no ESPN interface (0.39+)\n");
        return 2;
    }
    int a2 = argc > 2 ? atoi(argv[2]) : 0, a3 = argc > 3 ? atoi(argv[3]) : 0, a4 = argc > 4 ? atoi(argv[4]) : 0;
    int r;
    if (!strcmp(mode, "info")) {
        papp_espn_info_t ei;
        r = en->info(&ei);
        char m[18];
        mac_str(m, ei.mac);
        papp_log("espn: info %d: present %u, mac %s, channel %u, joined %u, max %u\n", r, ei.present, m,
                 ei.channel, ei.joined, ei.max_len);
        return r == PAPP_E_OK && ei.present ? 0 : 4;
    }
    if (!strcmp(mode, "pong")) {
        if (start((uint8_t)a3)) return 4;
        r = pong(a2 ? a2 : 30);
    } else if (!strcmp(mode, "ping")) {
        if (start((uint8_t)a4)) return 4;
        r = ping(a2 ? a2 : 100, a3 ? a3 : 32);
    } else if (!strcmp(mode, "flood")) {
        if (start((uint8_t)a4)) return 4;
        r = flood(a2 ? a2 : 5, a3 ? a3 : 250);
    } else if (!strcmp(mode, "say") && argc > 2) {
        if (start(0)) return 4;
        int count = argc > 3 ? atoi(argv[3]) : 1;
        for (int i = 0; i < count && !papp_exit_requested(); i++) {
            papp_log("espn: say \"%s\" -> %d\n", argv[2], en->send(NULL, argv[2], strlen(argv[2])));
            if (i + 1 < count) papp_delay_ms(1000);
        }
        papp_delay_ms(200);
        r = 0;
    } else if (!strcmp(mode, "remote") && argc > 5) {
        if (start(0)) return 4;
        uint8_t p[8 + 32] = { 'L', 'X', 'R', 'C', (uint8_t)atoi(argv[2]), (uint8_t)atoi(argv[3]),
                              (uint8_t)atoi(argv[4]), (uint8_t)atoi(argv[5]) };
        size_t n = 8;
        if (argc > 6) {
            size_t ml = strlen(argv[6]) > 32 ? 32 : strlen(argv[6]);
            memcpy(p + 8, argv[6], ml);
            n += ml;
        }
        papp_log("espn: remote command -> %d\n", en->send(NULL, p, n));
        papp_delay_ms(200);
        r = 0;
    } else if (!strcmp(mode, "hang")) {
        if (start(0)) return 4;
        static uint8_t buf[PAPP_ESPN_MAX_LEN];
        papp_log("espn: hanging (sending broadcasts, ignoring the exit request)\n");
        for (;;) {
            en->send(NULL, "Z", 1);
            papp_espn_rx_t rx;
            en->recv(&rx, buf, sizeof(buf), 1000);
        }
    } else {
        papp_log("espn: modes: info | pong [secs] [ch] | ping [count] [size] [ch] | flood [secs] [size] [ch] | hang (+ enc, rate=N)\n");
        return 2;
    }
    en->stop();
    return r;
}
