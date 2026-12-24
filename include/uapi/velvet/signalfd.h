// SPDX-License-Identifier: GPL-2.0-only
/*
 * include/uapi/velvet/signalfd.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * signals taken by reading a file rather than by a handler.
 */

#ifndef UAPI_VELVET_SIGNALFD_H
#define UAPI_VELVET_SIGNALFD_H

#include <stdint.h>
#include <uapi/velvet/fcntl.h>

#define SFD_CLOEXEC  O_CLOEXEC
#define SFD_NONBLOCK O_NONBLOCK

/* one signal taken, as a read hands it over: 128 bytes each */
struct signalfd_siginfo {
    uint32_t ssi_signo;
    int32_t  ssi_errno;
    int32_t  ssi_code;
    uint32_t ssi_pid;
    uint32_t ssi_uid;
    int32_t  ssi_fd;
    uint32_t ssi_tid;
    uint32_t ssi_band;
    uint32_t ssi_overrun;
    uint32_t ssi_trapno;
    int32_t  ssi_status;
    int32_t  ssi_int;
    uint64_t ssi_ptr;
    uint64_t ssi_utime;
    uint64_t ssi_stime;
    uint64_t ssi_addr;
    uint16_t ssi_addr_lsb;
    uint16_t pad2;
    int32_t  ssi_syscall;
    uint64_t ssi_call_addr;
    uint32_t ssi_arch;
    uint8_t  pad[28];
};

#endif
