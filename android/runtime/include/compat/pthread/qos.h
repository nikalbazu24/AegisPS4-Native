// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_PTHREAD_QOS_H
#define AEGIS_COMPAT_PTHREAD_QOS_H

typedef unsigned int qos_class_t;
#define QOS_CLASS_USER_INTERACTIVE 0x21
#define QOS_CLASS_USER_INITIATED   0x19
#define QOS_CLASS_DEFAULT          0x15
#define QOS_CLASS_UTILITY          0x11
#define QOS_CLASS_BACKGROUND       0x09

static inline int pthread_set_qos_class_self_np(qos_class_t qos, int rel_prio) {
    (void)qos;
    (void)rel_prio;
    return 0;
}

#endif
