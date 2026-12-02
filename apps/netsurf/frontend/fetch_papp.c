/*
 * http:// and https:// fetcher for NetSurf on the launcher's NET interface
 * (sockets + TLS with the launcher's certificate bundle). Replaces the cURL fetcher.
 *
 * Two worker threads do the blocking network work (the launcher allows two TLS
 * sessions per app); each keeps its last connection open for the next request to
 * the same server. Workers only move bytes: everything that touches NetSurf (cookies,
 * auth, callbacks) happens on the main thread, in setup/start and in poll(), which
 * hands the workers' events (status, header lines, body data, end) to the core.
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
#include <nsutils/base64.h>

#include "utils/errors.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "utils/useragent.h"
#include "content/fetch.h"
#include "content/fetchers.h"
#include "content/urldb.h"

#include "fetch_papp.h"

#define WORKERS 2
#define CHUNK 16384
#define IO_TIMEOUT 20000
#define CONNECT_TIMEOUT 15000

enum { EV_STATUS, EV_HEADER, EV_DATA, EV_DONE, EV_ERROR };
enum { ERR_NONE, ERR_GENERIC, ERR_TIMEOUT, ERR_SSL, ERR_CERT };

struct ev {
    struct ev *next;
    uint8_t type, err;
    int status;
    size_t len;
    char data[];
};

struct pf {
    struct pf *next;                /* active list (main thread) */
    struct pf *qnext;               /* pending queue (s_lock)    */
    struct fetch *fh;
    nsurl *url;
    bool only_2xx, https;
    char host[256];
    uint16_t port;
    char *request;                  /* request line + headers + blank line */
    size_t request_len;
    char *body;                     /* POST body */
    size_t body_len;
    bool is_head;
    bool insecure;                  /* the user accepted this site's certificate */

    /* main thread */
    bool had_headers, in_callback, stop_requested, freed, started;
    long http_code;
    char *location, *realm;

    /* shared with the worker (s_lock) */
    volatile bool abort;            /* worker: stop as soon as possible */
    bool running, worker_done;
    struct ev *evh, *evt;
};

static papp_mutex_t *s_lock;
static papp_sem_t *s_work;
static struct pf *s_pending_h, *s_pending_t;
static struct pf *s_active;
static papp_thread_t *s_threads[WORKERS];
static volatile bool s_quit;
static int s_registered;
static const papp_if_net_t *s_net;
static unsigned s_gen;              /* changes when s_active changes */
static volatile bool s_paused;      /* the media player has the network: no new fetches, no idle connections */

/* ── events (worker -> main) ── */
static void ev_push(struct pf *f, int type, int err, int status, const void *data, size_t len)
{
    struct ev *e = malloc(sizeof(*e) + len + 1);
    if (!e)
        return;
    e->next = NULL;
    e->type = type;
    e->err = err;
    e->status = status;
    e->len = len;
    if (len)
        memcpy(e->data, data, len);
    e->data[len] = 0;
    papp_mutex_lock(s_lock);
    if (f->evt) f->evt->next = e; else f->evh = e;
    f->evt = e;
    papp_mutex_unlock(s_lock);
}

static struct ev *ev_pop(struct pf *f)
{
    papp_mutex_lock(s_lock);
    struct ev *e = f->evh;
    if (e) {
        f->evh = e->next;
        if (!f->evh) f->evt = NULL;
    }
    papp_mutex_unlock(s_lock);
    return e;
}

/* ── worker side ── */
struct conn {
    papp_sock_t *s;
    char host[256];
    uint16_t port;
    bool tls;
    uint8_t buf[CHUNK];
    size_t have, pos;               /* buffered bytes */
};

static void conn_close(struct conn *c)
{
    if (c->s) s_net->close(c->s);
    c->s = NULL;
    c->have = c->pos = 0;
}

static int conn_open_once(struct conn *c, struct pf *f)
{
    int err = 0;
    conn_close(c);
    if (f->https) {
        papp_tls_cfg_t cfg = { .timeout_ms = CONNECT_TIMEOUT, .insecure = f->insecure };
        c->s = s_net->tls_connect(f->host, f->port, &cfg, &err);
    } else {
        papp_addr_t a;
        err = s_net->resolve(f->host, &a, CONNECT_TIMEOUT);
        if (err == PAPP_E_OK) {
            a.port = f->port;
            c->s = s_net->socket(PAPP_SOCK_TCP, &err);
            if (c->s) {
                err = s_net->connect(c->s, &a, CONNECT_TIMEOUT);
                if (err != PAPP_E_OK) conn_close(c);
            }
        }
    }
    if (!c->s)
        return err ? err : PAPP_E_IO;
    s_net->set_opt(c->s, PAPP_SO_NODELAY, 1);
    snprintf(c->host, sizeof(c->host), "%s", f->host);
    c->port = f->port;
    c->tls = f->https;
    return PAPP_E_OK;
}

/* A lookup or connect made while Wi-Fi is down (the access point dropped the link,
 * the launcher rejoins in a few seconds) fails at once: wait for the network and
 * try again instead of showing "Server name not found". */
static int conn_open(struct conn *c, struct pf *f)
{
    int err = conn_open_once(c, f);
    for (int tries = 0; tries < 2 && !f->abort; tries++) {
        if (err != PAPP_E_DNS && err != PAPP_E_NOT_CONNECTED && err != PAPP_E_RESET &&
            err != PAPP_E_REFUSED && err != PAPP_E_IO)
            break;
        papp_log("fetch: %s: error %d, waiting for the network\n", f->host, err);
        bool up = false;
        for (int i = 0; i < 10 && !f->abort && !up; i++)
            up = s_net->up(1000) == PAPP_E_OK;
        if (!up || f->abort)
            break;
        papp_delay_ms(1000);            /* link back: give DNS a moment */
        if (f->abort)
            break;
        err = conn_open_once(c, f);
    }
    return err;
}

static int conn_send(struct conn *c, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        int r = s_net->send(c->s, b, n, IO_TIMEOUT);
        if (r <= 0) return r < 0 ? r : PAPP_E_RESET;
        b += r;
        n -= r;
    }
    return PAPP_E_OK;
}

/* fill the buffer: > 0 bytes, 0 = closed, < 0 error */
static int conn_fill(struct conn *c, struct pf *f)
{
    if (c->pos < c->have)
        return (int)(c->have - c->pos);
    c->pos = c->have = 0;
    for (;;) {
        if (f->abort) return PAPP_E_EXIT;
        int r = s_net->recv(c->s, c->buf, sizeof(c->buf), 1000);
        if (r == PAPP_E_TIMEOUT) {
            static const int slices = IO_TIMEOUT / 1000;
            int waited = 1;
            while (r == PAPP_E_TIMEOUT && waited < slices && !f->abort) {
                r = s_net->recv(c->s, c->buf, sizeof(c->buf), 1000);
                waited++;
            }
            if (r == PAPP_E_TIMEOUT) return f->abort ? PAPP_E_EXIT : PAPP_E_TIMEOUT;
        }
        if (r < 0) return r;
        c->have = r;
        return r;
    }
}

/* one line (up to CRLF, without it); -> length, or < 0 */
static int conn_line(struct conn *c, struct pf *f, char *out, size_t max)
{
    size_t n = 0;
    for (;;) {
        int r = conn_fill(c, f);
        if (r <= 0) return r == 0 ? PAPP_E_RESET : r;
        while (c->pos < c->have) {
            char ch = c->buf[c->pos++];
            if (ch == '\n') {
                if (n && out[n - 1] == '\r') n--;
                out[n] = 0;
                return (int)n;
            }
            if (n + 1 < max) out[n++] = ch;
        }
    }
}

static int err_kind(int e)
{
    if (e == PAPP_E_TIMEOUT) return ERR_TIMEOUT;
    if (e == PAPP_E_CERT) return ERR_CERT;
    if (e == PAPP_E_TLS) return ERR_SSL;
    return ERR_GENERIC;
}

static const char *err_text(int e)
{
    switch (e) {
    case PAPP_E_TIMEOUT: return "Timed out";
    case PAPP_E_NOT_CONNECTED: return "No network: choose one in Settings > Wi-Fi";
    case PAPP_E_REFUSED: return "Connection refused";
    case PAPP_E_RESET: return "Connection closed by the server";
    case PAPP_E_DNS: return "Server name not found";
    case PAPP_E_TLS: return "Secure connection failed";
    case PAPP_E_CERT: return "Certificate not trusted";
    case PAPP_E_LIMIT: return "Too many connections";
    case PAPP_E_NOMEM: return "Out of memory";
    case PAPP_E_HTTP: return "Bad reply from the server";
    default: return "Could not connect";
    }
}

/* returns 0 ok (keep-alive state in *keep), < 0 error; *sent_any = bytes of the reply seen */
static int do_fetch(struct conn *c, struct pf *f, bool *keep, bool *got_reply)
{
    char line[2048];
    int r;
    *keep = false;
    *got_reply = false;

    if ((r = conn_send(c, f->request, f->request_len)) != PAPP_E_OK) return r;
    if (f->body_len && (r = conn_send(c, f->body, f->body_len)) != PAPP_E_OK) return r;

    int status;
    for (;;) {                                  /* skip 1xx replies */
        r = conn_line(c, f, line, sizeof(line));
        if (r < 0) return r;
        *got_reply = true;
        if (strncmp(line, "HTTP/", 5) != 0) return PAPP_E_HTTP;
        const char *sp = strchr(line, ' ');
        status = sp ? atoi(sp + 1) : 0;
        if (status < 100) return PAPP_E_HTTP;
        bool http10 = strncmp(line, "HTTP/1.0", 8) == 0;
        if (status >= 200 || status == 101) { *keep = !http10; break; }
        while ((r = conn_line(c, f, line, sizeof(line))) > 0) {}
        if (r < 0) return r;
    }
    ev_push(f, EV_STATUS, 0, status, line, strlen(line));
    strcat(line, "\r\n");
    ev_push(f, EV_HEADER, 0, 0, line, strlen(line));

    long length = -1;
    bool chunked = false;
    for (;;) {
        r = conn_line(c, f, line, sizeof(line) - 2);
        if (r < 0) return r;
        if (r == 0) break;
        if (strncasecmp(line, "Content-Length:", 15) == 0) length = atol(line + 15);
        else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0 && strstr(line + 18, "chunked")) chunked = true;
        else if (strncasecmp(line, "Connection:", 11) == 0) {
            if (strcasestr(line + 11, "close")) *keep = false;
            else if (strcasestr(line + 11, "keep-alive")) *keep = true;
        }
        strcat(line, "\r\n");
        ev_push(f, EV_HEADER, 0, 0, line, strlen(line));
    }
    ev_push(f, EV_HEADER, 0, 0, "\r\n", 2);

    if (f->is_head || status == 204 || status == 304 || (status >= 100 && status < 200))
        return 0;

    if (chunked) {
        for (;;) {
            r = conn_line(c, f, line, sizeof(line));
            if (r < 0) return r;
            long n = strtol(line, NULL, 16);
            if (n <= 0) {
                while ((r = conn_line(c, f, line, sizeof(line))) > 0) {}   /* trailers */
                return r < 0 ? r : 0;
            }
            while (n > 0) {
                r = conn_fill(c, f);
                if (r <= 0) return r == 0 ? PAPP_E_RESET : r;
                size_t take = c->have - c->pos;
                if (take > (size_t)n) take = n;
                ev_push(f, EV_DATA, 0, 0, c->buf + c->pos, take);
                c->pos += take;
                n -= take;
            }
            r = conn_line(c, f, line, sizeof(line));         /* CRLF after the chunk */
            if (r < 0) return r;
        }
    }
    if (length < 0) *keep = false;                         /* body until the server closes */
    while (length != 0) {
        r = conn_fill(c, f);
        if (r < 0) return r;
        if (r == 0) return length > 0 ? PAPP_E_RESET : 0;
        size_t take = c->have - c->pos;
        if (length > 0 && take > (size_t)length) take = length;
        ev_push(f, EV_DATA, 0, 0, c->buf + c->pos, take);
        c->pos += take;
        if (length > 0) length -= take;
    }
    return 0;
}

static int worker(void *arg)
{
    struct conn *c = arg;
    while (!s_quit) {
        if (s_paused) {
            conn_close(c);              /* the launcher allows an app two TLS sessions */
            papp_delay_ms(50);
            continue;
        }
        if (!papp_sem_take(s_work, 500))
            continue;
        if (s_paused) {
            papp_sem_give(s_work);      /* leave the job for later */
            continue;
        }
        papp_mutex_lock(s_lock);
        struct pf *f = s_pending_h;
        if (f) {
            s_pending_h = f->qnext;
            if (!s_pending_h) s_pending_t = NULL;
            f->running = true;
        }
        papp_mutex_unlock(s_lock);
        if (!f)
            continue;

        int r = PAPP_E_EXIT;
        bool keep = false, got = false;
        if (!f->abort) {
            bool reuse = c->s && c->tls == f->https && c->port == f->port && strcasecmp(c->host, f->host) == 0;
            if (!reuse)
                r = conn_open(c, f);
            if (reuse || r == PAPP_E_OK) {
                r = do_fetch(c, f, &keep, &got);
                if (reuse && r < 0 && r != PAPP_E_EXIT && !got) {    /* the server closed the idle one */
                    r = conn_open(c, f);
                    if (r == PAPP_E_OK)
                        r = do_fetch(c, f, &keep, &got);
                }
            }
        }
        if (r != 0 || !keep || c->pos != c->have)
            conn_close(c);
        if (r == 0)
            ev_push(f, EV_DONE, 0, 0, NULL, 0);
        else if (r != PAPP_E_EXIT) {
            const char *t = err_text(r);
            ev_push(f, EV_ERROR, err_kind(r), 0, t, strlen(t));
        }
        papp_mutex_lock(s_lock);
        f->running = false;
        f->worker_done = true;
        papp_mutex_unlock(s_lock);
    }
    conn_close(c);
    free(c);
    return 0;
}

/* ── main thread side ── */
static void pf_destroy(struct pf *f)
{
    struct ev *e;
    while ((e = ev_pop(f)) != NULL) free(e);
    nsurl_unref(f->url);
    free(f->request);
    free(f->body);
    free(f->location);
    free(f->realm);
    free(f);
}

/* the media player: no fetches while it streams, and the workers' idle connections closed */
void fetch_papp_pause(bool pause)
{
    s_paused = pause;
}

static bool papp_fetch_initialise(lwc_string *scheme)
{
    (void)scheme;
    if (s_registered++ == 0) {
        s_net = papp_net();
        s_lock = papp_mutex_create(false);
        s_work = papp_sem_create(0, 1000);
        s_quit = false;
        papp_thread_cfg_t cfg = { .name = "ns_fetch", .stack_size = 16384, .prio = PAPP_PRIO_NORMAL, .core = -1 };
        for (int i = 0; i < WORKERS; i++) {
            struct conn *c = calloc(1, sizeof(*c));
            s_threads[i] = c ? papp_thread_create(worker, c, &cfg) : NULL;
        }
    }
    return true;
}

static void papp_fetch_finalise(lwc_string *scheme)
{
    (void)scheme;
    if (--s_registered > 0)
        return;
    s_quit = true;
    for (struct pf *f = s_active; f; f = f->next) f->abort = true;
    for (int i = 0; i < WORKERS; i++)
        papp_sem_give(s_work);                         /* wake idle workers */
    /* the launcher gives a stopping app 2 s: a worker still inside a network call (a TLS
     * handshake can take a while to give up) is left to the launcher's teardown, together
     * with what it may still touch (its fetch, the lock), instead of being waited for */
    bool all = true;
    uint32_t wait_ms = papp_exit_requested() ? 300 : 3000;
    for (int i = 0; i < WORKERS; i++) {
        if (s_threads[i] && !papp_thread_join(s_threads[i], wait_ms, NULL))
            all = false;
        s_threads[i] = NULL;
    }
    if (!all) {
        papp_log("netsurf: a network worker is still busy at exit\n");
        return;
    }
    while (s_active) {
        struct pf *f = s_active;
        s_active = f->next;
        pf_destroy(f);
    }
    papp_sem_destroy(s_work);
    papp_mutex_destroy(s_lock);
}

static bool papp_fetch_can_fetch(const nsurl *url)
{
    return s_net != NULL && nsurl_has_component(url, NSURL_HOST);
}

static char *multipart_body(const struct fetch_multipart_data *m, const char *boundary, size_t *len)
{
    size_t cap = 4096, n = 0;
    char *b = malloc(cap);
    if (!b) return NULL;
#define PUT(p, l) do { size_t _l = (l); while (n + _l + 1 > cap) { cap *= 2; char *nb = realloc(b, cap); if (!nb) { free(b); return NULL; } b = nb; } memcpy(b + n, (p), _l); n += _l; } while (0)
    char hdr[1024];
    for (; m; m = m->next) {
        if (m->file) {
            const char *fname = strrchr(m->value, '/');
            fname = fname ? fname + 1 : m->value;
            int l = snprintf(hdr, sizeof(hdr), "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\n"
                             "Content-Type: application/octet-stream\r\n\r\n", boundary, m->name, fname);
            PUT(hdr, l);
            FILE *fp = m->rawfile ? fopen(m->rawfile, "rb") : NULL;
            if (fp) {
                char tmp[2048];
                size_t r;
                while ((r = fread(tmp, 1, sizeof(tmp), fp)) > 0) PUT(tmp, r);
                fclose(fp);
            }
            PUT("\r\n", 2);
        } else {
            int l = snprintf(hdr, sizeof(hdr), "--%s\r\nContent-Disposition: form-data; name=\"%s\"\r\n\r\n",
                             boundary, m->name);
            PUT(hdr, l);
            PUT(m->value, strlen(m->value));
            PUT("\r\n", 2);
        }
    }
    int l = snprintf(hdr, sizeof(hdr), "--%s--\r\n", boundary);
    PUT(hdr, l);
#undef PUT
    *len = n;
    return b;
}

struct strbuf { char *p; size_t n, cap; bool bad; };
static void sb_add(struct strbuf *s, const char *t)
{
    size_t l = strlen(t);
    if (s->bad) return;
    if (s->n + l + 1 > s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 1024;
        while (cap < s->n + l + 1) cap *= 2;
        char *np = realloc(s->p, cap);
        if (!np) { s->bad = true; return; }
        s->p = np;
        s->cap = cap;
    }
    memcpy(s->p + s->n, t, l + 1);
    s->n += l;
}

static void *papp_fetch_setup(struct fetch *parent, nsurl *url, bool only_2xx, bool downgrade_tls,
                              const char *post_urlenc, const struct fetch_multipart_data *post_multipart,
                              const char **headers)
{
    (void)downgrade_tls;
    struct pf *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->fh = parent;
    f->url = nsurl_ref(url);
    f->only_2xx = only_2xx;

    lwc_string *scheme = nsurl_get_component(url, NSURL_SCHEME);
    lwc_string *host = nsurl_get_component(url, NSURL_HOST);
    lwc_string *port = nsurl_get_component(url, NSURL_PORT);
    f->https = scheme && strcasecmp(lwc_string_data(scheme), "https") == 0;
    snprintf(f->host, sizeof(f->host), "%s", host ? lwc_string_data(host) : "");
    f->port = port ? atoi(lwc_string_data(port)) : (f->https ? 443 : 80);
    if (scheme) lwc_string_unref(scheme);
    if (host) lwc_string_unref(host);
    if (port) lwc_string_unref(port);

    char *path = NULL;
    size_t plen;
    if (nsurl_get(url, NSURL_PATH | NSURL_QUERY, &path, &plen) != NSERROR_OK) {
        pf_destroy(f);
        return NULL;
    }

    struct strbuf sb = { 0 };
    char tmp[512];
    const char *method = (post_urlenc || post_multipart) ? "POST" : "GET";
    snprintf(tmp, sizeof(tmp), "%s ", method);
    sb_add(&sb, tmp);
    sb_add(&sb, path[0] ? path : "/");
    free(path);
    sb_add(&sb, " HTTP/1.1\r\nHost: ");
    sb_add(&sb, f->host);
    if (f->port != (f->https ? 443 : 80)) {
        snprintf(tmp, sizeof(tmp), ":%u", f->port);
        sb_add(&sb, tmp);
    }
    sb_add(&sb, "\r\nUser-Agent: ");
    sb_add(&sb, user_agent_string());
    sb_add(&sb, "\r\nAccept: */*\r\nAccept-Encoding: identity\r\nConnection: keep-alive\r\n");
    if (nsoption_charp(accept_language) && nsoption_charp(accept_language)[0]) {
        snprintf(tmp, sizeof(tmp), "Accept-Language: %s, *;q=0.1\r\n", nsoption_charp(accept_language));
        sb_add(&sb, tmp);
    }
    if (nsoption_bool(do_not_track))
        sb_add(&sb, "DNT: 1\r\n");
    for (int i = 0; headers[i]; i++) {
        sb_add(&sb, headers[i]);
        sb_add(&sb, "\r\n");
    }
    if (post_urlenc) {
        f->body = strdup(post_urlenc);
        f->body_len = strlen(post_urlenc);
        sb_add(&sb, "Content-Type: application/x-www-form-urlencoded\r\n");
    } else if (post_multipart) {
        static unsigned counter;
        char boundary[64];
        snprintf(boundary, sizeof(boundary), "----NetSurfPAPP%08x%04x", (unsigned)papp_time_us(), counter++);
        f->body = multipart_body(post_multipart, boundary, &f->body_len);
        snprintf(tmp, sizeof(tmp), "Content-Type: multipart/form-data; boundary=%s\r\n", boundary);
        sb_add(&sb, tmp);
    }
    if (f->body) {
        snprintf(tmp, sizeof(tmp), "Content-Length: %u\r\n", (unsigned)f->body_len);
        sb_add(&sb, tmp);
    }
    if (sb.bad || ((post_urlenc || post_multipart) && !f->body)) {
        free(sb.p);
        pf_destroy(f);
        return NULL;
    }
    f->request = sb.p;                                     /* finished in start(): cookies, auth */
    f->request_len = sb.n;
    NSLOG(netsurf, INFO, "fetch %p %s %s", f, method, nsurl_access(url));
    return f;
}

static bool papp_fetch_start(void *vf)
{
    struct pf *f = vf;
    struct strbuf sb = { .p = f->request, .n = f->request_len, .cap = f->request_len + 1 };
    char *cookie = urldb_get_cookie(f->url, true);
    if (cookie) {
        sb_add(&sb, "Cookie: ");
        sb_add(&sb, cookie);
        sb_add(&sb, "\r\n");
        free(cookie);
    }
    const char *auth = urldb_get_auth_details(f->url, NULL);
    if (auth) {
        uint8_t *enc = NULL;
        size_t elen;
        if (nsu_base64_encode_alloc((const uint8_t *)auth, strlen(auth), &enc, &elen) == NSUERROR_OK) {
            char *a = malloc(elen + 1);
            if (a) {
                memcpy(a, enc, elen);
                a[elen] = 0;
                sb_add(&sb, "Authorization: Basic ");
                sb_add(&sb, a);
                sb_add(&sb, "\r\n");
                free(a);
            }
            free(enc);
        }
    }
    f->insecure = f->https && urldb_get_cert_permissions(f->url);
    sb_add(&sb, "\r\n");
    if (sb.bad)
        return false;
    f->request = sb.p;
    f->request_len = sb.n;
    f->is_head = strncmp(f->request, "HEAD ", 5) == 0;
    f->started = true;

    f->next = s_active;
    s_active = f;
    s_gen++;
    papp_mutex_lock(s_lock);
    if (s_pending_t) s_pending_t->qnext = f; else s_pending_h = f;
    s_pending_t = f;
    papp_mutex_unlock(s_lock);
    papp_sem_give(s_work);
    return true;
}

static void unlink_active(struct pf *f)
{
    for (struct pf **pp = &s_active; *pp; pp = &(*pp)->next)
        if (*pp == f) { *pp = f->next; s_gen++; break; }
}

/* worker no longer touches it: destroy now, or when the worker is done */
static void release(struct pf *f)
{
    papp_mutex_lock(s_lock);
    bool queued = false;
    for (struct pf **pp = &s_pending_h; *pp; pp = &(*pp)->qnext)
        if (*pp == f) {
            *pp = f->qnext;
            if (s_pending_t == f) {
                s_pending_t = NULL;
                for (struct pf *q = s_pending_h; q; q = q->qnext) s_pending_t = q;
            }
            queued = true;
            break;
        }
    bool busy = f->running;
    f->abort = true;
    papp_mutex_unlock(s_lock);
    if (queued || !f->started || !busy) {
        unlink_active(f);
        pf_destroy(f);
    } else {
        f->freed = true;                               /* poll() destroys it when the worker lets go */
    }
}

static void papp_fetch_abort(void *vf)
{
    struct pf *f = vf;
    f->abort = true;
    if (f->in_callback) {
        f->stop_requested = true;                      /* finished in poll() after the callback */
        return;
    }
    fetch_remove_from_queues(f->fh);
    fetch_free(f->fh);
}

static void papp_fetch_free(void *vf)
{
    release(vf);
}

static void send_msg(struct pf *f, fetch_msg *msg)
{
    f->in_callback = true;
    fetch_send_callback(msg, f->fh);
    f->in_callback = false;
}

/* curl's fetch_curl_process_headers: true = the fetch ends here (no body) */
static bool process_headers(struct pf *f)
{
    fetch_msg msg;
    f->had_headers = true;
    if (f->http_code == 304 && strncmp(f->request, "POST", 4) != 0) {
        msg.type = FETCH_NOTMODIFIED;
        send_msg(f, &msg);
        return true;
    }
    if (f->http_code >= 300 && f->http_code < 400 && f->location) {
        msg.type = FETCH_REDIRECT;
        msg.data.redirect = f->location;
        send_msg(f, &msg);
        return true;
    }
    if (f->http_code == 401) {
        msg.type = FETCH_AUTH;
        msg.data.auth.realm = f->realm;
        send_msg(f, &msg);
        return true;
    }
    if (f->only_2xx && (f->http_code < 200 || f->http_code > 299)) {
        msg.type = FETCH_ERROR;
        msg.data.error = messages_get("Not2xx");
        send_msg(f, &msg);
        return true;
    }
    return false;
}

static void header_line(struct pf *f, const char *d, size_t size)
{
    size_t i;
#define SKIP_ST(o) for (i = (o); i < size && (d[i] == ' ' || d[i] == '\t'); i++)
    if (size > 12 && strncasecmp(d, "Location:", 9) == 0) {
        SKIP_ST(9);
        free(f->location);
        f->location = strndup(d + i, size - i);
        if (f->location) {
            for (int k = (int)strlen(f->location) - 1; k >= 0 && strchr(" \t\r\n", f->location[k]); k--)
                f->location[k] = 0;
        }
    } else if (size > 17 && strncasecmp(d, "WWW-Authenticate:", 17) == 0) {
        const char *r = strcasestr(d, "realm=\"");
        if (r) {
            r += 7;
            const char *e = strchr(r, '"');
            if (e) {
                free(f->realm);
                f->realm = strndup(r, e - r);
            }
        }
    } else if (size > 11 && strncasecmp(d, "Set-Cookie:", 11) == 0) {
        SKIP_ST(11);
        fetch_set_cookie(f->fh, d + i);
    }
#undef SKIP_ST
}

/* ends the fetch on the core's side (curl's stop + free) */
static void finish(struct pf *f)
{
    fetch_remove_from_queues(f->fh);
    fetch_free(f->fh);
}

static void papp_fetch_poll(lwc_string *scheme)
{
    (void)scheme;
    struct pf *f = s_active, *next;
    for (; f; f = next) {
        next = f->next;
        unsigned gen = s_gen;
        if (f->freed) {
            papp_mutex_lock(s_lock);
            bool done = !f->running;
            papp_mutex_unlock(s_lock);
            if (done) {
                unlink_active(f);
                pf_destroy(f);
            }
            continue;
        }
        struct ev *e;
        while ((e = ev_pop(f)) != NULL) {
            fetch_msg msg;
            bool end = false;
            switch (e->type) {
            case EV_STATUS:
                f->http_code = e->status;
                fetch_set_http_code(f->fh, e->status);
                f->had_headers = false;
                free(f->location);
                f->location = NULL;
                break;
            case EV_HEADER:
                header_line(f, e->data, e->len);
                msg.type = FETCH_HEADER;
                msg.data.header_or_data.buf = (const uint8_t *)e->data;
                msg.data.header_or_data.len = e->len;
                send_msg(f, &msg);
                break;
            case EV_DATA:
                if (f->http_code == 401)
                    break;                     /* body of an auth request is not shown */
                if (!f->had_headers && process_headers(f)) {
                    end = true;
                    break;
                }
                msg.type = FETCH_DATA;
                msg.data.header_or_data.buf = (const uint8_t *)e->data;
                msg.data.header_or_data.len = e->len;
                send_msg(f, &msg);
                break;
            case EV_DONE:
                end = true;
                if (!f->had_headers && process_headers(f))
                    break;
                msg.type = FETCH_FINISHED;
                send_msg(f, &msg);
                break;
            case EV_ERROR:
                end = true;
                if (e->err == ERR_CERT) {
                    msg.type = FETCH_CERT_ERR;
                } else if (e->err == ERR_SSL) {
                    msg.type = FETCH_SSL_ERR;
                } else if (e->err == ERR_TIMEOUT) {
                    msg.type = FETCH_TIMEDOUT;
                    msg.data.error = e->data;
                } else {
                    msg.type = FETCH_ERROR;
                    msg.data.error = e->data;
                }
                papp_log("fetch: failed (%s): %s\n", e->data, nsurl_access(f->url));
                send_msg(f, &msg);
                break;
            }
            free(e);
            if (f->stop_requested || end) {
                f->abort = true;
                finish(f);                     /* frees f (now or when the worker lets go) */
                break;
            }
        }
        if (gen != s_gen)
            next = s_active;                   /* callbacks started or ended fetches: rescan */
    }
}

static int papp_fetch_fdset(lwc_string *scheme, fd_set *r, fd_set *w, fd_set *e)
{
    (void)scheme; (void)r; (void)w; (void)e;
    return -1;
}

nserror fetch_papp_register(void)
{
    static const struct fetcher_operation_table ops = {
        .initialise = papp_fetch_initialise,
        .acceptable = papp_fetch_can_fetch,
        .setup = papp_fetch_setup,
        .start = papp_fetch_start,
        .abort = papp_fetch_abort,
        .free = papp_fetch_free,
        .poll = papp_fetch_poll,
        .fdset = papp_fetch_fdset,
        .finalise = papp_fetch_finalise,
    };
    static const char *schemes[] = { "http", "https" };
    for (unsigned i = 0; i < 2; i++) {
        lwc_string *s;
        if (lwc_intern_string(schemes[i], strlen(schemes[i]), &s) != lwc_error_ok)
            return NSERROR_NOMEM;
        nserror r = fetcher_add(s, &ops);
        if (r != NSERROR_OK)
            return r;
    }
    return NSERROR_OK;
}
