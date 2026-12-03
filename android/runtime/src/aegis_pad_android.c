// SPDX-License-Identifier: GPL-2.0-or-later

#include "aegis_platform_compat.h"
#include "recomp_runtime.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

typedef struct AegisPadLiveState {
    uint32_t buttons;
    uint8_t left_x;
    uint8_t left_y;
    uint8_t right_x;
    uint8_t right_y;
    uint8_t l2;
    uint8_t r2;
    uint8_t touch_down;
    uint16_t touch_x; // 0..1919 (PS4 DualShock 4 touchpad space)
    uint16_t touch_y; // 0..942
    uint8_t touch_id;
    float gyro[3];
    float accel[3];
} AegisPadLiveState;

static AegisPadLiveState g_pad_state = {
    .left_x = 128,
    .left_y = 128,
    .right_x = 128,
    .right_y = 128,
    .accel = { 0.0f, 1.0f, 0.0f },
};
static pthread_mutex_t g_pad_mu = PTHREAD_MUTEX_INITIALIZER;

// Standard Orbis ScePadData binary layout (96 bytes).
typedef struct __attribute__((packed)) ScePadTouch {
    uint16_t x;
    uint16_t y;
    uint8_t id;
    uint8_t reserved[3];
} ScePadTouch;

typedef struct __attribute__((packed)) ScePadTouchData {
    uint8_t touch_num;
    uint8_t reserved[3];
    uint32_t reserved1;
    ScePadTouch touch[2];
} ScePadTouchData;

typedef struct __attribute__((packed)) ScePadData {
    uint32_t buttons;
    uint8_t left_stick_x;
    uint8_t left_stick_y;
    uint8_t right_stick_x;
    uint8_t right_stick_y;
    uint8_t l2;
    uint8_t r2;
    uint8_t pad0[2];
    float quat[4];
    float angular_vel[3];
    float acceleration[3];
    ScePadTouchData touch_data;
    uint8_t connected;
    uint8_t pad1[3];
    uint64_t timestamp;
    uint8_t ext_unit[16];
    uint8_t connected_count;
    uint8_t pad2[2];
    uint8_t device_unique_len;
    uint8_t device_unique[12];
} ScePadData;

void aegis_pad_update_sticks_buttons(
    uint32_t buttons,
    uint8_t lx, uint8_t ly,
    uint8_t rx, uint8_t ry,
    uint8_t l2, uint8_t r2
) {
    pthread_mutex_lock(&g_pad_mu);
    g_pad_state.buttons = buttons;
    g_pad_state.left_x = lx;
    g_pad_state.left_y = ly;
    g_pad_state.right_x = rx;
    g_pad_state.right_y = ry;
    g_pad_state.l2 = l2;
    g_pad_state.r2 = r2;
    pthread_mutex_unlock(&g_pad_mu);
}

void aegis_pad_update_touchpad(int down, int tx, int ty, uint32_t extra_button_mask) {
    pthread_mutex_lock(&g_pad_mu);
    if (down && !g_pad_state.touch_down) {
        g_pad_state.touch_id = (uint8_t)((g_pad_state.touch_id + 1) & 0x7F);
    }
    g_pad_state.touch_down = down ? 1 : 0;
    if (tx < 0) tx = 0;
    if (tx > 1919) tx = 1919;
    if (ty < 0) ty = 0;
    if (ty > 942) ty = 942;
    g_pad_state.touch_x = (uint16_t)tx;
    g_pad_state.touch_y = (uint16_t)ty;
    // Merge Touchpad Click (0x100000) / Options (0x8) from AYN Thor bottom companion screen.
    g_pad_state.buttons = (g_pad_state.buttons & ~0x00100008u) | (extra_button_mask & 0x00100008u);
    pthread_mutex_unlock(&g_pad_mu);
}

static void fill_sce_pad_data(ScePadData *out) {
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_pad_mu);
    out->buttons = g_pad_state.buttons;
    out->left_stick_x = g_pad_state.left_x;
    out->left_stick_y = g_pad_state.left_y;
    out->right_stick_x = g_pad_state.right_x;
    out->right_stick_y = g_pad_state.right_y;
    out->l2 = g_pad_state.l2;
    out->r2 = g_pad_state.r2;
    out->quat[3] = 1.0f;
    memcpy(out->angular_vel, g_pad_state.gyro, sizeof(out->angular_vel));
    memcpy(out->acceleration, g_pad_state.accel, sizeof(out->acceleration));
    if (g_pad_state.touch_down) {
        out->touch_data.touch_num = 1;
        out->touch_data.touch[0].x = g_pad_state.touch_x;
        out->touch_data.touch[0].y = g_pad_state.touch_y;
        out->touch_data.touch[0].id = g_pad_state.touch_id;
    }
    pthread_mutex_unlock(&g_pad_mu);
    out->connected = 1;
    out->connected_count = 1;
    out->timestamp = mach_absolute_time() / 1000ULL;
}

void shim_scePadInit(GuestContext *ctx) { ctx->rax = 0; }
void shim_scePadOpen(GuestContext *ctx) { ctx->rax = 1; }
void shim_scePadClose(GuestContext *ctx) { ctx->rax = 0; }

void shim_scePadReadState(GuestContext *ctx) {
    uint64_t data_ptr = ctx->rsi;
    if (data_ptr && data_ptr + sizeof(ScePadData) <= ctx->mem_size) {
        fill_sce_pad_data((ScePadData *)(ctx->mem_base + data_ptr));
    }
    ctx->rax = 0;
}

void shim_scePadRead(GuestContext *ctx) {
    uint64_t data_ptr = ctx->rsi;
    int32_t count = (int32_t)ctx->rdx;
    if (count > 0 && data_ptr && data_ptr + sizeof(ScePadData) <= ctx->mem_size) {
        fill_sce_pad_data((ScePadData *)(ctx->mem_base + data_ptr));
        ctx->rax = 1;
        return;
    }
    ctx->rax = 0;
}

void shim_scePadSetVibration(GuestContext *ctx) { ctx->rax = 0; }
void shim_scePadSetLightBar(GuestContext *ctx) { ctx->rax = 0; }
void shim_scePadResetLightBar(GuestContext *ctx) { ctx->rax = 0; }
