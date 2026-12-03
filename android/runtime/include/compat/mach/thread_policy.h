// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_MACH_THREAD_POLICY_H
#define AEGIS_COMPAT_MACH_THREAD_POLICY_H

#include "mach/mach.h"
typedef int *thread_policy_t;
typedef struct thread_time_constraint_policy {
    uint32_t period;
    uint32_t computation;
    uint32_t constraint;
    int preemptible;
} thread_time_constraint_policy_data_t;

#define THREAD_TIME_CONSTRAINT_POLICY 2
#define THREAD_TIME_CONSTRAINT_POLICY_COUNT 4

static inline kern_return_t thread_policy_set(
    thread_act_t thread, uint32_t flavor, void *policy_info, mach_msg_type_number_t count
) {
    (void)thread; (void)flavor; (void)policy_info; (void)count;
    return KERN_SUCCESS;
}

#endif
