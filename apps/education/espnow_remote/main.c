/*
 * ESP-NOW Remote — boards and small ESP32 nodes talk straight to each other by radio, without a
 * router or an address (the launcher's ESPN interface, 0.39+, and the C6 firmware "-lx1").
 * Every board running this app shares one Control state (mode, level, LED, message, as BLE Remote and
 * Wi-Fi Remote): change it on any board and the others follow within a few milliseconds. The Nodes
 * screen lists everything heard on the channel: other boards, and ESP32 / C3 / C6 / S3 nodes sending
 * sensor readings or button presses.
 *
 * Packets (any ESP-NOW device on the same channel can join; all broadcast, little endian):
 *   "LXRS" [rev u32][mode][level][led][name 12, NUL padded][message, up to 32]
 *          a board's state: sent on every change and every 2 s. The highest rev wins (equal: the
 *          higher MAC), so all boards end up with the same values.
 *   "LXRC" [what][mode][level][led][message...]   a node's command: what = 1 mode, 2 level, 4 LED,
 *          8 message (REMOTE_* bits); the board applies those fields and sends its new state
 *   "LXRH" hello: every board answers with its state at once
 *   anything else: a node's text ("T=21.5", "button 2"): shown in the log and on the Nodes screen
 *
 * Channel: a board on a Wi-Fi network uses the network's channel; boards without one use channel 1.
 * Nodes must be on the same channel.
 *
 * Pad: L1 / R1 tab, UP / DOWN mode, LEFT / RIGHT level, A LED, Y hello, START menu.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "papp/papp.h"
#include "edu_ui.h"

/* An education app: built into SDcard/apps/Education (apps/education/build.py) and the Store */
PAPP_MANIFEST(.id = "edu.espnowremote", .name = "ESP-NOW Remote", .version = PAPP_APP_VERSION,
              .main_stack = 16384);

#define MAX_NODES  16
#define HEARTBEAT_US 2000000
#define NAME_LEN   12

enum { TAB_CONTROL, TAB_NODES };
enum { H_HELLO = 1, H_CLEAR };

typedef struct {
    uint8_t mac[6];
    char    name[NAME_LEN + 1];          /* a board's name, else "" */
    char    last[28];                    /* a node's last text */
    int8_t  rssi;
    uint32_t packets;
    int64_t seen_us;
} node_t;

static const papp_if_espn_t *en;
static papp_espn_info_t s_info;
static bool s_on, s_quit;
static char s_status[96] = "Starting ESP-NOW...";
static char s_name[NAME_LEN + 1];
static int s_tab = TAB_CONTROL;
static node_t s_nodes[MAX_NODES];
static int s_nnodes;
static int64_t s_next_beat;
static uint32_t s_sent, s_got;

static void mac_str(char *o, const uint8_t *m)
{
    snprintf(o, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static node_t *node_for(const uint8_t *mac)
{
    for (int i = 0; i < s_nnodes; i++)
        if (!memcmp(s_nodes[i].mac, mac, 6)) return &s_nodes[i];
    int i = s_nnodes < MAX_NODES ? s_nnodes++ : 0;
    if (s_nnodes == MAX_NODES)                  /* full: the one heard longest ago goes */
        for (int j = 1; j < MAX_NODES; j++)
            if (s_nodes[j].seen_us < s_nodes[i].seen_us) i = j;
    memset(&s_nodes[i], 0, sizeof(node_t));
    memcpy(s_nodes[i].mac, mac, 6);
    return &s_nodes[i];
}

/* ── Sending ─────────────────────────────────────────────────────────────── */

static void send_state(void)
{
    if (!s_on) return;
    uint8_t p[4 + 4 + 3 + NAME_LEN + REMOTE_MSG_MAX];
    memcpy(p, "LXRS", 4);
    memcpy(p + 4, &remote.rev, 4);
    p[8] = remote.mode;
    p[9] = remote.level;
    p[10] = remote.led;
    memset(p + 11, 0, NAME_LEN);
    memcpy(p + 11, s_name, strlen(s_name));
    size_t ml = strlen(remote.msg);
    memcpy(p + 11 + NAME_LEN, remote.msg, ml);
    if (en->send(NULL, p, 11 + NAME_LEN + ml) > 0) s_sent++;
    s_next_beat = papp_time_us() + HEARTBEAT_US;
}

static void send_hello(void)
{
    if (!s_on) return;
    if (en->send(NULL, "LXRH", 4) > 0) s_sent++;
    ui_log(1, "hello to everyone on channel %u", s_info.channel);
}

/* A local change (screen, pad): the others hear it at once */
static void changed(int what)
{
    if (what) send_state();
}

/* ── Receiving ───────────────────────────────────────────────────────────── */

static void on_state(node_t *n, const papp_espn_rx_t *rx, const uint8_t *p, int len)
{
    if (len < 11 + NAME_LEN) return;
    uint32_t rev;
    memcpy(&rev, p + 4, 4);
    memcpy(n->name, p + 11, NAME_LEN);
    n->name[NAME_LEN] = 0;
    bool newer = rev > remote.rev || (rev == remote.rev && memcmp(rx->mac, s_info.mac, 6) > 0);
    if (!newer) return;
    int what = 0;
    char msg[REMOTE_MSG_MAX + 1] = { 0 };
    int ml = len - 11 - NAME_LEN;
    memcpy(msg, p + 11 + NAME_LEN, (size_t)(ml > REMOTE_MSG_MAX ? REMOTE_MSG_MAX : ml));
    if (p[8] < 3 && p[8] != remote.mode) { remote.mode = p[8]; what |= REMOTE_MODE; }
    if (p[9] <= 100 && p[9] != remote.level) { remote.level = p[9]; what |= REMOTE_LEVEL; }
    if ((p[10] != 0) != (remote.led != 0)) { remote.led = p[10] != 0; what |= REMOTE_LED; }
    if (strcmp(msg, remote.msg)) { strcpy(remote.msg, msg); what |= REMOTE_MSG; }
    remote.rev = rev;                            /* the same clock as the sender: not remote_changed */
    if (what) {
        snprintf(remote.source, sizeof(remote.source), "Last change: %s", n->name[0] ? n->name : "a board");
        ui_log(0, "%s: %s%s%s%s", n->name, what & REMOTE_MODE ? "mode " : "", what & REMOTE_LEVEL ? "level " : "",
               what & REMOTE_LED ? "LED " : "", what & REMOTE_MSG ? "message" : "");
    }
}

static void on_command(node_t *n, const uint8_t *p, int len)
{
    if (len < 8) return;
    int what = 0, ask = p[4];
    if ((ask & REMOTE_MODE) && p[5] < 3) { remote.mode = p[5]; what |= REMOTE_MODE; }
    if ((ask & REMOTE_LEVEL) && p[6] <= 100) { remote.level = p[6]; what |= REMOTE_LEVEL; }
    if (ask & REMOTE_LED) { remote.led = p[7] != 0; what |= REMOTE_LED; }
    if (ask & REMOTE_MSG) {
        int ml = len - 8 > REMOTE_MSG_MAX ? REMOTE_MSG_MAX : len - 8;
        memcpy(remote.msg, p + 8, (size_t)ml);
        remote.msg[ml] = 0;
        what |= REMOTE_MSG;
    }
    char m[18], who[40];
    mac_str(m, n->mac);
    snprintf(who, sizeof(who), "node %s", m + 9);
    remote_changed(what, who);
    ui_log(0, "%s: command %d", who, ask);
    changed(what);
}

static void on_text(node_t *n, const uint8_t *p, int len)
{
    int k = 0;
    for (int i = 0; i < len && k < (int)sizeof(n->last) - 1; i++)
        n->last[k++] = isprint(p[i]) ? (char)p[i] : '.';
    n->last[k] = 0;
    char m[18];
    mac_str(m, n->mac);
    ui_log(0, "%s: %s", m, n->last);
}

static void receive(void)
{
    static uint8_t buf[PAPP_ESPN_MAX_LEN];
    papp_espn_rx_t rx;
    int len;
    for (int i = 0; i < 32 && (len = en->recv(&rx, buf, sizeof(buf), 0)) >= 0; i++) {
        s_got++;
        node_t *n = node_for(rx.mac);
        n->rssi = rx.rssi;
        n->packets++;
        n->seen_us = papp_time_us();
        if (len >= 4 && !memcmp(buf, "LXRS", 4)) on_state(n, &rx, buf, len);
        else if (len >= 4 && !memcmp(buf, "LXRC", 4)) on_command(n, buf, len);
        else if (len == 4 && !memcmp(buf, "LXRH", 4)) {
            if (!n->name[0]) ui_log(0, "hello from a board");
            send_state();
        } else on_text(n, buf, len);
    }
    papp_espn_sent_t s;
    while (en->sent(&s, 0) == 1) {}              /* broadcasts only: nothing to wait for */
}

/* ── Start ───────────────────────────────────────────────────────────────── */

static void start(void)
{
    en = papp_espn();
    if (!en) {
        snprintf(s_status, sizeof(s_status), "This launcher has no ESP-NOW (0.39 or newer)");
        return;
    }
    if (en->info(&s_info) != PAPP_E_OK || !s_info.present) {
        snprintf(s_status, sizeof(s_status), "The Wi-Fi chip needs the launcher's firmware (Settings > Update)");
        return;
    }
    int r = en->start(1);
    if (r != PAPP_E_OK) {
        snprintf(s_status, sizeof(s_status), "ESP-NOW didn't start (%d)", r);
        return;
    }
    en->info(&s_info);
    snprintf(s_name, sizeof(s_name), "P4-%02X%02X", s_info.mac[4], s_info.mac[5]);
    snprintf(s_status, sizeof(s_status), "%s on channel %u%s", s_name, s_info.channel,
             s_info.joined ? " (the Wi-Fi network's)" : "");
    ui_log(2, "ESP-NOW on channel %u, this board is %s", s_info.channel, s_name);
    s_on = true;
    send_hello();
}

/* ── Screen ──────────────────────────────────────────────────────────────── */

static void act(int id, int x)
{
    if (id >= UI_ID_TAB && id < UI_ID_TAB + 2) s_tab = id - UI_ID_TAB;
    else if (id == UI_ID_CLOSE) s_quit = true;
    else if (id == H_HELLO) send_hello();
    else if (id == H_CLEAR) ui_log_clear();
    else changed(remote_act(id, x));
}

static void draw_nodes(void)
{
    char b[64], m[18];
    int64_t now = papp_time_us();
    ui_rrect(20, 112, 760, 200, 18, C_PANEL);
    ui_text_l(ui_small, 40, 140, "HEARD ON THE CHANNEL", C_FAINT);
    ui_button(452, 120, 156, 40, "Hello", C_RAISED, H_HELLO);
    ui_button(616, 120, 156, 40, "Clear log", C_RAISED, H_CLEAR);
    snprintf(b, sizeof(b), "packets sent %u, received %u", (unsigned)s_sent, (unsigned)s_got);
    ui_text_l(ui_small, 40, 292, b, C_FAINT);
    if (!s_nnodes) ui_text_l(ui_small, 40, 196, s_on ? "Nobody yet: start this app on another board" : s_status, C_DIM);
    int shown = 0;
    for (int i = 0; i < s_nnodes && shown < 4; i++) {
        node_t *n = &s_nodes[i];
        int y = 182 + shown++ * 27;
        mac_str(m, n->mac);
        ui_text_l(ui_small, 40, y, n->name[0] ? n->name : "node", n->name[0] ? C_TEXT : C_ORANGE);
        ui_text_l(ui_small, 140, y, m, C_DIM);
        snprintf(b, sizeof(b), "%d dBm", n->rssi);
        ui_text_l(ui_small, 360, y, b, n->rssi > -70 ? C_GREEN : n->rssi > -85 ? C_ORANGE : C_RED);
        int ago = (int)((now - n->seen_us) / 1000000);
        snprintf(b, sizeof(b), "%u, %ds ago", (unsigned)n->packets, ago);
        ui_text_l(ui_small, 460, y, b, ago < 5 ? C_DIM : C_FAINT);
        ui_text_n(ui_small, 610, ui_line_top(ui_small, y), n->last, 99, C_TEXT, 770);
    }
    ui_log_draw(20, 322, 760, 142, "Packets from boards and nodes appear here");
}

static void draw(papp_surface_t *s)
{
    static const char *const tabs[2] = { "Control", "Nodes" };
    int live = 0;
    for (int i = 0; i < s_nnodes; i++) live += papp_time_us() - s_nodes[i].seen_us < 5000000;
    char st[128];
    if (s_on) snprintf(st, sizeof(st), "%s, %d heard in the last 5 s", s_status, live);
    else snprintf(st, sizeof(st), "%s", s_status);
    ui_begin(s);
    ui_bar("ESP-NOW", tabs, 2, s_tab, st, !s_on ? C_RED : live ? C_GREEN : C_ORANGE, s_on && !live);
    if (s_tab == TAB_CONTROL) remote_draw(s_on ? "Change here: every board follows" : s_status);
    else draw_nodes();
    ui_end(s);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    papp_surface_t *s = ui_open();
    if (!s) return 1;
    draw(s);
    start();

    uint32_t prev = 0;
    while (!papp_exit_requested() && !s_quit) {
        if (s_on) {
            receive();
            if (papp_time_us() >= s_next_beat) send_state();
        }
        papp_gamepad_t gp = { 0 };
        papp_input_gamepad(0, &gp);
        uint32_t press = gp.buttons & ~prev;
        prev = gp.buttons;
        if (press & PAPP_BTN_L1) s_tab = TAB_CONTROL;
        if (press & PAPP_BTN_R1) s_tab = TAB_NODES;
        if (press & PAPP_BTN_Y) send_hello();
        changed(remote_pad(press));
        if (press & (PAPP_BTN_START | PAPP_BTN_X)) {
            static const char *const items[] = { "Control", "Nodes", "Exit" };
            int r = papp_ui_menu("ESP-NOW Remote", items, 3, s_tab);
            if (r == 2) break;
            if (r >= 0) s_tab = r;
            prev = 0xFFFFFFFFu;
            ui_touch_reset();
            continue;
        }
        ui_touch(s, act);
        draw(s);
    }
    if (s_on) en->stop();
    papp_disp_surface_destroy(s);
    return 0;
}
