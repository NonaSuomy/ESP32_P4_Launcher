/*
 * Synth and oscilloscope (education): see what a sound looks like.
 *
 * A sound is the air pushed back and forth. The speaker gets a list of numbers, 32000 every
 * second, each one how far to push it. The synth makes those numbers:
 *   - pitch = how many times a second the shape repeats (A4 = 440 Hz; one octave up = 2x),
 *   - timbre = the shape: a sine is pure, square and saw sound buzzy (they hold many harmonics),
 *     noise has no repeating shape at all.
 * The scope (left) draws the numbers as they go to the speaker; the spectrum (right) shows
 * which frequencies are in them (a Fourier transform): a sine is one bar, a saw a whole row.
 * Echo adds what was played 300 ms ago, a little quieter.
 *
 * Touch the keys (several at once make a chord). A class-compliant USB-MIDI keyboard can also
 * play the synth. Pad: A / B / Y play C / E / G, L1 / R1 change the shape, UP / DOWN the octave,
 * LEFT / RIGHT focus Files / Demo, A selects; Start switches 2-octave / 88-key view.
 * Right stick bends pitch / adds modulation. X exits.
 * USB keyboard: A S D F G H J K = white keys, W E T Y U = black keys.
 */
#include <math.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "edu_ui.h"

PAPP_MANIFEST(.id = "edu.synth", .name = "Synth", .version = PAPP_APP_VERSION, .main_stack = 16384);

#define RATE 32000
#define BLOCK 256                       /* frames per write: 8 ms */
#define VOICES 8
#define MIDI_USB_MAX_LIST 16            /* the USB API's 4-device limit is open handles, not enumeration */
#define SCOPE_N 2048                    /* recent output, for the scope and the spectrum */
#define FFT_N 512
#define ECHO_N (RATE * 3 / 10)

enum { W_SINE, W_SQUARE, W_SAW, W_TRIANGLE, W_NOISE, WAVES };
static const char *const wave_name[WAVES] = { "Sine", "Square", "Saw", "Triangle", "Noise" };
enum { ID_WAVE = 1, ID_OCT_DOWN = 10, ID_OCT_UP, ID_ECHO, ID_FILES, ID_DEMO, ID_FULL, ID_KEY = 20 };

/* Screen layout */
#define SC_X 20                         /* scope */
#define SC_Y 112
#define SC_W 448
#define SC_H 150
#define SP_X 480                        /* spectrum */
#define SP_W 300
#define KB_X 22                         /* keyboard: 2 octaves, 14 white keys */
#define KB_Y 330
#define KB_H 134
#define WK_W 54
#define BK_W 34
#define BK_H 82

typedef struct {
    volatile bool gate;                 /* key held */
    volatile uint32_t step;             /* phase step per sample (2^32 = one cycle) */
    volatile int key;                   /* which key holds it, -1 free */
    uint32_t phase;
    uint32_t age;                          /* allocation order, for deterministic stealing */
    float env;                          /* 0..1: rises fast when held, falls when let go */
} voice_t;

static voice_t s_voice[VOICES];
static uint32_t s_voice_age;
static volatile int s_wave = W_SAW;
static volatile bool s_echo, s_stop;
static volatile float s_pitch_ratio = 1.0f;
static volatile uint8_t s_local_modulation;
enum { KEYBOARD_TWO_OCTAVE, KEYBOARD_76_KEY, KEYBOARD_88_KEY };
static uint8_t s_keyboard_mode;
static int s_octave = 4;                /* the left C is C4 (middle C) */
static int16_t s_scope[SCOPE_N];        /* written by the audio thread, read by the main one */
static volatile uint32_t s_scope_pos;
static int16_t *s_echo_buf;
static uint32_t s_echo_pos, s_noise = 0x12345u;
static float s_sine[1024];
static bool s_quit;
static const papp_if_usbh_t *s_usbh;
static volatile bool s_midi_stop, s_midi_connected;
static papp_usb_dev_t *s_midi_dev;
static papp_mutex_t *s_midi_dev_lock;
static volatile uint8_t s_midi_out_ep;
static volatile uint16_t s_midi_out_channels = 1;
static volatile uint8_t s_midi_held[16][128];
static volatile uint8_t s_midi_sustained[16][128];
static volatile uint8_t s_midi_sustain[16];
static volatile uint8_t s_midi_active[128];
static volatile uint8_t s_midi_playing_notes[128];
static volatile uint8_t s_visual_down[128];
static volatile int s_midi_last_note = -1;
static volatile uint8_t s_midi_last_velocity;
static volatile uint32_t s_midi_note_ons, s_midi_note_offs;
static bool s_note_down[128];
static volatile bool s_play_stop, s_playing;
static volatile uint16_t s_play_progress;
static papp_thread_t *s_play_thread;
static char s_play_title[96];
static char s_midi_root[16] = "/sd";
static volatile int s_play_result;
static int s_ui_focus;

/* ── Sound ─────────────────────────────────────────────────────────────── */

static float midi_freq(int note)        /* MIDI note 69 = A4 = 440 Hz */
{
    return 440.0f * powf(2.0f, (note - 69) / 12.0f);
}

static float wave(int w, uint32_t phase)
{
    float t = phase * (1.0f / 4294967296.0f);       /* 0..1 along the cycle */
    switch (w) {
    case W_SINE: return s_sine[phase >> 22];
    case W_SQUARE: return t < 0.5f ? 0.6f : -0.6f;
    case W_SAW: return (2 * t - 1) * 0.7f;
    case W_TRIANGLE: return (t < 0.5f ? 4 * t - 1 : 3 - 4 * t);
    default:
        s_noise ^= s_noise << 13;
        s_noise ^= s_noise >> 17;
        s_noise ^= s_noise << 5;
        return ((int32_t)s_noise >> 16) * (0.6f / 32768.0f);
    }
}

static int audio_thread(void *arg)
{
    papp_audio_stream_t *a = arg;
    static int16_t out[BLOCK];
    uint32_t vibrato_phase = 0;
    const uint32_t vibrato_step = (uint32_t)(5.0f / RATE * 4294967296.0f);
    while (!s_stop && !papp_exit_requested()) {
        int w = s_wave;
        for (int i = 0; i < BLOCK; i++) {
            float mix = 0;
            const uint8_t modulation = s_local_modulation;
            const float vibrato = modulation
                ? s_sine[vibrato_phase >> 22] * (modulation * (0.04f / 127.0f)) : 0.0f;
            if (modulation) vibrato_phase += vibrato_step;
            for (int v = 0; v < VOICES; v++) {
                voice_t *p = &s_voice[v];
                if (p->gate) p->env += (1.0f - p->env) * 0.004f;    /* attack about 8 ms */
                else if (p->env > 0) p->env = p->env < 0.0005f ? 0 : p->env * 0.9993f;  /* release */
                if (p->env <= 0) continue;
                mix += wave(w, p->phase) * p->env;
                p->phase += (uint32_t)(p->step * s_pitch_ratio * (1.0f + vibrato));
            }
            mix *= 0.3f;
            if (s_echo) {                                   /* the sound of 300 ms ago, at 45% */
                mix += s_echo_buf[s_echo_pos] * (0.45f / 32767.0f);
            }
            if (mix > 1) mix = 1;
            if (mix < -1) mix = -1;
            int16_t v16 = (int16_t)(mix * 32000);
            s_echo_buf[s_echo_pos] = s_echo ? v16 : 0;
            s_echo_pos = (s_echo_pos + 1) % ECHO_N;
            out[i] = v16;
            s_scope[(s_scope_pos + i) % SCOPE_N] = v16;
        }
        s_scope_pos = (s_scope_pos + BLOCK) % SCOPE_N;
        papp_audio_write(a, out, BLOCK, 200);
    }
    return 0;
}

/* A key goes down / up: find it a voice, or let its voice go */
static void key_down(int note)
{
    for (int v = 0; v < VOICES; v++)
        if (s_voice[v].gate && s_voice[v].key == note) return;
    int best = -1;
    float quiet = 2;
    for (int v = 0; v < VOICES; v++) {
        if (!s_voice[v].gate && s_voice[v].env < quiet) {
            quiet = s_voice[v].env;
            best = v;
        }
    }
    if (best < 0) {
        /* All voices are held: steal the quietest, then the oldest on a tie. */
        best = 0;
        for (int v = 1; v < VOICES; v++)
            if (s_voice[v].env < s_voice[best].env ||
                (s_voice[v].env == s_voice[best].env && s_voice[v].age < s_voice[best].age))
                best = v;
    }
    voice_t *p = &s_voice[best];
    p->key = note;
    p->age = ++s_voice_age;
    p->step = (uint32_t)(midi_freq(note) / RATE * 4294967296.0f);
    p->gate = true;
}

static void key_up(int note)
{
    for (int v = 0; v < VOICES; v++)
        if (s_voice[v].key == note) s_voice[v].gate = false;
}

/* ── Spectrum: a 512-point FFT of the latest output ────────────────────── */

static float s_re[FFT_N], s_im[FFT_N], s_mag[FFT_N / 2], s_hann[FFT_N];

static void fft(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {            /* bit-reversed order */
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {        /* butterflies */
        float a = -2 * (float)M_PI / len;
        float wr = cosf(a), wi = sinf(a);
        for (int i = 0; i < n; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                int p = i + k, q = p + len / 2;
                float tr = re[q] * cr - im[q] * ci, ti = re[q] * ci + im[q] * cr;
                re[q] = re[p] - tr; im[q] = im[p] - ti;
                re[p] += tr; im[p] += ti;
                float nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
}

static void spectrum(void)
{
    uint32_t end = s_scope_pos;
    for (int i = 0; i < FFT_N; i++) {
        s_re[i] = s_scope[(end + SCOPE_N - FFT_N + i) % SCOPE_N] * s_hann[i] * (1.0f / 32768.0f);
        s_im[i] = 0;
    }
    fft(s_re, s_im, FFT_N);
    for (int i = 0; i < FFT_N / 2; i++) {
        float m = sqrtf(s_re[i] * s_re[i] + s_im[i] * s_im[i]);
        float db = 20 * log10f(m + 1e-6f);          /* decibels: each 20 = 10x louder */
        float v = (db + 48) / 54;                   /* -48 dB .. +6 dB -> 0..1 */
        v = v < 0 ? 0 : v > 1 ? 1 : v;
        s_mag[i] = s_mag[i] * 0.6f + v * 0.4f;      /* a little smoothing */
    }
}

/* ── Screen ────────────────────────────────────────────────────────────── */

static const int black_after[5] = { 0, 1, 3, 4, 5 };    /* black keys follow white keys C D F G A */
static const int white_semi[7] = { 0, 2, 4, 5, 7, 9, 11 };
static const int black_semi[5] = { 1, 3, 6, 8, 10 };

/* Which key (0..23) is at a point of the keyboard, -1 none */
static int key_at(int x, int y)
{
    if (s_keyboard_mode != KEYBOARD_TWO_OCTAVE) return -1; /* wide views are monitors, not tiny touch targets */
    if (x < KB_X || x >= KB_X + 14 * WK_W || y < KB_Y || y >= KB_Y + KB_H) return -1;
    if (y < KB_Y + BK_H)
        for (int o = 0; o < 2; o++)
            for (int b = 0; b < 5; b++) {
                int bx = KB_X + (o * 7 + black_after[b] + 1) * WK_W - BK_W / 2;
                if (x >= bx && x < bx + BK_W) return o * 12 + black_semi[b];
            }
    int w = (x - KB_X) / WK_W;
    return (w / 7) * 12 + white_semi[w % 7];
}

static bool s_down[24];                 /* keys held, from touch, pad and keyboard */

static void draw_keyboard(void)
{
    if (s_keyboard_mode != KEYBOARD_TWO_OCTAVE) {
        const int x0 = s_keyboard_mode == KEYBOARD_76_KEY ? 10 : KB_X;
        const int width = s_keyboard_mode == KEYBOARD_76_KEY ? 780 : 756;
        const int first_note = s_keyboard_mode == KEYBOARD_76_KEY ? 28 : 21;
        const int last_note = s_keyboard_mode == KEYBOARD_76_KEY ? 103 : 108;
        /* E1..G7 contains 45 white keys. Dividing by the 88-key count left a
         * visible blank strip on the right in 76-key mode. */
        const int white_count = s_keyboard_mode == KEYBOARD_76_KEY ? 45 : 52;
        const int key_bottom = KB_Y + KB_H;
        const int white_w = width / white_count;
        int white_index = 0;
        /* White keys A0 through C8 (MIDI 21..108). */
        for (int note = first_note; note <= last_note; note++) {
            const int pc = note % 12;
            if (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10) continue;
            int x1 = x0 + white_index * width / white_count;
            int x2 = x0 + (white_index + 1) * width / white_count;
            ui_fill(x1, KB_Y, x2 - x1 - 1, KB_H, s_visual_down[note] ? UI_RGB(0x7FC8FF) : UI_RGB(0xE8EDF5));
            if (pc == 0) {
                char label[8];
                snprintf(label, sizeof(label), "C%d", note / 12 - 1);
                ui_text_c(ui_small, x1 + (x2 - x1) / 2, key_bottom - 12, label, UI_RGB(0x5A6478));
            }
            white_index++;
        }
        /* Black keys sit on the boundary after their preceding white key. */
        white_index = 0;
        const int black_w = s_keyboard_mode == KEYBOARD_76_KEY ? 12 : (white_w > 10 ? 9 : white_w - 1);
        const int black_h = KB_H * 3 / 5;
        for (int note = first_note; note <= last_note; note++) {
            const int pc = note % 12;
            if (pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10) {
                int center = x0 + white_index * width / white_count;
                int x = center - black_w / 2;
                ui_fill(x, KB_Y, black_w, black_h,
                        s_visual_down[note] ? C_BLUE : UI_RGB(0x161B26));
            } else {
                white_index++;
            }
        }
        return;
    }
    for (int w = 0; w < 14; w++) {
        int key = (w / 7) * 12 + white_semi[w % 7];
        ui_rrect(KB_X + w * WK_W + 1, KB_Y, WK_W - 2, KB_H, 6, s_down[key] ? UI_RGB(0x7FC8FF) : UI_RGB(0xE8EDF5));
        if (w % 7 == 0) {
            char n[8];
            snprintf(n, sizeof(n), "C%d", s_octave + w / 7);
            ui_text_c(ui_small, KB_X + w * WK_W + WK_W / 2, KB_Y + KB_H - 18, n, UI_RGB(0x5A6478));
        }
    }
    for (int o = 0; o < 2; o++)
        for (int b = 0; b < 5; b++) {
            int key = o * 12 + black_semi[b];
            int bx = KB_X + (o * 7 + black_after[b] + 1) * WK_W - BK_W / 2;
            ui_rrect(bx, KB_Y, BK_W, BK_H, 5, s_down[key] ? C_BLUE : UI_RGB(0x161B26));
        }
}

static void draw_scope(void)
{
    ui_rrect(SC_X, SC_Y, SC_W, SC_H, 12, UI_RGB(0x04140C));
    int stride;
    uint16_t *px = ui_pixels(&stride);
    int mid = SC_Y + SC_H / 2;
    for (int x = SC_X + 8; x < SC_X + SC_W - 8; x++) px[mid * stride + x] = UI_RGB(0x14402A);
    for (int x = SC_X + 8 + 64; x < SC_X + SC_W - 8; x += 64)    /* grid: 64 samples = 2 ms */
        for (int y = SC_Y + 6; y < SC_Y + SC_H - 6; y += 3) px[y * stride + x] = UI_RGB(0x14402A);

    /* trigger: start where the wave crosses zero going up, so a steady note stands still */
    uint32_t end = s_scope_pos;
    int n = SC_W - 16, start = (int)(end + SCOPE_N - n - 600) % SCOPE_N;
    for (int i = 0; i < 560; i++) {
        int a = s_scope[(start + i) % SCOPE_N], b = s_scope[(start + i + 1) % SCOPE_N];
        if (a < 0 && b >= 0) { start = (start + i + 1) % SCOPE_N; break; }
    }
    int py = mid;
    for (int i = 0; i < n; i++) {
        int y = mid - s_scope[(start + i) % SCOPE_N] * (SC_H / 2 - 8) / 32768;
        int x = SC_X + 8 + i, y0 = py < y ? py : y, y1 = py < y ? y : py;
        for (int yy = y0; yy <= y1; yy++) px[yy * stride + x] = UI_RGB(0x46F08C);
        py = y;
    }
    ui_text_l(ui_small, SC_X + 12, SC_Y + 16, "SCOPE   2 ms a line", UI_RGB(0x2E9A60));
}

static void draw_spectrum(void)
{
    ui_rrect(SP_X, SC_Y, SP_W, SC_H, 12, UI_RGB(0x0B1226));
    /* bins 0..71 = 0..4.5 kHz (62.5 Hz each), 4 px a bar */
    int base = SC_Y + SC_H - 26;
    for (int i = 1; i < 72; i++) {
        int h = (int)(s_mag[i] * (SC_H - 52));
        if (h > 0) ui_fill(SP_X + 6 + i * 4, base - h, 3, h, ui_mix(C_BLUE, C_ORANGE, (int)(s_mag[i] * 256)));
    }
    ui_text_l(ui_small, SP_X + 12, SC_Y + 16, "SPECTRUM", UI_RGB(0x5A78B0));
    ui_text_l(ui_small, SP_X + 10, base + 13, "0", C_FAINT);
    ui_text_c(ui_small, SP_X + 10 + 32 * 4, base + 13, "2 kHz", C_FAINT);
    ui_text_r(ui_small, SP_X + SP_W - 8, base + 13, "4.5", C_FAINT);
}

static void draw(papp_surface_t *s)
{
    ui_begin(s);
    static const char *const names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    char status[96] = "Touch/MIDI   D-pad Left/Right: Files/Demo";
    int held = -1, nheld = 0;
    for (int k = 0; k < 24; k++)
        if (s_down[k]) { if (held < 0) held = k; nheld++; }
    if (s_ui_focus == ID_FULL)
        snprintf(status, sizeof(status), "Keyboard range selected   A: cycle modes");
    else if (s_ui_focus == ID_FILES)
        snprintf(status, sizeof(status), "Files selected   A: browse   Right: Demo");
    else if (s_ui_focus == ID_DEMO)
        snprintf(status, sizeof(status), "Demo selected   A: play / stop   Left: Files");
    else if (s_keyboard_mode == KEYBOARD_88_KEY)
        snprintf(status, sizeof(status), "88-key monitor A0-C8   Start: 2-octave view");
    else if (s_keyboard_mode == KEYBOARD_76_KEY)
        snprintf(status, sizeof(status), "76-key monitor E1-G7   Start: 88-key view");
    else if (held >= 0)
        snprintf(status, sizeof(status), "%s%d  %d Hz%s     %s", names[held % 12], s_octave + held / 12,
                 (int)(midi_freq(12 * (s_octave + 1) + held) + 0.5f),
                 nheld > 1 ? "  (+ more)" : "", wave_name[s_wave]);
    else if (s_playing)
        snprintf(status, sizeof(status), "Playing MIDI: %.65s", s_play_title);
    else if (s_midi_last_note >= 0) {
        const int note = s_midi_last_note;
        snprintf(status, sizeof(status), "USB MIDI %s%d  %d Hz  vel %u%s", names[note % 12], note / 12 - 1,
                 (int)(midi_freq(note) + 0.5f), (unsigned)s_midi_last_velocity,
                 s_midi_connected ? "  connected" : "");
    }
    ui_bar("Synth", NULL, 0, 0, status, held >= 0 ? C_GREEN : C_DIM, false);
    draw_scope();
    draw_spectrum();
    if (s_playing) {
        const int bar_x = 20, bar_y = 264, bar_w = 760, bar_h = 5;
        ui_fill(bar_x, bar_y, bar_w, bar_h, UI_RGB(0x182438));
        const int filled = (int)((uint32_t)bar_w * s_play_progress / 1000u);
        if (filled > 0) ui_fill(bar_x, bar_y, filled, bar_h, C_GREEN);
    }

    for (int w = 0; w < WAVES; w++) {                   /* the shape */
        int x = 20 + w * 72;
        bool on = s_wave == w;
        ui_rrect(x, 274, 68, 44, 22, ui_pressed_color(ID_WAVE + w, on ? C_BLUE : C_RAISED));
        ui_text_c(ui_small, x + 34, 296, wave_name[w], on ? C_TEXT : C_DIM);
        ui_hit(x, 274, 68, 44, ID_WAVE + w, UI_TAP);
    }
    char oct[16];                                       /* octave */
    ui_rrect(382, 274, 40, 44, 20, ui_pressed_color(ID_OCT_DOWN, C_RAISED));
    ui_text_c(ui_med, 402, 294, "-", C_TEXT);
    ui_hit(382, 274, 40, 44, ID_OCT_DOWN, UI_TAP);
    snprintf(oct, sizeof(oct), "Oct %d", s_octave);
    ui_text_c(ui_small, 456, 296, oct, C_TEXT);
    ui_rrect(486, 274, 40, 44, 20, ui_pressed_color(ID_OCT_UP, C_RAISED));
    ui_text_c(ui_med, 506, 294, "+", C_TEXT);
    ui_hit(486, 274, 40, 44, ID_OCT_UP, UI_TAP);
    ui_rrect(532, 274, 52, 44, 22, ui_pressed_color(ID_ECHO, s_echo ? C_GREEN : C_RAISED));
    ui_text_c(ui_small, 558, 296, "Echo", s_echo ? C_TEXT : C_DIM);
    ui_hit(532, 274, 52, 44, ID_ECHO, UI_TAP);
    const char *keyboard_label = s_keyboard_mode == KEYBOARD_TWO_OCTAVE ? "2 Oct" :
                                 s_keyboard_mode == KEYBOARD_76_KEY ? "76 Keys" : "88 Keys";
    if (s_ui_focus == ID_FULL) ui_rrect(588, 272, 76, 48, 24, C_GREEN);
    ui_rrect(590, 274, 72, 44, 22,
             ui_pressed_color(ID_FULL, s_ui_focus == ID_FULL ? C_BLUE :
                              s_keyboard_mode != KEYBOARD_TWO_OCTAVE ? C_GREEN : C_RAISED));
    ui_text_c(ui_small, 626, 296, keyboard_label,
              s_keyboard_mode != KEYBOARD_TWO_OCTAVE ? C_TEXT : C_DIM);
    ui_hit(590, 274, 72, 44, ID_FULL, UI_TAP);
    if (s_ui_focus == ID_FILES) ui_rrect(666, 272, 60, 48, 24, C_GREEN);
    ui_rrect(668, 274, 56, 44, 22,
             ui_pressed_color(ID_FILES, s_ui_focus == ID_FILES ? C_BLUE : C_RAISED));
    ui_text_c(ui_small, 696, 296, "Files", C_TEXT);
    ui_hit(668, 274, 56, 44, ID_FILES, UI_TAP);
    if (s_ui_focus == ID_DEMO) ui_rrect(726, 272, 62, 48, 24, C_GREEN);
    ui_rrect(728, 274, 58, 44, 22,
             ui_pressed_color(ID_DEMO, s_playing ? C_ORANGE : s_ui_focus == ID_DEMO ? C_BLUE : C_RAISED));
    ui_text_c(ui_small, 757, 296, s_playing ? "Stop" : "Demo", C_TEXT);
    ui_hit(728, 274, 58, 44, ID_DEMO, UI_TAP);

    draw_keyboard();
    ui_end(s);
}

static void choose_midi_file(void);
static void toggle_demo(void);

static void act(int id, int x)
{
    (void)x;
    if (id >= ID_WAVE && id < ID_WAVE + WAVES) s_wave = id - ID_WAVE;
    else if (id == ID_OCT_DOWN && s_octave > 1) s_octave--;
    else if (id == ID_OCT_UP && s_octave < 6) s_octave++;
    else if (id == ID_ECHO) s_echo = !s_echo;
    else if (id == ID_FILES) { s_ui_focus = 0; choose_midi_file(); }
    else if (id == ID_DEMO) { s_ui_focus = 0; toggle_demo(); }
    else if (id == ID_FULL) s_keyboard_mode = (s_keyboard_mode + 1) % 3;
    else if (id == UI_ID_CLOSE) s_quit = true;
}

/* USB keyboard: the row A S D F G H J K is C D E F G A B C, W E T Y U the black keys */
static const struct { uint16_t usage; uint8_t key; } kbd_map[] = {
    { 0x04, 0 }, { 0x16, 2 }, { 0x07, 4 }, { 0x09, 5 }, { 0x0A, 7 }, { 0x0B, 9 }, { 0x0D, 11 }, { 0x0E, 12 },
    { 0x1A, 1 }, { 0x08, 3 }, { 0x17, 6 }, { 0x1C, 8 }, { 0x18, 10 },
};

/* ── USB-MIDI input ────────────────────────────────────────────────────── */

/* A Standard MIDI File is kept as timed MIDI events. Tempo events are preserved in
 * the same tick stream, so type 0/1 songs can play through the piano's MIDI OUT. */
#define MIDI_MAX_EVENTS 8192
typedef struct {
    uint32_t tick, order, tempo;
    uint8_t status, a, b, is_tempo;
} midi_event_t;

typedef struct {
    midi_event_t *events;
    uint32_t count, division;
    bool too_many;
} midi_song_t;

enum { MIDI_LOAD_NO_MEMORY = -2, MIDI_LOAD_TOO_MANY = -1, MIDI_LOAD_INVALID = 0, MIDI_LOAD_OK = 1 };

typedef struct {
    char path[256];
    bool demo;
} midi_play_arg_t;

static bool midi_push(midi_song_t *song, uint32_t tick, uint32_t *order,
                      uint8_t status, uint8_t a, uint8_t b, uint32_t tempo, bool is_tempo)
{
    if (song->count >= MIDI_MAX_EVENTS) {
        song->too_many = true;
        return false;
    }
    midi_event_t *e = &song->events[song->count++];
    *e = (midi_event_t){ .tick = tick, .order = (*order)++, .tempo = tempo,
                         .status = status, .a = a, .b = b, .is_tempo = is_tempo };
    return true;
}

static int midi_event_cmp(const void *ap, const void *bp)
{
    const midi_event_t *a = ap, *b = bp;
    if (a->tick < b->tick) return -1;
    if (a->tick > b->tick) return 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

static bool midi_read_vlq(const uint8_t **cursor, const uint8_t *end, uint32_t *value)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        if (*cursor >= end || v > 0x0FFFFFFFu >> 7) return false;
        uint8_t c = *(*cursor)++;
        v = (v << 7) | (uint32_t)(c & 0x7f);
        if (!(c & 0x80)) { *value = v; return true; }
    }
    return false;
}

static bool midi_skip(const uint8_t **cursor, const uint8_t *end, uint32_t n)
{
    if (*cursor > end || n > (uint32_t)(end - *cursor)) return false;
    *cursor += n;
    return true;
}

static int midi_load_file(const char *path, midi_song_t *song)
{
    FILE *f = fopen(path, "rb");
    if (!f) return MIDI_LOAD_INVALID;
    uint8_t hdr[14];
    int result = MIDI_LOAD_INVALID;
    if (fread(hdr, 1, 14, f) != sizeof(hdr) || memcmp(hdr, "MThd", 4) ||
        hdr[4] || hdr[5] || hdr[6] || hdr[7] < 6 || (hdr[8] << 8 | hdr[9]) > 1) goto done;
    uint32_t header_length = (uint32_t)hdr[4] << 24 | (uint32_t)hdr[5] << 16 |
                             (uint32_t)hdr[6] << 8 | hdr[7];
    if (header_length > 6 && fseek(f, (long)(8 + header_length), SEEK_SET) != 0) goto done;
    uint16_t tracks = (uint16_t)(hdr[10] << 8 | hdr[11]);
    uint16_t division = (uint16_t)(hdr[12] << 8 | hdr[13]);
    if (!tracks || tracks > 64 || !division || (division & 0x8000)) goto done;
    song->division = division;
    uint32_t order = 0;
    for (uint16_t tr = 0; tr < tracks;) {
        uint8_t chunk[8];
        if (fread(chunk, 1, 8, f) != sizeof(chunk)) goto done;
        uint32_t length = (uint32_t)chunk[4] << 24 | (uint32_t)chunk[5] << 16 |
                          (uint32_t)chunk[6] << 8 | chunk[7];
        if (length > 4u * 1024u * 1024u) goto done;
        if (memcmp(chunk, "MTrk", 4)) {
            if (fseek(f, (long)length, SEEK_CUR) != 0) goto done;
            continue;
        }
        tr++;
        uint8_t *track = length ? papp_alloc(length, PAPP_MEM_LARGE, 4) : NULL;
        if (length && !track) { result = MIDI_LOAD_NO_MEMORY; goto done; }
        if (length && fread(track, 1, length, f) != length) {
            papp_free(track);
            goto done;
        }
        const uint8_t *cursor = track;
        const uint8_t *end = track ? track + length : track;
        uint32_t tick = 0;
        uint8_t running = 0;
        while (cursor != end) {
            uint32_t delta;
            if (!midi_read_vlq(&cursor, end, &delta) || tick > UINT32_MAX - delta) goto track_done;
            tick += delta;
            if (cursor >= end) goto track_done;
            uint8_t c = *cursor++;
            uint8_t status;
            int first = -1;
            if (c & 0x80) status = (uint8_t)c;
            else {
                if (!running) goto track_done;
                status = running;
                first = c;
            }
            if (status == 0xFF) {
                running = 0;
                if (cursor >= end) goto track_done;
                int type = *cursor++;
                uint32_t n;
                if (!midi_read_vlq(&cursor, end, &n)) goto track_done;
                if (type == 0x51 && n == 3) {
                    if ((size_t)(end - cursor) < 3) goto track_done;
                    uint32_t tempo = (uint32_t)cursor[0] << 16 | (uint32_t)cursor[1] << 8 | cursor[2];
                    cursor += 3;
                    if (!tempo || !midi_push(song, tick, &order, 0, 0, 0, tempo, true)) goto track_done;
                } else {
                    if (!midi_skip(&cursor, end, n)) goto track_done;
                    if (type == 0x2F) { cursor = end; break; }
                }
                continue;
            }
            if (status == 0xF0 || status == 0xF7) {
                running = 0;
                uint32_t n;
                if (!midi_read_vlq(&cursor, end, &n) || !midi_skip(&cursor, end, n)) goto track_done;
                continue;
            }
            if (status < 0x80 || status >= 0xF0) goto track_done;
            running = status;
            uint8_t kind = status & 0xF0;
            int data_count = kind == 0xC0 || kind == 0xD0 ? 1 : 2;
            if (first < 0 && cursor >= end) goto track_done;
            int a = first >= 0 ? first : *cursor++;
            if (data_count == 2 && cursor >= end) goto track_done;
            int b = data_count == 2 ? *cursor++ : 0;
            if (a >= 0x80 || (data_count == 2 && b >= 0x80) ||
                !midi_push(song, tick, &order, status, (uint8_t)a, (uint8_t)b, 0, false)) goto track_done;
        }
        papp_free(track);
        continue;
track_done:
        papp_free(track);
        if (song->too_many) result = MIDI_LOAD_TOO_MANY;
        goto done;
    }
    qsort(song->events, song->count, sizeof(song->events[0]), midi_event_cmp);
    if (song->count) result = MIDI_LOAD_OK;
done:
    fclose(f);
    return result;
}

static bool midi_find_endpoints(const uint8_t *cfg, int total, uint8_t *iface, uint8_t *alt,
                                uint8_t *ep_in, uint8_t *ep_out)
{
    bool midi_streaming = false;
    uint8_t current_iface = 0, current_alt = 0, input = 0, output = 0;
    for (int off = 0; off + 2 <= total;) {
        const uint8_t len = cfg[off], type = cfg[off + 1];
        if (len < 2 || off + len > total) break;
        if (type == 4 && len >= 9) {
            if (midi_streaming && (input || output)) {
                *iface = current_iface;
                *alt = current_alt;
                *ep_in = input;
                *ep_out = output;
                return true;
            }
            current_iface = cfg[off + 2];
            current_alt = cfg[off + 3];
            midi_streaming = cfg[off + 5] == 1 && cfg[off + 6] == 3;
            input = 0;
            output = 0;
        } else if (type == 5 && len >= 7 && midi_streaming &&
                   (cfg[off + 3] & 3) >= 2 && (cfg[off + 2] & 0x80)) {
            input = cfg[off + 2];
        } else if (type == 5 && len >= 7 && midi_streaming &&
                   (cfg[off + 3] & 3) >= 2 && !(cfg[off + 2] & 0x80)) {
            output = cfg[off + 2];
        }
        off += len;
    }
    if (midi_streaming && (input || output)) {
        *iface = current_iface;
        *alt = current_alt;
        *ep_in = input;
        *ep_out = output;
        return true;
    }
    return false;
}

static int midi_send_event(const midi_event_t *e)
{
    uint8_t cin = (e->status >> 4) & 0x0f;
    uint8_t packet[4] = { cin, e->status, e->a, e->b };
    if (cin < 0x8 || cin > 0xE || !s_usbh || !s_midi_dev_lock) return PAPP_E_UNSUPPORTED;
    papp_mutex_lock(s_midi_dev_lock);
    int n = s_midi_dev && s_midi_out_ep ?
            s_usbh->transfer(s_midi_dev, s_midi_out_ep, packet, sizeof(packet), 100) : PAPP_E_RESET;
    papp_mutex_unlock(s_midi_dev_lock);
    return n == (int)sizeof(packet) ? PAPP_E_OK : n < 0 ? n : PAPP_E_IO;
}

/* Right stick X bends pitch; up on Y raises the modulation wheel (CC 1). Send
 * both controls on each MIDI channel the instrument has used, in 8-byte USB packets. */
static int midi_send_stick_controls(uint16_t bend, uint8_t mod)
{
    if (!s_usbh || !s_midi_dev_lock) return PAPP_E_UNSUPPORTED;
    uint16_t channels = s_midi_out_channels;
    if (!channels) channels = 1;
    int result = PAPP_E_OK;
    uint8_t packets[16 * 8];
    size_t length = 0;
    for (int ch = 0; ch < 16; ch++) {
        if (!(channels & (1u << ch))) continue;
        packets[length++] = 0x0e;
        packets[length++] = (uint8_t)(0xe0 | ch);
        packets[length++] = (uint8_t)(bend & 0x7f);
        packets[length++] = (uint8_t)(bend >> 7);
        packets[length++] = 0x0b;
        packets[length++] = (uint8_t)(0xb0 | ch);
        packets[length++] = 1;
        packets[length++] = mod;
    }
    papp_mutex_lock(s_midi_dev_lock);
    if (!s_midi_dev || !s_midi_out_ep) {
        result = PAPP_E_RESET;
    } else {
        int n = s_usbh->transfer(s_midi_dev, s_midi_out_ep, packets, length, 100);
        if (n != (int)length) result = n < 0 ? n : PAPP_E_IO;
    }
    papp_mutex_unlock(s_midi_dev_lock);
    return result;
}

static uint16_t stick_pitch_bend(int16_t x)
{
    const int32_t deadzone = 5000;
    int32_t raw = x;
    int32_t magnitude = raw < 0 ? -raw : raw;
    if (magnitude <= deadzone) return 8192;
    uint32_t amount = (uint32_t)(magnitude - deadzone) * 8191u / (32768u - deadzone);
    if (amount > 8191) amount = 8191;
    return (uint16_t)(raw < 0 ? 8192 - amount : 8192 + amount);
}

static uint8_t stick_modulation(int16_t y)
{
    const int32_t deadzone = 6000;
    int32_t up = -(int32_t)y;          /* HID/PAPP positive Y points down */
    if (up <= deadzone) return 0;
    uint32_t value = (uint32_t)(up - deadzone) * 127u / (32768u - deadzone);
    return (uint8_t)(value > 127 ? 127 : value);
}

static void midi_send_panic(void)
{
    if (!s_usbh || !s_midi_dev_lock || papp_exit_requested()) return;
    uint16_t channels = s_midi_out_channels;
    if (!channels) channels = 1;
    uint8_t packets[16 * 8];
    size_t length = 0;
    for (int ch = 0; ch < 16; ch++) {
        if (!(channels & (1u << ch))) continue;
        packets[length++] = 0x0b; packets[length++] = (uint8_t)(0xb0 | ch);
        packets[length++] = 64;   packets[length++] = 0;
        packets[length++] = 0x0b; packets[length++] = (uint8_t)(0xb0 | ch);
        packets[length++] = 120;  packets[length++] = 0;
    }
    papp_mutex_lock(s_midi_dev_lock);
    if (s_midi_dev && s_midi_out_ep)
        (void)s_usbh->transfer(s_midi_dev, s_midi_out_ep, packets, length, 100);
    papp_mutex_unlock(s_midi_dev_lock);
}

/* Closing a USB device cancels a MIDI IN request that is waiting forever. The scan
 * thread owns the handle unless this function takes it and closes it explicitly. */
static void midi_close_active_device(void)
{
    if (!s_usbh || !s_midi_dev_lock) return;
    papp_mutex_lock(s_midi_dev_lock);
    papp_usb_dev_t *dev = s_midi_dev;
    if (dev) {
        s_midi_dev = NULL;
        s_midi_out_ep = 0;
        s_midi_connected = false;
        s_midi_out_channels = 1;
    }
    papp_mutex_unlock(s_midi_dev_lock);
    if (dev) s_usbh->close(dev);
}

static bool midi_play_song(midi_song_t *song)
{
    if (!song->count || !song->division) return false;
    qsort(song->events, song->count, sizeof(song->events[0]), midi_event_cmp);
    uint32_t total_tempo = 500000, total_last_tick = 0;
    uint64_t total_us = 0;
    for (uint32_t i = 0; i < song->count; i++) {
        const midi_event_t *e = &song->events[i];
        total_us += (uint64_t)(e->tick - total_last_tick) * total_tempo / song->division;
        total_last_tick = e->tick;
        if (e->is_tempo) total_tempo = e->tempo;
    }
    uint32_t tempo = 500000, last_tick = 0;
    uint64_t due_us = 0;
    const int64_t start_us = papp_time_us();
    for (uint32_t i = 0; i < song->count && !s_play_stop && !papp_exit_requested(); i++) {
        const midi_event_t *e = &song->events[i];
        uint32_t delta = e->tick - last_tick;
        due_us += (uint64_t)delta * tempo / song->division;
        last_tick = e->tick;
        s_play_progress = total_us ? (uint16_t)(due_us * 1000u / total_us) : 1000;
        while (!s_play_stop && !papp_exit_requested()) {
            int64_t remaining = start_us + (int64_t)due_us - papp_time_us();
            if (remaining <= 0) break;
            uint64_t elapsed_us = (uint64_t)(papp_time_us() - start_us);
            if (total_us) {
                uint64_t progress = elapsed_us * 1000u / total_us;
                s_play_progress = (uint16_t)(progress > 999 ? 999 : progress);
            }
            uint32_t wait_ms = (uint32_t)((remaining + 999) / 1000);
            papp_delay_ms(wait_ms > 8 ? 8 : wait_ms);
        }
        if (s_play_stop || papp_exit_requested()) break;
        if (e->is_tempo) tempo = e->tempo;
        else {
            s_midi_out_channels |= (uint16_t)(1u << (e->status & 0x0f));
            if (midi_send_event(e) != PAPP_E_OK) return false;
            const uint8_t kind = e->status & 0xf0;
            const uint8_t note = e->a & 0x7f;
            if (kind == 0x90 && e->b != 0) {
                if (s_midi_playing_notes[note] != UINT8_MAX) s_midi_playing_notes[note]++;
            } else if (kind == 0x80 || (kind == 0x90 && e->b == 0)) {
                if (s_midi_playing_notes[note]) s_midi_playing_notes[note]--;
            }
        }
    }
    if (!s_play_stop && !papp_exit_requested()) s_play_progress = 1000;
    return !s_play_stop && !papp_exit_requested();
}

static int midi_player_thread(void *arg)
{
    midi_play_arg_t *request = arg;
    memset((void *)s_midi_playing_notes, 0, sizeof(s_midi_playing_notes));
    midi_song_t song = { .events = papp_alloc(MIDI_MAX_EVENTS * sizeof(midi_event_t), PAPP_MEM_LARGE, 4) };
    if (!song.events) {
        s_play_result = -2;
        goto done;
    }
    if (!request->demo) {
        int load_result = midi_load_file(request->path, &song);
        if (load_result != MIDI_LOAD_OK) {
            s_play_result = load_result == MIDI_LOAD_INVALID ? -1 : -2;
            papp_free(song.events);
            goto done;
        }
    } else {
        static const uint8_t melody[16] = { 60, 64, 67, 72, 71, 67, 64, 60,
                                            62, 65, 69, 74, 72, 69, 65, 62 };
        uint32_t order = 0;
        song.division = 480;
        for (int i = 0; i < 16; i++) {
            if (!midi_push(&song, (uint32_t)i * 240, &order, 0x90, melody[i], 96, 0, false) ||
                !midi_push(&song, (uint32_t)i * 240 + 190, &order, 0x80, melody[i], 0, 0, false)) {
                s_play_result = -2;
                papp_free(song.events);
                goto done;
            }
        }
    }
    if (!s_midi_connected || !s_midi_out_ep) {
        s_play_result = -3;
        papp_free(song.events);
        goto done;
    }
    papp_log("Synth MIDI OUT: playing %s (%lu events)", request->demo ? "built-in demo" : request->path,
             (unsigned long)song.count);
    bool completed = midi_play_song(&song);
    midi_send_panic();
    memset((void *)s_midi_playing_notes, 0, sizeof(s_midi_playing_notes));
    s_play_result = completed ? 1 : s_play_stop ? 0 : -4;
    papp_free(song.events);
done:
    papp_free(request);
    s_playing = false;
    return 0;
}

static void stop_playback(void)
{
    if (!s_play_thread) return;
    s_play_stop = true;
    papp_thread_join(s_play_thread, PAPP_WAIT_FOREVER, NULL);
    s_play_thread = NULL;
    s_playing = false;
    s_play_stop = false;
    s_play_progress = 0;
}

static void start_playback(const char *path, bool demo)
{
    stop_playback();
    if (!s_midi_connected || !s_midi_out_ep) {
        s_play_result = -3;
        return;
    }
    midi_play_arg_t *request = papp_alloc(sizeof(*request), PAPP_MEM_FAST, 0);
    if (!request) {
        s_play_result = -2;
        return;
    }
    memset(request, 0, sizeof(*request));
    request->demo = demo;
    if (path) snprintf(request->path, sizeof(request->path), "%s", path);
    if (demo) snprintf(s_play_title, sizeof(s_play_title), "Built-in demo");
    else {
        const char *name = strrchr(path, '/');
        snprintf(s_play_title, sizeof(s_play_title), "%.80s", name ? name + 1 : path);
    }
    s_play_stop = false;
    s_play_result = 0;
    s_playing = true;
    papp_thread_cfg_t cfg = { .name = "synth_midi_play", .stack_size = 4096,
                              .prio = PAPP_PRIO_NORMAL, .core = 0 };
    s_play_thread = papp_thread_create(midi_player_thread, request, &cfg);
    if (!s_play_thread) {
        s_playing = false;
        papp_free(request);
        s_play_result = -2;
    }
}

static void choose_midi_file(void)
{
    stop_playback();
    /* The first drive is mounted at /usb; subsequent drives use /usb1, /usb2, ... . */
    char roots[17][16] = { "/sd" };
    const char *locations[17] = { "SD card" };
    static char usb_names[16][20];
    int count = 1;
    for (int slot = 0; slot < 16 && count < 17; slot++) {
        char path[16];
        if (slot == 0) snprintf(path, sizeof(path), "/usb");
        else snprintf(path, sizeof(path), "/usb%d", slot);
        DIR *dir = opendir(path);
        if (!dir) continue;
        closedir(dir);
        snprintf(roots[count], sizeof(roots[count]), "%s", path);
        snprintf(usb_names[count - 1], sizeof(usb_names[0]), "USB device %d", slot + 1);
        locations[count] = usb_names[count - 1];
        count++;
    }

    const char *root = roots[0];
    if (count > 1) {
        int initial = 0;
        for (int i = 0; i < count; i++)
            if (!strcmp(roots[i], s_midi_root)) { initial = i; break; }
        int selected = papp_ui_menu("Choose MIDI storage", locations, count, initial);
        if (selected < 0 || selected >= count) return;
        root = roots[selected];
    }
    snprintf(s_midi_root, sizeof(s_midi_root), "%s", root);
    papp_pick_cfg_t cfg = { .title = "Play a MIDI file", .root = root,
                            .extensions = ".mid,.midi", .flags = PAPP_PICK_FILES_F };
    papp_pick_result_t result = { 0 };
    if (papp_ui_pick_file(&cfg, &result) == PAPP_PICK_CANCEL) return;
    start_playback(result.path, false);
}

static void toggle_demo(void)
{
    if (s_playing) stop_playback();
    else start_playback(NULL, true);
}

static void midi_update_active(uint8_t note)
{
    for (int ch = 0; ch < 16; ch++) {
        if (s_midi_held[ch][note] || s_midi_sustained[ch][note]) {
            s_midi_active[note] = 1;
            return;
        }
    }
    s_midi_active[note] = 0;
}

static void midi_clear_notes(void)
{
    memset((void *)s_midi_held, 0, sizeof(s_midi_held));
    memset((void *)s_midi_sustained, 0, sizeof(s_midi_sustained));
    memset((void *)s_midi_sustain, 0, sizeof(s_midi_sustain));
    memset((void *)s_midi_active, 0, sizeof(s_midi_active));
}

static void midi_packet(const uint8_t *packet)
{
    const uint8_t cin = packet[0] & 0x0f;
    const uint8_t status = packet[1];
    const uint8_t kind = status & 0xf0;
    const uint8_t ch = status & 0x0f;
    const uint8_t note = packet[2] & 0x7f;
    const uint8_t value = packet[3] & 0x7f;

    if ((cin == 0x8 || cin == 0x9) && (kind == 0x80 || kind == 0x90)) {
        s_midi_out_channels |= (uint16_t)(1u << ch);
        if (kind == 0x90 && value != 0) {
            s_midi_held[ch][note] = 1;
            s_midi_sustained[ch][note] = 0;
            s_midi_last_note = note;
            s_midi_last_velocity = value;
            s_midi_note_ons++;
        } else {
            const bool was_held = s_midi_held[ch][note] != 0;
            s_midi_held[ch][note] = 0;
            s_midi_sustained[ch][note] = was_held && s_midi_sustain[ch];
            s_midi_note_offs++;
        }
        midi_update_active(note);
        return;
    }

    if (cin != 0x0b || kind != 0xb0) return;
    switch (note) {
    case 64:                             /* sustain pedal */
        if (value >= 64) {
            s_midi_sustain[ch] = 1;
        } else {
            s_midi_sustain[ch] = 0;
            for (int n = 0; n < 128; n++) {
                s_midi_sustained[ch][n] = 0;
                midi_update_active((uint8_t)n);
            }
        }
        break;
    case 120:                           /* all sound off */
        for (int n = 0; n < 128; n++) {
            s_midi_held[ch][n] = 0;
            s_midi_sustained[ch][n] = 0;
            midi_update_active((uint8_t)n);
        }
        break;
    case 121:                           /* reset all controllers */
        s_midi_sustain[ch] = 0;
        for (int n = 0; n < 128; n++) {
            s_midi_sustained[ch][n] = 0;
            midi_update_active((uint8_t)n);
        }
        break;
    case 123:                           /* all notes off; honor sustain */
        for (int n = 0; n < 128; n++) {
            s_midi_sustained[ch][n] = s_midi_sustain[ch] ? s_midi_held[ch][n] : 0;
            s_midi_held[ch][n] = 0;
            midi_update_active((uint8_t)n);
        }
        break;
    default:
        break;
    }
}

static void midi_scan(void)
{
    static papp_usb_info_t devices[MIDI_USB_MAX_LIST];
    const int count = s_usbh->list(devices, MIDI_USB_MAX_LIST);
    if (count <= 0) return;
    const int limit = count < MIDI_USB_MAX_LIST ? count : MIDI_USB_MAX_LIST;
    for (int i = 0; i < limit && !s_midi_stop; i++) {
        int err = 0;
        papp_usb_dev_t *dev = s_usbh->open(devices[i].addr, &err);
        if (!dev) continue;
        const int total = s_usbh->config_descriptor(dev, NULL, 0);
        uint8_t iface = 0, alt = 0, ep_in = 0, ep_out = 0;
        uint8_t *config = total > 0 && total <= UINT16_MAX
                        ? papp_alloc((size_t)total, PAPP_MEM_LARGE, 4) : NULL;
        bool found = false;
        if (config) {
            int copied = s_usbh->config_descriptor(dev, config, (size_t)total);
            found = copied == total && midi_find_endpoints(config, copied, &iface, &alt, &ep_in, &ep_out);
            papp_free(config);
        }
        if (s_midi_stop) { s_usbh->close(dev); return; }
        if (found) {
            const int claim = s_usbh->claim(dev, iface, alt);
            if (claim != PAPP_E_OK) {
                papp_log("Synth USB-MIDI: MIDI interface claim failed (%d)", claim);
                s_usbh->close(dev);
                continue;
            }
            papp_mutex_lock(s_midi_dev_lock);
            if (s_midi_stop) {
                papp_mutex_unlock(s_midi_dev_lock);
                s_usbh->close(dev);
                return;
            }
            s_midi_dev = dev;
            s_midi_out_ep = ep_out;
            s_midi_out_channels = 1;
            papp_mutex_unlock(s_midi_dev_lock);
            s_midi_connected = true;
            papp_log("Synth USB-MIDI: connected %04x:%04x iface %u IN %02x OUT %02x",
                     devices[i].vid, devices[i].pid, iface, ep_in, ep_out);
            uint8_t packets[64];
            while (!s_midi_stop && !papp_exit_requested() && !s_usbh->gone(dev)) {
                if (!ep_in) { papp_delay_ms(100); continue; }
                /* Keep the bulk-IN request pending while the keyboard is idle. Repeatedly timing
                 * out and canceling this endpoint hit an ESP32-P4 DWC-HCD assert in the ISR. */
                const int n = s_usbh->transfer(dev, ep_in, packets, sizeof(packets), 0);
                if (n > 0) {
                    for (int p = 0; p + 3 < n; p += 4) midi_packet(packets + p);
                } else {
                    if (n != PAPP_E_EXIT && n != PAPP_E_RESET && !s_midi_stop)
                        papp_log("Synth USB-MIDI: input transfer ended (%d)", n);
                    break;
                }
            }
            midi_clear_notes();
            papp_mutex_lock(s_midi_dev_lock);
            const bool close_dev = s_midi_dev == dev;
            if (close_dev) {
                s_midi_dev = NULL;
                s_midi_out_ep = 0;
                s_midi_connected = false;
                s_midi_out_channels = 1;
            }
            papp_mutex_unlock(s_midi_dev_lock);
            if (close_dev) s_usbh->close(dev);
            papp_log("Synth USB-MIDI: disconnected");
            return;
        }
        s_usbh->close(dev);
    }
}

static int midi_thread(void *arg)
{
    (void)arg;
    s_usbh = papp_usbh();
    if (!s_usbh) {
        papp_log("Synth USB-MIDI: USB host unavailable on this launcher");
        return 0;
    }
    s_midi_dev_lock = papp_mutex_create(false);
    if (!s_midi_dev_lock) {
        papp_log("Synth USB-MIDI: cannot create device lock; output disabled");
        return 0;
    }
    uint32_t last_report = 0;
    while (!s_midi_stop && !papp_exit_requested()) {
        midi_scan();
        if (!s_midi_connected) {
            const uint32_t now = (uint32_t)(papp_time_us() / 1000);
            if ((uint32_t)(now - last_report) >= 5000) {
                papp_log("Synth USB-MIDI: waiting for a class-compliant MIDI input");
                last_report = now;
            }
            papp_delay_ms(1000);
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    papp_surface_t *s = ui_open();
    if (!s) return 1;
    for (int i = 0; i < 1024; i++) s_sine[i] = sinf(i * 2 * (float)M_PI / 1024) * 0.8f;
    for (int i = 0; i < FFT_N; i++) s_hann[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / (FFT_N - 1));
    for (int v = 0; v < VOICES; v++) s_voice[v].key = -1;
    s_echo_buf = papp_alloc(ECHO_N * 2, PAPP_MEM_LARGE, 4);
    papp_audio_cfg_t cfg = { .rate = RATE, .channels = 1, .format = PAPP_AUDIO_S16, .latency_ms = 40 };
    papp_audio_stream_t *a = papp_audio_open(&cfg);
    if (!a || !s_echo_buf) {
        papp_log("no audio\n");
        papp_free(s_echo_buf);
        papp_disp_surface_destroy(s);
        return 1;
    }
    memset(s_echo_buf, 0, ECHO_N * 2);
    papp_thread_cfg_t tc = { .name = "synth", .stack_size = 4096, .prio = PAPP_PRIO_HIGH, .core = 1 };
    papp_thread_t *t = papp_thread_create(audio_thread, a, &tc);
    if (!t) return 1;
    papp_thread_cfg_t midi_tc = { .name = "synth_midi", .stack_size = 8192, .prio = PAPP_PRIO_NORMAL, .core = 0 };
    papp_thread_t *midi = papp_thread_create(midi_thread, NULL, &midi_tc);
    if (!midi) papp_log("Synth USB-MIDI: could not start MIDI input worker");

    uint32_t prev = 0xFFFFFFFFu;
    uint32_t midi_report_at = (uint32_t)(papp_time_us() / 1000);
    uint32_t midi_report_on = 0, midi_report_off = 0;
    uint32_t stick_sent_at = 0;
    uint32_t stick_log_at = 0;
    uint16_t stick_bend_sent = 8192;
    uint8_t stick_mod_sent = 0;
    int play_result_seen = 0;
    bool a_for_ui = false;                          /* this A press selected a button: no C until released */
    while (!papp_exit_requested() && !s_quit) {
        papp_gamepad_t gp = { 0 };
        papp_input_gamepad(0, &gp);
        uint32_t press = gp.buttons & ~prev;
        prev = gp.buttons;
        if (press & PAPP_BTN_X) break;
        if (press & PAPP_BTN_L1) s_wave = (s_wave + WAVES - 1) % WAVES;
        if (press & PAPP_BTN_R1) s_wave = (s_wave + 1) % WAVES;
        if (press & PAPP_BTN_UP) act(ID_OCT_UP, 0);
        if (press & PAPP_BTN_DOWN) act(ID_OCT_DOWN, 0);
        if (press & PAPP_BTN_START) s_keyboard_mode = (s_keyboard_mode + 1) % 3;
        if (press & PAPP_BTN_LEFT) {
            if (s_ui_focus == ID_FILES) s_ui_focus = ID_FULL;
            else if (s_ui_focus == ID_FULL) s_ui_focus = ID_DEMO;
            else s_ui_focus = ID_FILES;
        }
        if (press & PAPP_BTN_RIGHT) {
            if (s_ui_focus == ID_FILES) s_ui_focus = ID_DEMO;
            else if (s_ui_focus == ID_DEMO) s_ui_focus = ID_FULL;
            else s_ui_focus = ID_FILES;
        }
        const bool a_selects = (press & PAPP_BTN_A) && s_ui_focus;
        if (a_selects) a_for_ui = true;
        else if (!(gp.buttons & PAPP_BTN_A)) a_for_ui = false;
        if (a_selects) {
            const int selected = s_ui_focus;
            if (selected != ID_FULL) s_ui_focus = 0;
            act(selected, 0);
        }

        bool want[24] = { 0 };                          /* local keys currently held */
        papp_touch_point_t pts[5];
        int n = papp_disp_touch(s, pts, 5);
        for (int i = 0; i < n; i++) {
            int k = key_at(pts[i].x, pts[i].y);
            if (k >= 0) want[k] = true;
        }
        bool note_pressed = n > 0 || (press & (PAPP_BTN_B | PAPP_BTN_Y));
        if ((gp.buttons & PAPP_BTN_A) && !a_for_ui) want[0] = true;  /* C, unless A just selected a button */
        if (gp.buttons & PAPP_BTN_B) want[4] = true;
        if (gp.buttons & PAPP_BTN_Y) want[7] = true;
        for (size_t i = 0; i < sizeof(kbd_map) / sizeof(kbd_map[0]); i++)
            if (papp_input_key_down(kbd_map[i].usage)) { want[kbd_map[i].key] = true; note_pressed = true; }
        if (note_pressed && !a_selects) s_ui_focus = 0; /* playing leaves the buttons: A plays C again */

        const int first_midi_note = 12 * (s_octave + 1);
        bool note_want[128] = { 0 };
        for (int note = 0; note < 128; note++) note_want[note] = s_midi_active[note] != 0;
        for (int k = 0; k < 24; k++) {
            const int note = first_midi_note + k;
            if (note < 128 && want[k]) note_want[note] = true;
            s_down[k] = want[k] || (note < 128 &&
                                    (s_midi_active[note] || s_midi_playing_notes[note]));
        }
        for (int note = 0; note < 128; note++) {
            s_visual_down[note] = note_want[note] || s_midi_playing_notes[note];
            if (note_want[note] && !s_note_down[note]) key_down(note);
            if (!note_want[note] && s_note_down[note]) key_up(note);
            s_note_down[note] = note_want[note];
        }

        if (!s_playing && s_play_result < 0 && s_play_result != play_result_seen) {
            const int result = s_play_result;
            play_result_seen = result;
            if (result == -1) papp_ui_message("MIDI file", "Could not read a valid MIDI file from the selected storage.");
            else if (result == -2) papp_ui_message("MIDI file", "The file has too many events or memory is low.");
            else if (result == -3) papp_ui_message("MIDI output unavailable", "Connect a USB MIDI device with an OUT endpoint.");
            else papp_ui_message("MIDI playback", "The piano stopped accepting MIDI output.");
        }
        if (s_play_result == 0) play_result_seen = 0;

        const uint32_t now_ms = (uint32_t)(papp_time_us() / 1000);
        const uint16_t bend = stick_pitch_bend(gp.rx);
        const uint8_t mod = stick_modulation(gp.ry);
        /* Apply the right stick to the built-in synth as well as forwarding
         * MIDI pitch-bend and modulation to the connected instrument. */
        const float bend_semitones = ((int)bend - 8192) * (2.0f / 8192.0f);
        s_pitch_ratio = powf(2.0f, bend_semitones / 12.0f);
        s_local_modulation = mod;
        const bool reset_bend = bend == 8192 && stick_bend_sent != 8192;
        const bool reset_mod = mod == 0 && stick_mod_sent != 0;
        if (s_midi_connected && s_midi_out_ep &&
            ((abs((int)bend - stick_bend_sent) >= 32) ||
             (abs((int)mod - stick_mod_sent) >= 2) || reset_bend || reset_mod) &&
            (uint32_t)(now_ms - stick_sent_at) >= 50) {
            if (midi_send_stick_controls(bend, mod) == PAPP_E_OK) {
                stick_bend_sent = bend;
                stick_mod_sent = mod;
                stick_sent_at = now_ms;
            } else if ((uint32_t)(now_ms - stick_log_at) >= 1000) {
                papp_log("Synth USB-MIDI: right-stick control transfer failed");
                stick_log_at = now_ms;
            }
        }
        if ((abs((int)bend - 8192) > 100 || mod != 0) &&
            (uint32_t)(now_ms - stick_log_at) >= 1000) {
            papp_log("Synth right stick: rx=%d ry=%d bend=%u mod=%u",
                     gp.rx, gp.ry, (unsigned)bend, (unsigned)mod);
            stick_log_at = now_ms;
        }
        if (s_midi_connected && (uint32_t)(now_ms - midi_report_at) >= 5000) {
            const uint32_t on_count = s_midi_note_ons;
            const uint32_t off_count = s_midi_note_offs;
            int active = 0;
            for (int note = 0; note < 128; note++) active += s_midi_active[note] != 0;
            if (on_count != midi_report_on || off_count != midi_report_off)
                papp_log("Synth USB-MIDI: notes on=%lu off=%lu active=%d last=%d velocity=%u",
                         (unsigned long)on_count, (unsigned long)off_count, active,
                         (int)s_midi_last_note, (unsigned)s_midi_last_velocity);
            midi_report_on = on_count;
            midi_report_off = off_count;
            midi_report_at = now_ms;
        }

        ui_touch(s, act);
        spectrum();
        draw(s);
    }
    if (s_midi_connected && s_midi_out_ep && (stick_bend_sent != 8192 || stick_mod_sent != 0))
        (void)midi_send_stick_controls(8192, 0);
    stop_playback();
    s_midi_stop = true;
    midi_close_active_device();
    if (midi) papp_thread_join(midi, PAPP_WAIT_FOREVER, NULL);
    if (s_midi_dev_lock) papp_mutex_destroy(s_midi_dev_lock);
    s_stop = true;
    papp_thread_join(t, PAPP_WAIT_FOREVER, NULL);
    papp_audio_close(a);
    papp_free(s_echo_buf);
    papp_disp_surface_destroy(s);
    return 0;
}
