// SPDX-License-Identifier: GPL-2.0-or-later

#include "aegis_platform_compat.h"
#include "aegis_game_manifest.h"

#include "ps4_vfs.h"
#include "ps4_sysmodule.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern void ps4_signal_set_sigintr_addr(uint64_t addr) __attribute__((weak));

static _Atomic int g_game_running = 0;
static _Atomic int g_stop_requested = 0;
static void *g_loaded_dl_handle = NULL;
static pthread_mutex_t g_loader_mu = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    char build_dir[1024];
    char app_dir[1024];
    char prog_name[256];
    aegis_log_callback_t log_cb;
    void *log_user;
    int exit_code;
} AegisGuestLaunchArgs;

static void loader_log(aegis_log_callback_t cb, void *user, const char *msg) {
    AEGIS_LOGI("%s", msg);
    if (cb) {
        cb(msg, user);
    }
}

#if defined(__ANDROID__)
typedef struct AegisStdioTap {
    int pipe_r;
    int pipe_w;
    int saved_stdout;
    int saved_stderr;
    pthread_t reader;
    int active;
    aegis_log_callback_t cb;
    void *user;
} AegisStdioTap;

static void *stdio_tap_thread(void *raw) {
    AegisStdioTap *tap = (AegisStdioTap *)raw;
    char buf[512];
    char line[512];
    size_t line_len = 0;
    for (;;) {
        ssize_t n = read(tap->pipe_r, buf, sizeof(buf));
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n' || line_len >= sizeof(line) - 1) {
                line[line_len] = '\0';
                if (line_len > 0) {
                    loader_log(tap->cb, tap->user, line);
                }
                line_len = 0;
            } else if (c != '\r') {
                line[line_len++] = c;
            }
        }
    }
    if (line_len > 0) {
        line[line_len] = '\0';
        loader_log(tap->cb, tap->user, line);
    }
    return NULL;
}

static void stdio_tap_start(AegisStdioTap *tap, aegis_log_callback_t cb, void *user) {
    memset(tap, 0, sizeof(*tap));
    int fds[2];
    if (pipe(fds) != 0) return;
    tap->pipe_r = fds[0];
    tap->pipe_w = fds[1];
    tap->saved_stdout = dup(STDOUT_FILENO);
    tap->saved_stderr = dup(STDERR_FILENO);
    tap->cb = cb;
    tap->user = user;
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    dup2(tap->pipe_w, STDOUT_FILENO);
    dup2(tap->pipe_w, STDERR_FILENO);
    if (pthread_create(&tap->reader, NULL, stdio_tap_thread, tap) == 0) {
        tap->active = 1;
    }
}

static void stdio_tap_stop(AegisStdioTap *tap) {
    if (!tap->active) return;
    fflush(stdout);
    fflush(stderr);
    if (tap->saved_stdout >= 0) {
        dup2(tap->saved_stdout, STDOUT_FILENO);
        close(tap->saved_stdout);
    }
    if (tap->saved_stderr >= 0) {
        dup2(tap->saved_stderr, STDERR_FILENO);
        close(tap->saved_stderr);
    }
    close(tap->pipe_w);
    pthread_join(tap->reader, NULL);
    close(tap->pipe_r);
    tap->active = 0;
}
#endif

void aegis_request_stop_game(void) {
    atomic_store(&g_stop_requested, 1);
}

int aegis_is_game_running(void) {
    return atomic_load(&g_game_running);
}

static void *guest_bootstrap_thread(void *raw) {
    AegisGuestLaunchArgs *args = (AegisGuestLaunchArgs *)raw;
    char so_path[1280];
    char img_path[1280];
    char line[512];

#if defined(__ANDROID__)
    AegisStdioTap stdio_tap;
    stdio_tap_start(&stdio_tap, args->log_cb, args->log_user);
#endif

    snprintf(so_path, sizeof(so_path), "%s/libps4_game.so", args->build_dir);
    snprintf(img_path, sizeof(img_path), "%s/guest_image.bin", args->build_dir);

    snprintf(line, sizeof(line), "Loading recompiled ARM64 library: %s", so_path);
    loader_log(args->log_cb, args->log_user, line);

    void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        snprintf(line, sizeof(line), "dlopen(%s) failed: %s", so_path, dlerror());
        loader_log(args->log_cb, args->log_user, line);
        args->exit_code = -2;
        goto done;
    }

    pthread_mutex_lock(&g_loader_mu);
    g_loaded_dl_handle = handle;
    pthread_mutex_unlock(&g_loader_mu);

    const AegisGameManifest *manifest = (const AegisGameManifest *)dlsym(handle, "aegis_game_manifest");
    if (!manifest) {
        snprintf(line, sizeof(line), "Missing aegis_game_manifest symbol: %s", dlerror());
        loader_log(args->log_cb, args->log_user, line);
        args->exit_code = -3;
        goto done;
    }

    if (manifest->magic != AEGIS_MANIFEST_MAGIC || manifest->abi_version != AEGIS_MANIFEST_ABI) {
        snprintf(line, sizeof(line), "Manifest ABI mismatch (magic=0x%x abi=%u)",
                 manifest->magic, manifest->abi_version);
        loader_log(args->log_cb, args->log_user, line);
        args->exit_code = -4;
        goto done;
    }

    snprintf(line, sizeof(line),
             "Manifest verified: entry=%s (0x%llx) funcs=%llu tls=%llu modules=%llu",
             manifest->entry_name ? manifest->entry_name : "_start",
             (unsigned long long)manifest->entry_addr,
             (unsigned long long)manifest->fn_count,
             (unsigned long long)manifest->tls_count,
             (unsigned long long)manifest->module_count);
    loader_log(args->log_cb, args->log_user, line);

    const char *vfs_dir = (args->app_dir[0] != '\0') ? args->app_dir : args->build_dir;
    ps4_vfs_init(vfs_dir, true);

    // 1. Register all recompiled functions into the runtime dispatch table.
    for (uint64_t i = 0; i < manifest->fn_count; i++) {
        recomp_register_fn(manifest->fn_table[i].guest_addr,
                           (recomp_fn_t)manifest->fn_table[i].host_fn);
    }

    // 2. Register exception resume points.
    for (uint64_t i = 0; i < manifest->resume_chunk_count; i++) {
        if (manifest->resume_chunks && manifest->resume_chunks[i]) {
            recomp_register_resume_points(manifest->resume_chunks[i]);
        }
    }

    // 3. Register unresolved import metadata.
    for (uint64_t i = 0; i < manifest->unresolved_count; i++) {
        const AegisUnresolvedEntry *u = &manifest->unresolved_table[i];
        recomp_register_unresolved(u->guest_addr, u->nid, u->name, u->lib);
    }

    // 4. Register host shim modules + companion PRX modules.
    for (uint64_t i = 0; i < manifest->module_count; i++) {
        const AegisModuleReg *m = &manifest->modules[i];
        if (m->name && m->exports) {
            recomp_module_register(m->name, m->exports);
        }
        if (m->name && m->init_addrs && m->init_count > 0) {
            recomp_module_register_init(m->name, m->init_addrs, (size_t)m->init_count);
        }
    }

    // 5. Register module unwind info.
    for (uint64_t i = 0; i < manifest->unwind_count; i++) {
        recomp_module_register_unwind_info(&manifest->unwind_infos[i]);
    }

    // 6. Map guest_image.bin and create the process GuestContext.
    const char *prog = args->prog_name[0] ? args->prog_name : "/app0/eboot.bin";
    GuestContext *ctx = recomp_init_runtime_file(img_path, 0, prog);
    if (!ctx) {
        snprintf(line, sizeof(line), "Failed to load guest_image.bin from %s", img_path);
        loader_log(args->log_cb, args->log_user, line);
        args->exit_code = -5;
        goto done;
    }

    // 7. Configure per-game persistent SPIR-V shader cache directory.
    {
        extern void aegis_gnm_set_shader_cache_dir(const char *dir);
        char cache_dir[1280];
        snprintf(cache_dir, sizeof(cache_dir), "%s/shader_cache", args->build_dir);
        aegis_gnm_set_shader_cache_dir(cache_dir);
    }

    // 8. Initialize static TLS, process param, sigintr, preloaded modules, and entry args.
    recomp_init_tls_modules(ctx, manifest->tls_modules, (size_t)manifest->tls_count);
    recomp_init_process_param(ctx, manifest->proc_param_addr);
    if (manifest->sigintr_addr != 0 && ps4_signal_set_sigintr_addr) {
        ps4_signal_set_sigintr_addr(manifest->sigintr_addr);
    }
    recomp_modules_start_preloaded(ctx);

    char *guest_argv[2] = { (char *)prog, NULL };
    recomp_setup_entry_args(ctx, 1, guest_argv, manifest->entry_addr);

    snprintf(line, sizeof(line), "Entering native ARM64 guest code at %s (0x%llx)...",
             manifest->entry_name ? manifest->entry_name : "_start",
             (unsigned long long)manifest->entry_addr);
    loader_log(args->log_cb, args->log_user, line);

    manifest->enter_guest(ctx, (uint64_t)(uintptr_t)manifest->entry_fn);

    loader_log(args->log_cb, args->log_user, "Guest execution returned cleanly.");
    recomp_free_runtime(ctx);
    args->exit_code = 0;

done:
#if defined(__ANDROID__)
    stdio_tap_stop(&stdio_tap);
#endif
    atomic_store(&g_game_running, 0);
    return NULL;
}

int aegis_launch_recompiled_game(
    const char *build_dir,
    const char *app_dir,
    const char *prog_name,
    aegis_log_callback_t log_cb,
    void *log_user
) {
    if (!build_dir || !build_dir[0]) {
        return -1;
    }
    if (atomic_exchange(&g_game_running, 1) != 0) {
        return -EBUSY;
    }
    atomic_store(&g_stop_requested, 0);

    AegisGuestLaunchArgs args;
    memset(&args, 0, sizeof(args));
    snprintf(args.build_dir, sizeof(args.build_dir), "%s", build_dir);
    if (app_dir) {
        snprintf(args.app_dir, sizeof(args.app_dir), "%s", app_dir);
    }
    if (prog_name) {
        snprintf(args.prog_name, sizeof(args.prog_name), "%s", prog_name);
    }
    args.log_cb = log_cb;
    args.log_user = log_user;
    args.exit_code = 0;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    // 16 MB host stack for guest execution thread (safe on 12 GB Android handhelds).
    pthread_attr_setstacksize(&attr, 16 * 1024 * 1024);

    pthread_t th;
    int rc = pthread_create(&th, &attr, guest_bootstrap_thread, &args);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        atomic_store(&g_game_running, 0);
        return -rc;
    }

    pthread_join(th, NULL);
    return args.exit_code;
}
