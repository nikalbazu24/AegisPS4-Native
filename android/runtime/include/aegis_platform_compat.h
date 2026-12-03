// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_PLATFORM_COMPAT_H
#define AEGIS_PLATFORM_COMPAT_H

#if !defined(__APPLE__)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>

#ifndef CLOCK_UPTIME_RAW
#define CLOCK_UPTIME_RAW CLOCK_MONOTONIC
#endif

#ifdef __cplusplus
#ifndef _Thread_local
#define _Thread_local thread_local
#endif
extern "C" uint64_t clock_gettime_nsec_np(clockid_t clk_id);
#else
uint64_t clock_gettime_nsec_np(clockid_t clk_id);
#endif

// Avoid colliding with glibc's legacy int sigreturn(struct sigcontext *) declaration.
#define sigreturn ps4_guest_sigreturn

// Upstream macOS code passes 1024-byte buffers (macOS PATH_MAX) to realpath(), whereas
// Linux/Android PATH_MAX is 4096 and _FORTIFY_SOURCE aborts on < PATH_MAX buffers.
static inline char *aegis_safe_realpath(const char *path, char *resolved_path) {
    char *tmp = realpath(path, NULL);
    if (!tmp) return NULL;
    if (!resolved_path) return tmp;
    size_t len = strlen(tmp);
    if (len >= 1024) len = 1023;
    memcpy(resolved_path, tmp, len);
    resolved_path[len] = '\0';
    free(tmp);
    return resolved_path;
}
#define realpath(p, r) aegis_safe_realpath((p), (r))

typedef struct mach_timebase_info {
    uint32_t numer;
    uint32_t denom;
} mach_timebase_info_data_t;

static inline int mach_timebase_info(mach_timebase_info_data_t *info) {
    if (info) {
        info->numer = 1;
        info->denom = 1;
    }
    return 0;
}

static inline uint64_t mach_absolute_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static inline int aegis_pthread_threadid_np(uintptr_t thread, uint64_t *thread_id) {
    (void)thread;
    if (thread_id) {
        *thread_id = (uint64_t)syscall(SYS_gettid);
    }
    return 0;
}
#define pthread_threadid_np(th, out_tid) aegis_pthread_threadid_np((uintptr_t)(th), (out_tid))

static inline int pthread_main_np(void) {
    return (pid_t)syscall(SYS_gettid) == getpid() ? 1 : 0;
}

static inline int aegis_pthread_setname_1(const char *name) {
    char trunc[16];
    size_t n = 0;
    if (name) {
        while (n < 15 && name[n]) {
            trunc[n] = name[n];
            n++;
        }
    }
    trunc[n] = '\0';
    return pthread_setname_np(pthread_self(), trunc);
}

static inline int aegis_pthread_setname_2(pthread_t th, const char *name) {
    char trunc[16];
    size_t n = 0;
    if (name) {
        while (n < 15 && name[n]) {
            trunc[n] = name[n];
            n++;
        }
    }
    trunc[n] = '\0';
    return pthread_setname_np(th, trunc);
}

#define AEGIS_PTHREAD_SETNAME_PICK(_1, _2, NAME, ...) NAME
#define pthread_setname_np(...) \
    AEGIS_PTHREAD_SETNAME_PICK(__VA_ARGS__, aegis_pthread_setname_2, aegis_pthread_setname_1)(__VA_ARGS__)

#ifndef st_atimespec
#define st_atimespec st_atim
#endif
#ifndef st_mtimespec
#define st_mtimespec st_mtim
#endif
#ifndef st_ctimespec
#define st_ctimespec st_ctim
#endif

#if defined(__ANDROID__)
// Bionic <sys/stat.h> defines st_*time_nsec as macros, which collides with OrbisStat fields.
#undef st_atime_nsec
#undef st_mtime_nsec
#undef st_ctime_nsec

#ifndef PTHREAD_CANCEL_ENABLE
#define PTHREAD_CANCEL_ENABLE  0
#define PTHREAD_CANCEL_DISABLE 1
#endif
static inline int pthread_setcancelstate(int state, int *oldstate) {
    (void)state;
    if (oldstate) *oldstate = PTHREAD_CANCEL_ENABLE;
    return 0;
}
static inline void pthread_testcancel(void) {}
#endif

#ifndef MAP_JIT
#define MAP_JIT 0
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#define AEGIS_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "AegisPS4Native", __VA_ARGS__)
#define AEGIS_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "AegisPS4Native", __VA_ARGS__)
#define AEGIS_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "AegisPS4Native", __VA_ARGS__)
#else
#include <stdio.h>
#define AEGIS_LOGI(...) do { fprintf(stdout, "[aegis-native] " __VA_ARGS__); fprintf(stdout, "\n"); fflush(stdout); } while (0)
#define AEGIS_LOGW(...) do { fprintf(stderr, "[aegis-native][WARN] " __VA_ARGS__); fprintf(stderr, "\n"); fflush(stderr); } while (0)
#define AEGIS_LOGE(...) do { fprintf(stderr, "[aegis-native][ERR] " __VA_ARGS__); fprintf(stderr, "\n"); fflush(stderr); } while (0)
#endif

#endif // !__APPLE__
#endif // AEGIS_PLATFORM_COMPAT_H
