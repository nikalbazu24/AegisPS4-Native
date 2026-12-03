// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_GAME_MANIFEST_H
#define AEGIS_GAME_MANIFEST_H

#include <stddef.h>
#include <stdint.h>
#include "recomp_runtime.h"
#include "ps4_sysmodule.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AEGIS_MANIFEST_MAGIC 0x53474541u /* "AEGS" */
#define AEGIS_MANIFEST_ABI   1u

typedef struct AegisFnEntry {
    uint64_t guest_addr;
    void    *host_fn;
} AegisFnEntry;

typedef struct AegisUnresolvedEntry {
    uint64_t    guest_addr;
    const char *nid;
    const char *name;
    const char *lib;
} AegisUnresolvedEntry;

typedef struct AegisModuleReg {
    const char               *name;
    const RecompModuleExport *exports;
    const uint64_t           *init_addrs;
    uint64_t                  init_count;
} AegisModuleReg;

typedef struct AegisGameManifest {
    uint32_t magic;
    uint32_t abi_version;
    uint64_t entry_addr;
    void    *entry_fn;
    const char *entry_name;
    uint64_t proc_param_addr;
    uint64_t sigintr_addr;
    void    (*enter_guest)(GuestContext *ctx, uint64_t target_fn);
    const AegisFnEntry           *fn_table;
    uint64_t                      fn_count;
    const RecompResumePoint *const *resume_chunks;
    uint64_t                      resume_chunk_count;
    const RecompTlsModule        *tls_modules;
    uint64_t                      tls_count;
    const AegisUnresolvedEntry   *unresolved_table;
    uint64_t                      unresolved_count;
    const AegisModuleReg         *modules;
    uint64_t                      module_count;
    const RecompModuleUnwindInfo *unwind_infos;
    uint64_t                      unwind_count;
} AegisGameManifest;

_Static_assert(sizeof(RecompModuleExport) == 16, "RecompModuleExport ABI mismatch");
_Static_assert(sizeof(RecompModuleSegment) == 24, "RecompModuleSegment ABI mismatch");
_Static_assert(sizeof(RecompModuleUnwindInfo) == 176, "RecompModuleUnwindInfo ABI mismatch");
_Static_assert(sizeof(RecompTlsModule) == 48, "RecompTlsModule ABI mismatch");
_Static_assert(sizeof(RecompResumePoint) == 24, "RecompResumePoint ABI mismatch");
_Static_assert(sizeof(AegisFnEntry) == 16, "AegisFnEntry ABI mismatch");
_Static_assert(sizeof(AegisUnresolvedEntry) == 32, "AegisUnresolvedEntry ABI mismatch");
_Static_assert(sizeof(AegisModuleReg) == 32, "AegisModuleReg ABI mismatch");

typedef void (*aegis_log_callback_t)(const char *line, void *user);

int aegis_launch_recompiled_game(
    const char *build_dir,
    const char *app_dir,
    const char *prog_name,
    aegis_log_callback_t log_cb,
    void *log_user
);

void aegis_request_stop_game(void);
int  aegis_is_game_running(void);

#ifdef __cplusplus
}
#endif

#endif // AEGIS_GAME_MANIFEST_H
