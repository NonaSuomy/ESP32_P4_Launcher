/*
 * Music for ChocolateDescent on the ESP32-P4 Launcher (MIT License).
 *
 * Descent's DOS Sound Blaster music: the FM versions of the songs (.hmq, HMI MIDI) with the
 * instrument banks the game names for each song in descent.sng (AdLib .bnk files in the HOG:
 * melodic + drum). ChocolateDescent's HMP parser and sequencer (platform/s_midi.cpp,
 * s_sequencer.cpp) run the song; this file is the synth and Descent's S_* music calls.
 *
 * The synth is an OPL-style 2-operator FM engine (18 voices) driven by the bank's operator
 * settings: the chip's log-sine / exponent output and 8 waveforms, frequency multipliers,
 * feedback, FM or additive connection, envelope rates with key scaling, sustain level and type,
 * key scale level, tremolo and vibrato. It runs at the mixer's rate and steps envelopes and LFOs
 * every ENV_BLOCK samples (a chip-exact OPL3 emulator took about 60% of a core for these songs).
 * The sound mixer thread (p4_sound.cpp) calls p4_music_mix for every block.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <string>
#include "papp/papp.h"
#include "p4_glue.h"

#include "platform/s_midi.h"
#include "platform/s_sequencer.h"
#include "cfile/cfile.h"

/* ── Instrument banks ────────────────────────────────────────────────────── */

typedef struct {
    uint8_t ksl, mult, ar, sl, egtyp, dr, rr, tl, am, vib, ksr, wave;
} op_param_t;

typedef struct {
    op_param_t op[2];             /* [0] modulator, [1] carrier */
    uint8_t fb, con;              /* feedback 0..7, connection (1 = additive) */
    uint8_t note;                 /* drums: the pitch to play (0 = the key) */
} fm_inst_t;

static fm_inst_t s_melodic[128], s_drums[128];
static char s_bank_names[2][16];

/* AdLib .bnk: header, 12-byte name records (data index, flag, name), 30-byte instrument records
 * (percussive, voice, 13 modulator + 13 carrier parameters, 2 wave selects). Entry n of the name
 * list = General MIDI program n; in a drum bank = drum key n, whose flag byte is the pitch. */
static bool load_bnk(const char *name, fm_inst_t *out, bool drums)
{
    CFILE *f = cfopen(name, "rb");
    if (!f) return false;
    int len = cfilelength(f);
    std::vector<uint8_t> d(len > 0 ? len : 0);
    bool ok = len >= 28 && cfread(d.data(), 1, len, f) == len;
    cfclose(f);
    if (!ok || memcmp(&d[2], "ADLIB-", 6) != 0) return false;
    unsigned used = d[8] | d[9] << 8;
    unsigned names = d[12] | d[13] << 8 | d[14] << 16 | (unsigned)d[15] << 24;
    unsigned data = d[16] | d[17] << 8 | d[18] << 16 | (unsigned)d[19] << 24;
    memset(out, 0, sizeof(fm_inst_t) * 128);
    for (unsigned n = 0; n < used && n < 128; n++) {
        unsigned nr = names + n * 12;
        if (nr + 12 > (unsigned)len) break;
        unsigned idx = d[nr] | d[nr + 1] << 8;
        unsigned r = data + idx * 30;
        if (r + 30 > (unsigned)len) continue;
        fm_inst_t *in = &out[n];
        for (int i = 0; i < 2; i++) {
            const uint8_t *o = &d[r + 2 + i * 13];   /* ksl mul fb att sus eg dec rel tl am vib ksr con */
            op_param_t *p = &in->op[i];
            p->ksl = o[0] & 3;
            p->mult = o[1] & 15;
            p->ar = o[3] & 15;
            p->sl = o[4] & 15;
            p->egtyp = o[5] & 1;
            p->dr = o[6] & 15;
            p->rr = o[7] & 15;
            p->tl = o[8] & 63;
            p->am = o[9] & 1;
            p->vib = o[10] & 1;
            p->ksr = o[11] & 1;
            p->wave = d[r + 28 + i] & 7;
        }
        in->fb = d[r + 2 + 2] & 7;
        in->con = d[r + 2 + 12] & 1;
        in->note = drums ? d[nr + 2] : 0;
    }
    return true;
}

int p4_music_load_banks(const char *melodic_file, const char *drum_file)
{
    if (!melodic_file || !drum_file) return 0;
    if (strcmp(s_bank_names[0], melodic_file) == 0 && strcmp(s_bank_names[1], drum_file) == 0) return 1;
    if (!load_bnk(melodic_file, s_melodic, false) || !load_bnk(drum_file, s_drums, true)) {
        printf("Descent: can't read the FM banks %s / %s\n", melodic_file, drum_file);
        s_bank_names[0][0] = 0;
        return 0;
    }
    snprintf(s_bank_names[0], sizeof(s_bank_names[0]), "%s", melodic_file);
    snprintf(s_bank_names[1], sizeof(s_bank_names[1]), "%s", drum_file);
    return 1;
}

/* ── FM engine ───────────────────────────────────────────────────────────── */

#define NUM_VOICES   18
#define DRUM_CHANNEL 9
#define ENV_BLOCK    16           /* samples per envelope / LFO step */
#define ENV_MAX      511          /* attenuation in 0.1875 dB steps (96 dB) */
#define OPL_CLOCK    49716.0f     /* the chip's sample rate: F-numbers and key scaling */
#define PI_D         3.14159265358979323846

enum { ST_OFF, ST_ATT, ST_DEC, ST_SUS, ST_REL };

static uint16_t s_logsin[256];   /* -log2(sin) of a quarter wave, 1/256 units */
static uint16_t s_exp[256];      /* 1024 * 2^((255 - x) / 256) - 1024 */
static uint8_t s_vel_att[128];   /* MIDI level -> attenuation (0.1875 dB steps) */
static uint8_t s_pan[128][2];    /* MIDI pan -> left/right gain, 128 = 1.0 */
static const uint8_t s_mult2[16] = { 1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30 };
static const uint8_t s_kslrom[16] = { 0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64 };
static const uint8_t s_kslshift[4] = { 8, 1, 2, 0 };

typedef struct {
    uint32_t phase, inc, inc_vib;  /* 32-bit phase, the top 10 bits index the wave */
    int32_t env;                   /* 16.16 attenuation */
    int32_t att_k;                 /* attack: fraction of env removed per step (16.16), -1 = instant */
    int32_t dec_step, rel_step;    /* 16.16 per step */
    int32_t sl;                    /* 16.16 */
    int base;                      /* tl + ksl (+ MIDI level on the heard operators) */
    int total;                     /* attenuation for this block, log units */
    int out0, out1;                /* last two outputs (feedback) */
    uint8_t stage, wave, am, vib, egtyp;
} fm_op_t;

typedef struct {
    fm_op_t op[2];
    bool on, sustained;
    int chan, key, midi_key, vel, gain_l, gain_r;
    uint8_t fb, con;
    const fm_inst_t *inst;
    uint32_t age;
    float freq;
} fm_voice_t;

static void init_tables(void)
{
    for (int i = 0; i < 256; i++) {
        double s = sin((i + 0.5) * PI_D / 512.0);
        int v = (int)(-log(s) / log(2.0) * 256.0 + 0.5);
        s_logsin[i] = (uint16_t)(v > 0xFFF ? 0xFFF : v);
        s_exp[i] = (uint16_t)(1024.0 * pow(2.0, (255 - i) / 256.0) + 0.5 - 1024.0);
    }
    for (int i = 0; i < 128; i++) {
        /* General MIDI level curve: 40 log10(level / 127) dB */
        double db = i ? 40.0 * log10(i / 127.0) : -96.0;
        int steps = (int)(-db / 0.1875 + 0.5);
        s_vel_att[i] = (uint8_t)(steps > 255 ? 255 : steps);
        double a = i / 127.0 * PI_D / 2;
        s_pan[i][0] = (uint8_t)(cos(a) * 128.0 + 0.5);    /* constant power: centre 0.71 each */
        s_pan[i][1] = (uint8_t)(sin(a) * 128.0 + 0.5);
    }
}

/* One operator sample, as the chip computes it: 10-bit phase -> log-sine + attenuation -> exp */
static inline int op_wave(int wave, unsigned p, int att)
{
    int ls;
    bool neg = false;
    unsigned q;
    p &= 1023;
    switch (wave) {
    case 0:                                       /* sine */
        q = p & 255;
        if (p & 256) q ^= 255;
        ls = s_logsin[q];
        neg = p & 512;
        break;
    case 1:                                       /* half sine */
        if (p & 512) return 0;
        q = p & 255;
        if (p & 256) q ^= 255;
        ls = s_logsin[q];
        break;
    case 2:                                       /* absolute sine */
        q = p & 255;
        if (p & 256) q ^= 255;
        ls = s_logsin[q];
        break;
    case 3:                                       /* quarter sine pulses */
        if (p & 256) return 0;
        ls = s_logsin[p & 255];
        break;
    case 4:                                       /* double-speed sine, every other half */
        if (p & 512) return 0;
        q = p & 255;
        if (p & 128) q ^= 255;
        q = (q + q) & 255;
        ls = s_logsin[q];
        neg = p & 256;
        break;
    case 5:                                       /* double-speed absolute sine */
        if (p & 512) return 0;
        q = (p + p) & 255;
        if (p & 128) q ^= 255;
        ls = s_logsin[q];
        break;
    case 6:                                       /* square */
        ls = 0;
        neg = p & 512;
        break;
    default:                                      /* derived square */
        ls = (p & 511) << 3;
        if (p & 512) {
            ls ^= 511 << 3;
            neg = true;
        }
        break;
    }
    int total = ls + att;
    if (total >= 0x1FFF) return 0;
    int v = ((s_exp[total & 255] + 1024) >> (total >> 8)) << 1;
    return neg ? ~v : v;
}

/* Times from the OPL2 data sheet: attack at rate 1 = 2826 ms, decay / release 0..96 dB at rate 1 =
 * 39281 ms; both halve every 4 steps of the effective rate (4 * rate + key scale offset) */
static void op_rates(fm_op_t *o, const op_param_t *p, int keycode, float steps_per_ms)
{
    int rof = p->ksr ? keycode : keycode >> 2;
    if (p->ar == 0) {
        o->att_k = 0;
    } else {
        int e = p->ar * 4 + rof;
        if (e >= 60) {
            o->att_k = -1;
        } else {
            float n = 2826.24f * powf(2.0f, -(e - 4) / 4.0f) * steps_per_ms;
            float k = n > 1.0f ? logf(512.0f) / n : 1.0f;
            o->att_k = (int32_t)(k * 65536.0f);
            if (o->att_k < 1) o->att_k = 1;
        }
    }
    for (int w = 0; w < 2; w++) {
        int r = w ? p->rr : p->dr;
        int32_t step = 0;
        if (r) {
            int e = r * 4 + rof;
            if (e > 63) e = 63;
            float n = 39280.64f * powf(2.0f, -(e - 4) / 4.0f) * steps_per_ms;
            step = (int32_t)(ENV_MAX * 65536.0f / (n > 1.0f ? n : 1.0f));
            if (step < 1) step = 1;
        }
        if (w) o->rel_step = step;
        else o->dec_step = step;
    }
    o->sl = (p->sl == 15 ? ENV_MAX : p->sl * 16) << 16;
}

/* one envelope step */
static inline void op_env(fm_op_t *o)
{
    switch (o->stage) {
    case ST_ATT:
        if (o->att_k < 0) o->env = 0;
        else if (o->att_k) o->env -= (int32_t)(((int64_t)o->env * o->att_k) >> 16) + (1 << 12);
        if (o->env <= 0) {
            o->env = 0;
            o->stage = ST_DEC;
        }
        break;
    case ST_DEC:
        o->env += o->dec_step;
        if (o->env >= o->sl) {
            o->env = o->sl;
            o->stage = ST_SUS;
        }
        break;
    case ST_SUS:
        if (o->egtyp) break;                       /* sustained tone: holds until key off */
        /* fallthrough: a percussive tone keeps falling at the release rate */
    case ST_REL:
        o->env += o->rel_step;
        if (o->env >= ENV_MAX << 16) {
            o->env = ENV_MAX << 16;
            o->stage = ST_OFF;
        }
        break;
    default:
        break;
    }
}

/* F-number and block of a frequency, as a driver would program the chip */
static void freq_to_fnum(float freq, int *fnum, int *block)
{
    float fn = freq * (float)(1 << 20) / OPL_CLOCK;
    int b = 0;
    while (fn >= 1023.5f && b < 7) {
        fn *= 0.5f;
        b++;
    }
    *fnum = fn > 1023.0f ? 1023 : (int)(fn + 0.5f);
    *block = b;
}

typedef struct {
    int program, volume, expression, pan, bend, sustain;
} midi_chan_t;

class P4FmSynth : public MidiSynth
{
    fm_voice_t voice[NUM_VOICES];
    midi_chan_t chan[16];
    uint32_t clock = 0;
    int master = 127;
    uint32_t am_ph = 0, vib_ph = 0;

    void update_volume(fm_voice_t *v)
    {
        const midi_chan_t *c = &chan[v->chan];
        int level = v->vel * c->volume / 127 * c->expression / 127 * master / 127;
        int att = s_vel_att[level];
        int fnum, block;
        freq_to_fnum(v->freq, &fnum, &block);
        int ksl = (s_kslrom[fnum >> 6] << 2) - ((8 - block) << 5);
        if (ksl < 0) ksl = 0;
        for (int i = 0; i < 2; i++) {
            const op_param_t *p = &v->inst->op[i];
            int base = p->tl * 4 + (ksl >> s_kslshift[p->ksl]);
            if (i == 1 || v->con) base += att;     /* the operators that are heard */
            v->op[i].base = base > ENV_MAX ? ENV_MAX : base;
        }
        v->gain_l = s_pan[c->pan & 127][0];
        v->gain_r = s_pan[c->pan & 127][1];
    }

    void update_freq(fm_voice_t *v)
    {
        const midi_chan_t *c = &chan[v->chan];
        float semis = (float)v->key + (float)c->bend * 2.0f / 8192.0f;   /* +-2 semitones */
        v->freq = 440.0f * powf(2.0f, (semis - 69.0f) / 12.0f);
        for (int i = 0; i < 2; i++) {
            double inc = (double)v->freq * s_mult2[v->inst->op[i].mult] * 0.5 / rate * 4294967296.0;
            v->op[i].inc = v->op[i].inc_vib = (uint32_t)(inc > 4294967295.0 ? 4294967295.0 : inc);
        }
    }

    void key_off(fm_voice_t *v)
    {
        if (!v->on) return;
        v->on = v->sustained = false;
        v->age = ++clock;
        for (int i = 0; i < 2; i++)
            if (v->op[i].stage != ST_OFF) v->op[i].stage = ST_REL;
    }

    static bool audible(const fm_voice_t *v)
    {
        return v->inst && (v->op[1].stage != ST_OFF || (v->con && v->op[0].stage != ST_OFF));
    }

    fm_voice_t *alloc_voice()
    {
        fm_voice_t *best = NULL;
        uint32_t best_age = 0xFFFFFFFF;
        for (int i = 0; i < NUM_VOICES; i++)       /* a silent voice */
            if (!voice[i].on && !audible(&voice[i])) return &voice[i];
        for (int i = 0; i < NUM_VOICES; i++)       /* the one released longest ago */
            if (!voice[i].on && voice[i].age < best_age) {
                best = &voice[i];
                best_age = voice[i].age;
            }
        if (best) return best;
        for (int i = 0; i < NUM_VOICES; i++)       /* all playing: the oldest note */
            if (voice[i].age < best_age) {
                best = &voice[i];
                best_age = voice[i].age;
            }
        return best;
    }

    void note_on(int c, int key, int vel)
    {
        const fm_inst_t *in;
        int pitch = key;
        if (c == DRUM_CHANNEL) {
            in = &s_drums[key & 127];
            if (in->note) pitch = in->note;
        } else {
            in = &s_melodic[chan[c].program & 127];
        }
        fm_voice_t *v = alloc_voice();
        bool was_silent = !audible(v);
        v->on = true;
        v->sustained = false;
        v->chan = c;
        v->key = pitch;
        v->midi_key = key;
        v->vel = vel;
        v->age = ++clock;
        v->inst = in;
        v->fb = in->fb;
        v->con = in->con;
        update_freq(v);
        update_volume(v);
        int fnum, block;
        freq_to_fnum(v->freq, &fnum, &block);
        int keycode = block << 1 | (fnum >> 9 & 1);
        float steps_per_ms = rate / 1000.0f / ENV_BLOCK;
        for (int i = 0; i < 2; i++) {
            fm_op_t *o = &v->op[i];
            const op_param_t *p = &in->op[i];
            if (was_silent || o->stage == ST_OFF) o->env = ENV_MAX << 16;  /* else attack from where it is */
            op_rates(o, p, keycode, steps_per_ms);
            o->phase = 0;
            o->out0 = o->out1 = 0;
            o->wave = p->wave;
            o->am = p->am;
            o->vib = p->vib;
            o->egtyp = p->egtyp;
            o->stage = ST_ATT;
            int t = (o->env >> 16) + o->base;
            o->total = (t > ENV_MAX ? ENV_MAX : t) << 3;
        }
    }

    void note_off(int c, int key)
    {
        for (int i = 0; i < NUM_VOICES; i++) {
            fm_voice_t *v = &voice[i];
            if (!v->on || v->chan != c || v->midi_key != key) continue;
            if (chan[c].sustain) v->sustained = true;
            else key_off(v);
        }
    }

    void controller(int c, int cc, int val)
    {
        midi_chan_t *ch = &chan[c];
        switch (cc) {
        case 7:  ch->volume = val; break;
        case 11: ch->expression = val; break;
        case 10: ch->pan = val; break;
        case 64:
            ch->sustain = val >= 64;
            if (!ch->sustain)
                for (int i = 0; i < NUM_VOICES; i++)
                    if (voice[i].on && voice[i].chan == c && voice[i].sustained) key_off(&voice[i]);
            return;
        case 120: case 123:
            for (int i = 0; i < NUM_VOICES; i++)
                if (voice[i].on && voice[i].chan == c) key_off(&voice[i]);
            return;
        case 121:
            ch->expression = 127;
            ch->bend = 0;
            ch->sustain = 0;
            break;
        default:
            return;
        }
        for (int i = 0; i < NUM_VOICES; i++)
            if (voice[i].chan == c && audible(&voice[i])) update_volume(&voice[i]);
    }

public:
    int rate = 22050;
    int env_count = 0;

    P4FmSynth()
    {
        memset(voice, 0, sizeof(voice));
        SetDefaults();
    }

    int ClassifySynth() override { return MIDISYNTH_SOFT; }
    void SetSampleRate(uint32_t r) override { rate = (int)r; }
    void CreateSynth() override {}
    void RenderMIDI(int, unsigned short *) override {}   /* p4_music_mix renders */
    void Shutdown() override { StopSound(); }

    void DoMidiEvent(midievent_t *ev) override
    {
        int c = ev->GetChannel();
        switch (ev->GetType()) {
        case EVENT_NOTEON:
            if (ev->param2) note_on(c, ev->param1 & 127, ev->param2 & 127);
            else note_off(c, ev->param1 & 127);
            break;
        case EVENT_NOTEOFF:
            note_off(c, ev->param1 & 127);
            break;
        case EVENT_CONTROLLER:
            controller(c, ev->param1, ev->param2 & 127);
            break;
        case EVENT_PATCH:
            chan[c].program = ev->param1 & 127;
            break;
        case EVENT_PITCH:
            chan[c].bend = ((ev->param1 & 127) | (ev->param2 & 127) << 7) - 8192;
            for (int i = 0; i < NUM_VOICES; i++)
                if (voice[i].chan == c && audible(&voice[i])) update_freq(&voice[i]);
            break;
        default:
            break;
        }
    }

    void StopSound() override
    {
        for (int i = 0; i < NUM_VOICES; i++) key_off(&voice[i]);
    }

    void SetDefaults() override
    {
        for (int c = 0; c < 16; c++) {
            chan[c].program = 0;
            chan[c].volume = 0;      /* HMI starts every channel at volume 0: the song sets it */
            chan[c].expression = 127;
            chan[c].pan = 64;
            chan[c].bend = 0;
            chan[c].sustain = 0;
        }
    }

    void PerformBranchResets(BranchEntry *entry, int c) override
    {
        for (int i = 0; i < entry->controlChangeCount; i++)
            controller(c & 15, entry->controlChanges[i].controller, entry->controlChanges[i].state & 127);
    }

    void SetVolume(int volume) override
    {
        master = volume < 0 ? 0 : volume > 127 ? 127 : volume;
        for (int i = 0; i < NUM_VOICES; i++)
            if (audible(&voice[i])) update_volume(&voice[i]);
    }

    bool idle() const
    {
        for (int i = 0; i < NUM_VOICES; i++)
            if (audible(&voice[i])) return false;
        return true;
    }

    /* envelopes and LFOs, once per ENV_BLOCK samples */
    void step_envelopes()
    {
        uint32_t steps_per_s = (uint32_t)(rate / ENV_BLOCK);
        am_ph += (uint32_t)(3.7 * 4294967296.0 / steps_per_s);    /* tremolo 3.7 Hz, 1 dB */
        vib_ph += (uint32_t)(6.07 * 4294967296.0 / steps_per_s);  /* vibrato 6.07 Hz, 7 cents */
        int am_tri = (int)(am_ph >> 24);
        am_tri = am_tri < 128 ? am_tri : 255 - am_tri;           /* 0..127 */
        int am_att = am_tri * 5 / 127;
        int vib_tri = (int)(vib_ph >> 24);                       /* -64..64 */
        vib_tri = vib_tri < 64 ? vib_tri : vib_tri < 192 ? 128 - vib_tri : vib_tri - 256;
        for (int i = 0; i < NUM_VOICES; i++) {
            fm_voice_t *v = &voice[i];
            if (!audible(v)) continue;
            for (int k = 0; k < 2; k++) {
                fm_op_t *o = &v->op[k];
                op_env(o);
                int t = (o->env >> 16) + o->base + (o->am ? am_att : 0);
                o->total = (t > ENV_MAX ? ENV_MAX : t) << 3;
                o->inc_vib = o->vib ? o->inc + (uint32_t)(((int64_t)o->inc * vib_tri * 265) >> 22) : o->inc;
            }
        }
    }

    /* adds n stereo samples to acc */
    void render(int32_t *acc, int n)
    {
        for (int i = 0; i < NUM_VOICES; i++) {
            fm_voice_t *v = &voice[i];
            if (!audible(v)) continue;
            fm_op_t *m = &v->op[0], *c = &v->op[1];
            int fbshift = v->fb ? 9 - v->fb : 0;
            int gl = v->gain_l, gr = v->gain_r;
            int mw = m->wave, cw = c->wave, mt = m->total, ct = c->total;
            uint32_t mp = m->phase, cp = c->phase, mi = m->inc_vib, ci = c->inc_vib;
            int o0 = m->out0, o1 = m->out1;
            for (int s = 0; s < n; s++) {
                mp += mi;
                cp += ci;
                int mod = fbshift ? (o0 + o1) >> fbshift : 0;
                int mo = op_wave(mw, (mp >> 22) + mod, mt);
                o1 = o0;
                o0 = mo;
                int out;
                if (v->con) out = mo + op_wave(cw, cp >> 22, ct);
                else out = op_wave(cw, (cp >> 22) + mo, ct);
                acc[s * 2] += (out * gl) >> 6;
                acc[s * 2 + 1] += (out * gr) >> 6;
            }
            m->phase = mp;
            c->phase = cp;
            m->out0 = o0;
            m->out1 = o1;
        }
    }
};

/* ── Player: driven from the sound mixer ─────────────────────────────────── */

static P4FmSynth *s_synth;
static MidiSequencer *s_seq;
static HMPFile *s_song;
static int s_tempo;                /* sequencer ticks per second */
static int s_tick_acc;
static int s_quiet;                /* samples with no song and nothing sounding */
static papp_mutex_t *s_mlock;

static void mlock(void)   { if (s_mlock) papp_mutex_lock(s_mlock); }
static void munlock(void) { if (s_mlock) papp_mutex_unlock(s_mlock); }

/* Adds the music to the mixer's stereo accumulator (the effects' scale: 16 bit << 1) */
void p4_music_mix(int32_t *acc, int frames, int rate)
{
    if (!s_synth) return;
    mlock();
    if (!s_synth) {                        /* shut down while we waited */
        munlock();
        return;
    }
    s_synth->rate = rate;
    if (!s_song && s_quiet > rate) {       /* nothing to play: save the CPU */
        munlock();
        return;
    }
    int f = 0;
    while (f < frames) {
        if (s_synth->env_count == 0) {
            s_synth->step_envelopes();
            s_synth->env_count = ENV_BLOCK;
        }
        int n = frames - f;
        if (n > s_synth->env_count) n = s_synth->env_count;
        if (s_song) {                      /* stop at the next sequencer tick */
            int to_tick = (rate - s_tick_acc + s_tempo - 1) / s_tempo;
            if (to_tick < 1) to_tick = 1;
            if (n > to_tick) n = to_tick;
        }
        s_synth->render(acc + f * 2, n);
        s_synth->env_count -= n;
        f += n;
        if (s_song) {
            s_tick_acc += s_tempo * n;
            while (s_tick_acc >= rate) {
                s_tick_acc -= rate;
                s_seq->Tick();
            }
        }
    }
    if (!s_song && s_synth->idle()) s_quiet += frames;
    else s_quiet = 0;
    munlock();
}

int S_InitMusic(int device)
{
    (void)device;
    if (s_synth) return 0;
    init_tables();
    if (!s_mlock) s_mlock = papp_mutex_create(false);
    s_synth = new P4FmSynth();
    s_seq = new MidiSequencer(s_synth, 22050);
    s_quiet = 0x7FFFFFFF;
    return 0;
}

uint16_t S_StopSong(void)
{
    if (!s_synth) return 1;
    mlock();
    if (s_song) {
        s_seq->StopSong();
        delete s_song;
        s_song = NULL;
    }
    munlock();
    return 0;
}

uint16_t S_StartSong(int length, uint8_t *data, bool loop, uint32_t *handle)
{
    if (handle) *handle = 0;
    if (!s_synth || !s_bank_names[0][0]) return 1;
    HMPFile *song = new HMPFile(length, data);
    mlock();
    if (s_song) {
        s_seq->StopSong();
        delete s_song;
    }
    s_seq->StartSong(song, loop);
    s_song = song;
    s_tempo = song->GetTempo() > 0 ? song->GetTempo() : 120;
    s_tick_acc = 0;
    s_quiet = 0;
    munlock();
    return 0;
}

void S_ShutdownMusic(void)
{
    if (!s_synth) return;
    S_StopSong();
    mlock();
    s_synth->StopSound();
    delete s_seq;
    delete s_synth;
    s_seq = NULL;
    s_synth = NULL;
    munlock();                             /* the mutex stays: the mixer may be waiting on it */
}

void music_set_volume(int volume)
{
    if (!s_synth) return;
    mlock();
    s_synth->SetVolume(volume);
    munlock();
}

std::vector<std::string> music_get_MME_devices(void) { return std::vector<std::string>(); }
