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

#define AEGIS_MAX_AUDIO_PORTS 16
#define AEGIS_AUDIO_MIX_MAX_FRAMES 4096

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

static inline int16_t clamp_s16(float v) {
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)v;
}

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
    AAudioStreamBuilder_setChannelCount(builder, p->channels == 1 ? 1 : 2);
    AAudioStreamBuilder_setFormat(builder, p->is_float ? AAUDIO_FORMAT_PCM_FLOAT : AAUDIO_FORMAT_PCM_I16);

    AAudioStream *stream = NULL;
    aaudio_result_t res = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (res != AAUDIO_OK || !stream) {
        return -1;
    }
    AAudioStream_requestStart(stream);
    p->stream = stream;
    AEGIS_LOGI("AAudio stream started (%d Hz, guest %dch -> out %dch, %s)",
               p->sample_rate, p->channels, p->channels == 1 ? 1 : 2,
               p->is_float ? "f32" : "s16");
#else
    (void)p;
#endif
    return 0;
}

static int32_t output_audio_port(GuestContext *ctx, int32_t handle, uint64_t ptr) {
    if (handle <= 0 || handle > AEGIS_MAX_AUDIO_PORTS) {
        return 0;
    }
    AegisAudioPort *p = &g_ports[handle - 1];
    if (!p->in_use || ptr == 0 || ptr >= ctx->mem_size) {
        return 0;
    }
#if defined(__ANDROID__)
    if (p->stream) {
        const int frames = p->grain > AEGIS_AUDIO_MIX_MAX_FRAMES ? AEGIS_AUDIO_MIX_MAX_FRAMES : p->grain;
        const size_t sample_sz = p->is_float ? sizeof(float) : sizeof(int16_t);
        const size_t needed = (size_t)frames * (size_t)p->channels * sample_sz;
        if (ptr + needed > ctx->mem_size) {
            return 0;
        }
        const float vl = (float)p->volume[0] / 32768.0f;
        const float vr = (float)p->volume[1] / 32768.0f;

        if (p->is_float) {
            const float *src = (const float *)(ctx->mem_base + ptr);
            float out_buf[AEGIS_AUDIO_MIX_MAX_FRAMES * 2];
            if (p->channels == 1) {
                for (int i = 0; i < frames; i++) out_buf[i] = src[i] * vl;
                AAudioStream_write(p->stream, out_buf, frames, 20000000LL);
            } else if (p->channels == 2) {
                for (int i = 0; i < frames; i++) {
                    out_buf[i * 2]     = src[i * 2] * vl;
                    out_buf[i * 2 + 1] = src[i * 2 + 1] * vr;
                }
                AAudioStream_write(p->stream, out_buf, frames, 20000000LL);
            } else {
                // Downmix 5.1 / 7.1 surround (FL, FR, FC, LFE, BL, BR, SL, SR) -> stereo
                for (int i = 0; i < frames; i++) {
                    const float *f = src + (size_t)i * (size_t)p->channels;
                    float c = p->channels > 2 ? f[2] * 0.707f : 0.0f;
                    float bl = p->channels > 4 ? f[4] * 0.5f : 0.0f;
                    float br = p->channels > 5 ? f[5] * 0.5f : 0.0f;
                    float sl = p->channels > 6 ? f[6] * 0.5f : 0.0f;
                    float sr = p->channels > 7 ? f[7] * 0.5f : 0.0f;
                    out_buf[i * 2]     = (f[0] + c + bl + sl) * vl;
                    out_buf[i * 2 + 1] = (f[1] + c + br + sr) * vr;
                }
                AAudioStream_write(p->stream, out_buf, frames, 20000000LL);
            }
        } else {
            const int16_t *src = (const int16_t *)(ctx->mem_base + ptr);
            int16_t out_buf[AEGIS_AUDIO_MIX_MAX_FRAMES * 2];
            if (p->channels == 1) {
                for (int i = 0; i < frames; i++) out_buf[i] = clamp_s16((float)src[i] * vl);
                AAudioStream_write(p->stream, out_buf, frames, 20000000LL);
            } else if (p->channels == 2) {
                for (int i = 0; i < frames; i++) {
                    out_buf[i * 2]     = clamp_s16((float)src[i * 2] * vl);
                    out_buf[i * 2 + 1] = clamp_s16((float)src[i * 2 + 1] * vr);
                }
                AAudioStream_write(p->stream, out_buf, frames, 20000000LL);
            } else {
                for (int i = 0; i < frames; i++) {
                    const int16_t *f = src + (size_t)i * (size_t)p->channels;
                    float c = p->channels > 2 ? (float)f[2] * 0.707f : 0.0f;
                    float bl = p->channels > 4 ? (float)f[4] * 0.5f : 0.0f;
                    float br = p->channels > 5 ? (float)f[5] * 0.5f : 0.0f;
                    float sl = p->channels > 6 ? (float)f[6] * 0.5f : 0.0f;
                    float sr = p->channels > 7 ? (float)f[7] * 0.5f : 0.0f;
                    out_buf[i * 2]     = clamp_s16(((float)f[0] + c + bl + sl) * vl);
                    out_buf[i * 2 + 1] = clamp_s16(((float)f[1] + c + br + sr) * vr);
                }
                AAudioStream_write(p->stream, out_buf, frames, 20000000LL);
            }
        }
    }
#endif
    return p->grain;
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
            switch (fmt) {
            case 0: p->channels = 1; p->is_float = 0; break; // S16 Mono
            case 1: p->channels = 2; p->is_float = 0; break; // S16 Stereo
            case 2: p->channels = 8; p->is_float = 0; break; // S16 8ch
            case 3: p->channels = 1; p->is_float = 1; break; // Float Mono
            case 4: p->channels = 2; p->is_float = 1; break; // Float Stereo
            case 5: p->channels = 8; p->is_float = 1; break; // Float 8ch
            default: p->channels = 2; p->is_float = 0; break;
            }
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
    ctx->rax = (uint64_t)output_audio_port(ctx, handle, ptr);
}

void shim_sceAudioOutOutputs(GuestContext *ctx) {
    uint64_t param_ptr = ctx->rdi;
    uint32_t num = (uint32_t)ctx->rsi;
    if (!param_ptr || num == 0 || num > AEGIS_MAX_AUDIO_PORTS ||
        param_ptr + (uint64_t)num * 16u > ctx->mem_size) {
        ctx->rax = 0;
        return;
    }
    const uint8_t *base = ctx->mem_base + param_ptr;
    for (uint32_t i = 0; i < num; i++) {
        int32_t handle = 0;
        uint64_t ptr = 0;
        memcpy(&handle, base + i * 16u, 4);
        memcpy(&ptr, base + i * 16u + 8u, 8);
        output_audio_port(ctx, handle, ptr);
    }
    ctx->rax = 0;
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
