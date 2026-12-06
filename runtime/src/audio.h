// audio.h: AX HLE mixer and the PCM output backends
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef AUDIO_H
#define AUDIO_H
#include <stdint.h>
#include "ppc_ctx.h"

#define AUDIO_RATE 32000
#define AX_FRAME_SAMPLES 96

int audio_arg(int argc, char **argv, int *i);
void audio_tick(ppc_ctx *ctx, uint64_t now);
void audio_close(void);
// Each DVD read into guest memory: the mixer sorts voices into music, effects and speech by where their data came from.
void audio_note_read(const char *path, uint32_t addr, uint32_t len);

// audio_wav.c
int wav_open(const char *path);
void wav_write(const int16_t *lr, int frames);
void wav_close(void);

// audio_win32.c: waveOut, fed from a ring that the guest side fills
int wo_open(void);
void wo_write(const int16_t *lr, int frames);
void wo_close(void);

#endif
