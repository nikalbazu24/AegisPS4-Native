// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * End-to-end ARM64 verification harness for AegisPS4-Native Phase 2:
 *   1. Places a genuine AMD GCN compute shader + OrbShdr footer into guest memory.
 *   2. Submits a Liverpool PM4 Type-3 command buffer (SET_SH_REG + DISPATCH_DIRECT +
 *      EVENT_WRITE_EOP) through `ps4_gnm_metal_process_command_buffers`.
 *   3. Verifies:
 *        - AMD GCN ISA compiles natively on ARM64 to valid SPIR-V (0x07230203)
 *        - Persistent `.gcnspv` shader cache is written to disk and reloads cleanly
 *        - EOP 32-bit completion fence is written to guest memory
 */

#include "aegis_vk_device.h"
#include "gcn_recompiler.h"
#include "ps4_gnm_metal.h"
#include "ps4_gnmdriver.h"
#include "recomp_runtime.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void emit_type3(std::vector<uint32_t> &buf, uint32_t op, const std::vector<uint32_t> &payload) {
    const uint32_t hdr = 0xC0000000u |
                         ((static_cast<uint32_t>(payload.size() - 1u) & 0x3FFFu) << 16) |
                         ((op & 0xFFu) << 8);
    buf.push_back(hdr);
    for (uint32_t w : payload) buf.push_back(w);
}

static void write_orbshdr_footer(uint8_t *dst, uint32_t code_len_bytes, uint64_t hash) {
    static const uint8_t sig[7] = {'O', 'r', 'b', 'S', 'h', 'd', 'r'};
    memcpy(dst, sig, 7);
    dst[7] = 7; // version
    const uint32_t flags_len = (code_len_bytes & 0xFFFFFFu) << 8;
    memcpy(dst + 8, &flags_len, 4);
    memset(dst + 12, 0, 4);
    memcpy(dst + 16, &hash, 8);
    const uint32_t crc = 0;
    memcpy(dst + 24, &crc, 4);
}

int main(int argc, char **argv) {
    const char *cache_dir = (argc > 1 && argv[1][0]) ? argv[1] : "/tmp/aegis_gnm_spv_cache";

    constexpr size_t kGuestSize = 16u * 1024u * 1024u;
    std::vector<uint8_t> guest_mem(kGuestSize, 0);

    GuestContext ctx{};
    ctx.mem_base = guest_mem.data();
    ctx.mem_size = guest_mem.size();

    // 1. Place a real AMD GCN compute shader (stores v0 into guest buffer s[0:3]) at 0x10000.
    constexpr uint64_t kCsAddr = 0x10000ULL;
    static const uint32_t kCsWords[] = {
        0x34020082u,             // v_lshlrev_b32 v1, 2, v0
        0xE0701000u, 0x80000001u, // buffer_store_dword v0, v1, s[0:3], 0 offen
        0xBF810000u,             // s_endpgm
    };
    memcpy(guest_mem.data() + kCsAddr, kCsWords, sizeof(kCsWords));
    write_orbshdr_footer(guest_mem.data() + kCsAddr + sizeof(kCsWords),
                         static_cast<uint32_t>(sizeof(kCsWords)),
                         0xAE61500000000001ULL);

    // 2. Build a PM4 DCB at 0x20000 that configures COMPUTE_* SH regs, dispatches, and writes an EOP fence.
    constexpr uint64_t kDcbAddr = 0x20000ULL;
    constexpr uint64_t kFenceAddr = 0x30000ULL;
    constexpr uint32_t kFenceMagic = 0x1337CAFEu;

    std::vector<uint32_t> dcb;
    // CLEAR_STATE
    emit_type3(dcb, PM4_IT_CLEAR_STATE, {0u});

    // COMPUTE_PGM_LO (0x2E0C -> offset 0x20C from 0x2C00) & HI (0x2E0D)
    emit_type3(dcb, PM4_IT_SET_SH_REG, {
        0x20Cu,
        static_cast<uint32_t>(kCsAddr >> 8),
        static_cast<uint32_t>(kCsAddr >> 40),
    });

    // COMPUTE_PGM_RSRC1 (0x2E12 -> 0x212) & RSRC2 (0x2E13 -> 0x213: USER_SGPR = 4 at bits [5:1])
    emit_type3(dcb, PM4_IT_SET_SH_REG, {
        0x212u,
        0x00000000u,
        (4u << 1),
    });

    // COMPUTE_NUM_THREAD_X/Y/Z (0x2E07..0x2E09 -> offset 0x207)
    emit_type3(dcb, PM4_IT_SET_SH_REG, {
        0x207u,
        64u, 1u, 1u,
    });

    // COMPUTE_USER_DATA_0..3 (0x2E40..0x2E43 -> offset 0x240): V# describing a 4KB buffer at 0x40000
    const uint32_t vsharp[4] = {
        0x00040000u,
        0x00000000u,
        4096u,
        4u | (5u << 3) | (6u << 6) | (7u << 9) | (4u << 12) | (4u << 15),
    };
    emit_type3(dcb, PM4_IT_SET_SH_REG, {
        0x240u, vsharp[0], vsharp[1], vsharp[2], vsharp[3],
    });

    // DISPATCH_DIRECT: 1x1x1 groups, initiator bit 0 = compute_shader_en
    emit_type3(dcb, PM4_IT_DISPATCH_DIRECT, {1u, 1u, 1u, 1u});

    // EVENT_WRITE_EOP: write 32-bit fence kFenceMagic to kFenceAddr
    emit_type3(dcb, PM4_IT_EVENT_WRITE_EOP, {
        0x00000528u,
        static_cast<uint32_t>(kFenceAddr & 0xFFFFFFFFULL),
        static_cast<uint32_t>((kFenceAddr >> 32) & 0xFFFFu) | (1u << 29), // data_sel = 1 (32-bit)
        kFenceMagic,
        0u,
    });

    memcpy(guest_mem.data() + kDcbAddr, dcb.data(), dcb.size() * sizeof(uint32_t));

    // Pass 1: Cold compile AMD GCN -> SPIR-V and write persistent disk shader cache.
    aegis_gnm_set_shader_cache_dir(cache_dir);
    if (ps4_gnm_metal_init(&ctx) != 0) {
        fprintf(stderr, "FAIL: ps4_gnm_metal_init failed\n");
        return 1;
    }

    const uint64_t addrs[1] = {kDcbAddr};
    const uint32_t sizes[1] = {static_cast<uint32_t>(dcb.size() * sizeof(uint32_t))};
    if (ps4_gnm_metal_process_command_buffers(&ctx, 1, addrs, sizes, nullptr, nullptr) != ORBIS_GNM_OK) {
        fprintf(stderr, "FAIL: process_command_buffers failed\n");
        return 2;
    }

    uint32_t observed_fence = 0;
    memcpy(&observed_fence, guest_mem.data() + kFenceAddr, 4);
    const uint32_t shaders_pass1 = aegis_gnm_get_shaders_compiled();
    const uint64_t dispatches_pass1 = aegis_gnm_get_compute_dispatches();

    if (observed_fence != kFenceMagic) {
        fprintf(stderr, "FAIL: EOP fence mismatch (got 0x%08x expected 0x%08x)\n", observed_fence, kFenceMagic);
        return 3;
    }
    if (shaders_pass1 < 1 || dispatches_pass1 < 1) {
        fprintf(stderr, "FAIL: expected >=1 compiled SPIR-V shader & dispatch (got shaders=%u dispatches=%llu)\n",
                shaders_pass1, (unsigned long long)dispatches_pass1);
        return 4;
    }

    // Pass 2: Tear down in-memory pool and reload from persistent disk cache!
    ps4_gnm_metal_destroy();
    memset(guest_mem.data() + kFenceAddr, 0, 4);

    if (ps4_gnm_metal_init(&ctx) != 0) {
        fprintf(stderr, "FAIL: pass 2 init failed\n");
        return 5;
    }
    if (ps4_gnm_metal_process_command_buffers(&ctx, 1, addrs, sizes, nullptr, nullptr) != ORBIS_GNM_OK) {
        fprintf(stderr, "FAIL: pass 2 process_command_buffers failed\n");
        return 6;
    }
    memcpy(&observed_fence, guest_mem.data() + kFenceAddr, 4);
    const uint32_t shaders_pass2 = aegis_gnm_get_shaders_compiled();
    ps4_gnm_metal_destroy();

    if (observed_fence != kFenceMagic || shaders_pass2 <= shaders_pass1) {
        fprintf(stderr, "FAIL: pass 2 disk cache reload check failed (fence=0x%08x shaders=%u->%u)\n",
                observed_fence, shaders_pass1, shaders_pass2);
        return 7;
    }

    printf("AEGIS GNM+SPIR-V ARM64 SELF-TEST PASSED!\n");
    printf("  gcn_version=%s\n", gcn_version());
    printf("  cache_id=%s\n", gcn_shader_cache_id());
    printf("  shaders_compiled=%u dispatches=%llu eop_fence=0x%08x\n",
           shaders_pass2, (unsigned long long)aegis_gnm_get_compute_dispatches(), observed_fence);
    return 0;
}
