/*
 * Media byte source: an http(s) download in a thread of its own, into a ring of RING
 * bytes holding the file's bytes [lo, hi). The player reads at file offsets; a read
 * outside what is held (MP4 index at the end, a seek) ends the transfer and starts a
 * range request there. Servers without ranges (200 to a range request) are read from
 * the start only.
 *
 * Part of the NetSurf port for the ESP32-P4 Launcher. GPL-2.0, like NetSurf.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <papp/papp.h>

#include "utils/errors.h"
#include "utils/nsurl.h"
#include "utils/useragent.h"

#include "media.h"

#define RING (2u << 20)
#define KEEP (768u << 10)        /* kept behind the reader's position (video read after the sound ahead of it) */
#define NEAR (512u << 10)          /* a read this far past hi waits instead of seeking */
#define IO_MS 15000
#define NO_SEEK UINT64_MAX

struct msrc {
    const papp_if_net_t *net;
    nsurl *url;                  /* after redirects */
    bool https;
    char host[256];
    uint16_t port;
    char *path;                  /* path + query */
    char mime[64];
    uint64_t total;
    bool ranges;

    uint8_t *ring;
    papp_mutex_t *lock;
    uint64_t lo, hi;             /* held: [lo, hi) (lock) */
    uint64_t rd;                 /* the reader's last position (lock) */
    uint64_t want;               /* seek request (lock) */
    bool eof;                    /* hi is the end of the file (lock) */
    int err;                     /* sticky error after retries (lock) */
    char errtext[96];

    papp_thread_t *th;
    volatile bool quit;
    volatile bool *cancel;

    /* thread side */
    papp_sock_t *s;
    uint8_t buf[8192];
    size_t have, pos;
    int64_t left;                /* body bytes left (-1: until close) */
    bool chunked;
    int64_t chunk_left;
};

static void set_err(msrc_t *m, int e, const char *t)
{
    papp_mutex_lock(m->lock);
    m->err = e;
    snprintf(m->errtext, sizeof m->errtext, "%s", t);
    papp_mutex_unlock(m->lock);
}

static bool stop(msrc_t *m)
{
    return m->quit || (m->cancel && *m->cancel);
}

static void sclose(msrc_t *m)
{
    if (m->s)
        m->net->close(m->s);
    m->s = NULL;
    m->have = m->pos = 0;
}

static int sfill(msrc_t *m)
{
    if (m->pos < m->have)
        return (int)(m->have - m->pos);
    m->pos = m->have = 0;
    for (int waited = 0; waited < IO_MS; waited += 250) {
        if (stop(m))
            return PAPP_E_EXIT;
        int r = m->net->recv(m->s, m->buf, sizeof m->buf, 250);
        if (r == PAPP_E_TIMEOUT)
            continue;
        if (r < 0)
            return r;
        m->have = r;
        return r;
    }
    return PAPP_E_TIMEOUT;
}

static int sline(msrc_t *m, char *out, size_t max)
{
    size_t n = 0;
    for (;;) {
        int r = sfill(m);
        if (r <= 0)
            return r == 0 ? PAPP_E_RESET : r;
        while (m->pos < m->have) {
            char c = m->buf[m->pos++];
            if (c == '\n') {
                if (n && out[n - 1] == '\r')
                    n--;
                out[n] = 0;
                return (int)n;
            }
            if (n + 1 < max)
                out[n++] = c;
        }
    }
}

static bool set_url(msrc_t *m, nsurl *u)
{
    lwc_string *scheme = nsurl_get_component(u, NSURL_SCHEME);
    lwc_string *host = nsurl_get_component(u, NSURL_HOST);
    lwc_string *port = nsurl_get_component(u, NSURL_PORT);
    lwc_string *path = nsurl_get_component(u, NSURL_PATH);
    lwc_string *query = nsurl_get_component(u, NSURL_QUERY);
    bool ok = scheme && host;
    if (ok) {
        m->https = strcasecmp(lwc_string_data(scheme), "https") == 0;
        ok = m->https || strcasecmp(lwc_string_data(scheme), "http") == 0;
        snprintf(m->host, sizeof m->host, "%s", lwc_string_data(host));
        m->port = port ? (uint16_t)atoi(lwc_string_data(port)) : (m->https ? 443 : 80);
        free(m->path);
        size_t n = (path ? lwc_string_length(path) : 1) + (query ? lwc_string_length(query) : 0) + 2;
        m->path = malloc(n);
        if (m->path)
            snprintf(m->path, n, "%s%s", path ? lwc_string_data(path) : "/",
                     query ? lwc_string_data(query) : "");
        ok = m->path != NULL;
    }
    if (scheme) lwc_string_unref(scheme);
    if (host) lwc_string_unref(host);
    if (port) lwc_string_unref(port);
    if (path) lwc_string_unref(path);
    if (query) lwc_string_unref(query);
    if (ok) {
        if (m->url)
            nsurl_unref(m->url);
        m->url = nsurl_ref(u);
    }
    return ok;
}

static int sconnect(msrc_t *m)
{
    int err = 0;
    sclose(m);
    /* the browser's fetch workers let go of their TLS sessions (fetch_papp_pause): the
     * launcher allows two; wait for them */
    for (int tries = 0; tries < 40; tries++) {
        if (m->https) {
            papp_tls_cfg_t cfg = { .timeout_ms = 15000 };
            m->s = m->net->tls_connect(m->host, m->port, &cfg, &err);
        } else {
            papp_addr_t a;
            err = m->net->resolve(m->host, &a, 15000);
            if (err == PAPP_E_OK) {
                a.port = m->port;
                m->s = m->net->socket(PAPP_SOCK_TCP, &err);
                if (m->s && (err = m->net->connect(m->s, &a, 15000)) != PAPP_E_OK)
                    sclose(m);
            }
        }
        if (m->s || err != PAPP_E_LIMIT || stop(m))
            break;
        papp_delay_ms(100);
    }
    if (!m->s)
        return err ? err : PAPP_E_IO;
    return PAPP_E_OK;
}

/* GET from off: status line + headers read, body next. 0 ok, 1 redirect (url changed), < 0 */
static int request(msrc_t *m, uint64_t off)
{
    char line[1024];
    int r = sconnect(m);
    if (r != PAPP_E_OK)
        return r;
    size_t n = strlen(m->path) + strlen(m->host) + 512;
    char *req = malloc(n);
    if (!req)
        return PAPP_E_NOMEM;
    bool defport = m->port == (m->https ? 443 : 80);
    char hostport[300];
    snprintf(hostport, sizeof hostport, defport ? "%s" : "%s:%u", m->host, m->port);
    int len = snprintf(req, n,
                       "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nAccept: */*\r\n"
                       "Range: bytes=%llu-\r\nConnection: close\r\n\r\n",
                       m->path, hostport, user_agent_string(), (unsigned long long)off);
    const uint8_t *p = (const uint8_t *)req;
    while (len > 0) {
        int w = m->net->send(m->s, p, len, IO_MS);
        if (w <= 0) {
            free(req);
            return w < 0 ? w : PAPP_E_RESET;
        }
        p += w;
        len -= w;
    }
    free(req);

    if ((r = sline(m, line, sizeof line)) < 0)
        return r;
    if (strncmp(line, "HTTP/", 5) != 0)
        return PAPP_E_HTTP;
    const char *sp = strchr(line, ' ');
    int status = sp ? atoi(sp + 1) : 0;
    char location[1024] = "";
    int64_t length = -1;
    uint64_t start = 0, total = 0;
    m->chunked = false;
    for (;;) {
        if ((r = sline(m, line, sizeof line)) < 0)
            return r;
        if (r == 0)
            break;
        if (strncasecmp(line, "Content-Length:", 15) == 0)
            length = strtoll(line + 15, NULL, 10);
        else if (strncasecmp(line, "Content-Range:", 14) == 0) {
            const char *b = strstr(line, "bytes");
            if (b) {
                start = strtoull(b + 5, NULL, 10);
                const char *sl = strchr(b, '/');
                if (sl && sl[1] != '*')
                    total = strtoull(sl + 1, NULL, 10);
            }
        } else if (strncasecmp(line, "Content-Type:", 13) == 0) {
            const char *v = line + 13;
            while (*v == ' ')
                v++;
            size_t k = strcspn(v, "; ");
            if (k >= sizeof m->mime)
                k = sizeof m->mime - 1;
            memcpy(m->mime, v, k);
            m->mime[k] = 0;
        } else if (strncasecmp(line, "Location:", 9) == 0) {
            const char *v = line + 9;
            while (*v == ' ')
                v++;
            snprintf(location, sizeof location, "%s", v);
        } else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0 && strstr(line + 18, "chunked"))
            m->chunked = true;
    }
    if (status >= 300 && status < 400 && location[0]) {
        nsurl *u = NULL;
        if (nsurl_join(m->url, location, &u) != NSERROR_OK)
            return PAPP_E_HTTP;
        bool ok = set_url(m, u);
        nsurl_unref(u);
        sclose(m);
        return ok ? 1 : PAPP_E_HTTP;
    }
    if (status == 206) {
        m->ranges = true;
        if (total)
            m->total = total;
        if (start != off)
            return PAPP_E_HTTP;
    } else if (status == 200) {
        m->ranges = false;
        if (length >= 0)
            m->total = length;
        if (off != 0) {
            /* no ranges: the whole file again; skip to off */
            m->left = length;
            uint64_t skip = off;
            while (skip) {
                if ((r = sfill(m)) <= 0)
                    return r == 0 ? PAPP_E_RESET : r;
                size_t t = m->have - m->pos;
                if (t > skip)
                    t = skip;
                m->pos += t;
                skip -= t;
                if (m->left > 0)
                    m->left -= t;
            }
            m->chunk_left = 0;
            if (m->chunked)
                return PAPP_E_HTTP;      /* not worth it: chunked and no ranges */
            return 0;
        }
    } else if (status == 416) {
        m->left = 0;                     /* past the end */
        return 0;
    } else {
        snprintf(line, sizeof line, "The server answered %d", status);
        set_err(m, PAPP_E_HTTP, line);
        return PAPP_E_HTTP;
    }
    m->left = length;
    m->chunk_left = 0;
    return 0;
}

/* body bytes into dst: > 0, 0 = end, < 0 error */
static int body(msrc_t *m, uint8_t *dst, size_t max)
{
    if (m->chunked) {
        if (m->chunk_left == 0) {
            char line[64];
            int r = sline(m, line, sizeof line);
            if (r == 0)                          /* CRLF after the last chunk */
                r = sline(m, line, sizeof line);
            if (r < 0)
                return r;
            m->chunk_left = strtoll(line, NULL, 16);
            if (m->chunk_left <= 0)
                return 0;
        }
        if ((int64_t)max > m->chunk_left)
            max = m->chunk_left;
    } else if (m->left == 0)
        return 0;
    else if (m->left > 0 && (int64_t)max > m->left)
        max = m->left;
    int r = sfill(m);
    if (r <= 0)
        return r == 0 && m->left < 0 && !m->chunked ? 0 : (r == 0 ? PAPP_E_RESET : r);
    size_t t = m->have - m->pos;
    if (t > max)
        t = max;
    memcpy(dst, m->buf + m->pos, t);
    m->pos += t;
    if (m->chunked)
        m->chunk_left -= t;
    else if (m->left > 0)
        m->left -= t;
    return (int)t;
}

static int reader(void *arg)
{
    msrc_t *m = arg;
    bool open = true;                    /* msrc_open made the first request */
    int fails = 0;
    while (!stop(m)) {
        papp_mutex_lock(m->lock);
        uint64_t want = m->want, hi = m->hi;
        bool eof = m->eof;
        m->want = NO_SEEK;
        if (want != NO_SEEK) {
            m->lo = m->hi = hi = want;
            m->eof = eof = false;
            m->err = 0;
        }
        papp_mutex_unlock(m->lock);
        if (want != NO_SEEK) {
            sclose(m);
            open = false;
        }
        if (eof) {
            papp_delay_ms(10);
            continue;
        }
        if (!open) {
            int r;
            for (int hops = 0; (r = request(m, hi)) == 1 && hops < 8; hops++)
                ;
            if (r != 0) {
                sclose(m);
                if (r == PAPP_E_EXIT)
                    break;
                if (++fails >= 4 || r == PAPP_E_HTTP) {
                    papp_mutex_lock(m->lock);
                    if (!m->err) {
                        m->err = r;
                        snprintf(m->errtext, sizeof m->errtext, "Network error %d", r);
                    }
                    papp_mutex_unlock(m->lock);
                    papp_delay_ms(100);
                    continue;
                }
                m->net->up(5000);
                papp_delay_ms(500);
                continue;
            }
            open = true;
        }
        /* room in the ring? drop what is well behind the reader */
        papp_mutex_lock(m->lock);
        uint64_t keep_from = m->rd > KEEP ? m->rd - KEEP : 0;
        if (keep_from > m->lo)
            m->lo = keep_from < m->hi ? keep_from : m->hi;
        size_t room = RING - (size_t)(m->hi - m->lo);
        size_t at = (size_t)(m->hi % RING);
        papp_mutex_unlock(m->lock);
        if (room == 0) {
            papp_delay_ms(5);
            continue;
        }
        size_t max = RING - at;
        if (max > room)
            max = room;
        int r = body(m, m->ring + at, max);
        if (r > 0) {
            fails = 0;
            papp_mutex_lock(m->lock);
            if (m->want == NO_SEEK)
                m->hi += r;
            papp_mutex_unlock(m->lock);
        } else if (r == 0) {
            sclose(m);
            papp_mutex_lock(m->lock);
            if (!m->total || m->hi >= m->total) {
                m->eof = true;
                if (!m->total)
                    m->total = m->hi;
            }
            papp_mutex_unlock(m->lock);
            open = false;                /* closed early: ask for the rest */
        } else if (r == PAPP_E_EXIT) {
            break;
        } else {
            sclose(m);
            open = false;
            if (!m->ranges) {
                set_err(m, r, "The connection broke (the server can't resume)");
                papp_delay_ms(100);
            } else {
                m->net->up(5000);
                papp_delay_ms(300);
            }
        }
    }
    sclose(m);
    return 0;
}

msrc_t *msrc_open(const char *url, char *err, size_t errlen, volatile bool *cancel)
{
    msrc_t *m = calloc(1, sizeof *m);
    nsurl *u = NULL;
    if (!m) {
        snprintf(err, errlen, "Out of memory");
        return NULL;
    }
    m->net = papp_net();
    m->cancel = cancel;
    m->want = NO_SEEK;
    m->lock = papp_mutex_create(false);
    m->ring = papp_alloc(RING, PAPP_MEM_LARGE, 64);
    if (!m->ring || !m->lock || nsurl_create(url, &u) != NSERROR_OK || !set_url(m, u)) {
        snprintf(err, errlen, m->ring ? "Bad address" : "Out of memory");
        if (u)
            nsurl_unref(u);
        msrc_close(m);
        return NULL;
    }
    nsurl_unref(u);
    int r;
    for (int hops = 0; (r = request(m, 0)) == 1 && hops < 8; hops++)
        ;
    if (r != 0) {
        if (m->errtext[0])
            snprintf(err, errlen, "%s", m->errtext);
        else if (r == PAPP_E_DNS)
            snprintf(err, errlen, "Server name not found");
        else if (r == PAPP_E_NOT_CONNECTED)
            snprintf(err, errlen, "No network");
        else if (r == PAPP_E_LIMIT)
            snprintf(err, errlen, "Too many connections");
        else
            snprintf(err, errlen, "Could not connect (%d)", r);
        msrc_close(m);
        return NULL;
    }
    papp_thread_cfg_t cfg = { .name = "ns_media", .stack_size = 16384, .prio = PAPP_PRIO_NORMAL, .core = -1 };
    m->th = papp_thread_create(reader, m, &cfg);
    if (!m->th) {
        snprintf(err, errlen, "No thread");
        msrc_close(m);
        return NULL;
    }
    return m;
}

void msrc_close(msrc_t *m)
{
    if (!m)
        return;
    m->quit = true;
    if (m->th)
        papp_thread_join(m->th, 5000, NULL);
    sclose(m);
    if (m->url)
        nsurl_unref(m->url);
    free(m->path);
    if (m->ring)
        papp_free(m->ring);
    if (m->lock)
        papp_mutex_destroy(m->lock);
    free(m);
}

int msrc_read(msrc_t *m, uint64_t off, void *dst, size_t n, int timeout_ms)
{
    int64_t until = papp_time_us() + (int64_t)timeout_ms * 1000;
    if (n > RING / 2)
        return PAPP_E_ARG;
    for (;;) {
        papp_mutex_lock(m->lock);
        if (m->err && m->want == NO_SEEK && (off < m->lo || off + n > m->hi)) {
            int e = m->err;
            papp_mutex_unlock(m->lock);
            return e;
        }
        if (m->total && off >= m->total) {
            papp_mutex_unlock(m->lock);
            return 0;
        }
        if (m->want == NO_SEEK && off >= m->lo && (off + n <= m->hi || (m->eof && off <= m->hi))) {
            size_t t = (size_t)(off + n <= m->hi ? n : m->hi - off);
            size_t at = (size_t)(off % RING), first = RING - at;
            if (first > t)
                first = t;
            memcpy(dst, m->ring + at, first);
            memcpy((uint8_t *)dst + first, m->ring, t - first);
            m->rd = off + t;
            papp_mutex_unlock(m->lock);
            return (int)t;
        }
        if (m->want == NO_SEEK) {
            if (off < m->lo || (m->ranges && off > m->hi + NEAR))
                m->want = off;           /* a new request from there (a server without ranges
                                            sends it all again and the reader skips to off: back
                                            to the start after an index at the end) */
            m->rd = off;                 /* else the ring moves on to it (reading through) */
        }
        papp_mutex_unlock(m->lock);
        if (papp_time_us() >= until)
            return PAPP_E_TIMEOUT;
        papp_delay_ms(2);
    }
}

uint64_t msrc_size(msrc_t *m) { return m->total; }
bool msrc_seekable(msrc_t *m) { return m->ranges; }
const char *msrc_mime(msrc_t *m) { return m->mime; }
const char *msrc_error(msrc_t *m) { return m->errtext[0] ? m->errtext : "Network error"; }

uint64_t msrc_ahead(msrc_t *m, uint64_t off)
{
    papp_mutex_lock(m->lock);
    uint64_t a = (off >= m->lo && off <= m->hi) ? m->hi - off : 0;
    papp_mutex_unlock(m->lock);
    return a;
}
