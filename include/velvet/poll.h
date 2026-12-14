// SPDX-License-Identifier: GPL-2.0-only
/*
 * include/velvet/poll.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a poll asleep on the queues of the files it asks about.
 */

#ifndef VELVET_POLL_H
#define VELVET_POLL_H

#include <velvet/thread.h>      /* for struct waitq */

struct file;

/*
 * what a poll keeps of the queues it waits on, which only fs/select.c
 * looks inside. a file's poll is handed one by a caller that will sleep
 * if the file is not ready, and NULL by one that only asks
 */
struct poll_table;

/*
 * the caller of a file's poll put on q, one of the queues whose waking
 * says the answer may have changed, before the poll looks, so that
 * nothing that changes in between is missed. p_file is held for as long
 * as the caller is on q, so whatever q is in outlasts the wait. with no
 * table it does nothing
 */
void poll_wait(struct file *p_file, struct waitq *q,
               struct poll_table *p_table);

#endif
