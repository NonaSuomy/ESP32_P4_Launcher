/* Host-side driver for the GIP parser: reads one hex packet per line on stdin and prints
 * what lx_gip.c made of it. Built and driven by test_gip_parse.py; never runs on the board. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lx_gip.h"

static size_t unhex(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    while (*s && n < cap) {
        while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == ',') s++;
        if (!*s) break;
        char pair[3] = { s[0], s[1], 0 };
        if (!s[1]) break;
        out[n++] = (uint8_t)strtoul(pair, NULL, 16);
        s += 2;
    }
    return n;
}

int main(void)
{
    char line[1024];
    uint8_t buf[512];
    while (fgets(line, sizeof line, stdin)) {
        size_t n = unhex(line, buf, sizeof buf);
        if (!n) { puts("ERR"); continue; }

        lx_gip_input_t in;
        if (lx_gip_parse_input(buf, n, 3000, &in)) {
            printf("input buttons=%08X lt=%u rt=%u lx=%d ly=%d rx=%d ry=%d\n",
                   in.buttons, in.lt, in.rt, in.lx, in.ly, in.rx, in.ry);
            continue;
        }
        bool home = false;
        if (lx_gip_parse_vkey(buf, n, &home)) { printf("vkey home=%d\n", home); continue; }

        lx_gip_hdr_t h;
        if (lx_gip_header(buf, n, &h)) {
            uint8_t ack[LX_GIP_ACK_LEN];
            size_t alen = lx_gip_build_ack(&h, ack, sizeof ack);
            printf("hdr cmd=%02X flags=%02X seq=%u len=%u acklen=%zu", h.cmd, h.flags, h.seq, h.len, alen);
            for (size_t i = 0; i < alen; i++) printf(" %02X", ack[i]);
            putchar('\n');
            continue;
        }
        puts("none");
    }
    return 0;
}
