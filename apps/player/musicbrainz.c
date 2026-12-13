#include "musicbrainz.h"

#include "papp/papp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MB_BODY_MAX (64u * 1024u)
#define MB_TOKEN_MAX 12288
#define MB_URL_MAX 1200

typedef struct {
    int start, end, next;
    uint8_t type;
} json_token_t;

enum { JT_STRING = 1, JT_OBJECT, JT_ARRAY, JT_PRIMITIVE };

typedef struct {
    const char *text;
    size_t len, pos;
    json_token_t *tokens;
    int count, capacity;
} json_parser_t;

static void json_ws(json_parser_t *p)
{
    while (p->pos < p->len && (p->text[p->pos] == ' ' || p->text[p->pos] == '\t' ||
                               p->text[p->pos] == '\r' || p->text[p->pos] == '\n')) p->pos++;
}

static int json_value(json_parser_t *p, int depth)
{
    if (depth > 48 || p->count >= p->capacity) return -1;
    json_ws(p);
    if (p->pos >= p->len) return -1;
    int id = p->count++;
    json_token_t *t = &p->tokens[id];
    t->start = (int)p->pos;
    t->type = JT_PRIMITIVE;
    char ch = p->text[p->pos++];
    if (ch == '"') {
        t->type = JT_STRING;
        t->start = (int)p->pos;
        while (p->pos < p->len) {
            char c = p->text[p->pos++];
            if (c == '"') { t->end = (int)p->pos - 1; t->next = p->count; return id; }
            if (c == '\\') {
                if (p->pos >= p->len) return -1;
                c = p->text[p->pos++];
                if (c == 'u') {
                    for (int i = 0; i < 4; i++) {
                        if (p->pos >= p->len) return -1;
                        char h = p->text[p->pos++];
                        if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F'))) return -1;
                    }
                } else if (!strchr("\\\"/bfnrt", c)) return -1;
            }
        }
        return -1;
    }
    if (ch == '{' || ch == '[') {
        bool object = ch == '{';
        t->type = object ? JT_OBJECT : JT_ARRAY;
        json_ws(p);
        char close = object ? '}' : ']';
        if (p->pos < p->len && p->text[p->pos] == close) p->pos++;
        else {
            for (;;) {
                json_ws(p);
                if (object) {
                    if (p->pos >= p->len || p->text[p->pos] != '"' || json_value(p, depth + 1) < 0) return -1;
                    json_ws(p);
                    if (p->pos >= p->len || p->text[p->pos++] != ':') return -1;
                }
                if (json_value(p, depth + 1) < 0) return -1;
                json_ws(p);
                if (p->pos >= p->len) return -1;
                char sep = p->text[p->pos++];
                if (sep == close) break;
                if (sep != ',') return -1;
            }
        }
        t = &p->tokens[id];
        t->end = (int)p->pos;
        t->next = p->count;
        return id;
    }
    p->pos--;
    while (p->pos < p->len && p->text[p->pos] != ',' && p->text[p->pos] != ']' && p->text[p->pos] != '}' &&
           p->text[p->pos] != ' ' && p->text[p->pos] != '\t' && p->text[p->pos] != '\r' && p->text[p->pos] != '\n')
        p->pos++;
    if (p->pos == (size_t)t->start) return -1;
    t->end = (int)p->pos;
    t->next = p->count;
    return id;
}

static bool token_eq(const char *src, const json_token_t *t, const char *s)
{
    size_t n = strlen(s);
    return t && t->type == JT_STRING && (size_t)(t->end - t->start) == n && !memcmp(src + t->start, s, n);
}

static int object_get(const char *src, const json_token_t *tokens, int id, const char *key)
{
    if (id < 0 || tokens[id].type != JT_OBJECT) return -1;
    for (int k = id + 1; k < tokens[id].next;) {
        int v = tokens[k].next;
        if (v >= tokens[id].next) return -1;
        if (token_eq(src, &tokens[k], key)) return v;
        k = tokens[v].next;
    }
    return -1;
}

static int array_at(const json_token_t *tokens, int id, int wanted)
{
    if (id < 0 || tokens[id].type != JT_ARRAY || wanted < 0) return -1;
    int i = id + 1;
    while (wanted-- && i < tokens[id].next) i = tokens[i].next;
    return i < tokens[id].next ? i : -1;
}

static int token_int(const char *src, const json_token_t *t)
{
    if (!t || t->type != JT_STRING) return -1;
    int value = 0;
    for (int i = t->start; i < t->end; i++) {
        if (src[i] < '0' || src[i] > '9') return -1;
        value = value * 10 + src[i] - '0';
        if (value > 999) return -1;
    }
    return value;
}

static unsigned hex4(const char *s)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        unsigned d = c >= '0' && c <= '9' ? c - '0' :
                     c >= 'a' && c <= 'f' ? c - 'a' + 10 : c - 'A' + 10;
        v = (v << 4) | d;
    }
    return v;
}

static void utf8_put(char *out, size_t cap, size_t *used, unsigned cp)
{
    uint8_t b[4]; size_t n;
    if (cp <= 0x7F) { b[0] = cp; n = 1; }
    else if (cp <= 0x7FF) { b[0] = 0xC0 | (cp >> 6); b[1] = 0x80 | (cp & 63); n = 2; }
    else if (cp <= 0xFFFF) { b[0] = 0xE0 | (cp >> 12); b[1] = 0x80 | ((cp >> 6) & 63); b[2] = 0x80 | (cp & 63); n = 3; }
    else { b[0] = 0xF0 | (cp >> 18); b[1] = 0x80 | ((cp >> 12) & 63); b[2] = 0x80 | ((cp >> 6) & 63); b[3] = 0x80 | (cp & 63); n = 4; }
    if (*used + n >= cap) return;
    memcpy(out + *used, b, n); *used += n;
}

static void token_string(const char *src, const json_token_t *t, char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = 0;
    if (!t || t->type != JT_STRING) return;
    size_t used = 0;
    for (int i = t->start; i < t->end && used + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c != '\\') { out[used++] = (char)c; continue; }
        if (++i >= t->end) break;
        c = (unsigned char)src[i];
        if (c == '"' || c == '\\' || c == '/') out[used++] = (char)c;
        else if (c == 'b') out[used++] = '\b'; else if (c == 'f') out[used++] = '\f';
        else if (c == 'n') out[used++] = '\n'; else if (c == 'r') out[used++] = '\r'; else if (c == 't') out[used++] = '\t';
        else if (c == 'u' && i + 4 < t->end) {
            unsigned cp = hex4(src + i + 1); i += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < t->end && src[i + 1] == '\\' && src[i + 2] == 'u') {
                unsigned low = hex4(src + i + 3);
                if (low >= 0xDC00 && low <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + low - 0xDC00; i += 6; }
            }
            utf8_put(out, cap, &used, cp);
        }
    }
    out[used] = 0;
}

static void append_text(char *out, size_t cap, const char *text)
{
    size_t used = strlen(out), n = strlen(text);
    if (used < cap && n < cap - used) memcpy(out + used, text, n + 1);
}

static int find_artist(const char *src, const json_token_t *tokens, int id, char *out, size_t cap)
{
    if (!out || !cap) return 0;
    out[0] = 0;
    if (id < 0 || tokens[id].type != JT_ARRAY) return 0;
    for (int item = array_at(tokens, id, 0); item >= 0 && item < tokens[id].next; item = tokens[item].next) {
        if (tokens[item].type == JT_OBJECT) {
            char name_buf[MB_TEXT_MAX], join_buf[16];
            int name = object_get(src, tokens, item, "name");
            if (name < 0) {
                int artist = object_get(src, tokens, item, "artist");
                name = object_get(src, tokens, artist, "name");
            }
            int join = object_get(src, tokens, item, "joinphrase");
            token_string(src, name >= 0 ? &tokens[name] : NULL, name_buf, sizeof(name_buf));
            token_string(src, join >= 0 ? &tokens[join] : NULL, join_buf, sizeof(join_buf));
            append_text(out, cap, name_buf);
            append_text(out, cap, join_buf);
        } else if (tokens[item].type == JT_STRING) {
            char join_buf[16];
            token_string(src, &tokens[item], join_buf, sizeof(join_buf));
            append_text(out, cap, join_buf);
        }
    }
    return out[0] != 0;
}

static bool parse_metadata(const char *body, size_t len, musicbrainz_metadata_t *out)
{
    json_token_t *tokens = papp_alloc(MB_TOKEN_MAX * sizeof(*tokens), PAPP_MEM_LARGE, 16);
    if (!tokens) return false;
    json_parser_t parser = {.text = body, .len = len, .tokens = tokens, .capacity = MB_TOKEN_MAX};
    int root = json_value(&parser, 0);
    bool found = false;
    if (root >= 0) {
        int releases = object_get(body, tokens, root, "releases");
        for (int ri = 0; releases >= 0 && ri < 8; ri++) {
            int release = array_at(tokens, releases, ri);
            if (release < 0) break;
            int media = object_get(body, tokens, release, "media");
            for (int mi = 0; media >= 0 && mi < 8; mi++) {
                int medium = array_at(tokens, media, mi);
                if (medium < 0) break;
                int tracks = object_get(body, tokens, medium, "tracks");
                if (tracks < 0 || tokens[tracks].type != JT_ARRAY) continue;
                int title = object_get(body, tokens, release, "title");
                token_string(body, title >= 0 ? &tokens[title] : NULL, out->album, sizeof(out->album));
                find_artist(body, tokens, object_get(body, tokens, release, "artist-credit"), out->artist, sizeof(out->artist));
                for (int ti = 0; ti < 100; ti++) {
                    int track = array_at(tokens, tracks, ti);
                    if (track < 0) break;
                    int number = object_get(body, tokens, track, "number");
                    int num = number >= 0 ? token_int(body, &tokens[number]) : -1;
                    if (num < 1 || num > 99) continue;
                    int track_title = object_get(body, tokens, track, "title");
                    if (track_title < 0 || tokens[track_title].type != JT_STRING) {
                        int recording = object_get(body, tokens, track, "recording");
                        track_title = object_get(body, tokens, recording, "title");
                    }
                    token_string(body, track_title >= 0 ? &tokens[track_title] : NULL, out->track[num], MB_TEXT_MAX);
                    int recording = object_get(body, tokens, track, "recording");
                    find_artist(body, tokens, object_get(body, tokens, recording, "artist-credit"),
                                out->track_artist[num], MB_TEXT_MAX);
                    if (!out->artist[0]) {
                        find_artist(body, tokens, object_get(body, tokens, recording, "artist-credit"), out->artist, sizeof(out->artist));
                    }
                }
                if (out->album[0] || out->artist[0]) { found = true; break; }
            }
            if (found) break;
        }
    }
    papp_free(tokens);
    return found;
}

int musicbrainz_lookup(const cd_audio_toc_t *toc, musicbrainz_metadata_t *out)
{
    if (!toc || !out || !toc->first_track || toc->last_track < toc->first_track || toc->last_track > 99 ||
        !toc->leadout_lba) return PAPP_E_ARG;
    memset(out, 0, sizeof(*out));
    char url[MB_URL_MAX];
    int n = snprintf(url, sizeof(url), "https://musicbrainz.org/ws/2/discid/-?toc=%u+%u+%lu",
                     toc->first_track, toc->last_track, (unsigned long)(toc->leadout_lba + 150));
    for (unsigned tr = toc->first_track; n > 0 && (size_t)n < sizeof(url) && tr <= toc->last_track; tr++) {
        if (!toc->track_present[tr]) return PAPP_E_IO;
        n += snprintf(url + n, sizeof(url) - (size_t)n, "+%lu", (unsigned long)(toc->track_lba[tr] + 150));
    }
    if (n <= 0 || (size_t)n >= sizeof(url)) return PAPP_E_LIMIT;
    n += snprintf(url + n, sizeof(url) - (size_t)n, "&inc=artist-credits+recordings&fmt=json&cdstubs=no");
    if (n <= 0 || (size_t)n >= sizeof(url)) return PAPP_E_LIMIT;

    const papp_if_net_t *net = papp_net();
    if (!net || net->hdr.version < PAPP_IF_NET_VER || net->hdr.size < sizeof(*net)) return PAPP_E_UNSUPPORTED;
    int r = net->up(6000);
    if (r != PAPP_E_OK) return r;
    papp_http_req_t req = {
        .url = url,
        .headers = "User-Agent: P4Launcher-MediaPlayer/" PAPP_APP_VERSION " (https://github.com/giltal/ESP32_P4_Launcher)\r\nAccept: application/json\r\n",
        .timeout_ms = 12000,
        .max_redirects = 3,
    };
    int status = 0;
    papp_http_t *http = net->http_open(&req, &status);
    if (!http) { papp_log("player: MusicBrainz HTTP open failed (%d)\n", status); return status < 0 ? status : PAPP_E_IO; }
    if (status != 200) {
        papp_log("player: MusicBrainz returned HTTP %d\n", status);
        net->http_close(http);
        return PAPP_E_IO;
    }
    char *body = papp_alloc(MB_BODY_MAX + 1, PAPP_MEM_LARGE, 16);
    if (!body) { net->http_close(http); return PAPP_E_NOMEM; }
    size_t used = 0;
    for (;;) {
        int got = net->http_read(http, body + used, MB_BODY_MAX - used);
        if (got < 0) { r = got; break; }
        if (!got) { r = PAPP_E_OK; break; }
        used += (size_t)got;
        if (used == MB_BODY_MAX) { r = PAPP_E_LIMIT; break; }
    }
    net->http_close(http);
    if (r == PAPP_E_OK) {
        body[used] = 0;
        out->found = parse_metadata(body, used, out);
        papp_log("player: MusicBrainz lookup %s (%lu response bytes)%s%s\n", out->found ? "matched" : "no match",
                 (unsigned long)used, out->found ? ": " : "", out->found ? out->album : "");
        if (!out->found) r = PAPP_E_ARG;
    }
    papp_free(body);
    return r;
}
