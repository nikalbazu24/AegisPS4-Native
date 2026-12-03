// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Android NDK AMediaCodec hardware H.264 / HEVC video decoder bridge for
 * PS4 libSceVideodec & libSceVideodec2.
 */

#include "aegis_platform_compat.h"
#include "recomp_runtime.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ANDROID__)
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#endif

#define AEGIS_MAX_VIDEODEC 8

typedef struct AegisVideodecSlot {
    int in_use;
    int codec_type; // 0 = AVC/H.264, 1 = HEVC/H.265
    int width;
    int height;
    uint64_t frames_decoded;
#if defined(__ANDROID__)
    AMediaCodec *codec;
#endif
} AegisVideodecSlot;

static AegisVideodecSlot g_vdec[AEGIS_MAX_VIDEODEC] = {0};
static pthread_mutex_t g_vdec_mu = PTHREAD_MUTEX_INITIALIZER;

static int open_mediacodec_decoder(AegisVideodecSlot *slot) {
#if defined(__ANDROID__)
    const char *mime = (slot->codec_type == 1) ? "video/hevc" : "video/avc";
    AMediaCodec *codec = AMediaCodec_createDecoderByType(mime);
    if (!codec) {
        AEGIS_LOGW("AMediaCodec_createDecoderByType(%s) failed", mime);
        return -1;
    }
    AMediaFormat *fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, slot->width > 0 ? slot->width : 1920);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, slot->height > 0 ? slot->height : 1080);
    // COLOR_FormatYUV420Flexible (0x7F420888) for NV12 CPU readback
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, 0x7F420888);

    media_status_t st = AMediaCodec_configure(codec, fmt, NULL, NULL, 0);
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK) {
        AEGIS_LOGW("AMediaCodec_configure(%s) failed: %d", mime, (int)st);
        AMediaCodec_delete(codec);
        return -1;
    }
    if (AMediaCodec_start(codec) != AMEDIA_OK) {
        AMediaCodec_delete(codec);
        return -1;
    }
    slot->codec = codec;
    AEGIS_LOGI("AMediaCodec hardware decoder started (%s %dx%d)", mime, slot->width, slot->height);
#else
    (void)slot;
#endif
    return 0;
}

void shim_sceVideodecQueryResourceInfo(GuestContext *ctx) {
    uint64_t out_ptr = ctx->rsi;
    if (out_ptr && out_ptr + 24 <= ctx->mem_size) {
        uint64_t *out = (uint64_t *)(ctx->mem_base + out_ptr);
        out[0] = 24;
        out[1] = 16 * 1024 * 1024; // 16 MB workspace requirement
        out[2] = 0;
    }
    ctx->rax = 0;
}

void shim_sceVideodecCreateDecoder(GuestContext *ctx) {
    uint64_t cfg_ptr = ctx->rdi;
    uint64_t handle_out = ctx->rdx;

    int codec_type = 0;
    int width = 1920;
    int height = 1080;
    if (cfg_ptr && cfg_ptr + 24 <= ctx->mem_size) {
        const uint32_t *cfg = (const uint32_t *)(ctx->mem_base + cfg_ptr);
        if (cfg[2] == 1) codec_type = 1;
        if (cfg[3] >= 64 && cfg[3] <= 3840) width = (int)cfg[3];
        if (cfg[4] >= 64 && cfg[4] <= 2160) height = (int)cfg[4];
    }

    pthread_mutex_lock(&g_vdec_mu);
    int id = -1;
    for (int i = 0; i < AEGIS_MAX_VIDEODEC; i++) {
        if (!g_vdec[i].in_use) {
            memset(&g_vdec[i], 0, sizeof(g_vdec[i]));
            g_vdec[i].in_use = 1;
            g_vdec[i].codec_type = codec_type;
            g_vdec[i].width = width;
            g_vdec[i].height = height;
            open_mediacodec_decoder(&g_vdec[i]);
            id = i + 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_vdec_mu);

    if (id > 0 && handle_out && handle_out + 8 <= ctx->mem_size) {
        uint64_t h = 0x5644454300000000ULL | (uint64_t)id;
        memcpy(ctx->mem_base + handle_out, &h, 8);
        ctx->rax = 0;
    } else {
        ctx->rax = (uint64_t)-1;
    }
}

void shim_sceVideodecDecode(GuestContext *ctx) {
    uint64_t handle = ctx->rdi;
    uint64_t au_info_ptr = ctx->rsi;
    uint64_t fb_ptr = ctx->rdx;
    uint64_t fb_size = ctx->rcx;

    int idx = (int)(handle & 0xFFu) - 1;
    if (idx < 0 || idx >= AEGIS_MAX_VIDEODEC || !g_vdec[idx].in_use) {
        ctx->rax = 0;
        return;
    }

#if defined(__ANDROID__)
    AegisVideodecSlot *slot = &g_vdec[idx];
    if (slot->codec && au_info_ptr && au_info_ptr + 16 <= ctx->mem_size) {
        uint64_t au_addr = 0;
        uint64_t au_size = 0;
        memcpy(&au_addr, ctx->mem_base + au_info_ptr, 8);
        memcpy(&au_size, ctx->mem_base + au_info_ptr + 8, 8);
        if (au_addr && au_size > 0 && au_addr + au_size <= ctx->mem_size) {
            ssize_t in_idx = AMediaCodec_dequeueInputBuffer(slot->codec, 5000);
            if (in_idx >= 0) {
                size_t buf_cap = 0;
                uint8_t *in_buf = AMediaCodec_getInputBuffer(slot->codec, (size_t)in_idx, &buf_cap);
                if (in_buf && buf_cap > 0) {
                    size_t copy_n = au_size < buf_cap ? (size_t)au_size : buf_cap;
                    memcpy(in_buf, ctx->mem_base + au_addr, copy_n);
                    AMediaCodec_queueInputBuffer(slot->codec, (size_t)in_idx, 0, copy_n, 0, 0);
                }
            }
            AMediaCodecBufferInfo out_info;
            ssize_t out_idx = AMediaCodec_dequeueOutputBuffer(slot->codec, &out_info, 5000);
            if (out_idx >= 0) {
                size_t out_cap = 0;
                uint8_t *out_buf = AMediaCodec_getOutputBuffer(slot->codec, (size_t)out_idx, &out_cap);
                if (out_buf && fb_ptr && fb_size > 0 && fb_ptr + fb_size <= ctx->mem_size) {
                    size_t n = (size_t)out_info.size < fb_size ? (size_t)out_info.size : (size_t)fb_size;
                    memcpy(ctx->mem_base + fb_ptr, out_buf + out_info.offset, n);
                    slot->frames_decoded++;
                }
                AMediaCodec_releaseOutputBuffer(slot->codec, (size_t)out_idx, false);
            }
        }
    }
#else
    (void)au_info_ptr;
    (void)fb_ptr;
    (void)fb_size;
#endif
    ctx->rax = 0;
}

void shim_sceVideodecFlush(GuestContext *ctx) {
    uint64_t handle = ctx->rdi;
    int idx = (int)(handle & 0xFFu) - 1;
#if defined(__ANDROID__)
    if (idx >= 0 && idx < AEGIS_MAX_VIDEODEC && g_vdec[idx].in_use && g_vdec[idx].codec) {
        AMediaCodec_flush(g_vdec[idx].codec);
    }
#else
    (void)idx;
#endif
    ctx->rax = 0;
}

void shim_sceVideodecDeleteDecoder(GuestContext *ctx) {
    uint64_t handle = ctx->rdi;
    int idx = (int)(handle & 0xFFu) - 1;
    pthread_mutex_lock(&g_vdec_mu);
    if (idx >= 0 && idx < AEGIS_MAX_VIDEODEC && g_vdec[idx].in_use) {
#if defined(__ANDROID__)
        if (g_vdec[idx].codec) {
            AMediaCodec_stop(g_vdec[idx].codec);
            AMediaCodec_delete(g_vdec[idx].codec);
            g_vdec[idx].codec = NULL;
        }
#endif
        g_vdec[idx].in_use = 0;
    }
    pthread_mutex_unlock(&g_vdec_mu);
    ctx->rax = 0;
}

// libSceVideodec2 aliases
void shim_sceVideodec2QueryComputeMemoryInfo(GuestContext *ctx) { shim_sceVideodecQueryResourceInfo(ctx); }
void shim_sceVideodec2CreateDecoder(GuestContext *ctx)          { shim_sceVideodecCreateDecoder(ctx); }
void shim_sceVideodec2Decode(GuestContext *ctx)                 { shim_sceVideodecDecode(ctx); }
void shim_sceVideodec2Flush(GuestContext *ctx)                  { shim_sceVideodecFlush(ctx); }
void shim_sceVideodec2DeleteDecoder(GuestContext *ctx)          { shim_sceVideodecDeleteDecoder(ctx); }
