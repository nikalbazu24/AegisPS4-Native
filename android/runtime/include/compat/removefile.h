// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_REMOVEFILE_H
#define AEGIS_COMPAT_REMOVEFILE_H

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef void *removefile_state_t;
typedef unsigned int removefile_flags_t;

#define REMOVEFILE_RECURSIVE 0x1u

static inline removefile_state_t removefile_state_alloc(void) { return NULL; }
static inline int removefile_state_free(removefile_state_t s) { (void)s; return 0; }

static inline int aegis_removefile_recursive(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        return -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }
    DIR *dir = opendir(path);
    if (!dir) {
        return -1;
    }
    struct dirent *ent;
    int rc = 0;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char child[4096];
        snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if (aegis_removefile_recursive(child) != 0) {
            rc = -1;
        }
    }
    closedir(dir);
    if (rmdir(path) != 0) {
        rc = -1;
    }
    return rc;
}

static inline int removefile(const char *path, removefile_state_t state, removefile_flags_t flags) {
    (void)state;
    if (!path) {
        errno = EINVAL;
        return -1;
    }
    if (flags & REMOVEFILE_RECURSIVE) {
        return aegis_removefile_recursive(path);
    }
    return unlink(path);
}

#endif // AEGIS_COMPAT_REMOVEFILE_H
