// SPDX-License-Identifier: GPL-2.0-or-later

#include "aegis_platform_compat.h"
#include "aegis_game_manifest.h"

#include <stdio.h>
#include <stdlib.h>

static void cli_log_cb(const char *line, void *user) {
    (void)user;
    fprintf(stderr, "[aegis-run] %s\n", line);
    fflush(stderr);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <build_dir> [app_dir]\n", argv[0]);
        return 2;
    }
    const char *build_dir = argv[1];
    const char *app_dir = (argc >= 3) ? argv[2] : build_dir;

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    ps4_host_settings_init();
    int rc = aegis_launch_recompiled_game(build_dir, app_dir, "/app0/eboot.bin", cli_log_cb, NULL);
    fprintf(stderr, "[aegis-run] Game exited with code %d\n", rc);
    return rc == 0 ? 0 : 1;
}
