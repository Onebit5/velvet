// SPDX-License-Identifier: GPL-2.0-only
/*
 * include/uapi/velvet/timerfd.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a timer read as a file: how many times it has gone off.
 */

#ifndef UAPI_VELVET_TIMERFD_H
#define UAPI_VELVET_TIMERFD_H

#include <uapi/velvet/fcntl.h>

#define TFD_CLOEXEC  O_CLOEXEC
#define TFD_NONBLOCK O_NONBLOCK

/* timerfd_settime's: the time is a reading of the clock, not from now */
#define TFD_TIMER_ABSTIME       1
/* and a read is ECANCELED once the wall clock is set */
#define TFD_TIMER_CANCEL_ON_SET 2

#endif
