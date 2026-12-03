// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_SYS_EVENT_H
#define AEGIS_COMPAT_SYS_EVENT_H

#ifndef EVFILT_READ
#define EVFILT_READ     (-1)
#define EVFILT_WRITE    (-2)
#define EVFILT_AIO      (-3)
#define EVFILT_VNODE    (-4)
#define EVFILT_PROC     (-5)
#define EVFILT_SIGNAL   (-6)
#define EVFILT_TIMER    (-7)
#define EVFILT_USER     (-10)
#endif

#ifndef EV_ADD
#define EV_ADD          0x0001
#define EV_DELETE       0x0002
#define EV_ENABLE       0x0004
#define EV_DISABLE      0x0008
#define EV_ONESHOT      0x0010
#define EV_CLEAR        0x0020
#define EV_EOF          0x8000
#define EV_ERROR        0x4000
#endif

#ifndef NOTE_TRIGGER
#define NOTE_TRIGGER    0x01000000
#endif

#endif
