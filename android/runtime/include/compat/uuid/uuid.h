// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_UUID_H
#define AEGIS_COMPAT_UUID_H

typedef unsigned char uuid_t[16];
void uuid_generate(uuid_t out);

#endif
