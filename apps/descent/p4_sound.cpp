/*
 * Sound for ChocolateDescent on the ESP32-P4 Launcher (MIT License).
 * Descent hands over 8-bit unsigned mono effects (11 or 22 kHz) with a volume
 * (0..32768+) and a pan angle (0 = left, 32768 = centre, 65536 = right). A thread
 * mixes the playing voices into 22050 Hz stereo for one launcher audio stream.
 * Music: p4_music.cpp (FM songs on an OPL3 synth), mixed in here; CD / OGG music is off.
 */
#include <string.h>
#include <vector>
#include "papp/papp.h"
#include "p4_glue.h"

#include "platform/i_sound.h"
#include "platform/s_midi.h"
#include "main_shared/hqmusic.h"
#include "platform/platform_filesys.h"

#define MIX_RATE   22050
#define MIX_FRAMES 256            /* ~11.6 ms per block */

typedef struct {
    const uint8_t *data;
    int len;                      /* bytes */
    uint32_t step;                /* 16.16 source samples per output sample */
    uint32_t pos;                 /* 16.16 */
    int loop_start, loop_end;
    int vol_l, vol_r;             /* 0..256 */
    int volume, angle;
    volatile bool playing;
    bool loop;
    bool finished;
} voice_t;

void p4_music_mix(int32_t *acc, int frames, int rate);

static voice_t s_voice[_MAX_VOICES];
static papp_mutex_t *s_lock;
static papp_thread_t *s_thread;
static papp_audio_stream_t *s_stream;
static volatile bool s_run;

static void lock(void)   { if (s_lock) papp_mutex_lock(s_lock); }
static void unlock(void) { if (s_lock) papp_mutex_unlock(s_lock); }

static void update_gain(voice_t *v)
{
    int vol = v->volume;
    if (vol < 0) vol = 0;
    if (vol > 32768) vol = 32768;
    int a = v->angle;
    if (a < 0) a = 0;
    if (a > 65536) a = 65536;
    int right = a >> 8;           /* 0..256 */
    int left = 256 - right;
    /* keep the centre at full level: louder side 256, the other falls off */
    int l = left * 2 > 256 ? 256 : left * 2;
    int r = right * 2 > 256 ? 256 : right * 2;
    v->vol_l = (vol >> 7) * l >> 8;
    v->vol_r = (vol >> 7) * r >> 8;
}

PAPP_FAST static void mix_block(int16_t *out, int frames)
{
    static int32_t acc[MIX_FRAMES * 2];
    memset(acc, 0, sizeof(int32_t) * frames * 2);
    lock();
    for (int i = 0; i < _MAX_VOICES; i++) {
        voice_t *v = &s_voice[i];
        if (!v->playing) continue;
        int vl = v->vol_l, vr = v->vol_r;
        uint32_t pos = v->pos, step = v->step;
        uint32_t end = (uint32_t)(v->loop ? v->loop_end : v->len) << 16;
        for (int f = 0; f < frames; f++) {
            if (pos >= end) {
                if (v->loop && v->loop_end > v->loop_start) {
                    pos = (uint32_t)v->loop_start << 16 | (pos & 0xFFFF);
                } else {
                    v->playing = false;
                    v->finished = true;
                    break;
                }
            }
            int s = (int)v->data[pos >> 16] - 128;
            acc[f * 2] += s * vl;
            acc[f * 2 + 1] += s * vr;
            pos += step;
        }
        v->pos = pos;
    }
    unlock();
    p4_music_mix(acc, frames, MIX_RATE);
    for (int f = 0; f < frames * 2; f++) {
        int s = acc[f] >> 1;      /* 8-bit sample * 256 gain = 16 bit; >>1 for headroom */
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        out[f] = (int16_t)s;
    }
}

static int mixer_thread(void *arg)
{
    (void)arg;
    static int16_t buf[MIX_FRAMES * 2];
    while (s_run && !papp_exit_requested()) {
        mix_block(buf, MIX_FRAMES);
        size_t done = 0;
        while (done < MIX_FRAMES && s_run && !papp_exit_requested())
            done += papp_audio_write(s_stream, buf + done * 2, MIX_FRAMES - done, 50);
    }
    return 0;
}

int plat_init_audio(void)
{
    if (papp_audio_output_rate() == 0) return 1;
    papp_audio_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.rate = MIX_RATE;
    cfg.channels = 2;
    cfg.format = PAPP_AUDIO_S16;
    cfg.latency_ms = 60;
    s_stream = papp_audio_open(&cfg);
    if (!s_stream) return 1;
    s_lock = papp_mutex_create(false);
    memset(s_voice, 0, sizeof(s_voice));
    s_run = true;
    papp_thread_cfg_t tc;
    memset(&tc, 0, sizeof(tc));
    tc.name = "descent_snd";
    tc.stack_size = 8192;
    tc.prio = PAPP_PRIO_HIGH;
    tc.core = 1;
    s_thread = papp_thread_create(mixer_thread, NULL, &tc);
    return s_thread ? 0 : 1;
}

void p4_sound_shutdown(void)
{
    s_run = false;
    if (s_thread) {
        papp_thread_join(s_thread, 1000, NULL);
        s_thread = NULL;
    }
    if (s_stream) {
        papp_audio_close(s_stream);
        s_stream = NULL;
    }
    if (s_lock) {
        papp_mutex_destroy(s_lock);
        s_lock = NULL;
    }
}

void plat_close_audio(void) { p4_sound_shutdown(); }

int plat_get_new_sound_handle(void)
{
    for (int i = 0; i < _MAX_VOICES; i++)
        if (!s_voice[i].playing) return i;
    return _ERR_NO_SLOTS;
}

void plat_set_sound_data(int handle, unsigned char *data, int length, int sampleRate)
{
    if (handle < 0 || handle >= _MAX_VOICES) return;
    lock();
    voice_t *v = &s_voice[handle];
    v->playing = false;
    v->data = data;
    v->len = length;
    v->step = (uint32_t)(((uint64_t)sampleRate << 16) / MIX_RATE);
    v->pos = 0;
    v->loop_start = 0;
    v->loop_end = length;
    v->finished = false;
    unlock();
}

void plat_set_sound_position(int handle, int volume, int angle)
{
    if (handle < 0 || handle >= _MAX_VOICES) return;
    lock();
    s_voice[handle].volume = volume;
    s_voice[handle].angle = angle;
    update_gain(&s_voice[handle]);
    unlock();
}

void plat_set_sound_angle(int handle, int angle)
{
    if (handle < 0 || handle >= _MAX_VOICES) return;
    lock();
    s_voice[handle].angle = angle;
    update_gain(&s_voice[handle]);
    unlock();
}

void plat_set_sound_volume(int handle, int volume)
{
    if (handle < 0 || handle >= _MAX_VOICES) return;
    lock();
    s_voice[handle].volume = volume;
    update_gain(&s_voice[handle]);
    unlock();
}

void plat_set_sound_loop_points(int handle, int start, int end)
{
    if (handle < 0 || handle >= _MAX_VOICES) return;
    lock();
    voice_t *v = &s_voice[handle];
    if (start < 0) start = 0;
    if (end < 0 || end > v->len) end = v->len;
    v->loop_start = start;
    v->loop_end = end;
    unlock();
}

void plat_start_sound(int handle, int loop)
{
    if (handle < 0 || handle >= _MAX_VOICES) return;
    lock();
    voice_t *v = &s_voice[handle];
    v->pos = 0;
    v->loop = loop != 0;
    v->finished = false;
    v->playing = v->data != NULL && v->len > 0;
    unlock();
}

void plat_stop_sound(int handle)
{
    if (handle < 0 || handle >= _MAX_VOICES) return;
    lock();
    s_voice[handle].playing = false;
    s_voice[handle].finished = true;
    unlock();
}

int plat_check_if_sound_playing(int handle)
{
    if (handle < 0 || handle >= _MAX_VOICES) return 0;
    return s_voice[handle].playing;
}

int plat_check_if_sound_finished(int handle)
{
    if (handle < 0 || handle >= _MAX_VOICES) return 0;
    return s_voice[handle].finished;
}

/* ── Hooks of upstream's OpenAL music player (not used here) ──────────────────────────────────────── */
int plat_start_midi(MidiSequencer *sequencer) { (void)sequencer; return 0; }
uint32_t plat_get_preferred_midi_sample_rate(void) { return MIX_RATE; }
void plat_close_midi(void) {}
void plat_set_music_volume(int volume) { (void)volume; }
void plat_start_midi_song(HMPFile *song, bool loop) { (void)song; (void)loop; }
void plat_stop_midi_song(void) {}
void midi_set_music_samplerate(void *src, uint32_t rate) { (void)src; (void)rate; }
bool midi_queue_slots_available(void *src) { (void)src; return false; }
void midi_dequeue_midi_buffers(void *src) { (void)src; }
void midi_queue_buffer(void *src, int n, uint16_t *data) { (void)src; (void)n; (void)data; }
void *midi_start_source(void) { return NULL; }
void midi_stop_source(void *src) { (void)src; }
void midi_check_status(void *src) { (void)src; }
bool midi_check_finished(void *src) { (void)src; return true; }
void plat_start_hq_song(int rate, std::vector<float> &&data, bool loop) { (void)rate; (void)data; (void)loop; }
void plat_stop_hq_song(void) {}

void mvesnd_init_audio(int format, int samplerate, int stereo) { (void)format; (void)samplerate; (void)stereo; }
void mvesnd_queue_audio_buffer(int len, short *data) { (void)len; (void)data; }
void mvesnd_close(void) {}
void mvesnd_pause(void) {}
void mvesnd_resume(void) {}

/* CD audio / OGG music (hqmusic.cpp needs std::thread): off */
bool PlayHQSong(const char *filename, bool loop) { (void)filename; (void)loop; return false; }
void StopHQSong(void) {}
void RBAInit(void) {}
bool RBAEnabled(void) { return false; }
void RBAStop(void) {}
int RBAGetNumberOfTracks(void) { return 0; }
int RBAGetTrackNum(void) { return 0; }
int RBAPlayTrack(int track) { (void)track; return 0; }
int RBAPlayTracks(int first, int last) { (void)first; (void)last; return 0; }
bool RBAPeekPlayStatus(void) { return false; }

/* Music: p4_music.cpp (OPL3 synth); its settings (PreferredGenDevice, SoundFontFilename) live in s_midi.cpp */
