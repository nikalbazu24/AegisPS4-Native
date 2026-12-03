// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_MACHO_DYLD_H
#define AEGIS_COMPAT_MACHO_DYLD_H

#include <stdint.h>
#include <unistd.h>

static inline int _NSGetExecutablePath(char *buf, uint32_t *bufsize) {
    if (!buf || !bufsize || *bufsize == 0) return -1;
    ssize_t n = readlink("/proc/self/exe", buf, *bufsize - 1);
    if (n < 0) return -1;
    buf[n] = '\0';
    *bufsize = (uint32_t)(n + 1);
    return 0;
}

#endif
