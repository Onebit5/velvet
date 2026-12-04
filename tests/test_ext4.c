// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_ext4.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * host-side test for ext2, against a real image.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>

void panic(const char *fmt, ...)
{
    printf("PANIC: ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n");
    exit(1);
}

#include "tools/fsck.h"
#include <velvet/ext4.h>

/*
 * the image is a file (or memory), so what has been written to it
 * is on it already, the promise the journal needs, and free here
 */
static bool host_sync(void *ctx)
{
    (void)ctx; return true;
}

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
} while (0)



static bool img_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    int fd = *(int *)ctx;
    ssize_t n = pread(fd, buf, (size_t)count * 512, (off_t)(lba * 512));
    return n == (ssize_t)(count * 512);
}

static bool img_write(void *ctx, uint64_t lba, uint32_t count,
                      const void *buf)
{
    int fd = *(int *)ctx;
    ssize_t n = pwrite(fd, buf, (size_t)count * 512, (off_t)(lba * 512));
    return n == (ssize_t)(count * 512);
}

/*
 * a clock that does not move, so what should have been written down is
 * exactly knowable rather than merely plausible. 1st march 2026,
 * 14:30:45 utc
 */
#define FIXED_TIME 1772375445u
static uint32_t fixed_clock(void)
{
    return FIXED_TIME;
}

static char *slurp(struct ext4 *fs, struct ext4_file *f, uint64_t *out_len)
{
    char *buf = malloc(f->size + 1);
    int64_t n = ext4_read(fs, f, 0, buf, f->size);
    if (n < 0) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    if (out_len) *out_len = (uint64_t)n;
    return buf;
}

/*
 * the checker's verdict on the image as it stands: whether it found
 * nothing at all, which is the only answer a cut file may leave
 */
static bool fsck_clean(struct ext4 *fs, int *p_fd)
{
    uint32_t u_blocks, u_inodes;
    struct fsck_report report;

    ext4_flush(fs);
    if (!fsck_measure(img_read, p_fd, &u_blocks, &u_inodes)) {
        return false;
    }
    size_t sz_need = fsck_workspace_bytes(u_blocks, u_inodes);
    void *p_work = malloc(sz_need);
    bool b_clean = p_work != NULL
                   && fsck_run(img_read, NULL, p_fd, p_work, sz_need, &report)
                   && report.total_found == 0;
    if (p_work != NULL && !b_clean) {
        for (int i_at = 0; i_at < FSCK_PROBLEMS; i_at++) {
            if (report.found[i_at] > 0) {
                printf("  fsck: %u x %s\n", report.found[i_at],
                       fsck_problem_name((enum fsck_problem)i_at));
            }
        }
    }
    free(p_work);
    return b_clean;
}

int main(void)
{
    /* ext2 keeps seconds since 1970 and everything above wants a date. */
    {
        struct fat32_time t;

        ext4_unix_to_time(0, &t);
        CHECK(t.year == 1970 && t.month == 1 && t.day == 1,
              "zero is the first of january 1970");
        CHECK(t.hour == 0 && t.minute == 0 && t.second == 0, "at midnight");

        ext4_unix_to_time(86399, &t);
        CHECK(t.year == 1970 && t.month == 1 && t.day == 1
              && t.hour == 23 && t.minute == 59 && t.second == 59,
              "and one second before the next day is still that day");

        ext4_unix_to_time(86400, &t);
        CHECK(t.day == 2, "one more and it is the second");

        /*
         * 2000 was a leap year, 1900 was not, and the difference is the
         * rule everybody gets wrong
         */
        ext4_unix_to_time(951782400u, &t);      /* 29 feb 2000 00:00 utc */
        CHECK(t.year == 2000 && t.month == 2 && t.day == 29,
              "2000 had a 29th of february, which the four-hundred rule "
              "is the only reason for");

        ext4_unix_to_time(1709208000u, &t);     /* 29 feb 2024 12:00 utc */
        CHECK(t.year == 2024 && t.month == 2 && t.day == 29 && t.hour == 12,
              "and so did 2024, for the ordinary reason");

        ext4_unix_to_time(FIXED_TIME, &t);
        CHECK(t.year == 2026 && t.month == 3 && t.day == 1,
              "the clock this test uses is the first of march 2026");
        CHECK(t.hour == 14 && t.minute == 30 && t.second == 45, "at half two");

        /* and back again, for a few thousand days spread over a century */
        bool round_trips = true;
        for (uint32_t s = 0; s < 3000000000u; s += 999983) {
            ext4_unix_to_time(s, &t);
            if (ext4_time_to_unix(&t) != s) {
                round_trips = false;
                break;
            }
        }
        CHECK(round_trips,
              "and three thousand dates across a century convert both ways "
              "and come back to the same second");
    }



    /*
     * FIXME: this writes into bin/tests/ext4.img, so running it a
     * second time without regenerating the image reports five rename
     * failures that look like a filesystem bug and are not. copy the image
     * to a temporary file first, or refuse to start on one that is not
     * pristine.
     */
    int fd = open("bin/tests/ext4.img", O_RDWR);
    if (fd < 0) {
        printf("FAIL: no bin/tests/ext4.img, `make ext4-image`\n");
        return 1;
    }

    struct ext4 fs;
    CHECK(ext4_mount(&fs, img_read, img_write, &fd), "the image mounts");
    /*
     * a disk with a journal mounts read-only until somebody promises
     * the ordering the log needs. writes here go straight to the
     * image, so the promise is free, and still made out loud
     */
    ext4_set_sync(&fs, host_sync);
    CHECK(ext4_start_journal(&fs), "and its journal starts");
    if (!fs.mounted) {
        return 1;
    }
    ext4_set_clock(&fs, fixed_clock);

    CHECK(fs.block_size == 1024, "with 1 KiB blocks");
    CHECK(fs.inode_size == 128, "and 128-byte inodes");
    CHECK(strcmp(fs.label, "velvet") == 0, "and the label it was given");



    struct ext4_file f;
    CHECK(ext4_lookup(&fs, "hello.txt", &f), "a file is found");
    CHECK(!f.is_dir, "and is not a directory");
    CHECK(f.size > 0, "and has a size");
    CHECK(f.mode & 0400, "and permissions, which fat had nowhere to keep");

    uint64_t len = 0;
    char *text = slurp(&fs, &f, &len);
    CHECK(text != NULL && len == f.size, "it reads");
    free(text);

    CHECK(ext4_lookup(&fs, "notes/deep.txt", &f), "a nested path resolves");
    CHECK(ext4_lookup(&fs, "/notes/deep.txt", &f), "with or without a slash");
    CHECK(!ext4_lookup(&fs, "notes/nothing", &f), "and a name that is not there is not found");
    CHECK(!ext4_lookup(&fs, "hello.txt/deeper", &f),
          "and a file is not a directory to walk through");

    /*
     * the whole point of the version: an inode is the identity, and a
     * name is a separate thing pointing at it
     */
    struct ext4_file again;
    CHECK(ext4_lookup(&fs, "hello.txt", &again) && again.ino == f.ino
          ? false : true, "two different names have two different inodes");

    /* twelve blocks is twelve kilobytes, and past that the block numbers stop being in the inode. */
    {
        CHECK(ext4_lookup(&fs, "indirect.bin", &f), "a 20k file is found");
        CHECK(f.size == 20000, "with its size");
        text = slurp(&fs, &f, &len);
        CHECK(text != NULL && len == 20000, "and reads whole");

        bool right = (text != NULL);
        for (uint64_t i = 0; right && i < 20000; i++) {
            if ((uint8_t)text[i] != (uint8_t)((i * 7 + 3) & 0xff)) {
                right = false;
            }
        }
        CHECK(right, "every byte of it, across the indirect block");
        free(text);
    }
    {
        CHECK(ext4_lookup(&fs, "double.bin", &f), "a 400k file is found");
        CHECK(f.size == 400000, "with its size");
        text = slurp(&fs, &f, &len);
        CHECK(text != NULL && len == 400000, "and reads whole");

        bool right = (text != NULL);
        for (uint64_t i = 0; right && i < 400000; i++) {
            if ((uint8_t)text[i] != (uint8_t)((i * 13 + 5) & 0xff)) {
                right = false;
            }
        }
        CHECK(right,
              "every byte of that too, which needs the double indirect "
              "block and is where a driver tested only on small files "
              "falls over");
        free(text);
    }

    /* reading from the middle, which is what a descriptor does */
    CHECK(ext4_lookup(&fs, "double.bin", &f), "the big file again");
    {
        uint8_t chunk[300];
        CHECK(ext4_read(&fs, &f, 300000, chunk, sizeof chunk)
              == (int64_t)sizeof chunk, "a read from the middle works");
        bool right = true;
        for (uint64_t i = 0; i < sizeof chunk; i++) {
            if (chunk[i] != (uint8_t)(((300000 + i) * 13 + 5) & 0xff)) {
                right = false;
            }
        }
        CHECK(right, "and lands exactly where it was asked to");

        CHECK(ext4_read(&fs, &f, 400000, chunk, 10) == 0,
              "reading at the end gives nothing, which is not an error");
        CHECK(ext4_read(&fs, &f, 399995, chunk, 100) == 5,
              "and a read past the end is shortened to what is there");
    }



    {
        char target[256];

        CHECK(ext4_lookup_nofollow(&fs, "sub/link", &f), "a symlink is found");
        CHECK(f.is_symlink, "and says it is one");
        CHECK(ext4_readlink(&fs, &f, target, sizeof target), "it can be read");
        CHECK(strcmp(target, "../indirect.bin") == 0, "and says where it points");

        /* and following it gets the file rather than the link */
        struct ext4_file through;
        CHECK(ext4_lookup(&fs, "sub/link", &through), "following it works");
        CHECK(!through.is_symlink, "and arrives at something that is not a link");
        CHECK(through.size == 20000, "which is the file it named");

        /* a long target does not fit in the inode and lives in a block instead. */
        CHECK(ext4_lookup_nofollow(&fs, "slowlink", &f), "a long symlink is found");
        CHECK(ext4_readlink(&fs, &f, target, sizeof target), "and read");
        CHECK(strlen(target) == 67,
              "with all of it, which for a target this long means out of a "
              "block rather than out of the inode");
    }



    {
        int count = 0;
        bool saw_notes = false, saw_hello = false, saw_dot = false;
        struct ext4_file e;
        for (size_t i = 0; ext4_readdir(&fs, 0, i, &e); i++) {
            if (strcmp(e.name, "notes") == 0) { saw_notes = true; }
            if (strcmp(e.name, "hello.txt") == 0) { saw_hello = true; }
            if (e.name[0] == '.') { saw_dot = true; }
            count++;
        }
        CHECK(count > 0, "the root lists");
        CHECK(saw_notes && saw_hello, "with what is in it");
        CHECK(!saw_dot,
              "and without . or .., which nothing above this has any use "
              "for");
    }



    struct ext4_file made;
    CHECK(ext4_create(&fs, "fresh.txt", 0644, 0, 0, &made), "a file is made");
    CHECK(made.ino != 0, "with an inode of its own");
    CHECK((made.mode & 0777) == 0644, "and the mode it was asked for");

    CHECK(ext4_write(&fs, &made, 0, "hee-ho\n", 7) == 7, "and written to");
    CHECK(ext4_lookup(&fs, "fresh.txt", &f), "and found again");
    CHECK(f.size == 7, "with the size it was given");
    text = slurp(&fs, &f, &len);
    CHECK(text && strcmp(text, "hee-ho\n") == 0, "and the bytes");
    free(text);

    /*
     * its timestamp is the one the fixed clock said, to the second,
     * ext2 keeps whole seconds rather than fat's twos
     */
    CHECK(f.modified.year == 2026 && f.modified.month == 3
          && f.modified.day == 1, "stamped with the date it was written");
    CHECK(f.modified.hour == 14 && f.modified.minute == 30
          && f.modified.second == 45,
          "to the second, which fat could not manage, it kept them in "
          "twos");

    /*
     * a write past twelve blocks, so the driver has to allocate an
     * indirect block of its own rather than only read one
     */
    {
        struct ext4_file big;
        CHECK(ext4_create(&fs, "grown.bin", 0644, 0, 0, &big), "a file to grow");

        static uint8_t lump[40000];
        for (size_t i = 0; i < sizeof lump; i++) {
            lump[i] = (uint8_t)((i * 31 + 17) & 0xff);
        }
        CHECK(ext4_write(&fs, &big, 0, lump, sizeof lump)
              == (int64_t)sizeof lump,
              "forty kilobytes are written");

        CHECK(ext4_lookup(&fs, "grown.bin", &f), "and it is found");
        CHECK(f.size == sizeof lump, "at the right size");

        text = slurp(&fs, &f, &len);
        bool right = (text != NULL && len == sizeof lump);
        for (uint64_t i = 0; right && i < len; i++) {
            if ((uint8_t)text[i] != lump[i]) {
                right = false;
            }
        }
        CHECK(right,
              "and reads back byte for byte, which means the driver "
              "allocated the indirect block as well as read one");
        free(text);

        /*
         * cut short, the head stays and the blocks past it come back;
         * grown again, what is past the old end reads as zeroes
         */
        uint64_t u_full_used, u_cut_used, u_total;
        CHECK(ext4_usage(&fs, &u_full_used, &u_total), "usage counts");
        CHECK(ext4_truncate(&fs, &big, 13000) && big.size == 13000,
              "a file is cut short");
        CHECK(ext4_usage(&fs, &u_cut_used, &u_total)
              && u_cut_used < u_full_used,
              "and the blocks past the new end are given back");
        CHECK(ext4_lookup(&fs, "grown.bin", &f), "it is found");
        text = slurp(&fs, &f, &len);
        right = text != NULL && len == 13000 && memcmp(text, lump, 13000) == 0;
        CHECK(right, "holding the head it had, and nothing more");
        free(text);

        CHECK(ext4_truncate(&fs, &big, 20000) && big.size == 20000,
              "made longer, it is longer");
        CHECK(ext4_lookup(&fs, "grown.bin", &f), "and found");
        text = slurp(&fs, &f, &len);
        right = text != NULL && len == 20000
                && memcmp(text, lump, 13000) == 0;
        for (uint64_t u_at = 13000; right && u_at < len; u_at++) {
            right = text[u_at] == 0;
        }
        CHECK(right, "with zeroes past the old end, not what was there");
        free(text);

        CHECK(ext4_truncate(&fs, &big, 0) && big.size == 0
              && ext4_lookup(&fs, "grown.bin", &f) && f.size == 0,
              "and emptied, it is empty");
        CHECK(ext4_write(&fs, &big, 0, lump, 100) == 100,
              "and can be written again");
        CHECK(fsck_clean(&fs, &fd),
              "and the checker finds nothing wrong with any of it");
    }

    /*
     * one file written front to back is one extent however large, since
     * the allocator hands back the block after the last one, which is
     * the whole reason extents are worth having and also why they are
     * easy to think are working when they are not.
     *
     * so this interleaves. two files growing a block at a time take
     * turns, and neither gets a contiguous run: every append starts a
     * new extent. four of them fill the inode's sixty bytes, and the
     * fifth is the one that matters, the tree has to grow a level,
     * moving what was in the inode into a leaf block and leaving an
     * index behind. that is the only place the shape of the tree ever
     * changes, and it happens once per file, and if it is wrong the
     * file is fine right up until it is not
     */
    {
        struct ext4_file a, b;
        CHECK(ext4_create(&fs, "torn-a.bin", 0644, 0, 0, &a), "two files");
        CHECK(ext4_create(&fs, "torn-b.bin", 0644, 0, 0, &b), "growing together");

        static uint8_t chunk[1024];
        int written = 0;
        for (int round = 0; round < 12; round++) {
            for (size_t i = 0; i < sizeof chunk; i++) {
                chunk[i] = (uint8_t)((round * 7 + i * 3 + 1) & 0xff);
            }
            if (ext4_write(&fs, &a, (uint64_t)round * sizeof chunk, chunk,
                           sizeof chunk) == (int64_t)sizeof chunk) {
                written++;
            }
            /*
             * b's block lands between two of a's, so a's next one
             * cannot continue the run it was in
             */
            ext4_write(&fs, &b, (uint64_t)round * sizeof chunk, chunk,
                       sizeof chunk);
        }
        CHECK(written == 12, "twelve blocks apiece, a block at a time");

        CHECK(ext4_lookup(&fs, "torn-a.bin", &f), "the torn file is found");
        CHECK(f.size == 12 * sizeof chunk, "at the size it was written to");

        text = slurp(&fs, &f, &len);
        bool right = (text != NULL && len == 12 * sizeof chunk);
        for (uint64_t i = 0; right && i < len; i++) {
            uint64_t round = i / sizeof chunk;
            uint8_t want = (uint8_t)((round * 7 + (i % sizeof chunk) * 3 + 1)
                                     & 0xff);
            if ((uint8_t)text[i] != want) {
                right = false;
            }
        }
        CHECK(right,
              "and reads back byte for byte, through a tree that had to "
              "grow a level to describe it");
        free(text);

        /* cut in the middle of a tree a level deep, it keeps its head */
        CHECK(ext4_truncate(&fs, &a, 5 * sizeof chunk + 100)
              && ext4_lookup(&fs, "torn-a.bin", &f)
              && f.size == 5 * sizeof chunk + 100,
              "a torn file is cut through its tree");
        text = slurp(&fs, &f, &len);
        right = text != NULL && len == 5 * sizeof chunk + 100;
        for (uint64_t u_at = 0; right && u_at < len; u_at++) {
            uint64_t u_round = u_at / sizeof chunk;
            uint8_t u_want = (uint8_t)((u_round * 7
                                        + (u_at % sizeof chunk) * 3 + 1)
                                       & 0xff);
            right = (uint8_t)text[u_at] == u_want;
        }
        CHECK(right, "and what stays reads back as it was");
        free(text);
        CHECK(fsck_clean(&fs, &fd),
              "and the tree it leaves is one the checker accepts");

        /* and it can be given back. */
        uint64_t before_used, before_total;
        CHECK(ext4_usage(&fs, &before_used, &before_total), "usage counts");
        CHECK(ext4_unlink(&fs, "torn-a.bin"), "the torn file is removed");
        CHECK(ext4_unlink(&fs, "torn-b.bin"), "and so is the other");
        uint64_t after_used, after_total;
        CHECK(ext4_usage(&fs, &after_used, &after_total), "and counts again");
        CHECK(after_used < before_used,
              "and the blocks came back, the runs and the leaf holding "
              "them both");
    }



    CHECK(ext4_chmod(&fs, "fresh.txt", 0600), "a file can be chmodded");
    CHECK(ext4_lookup(&fs, "fresh.txt", &f), "and found");
    CHECK((f.mode & 0777) == 0600, "with the new mode");
    CHECK((f.mode & EXT4_S_IFMT) == EXT4_S_IFREG,
          "and it is still a regular file, chmod changes permissions, "
          "not what something is");

    CHECK(ext4_chown(&fs, "fresh.txt", 1000, 1000), "and chowned");
    CHECK(ext4_lookup(&fs, "fresh.txt", &f), "and found");
    CHECK(f.uid == 1000 && f.gid == 1000, "with the new owner");
    CHECK((f.mode & 0777) == 0600, "and the mode it already had");



    CHECK(ext4_mkdir(&fs, "made", 0755, 0, 0), "a directory is made");
    CHECK(ext4_lookup(&fs, "made", &f), "and found");
    CHECK(f.is_dir, "and is one");
    CHECK(f.links == 2, "with the two links every new directory has");

    CHECK(ext4_create(&fs, "made/inside.txt", 0644, 0, 0, &made),
          "and something can be put in it");
    CHECK(ext4_write(&fs, &made, 0, "deeper\n", 7) == 7, "and written");
    CHECK(ext4_lookup(&fs, "made/inside.txt", &f), "and found by path");

    CHECK(!ext4_rmdir(&fs, "made"), "a directory with something in it stays");
    CHECK(ext4_unlink(&fs, "made/inside.txt"), "until it is emptied");
    CHECK(ext4_rmdir(&fs, "made"), "and then it goes");
    CHECK(!ext4_lookup(&fs, "made", &f), "and is gone");

    CHECK(!ext4_unlink(&fs, "notes"), "a directory is not a file to unlink");
    CHECK(!ext4_rmdir(&fs, "hello.txt"), "nor a file a directory to remove");

    /* a symlink made by the driver rather than the formatter */
    CHECK(ext4_symlink(&fs, "shortcut", "notes/deep.txt", 0, 0),
          "a symlink can be made");
    {
        char target[256];
        CHECK(ext4_lookup_nofollow(&fs, "shortcut", &f), "and found");
        CHECK(f.is_symlink, "and is one");
        CHECK(ext4_readlink(&fs, &f, target, sizeof target)
              && strcmp(target, "notes/deep.txt") == 0, "pointing where it was told");
        CHECK(ext4_lookup(&fs, "shortcut", &f) && !f.is_symlink,
              "and following it arrives somewhere real");
    }

    /*
     * device nodes: an inode with a type and a number and no blocks, the
     * number where blocks would be, which a reader that took it for
     * block numbers would make a broken filesystem of
     */
    CHECK(ext4_mknod(&fs, "null", EXT4_S_IFCHR | 0666, 0, 0, 1 << 8 | 3)
          && ext4_lookup(&fs, "null", &f)
          && (f.mode & EXT4_S_IFMT) == EXT4_S_IFCHR && f.rdev == (1 << 8 | 3)
          && (f.mode & 0777) == 0666 && f.size == 0,
          "a character device is made, with its number and no bytes");
    CHECK(ext4_mknod(&fs, "wide", EXT4_S_IFBLK | 0600, 0, 0, 259 << 8 | 7)
          && ext4_lookup(&fs, "wide", &f)
          && (f.mode & EXT4_S_IFMT) == EXT4_S_IFBLK && f.rdev == (259 << 8 | 7),
          "and a block device whose major is wider than a byte keeps it");
    CHECK(!ext4_mknod(&fs, "null", EXT4_S_IFCHR | 0666, 0, 0, 1 << 8 | 5)
          && !ext4_mknod(&fs, "plain", EXT4_S_IFREG | 0644, 0, 0, 0),
          "a name taken is not made again, and a file is not a node");
    CHECK(fsck_clean(&fs, &fd),
          "and the checker takes their numbers for what they are");
    CHECK(ext4_unlink(&fs, "null") && ext4_unlink(&fs, "wide")
          && !ext4_lookup(&fs, "null", &f),
          "they go with nothing of theirs to free");
    CHECK(fsck_clean(&fs, &fd), "and leave nothing behind");



    CHECK(ext4_create(&fs, "before.txt", 0644, 0, 0, &made), "a file to rename");
    CHECK(ext4_write(&fs, &made, 0, "same bytes\n", 11) == 11, "with contents");
    CHECK(ext4_lookup(&fs, "before.txt", &f), "found");
    uint32_t same_ino = f.ino;

    CHECK(ext4_rename(&fs, "before.txt", "after.txt"), "it renames");
    CHECK(!ext4_lookup(&fs, "before.txt", &f), "the old name is gone");
    CHECK(ext4_lookup(&fs, "after.txt", &f), "the new one is there");
    CHECK(f.ino == same_ino,
          "and it is the very same inode, a rename moves a name, and "
          "nothing else moved at all");

    CHECK(ext4_rename(&fs, "after.txt", "notes/moved.txt"),
          "and it can move to another directory");
    CHECK(ext4_lookup(&fs, "notes/moved.txt", &f), "arriving there");
    CHECK(f.ino == same_ino, "still the same inode");

    /*
     * onto a name that is taken: what had it loses it, in the same
     * transaction, freed, or kept as an orphan while something holds it,
     * a file for a file and an empty directory for a directory. and a
     * directory moved to another parent names it in its .., and the
     * parents' counts follow it, which the checker holds them to
     */
    {
        static uint8_t s_arr_old[3000];
        memset(s_arr_old, 'o', sizeof s_arr_old);
        struct ext4_file taken, mover, held, kept;
        CHECK(ext4_create(&fs, "taken.txt", 0644, 0, 0, &taken)
              && ext4_write(&fs, &taken, 0, s_arr_old, sizeof s_arr_old)
                 == (int64_t)sizeof s_arr_old
              && ext4_create(&fs, "mover.txt", 0644, 0, 0, &mover)
              && ext4_write(&fs, &mover, 0, "moved\n", 6) == 6,
              "a name is taken, and another file is made");
        uint32_t u_free = fs.free_blocks;
        uint32_t u_free_inodes = fs.free_inodes;
        CHECK(ext4_rename(&fs, "mover.txt", "taken.txt")
              && ext4_lookup(&fs, "taken.txt", &f) && f.ino == mover.ino
              && f.size == 6 && !ext4_lookup(&fs, "mover.txt", &f),
              "a file renamed onto the taken name has it");
        CHECK(fs.free_inodes == u_free_inodes + 1
              && fs.free_blocks > u_free && fsck_clean(&fs, &fd),
              "and the file that had it is freed, and the disk is clean");

        CHECK(ext4_create(&fs, "held.txt", 0644, 0, 0, &held)
              && ext4_write(&fs, &held, 0, s_arr_old, sizeof s_arr_old)
                 == (int64_t)sizeof s_arr_old
              && ext4_create(&fs, "keeper.txt", 0644, 0, 0, &kept)
              && ext4_rename_keep(&fs, "keeper.txt", "held.txt")
              && ext4_lookup(&fs, "held.txt", &f) && f.ino == kept.ino,
              "one renamed onto a name a held file has takes it");
        uint8_t arr_got[sizeof s_arr_old];
        CHECK(fs.u_last_orphan == held.ino
              && ext4_read(&fs, &held, 0, arr_got, sizeof arr_got)
                 == (int64_t)sizeof arr_got
              && memcmp(arr_got, s_arr_old, sizeof arr_got) == 0
              && fsck_clean(&fs, &fd),
              "and the held one is an orphan, still read through what "
              "holds it");
        CHECK(ext4_forget(&fs, held.ino) && fs.u_last_orphan == 0
              && fsck_clean(&fs, &fd),
              "until it is forgotten");

        CHECK(ext4_mkdir(&fs, "empty-dir", 0755, 0, 0)
              && ext4_mkdir(&fs, "full-dir", 0755, 0, 0)
              && ext4_create(&fs, "full-dir/in.txt", 0644, 0, 0, &f)
              && ext4_mkdir(&fs, "mover-dir", 0755, 0, 0)
              && ext4_create(&fs, "mover-dir/inside.txt", 0644, 0, 0, &f),
              "directories are made, one empty, two not");
        CHECK(!ext4_rename(&fs, "mover-dir", "full-dir")
              && !ext4_rename(&fs, "taken.txt", "empty-dir")
              && !ext4_rename(&fs, "mover-dir", "taken.txt"),
              "a directory is not renamed onto one with names in it, nor "
              "a file onto a directory, nor a directory onto a file");
        CHECK(ext4_rename(&fs, "mover-dir", "empty-dir")
              && ext4_lookup(&fs, "empty-dir/inside.txt", &f)
              && !ext4_lookup(&fs, "mover-dir", &f) && fsck_clean(&fs, &fd),
              "a directory renamed onto an empty one has its name");
        CHECK(ext4_rename(&fs, "empty-dir", "full-dir/moved-dir")
              && ext4_lookup(&fs, "full-dir/moved-dir/inside.txt", &f)
              && fsck_clean(&fs, &fd),
              "and moved into another, names it in its .., and the counts "
              "of both parents follow it");
        CHECK(ext4_rename(&fs, "full-dir/moved-dir", "notes/moved-dir")
              && ext4_mkdir(&fs, "notes/last-dir", 0755, 0, 0)
              && ext4_rename(&fs, "notes/moved-dir", "notes/last-dir")
              && fsck_clean(&fs, &fd),
              "from one directory to another, and onto an empty one there");
        CHECK(ext4_mkdir(&fs, "notes/last-dir/deeper", 0755, 0, 0)
              && !ext4_rename(&fs, "notes/last-dir", "notes/last-dir/deeper/x")
              && !ext4_rename(&fs, "notes/last-dir", "notes/last-dir/x")
              && ext4_lookup(&fs, "notes/last-dir/inside.txt", &f)
              && fsck_clean(&fs, &fd),
              "and never into itself, or anywhere under itself");
    }


    {
        struct ext4 ro;
        CHECK(ext4_mount(&ro, img_read, NULL, &fd), "a read-only mount works");
        CHECK(ext4_lookup(&ro, "hello.txt", &f), "and reads");

        struct ext4_file nope;
        CHECK(!ext4_create(&ro, "no.txt", 0644, 0, 0, &nope), "but makes nothing");
        CHECK(!ext4_mkdir(&ro, "nodir", 0755, 0, 0), "no directories");
        CHECK(!ext4_unlink(&ro, "hello.txt"), "removes nothing");
        CHECK(!ext4_chmod(&ro, "hello.txt", 0600), "changes no permissions");
        CHECK(!ext4_chown(&ro, "hello.txt", 1, 1), "and no owners");
        CHECK(!ext4_symlink(&ro, "l", "hello.txt", 0, 0), "and links nothing");
    }



    /*
     * a directory grown a block at a time, with a block of another file
     * taken between each, until its runs no longer fit in its inode and
     * its extent tree has an index node above them, as a directory that
     * has names made and removed in it for a while does. the checker
     * reads it the way the driver does, every name in it reached
     */
    {
        static const uint8_t s_arr_block[1024];
        char arr_name[64 + 210];
        bool b_made = ext4_mkdir(&fs, "deep", 0755, 0, 0);
        for (int i_at = 0; b_made && i_at < 64; i_at++) {
            struct ext4_file spacer;
            snprintf(arr_name, sizeof arr_name, "deep/%0200d", i_at);
            b_made = ext4_create(&fs, arr_name, 0644, 0, 0, &f);
            snprintf(arr_name, sizeof arr_name, "spacer-%d", i_at);
            b_made = b_made
                     && ext4_create(&fs, arr_name, 0644, 0, 0, &spacer)
                     && ext4_write(&fs, &spacer, 0, s_arr_block,
                                   sizeof s_arr_block)
                        == (int64_t)sizeof s_arr_block;
        }
        snprintf(arr_name, sizeof arr_name, "deep/%0200d", 63);
        CHECK(b_made && ext4_lookup(&fs, arr_name, &f),
              "a directory grows a block at a time, between another "
              "file's blocks, and its last name is found");
        CHECK(fsck_clean(&fs, &fd),
              "and the checker reads it through the index node its runs "
              "need, and calls the disk clean");
    }



    /*
     * files whose last names go while something holds them: whole, on
     * the list of orphans, read through what holds them, and off the list
     * when they are forgotten, from the middle of it as well as its head.
     * and a machine that stops with one still held: a second mount of
     * the image, with the first one simply abandoned, is the next boot,
     * and it frees what was left on the list
     */
    {
        static uint8_t s_arr_put[5000], s_arr_got[5000];
        for (size_t sz_at = 0; sz_at < sizeof s_arr_put; sz_at++) {
            s_arr_put[sz_at] = (uint8_t)(sz_at * 7 + 1);
        }
        uint32_t u_free = fs.free_blocks;
        uint32_t u_free_inodes = fs.free_inodes;
        struct ext4_file older, newer;
        CHECK(ext4_create(&fs, "orphan-older.bin", 0644, 0, 0, &older)
              && ext4_write(&fs, &older, 0, s_arr_put, 5000) == 5000
              && ext4_create(&fs, "orphan-newer.bin", 0644, 0, 0, &newer)
              && ext4_write(&fs, &newer, 0, s_arr_put, 5000) == 5000,
              "two files are made");
        CHECK(fs.u_last_orphan == 0 && ext4_unlink_keep(&fs, "orphan-older.bin")
              && ext4_unlink_keep(&fs, "orphan-newer.bin"),
              "and lose their names while they are held");
        CHECK(!ext4_lookup(&fs, "orphan-older.bin", &f)
              && !ext4_lookup(&fs, "orphan-newer.bin", &f)
              && fs.u_last_orphan == newer.ino,
              "the names are gone, and the newest is the head of the list");
        CHECK(ext4_read(&fs, &older, 0, s_arr_got, 5000) == 5000
              && memcmp(s_arr_got, s_arr_put, 5000) == 0,
              "what was in one still reads through what holds it");
        CHECK(fs.free_blocks < u_free && fs.free_inodes < u_free_inodes,
              "and nothing of either is free");
        CHECK(fsck_clean(&fs, &fd),
              "the checker calls a disk with orphans on its list clean");
        CHECK(ext4_forget(&fs, older.ino) && fs.u_last_orphan == newer.ino
              && fsck_clean(&fs, &fd),
              "the older one comes off the middle of the list, and what is "
              "left is still a list");

        struct ext4 next;
        CHECK(ext4_mount(&next, img_read, img_write, &fd),
              "the image mounts again, as if the machine had stopped");
        ext4_set_sync(&next, host_sync);
        ext4_set_clock(&next, fixed_clock);
        CHECK(ext4_start_journal(&next) && next.u_last_orphan == newer.ino,
              "with the one still held on its list");
        CHECK(ext4_free_orphans(&next) == 1 && next.u_last_orphan == 0,
              "which that mount frees");
        CHECK(next.free_blocks == u_free && next.free_inodes == u_free_inodes,
              "and every block and inode the two had is free again");
        CHECK(ext4_free_orphans(&next) == 0 && fsck_clean(&next, &fd),
              "and the list is empty, and the disk clean");
        CHECK(ext4_stop_journal(&next), "and that mount closes");
    }

    {
        /*
         * the sync goes on *after* the mount, and that is not a style
         * choice: mounting clears the struct, so a promise made before
         * it is a promise thrown away, and the journal then refuses
         * to start, which is how this was noticed
         */
        struct ext4 remount;
        CHECK(ext4_mount(&remount, img_read, img_write, &fd),
              "the image mounts again");
        ext4_set_sync(&remount, host_sync);
        CHECK(ext4_lookup(&remount, "fresh.txt", &f), "the new file is there");
        CHECK(f.uid == 1000 && (f.mode & 0777) == 0600,
              "with its owner and mode, which is the whole reason this "
              "filesystem exists");
        CHECK(ext4_lookup(&remount, "notes/moved.txt", &f), "and the moved one");
        CHECK(ext4_lookup_nofollow(&remount, "shortcut", &f) && f.is_symlink,
              "and the symlink is still a symlink");
        CHECK(!ext4_lookup(&remount, "made", &f), "and what was removed is gone");

        uint64_t used = 0, total = 0;
        CHECK(ext4_usage(&remount, &used, &total), "usage can be counted");
        CHECK(total > used && used > 0, "and is a sensible fraction of it");

        /*
         * and unmounted properly, which is the last thing a filesystem
         * ever does and the only thing that makes its log empty.
         *
         * it matters here beyond tidiness: the host suites hand this image
         * to tools/readext4.py afterwards, and what that reader should
         * find is a filesystem somebody *finished with*, a log
         * holding nothing and a superblock not asking to be recovered.
         * an image left dirty by the suite that wrote it is one nobody
         * can tell from an image left dirty by a crash
         */
        CHECK(ext4_start_journal(&remount),
              "the journal starts on the remounted image");
        CHECK(ext4_stop_journal(&remount),
              "and closes again, which is what a clean unmount is");
    }

    close(fd);

    if (failures == 0) printf("all good\n");
    return failures;
}
