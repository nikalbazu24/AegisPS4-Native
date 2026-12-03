// SPDX-License-Identifier: GPL-2.0-or-later

#include "aegis_platform_compat.h"
#include "recomp_runtime.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ANDROID__)
#include <aaudio/AAudio.h>
#endif

#define AEGIS_MAX_AUDIO_PORTS 8

typedef struct AegisAudioPort {
    int in_use;
    int channels;
    int sample_rate;
    int grain;
    int is_float;
    int volume[8];
#if defined(__ANDROID__)
    AAudioStream *stream;
#endif
} AegisAudioPort;

static AegisAudioPort g_ports[AEGIS_MAX_AUDIO_PORTS] = {0};
static pthread_mutex_t g_audio_mu = PTHREAD_MUTEX_INITIALIZER;

static int open_aaudio_stream(AegisAudioPort *p) {
#if defined(__ANDROID__)
    AAudioStreamBuilder *builder = NULL;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
        return -1;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setSampleRate(builder, p->sample_rate);
    AAudioStreamBuilder_setChannelCount(builder, p->channels > 2 ? 2 : p->channels);
    AAudioStreamBuilder_setFormat(builder, p->is_float ? AAUDIO_FORMAT_PCM_FLOAT : AAUDIO_FORMAT_PCM_I16);

    AAudioStream *stream = NULL;
    aaudio_result_t res = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (res != AAUDIO_OK || !stream) {
        return -1;
    }
    AAudioStream_requestStart(stream);
    p->stream = stream;
    AEGIS_LOGI("AAudio stream started (%d Hz, %d ch, %s)",
               p->sample_rate, p->channels, p->is_float ? "f32" : "s16");
#else
    (void)p;
#endif
    return 0;
}

void shim_sceAudioOutInit(GuestContext *ctx) {
    ctx->rax = 0;
}

void shim_sceAudioOutOpen(GuestContext *ctx) {
    uint32_t grain = (uint32_t)ctx->rcx;
    uint32_t freq = (uint32_t)ctx->r8;
    uint32_t param = (uint32_t)ctx->r9;

    pthread_mutex_lock(&g_audio_mu);
    int handle = -1;
    for (int i = 0; i < AEGIS_MAX_AUDIO_PORTS; i++) {
        if (!g_ports[i].in_use) {
            AegisAudioPort *p = &g_ports[i];
            memset(p, 0, sizeof(*p));
            p->in_use = 1;
            p->grain = grain ? (int)grain : 256;
            p->sample_rate = freq ? (int)freq : 48000;
            uint32_t fmt = param & 0xFFu;
            p->is_float = (fmt == 2 || fmt == 3 || fmt == 4) ? 1 : 0;
            p->channels = (fmt == 0 || fmt == 2) ? 1 : 2;
            for (int c = 0; c < 8; c++) p->volume[c] = 0x8000;
            open_aaudio_stream(p);
            handle = i + 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_audio_mu);
    ctx->rax = (handle > 0) ? (uint64_t)handle : (uint64_t)-1;
}

void shim_sceAudioOutOutput(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    uint64_t ptr = ctx->rsi;

    if (handle <= 0 || handle > AEGIS_MAX_AUDIO_PORTS) {
        ctx->rax = 0;
        return;
    }
    AegisAudioPort *p = &g_ports[handle - 1];
    if (!p->in_use || ptr == 0 || ptr >= ctx->mem_size) {
        ctx->rax = 0;
        return;
    }
#if defined(__ANDROID__)
    if (p->stream) {
        const void *buf = (const void *)(ctx->mem_base + ptr);
        AAudioStream_write(p->stream, buf, p->grain, 20000000LL);
    }
#endif
    ctx->rax = (uint64_t)p->grain;
}

void shim_sceAudioOutSetVolume(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    uint32_t flag = (uint32_t)ctx->rsi;
    uint64_t vol_ptr = ctx->rdx;
    if (handle > 0 && handle <= AEGIS_MAX_AUDIO_PORTS && vol_ptr && vol_ptr + 32 <= ctx->mem_size) {
        const int32_t *vols = (const int32_t *)(ctx->mem_base + vol_ptr);
        for (int c = 0; c < 8; c++) {
            if (flag & (1u << c)) {
                g_ports[handle - 1].volume[c] = vols[c];
            }
        }
    }
    ctx->rax = 0;
}

void shim_sceAudioOutClose(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    pthread_mutex_lock(&g_audio_mu);
    if (handle > 0 && handle <= AEGIS_MAX_AUDIO_PORTS && g_ports[handle - 1].in_use) {
#if defined(__ANDROID__)
        if (g_ports[handle - 1].stream) {
            AAudioStream_requestStop(g_ports[handle - 1].stream);
            AAudioStream_close(g_ports[handle - 1].stream);
            g_ports[handle - 1].stream = NULL;
        }
#endif
        g_ports[handle - 1].in_use = 0;
    }
    pthread_mutex_unlock(&g_audio_mu);
    ctx->rax = 0;
}
