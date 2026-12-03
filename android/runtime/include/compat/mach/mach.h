// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_MACH_H
#define AEGIS_COMPAT_MACH_H

#include <stdint.h>
#include <stddef.h>
#include <sys/mman.h>

typedef int kern_return_t;
typedef uint32_t mach_port_t;
typedef uint32_t thread_act_t;
typedef uint32_t vm_prot_t;
typedef uintptr_t mach_vm_address_t;
typedef uint64_t mach_vm_size_t;
typedef uint32_t mach_msg_type_number_t;
typedef int vm_inherit_t;

#define KERN_SUCCESS 0
#define KERN_FAILURE 5
#define VM_FLAGS_ANYWHERE 0x0001
#define VM_FLAGS_FIXED    0x0000
#define VM_FLAGS_OVERWRITE 0x4000
#define VM_INHERIT_NONE   2
#define VM_INHERIT_SHARE  0
#define VM_PROT_NONE      0
#define VM_PROT_READ      1
#define VM_PROT_WRITE     2
#define VM_PROT_EXECUTE   4

static inline mach_port_t mach_task_self(void) { return 0; }
static inline mach_port_t mach_thread_self(void) { return 0; }
static inline kern_return_t mach_wait_until(uint64_t deadline) {
    uint64_t now = mach_absolute_time();
    if (deadline > now) {
        uint64_t diff = deadline - now;
        struct timespec ts = { (time_t)(diff / 1000000000ULL), (long)(diff % 1000000000ULL) };
        nanosleep(&ts, NULL);
    }
    return KERN_SUCCESS;
}

static inline kern_return_t mach_vm_remap(
    mach_port_t target_task,
    mach_vm_address_t *target_address,
    mach_vm_size_t size,
    mach_vm_size_t mask,
    int flags,
    mach_port_t src_task,
    mach_vm_address_t src_address,
    int copy,
    vm_prot_t *cur_prot,
    vm_prot_t *max_prot,
    vm_inherit_t inheritance
) {
    (void)target_task; (void)mask; (void)flags; (void)src_task; (void)copy; (void)inheritance;
    if (!target_address || size == 0) return KERN_FAILURE;
    void *res = mmap((void *)(uintptr_t)*target_address, (size_t)size,
                     PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (res == MAP_FAILED) return KERN_FAILURE;
    if (src_address) {
        memcpy(res, (const void *)(uintptr_t)src_address, (size_t)size);
    }
    *target_address = (mach_vm_address_t)(uintptr_t)res;
    if (cur_prot) *cur_prot = VM_PROT_READ | VM_PROT_WRITE;
    if (max_prot) *max_prot = VM_PROT_READ | VM_PROT_WRITE;
    return KERN_SUCCESS;
}

#endif
