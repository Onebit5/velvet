// SPDX-License-Identifier: GPL-2.0-only
/*
 * include/uapi/velvet/eventfd.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a counter read and written as a file.
 */

#ifndef UAPI_VELVET_EVENTFD_H
#define UAPI_VELVET_EVENTFD_H

#include <uapi/velvet/fcntl.h>

#define EFD_SEMAPHORE 1                 /* a read takes one, not all */
#define EFD_CLOEXEC   O_CLOEXEC
#define EFD_NONBLOCK  O_NONBLOCK

#endif
