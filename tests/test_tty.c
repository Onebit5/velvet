// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_tty.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the terminals: a line typed, a mode set, and who each belongs to.
 */

#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>

/* what the lock complains through */
void panic(const char *fmt, ...)
{
    printf("PANIC: ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n");
    exit(1);
}

void kprintf(const char *fmt, ...)
{
    (void)fmt;
}

#include <velvet/thread.h>
#include <velvet/console.h>
#include <velvet/sched.h>
#include <velvet/process.h>

/* the thread making the calls, and the process it is */
static struct thread this_thread;
struct thread *sched_current(void)
{
    return &this_thread;
}

/*
 * what reached each console's screen. the terminal writes through
 * kwrite, which prints to the console of the thread writing, so that is
 * the console it is filed under
 */
static char s_arr_screen[VCONSOLE_COUNT][512];
static size_t s_arr_shown[VCONSOLE_COUNT];
void kwrite(const char *s, size_t n)
{
    unsigned u_c = this_thread.console;
    for (size_t sz_i = 0; sz_i < n && s_arr_shown[u_c] < 511; sz_i++) {
        s_arr_screen[u_c][s_arr_shown[u_c]++] = s[sz_i];
    }
    s_arr_screen[u_c][s_arr_shown[u_c]] = '\0';
}

static void screens_clear(void)
{
    memset(s_arr_shown, 0, sizeof s_arr_shown);
    memset(s_arr_screen, 0, sizeof s_arr_screen);
}

static unsigned s_u_shown;
unsigned console_active(void)
{
    return s_u_shown;
}
void console_switch(unsigned n)
{
    s_u_shown = n;
}
static int s_i_scrolled;
void console_scroll_back(int lines)
{
    s_i_scrolled += lines;
}
void console_size(size_t *p_cols, size_t *p_rows, size_t *p_w, size_t *p_h)
{
    *p_cols = 100;
    *p_rows = 37;
    *p_w = 800;
    *p_h = 600;
}

/*
 * a keyboard per console, typed at by the test. nothing ever arrives
 * while a reader waits, so a wait with nothing typed is a signal's
 */
static uint8_t s_arr_keys[VCONSOLE_COUNT][256];
static size_t s_arr_head[VCONSOLE_COUNT], s_arr_tail[VCONSOLE_COUNT];
static void type(unsigned u_c, const char *str)
{
    for (; *str; str++) {
        s_arr_keys[u_c][s_arr_head[u_c]++] = (uint8_t)*str;
    }
}
int input_take(unsigned u_c)
{
    return (s_arr_tail[u_c] < s_arr_head[u_c])
           ? s_arr_keys[u_c][s_arr_tail[u_c]++] : -1;
}
bool input_waiting(unsigned u_c)
{
    return s_arr_tail[u_c] < s_arr_head[u_c];
}
void input_flush(unsigned u_c)
{
    s_arr_tail[u_c] = s_arr_head[u_c];
}
static struct waitq s_arr_typed_at[VCONSOLE_COUNT];
struct waitq *input_queue(unsigned u_c)
{
    return &s_arr_typed_at[u_c];
}

/*
 * a clock that moves only when a timed read sleeps on it, and a sleep
 * that is over at once, its whole time gone when it had a limit. nothing
 * arrives while a reader waits, so one with no limit is ended by a
 * signal, SIGINT to the caller, which the suite takes back after the read
 */
static uint64_t s_u_now;
static uint64_t s_u_limit;
static bool s_b_signalled;
uint64_t pit_uptime_ms(void)
{
    return s_u_now;
}
void wait_add(struct waitq *q, struct wait_entry *p_entry)
{
    (void)q; (void)p_entry;
}
void wait_timeout(uint64_t u_ms)
{
    s_u_limit = u_ms;
}
void wait_sleep(void)
{
    s_u_now += s_u_limit;
    if (s_u_limit == 0) {
        process_signal(sched_current()->pid, SIGINT);
        s_b_signalled = true;
    }
}

/* what the process table does to threads, recorded rather than done */
static int s_i_stopped_id;
void sched_wake_thread(int id)
{
    (void)id;
}
void sched_set_stopped(int id, bool b_stop)
{
    s_i_stopped_id = b_stop ? id : 0;
}

/* a host has no mmu to fault, so every address the test hands is good */
bool host_uaccess_reachable(uint64_t u_addr, uint64_t u_len, bool b_write)
{
    (void)u_addr; (void)u_len; (void)b_write;
    return true;
}

#include <velvet/file.h>
struct file *file_alloc(const struct file_operations *p_ops, uint32_t u_mode,
                        enum file_type e_type)
{
    struct file *p_file = calloc(1, sizeof *p_file);
    p_file->p_ops = p_ops;
    p_file->u_refs = 1;
    p_file->u_mode = u_mode;
    p_file->e_type = e_type;
    return p_file;
}
void file_get(struct file *p_file)
{
    p_file->u_refs++;
}
void file_put(struct file *p_file)
{
    if (p_file != NULL && --p_file->u_refs == 0) {
        if (p_file->p_ops->release != NULL) {
            p_file->p_ops->release(p_file);
        }
        free(p_file);
    }
}

/* the heap, as plain malloc, and a sleep that is over at once */
void *kmalloc(size_t sz_size)
{
    return calloc(1, sz_size);
}
void kfree(void *p_ptr)
{
    free(p_ptr);
}
void waitq_enqueue(struct waitq *p_q)
{
    (void)p_q;
}
void wait_end(void)
{
    s_u_limit = 0;
}
void waitq_sleep(void)
{
}
/* the queues woken since the suite last set the count to 0 */
static struct waitq *s_arr_woken[32];
static int s_i_woken;
void waitq_wake_all(struct waitq *p_q)
{
    if (s_i_woken < 32) {
        s_arr_woken[s_i_woken++] = p_q;
    }
}

/* a poll's table, here the queues it was put on, for the suite to look at */
struct poll_table {
    struct waitq *arr_queues[4];
    int i_count;
};
void poll_wait(struct file *p_file, struct waitq *q,
               struct poll_table *p_table)
{
    (void)p_file;
    if (p_table != NULL && p_table->i_count < 4) {
        p_table->arr_queues[p_table->i_count++] = q;
    }
}

/* whether any queue a poll waits on has been woken */
static bool poll_woken(const struct poll_table *p_table)
{
    for (int i_at = 0; i_at < p_table->i_count; i_at++) {
        for (int i_w = 0; i_w < s_i_woken; i_w++) {
            if (s_arr_woken[i_w] == p_table->arr_queues[i_at]) {
                return true;
            }
        }
    }
    return false;
}

/* a descriptor is a number handed out in order, the file kept for the test */
static struct file *s_p_installed;
int64_t install_fd(struct file *p_file, bool b_cloexec)
{
    (void)b_cloexec;
    s_p_installed = p_file;
    return 7;
}

#include <velvet/process.h>
#include <velvet/tty.h>
#include <velvet/pty.h>
#include <velvet/input.h>
#include <velvet/termios.h>
#include <velvet/errno.h>
#include <uapi/velvet/fcntl.h>
/* the host's select.h has a FD_SETSIZE of its own, and this one is the same */
#undef FD_SETSIZE
#include <uapi/velvet/poll.h>

int current_uid(void)
{
    return process_uid(this_thread.pid);
}
int current_gid(void)
{
    return 100;
}

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

/*
 * the calling thread becomes process i_pid's first thread, on console
 * u_console
 */
static void be(int i_pid, unsigned u_console)
{
    this_thread.pid = i_pid;
    this_thread.i_tid = i_pid;
    this_thread.console = u_console;
}

static int64_t rd(struct file *p_file, char *p_buf, size_t sz_len)
{
    int64_t i_got = p_file->p_ops->read(p_file, p_buf, sz_len);
    if (s_b_signalled) {
        struct sigaction act;
        uint64_t u_mask = 0;
        struct signal_origin origin;
        process_take_signal(this_thread.i_tid, NULL, &act, &u_mask, &origin);
        s_b_signalled = false;
    }
    if (i_got >= 0 && (size_t)i_got < sz_len) {
        p_buf[i_got] = '\0';
    }
    return i_got;
}

static int64_t ctl(struct file *p_file, uint32_t u_cmd, void *p_arg)
{
    return p_file->p_ops->ioctl(p_file, u_cmd, (uint64_t)(uintptr_t)p_arg);
}

int main(void)
{
    char arr_buf[64];
    /* pid 1 takes no signal it has no handler for, so it is not the shell */
    process_create("init", 0, 0, false, 0);
    int i_shell = process_create("sh", 0, 0, false, 0);
    struct file *p_tty = tty_open(1, FILE_READ | FILE_WRITE);
    be(i_shell, 0);

    CHECK(p_tty != NULL && p_tty->e_type == FILE_TYPE_TTY
          && p_tty->u_rdev == ((TTY_MAJOR << 8) | 2),
          "a console's terminal opens as tty2, major 4");
    CHECK(tty_open(VCONSOLE_COUNT, FILE_READ) == NULL,
          "and there is none past the last console");

    /* a line, typed at the terminal's console, echoed there */
    screens_clear();
    type(1, "ls -l\r");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 6
          && strcmp(arr_buf, "ls -l\n") == 0,
          "a read is a line, return made a newline");
    CHECK(strcmp(s_arr_screen[1], "ls -l\n") == 0 && s_arr_shown[0] == 0,
          "echoed on the terminal's own console, whichever the reader is on");

    type(1, "abx\x7f" "c\r");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 4
          && strcmp(arr_buf, "abc\n") == 0,
          "DEL takes back what was typed");
    type(1, "wrong words\x15right\r");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 6
          && strcmp(arr_buf, "right\n") == 0,
          "ctrl+u the whole line");
    type(1, "one two\x17three\r");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 10
          && strcmp(arr_buf, "one three\n") == 0,
          "and ctrl+w the word before");

    type(1, "first\rsecond\r");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 6
          && strcmp(arr_buf, "first\n") == 0,
          "two lines typed ahead are two reads, not one");
    CHECK(rd(p_tty, arr_buf, 3) == 3 && memcmp(arr_buf, "sec", 3) == 0
          && rd(p_tty, arr_buf, sizeof arr_buf) == 4
          && strcmp(arr_buf, "ond\n") == 0,
          "and a line longer than the read is the rest of it next time");

    screens_clear();
    type(1, "one\rtwo\x04three\r\x04" "four\r");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 4
          && strcmp(arr_buf, "one\n") == 0
          && strcmp(s_arr_screen[1], "one\ntwothree\nfour\n") == 0,
          "lines typed ahead are all taken and echoed at the first read");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 3
          && strcmp(arr_buf, "two") == 0
          && rd(p_tty, arr_buf, sizeof arr_buf) == 6
          && strcmp(arr_buf, "three\n") == 0,
          "and handed over one a read, ctrl+d's without its newline");
    CHECK(rd(p_tty, arr_buf, 0) == 0
          && rd(p_tty, arr_buf, sizeof arr_buf) == 0
          && rd(p_tty, arr_buf, sizeof arr_buf) == 5
          && strcmp(arr_buf, "four\n") == 0,
          "the end of input among them is a read of its own, which a read "
          "of nothing does not take");

    type(1, "tail\x04");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 4
          && strcmp(arr_buf, "tail") == 0,
          "ctrl+d hands over what there is, with no newline");
    type(1, "\x04");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 0,
          "and on an empty line is the end of input");

    screens_clear();
    type(1, "\x01\r");
    rd(p_tty, arr_buf, sizeof arr_buf);
    CHECK(strcmp(s_arr_screen[1], "^A\n") == 0,
          "a control character echoes as ^ and a letter");

    /* nothing typed, and a signal waiting: the read is made again later */
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == -ERESTARTSYS,
          "a wait a signal ends is started again once it is dealt with");

    /* modes */
    struct termios mode;
    CHECK(ctl(p_tty, TCGETS, &mode) == 0 && (mode.c_lflag & ICANON)
          && (mode.c_lflag & ECHO),
          "TCGETS says how it is");
    struct termios raw = mode;
    raw.c_lflag &= ~(uint32_t)(ICANON | ECHO);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    CHECK(ctl(p_tty, TCSETS, &raw) == 0, "TCSETS changes it");
    screens_clear();
    type(1, "q\x1b[A");
    CHECK(rd(p_tty, arr_buf, 1) == 1 && arr_buf[0] == 'q',
          "raw, a key at a time");
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 3
          && memcmp(arr_buf, "\x1b[A", 3) == 0,
          "or as many as are there");
    CHECK(s_arr_shown[1] == 0, "and nothing echoed with ECHO off");

    raw.c_cc[VMIN] = 0;
    ctl(p_tty, TCSETS, &raw);
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 0,
          "VMIN 0 and VTIME 0 is whatever is there, even nothing");
    raw.c_cc[VTIME] = 3;
    ctl(p_tty, TCSETS, &raw);
    uint64_t u_was = s_u_now;
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 0 && s_u_now - u_was >= 300,
          "VTIME is how long to wait for one first, in tenths");

    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    ctl(p_tty, TCSETS, &raw);
    p_tty->u_flags |= O_NONBLOCK;
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == -EAGAIN,
          "a terminal opened not to wait says EAGAIN");
    p_tty->u_flags &= ~(uint32_t)O_NONBLOCK;

    /* a line half typed when ICANON goes off is what a raw read gets */
    ctl(p_tty, TCSETS, &mode);
    type(1, "half");
    rd(p_tty, arr_buf, sizeof arr_buf);     /* takes it as far as a line */
    ctl(p_tty, TCSETS, &raw);
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == 4
          && memcmp(arr_buf, "half", 4) == 0,
          "turning ICANON off hands over the line in progress");
    type(1, "raw");
    CHECK(rd(p_tty, arr_buf, 0) == 0 && ctl(p_tty, TCSETS, &mode) == 0
          && rd(p_tty, arr_buf, sizeof arr_buf) == 3
          && memcmp(arr_buf, "raw", 3) == 0,
          "and turning it on makes what was typed raw one line");

    /*
     * what a poll waits on: a key typed at the terminal's console, and a
     * change of its modes. half a line is not ready until ICANON goes
     * off, which wakes the poll to find it is
     */
    struct poll_table tty_table = { .i_count = 0 };
    type(1, "par");
    CHECK(!(p_tty->p_ops->poll(p_tty, &tty_table) & POLLIN)
          && tty_table.i_count == 2
          && tty_table.arr_queues[1] == input_queue(1),
          "a poll of a console's terminal waits on the keys typed there");
    struct poll_table modes_table = { .i_count = 1 };
    modes_table.arr_queues[0] = tty_table.arr_queues[0];
    s_i_woken = 0;
    ctl(p_tty, TCSETS, &raw);
    CHECK(poll_woken(&modes_table) && (p_tty->p_ops->poll(p_tty, NULL) & POLLIN)
          && rd(p_tty, arr_buf, sizeof arr_buf) == 3,
          "and on its modes, which ICANON going off with half a line typed "
          "wakes, to POLLIN");
    ctl(p_tty, TCSETS, &mode);

    int32_t i_count = -1;
    type(1, "x\r");
    CHECK(ctl(p_tty, FIONREAD, &i_count) == 0 && i_count == 2,
          "FIONREAD counts what a read would have");
    rd(p_tty, arr_buf, sizeof arr_buf);

    /* what is written, as OPOST says, and the console's own newlines */
    screens_clear();
    CHECK(p_tty->p_ops->write(p_tty, "x\ny\rz\n", 6) == 6
          && strcmp(s_arr_screen[1], "x\ny\rz\n") == 0,
          "a newline goes out without the return ONLCR puts before it, "
          "which the console makes itself");
    struct termios cooked = mode;
    cooked.c_oflag |= XTABS | OLCUC;
    ctl(p_tty, TCSETS, &cooked);
    screens_clear();
    p_tty->p_ops->write(p_tty, "ab\tc\n", 5);
    CHECK(strcmp(s_arr_screen[1], "AB      C\n") == 0,
          "and what is written goes out as the output flags say");
    screens_clear();
    type(1, "\tq\r");
    rd(p_tty, arr_buf, sizeof arr_buf);
    CHECK(strcmp(arr_buf, "\tq\n") == 0
          && strcmp(s_arr_screen[1], "        Q\n") == 0,
          "which is what an echo goes out as, too");
    ctl(p_tty, TCSETS, &mode);

    struct winsize size;
    CHECK(ctl(p_tty, TIOCGWINSZ, &size) == 0 && size.ws_col == 100
          && size.ws_row == 37,
          "TIOCGWINSZ is the screen's size");
    CHECK(ctl(p_tty, 0x7777, NULL) == -ENOTTY,
          "and a request it does not know is ENOTTY");

    /* sessions: a leader takes a terminal, and decides who is in front */
    int i_job = process_create("job", i_shell, 0, false, 0);
    process_inherit(i_job, i_shell);
    process_set_pgid(i_job, i_job);
    int i_other = process_create("other", 0, 0, false, 0);
    int32_t i_pgrp = 0;

    be(i_job, 1);
    CHECK(ctl(p_tty, TIOCSCTTY, NULL) == -EPERM,
          "a process that leads no session may not take a terminal");
    be(i_shell, 1);
    CHECK(ctl(p_tty, TIOCGPGRP, &i_pgrp) == -ENOTTY,
          "nor ask who is in front of one that is not its own");
    CHECK(ctl(p_tty, TIOCSCTTY, NULL) == 0 && tty_foreground(1) == i_shell,
          "a session leader takes it, its group in front");
    CHECK(ctl(p_tty, TIOCGPGRP, &i_pgrp) == 0 && i_pgrp == i_shell,
          "and is told so");
    struct file *p_own = tty_open_own(FILE_READ);
    CHECK(p_own != NULL && p_own->p_private == p_tty->p_private,
          "/dev/tty is it, to the session");
    be(i_other, 0);
    CHECK(tty_open_own(FILE_READ) == NULL,
          "and nothing to a process of no session with one");
    CHECK(ctl(p_tty, TIOCSCTTY, NULL) == -EPERM,
          "a terminal already a session's is not another's");

    be(i_shell, 1);
    i_pgrp = i_other;
    CHECK(ctl(p_tty, TIOCSPGRP, &i_pgrp) == -EPERM,
          "the group in front may not hand it to a group outside the "
          "session");
    raw.c_lflag &= ~(uint32_t)ISIG;
    ctl(p_tty, TCSETS, &raw);
    s_u_shown = 1;
    struct signal_state *p_ssig = process_signal_state(i_shell);
    CHECK(!tty_intercept(0x03)
          && !(p_ssig->shared.u_pending & SIGNAL_BIT(SIGINT)),
          "with ISIG off ctrl+c is a byte like any other");
    ctl(p_tty, TCSETS, &mode);
    i_pgrp = i_job;
    CHECK(ctl(p_tty, TIOCSPGRP, &i_pgrp) == 0 && tty_foreground(1) == i_job,
          "and may hand it to another group of the session");

    /* ctrl+c is the terminal's to judge, typed at the console on screen */
    s_u_shown = 1;
    struct signal_state *p_jsig = process_signal_state(i_job);
    type(1, "unfinished");
    rd(p_tty, arr_buf, 0);
    CHECK(tty_intercept(0x03)
          && (p_jsig->shared.u_pending & SIGNAL_BIT(SIGINT)),
          "ctrl+c is SIGINT to the group in front");
    CHECK(!input_waiting(1), "and throws away what was typed");
    p_jsig->shared.u_pending = 0;
    s_u_shown = 0;
    CHECK(tty_intercept(0x03)
          && !(p_jsig->shared.u_pending & SIGNAL_BIT(SIGINT)),
          "and typed at another console it is that one's terminal's, "
          "which no session has, so it reaches nobody");
    p_jsig->shared.u_pending = 0;

    /*
     * a group behind its terminal is stopped when it reads, or changes
     * it. the job is the shell's, as a job behind a shell is: a session
     * leader's own group has nobody in the session above it, and is
     * orphaned
     */
    struct sigaction ignore = { .sa_handler = SIG_IGNORE };
    struct sigaction dfl = { .sa_handler = SIG_DEFAULT };
    be(i_shell, 1);
    signal_set_action(process_signal_state(i_shell), SIGTTOU, &ignore);
    i_pgrp = i_shell;
    ctl(p_tty, TIOCSPGRP, &i_pgrp);
    be(i_job, 1);
    type(1, "x\r");
    process_set_thread(i_job, 55);
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == -ERESTARTSYS
          && s_i_stopped_id == 55,
          "a read from behind stops its group with SIGTTIN");
    process_signal(i_job, SIGCONT);
    signal_set_action(p_jsig, SIGTTIN, &ignore);
    CHECK(rd(p_tty, arr_buf, sizeof arr_buf) == -EIO,
          "or, ignoring SIGTTIN, is told EIO");
    i_pgrp = i_job;
    CHECK(ctl(p_tty, TIOCSPGRP, &i_pgrp) == -ERESTARTSYS
          && s_i_stopped_id == 55,
          "and changing who is in front from behind is SIGTTOU");
    process_signal(i_job, SIGCONT);
    struct termios tostop = mode;
    tostop.c_lflag |= TOSTOP;
    signal_set_action(p_jsig, SIGTTOU, &ignore);
    ctl(p_tty, TCSETS, &tostop);
    signal_set_action(p_jsig, SIGTTOU, &dfl);
    screens_clear();
    CHECK(p_tty->p_ops->write(p_tty, "w", 1) == -ERESTARTSYS
          && s_i_stopped_id == 55 && s_arr_shown[1] == 0,
          "with TOSTOP a write from behind is SIGTTOU too, and not shown");
    process_signal(i_job, SIGCONT);
    signal_set_action(p_jsig, SIGTTOU, &ignore);
    CHECK(p_tty->p_ops->write(p_tty, "w", 1) == 1
          && strcmp(s_arr_screen[1], "w") == 0,
          "unless SIGTTOU is ignored, when it is written");
    ctl(p_tty, TCSETS, &mode);
    CHECK(ctl(p_tty, TIOCSPGRP, &i_pgrp) == 0 && tty_foreground(1) == i_job,
          "and a change is made, as a shell taking the terminal back does");
    signal_set_action(p_jsig, SIGTTOU, &dfl);

    /* a session ends with its leader, and its terminal is nobody's */
    i_pgrp = i_job;
    ctl(p_tty, TIOCSPGRP, &i_pgrp);
    p_jsig->shared.u_pending = 0;
    process_exited(i_shell, 0, 10);
    process_fds_release(i_shell);
    CHECK(tty_foreground(1) == TTY_NOBODY
          && (p_jsig->shared.u_pending & SIGNAL_BIT(SIGHUP)),
          "the terminal of a session whose leader is gone is nobody's, and "
          "the group that was in front is sent SIGHUP");

    /* a pty: the same discipline, with a program at each end of it */
    int i_term = process_create("term", 0, 1000, false, 0);
    be(i_term, 0);
    struct file *p_master = pty_open_master(FILE_READ | FILE_WRITE);
    int32_t i_n = -1;
    CHECK(p_master != NULL && p_master->u_rdev == PTMX_RDEV
          && ctl(p_master, TIOCGPTN, &i_n) == 0 && i_n == 0,
          "opening ptmx makes pty 0, and is its master");
    struct pty_node node;
    CHECK(pty_node_named("0", &node)
          && node.u_rdev == ((PTY_MAJOR << 8) | 0) && node.u_uid == 1000
          && node.u_gid == 100 && node.u_mode == 0600
          && !pty_node_named("1", &node) && !pty_node_named("00", &node),
          "and /dev/pts/0, the opener's to use, and no other");
    struct file *p_slave = pty_open_slave(0, FILE_READ | FILE_WRITE);
    CHECK(p_slave != NULL
          && p_slave->p_ops->open(p_slave, O_RDWR | O_NOCTTY) == -EIO,
          "the slave may not be opened until it is unlocked");
    file_put(p_slave);
    int32_t i_lock = 0;
    CHECK(ctl(p_master, TIOCSPTLCK, &i_lock) == 0
          && ctl(p_master, TIOCGPTLCK, &i_lock) == 0 && i_lock == 0,
          "which is TIOCSPTLCK with 0");
    CHECK(ctl(p_master, TIOCGPTPEER,
              (void *)(uintptr_t)(O_RDWR | O_NOCTTY)) == 7
          && s_p_installed->u_rdev == ((PTY_MAJOR << 8) | 0),
          "and the slave opens then, from the master as well as by name");
    file_put(s_p_installed);
    p_slave = pty_open_slave(0, FILE_READ | FILE_WRITE);
    CHECK(p_slave != NULL
          && p_slave->p_ops->open(p_slave, O_RDWR | O_NOCTTY) == 0
          && p_slave->u_rdev == ((PTY_MAJOR << 8) | 0),
          "by name it is /dev/pts/0, 136, 0");
    p_master->u_flags |= O_NONBLOCK;
    p_slave->u_flags |= O_NONBLOCK;

    CHECK(p_master->p_ops->write(p_master, "ls\r", 3) == 3
          && rd(p_slave, arr_buf, sizeof arr_buf) == 3
          && strcmp(arr_buf, "ls\n") == 0,
          "what the master writes is typed at the terminal");
    CHECK(rd(p_master, arr_buf, sizeof arr_buf) == 4
          && strcmp(arr_buf, "ls\r\n") == 0,
          "and the master reads the echo, as output processing makes it");
    CHECK(p_slave->p_ops->write(p_slave, "a\nb", 3) == 3
          && rd(p_master, arr_buf, sizeof arr_buf) == 4
          && strcmp(arr_buf, "a\r\nb") == 0,
          "and what a program on the slave writes, a newline as two");
    CHECK(p_master->p_ops->write(p_master, "one\rtwo\r", 8) == 8
          && rd(p_master, arr_buf, sizeof arr_buf) == 10
          && strcmp(arr_buf, "one\r\ntwo\r\n") == 0,
          "lines typed ahead are echoed before any is read");
    CHECK(rd(p_slave, arr_buf, sizeof arr_buf) == 4
          && rd(p_slave, arr_buf, sizeof arr_buf) == 4
          && strcmp(arr_buf, "two\n") == 0
          && rd(p_master, arr_buf, sizeof arr_buf) == -EAGAIN
          && rd(p_slave, arr_buf, sizeof arr_buf) == -EAGAIN,
          "and read one at a time, neither end waiting when told not to");
    struct poll_table slave_table = { .i_count = 0 };
    struct poll_table master_table = { .i_count = 0 };
    CHECK(p_slave->p_ops->poll(p_slave, &slave_table) == POLLOUT
          && slave_table.i_count == 3
          && p_master->p_ops->poll(p_master, &master_table) == POLLOUT
          && master_table.i_count == 2,
          "a poll of the slave waits on three queues, and of the master on "
          "two");
    s_i_woken = 0;
    CHECK(p_master->p_ops->write(p_master, "z\r", 2) == 2
          && poll_woken(&slave_table)
          && (p_slave->p_ops->poll(p_slave, NULL) & POLLIN)
          && poll_woken(&master_table)
          && (p_master->p_ops->poll(p_master, NULL) & POLLIN),
          "a line the master writes wakes the slave's poll, and its echo "
          "the master's");
    rd(p_slave, arr_buf, sizeof arr_buf);
    rd(p_master, arr_buf, sizeof arr_buf);
    int32_t i_waiting = -1;
    p_slave->p_ops->write(p_slave, "xyz", 3);
    CHECK(ctl(p_master, FIONREAD, &i_waiting) == 0 && i_waiting == 3
          && rd(p_master, arr_buf, sizeof arr_buf) == 3,
          "FIONREAD on the master counts what it may read");

    struct termios pty_mode;
    CHECK(ctl(p_master, TCGETS, &pty_mode) == 0
          && (pty_mode.c_lflag & ICANON),
          "the master's modes are the slave's");
    struct termios pty_raw = pty_mode;
    pty_raw.c_lflag &= ~(uint32_t)(ICANON | ECHO);
    pty_raw.c_oflag &= ~(uint32_t)OPOST;
    ctl(p_master, TCSETS, &pty_raw);
    CHECK(p_master->p_ops->write(p_master, "q", 1) == 1
          && rd(p_slave, arr_buf, sizeof arr_buf) == 1 && arr_buf[0] == 'q'
          && rd(p_master, arr_buf, sizeof arr_buf) == -EAGAIN
          && p_slave->p_ops->write(p_slave, "\n", 1) == 1
          && rd(p_master, arr_buf, sizeof arr_buf) == 1
          && arr_buf[0] == '\n',
          "and set through it: raw, unechoed, a newline only a newline");
    ctl(p_master, TCSETS, &pty_mode);

    /* a session on the slave: its size, and the keys that are signals */
    int i_sh = process_create("sh", 0, 1000, false, 0);
    be(i_sh, 0);
    CHECK(ctl(p_slave, TIOCSCTTY, NULL) == 0,
          "a session leader takes the slave for its terminal");
    struct file *p_mine = tty_open_own(FILE_READ);
    CHECK(p_mine != NULL && p_mine->p_private == p_slave->p_private
          && p_mine->u_rdev == p_slave->u_rdev,
          "and /dev/tty is it");
    file_put(p_mine);
    struct signal_state *p_shsig = process_signal_state(i_sh);
    struct sigaction catch_it = { .sa_handler = 0x1000 };
    signal_set_action(p_shsig, SIGWINCH, &catch_it);
    be(i_term, 0);
    struct winsize ws = { .ws_row = 50, .ws_col = 132 };
    struct winsize ws_got;
    CHECK(ctl(p_master, TIOCSWINSZ, &ws) == 0
          && (p_shsig->shared.u_pending & SIGNAL_BIT(SIGWINCH))
          && ctl(p_slave, TIOCGWINSZ, &ws_got) == 0 && ws_got.ws_col == 132
          && ws_got.ws_row == 50,
          "a size the master sets is SIGWINCH to the group in front, and "
          "what the slave is told");
    p_shsig->shared.u_pending = 0;
    CHECK(ctl(p_master, TIOCSWINSZ, &ws) == 0 && p_shsig->shared.u_pending == 0,
          "the same size again changes nothing, and nobody hears of it");
    CHECK(p_master->p_ops->write(p_master, "x\x03", 2) == 2
          && (p_shsig->shared.u_pending & SIGNAL_BIT(SIGINT))
          && rd(p_slave, arr_buf, sizeof arr_buf) == -EAGAIN
          && rd(p_master, arr_buf, sizeof arr_buf) == 2
          && strcmp(arr_buf, "^C") == 0,
          "ctrl+c written to the master is SIGINT to the group in front, "
          "and throws away what was typed before it");
    p_shsig->shared.u_pending = 0;
    int32_t i_front = -1;
    CHECK(ctl(p_master, TIOCGPGRP, &i_front) == 0 && i_front == i_sh,
          "the master is told who is in front, though it is not its "
          "terminal");

    /* the slave closed, and the master closed */
    file_put(p_slave);
    CHECK(rd(p_master, arr_buf, sizeof arr_buf) == -EIO
          && (p_master->p_ops->poll(p_master, NULL) & POLLHUP),
          "with every slave closed the master reads EIO");
    p_slave = pty_open_slave(0, FILE_READ | FILE_WRITE);
    p_slave->p_ops->open(p_slave, O_RDWR | O_NOCTTY);
    p_slave->u_flags |= O_NONBLOCK;
    CHECK(rd(p_master, arr_buf, sizeof arr_buf) == -EAGAIN,
          "until one is opened again");
    struct file *p_other = pty_open_master(FILE_READ | FILE_WRITE);
    CHECK(ctl(p_other, TIOCGPTN, &i_n) == 0 && i_n == 1
          && pty_node_at(0, &node) && strcmp(node.arr_name, "ptmx") == 0
          && pty_node_at(1, &node) && strcmp(node.arr_name, "0") == 0
          && pty_node_at(2, &node) && strcmp(node.arr_name, "1") == 0
          && !pty_node_at(3, &node),
          "a second pty is 1, and /dev/pts lists ptmx and both");
    file_put(p_other);

    file_put(p_master);
    CHECK(p_shsig->shared.u_pending & SIGNAL_BIT(SIGHUP),
          "closing the master is SIGHUP to the slave's session leader");
    struct termios hung;
    CHECK(rd(p_slave, arr_buf, sizeof arr_buf) == 0
          && p_slave->p_ops->write(p_slave, "z", 1) == -EIO
          && (p_slave->p_ops->poll(p_slave, NULL) & POLLHUP)
          && ctl(p_slave, TCGETS, &hung) == -EIO,
          "and hangs the slave up: the end to read, EIO for anything else");
    be(i_sh, 0);
    CHECK(!pty_node_named("0", &node) && tty_open_own(FILE_READ) == NULL
          && pty_open_slave(0, FILE_READ) == NULL,
          "/dev/pts/0 is gone at once, and the session has no terminal");
    file_put(p_slave);
    p_master = pty_open_master(FILE_READ | FILE_WRITE);
    CHECK(p_master != NULL && ctl(p_master, TIOCGPTN, &i_n) == 0 && i_n == 0,
          "and 0 is free for the next pty");
    file_put(p_master);
    char arr_opts[] = "gid=5,mode=620";
    CHECK(pty_options("mode=8", false) == -EINVAL
          && pty_options("size=1", false) == -EINVAL
          && pty_options(arr_opts, true) == 0
          && (p_master = pty_open_master(FILE_READ)) != NULL
          && pty_node_named("0", &node) && node.u_mode == 0620
          && node.u_gid == 5,
          "a mount's options say how open a slave is, and whose group");
    file_put(p_master);

    /* a session leader with no terminal takes one by opening it */
    int i_lead = process_create("getty", 0, 0, false, 0);
    int i_kid = process_create("kid", i_lead, 0, false, 0);
    process_inherit(i_kid, i_lead);
    be(i_kid, 0);
    struct file *p_third = tty_open(2, FILE_READ | FILE_WRITE);
    CHECK(p_third->p_ops->open(p_third, O_RDWR) == 0
          && tty_foreground(2) == TTY_NOBODY,
          "a process that leads no session does not take what it opens");
    be(i_lead, 0);
    CHECK(p_third->p_ops->open(p_third, O_RDWR | O_NOCTTY) == 0
          && tty_foreground(2) == TTY_NOBODY,
          "nor does a leader that says O_NOCTTY");
    struct file *p_wronly = tty_open(2, FILE_WRITE);
    p_third->u_rdev = TTY_CONSOLE_RDEV;
    CHECK(p_wronly->p_ops->open(p_wronly, O_WRONLY) == 0
          && p_third->p_ops->open(p_third, O_RDWR) == 0
          && tty_foreground(2) == TTY_NOBODY,
          "or opens it only to write, or opens /dev/console");
    p_third->u_rdev = (TTY_MAJOR << 8) | 3;
    CHECK(p_third->p_ops->open(p_third, O_RDWR) == 0
          && tty_foreground(2) == i_lead,
          "and otherwise the leader takes it, its group in front");

    /* a job its parent has left, which nobody can continue */
    int i_orphan = process_create("orphan", i_kid, 0, false, 0);
    process_inherit(i_orphan, i_kid);
    process_set_pgid(i_orphan, i_orphan);
    process_exited(i_kid, 0, 20);
    process_fds_release(i_kid);
    be(i_orphan, 2);
    type(2, "x\r");
    i_pgrp = i_orphan;
    CHECK(rd(p_third, arr_buf, sizeof arr_buf) == -EIO
          && ctl(p_third, TIOCSPGRP, &i_pgrp) == -EIO,
          "an orphaned group behind its terminal is told EIO rather than "
          "stopped, by a read or a change");
    input_flush(2);

    be(i_lead, 0);
    i_pgrp = i_orphan;
    struct signal_state *p_osig = process_signal_state(i_orphan);
    CHECK(ctl(p_third, TIOCSPGRP, &i_pgrp) == 0
          && ctl(p_third, TIOCNOTTY, NULL) == 0
          && tty_foreground(2) == TTY_NOBODY
          && (p_osig->shared.u_pending & SIGNAL_BIT(SIGHUP)),
          "a leader letting go of its terminal hangs up the group in front");
    file_put(p_wronly);
    file_put(p_third);

    /* the keys that were never characters stay the terminal's own */
    CHECK(tty_intercept(KEY_CONSOLE_1 + 2) && s_u_shown == 2,
          "alt+f3 switches to the third console");
    CHECK(tty_intercept(KEY_SCROLL_UP) && s_i_scrolled == 8,
          "and shift+pageup looks back");
    CHECK(!tty_intercept(KEY_UP),
          "while an arrow is for the program, as a sequence");

    if (failures == 0) printf("all good\n");
    return failures;
}
