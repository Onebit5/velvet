// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_pipe.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * host-side test for pipes.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

void panic(const char *fmt, ...)
{
    printf("PANIC: ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n");
    exit(1);
}
void kprintf(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
}
void *kmalloc(size_t n)
{
    return malloc(n);
}

/*
 * the pipe two closers race over, which is counted rather than freed
 * when it is freed, so a second free is a number and not a crash
 */
static void *s_p_raced;
static int s_i_raced_frees;

void kfree(void *p)
{
    if (p != NULL && p == __atomic_load_n(&s_p_raced, __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&s_i_raced_frees, 1, __ATOMIC_ACQ_REL);
        return;
    }
    free(p);
}

/*
 * the host's threads, for two closers at once. the host says what
 * sched_yield is and so does the kernel, differently, and nothing here
 * calls the kernel's, so its is put out of the way while its headers are
 * read
 */
#include <pthread.h>
#define sched_yield kernel_sched_yield
#include <velvet/process.h>
#include <velvet/pipe.h>
#include <velvet/file.h>
#include <velvet/slab.h>
#include <velvet/vfs.h>
#undef sched_yield
#include <uapi/velvet/errno.h>
#include <uapi/velvet/fcntl.h>
/* the host's S_IFIFO and POLLIN are the numbers the kernel's are */
#include <sys/stat.h>
#include <poll.h>

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
} while (0)



static struct pipe *sleeping_on;     /* set by the test, drained on sleep */
static int sleeps, wakes;
static struct waitq *s_p_woken;     /* the last queue woken */

void waitq_enqueue(struct waitq *q)
{
    (void)q;
}
void wait_end(void)
{
}
void waitq_wake_all(struct waitq *q)
{
    s_p_woken = q;
    wakes++;
}

/*
 * a poll's table, here the queues it was put on and the files they are
 * of, for the suite to look at
 */
struct poll_table {
    struct waitq *arr_queues[4];
    struct file *arr_files[4];
    int i_count;
};
void poll_wait(struct file *p_file, struct waitq *q,
               struct poll_table *p_table)
{
    if (p_table != NULL && p_table->i_count < 4) {
        p_table->arr_files[p_table->i_count] = p_file;
        p_table->arr_queues[p_table->i_count++] = q;
    }
}

/* what a reader on another core would have done while the test was asleep. */
void waitq_sleep(void)
{
    sleeps++;
    if (sleeping_on != NULL) {
        static char bin[PIPE_BUF];
        pipe_get(sleeping_on, bin, PIPE_BUF);
    }
    if (sleeps > 1000) {
        printf("FAIL: the blocking loop never made progress\n");
        exit(1);
    }
}

static bool interrupt_pending;
bool process_interrupt_pending(int pid)
{
    (void)pid; return interrupt_pending;
}

/*
 * the files a pipe is opened as are real, and so is the slab they come
 * from, as far as this suite can tell: plain malloc
 */
void slab_cache_init(struct slab_cache *cache, const char *name,
                     size_t obj_size)
{
    (void)name;
    cache->obj_size = obj_size;
}
void *slab_alloc(struct slab_cache *cache)
{
    return malloc(cache->obj_size);
}
void slab_free(void *object)
{
    free(object);
}

/*
 * the last reader and the last writer of one pipe let go of it at the
 * same moment, on two cpus, as two programs at the ends of a pipeline
 * do when both are done. a round at a time: the pipe is made, both are
 * let go at once, and the round ends when both have closed
 */
#define RACE_ROUNDS 200000

static int s_i_round;
static int s_i_closed;

static void *closer(void *p_arg)
{
    bool b_reader = p_arg != NULL;
    for (int i_round = 1; i_round <= RACE_ROUNDS; i_round++) {
        while (__atomic_load_n(&s_i_round, __ATOMIC_ACQUIRE) < i_round) {
        }
        struct pipe *p = __atomic_load_n(&s_p_raced, __ATOMIC_ACQUIRE);
        if (b_reader) {
            pipe_close_read(p);
        } else {
            pipe_close_write(p);
        }
        __atomic_add_fetch(&s_i_closed, 1, __ATOMIC_ACQ_REL);
    }
    return NULL;
}

/* how many rounds freed the pipe other than once */
static int race_closers(void)
{
    pthread_t reader, writer;
    int i_wrong = 0;
    if (pthread_create(&reader, NULL, closer, (void *)1) != 0
        || pthread_create(&writer, NULL, closer, NULL) != 0) {
        return -1;
    }
    for (int i_round = 1; i_round <= RACE_ROUNDS; i_round++) {
        struct pipe *p = pipe_create();
        __atomic_store_n(&s_i_raced_frees, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&s_p_raced, p, __ATOMIC_RELEASE);
        __atomic_store_n(&s_i_round, i_round, __ATOMIC_RELEASE);
        while (__atomic_load_n(&s_i_closed, __ATOMIC_ACQUIRE) < 2 * i_round) {
        }
        i_wrong += (__atomic_load_n(&s_i_raced_frees, __ATOMIC_ACQUIRE) != 1)
                   ? 1 : 0;
        __atomic_store_n(&s_p_raced, NULL, __ATOMIC_RELEASE);
        free(p);
    }
    pthread_join(reader, NULL);
    pthread_join(writer, NULL);
    return i_wrong;
}

/* nobody is running: a pipe read here is nobody's */
struct thread *sched_current(void)
{
    return NULL;
}

int main(void)
{
    static struct pipe p;



    pipe_reset(&p);
    CHECK(pipe_pending(&p) == 0, "a new pipe holds nothing");
    CHECK(pipe_room(&p) == PIPE_BUF, "and has room for a whole buffer");

    CHECK(pipe_put(&p, "hee-ho", 6) == 6, "six bytes go in");
    CHECK(pipe_pending(&p) == 6, "and are waiting");
    CHECK(pipe_room(&p) == PIPE_BUF - 6, "with the room down by six");

    char out[64];
    CHECK(pipe_get(&p, out, 6) == 6, "and come back out");
    CHECK(memcmp(out, "hee-ho", 6) == 0, "in one piece");
    CHECK(pipe_pending(&p) == 0, "leaving it empty again");



    static char big[PIPE_BUF * 2];
    memset(big, 'x', sizeof big);

    pipe_reset(&p);
    CHECK(pipe_put(&p, big, PIPE_BUF) == PIPE_BUF, "a whole buffer fits");
    CHECK(pipe_room(&p) == 0, "exactly, with nothing left over");
    CHECK(pipe_put(&p, "x", 1) == 0, "and one more byte does not");

    /* full and empty must not look alike. */
    CHECK(pipe_pending(&p) == PIPE_BUF, "a full pipe is full, not empty");
    CHECK(pipe_get(&p, big, PIPE_BUF) == PIPE_BUF, "it all comes back");
    CHECK(pipe_pending(&p) == 0, "and now it really is empty");
    CHECK(pipe_get(&p, big, 1) == 0, "which reads as nothing");

    /* a put larger than the buffer takes what fits and says how much */
    pipe_reset(&p);
    CHECK(pipe_put(&p, big, PIPE_BUF * 2) == PIPE_BUF,
          "an oversized write takes what fits and no more");

    /*
     * push the head most of the way round, then move a block that has
     * to be split across the end of the buffer
     */
    pipe_reset(&p);
    pipe_put(&p, big, PIPE_BUF - 10);
    pipe_get(&p, big, PIPE_BUF - 10);        /* head is now near the end */
    CHECK(pipe_pending(&p) == 0, "the pipe is empty with the head near the end");

    const char *straddle = "abcdefghijklmnopqrst";
    CHECK(pipe_put(&p, straddle, 20) == 20, "twenty bytes go in across the wrap");
    memset(out, 0, sizeof out);
    CHECK(pipe_get(&p, out, 20) == 20, "and twenty come back");
    CHECK(memcmp(out, straddle, 20) == 0,
          "in the right order, which is the whole point of the wrap");

    /* random sizes in and out, with the bytes checked against a counter that never repeats. */
    {
        pipe_reset(&p);
        unsigned seed = 12345;
        #define NEXT() (seed = seed * 1103515245u + 12345u, (seed >> 16) & 0x7fff)

        static uint8_t src[PIPE_BUF], dst[PIPE_BUF];
        uint32_t written = 0, read = 0;
        bool ok = true;

        for (int round = 0; round < 100000 && ok; round++) {
            uint32_t want = NEXT() % 300 + 1;
            for (uint32_t i = 0; i < want; i++) {
                src[i] = (uint8_t)((written + i) & 0xff);
            }
            written += pipe_put(&p, src, want);

            uint32_t take = NEXT() % 300 + 1;
            uint32_t got = pipe_get(&p, dst, take);
            for (uint32_t i = 0; i < got; i++) {
                if (dst[i] != (uint8_t)((read + i) & 0xff)) {
                    ok = false;
                    break;
                }
            }
            read += got;

            if (pipe_pending(&p) != written - read) {
                ok = false;
            }
        }
        CHECK(ok, "a hundred thousand random moves keep the stream in order");
        CHECK(written >= read, "and nothing came out that never went in");
        #undef NEXT
    }



    pipe_reset(&p);
    pipe_put(&p, "left over\n", 10);
    p.writers = 0;              /* the writer has gone */

    CHECK(pipe_read(&p, 1, out, sizeof out, false) == 10,
          "what was already written is still readable after the writer goes");
    CHECK(pipe_read(&p, 1, out, sizeof out, false) == 0,
          "and then it reads zero, which is end of file");
    CHECK(pipe_read(&p, 1, out, sizeof out, false) == 0,
          "every time after, too");

    /* that ordering is the whole thing. */



    pipe_reset(&p);
    p.readers = 0;
    CHECK(pipe_write(&p, 1, "nobody is listening", 19, false) == -EPIPE,
          "writing with no reader left fails rather than filling a buffer");

    /* a write that got partway before the reader left reports what it managed. */
    pipe_reset(&p);
    memset(big, 'y', sizeof big);
    sleeping_on = NULL;
    sleeps = 0;
    pipe_put(&p, big, PIPE_BUF - 4);        /* nearly full already */
    {
        /* fill the last four, then the reader vanishes */
        int64_t n = pipe_write(&p, 1, big, 4, false);
        CHECK(n == 4, "a write that exactly fills the pipe returns");
        p.readers = 0;
        CHECK(pipe_write(&p, 1, big, 4, false) == -EPIPE,
              "and the next one has nowhere to go");
    }

    /* fill the pipe, then write more. */
    pipe_reset(&p);
    sleeping_on = &p;
    sleeps = 0;
    wakes = 0;
    pipe_put(&p, big, PIPE_BUF);
    CHECK(pipe_write(&p, 1, big, 100, false) == 100,
          "a write into a full pipe waits for room and then completes");
    CHECK(sleeps > 0, "having really slept rather than spun");
    CHECK(wakes > 0, "and woken the reader when it put something in");
    sleeping_on = NULL;

    /* an interrupt gets a blocked reader out. */
    pipe_reset(&p);
    interrupt_pending = true;
    CHECK(pipe_read(&p, 1, out, sizeof out, false) == -EINTR,
          "an interrupted read gives up rather than waiting for ever");
    interrupt_pending = false;



    size_t before = pipe_count();
    struct pipe *dyn = pipe_create();
    CHECK(dyn != NULL, "a pipe can be made");
    CHECK(pipe_count() == before + 1, "and is counted");
    CHECK(dyn->readers == 1 && dyn->writers == 1,
          "held open at both ends, which are exactly the two about to be "
          "handed out");

    pipe_close_write(dyn);
    CHECK(pipe_count() == before + 1, "one end closing does not free it");
    pipe_close_read(dyn);
    CHECK(pipe_count() == before,
          "the second one does, which is why nothing above has to think "
          "about lifetime");

    pipe_close_read(NULL);      /* must not fall over */
    pipe_close_write(NULL);
    CHECK(pipe_count() == before, "and closing nothing does nothing");

    /*
     * a pipe opened as two files, one to read and one to write. an end
     * closes when its file is let go of, whatever number of descriptors
     * held it, and the pipe goes with the second end
     */
    {
        struct file *p_read = NULL;
        struct file *p_write = NULL;
        char arr_got[16];

        CHECK(pipe_open(&p_read, &p_write) && pipe_count() == before + 1,
              "a pipe opens as two files");
        CHECK((p_read->u_mode & FILE_READ) && !(p_read->u_mode & FILE_WRITE)
              && p_read->p_ops->write == NULL
              && (p_write->u_mode & FILE_WRITE)
              && p_write->p_ops->read == NULL,
              "one that only reads and one that only writes");
        CHECK(p_write->p_ops->write(p_write, "both ends", 9) == 9
              && p_read->p_ops->read(p_read, arr_got, sizeof arr_got) == 9
              && memcmp(arr_got, "both ends", 9) == 0,
              "and what goes in one comes out of the other");

        struct pipe *p_pipe = p_read->p_private;
        file_get(p_write);
        file_put(p_write);
        CHECK(p_pipe->writers == 1,
              "another descriptor on the writing end is not another writer");
        file_put(p_write);
        CHECK(p_pipe->writers == 0
              && p_read->p_ops->read(p_read, arr_got, sizeof arr_got) == 0,
              "the last one let go of is the end of the file for the reader");
        file_put(p_read);
        CHECK(pipe_count() == before, "and the reading end going frees it");
    }

    /*
     * another end of a pipe, as opening a descriptor's link in /proc
     * makes one: a writer out of the reading end, and one for both
     */
    {
        struct file *p_read = NULL;
        struct file *p_write = NULL;
        char arr_got[16];
        CHECK(pipe_open(&p_read, &p_write), "another pipe opens");
        struct pipe *p_pipe = p_read->p_private;
        struct file *p_more = pipe_reopen(p_read, FILE_WRITE);
        CHECK(p_more != NULL && p_more->p_private == p_pipe
              && p_pipe->writers == 2 && p_more->p_ops->read == NULL
              && p_more->p_ops->write(p_more, "again", 5) == 5
              && p_read->p_ops->read(p_read, arr_got, sizeof arr_got) == 5
              && memcmp(arr_got, "again", 5) == 0,
              "an end reopened is another writer into the same pipe");
        struct file *p_both = pipe_reopen(p_more, FILE_READ | FILE_WRITE);
        CHECK(p_both != NULL && p_pipe->readers == 2 && p_pipe->writers == 3
              && p_both->p_ops->write(p_both, "xy", 2) == 2
              && p_both->p_ops->read(p_both, arr_got, sizeof arr_got) == 2,
              "and one open both ways reads and writes it");
        CHECK(pipe_reopen(p_both, 0) == NULL, "but not one open for nothing");
        file_put(p_write);
        file_put(p_more);
        file_put(p_both);
        CHECK(p_pipe->writers == 0 && p_pipe->readers == 1
              && pipe_count() == before + 1,
              "each counts as its end until it goes");
        file_put(p_read);
    }

    /*
     * what a poll of each end waits on: the queue a write wakes for the
     * reading end, the one a read wakes for the writing end, and both
     * for one open both ways. a poll that only asks waits on nothing
     */
    {
        struct file *p_read = NULL;
        struct file *p_write = NULL;
        char arr_got[4];
        CHECK(pipe_open(&p_read, &p_write), "a pipe to poll opens");
        struct pipe *p_pipe = p_read->p_private;
        struct poll_table table = { .i_count = 0 };
        CHECK(p_read->p_ops->poll(p_read, &table) == 0
              && table.i_count == 1 && table.arr_files[0] == p_read
              && table.arr_queues[0] == &p_pipe->readable,
              "a poll of the empty reading end waits on its readable queue");
        CHECK(p_write->p_ops->write(p_write, "w", 1) == 1
              && s_p_woken == &p_pipe->readable
              && (p_read->p_ops->poll(p_read, NULL) & POLLIN),
              "which a write wakes, and then it is POLLIN");
        table.i_count = 0;
        CHECK(p_write->p_ops->poll(p_write, &table) == POLLOUT
              && table.i_count == 1
              && table.arr_queues[0] == &p_pipe->writable
              && p_read->p_ops->read(p_read, arr_got, 1) == 1
              && s_p_woken == &p_pipe->writable,
              "the writing end waits on the queue a read wakes");
        struct file *p_both = pipe_reopen(p_read, FILE_READ | FILE_WRITE);
        table.i_count = 0;
        p_both->p_ops->poll(p_both, &table);
        CHECK(table.i_count == 2 && table.arr_queues[0] == &p_pipe->readable
              && table.arr_queues[1] == &p_pipe->writable,
              "and an end open both ways on both");
        file_put(p_both);
        file_put(p_write);
        CHECK(s_p_woken == &p_pipe->readable
              && (p_read->p_ops->poll(p_read, NULL) & POLLHUP),
              "the last writer going wakes a reader's poll, to POLLHUP");
        file_put(p_read);
    }

    CHECK(pipe_count() == before, "nothing leaked along the way");

    /* a descriptor that may not wait is told so, rather than waited on */
    pipe_reset(&p);
    CHECK(pipe_read(&p, 1, out, sizeof out, true) == -EAGAIN,
          "an empty pipe read without waiting is EAGAIN");
    pipe_put(&p, big, PIPE_BUF);
    CHECK(pipe_write(&p, 1, big, 1, true) == -EAGAIN,
          "and a full one written without waiting is too");

    /* a fifo: a pipe with a name, one pipe for every open of one node */
    {
        size_t sz_before = pipe_count();
        struct vfs_file node = {
            .kind = VFS_RAMFS, .mount = 1, .u_ino = 40, .u_type = S_IFIFO,
        };
        struct vfs_file other = node;
        other.u_ino = 41;

        struct file *p_w = fifo_file(&node, FILE_WRITE);
        CHECK(p_w->p_ops->open(p_w, O_WRONLY | O_NONBLOCK) == -ENXIO
              && pipe_count() == sz_before,
              "a writer told not to wait, with no reader, is ENXIO, and "
              "leaves nothing behind");
        file_put(p_w);
        struct file *p_r = fifo_file(&node, FILE_READ);
        CHECK(p_r->p_ops->open(p_r, O_RDONLY | O_NONBLOCK) == 0
              && pipe_count() == sz_before + 1
              && p_r->p_ops->read(p_r, out, sizeof out) == 0,
              "a reader told not to wait opens at once, and reads the end "
              "with nobody writing");
        p_w = fifo_file(&node, FILE_WRITE);
        CHECK(p_w->p_ops->open(p_w, O_WRONLY) == 0
              && pipe_count() == sz_before + 1
              && p_w->p_ops->write(p_w, "named", 5) == 5
              && p_r->p_ops->read(p_r, out, sizeof out) == 5
              && memcmp(out, "named", 5) == 0,
              "a writer with a reader there opens at once, onto the same "
              "pipe");
        struct file *p_both = fifo_file(&other, FILE_READ | FILE_WRITE);
        CHECK(p_both->p_ops->open(p_both, O_RDWR) == 0
              && pipe_count() == sz_before + 2,
              "another node is another fifo, and one opened for both ends "
              "waits for nobody");
        file_put(p_both);
        CHECK(pipe_count() == sz_before + 1, "and goes with its last close");
        file_put(p_w);
        CHECK(p_r->p_ops->read(p_r, out, sizeof out) == 0,
              "the writer gone, the reader reads the end");
        file_put(p_r);
        CHECK(pipe_count() == sz_before,
              "and the last close of the fifo frees its pipe");
    }

    {
        size_t sz_before = pipe_count();
        int i_wrong = race_closers();
        if (i_wrong != 0) {
            printf("  %d of %d rounds freed the pipe other than once\n",
                   i_wrong, RACE_ROUNDS);
        }
        CHECK(i_wrong == 0,
              "the last reader and the last writer closing at once, on two "
              "cpus, free their pipe once, every time");
        CHECK(pipe_count() == sz_before - (size_t)i_wrong,
              "and it is counted gone once");
    }

    if (failures == 0) printf("all good\n");
    return failures;
}
