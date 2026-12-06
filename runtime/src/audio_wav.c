// audio_wav.c: writes the mixed AX output as a 16-bit stereo WAV file
// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <string.h>
#include "audio.h"

static FILE *wf;
static uint32_t wav_bytes, wav_last_hdr;

static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

// The header holds the current size, so a killed run still leaves a valid file.
static void wav_header(void)
{
    uint8_t h[44];
    memcpy(h, "RIFF", 4); put32(h + 4, 36 + wav_bytes); memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16); put16(h + 20, 1); put16(h + 22, 2); put32(h + 24, AUDIO_RATE);
    put32(h + 28, AUDIO_RATE * 4); put16(h + 32, 4); put16(h + 34, 16);
    memcpy(h + 36, "data", 4); put32(h + 40, wav_bytes);
    fseek(wf, 0, SEEK_SET);
    fwrite(h, 1, 44, wf);
    fseek(wf, 0, SEEK_END);
    fflush(wf);
    wav_last_hdr = wav_bytes;
}

int wav_open(const char *path)
{
    wf = fopen(path, "wb");
    if (!wf) return -1;
    wav_bytes = 0;
    wav_header();
    return 0;
}

void wav_write(const int16_t *lr, int frames)
{
    if (!wf) return;
    uint8_t b[AX_FRAME_SAMPLES * 4 * 8];
    while (frames > 0) {
        int n = frames > AX_FRAME_SAMPLES * 8 ? AX_FRAME_SAMPLES * 8 : frames;
        for (int i = 0; i < n * 2; i++) put16(b + i * 2, (uint16_t)lr[i]);
        fwrite(b, 4, n, wf);
        wav_bytes += n * 4;
        lr += n * 2;
        frames -= n;
    }
    if (wav_bytes - wav_last_hdr >= AUDIO_RATE * 4) wav_header();
}

void wav_close(void)
{
    if (!wf) return;
    wav_header();
    fclose(wf);
    wf = 0;
}
