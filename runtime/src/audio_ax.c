// audio_ax.c: AX HLE: runs the AX frame on the guest clock and mixes the DSP-side voice blocks
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "sched.h"
#include "audio.h"
#include "settings.h"

// The AX voice API runs translated. Only the DSP and AI side is replaced. See AUDIO_RE.md.
#define AX_SYNC_PBS 0x8030b138u
#define AX_SERVICE_CB_STACK 0x803088bcu
#define SDA_AX_INIT 0x4510
#define SDA_OUT_MODE 0x4480
#define SDA_USER_CB 0x4464
#define SDA_DSP_CB 0x4490
#define SDA_DSP_PB 0x4400
#define SDA_MAX_VOICES 0x43f4
#define PB_SIZE 0x140
// 96 samples at 32 kHz = 3 ms of the 60.75 MHz timebase
#define FRAME_TICKS 182250u

static int audio_on = 1, ax_debug;
static const char *wav_path;
static int outputs_open;
#ifdef _WIN32
static int wo_ok;
#endif
static uint64_t next_tick;
uint64_t audio_frames, audio_dropped, audio_voice_frames;
static unsigned max_voices_seen, fmt_seen;
static int32_t peak;

int audio_arg(int argc, char **argv, int *i)
{
    if (!strcmp(argv[*i], "--no-audio")) audio_on = 0;
    else if (!strcmp(argv[*i], "--ax")) audio_on = 1;
    else if (!strcmp(argv[*i], "--audio-wav") && *i + 1 < argc) wav_path = argv[++*i];
    else return 0;
    return 1;
}

static inline int16_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
static inline int clampu16(int v) { return v < 0 ? 0 : v > 0xffff ? 0xffff : v; }
static inline uint8_t phys8(uint32_t p) { return gmem[p & 0x1FFFFFFFu]; }
static inline int16_t phys16(uint32_t p) { p &= 0x1FFFFFFEu; return (int16_t)(gmem[p] << 8 | gmem[p + 1]); }
static inline uint32_t rd32hl(uint32_t a) { return (uint32_t)rd16(a) << 16 | rd16(a + 2); }
static inline void wr32hl(uint32_t a, uint32_t v) { wr16(a, v >> 16); wr16(a + 2, (uint16_t)v); }

// One voice as the DSP accelerator sees it. Addresses count samples: nibbles, bytes or words.
typedef struct {
    uint32_t cur, end, loop;
    int fmt, looping, stream, run;
    uint32_t ctrl;
    int ps, yn1, yn2, lps, lyn1, lyn2;
    int16_t coef[16];
} accel;

static int fetch(accel *v)
{
    if (!v->run) return 0;
    int s = 0;
    if (v->fmt == 0x00) {
        // DSP-ADPCM: 8-byte frames, a header byte (predictor, scale) then 14 nibbles
        if ((v->cur & 15) == 0) { v->ps = phys8(v->cur >> 1); v->cur += 2; }
        int nib = phys8(v->cur >> 1);
        nib = (v->cur & 1) ? nib & 15 : nib >> 4;
        if (nib >= 8) nib -= 16;
        int ci = (v->ps >> 4) & 7;
        int64_t val = ((int64_t)(nib * (1 << (v->ps & 15))) << 11) + 1024
                    + (int64_t)v->coef[ci * 2] * v->yn1 + (int64_t)v->coef[ci * 2 + 1] * v->yn2;
        s = clamp16((int32_t)(val >> 11));
        v->yn2 = v->yn1;
        v->yn1 = s;
    } else if (v->fmt == 0x0a) s = phys16(v->cur * 2);
    else if (v->fmt == 0x19) s = (int8_t)phys8(v->cur) * 256;
    // The end address is the last sample, not one past it.
    if (v->cur == v->end) {
        if (v->looping) {
            v->cur = v->loop;
            if (v->fmt == 0x00 && !v->stream) { v->ps = v->lps; v->yn1 = v->lyn1; v->yn2 = v->lyn2; }
        } else v->run = 0;
    } else v->cur++;
    return s;
}

// Where the data of a voice came from: the last DVD read that covers its address. Wwise streams and banks all load by DVD.
enum { SRC_OTHER, SRC_SOUND, SRC_SPEECH, SRC_VIDEO };
#define NREG 384
static struct { uint32_t lo, hi; uint8_t src; } reg[NREG];
static int nreg;

void audio_note_read(const char *path, uint32_t addr, uint32_t len)
{
    if (len < 0x400) return;
    uint32_t lo = addr & 0x1FFFFFFFu, hi = lo + len;
    int src = SRC_OTHER;
    if (strstr(path, ".bik")) src = SRC_VIDEO;
    else if (strstr(path, "SOUND.POD")) src = SRC_SOUND;
    else if (strstr(path, "SND.POD")) src = SRC_SPEECH;
    int k = 0;
    for (int i = 0; i < nreg; i++)
        if (reg[i].hi <= lo || reg[i].lo >= hi) reg[k++] = reg[i];
    nreg = k;
    if (nreg == NREG) memmove(reg, reg + 1, (--nreg) * sizeof reg[0]);
    reg[nreg].lo = lo, reg[nreg].hi = hi, reg[nreg].src = src;
    nreg++;
}

static int src_of(const accel *v)
{
    uint32_t a = v->fmt == 0x00 ? v->cur >> 1 : v->fmt == 0x0a ? v->cur * 2 : v->cur;
    for (int i = nreg - 1; i >= 0; i--)
        if (a >= reg[i].lo && a < reg[i].hi) return reg[i].src;
    return -1;
}

static int pct_gain(int pct) { return pct <= 0 ? 0 : pct >= 100 ? 256 : pct * 256 / 100; }

// Bink voices have no callback. Wwise streams share buffers, so a stream with one hard side counts as music, a centred one as speech.
// The gain only scales the output, never the voice state, so the guest cannot tell.
static uint64_t cls_frames[4];   // music, effects, speech, other: voice-frames
static int voice_gain(const accel *v, int bink)
{
    int s = bink ? SRC_VIDEO : v->stream ? ((v->ctrl & 3) == 3 ? SRC_SPEECH : SRC_SOUND) : src_of(v);
    if (ax_debug && audio_frames % 333 == 0)
        fprintf(stderr, "axcls src %d stream %d fmt %x ctrl %x prov %d\n", s, v->stream, v->fmt, v->ctrl & 3, src_of(v));
    if (s == SRC_SPEECH) return cls_frames[2]++, pct_gain(settings.volume_dialogue);
    if (s == SRC_VIDEO) return cls_frames[3]++, 256;
    cls_frames[v->stream ? 0 : 1]++;
    return pct_gain(v->stream ? settings.volume_music : settings.volume_sfx);
}

static void mix_voice(uint32_t pb, int32_t *L, int32_t *R, int bink)
{
    accel v;
    v.looping = rd16(pb + 0x6e);
    v.fmt = rd16(pb + 0x70);
    v.loop = rd32hl(pb + 0x72);
    v.end = rd32hl(pb + 0x76);
    v.cur = rd32hl(pb + 0x7a);
    for (int k = 0; k < 16; k++) v.coef[k] = (int16_t)rd16(pb + 0x7e + k * 2);
    v.ps = rd16(pb + 0xa0);
    v.yn1 = (int16_t)rd16(pb + 0xa2);
    v.yn2 = (int16_t)rd16(pb + 0xa4);
    v.lps = rd16(pb + 0xb4);
    v.lyn1 = (int16_t)rd16(pb + 0xb6);
    v.lyn2 = (int16_t)rd16(pb + 0xb8);
    v.stream = rd16(pb + 0x12);
    v.ctrl = rd32(pb + 0x0c);
    v.run = 1;
    if (!(fmt_seen & (1u << (v.fmt & 31)))) {
        fmt_seen |= 1u << (v.fmt & 31);
        fprintf(stderr, "audio: first voice of format 0x%02x (pb %08x, ratio %08x)\n", v.fmt, pb, rd32hl(pb + 0xa6));
    }

    int gain = voice_gain(&v, bink);
    int sel = rd16(pb + 0x08);
    uint32_t ratio = rd32hl(pb + 0xa6), frac = rd16(pb + 0xaa);
    // Select 2 is AX_SRC_TYPE_NONE: one input sample per output sample, the ratio is not read.
    if (sel == 2) ratio = 0x10000;
    if (ratio > 0x100000) ratio = 0x100000;
    int16_t h[4];
    for (int k = 0; k < 4; k++) h[k] = (int16_t)rd16(pb + 0xac + k * 2);
    int vol = rd16(pb + 0x6a), dvol = (int16_t)rd16(pb + 0x6c);
    int lpf = rd16(pb + 0xba), lyn = (int16_t)rd16(pb + 0xbc), la0 = rd16(pb + 0xbe), lb0 = (int16_t)rd16(pb + 0xc0);
    uint32_t ctrl = v.ctrl;
    int vl = rd16(pb + 0x14), dl = (int16_t)rd16(pb + 0x16);
    int vr = rd16(pb + 0x18), dr = (int16_t)rd16(pb + 0x1a);
    int vs = rd16(pb + 0x34), ds = (int16_t)rd16(pb + 0x36);

    for (int k = 0; k < AX_FRAME_SAMPLES; k++) {
        frac += ratio;
        while (frac >= 0x10000) {
            frac -= 0x10000;
            h[0] = h[1]; h[1] = h[2]; h[2] = h[3];
            h[3] = (int16_t)fetch(&v);
        }
        // Linear interpolation also stands in for the 4-tap polyphase filter (select 0).
        int32_t s = sel == 2 ? h[3] : h[2] + (int32_t)(((int64_t)(h[3] - h[2]) * frac) >> 16);
        if (lpf) { lyn = clamp16((int32_t)(((int64_t)la0 * s + (int64_t)lb0 * lyn) >> 15)); s = lyn; }
        s = (int32_t)(((int64_t)s * vol) >> 15);
        if (dvol) { vol += dvol; vol = vol < 0 ? 0 : vol > 0x7fff ? 0x7fff : vol; }
        L[k] += (int32_t)(((int64_t)s * vl) >> 15) * gain >> 8;
        R[k] += (int32_t)(((int64_t)s * vr) >> 15) * gain >> 8;
        if (vs) { int32_t m = (int32_t)(((int64_t)s * vs) >> 16) * gain >> 8; L[k] += m; R[k] += m; }
        if (ctrl & 4) { vl = clampu16(vl + dl); vr = clampu16(vr + dr); }
        if (ctrl & 0x10) vs = clampu16(vs + ds);
    }

    wr16(pb + 0x10, v.run);
    wr32hl(pb + 0x7a, v.cur);
    wr16(pb + 0xa0, v.ps);
    wr16(pb + 0xa2, v.yn1);
    wr16(pb + 0xa4, v.yn2);
    wr16(pb + 0xaa, frac);
    for (int k = 0; k < 4; k++) wr16(pb + 0xac + k * 2, h[k]);
    wr16(pb + 0x6a, vol);
    if (lpf) wr16(pb + 0xbc, lyn);
    if (ctrl & 4) { wr16(pb + 0x14, vl); wr16(pb + 0x18, vr); }
    if (ctrl & 0x10) wr16(pb + 0x34, vs);
}

static void emit(const int16_t *lr)
{
    if (wav_path) wav_write(lr, AX_FRAME_SAMPLES);
#ifdef _WIN32
    if (wo_ok) wo_write(lr, AX_FRAME_SAMPLES);
#endif
}

// The work of __AXOutNewFrame 0x8030A0A4 without the DSP mail, the command list and the AI DMA.
static void ax_frame(ppc_ctx *ctx)
{
    uint32_t sda = ctx->r[13];
    int32_t L[AX_FRAME_SAMPLES] = { 0 }, R[AX_FRAME_SAMPLES] = { 0 };
    int16_t out[AX_FRAME_SAMPLES * 2];
    uint32_t pbs = rd32(sda - SDA_DSP_PB), vpbs = rd32(sda - 0x43f8);
    audio_frames++;
    if (rd32(sda - SDA_AX_INIT) && pbs) {
        guest_call(ctx, AX_SYNC_PBS, rd32(sda - SDA_OUT_MODE) == 1 ? 0 : 0x5f50, 0);
        unsigned n = rd32(sda - SDA_MAX_VOICES), live = 0;
        if (n > 96) n = 96;
        for (unsigned i = 0; i < n; i++) {
            uint32_t pb = pbs + i * PB_SIZE;
            if (rd16(pb + 0x10) != 1) continue;
            if (ax_debug && audio_frames % 333 == 0)
                fprintf(stderr, "axdbg f%llu v%u prio %u cb %08x user %08x fmt %x sel %x type %x ctrl %08x vol %04x L %04x R %04x S %04x ratio %08x cur %08x end %08x loop %08x/%x\n",
                        (unsigned long long)audio_frames, i, rd32(vpbs + i * 0x168 + 0xc), rd32(vpbs + i * 0x168 + 0x10), rd32(vpbs + i * 0x168 + 0x14), rd16(pb + 0x70), rd16(pb + 8), rd16(pb + 0x12), rd32(pb + 0xc), rd16(pb + 0x6a),
                        rd16(pb + 0x14), rd16(pb + 0x18), rd16(pb + 0x34), rd32hl(pb + 0xa6), rd32hl(pb + 0x7a), rd32hl(pb + 0x76), rd32hl(pb + 0x72), rd16(pb + 0x6e));
            mix_voice(pb, L, R, rd32(vpbs + i * 0x168 + 0x10) == 0);
            live++;
        }
        audio_voice_frames += live;
        if (live > max_voices_seen) max_voices_seen = live;
        guest_call(ctx, AX_SERVICE_CB_STACK, 0, 0);
        uint32_t cb = rd32(sda - SDA_USER_CB);
        if (cb) guest_call(ctx, cb, 0, 0);
    }
    for (int k = 0; k < AX_FRAME_SAMPLES; k++) {
        int32_t a = abs(L[k]) > abs(R[k]) ? abs(L[k]) : abs(R[k]);
        if (a > peak) peak = a;
        out[k * 2] = clamp16(L[k]);
        out[k * 2 + 1] = clamp16(R[k]);
    }
    emit(out);
}

static void open_outputs(void)
{
    outputs_open = 1;
    ax_debug = getenv("GBWII_AXDEBUG") != 0;
    // --no-audio drops only the output: Wwise paces its audio thread on the AX frame callback
    if (!audio_on) wav_path = 0;
    if (wav_path && wav_open(wav_path)) { fprintf(stderr, "audio: cannot write %s\n", wav_path); wav_path = 0; }
#ifdef _WIN32
    wo_ok = audio_on && !wo_open();
#endif
    atexit(audio_close);
}

// Called from irq_check and from render waits. Up to 8 late frames run per call, the rest wait for the next poll.
// Only a backlog over 100 ms is dropped (silence in the WAV, so its time stays equal to guest time).
#define CATCHUP 8
#define MAX_BACKLOG 34
void audio_tick(ppc_ctx *ctx, uint64_t now)
{
    if (!outputs_open) { open_outputs(); next_tick = now + FRAME_TICKS; return; }
    for (int n = 0; n < CATCHUP && now >= next_tick; n++) {
        ax_frame(ctx);
        next_tick += FRAME_TICKS;
    }
    if (now >= next_tick + (uint64_t)MAX_BACKLOG * FRAME_TICKS) {
        static const int16_t zero[AX_FRAME_SAMPLES * 2];
        static uint64_t last_log, since_log;
        uint64_t late = (now - next_tick) / FRAME_TICKS + 1 - MAX_BACKLOG;
        audio_dropped += late;
        since_log += late;
        next_tick += late * FRAME_TICKS;
        if (wav_path) for (uint64_t k = 0; k < late; k++) wav_write(zero, AX_FRAME_SAMPLES);
        if (now - last_log >= 5 * 60750000ull) {
            fprintf(stderr, "audio: the guest was late, %llu AX frames dropped (%llu ms), %llu in total\n",
                    (unsigned long long)since_log, (unsigned long long)(since_log * 3), (unsigned long long)audio_dropped);
            last_log = now;
            since_log = 0;
        }
    }
}

uint64_t audio_next_event(void) { return outputs_open ? next_tick : 0; }
// Save state load (savestate.c). The voices are in guest RAM, so they come back with it.
void audio_set_next_event(uint64_t t) { if (outputs_open) next_tick = t; }

void audio_close(void)
{
    static int done;
    if (done || !outputs_open) return;
    done = 1;
    fprintf(stderr, "audio: %llu frames, %llu dropped, max %u voices, %llu voice-frames, peak %d\n",
            (unsigned long long)audio_frames, (unsigned long long)audio_dropped, max_voices_seen,
            (unsigned long long)audio_voice_frames, peak);
    fprintf(stderr, "audio: voice-frames music %llu, effects %llu, speech %llu, other %llu\n", (unsigned long long)cls_frames[0],
            (unsigned long long)cls_frames[1], (unsigned long long)cls_frames[2], (unsigned long long)cls_frames[3]);
    wav_close();
#ifdef _WIN32
    wo_close();
#endif
}

// ---- HLE overrides: the DSP task and the AI DMA do not exist here ----

// __AXOutInit(mode): keeps the mode, skips DSPInit, DSPAddTask and the AI DMA start.
HLE(8030a518)
{
    HLE_ENTER(8030a518);
    uint32_t sda = ctx->r[13];
    wr32(sda - SDA_OUT_MODE, ctx->r[3]);
    wr32(sda - SDA_USER_CB, 0);
    wr32(sda - SDA_DSP_CB, 0);
}

// __AXOutQuit: the original waits for the DSP task to stop.
HLE(8030a710)
{
    HLE_ENTER(8030a710);
    wr32(ctx->r[13] - SDA_USER_CB, 0);
    wr32(ctx->r[13] - SDA_DSP_CB, 0);
}

NOP(80307a30, "AIInit")
