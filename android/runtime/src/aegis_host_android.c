// SPDX-License-Identifier: GPL-2.0-or-later

#include "aegis_platform_compat.h"
#include "recomp_runtime.h"
#include "aegis_game_manifest.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static _Atomic int g_pro_mode = 0;
static _Atomic int g_upscale = 0;
static _Atomic int g_hud = 1;
static _Atomic int g_ui_lang = 1; // Orbis EN_US default

void ps4_host_settings_init(void) {
    const char *pro = getenv("PS4_PRO_MODE");
    if (pro && atoi(pro) != 0) {
        atomic_store(&g_pro_mode, 1);
    }
}

int ps4_host_setting_pro_mode(void) { return atomic_load(&g_pro_mode); }
int ps4_host_setting_upscale(void) { return atomic_load(&g_upscale); }
int ps4_host_setting_hud(void) { return atomic_load(&g_hud); }
int ps4_host_ui_language(void) { return atomic_load(&g_ui_lang); }

int ps4_host_choose_language(const int *offered, int count, int fallback) {
    (void)offered;
    (void)count;
    return fallback >= 0 ? fallback : atomic_load(&g_ui_lang);
}

void ps4_host_settings_show(void *ns_window, void (*closed)(void)) {
    (void)ns_window;
    if (closed) {
        closed();
    }
}

bool ps4_host_settings_available(void) { return false; }

void ps4_host_run_main_loop(void) {
    while (aegis_is_game_running()) {
        usleep(16000);
    }
}

// ---- POSIX / Darwin runtime bridges for Linux & Android ----

int pthread_cond_timedwait_relative_np(
    pthread_cond_t *cond,
    pthread_mutex_t *mutex,
    const struct timespec *reltime
) {
    if (!reltime) {
        return pthread_cond_wait(cond, mutex);
    }
    struct timespec abs_ts;
    clock_gettime(CLOCK_REALTIME, &abs_ts);
    abs_ts.tv_sec += reltime->tv_sec;
    abs_ts.tv_nsec += reltime->tv_nsec;
    if (abs_ts.tv_nsec >= 1000000000L) {
        abs_ts.tv_sec += abs_ts.tv_nsec / 1000000000L;
        abs_ts.tv_nsec %= 1000000000L;
    }
    return pthread_cond_timedwait(cond, mutex, &abs_ts);
}

uint64_t clock_gettime_nsec_np(clockid_t clk_id) {
    struct timespec ts;
    clock_gettime(clk_id, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint32_t pthread_mach_thread_np(pthread_t thread) {
    (void)thread;
    return 0;
}

void uuid_generate(unsigned char out[16]) {
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, out, 16);
        close(fd);
        if (n == 16) {
            out[6] = (unsigned char)((out[6] & 0x0F) | 0x40);
            out[8] = (unsigned char)((out[8] & 0x3F) | 0x80);
            return;
        }
    }
    uint64_t t = mach_absolute_time();
    memcpy(out, &t, 8);
    t ^= 0x9E3779B97F4A7C15ULL;
    memcpy(out + 8, &t, 8);
    out[6] = (unsigned char)((out[6] & 0x0F) | 0x40);
    out[8] = (unsigned char)((out[8] & 0x3F) | 0x80);
}

int kqueue(void) {
    errno = ENOSYS;
    return -1;
}

#if defined(__ANDROID__)
__attribute__((weak)) int backtrace(void **buffer, int size) {
    (void)buffer;
    (void)size;
    return 0;
}

__attribute__((weak)) void backtrace_symbols_fd(void *const *buffer, int size, int fd) {
    (void)buffer;
    (void)size;
    (void)fd;
}
#endif

// ---- Weak subsystem hooks overridden as additional modules are enabled ----

__attribute__((weak)) void ps4_stall_watchdog_note_present(void) {}
__attribute__((weak)) void ps4_stall_watchdog_arm(void) {}
__attribute__((weak)) void ps4_keyboard_destroy(void) {}
__attribute__((weak)) void ps4_gnmdriver_destroy(void) {}
__attribute__((weak)) void ps4_ajm_destroy(void) {}
__attribute__((weak)) void ps4_videoout_destroy(void) {}
__attribute__((weak)) void ps4_equeue_destroy(void) {}
__attribute__((weak)) void ps4_direct_mem_destroy(void) {}
__attribute__((weak)) void ps4_sync_destroy(void) {}
__attribute__((weak)) void ps4_vfs_destroy(void) {}
__attribute__((weak)) void ps4_aio_destroy(void) {}
__attribute__((weak)) void ps4_metal_screen_destroy(void) {}

__attribute__((weak)) void ps4_metal_screen_set_guest_flip_rate(int rate) { (void)rate; }
__attribute__((weak)) void ps4_metal_screen_set_guest_flip_mode(int mode) { (void)mode; }
__attribute__((weak)) void ps4_metal_screen_set_gamma(float r, float g, float b) { (void)r; (void)g; (void)b; }
__attribute__((weak)) void ps4_metal_screen_set_hold_depth(int depth) { (void)depth; }

__attribute__((weak)) int ps4_fiber_threads_mode(void) { return 0; }
__attribute__((weak)) pthread_t ps4_fiber_endpoint_host_thread(GuestContext *ctx) {
    (void)ctx;
    return pthread_self();
}

__attribute__((weak)) int ps4_music_player_is_bgm_playing(void) { return 0; }
__attribute__((weak)) void ps4_np_manager_notify_user_event(int ev, int user_id) { (void)ev; (void)user_id; }

__attribute__((weak)) void ps4_gnm_on_flip(uint32_t handle, int32_t buf_index) { (void)handle; (void)buf_index; }
__attribute__((weak)) int ps4_gnm_metal_present(uint64_t addr, uint32_t w, uint32_t h, uint32_t pitch, uint32_t fmt) {
    (void)addr; (void)w; (void)h; (void)pitch; (void)fmt;
    return -1;
}
__attribute__((weak)) int ps4_gnm_read_display_cpu(uint64_t addr, void *dst, size_t size) {
    (void)addr; (void)dst; (void)size;
    return -1;
}

__attribute__((weak)) int ps4_net_object_kind(int fd) { (void)fd; return 0; }
__attribute__((weak)) int ps4_net_kernel_owns(int fd) { (void)fd; return 0; }
__attribute__((weak)) ssize_t ps4_net_kernel_read(int fd, void *buf, size_t len) { (void)fd; (void)buf; (void)len; errno = EBADF; return -1; }
__attribute__((weak)) ssize_t ps4_net_kernel_write(int fd, const void *buf, size_t len) { (void)fd; (void)buf; (void)len; errno = EBADF; return -1; }
__attribute__((weak)) int ps4_net_kernel_close(int fd) { (void)fd; errno = EBADF; return -1; }
__attribute__((weak)) int ps4_net_kernel_fcntl(int fd, int cmd, uint64_t arg) { (void)fd; (void)cmd; (void)arg; errno = EBADF; return -1; }

__attribute__((weak)) void recomp_guest_setjmp(void) {}
__attribute__((weak)) void recomp_guest_do_longjmp(GuestContext *ctx, const GuestJmpRecord *rec, int val) {
    (void)ctx; (void)rec; (void)val;
    abort();
}
