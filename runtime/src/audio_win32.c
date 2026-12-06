// audio_win32.c: real-time AX output through WASAPI shared mode, with waveOut (WINMM) as the fallback
// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "settings.h"

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

// The guest side only fills the ring. A feeder thread copies it to the device,
// so the device never waits on the guest scheduler baton.
#define RING (AUDIO_RATE / 2)
#define NBUF 4
#define BUF_FRAMES 960

static int16_t ring[RING * 2];
static atomic_uint ring_w, ring_r;
static atomic_int out_on, quit;
static HANDLE feed_thread;
static unsigned underruns, drops;
static const char *out_name = "none";

void wo_write(const int16_t *lr, int frames)
{
    if (!atomic_load_explicit(&out_on, memory_order_relaxed)) return;
    unsigned w = atomic_load_explicit(&ring_w, memory_order_relaxed);
    unsigned r = atomic_load_explicit(&ring_r, memory_order_acquire);
    if (RING - (w - r) < (unsigned)frames) { drops += frames; return; }
    // master volume applies to the device only; --audio-wav keeps the full mix
    int vol = settings.volume * 256 / 100;
    for (int i = 0; i < frames; i++) {
        ring[((w + i) % RING) * 2] = (int16_t)(lr[i * 2] * vol >> 8);
        ring[((w + i) % RING) * 2 + 1] = (int16_t)(lr[i * 2 + 1] * vol >> 8);
    }
    atomic_store_explicit(&ring_w, w + frames, memory_order_release);
}

// Copies up to want frames to d and pads with silence.
static void ring_take(int16_t *d, unsigned want)
{
    unsigned r = atomic_load_explicit(&ring_r, memory_order_relaxed);
    unsigned w = atomic_load_explicit(&ring_w, memory_order_acquire);
    unsigned n = w - r;
    // Keep the latency bounded when the guest clock runs ahead of the device clock.
    if (n > 4 * BUF_FRAMES) { drops += n - 2 * BUF_FRAMES; r = w - 2 * BUF_FRAMES; n = w - r; }
    if (n > want) n = want;
    if (n < want) underruns++;
    for (unsigned i = 0; i < n; i++) {
        d[i * 2] = ring[((r + i) % RING) * 2];
        d[i * 2 + 1] = ring[((r + i) % RING) * 2 + 1];
    }
    memset(d + n * 2, 0, (want - n) * 4);
    atomic_store_explicit(&ring_r, r + n, memory_order_release);
}

// ---- WASAPI shared mode ----

static const GUID gb_CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID gb_IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID gb_IID_IAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID gb_IID_IAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};

static IAudioClient *ac;
static IAudioRenderClient *rc;
static HANDLE was_event, was_ready;
static UINT32 was_frames;
static volatile LONG was_ok;

static void was_release(void)
{
    if (ac) IAudioClient_Stop(ac);
    if (rc) IAudioRenderClient_Release(rc);
    if (ac) IAudioClient_Release(ac);
    rc = 0;
    ac = 0;
}

// Default render device, our 32 kHz 16-bit stereo; Windows converts to the mix format.
static HRESULT was_open_dev(void)
{
    IMMDeviceEnumerator *en = 0;
    IMMDevice *dev = 0;
    HRESULT hr = CoCreateInstance(&gb_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &gb_IID_IMMDeviceEnumerator, (void **)&en);
    if (SUCCEEDED(hr)) hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(dev, &gb_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&ac);
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, AUDIO_RATE, AUDIO_RATE * 4, 4, 16, 0 };
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, flags, 400000, 0, &f, NULL);
    if (SUCCEEDED(hr)) hr = IAudioClient_SetEventHandle(ac, was_event);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetBufferSize(ac, &was_frames);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(ac, &gb_IID_IAudioRenderClient, (void **)&rc);
    if (SUCCEEDED(hr)) hr = IAudioClient_Start(ac);
    if (FAILED(hr)) was_release();
    return hr;
}

static HRESULT was_feed(void)
{
    UINT32 pad;
    BYTE *buf;
    HRESULT hr = IAudioClient_GetCurrentPadding(ac, &pad);
    if (FAILED(hr)) return hr;
    UINT32 n = was_frames - pad;
    if (!n) return S_OK;
    hr = IAudioRenderClient_GetBuffer(rc, n, &buf);
    if (FAILED(hr)) return hr;
    ring_take((int16_t *)buf, n);
    return IAudioRenderClient_ReleaseBuffer(rc, n, 0);
}

static DWORD WINAPI was_thread(LPVOID arg)
{
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT hr = was_open_dev();
    was_ok = SUCCEEDED(hr);
    if (!was_ok) fprintf(stderr, "audio: WASAPI start failed (hr %08lx)\n", (unsigned long)hr);
    SetEvent(was_ready);
    if (!was_ok) { CoUninitialize(); return 0; }
    while (!atomic_load(&quit)) {
        WaitForSingleObject(was_event, 50);
        if (ac && SUCCEEDED(was_feed())) continue;
        // device lost (unplugged, default changed): reopen the new default every half second
        was_release();
        Sleep(500);
        if (SUCCEEDED(was_open_dev())) printf("audio: WASAPI reopened on the default device\n");
    }
    was_release();
    CoUninitialize();
    return 0;
}

static int was_start(void)
{
    was_event = CreateEventA(0, FALSE, FALSE, 0);
    was_ready = CreateEventA(0, TRUE, FALSE, 0);
    feed_thread = CreateThread(0, 0, was_thread, 0, 0, 0);
    if (!feed_thread) return -1;
    WaitForSingleObject(was_ready, 5000);
    if (!was_ok) { WaitForSingleObject(feed_thread, 1000); feed_thread = 0; return -1; }
    SetThreadPriority(feed_thread, THREAD_PRIORITY_TIME_CRITICAL);
    printf("audio: WASAPI shared mode, %u frame device buffer\n", (unsigned)was_frames);
    return 0;
}

// ---- waveOut ----

static HWAVEOUT wo;
static HANDLE wo_event;
static WAVEHDR hdr[NBUF];
static int16_t bufs[NBUF][BUF_FRAMES * 2];

static DWORD WINAPI wo_feeder(LPVOID arg)
{
    (void)arg;
    while (!atomic_load(&quit)) {
        WaitForSingleObject(wo_event, 50);
        for (int i = 0; i < NBUF; i++) {
            if (!(hdr[i].dwFlags & WHDR_DONE)) continue;
            hdr[i].dwFlags &= ~WHDR_DONE;
            ring_take((int16_t *)hdr[i].lpData, BUF_FRAMES);
            waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
        }
    }
    return 0;
}

static int waveout_start(void)
{
    WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, AUDIO_RATE, AUDIO_RATE * 4, 4, 16, 0 };
    wo_event = CreateEventA(0, FALSE, FALSE, 0);
    if (waveOutOpen(&wo, WAVE_MAPPER, &f, (DWORD_PTR)wo_event, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        fprintf(stderr, "audio: waveOutOpen failed, no sound output\n");
        wo = 0;
        return -1;
    }
    // Start on silence: the ring fills while the first buffers play.
    for (int i = 0; i < NBUF; i++) {
        memset(&hdr[i], 0, sizeof hdr[i]);
        hdr[i].lpData = (LPSTR)bufs[i];
        hdr[i].dwBufferLength = sizeof bufs[i];
        memset(bufs[i], 0, sizeof bufs[i]);
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
    feed_thread = CreateThread(0, 0, wo_feeder, 0, 0, 0);
    SetThreadPriority(feed_thread, THREAD_PRIORITY_TIME_CRITICAL);
    printf("audio: waveOut, %d buffers of %d frames\n", NBUF, BUF_FRAMES);
    return 0;
}

// GBWII_AUDIO=waveout skips WASAPI.
int wo_open(void)
{
    const char *e = getenv("GBWII_AUDIO");
    if (!(e && !strcmp(e, "waveout")) && !was_start()) out_name = "WASAPI";
    else if (!waveout_start()) out_name = "waveOut";
    else return -1;
    atomic_store(&out_on, 1);
    return 0;
}

void wo_close(void)
{
    if (!atomic_load(&out_on)) return;
    atomic_store(&out_on, 0);
    atomic_store(&quit, 1);
    if (wo_event) SetEvent(wo_event);
    if (was_event) SetEvent(was_event);
    if (feed_thread) WaitForSingleObject(feed_thread, 500);
    if (wo) {
        waveOutReset(wo);
        for (int i = 0; i < NBUF; i++) waveOutUnprepareHeader(wo, &hdr[i], sizeof hdr[i]);
        waveOutClose(wo);
        wo = 0;
    }
    fprintf(stderr, "audio: %s underruns %u, dropped frames %u\n", out_name, underruns, drops);
}
#endif
