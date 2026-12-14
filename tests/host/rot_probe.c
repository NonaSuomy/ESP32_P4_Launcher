/*
 * rot_probe — exercises rdr.c's coordinate mapping on the host.
 *
 *   page|rot|w|h            page size in page coordinates
 *   cover|rot|n|total       pixels painted by filling the whole page
 *   origin|rot|x|y          surface pixel that page (0,0) lands on
 *   map|rot|u|v|x|y         surface pixel that page (u,v) lands on
 *   unmap|rot|x|y|u|v       page pixel recovered from that surface pixel
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdr.h"

#define SW 800
#define SH 480

static uint16_t buf[SW * SH];

static int count_color(uint16_t c)
{
    int n = 0;
    for (int i = 0; i < SW * SH; i++) if (buf[i] == c) n++;
    return n;
}

/* draws one page pixel and reports where it landed */
static void probe(int rot, const char *tag, int u, int v, uint16_t mark)
{
    memset(buf, 0, sizeof buf);
    rdr_begin(buf, SW, rot);
    rdr_fill(u, v, 1, 1, mark);
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++)
            if (buf[y * SW + x] == mark) {
                printf("%s|%d|%d|%d|%d|%d\n", tag, rot, u, v, x, y);
                return;
            }
    printf("%s|%d|%d|%d|-1|-1\n", tag, rot, u, v);
}

int main(void)
{
    const uint16_t mark = 0xF81F;
    int rots[3] = { 0, 1, 3 };

    for (int k = 0; k < 3; k++) {
        int r = rots[k];
        memset(buf, 0, sizeof buf);
        rdr_begin(buf, SW, r);
        printf("page|%d|%d|%d\n", r, rdr_w(), rdr_h());
        rdr_fill(0, 0, rdr_w(), rdr_h(), mark);
        printf("cover|%d|%d|%d\n", r, count_color(mark), SW * SH);

        probe(r, "origin", 0, 0, mark);
        probe(r, "map", 37, 211, mark);

        int x = 0, y = 0;
        {
            int u = 37, v = 211;
            memset(buf, 0, sizeof buf);
            rdr_begin(buf, SW, r);
            rdr_fill(u, v, 1, 1, mark);
            for (int j = 0; j < SH; j++)
                for (int i = 0; i < SW; i++)
                    if (buf[j * SW + i] == mark) { x = i; y = j; }
        }
        int uu = 0, vv = 0;
        rdr_unmap(x, y, &uu, &vv);
        printf("unmap|%d|%d|%d|%d|%d\n", r, x, y, uu, vv);
    }
    return 0;
}
