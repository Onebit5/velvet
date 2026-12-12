// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_timer.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the timer list: what goes off when, and in what order.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdbool.h>

/* what the lock complains through */
void kprintf(const char *fmt, ...)
{
    (void)fmt;
}
void panic(const char *fmt, ...)
{
    printf("PANIC: ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n");
    exit(1);
}

#include <velvet/timer.h>

static int s_i_failures;

#define CHECK(cond, what) do {                                          \
        if (!(cond)) {                                                  \
            printf("  FAIL %s (%s:%d)\n", what, __FILE__, __LINE__);     \
            s_i_failures++;                                             \
        }                                                               \
    } while (0)

/* what went off, in the order it did */
#define SEEN_MAX 256
static int s_arr_seen[SEEN_MAX];
static size_t s_sz_seen;

static void note(void *p_arg)
{
    if (s_sz_seen < SEEN_MAX) {
        s_arr_seen[s_sz_seen++] = (int)(intptr_t)p_arg;
    }
}

static void forget(void)
{
    s_sz_seen = 0;
}

/* a timer that says which it is when it goes off */
static void named(struct ktimer *p_timer, int i_name)
{
    *p_timer = (struct ktimer){ .expire = note,
                                .p_arg = (void *)(intptr_t)i_name };
}

int main(void)
{
    struct ktimer arr_t[8];
    for (int i_at = 0; i_at < 8; i_at++) {
        named(&arr_t[i_at], i_at);
    }

    /* the order they are due in, whatever the order they were set in */
    timer_set(&arr_t[0], 300);
    timer_set(&arr_t[1], 100);
    timer_set(&arr_t[2], 200);
    timer_run(99);
    CHECK(s_sz_seen == 0, "nothing goes off before it is due");
    timer_run(200);
    CHECK(s_sz_seen == 2 && s_arr_seen[0] == 1 && s_arr_seen[1] == 2,
          "what is due goes off soonest first, and only what is due");
    CHECK(!timer_read(&arr_t[1]).b_on && timer_read(&arr_t[0]).b_on
          && timer_read(&arr_t[0]).u_due == 300,
          "and is off after, while the one not due is still on");
    timer_run(1000);
    CHECK(s_sz_seen == 3 && s_arr_seen[2] == 0, "and goes off in its turn");
    timer_run(2000);
    CHECK(s_sz_seen == 3, "and never again");
    forget();

    /* two due at once go off in the order they were set */
    timer_set(&arr_t[3], 50);
    timer_set(&arr_t[4], 50);
    timer_set(&arr_t[5], 50);
    timer_run(50);
    CHECK(s_sz_seen == 3 && s_arr_seen[0] == 3 && s_arr_seen[1] == 4
          && s_arr_seen[2] == 5,
          "two due at the same time go off in the order they were set");
    forget();

    /* set again while on, and stopped */
    struct timer_setting was = timer_set(&arr_t[0], 500);
    CHECK(!was.b_on, "a timer set for the first time was off");
    was = timer_set(&arr_t[0], 700);
    CHECK(was.b_on && was.u_due == 500,
          "set again, it says what it was set to");
    timer_run(600);
    CHECK(s_sz_seen == 0, "and the time it was set to before is gone");
    was = timer_stop(&arr_t[0]);
    CHECK(was.b_on && was.u_due == 700,
          "stopped, it says what it was set to");
    CHECK(!timer_read(&arr_t[0]).b_on && timer_read(&arr_t[0]).u_due == 0,
          "and reads as off");
    was = timer_stop(&arr_t[0]);
    CHECK(!was.b_on, "stopping one that is off is nothing");
    timer_run(5000);
    CHECK(s_sz_seen == 0, "and a stopped one never goes off");

    /* one in the middle of the list taken out leaves the rest in order */
    timer_set(&arr_t[1], 6100);
    timer_set(&arr_t[2], 6200);
    timer_set(&arr_t[3], 6300);
    timer_stop(&arr_t[2]);
    timer_set(&arr_t[2], 6050);
    timer_run(7000);
    CHECK(s_sz_seen == 3 && s_arr_seen[0] == 2 && s_arr_seen[1] == 1
          && s_arr_seen[2] == 3,
          "one stopped and set again goes where its new time puts it");
    forget();

    /*
     * something that repeats on a beat, moved on to its next time after
     * now, and how many beats that was
     */
    uint64_t u_due = 1000;
    CHECK(timer_forward(&u_due, 50, 999) == 0 && u_due == 1000,
          "a time still to come is not moved");
    CHECK(timer_forward(&u_due, 50, 1000) == 1 && u_due == 1050,
          "one due now moves on a beat, to after now");
    CHECK(timer_forward(&u_due, 50, 1220) == 4 && u_due == 1250,
          "and one looked at late moves on every beat it missed, on its "
          "beat");

    /* many, set in no order, go off in order, every one of them */
    struct ktimer arr_many[200];
    uint64_t u_seed = 12345;
    for (int i_at = 0; i_at < 200; i_at++) {
        named(&arr_many[i_at], i_at);
        u_seed = u_seed * 6364136223846793005ull + 1442695040888963407ull;
        timer_set(&arr_many[i_at], 10000 + (u_seed >> 40) % 5000);
    }
    for (uint64_t u_now = 10000; u_now <= 15000; u_now += 10) {
        timer_run(u_now);
    }
    bool b_sorted = s_sz_seen == 200;
    for (size_t sz_at = 1; b_sorted && sz_at < s_sz_seen; sz_at++) {
        b_sorted = arr_many[s_arr_seen[sz_at - 1]].u_due
                   <= arr_many[s_arr_seen[sz_at]].u_due;
    }
    CHECK(b_sorted, "two hundred set in no order go off in order, all of "
                    "them");

    if (s_i_failures == 0) {
        printf("all good\n");
    }
    return s_i_failures;
}
