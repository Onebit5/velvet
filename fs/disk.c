// SPDX-License-Identifier: GPL-2.0-only
/*
 * fs/disk.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the disk, mounted.
 */

#include <velvet/disk.h>
#include <velvet/fat32.h>
#include <velvet/ahci.h>
#include <velvet/string.h>
#include <asm/irq.h>
#include <velvet/spinlock.h>
#include <velvet/rtc.h>
#include <velvet/epoch.h>
#include <velvet/bcache.h>
#include <velvet/part.h>
#include <velvet/boot.h>
#include <velvet/kprintf.h>
#include <velvet/kmalloc.h>
#include <uapi/velvet/errno.h>

/*
 * the filesystem keeps one sector of scratch and every path through
 * it assumes nobody else is halfway through another. that was a
 * promise of a race rather than a race, and this is it being kept
 */
static struct spinlock disk_lock = SPINLOCK("disk", LOCK_RANK_DEVICE);

/* a disk is not a filesystem, and this is the same sentence one level up. */

struct mount {
    struct fat32   fat;
    struct ext4    ext;
    enum disk_kind kind;
    bool           ready;

    /* the partition it looks through, and the drive that partition is on */
    uint64_t first, sectors;
    void    *p_drive;

    int          part;          /* which entry of `table`, or -1 */
};

/* where each hangs is the namespace's to say, and it says it in fs/vfs.c */
static struct mount mounts[DISK_MOUNTS] = {
    [0 ... DISK_MOUNTS - 1] = { .part = -1 },
};

/* a slot that is no slot is one that is never ready, rather than another's */
static struct mount s_none = { .part = -1 };

static struct mount *at(size_t which)
{
    return which < DISK_MOUNTS ? &mounts[which] : &s_none;
}

/*
 * a regular file on a disk held open, by a descriptor or by the memory
 * of a program mapped from it, and how many times. its last name can go
 * while it is held, and then it is an orphan: still whole on the disk,
 * read and written through whatever holds it, and freed when the last of
 * those lets go rather than at the unlink, as a file in memory is. freed
 * at the unlink, it was a file anything still holding it went on writing
 * to, into space the disk no longer called its own, and into the next
 * file given what it had.
 *
 * the hold is by u_hold. on ext4 that is the inode, which is the file
 * and which an orphan keeps. fat has no inodes: what says which file an
 * open is, is the place of its name's record, and an orphan's place is
 * free for the next file to be named in, so the hold is a number of its
 * own, found by the place while the file has its name and by the number
 * always.
 *
 * and the hold is the one place what every open of the file has to agree
 * on is kept: how long it is, and on fat where its chain starts, which
 * is all fat has of a file but its record, and an orphan has none. each
 * open kept its own copy before, and a write through one told none of
 * the others: an open made earlier read the file short and appended into
 * the middle of it, and on fat an open of an empty file another had
 * given a first cluster since gave it a second chain, and the record the
 * first. under the lock
 */
struct held {
    struct held *p_next;
    size_t sz_slot;
    uint32_t u_hold;
    uint32_t u_opens;
    bool b_orphan;
    uint64_t u_size;
    uint32_t u_cluster;         /* the entry's: fat's first, ext4's inode */
    uint64_t u_sector;          /* fat: where its name's record is, or 0 */
    uint32_t u_offset;
};

static struct held *s_p_held;
static uint32_t s_u_fat_hold = 1;

static struct held **held_at(size_t sz_slot, uint32_t u_hold)
{
    struct held **pp_at = &s_p_held;
    while (*pp_at != NULL
           && ((*pp_at)->sz_slot != sz_slot || (*pp_at)->u_hold != u_hold)) {
        pp_at = &(*pp_at)->p_next;
    }
    return pp_at;
}

/* a fat file with its name, by where the name's record is */
static struct held **held_named(size_t sz_slot, uint64_t u_sector,
                                uint32_t u_offset)
{
    struct held **pp_at = &s_p_held;
    while (*pp_at != NULL
           && ((*pp_at)->sz_slot != sz_slot || (*pp_at)->u_sector == 0
               || (*pp_at)->u_sector != u_sector
               || (*pp_at)->u_offset != u_offset)) {
        pp_at = &(*pp_at)->p_next;
    }
    return pp_at;
}

/*
 * the hold on the file an entry is, or NULL when nothing holds it: by
 * the hold the entry's open came with, or for an entry found by name, a
 * path being truncated, by its inode on ext4, which `cluster` carries
 * there, and by its record's place on fat
 */
static struct held *held_of(size_t sz_slot, const struct disk_entry *p_entry)
{
    if (p_entry->u_hold != 0) {
        return *held_at(sz_slot, p_entry->u_hold);
    }
    return (at(sz_slot)->kind == DISK_FAT32)
           ? *held_named(sz_slot, p_entry->entry_sector,
                         p_entry->entry_offset)
           : *held_at(sz_slot, p_entry->cluster);
}

/* what the hold says of the file, over what an entry remembered of it */
static void current(const struct held *p_held, struct disk_entry *p_entry)
{
    if (p_held != NULL) {
        p_entry->size = p_held->u_size;
        p_entry->cluster = p_held->u_cluster;
        p_entry->entry_sector = p_held->u_sector;
        p_entry->entry_offset = p_held->u_offset;
    }
}

/* and what a write or a truncate made of it, kept for the next */
static void remember(struct held *p_held, const struct disk_entry *p_entry)
{
    if (p_held != NULL) {
        p_held->u_size = p_entry->size;
        p_held->u_cluster = p_entry->cluster;
    }
}

/* an orphan nothing holds any more, freed */
static void forget(struct mount *p_mount, const struct held *p_held)
{
    if (p_mount->kind == DISK_EXT4) {
        ext4_forget(&p_mount->ext, p_held->u_hold);
    } else {
        fat32_free_chain(&p_mount->fat, p_held->u_cluster);
    }
}

/* ext2 keeps seconds since 1970; fat keeps a broken-down date. */
static uint32_t ext4_now(void)
{
    /* the kept clock rather than the chip. */
    return (uint32_t)epoch_now();
}

/*
 * the filesystem keeps one sector of scratch and every path through it
 * assumes nobody else is halfway through another. two threads reading
 * at once would hand each other the wrong sector, so they do not
 */
/*
 * XXX: this is a spinlock taken with interrupts off, and it is held for
 * as long as the operation takes rather than for as long as the scratch
 * sector needs protecting. the note above is about the sector; what the
 * duration costs is the clock. disk_write_at holds this across an entire
 * write, however many blocks that is, and disk_resize holds it across
 * the whole of a resize, so the timer does not fire for the duration:
 * ticks stop, a sleep_ms in another thread overshoots, and the machine
 * is deaf and blind until the call returns. a sleeping lock would suit
 * a hold this long, or the hold could be narrowed to the sector copies
 * themselves instead of the whole call.
 */
static uint64_t enter(void)
{
    return spin_lock_irq(&disk_lock);
}
static void leave(uint64_t flags)
{
    spin_unlock_irq(&disk_lock, flags);
}

/* what the filesystem asks when it needs to stamp something. */
static void disk_now(struct fat32_time *out)
{
    /*
     * fat wants it broken down, so this is the other direction, but
     * still from the kept clock, not from the chip
     */
    struct rtc_time t;
    uint64_t now = epoch_now();
    if (now != 0) {
        epoch_to_date(now, &t);
    } else {
        rtc_read(&t);       /* before the clock was seeded */
    }
    out->year = t.year;
    out->month = t.month;
    out->day = t.day;
    out->hour = t.hour;
    out->minute = t.minute;
    out->second = t.second;
}

bool disk_ready(size_t which)
{
    return at(which)->ready;
}

enum disk_kind disk_which(size_t which)
{
    struct mount *m = at(which);
    return m->ready ? m->kind : DISK_NONE;
}

const char *disk_kind_name(size_t which)
{
    struct mount *m = at(which);
    switch (disk_which(which)) {
    /* one driver, two filesystems, and the honest answer is whichever the disk actually is. */
    case DISK_EXT4:
        return (m->ext.incompat & EXT4_INCOMPAT_EXTENTS) ? "ext4" : "ext2";
    case DISK_FAT32: return "fat32";
    default:         return "none";
    }
}

/* what a drive said it holds, for every drive, gathered at boot. */

#define DISK_PARTS_MAX 16

static struct disk_part table[DISK_PARTS_MAX];
static size_t table_count;

/* which drive carries the boot table, found during the scan above. */
static int system_drive = -1;

/* the drives and partitions as block devices, listed once the scan is done */
static void list_blocks(void);

/*
 * the view a filesystem has of its own partition: every read and write
 * it makes is shifted by where that partition starts and bounded by how
 * long it is, which is the whole of what a partition is.
 *
 * which partition comes through `ctx`, and that is the change two
 * mounts needed. it used to be a pair of file-scope numbers, which is
 * exactly the arrangement that works until there are two of something
 */
static bool view_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    const struct mount *m = ctx;
    if (lba + count > m->sectors) {
        /*
         * past the end of the partition, which is *not* the same as past
         * the end of the drive, and letting one become the other is
         * how a filesystem writes over its neighbour
         */
        return false;
    }
    return bcache_read(m->p_drive, m->first + lba, count, buf);
}

static bool view_write(void *ctx, uint64_t lba, uint32_t count,
                       const void *buf)
{
    const struct mount *m = ctx;
    if (lba + count > m->sectors) {
        return false;
    }
    return bcache_write(m->p_drive, m->first + lba, count, buf);
}

/*
 * what the journal asks of everything under it: that when it says so,
 * what has been written is *on the disk*. between this driver and the
 * platters sits the block cache, which is free to hold a write for as
 * long as it likes, exactly the freedom a journal cannot allow, so
 * emptying it is the promise, and this is where the promise is made.
 *
 * no lock is taken and none may be: every call to this comes from
 * inside a filesystem operation that is holding the disk lock already,
 * which is why `disk_sync` is not the function handed over
 */
static bool ext_sync(void *ctx)
{
    (void)ctx;
    return bcache_sync();
}

/*
 * a filesystem of the kind wanted, or of either kind for DISK_NONE, put
 * on a run of a drive's sectors. `part` is which entry of `table` that
 * run is, so it can be told what was found on it, or -1 for a run that
 * is no entry's, a drive with a table mounted whole
 */
static bool try_mount(struct mount *m, unsigned drive, uint64_t first,
                      uint64_t sectors, int part, enum disk_kind want)
{
    struct disk_part *e = (part >= 0) ? &table[part] : NULL;

    m->first = first;
    m->sectors = sectors;
    m->p_drive = ahci_drive(drive);

    /* the filesystem is handed the view rather than the drive. */
    if (want != DISK_FAT32 && ext4_mount(&m->ext, view_read, view_write, m)) {
        ext4_set_clock(&m->ext, ext4_now);

        /* and if it has a journal, replay it and start writing through it. */
        ext4_set_sync(&m->ext, ext_sync);
        ext4_start_journal(&m->ext);

        /*
         * then free what a machine that stopped left on its list of
         * files with no name, which nothing holds any more: that machine
         * held them, and it is gone
         */
        int64_t i_freed = ext4_free_orphans(&m->ext);
        if (i_freed > 0) {
            kprintf("mount      : %lld files the last machine still held "
                    "with no name are freed now\n", (long long)i_freed);
        } else if (i_freed < 0) {
            kprintf("mount      : the list of files with no name could not "
                    "be read to its end\n");
        }

        m->kind = DISK_EXT4;
        m->ready = true;
        m->part = part;
        if (e != NULL) {
            e->mountable = true;
            e->fs = (m->ext.incompat & EXT4_INCOMPAT_EXTENTS) ? "ext4"
                                                               : "ext2";
        }
        return true;
    }
    if (want != DISK_EXT4 && fat32_mount(&m->fat, view_read, view_write, m)) {
        fat32_set_clock(&m->fat, disk_now);
        m->kind = DISK_FAT32;
        m->ready = true;
        m->part = part;
        if (e != NULL) {
            e->mountable = true;
            e->fs = "fat32";
        }
        return true;
    }
    m->ready = false;
    m->part = -1;
    return false;
}

bool disk_scan(void)
{
    for (size_t i = 0; i < DISK_MOUNTS; i++) {
        memset(&mounts[i], 0, sizeof mounts[i]);
        mounts[i].part = -1;
    }
    table_count = 0;
    system_drive = -1;

    if (!ahci_init()) {
        return false;
    }
    bcache_init(ahci_read, ahci_write);

    /* every drive, and everything each of them says it holds. */
    for (size_t i = 0; i < ahci_disk_count() && table_count < DISK_PARTS_MAX;
         i++) {
        void *p_drive = ahci_drive(i);

        /* is it a boot medium? */
        if (system_drive < 0) {
            uint8_t sector[PART_SECTOR];
            if (ahci_read(p_drive, BOOT_TABLE_LBA, 1, sector)) {
                struct boot_table t;
                memcpy(&t, sector, sizeof t);
                if (t.magic == BOOT_MAGIC) {
                    system_drive = (int)i;
                }
            }
        }

        struct partition found[PART_MAX];
        enum part_scheme scheme;
        size_t n = part_scan(ahci_read, p_drive, found, PART_MAX, &scheme);

        if (n == 0) {
            /*
             * no table. an image written straight to sector zero is a
             * perfectly ordinary thing, so it gets one entry covering
             * the whole drive rather than a special case everywhere
             * above this
             */
            struct disk_part *e = &table[table_count++];
            memset(e, 0, sizeof *e);
            e->p.drive = (unsigned)i;
            e->p.first_lba = 0;
            e->p.sectors = ahci_sectors(i);
            e->p.kind = "whole drive";
            e->scheme = PART_NONE;
            e->fs = "";
            continue;
        }

        for (size_t k = 0; k < n && table_count < DISK_PARTS_MAX; k++) {
            struct disk_part *e = &table[table_count++];
            memset(e, 0, sizeof *e);
            e->p = found[k];
            e->p.drive = (unsigned)i;
            e->scheme = scheme;
            e->fs = "";
        }
    }

    /* what is mounted where is for whoever starts the system to say */
    list_blocks();
    return true;
}



size_t disk_part_count(void)
{
    return table_count;
}

bool disk_part_at(size_t index, struct disk_part *out)
{
    if (index >= table_count) {
        return false;
    }
    *out = table[index];
    return true;
}

int disk_mounted_part(size_t which)
{
    return at(which)->part;
}

/* which entry of the table a run of a drive's sectors is, or -1 */
static int part_of(unsigned drive, uint64_t first, uint64_t sectors)
{
    for (size_t i = 0; i < table_count; i++) {
        const struct partition *p = &table[i].p;
        if (p->drive == drive && p->first_lba == first
            && p->sectors == sectors) {
            return (int)i;
        }
    }
    return -1;
}

/*
 * a fat volume just mounted says it is in use, on the disk before
 * anything else is written to it, so a machine that stops with it
 * mounted leaves it saying so. one a machine left that way first has
 * what that machine left no name reaching given back. the map that takes
 * is the volume's size, so it is had before the lock and the walk made
 * under it, the way a long write is
 */
static void start_fat(struct mount *p_mount)
{
    size_t sz_map = fat32_map_bytes(&p_mount->fat);
    uint8_t *p_map = kmalloc(sz_map);
    uint64_t u_flags = enter();
    int64_t i_freed = fat32_start(&p_mount->fat, p_map,
                                  (p_map != NULL) ? sz_map : 0);
    bool b_synced = bcache_sync();
    leave(u_flags);
    kfree(p_map);
    if (i_freed > 0) {
        kprintf("mount      : %lld clusters the last machine left with no "
                "name are freed now\n", (long long)i_freed);
    } else if (i_freed < 0 || !b_synced) {
        kprintf("mount      : the clusters the last machine left with no "
                "name could not be looked for, and it stays marked in "
                "use\n");
    }
}

int disk_mount_block(const struct disk_block *p_block, enum disk_kind e_want)
{
    uint64_t flags = enter();
    int i_slot = -ENOMEM;
    /*
     * not one whose sectors are mounted already, because two mounts of
     * one filesystem are two copies of its state disagreeing about the
     * same disk
     */
    void *p_drive = ahci_drive(p_block->u_drive);
    for (size_t i = 0; i < DISK_MOUNTS; i++) {
        const struct mount *m = &mounts[i];
        if (m->ready && m->p_drive == p_drive
            && m->first < p_block->u_first + p_block->u_sectors
            && p_block->u_first < m->first + m->sectors) {
            i_slot = -EBUSY;
        }
    }
    for (size_t i = 0; i < DISK_MOUNTS && i_slot == -ENOMEM; i++) {
        struct mount *m = &mounts[i];
        if (m->ready) {
            continue;
        }
        int part = part_of(p_block->u_drive, p_block->u_first,
                           p_block->u_sectors);
        i_slot = try_mount(m, p_block->u_drive, p_block->u_first,
                           p_block->u_sectors, part, e_want)
                 ? (int)i : -EINVAL;
    }
    leave(flags);
    if (i_slot >= 0 && mounts[i_slot].kind == DISK_FAT32) {
        start_fat(&mounts[i_slot]);
    }

    if (i_slot >= 0) {
        kprintf("mount      : %s \"%s\" on %s%s\n",
                disk_kind_name((size_t)i_slot), disk_label((size_t)i_slot),
                p_block->arr_name,
                disk_journalled((size_t)i_slot)
                ? ", journalled: every change is written down before it "
                  "is made" : "");
    }
    return i_slot;
}

/*
 * and once everything written to a fat volume is on it, it says it was
 * put away, which is the one write that has to come last. under the lock
 */
static bool put_away(struct mount *p_mount)
{
    return p_mount->kind != DISK_FAT32
           || (fat32_stop(&p_mount->fat) && bcache_sync());
}

bool disk_unmount_slot(size_t which)
{
    if (which >= DISK_MOUNTS) {
        return false;
    }
    uint64_t flags = enter();
    struct mount *m = &mounts[which];
    bool ok = m->ready;
    if (ok && m->kind == DISK_EXT4 && m->ext.journal.ready) {
        ok = ext4_stop_journal(&m->ext);
    }
    ok = bcache_sync() && ok;
    if (m->ready) {
        ok = put_away(m) && ok;
    }
    m->ready = false;
    m->part = -1;
    leave(flags);
    return ok;
}



/*
 * the disk is the root now, so a path arrives already rooted at it and
 * all that is left is the leading slash fat32 has no use for
 */
static const char *below(const char *path)
{
    while (*path == '/') {
        path++;
    }
    return path;
}

static void copy_name(char *dst, const char *src)
{
    size_t i = 0;
    while (src[i] != '\0' && i < DISK_NAME_MAX - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void fill(struct disk_entry *out, const struct fat32_file *f)
{
    memset(out, 0, sizeof *out);
    copy_name(out->name, f->name);
    out->size = f->size;
    out->cluster = f->first_cluster;
    out->is_dir = f->is_dir;
    out->entry_sector = f->entry_sector;
    out->entry_offset = f->entry_offset;
    out->written = f->written;

    /* fat records no ownership and no permissions. */
    out->mode = 0644;
    out->uid = 0;
    out->gid = 0;
}

static void fill_ext4(struct disk_entry *out, const struct ext4_file *f)
{
    memset(out, 0, sizeof *out);
    copy_name(out->name, f->name);
    out->size = f->size;
    out->is_dir = f->is_dir;
    out->is_symlink = f->is_symlink;
    out->written = f->modified;
    out->mode = f->mode & 0xfff;
    out->u_type = f->mode & EXT4_S_IFMT;
    out->u_rdev = f->rdev;
    out->uid = f->uid;
    out->gid = f->gid;
    out->ino = f->ino;

    /*
     * an ext2 file is named by its inode rather than by where its
     * directory entry happens to sit, so `cluster` carries the inode
     * and the two `entry_` fields have nothing to say
     */
    out->cluster = f->ino;
}




bool disk_lookup(size_t which, const char *path, struct disk_entry *out)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    bool ok;
    if (m->kind == DISK_EXT4) {
        struct ext4_file f;
        ok = ext4_lookup(&m->ext, below(path), &f);
        if (ok) fill_ext4(out, &f);
    } else {
        struct fat32_file f;
        ok = fat32_lookup(&m->fat, below(path), &f);
        if (ok) fill(out, &f);
    }
    leave(flags);
    return ok;
}

bool disk_lookup_nofollow(size_t which, const char *path,
                          struct disk_entry *out)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    bool ok;
    if (m->kind == DISK_EXT4) {
        struct ext4_file f;
        ok = ext4_lookup_nofollow(&m->ext, below(path), &f);
        if (ok) fill_ext4(out, &f);
    } else {
        /*
         * fat has no symlinks, so there is nothing a lookup could
         * follow and this is the same question
         */
        struct fat32_file f;
        ok = fat32_lookup(&m->fat, below(path), &f);
        if (ok) fill(out, &f);
    }
    leave(flags);
    return ok;
}

bool disk_readlink(size_t which, const char *path, char *out, size_t size)
{
    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        return false;
    }
    uint64_t flags = enter();
    struct ext4_file f;
    bool ok = ext4_lookup_nofollow(&m->ext, below(path), &f)
           && ext4_readlink(&m->ext, &f, out, size);
    leave(flags);
    return ok;
}

bool disk_readdir(size_t which, const char *path, size_t index,
                  struct disk_entry *out)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();

    bool ok;
    if (m->kind == DISK_EXT4) {
        struct ext4_file dir;
        ok = ext4_lookup(&m->ext, below(path), &dir) && dir.is_dir;
        if (ok) {
            struct ext4_file f;
            ok = ext4_readdir(&m->ext, dir.ino, index, &f);
            if (ok) fill_ext4(out, &f);
        }
    } else {
        struct fat32_file dir;
        ok = fat32_lookup(&m->fat, below(path), &dir) && dir.is_dir;
        if (ok) {
            struct fat32_file f;
            ok = fat32_readdir(&m->fat, dir.first_cluster, index, &f);
            if (ok) fill(out, &f);
        }
    }

    leave(flags);
    return ok;
}

int64_t disk_read(size_t sz_which, const struct disk_entry *p_entry,
                  uint64_t u_offset, void *p_buf, uint64_t u_len)
{
    struct mount *m = at(sz_which);
    if (!m->ready) {
        return -1;
    }
    uint64_t flags = enter();
    struct disk_entry e = *p_entry;
    current(held_of(sz_which, &e), &e);
    if (u_offset >= e.size) {
        leave(flags);
        return 0;
    }
    if (u_len > e.size - u_offset) {
        u_len = e.size - u_offset;
    }

    int64_t n;
    if (m->kind == DISK_EXT4) {
        /*
         * on ext2 a descriptor remembers the inode number, which is
         * the file's identity rather than a place on the disk
         */
        struct ext4_file f;
        memset(&f, 0, sizeof f);
        f.ino = e.cluster;
        f.size = e.size;
        n = ext4_read(&m->ext, &f, u_offset, p_buf, u_len);
    } else {
        /*
         * and on fat where the file starts and how big it is, which is
         * all fat32_read needs to find any byte of it
         */
        struct fat32_file f;
        memset(&f, 0, sizeof f);
        f.first_cluster = e.cluster;
        f.size = (uint32_t)e.size;
        f.is_dir = false;
        n = fat32_read(&m->fat, &f, u_offset, p_buf, u_len);
    }
    leave(flags);
    return n;
}

bool disk_create(size_t which, const char *path, uint32_t u_mode,
                 uint32_t u_uid, uint32_t u_gid, struct disk_entry *out)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    bool ok;
    if (m->kind == DISK_EXT4) {
        struct ext4_file f;
        ok = ext4_create(&m->ext, below(path), u_mode, u_uid, u_gid, &f);
        if (ok) fill_ext4(out, &f);
    } else {
        struct fat32_file f;
        ok = fat32_create(&m->fat, below(path), &f);
        if (ok) fill(out, &f);
    }
    leave(flags);
    return ok;
}

int64_t disk_write_at(size_t which, struct disk_entry *e, uint64_t offset,
                      const void *buf, uint64_t len)
{
    struct mount *m = at(which);
    if (!m->ready || e->is_dir) {
        return -1;
    }
    uint64_t flags = enter();
    struct held *p_held = held_of(which, e);
    current(p_held, e);
    int64_t n;
    if (m->kind == DISK_EXT4) {
        struct ext4_file f;
        memset(&f, 0, sizeof f);
        f.ino = e->cluster;
        f.size = e->size;
        n = ext4_write(&m->ext, &f, offset, buf, len);
        e->size = f.size;
    } else {
        /*
         * rebuild what the filesystem wants out of what the descriptor
         * remembered. an orphan has no record to go back to, so its
         * write corrects none; one that is no orphan and has no record
         * is nothing this can write. what the write made of the file is
         * kept whatever it returns: one that ran out of room part of the
         * way may have given an empty file its first cluster, which the
         * record has been told of, and which the next write must not
         * give it again
         */
        struct fat32_file f;
        memset(&f, 0, sizeof f);
        f.first_cluster = e->cluster;
        f.size = (uint32_t)e->size;
        f.is_dir = false;
        f.attr = FAT32_ATTR_ARCHIVE;
        f.entry_sector = e->entry_sector;
        f.entry_offset = e->entry_offset;
        n = (f.entry_sector != 0 || (p_held != NULL && p_held->b_orphan))
            ? fat32_write(&m->fat, &f, offset, buf, len) : -1;
        e->size = f.size;
        e->cluster = f.first_cluster;
    }
    remember(p_held, e);
    leave(flags);
    return n;
}

bool disk_truncate(size_t sz_which, struct disk_entry *p_entry,
                   uint64_t u_size)
{
    struct mount *p_mount = at(sz_which);
    if (!p_mount->ready || p_entry->is_dir) {
        return false;
    }
    uint64_t u_flags = enter();
    struct held *p_held = held_of(sz_which, p_entry);
    current(p_held, p_entry);
    bool b_ok;
    if (p_mount->kind == DISK_EXT4) {
        struct ext4_file file;
        memset(&file, 0, sizeof file);
        file.ino = p_entry->cluster;
        file.size = p_entry->size;
        b_ok = ext4_truncate(&p_mount->ext, &file, u_size);
        p_entry->size = file.size;
    } else {
        /* an orphan's, and one cut short, the way a write's are, above */
        struct fat32_file file;
        memset(&file, 0, sizeof file);
        file.first_cluster = p_entry->cluster;
        file.size = (uint32_t)p_entry->size;
        file.attr = FAT32_ATTR_ARCHIVE;
        file.entry_sector = p_entry->entry_sector;
        file.entry_offset = p_entry->entry_offset;
        b_ok = (file.entry_sector != 0
                || (p_held != NULL && p_held->b_orphan))
               && fat32_truncate(&p_mount->fat, &file, u_size);
        p_entry->size = file.size;
        p_entry->cluster = file.first_cluster;
    }
    remember(p_held, p_entry);
    leave(u_flags);
    return b_ok;
}

bool disk_mkdir(size_t which, const char *path, uint32_t u_mode,
                uint32_t u_uid, uint32_t u_gid)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    bool ok = (m->kind == DISK_EXT4)
              ? ext4_mkdir(&m->ext, below(path), u_mode, u_uid, u_gid)
              : fat32_mkdir(&m->fat, below(path));
    leave(flags);
    return ok;
}

bool disk_rmdir(size_t which, const char *path)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    bool ok = (m->kind == DISK_EXT4) ? ext4_rmdir(&m->ext, below(path))
                                  : fat32_rmdir(&m->fat, below(path));
    leave(flags);
    return ok;
}

bool disk_unlink(size_t which, const char *path)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    bool ok;
    if (m->kind == DISK_EXT4) {
        struct ext4_file f;
        struct held *p_held =
            ext4_lookup_nofollow(&m->ext, below(path), &f)
            ? *held_at(which, f.ino) : NULL;
        ok = (p_held != NULL) ? ext4_unlink_keep(&m->ext, below(path))
                              : ext4_unlink(&m->ext, below(path));
        if (ok && p_held != NULL) {
            p_held->b_orphan = true;
        }
    } else {
        /*
         * a held one keeps its chain, and its hold forgets where its
         * name was, so the next file named there is not this one
         */
        struct fat32_file f;
        struct held *p_held =
            fat32_lookup(&m->fat, below(path), &f)
            ? *held_named(which, f.entry_sector, f.entry_offset) : NULL;
        ok = (p_held != NULL) ? fat32_unlink_keep(&m->fat, below(path))
                              : fat32_unlink(&m->fat, below(path));
        if (ok && p_held != NULL) {
            p_held->b_orphan = true;
            p_held->u_sector = 0;
            p_held->u_offset = 0;
        }
    }
    leave(flags);
    return ok;
}

bool disk_hold(size_t sz_which, const struct disk_entry *p_entry,
               uint32_t *p_hold)
{
    struct mount *p_mount = at(sz_which);
    *p_hold = 0;
    if (!p_mount->ready) {
        return true;
    }
    bool b_fat = p_mount->kind == DISK_FAT32;
    struct held *p_new = kmalloc(sizeof *p_new);
    uint64_t u_flags = enter();
    struct held **pp_at = b_fat ? held_named(sz_which, p_entry->entry_sector,
                                             p_entry->entry_offset)
                                : held_at(sz_which, p_entry->ino);
    if (*pp_at == NULL && p_new != NULL) {
        *p_new = (struct held){
            .sz_slot = sz_which,
            .u_hold = b_fat ? s_u_fat_hold++ : p_entry->ino,
            .u_size = p_entry->size,
            .u_cluster = p_entry->cluster,
            .u_sector = b_fat ? p_entry->entry_sector : 0,
            .u_offset = b_fat ? p_entry->entry_offset : 0,
        };
        *pp_at = p_new;
        p_new = NULL;
    }
    bool b_held = *pp_at != NULL;
    if (b_held) {
        (*pp_at)->u_opens++;
        *p_hold = (*pp_at)->u_hold;
    }
    leave(u_flags);
    kfree(p_new);
    return b_held;
}

void disk_let_go(size_t sz_which, uint32_t u_hold)
{
    struct mount *p_mount = at(sz_which);
    struct held *p_gone = NULL;
    if (u_hold == 0) {
        return;
    }
    uint64_t u_flags = enter();
    struct held **pp_at = held_at(sz_which, u_hold);
    if (*pp_at != NULL && --(*pp_at)->u_opens == 0) {
        p_gone = *pp_at;
        *pp_at = p_gone->p_next;
        if (p_gone->b_orphan && p_mount->ready) {
            forget(p_mount, p_gone);
        }
    }
    leave(u_flags);
    kfree(p_gone);
}

void disk_refresh(size_t sz_which, struct disk_entry *p_entry)
{
    struct mount *p_mount = at(sz_which);
    if (!p_mount->ready) {
        return;
    }
    uint64_t u_flags = enter();
    current(held_of(sz_which, p_entry), p_entry);
    leave(u_flags);
}

bool disk_rename(size_t which, const char *from, const char *to)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    /*
     * a name that is taken loses the file that had it, which something
     * may hold: held, it is kept, an orphan, as an unlink keeps one
     */
    if (m->kind == DISK_EXT4) {
        struct ext4_file moved, taken;
        bool b_two = ext4_lookup_nofollow(&m->ext, below(to), &taken)
                     && ext4_lookup_nofollow(&m->ext, below(from), &moved)
                     && moved.ino != taken.ino;
        struct held *p_taken = b_two ? *held_at(which, taken.ino) : NULL;
        bool b_ok = (p_taken != NULL)
                    ? ext4_rename_keep(&m->ext, below(from), below(to))
                    : ext4_rename(&m->ext, below(from), below(to));
        if (b_ok && p_taken != NULL) {
            p_taken->b_orphan = true;
        }
        leave(flags);
        return b_ok;
    }
    /*
     * on fat the record of the name moves, and a hold on the file goes
     * with it, so an open after the rename is the same file as one
     * before it, and a write through either corrects the record the
     * name is in now. onto a name that is taken, the record that had it
     * is the moved file's from then on, and a hold on the file it was
     * the record of forgets where its name was
     */
    struct fat32_file f, taken;
    memset(&f, 0, sizeof f);
    struct held *p_held = fat32_lookup(&m->fat, below(from), &f)
                          ? *held_named(which, f.entry_sector, f.entry_offset)
                          : NULL;
    struct held *p_taken =
        (fat32_lookup(&m->fat, below(to), &taken)
         && (taken.entry_sector != f.entry_sector
             || taken.entry_offset != f.entry_offset))
        ? *held_named(which, taken.entry_sector, taken.entry_offset) : NULL;
    bool ok = (p_taken != NULL)
              ? fat32_rename_keep(&m->fat, below(from), below(to))
              : fat32_rename(&m->fat, below(from), below(to));
    if (ok && p_taken != NULL) {
        p_taken->b_orphan = true;
        p_taken->u_sector = 0;
        p_taken->u_offset = 0;
    }
    if (ok && p_held != NULL && fat32_lookup(&m->fat, below(to), &f)) {
        p_held->u_sector = f.entry_sector;
        p_held->u_offset = f.entry_offset;
    }
    leave(flags);
    return ok;
}

/* all three answer false on a fat disk, and say so rather than pretending. */
bool disk_chmod(size_t which, const char *path, uint32_t mode)
{
    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        return false;
    }
    uint64_t flags = enter();
    bool ok = ext4_chmod(&m->ext, below(path), mode);
    leave(flags);
    return ok;
}

bool disk_chown(size_t which, const char *path, uint32_t uid, uint32_t gid)
{
    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        return false;
    }
    uint64_t flags = enter();
    bool ok = ext4_chown(&m->ext, below(path), uid, gid);
    leave(flags);
    return ok;
}

bool disk_symlink(size_t which, const char *path, const char *target,
                  uint32_t u_uid, uint32_t u_gid)
{
    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        return false;
    }
    uint64_t flags = enter();
    bool ok = ext4_symlink(&m->ext, below(path), target, u_uid, u_gid);
    leave(flags);
    return ok;
}

bool disk_mknod(size_t which, const char *path, uint32_t u_mode,
                uint32_t u_uid, uint32_t u_gid, uint32_t u_rdev)
{
    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        return false;           /* fat has no type to give a name but file */
    }
    uint64_t flags = enter();
    bool ok = ext4_mknod(&m->ext, below(path), u_mode, u_uid, u_gid, u_rdev);
    leave(flags);
    return ok;
}

/* everything the cache is holding, onto the drives. */
bool disk_sync(void)
{
    /*
     * one cache under every drive, so this is one question however many
     * filesystems are hanging off it, and whether any is: a program
     * writing a drive by the byte leaves its blocks there too. a cache
     * nothing was ever put in has nothing to write
     */
    uint64_t flags = enter();
    bool ok = bcache_sync();
    leave(flags);
    return ok;
}


/*
 * the machine going down is the last close of every file on its disks.
 * an orphan something still holds, because the program holding it has
 * not been let go of yet, is freed with the rest of the disk rather than
 * left whole at a link count of 0 for the next mount to find. under the
 * lock
 */
static void forget_orphans(size_t sz_which)
{
    for (struct held *p_held = s_p_held; p_held != NULL;
         p_held = p_held->p_next) {
        if (p_held->sz_slot == sz_which && p_held->b_orphan) {
            forget(&mounts[sz_which], p_held);
            p_held->b_orphan = false;
        }
    }
}

/*
 * the disk is finished with: the last of what is in memory goes out,
 * and the log is closed behind it.
 *
 * closing the log is what makes the difference between a filesystem
 * that was *unmounted* and one that merely stopped being written to.
 * the first replays nothing next time and the second replays whatever
 * the log still holds, harmless, but a walk the machine did not need
 * to make, and a `recover` flag left set that tells every other system
 * this disk was left in a state nobody knows.
 *
 * after this the filesystem is read-only, which is the point: there is
 * no longer a log to write through, and the only thing that may happen
 * next is the machine stopping
 */
bool disk_unmount(void)
{
    uint64_t flags = enter();
    bool ok = true;
    /*
     * every mount, and the work one first: it is the one somebody was
     * using, and the root is the one the machine needs last
     */
    for (size_t i = DISK_MOUNTS; i-- > 0;) {
        struct mount *m = &mounts[i];
        if (m->ready) {
            forget_orphans(i);
        }
        if (m->ready && m->kind == DISK_EXT4 && m->ext.journal.ready) {
            ok = ext4_stop_journal(&m->ext) && ok;
        }
    }
    ok = bcache_sync() && ok;
    for (size_t sz_at = DISK_MOUNTS; sz_at-- > 0;) {
        if (mounts[sz_at].ready) {
            ok = put_away(&mounts[sz_at]) && ok;
        }
    }
    leave(flags);
    return ok;
}

/*
 * the filesystem describes the disk it was made for, and the partition
 * it sits in is usually longer than that, an image written to a
 * larger drive, a partition somebody made room in. this is the one
 * question the driver cannot answer for itself, because how long the
 * partition is belongs to the layer that knows about partitions.
 *
 * the sync first, because what a write-back cache is holding is newer
 * than the disk, and a resize reads bitmaps to decide what is safe. the
 * sync after is the other end of it
 */
bool disk_resize(size_t which, uint64_t blocks, struct ext4_resize *out,
                 const char **error)
{
    *error = NULL;
    /*
     * cleared here rather than only in the driver, because the two
     * refusals below never reach the driver and the caller reads this
     * to find out what was in the way
     */
    memset(out, 0, sizeof *out);

    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        *error = "there is no ext4 filesystem mounted there to resize";
        return false;
    }

    /*
     * the filesystem was handed a view that ends where the partition
     * does and cannot see past it, so only this knows how far it may
     * grow. a filesystem longer than its partition writes over whatever
     * is next
     */
    if (blocks > disk_room(which)) {
        *error = "longer than the partition under it, which would write "
                 "over its neighbour";
        return false;
    }

    if (!disk_sync()) {
        *error = "the drive would not take what was waiting for it";
        return false;
    }

    uint64_t flags = enter();
    bool ok = ext4_resize(&m->ext, blocks, out, error);
    leave(flags);

    if (!disk_sync() && ok) {
        *error = "resized, and the drive would not take it";
        return false;
    }
    return ok;
}

/*
 * how long the partition under a mount is, in the filesystem's own
 * blocks, which is what a resize is usually asked to fill. the
 * filesystem cannot work this out: it has been handed a view that
 * begins at zero and ends where the partition does, and knowing more
 * than that is exactly what it must not do
 */
uint64_t disk_room(size_t which)
{
    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        return 0;
    }
    uint32_t per = ext4_block_bytes(&m->ext) / AHCI_SECTOR;
    return per > 0 ? m->sectors / per : 0;
}

uint64_t disk_ceiling(size_t which)
{
    struct mount *m = at(which);
    if (!m->ready || m->kind != DISK_EXT4) {
        return 0;
    }
    return ext4_resize_ceiling(&m->ext);
}

bool disk_dirty(void)
{
    uint64_t flags = enter();
    bool any = bcache_dirty();
    leave(flags);
    return any;
}

void disk_cache_stats(struct bcache_stats *out)
{
    uint64_t flags = enter();
    bcache_get_stats(out);
    leave(flags);
}



const char *disk_label(size_t which)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return "";
    }
    return (m->kind == DISK_EXT4) ? m->ext.label : m->fat.label;
}

/* is the mounted filesystem writing through a log? */
bool disk_journalled(size_t which)
{
    struct mount *m = at(which);
    return m->ready && m->kind == DISK_EXT4 && m->ext.journal.ready;
}

/* ext2 calls them blocks and fat calls them clusters. */
uint32_t disk_cluster_bytes(size_t which)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return 0;
    }
    return (m->kind == DISK_EXT4) ? ext4_block_bytes(&m->ext)
                                  : fat32_cluster_bytes(&m->fat);
}

bool disk_usage(size_t which, uint64_t *used_bytes, uint64_t *total_bytes)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    bool ok;

    if (m->kind == DISK_EXT4) {
        ok = ext4_usage(&m->ext, used_bytes, total_bytes);
    } else {
        uint32_t used, total;
        ok = fat32_usage(&m->fat, &used, &total);
        if (ok) {
            uint64_t per = fat32_cluster_bytes(&m->fat);
            *used_bytes = (uint64_t)used * per;
            *total_bytes = (uint64_t)total * per;
        }
    }

    leave(flags);
    return ok;
}

bool disk_files(size_t which, uint64_t *p_files, uint64_t *p_free)
{
    struct mount *m = at(which);
    if (!m->ready) {
        return false;
    }
    uint64_t flags = enter();
    /* fat keeps no inodes, so it has no count of them to give */
    bool b_ext = m->kind == DISK_EXT4;
    *p_files = b_ext ? m->ext.inodes_count : 0;
    *p_free = b_ext ? m->ext.free_inodes : 0;
    leave(flags);
    return true;
}

/* a minor has four bits for the partition, and 0 is the whole drive */
#define BLOCK_PARTS_MAX 15

/* every drive and every partition, listed once, when the drives are found */
#define DISK_BLOCKS_MAX (AHCI_MAX_DISKS + DISK_PARTS_MAX)

static struct disk_block s_arr_blocks[DISK_BLOCKS_MAX];
static size_t s_sz_blocks;

/* sda for a drive, sda1 for the first partition on it */
static void block_name(char *str_out, unsigned u_drive, unsigned u_part)
{
    size_t sz_at = 0;
    str_out[sz_at++] = 's';
    str_out[sz_at++] = 'd';
    str_out[sz_at++] = (char)('a' + u_drive);
    if (u_part >= 10) {
        str_out[sz_at++] = (char)('0' + u_part / 10);
    }
    if (u_part > 0) {
        str_out[sz_at++] = (char)('0' + u_part % 10);
    }
    str_out[sz_at] = '\0';
}

static void add_block(unsigned u_drive, unsigned u_part, uint64_t u_first,
                      uint64_t u_sectors)
{
    if (s_sz_blocks == DISK_BLOCKS_MAX) {
        return;
    }
    struct disk_block *p_out = &s_arr_blocks[s_sz_blocks++];
    memset(p_out, 0, sizeof *p_out);
    block_name(p_out->arr_name, u_drive, u_part);
    p_out->u_rdev = (uint32_t)DISK_BLOCK_MAJOR << 8 | (u_drive * 16 + u_part);
    p_out->u_drive = u_drive;
    p_out->u_first = u_first;
    p_out->u_sectors = u_sectors;
}

/*
 * the drives, then the partitions. a drive with no table has only
 * itself, and the entry standing in for it in `table` is not a partition
 */
static void list_blocks(void)
{
    s_sz_blocks = 0;
    for (size_t sz_at = 0; sz_at < ahci_disk_count(); sz_at++) {
        add_block((unsigned)sz_at, 0, 0, ahci_sectors(sz_at));
    }
    for (size_t sz_at = 0; sz_at < table_count; sz_at++) {
        const struct partition *p_part = &table[sz_at].p;
        if (table[sz_at].scheme != PART_NONE && p_part->index > 0
            && p_part->index <= BLOCK_PARTS_MAX) {
            add_block(p_part->drive, p_part->index, p_part->first_lba,
                      p_part->sectors);
        }
    }
}

size_t disk_block_count(void)
{
    return s_sz_blocks;
}

const struct disk_block *disk_block_at(size_t sz_index)
{
    return (sz_index < s_sz_blocks) ? &s_arr_blocks[sz_index] : NULL;
}

const struct disk_block *disk_block_find(uint32_t u_rdev)
{
    for (size_t sz_at = 0; sz_at < s_sz_blocks; sz_at++) {
        if (s_arr_blocks[sz_at].u_rdev == u_rdev) {
            return &s_arr_blocks[sz_at];
        }
    }
    return NULL;
}

/*
 * a run of bytes moved between the caller and the cache. whole sectors
 * go straight through, a block at most at a time and never across a
 * block's edge, so each step is one block of the cache's and the lock is
 * let go between them; the sector a run starts or ends inside of is read
 * whole, and for a write put back whole, which is what a drive that
 * moves nothing smaller than a sector asks
 */
static int64_t block_io(const struct disk_block *p_block, bool b_write,
                        uint64_t u_offset, uint8_t *p_bytes, uint64_t u_len)
{
    uint64_t u_size = p_block->u_sectors * AHCI_SECTOR;
    if (u_offset >= u_size) {
        return (b_write && u_len > 0) ? -ENOSPC : 0;
    }
    if (u_len > u_size - u_offset) {
        u_len = u_size - u_offset;
    }

    void *p_drive = ahci_drive(p_block->u_drive);
    uint64_t u_done = 0;
    while (u_done < u_len) {
        uint64_t u_pos = u_offset + u_done;
        uint64_t u_lba = p_block->u_first + u_pos / AHCI_SECTOR;
        uint64_t u_in = u_pos % AHCI_SECTOR;
        uint64_t u_left = u_len - u_done;
        uint8_t *p_at = p_bytes + u_done;
        uint64_t u_step;
        bool b_ok;

        uint64_t flags = enter();
        if (u_in == 0 && u_left >= AHCI_SECTOR) {
            uint64_t u_count = BCACHE_BLOCK_SECTORS
                             - u_lba % BCACHE_BLOCK_SECTORS;
            if (u_count > u_left / AHCI_SECTOR) {
                u_count = u_left / AHCI_SECTOR;
            }
            u_step = u_count * AHCI_SECTOR;
            b_ok = b_write ? bcache_write(p_drive, u_lba, (uint32_t)u_count,
                                          p_at)
                           : bcache_read(p_drive, u_lba, (uint32_t)u_count,
                                         p_at);
        } else {
            uint8_t arr_sector[AHCI_SECTOR];
            u_step = AHCI_SECTOR - u_in;
            if (u_step > u_left) {
                u_step = u_left;
            }
            b_ok = bcache_read(p_drive, u_lba, 1, arr_sector);
            if (b_ok && b_write) {
                memcpy(arr_sector + u_in, p_at, u_step);
                b_ok = bcache_write(p_drive, u_lba, 1, arr_sector);
            } else if (b_ok) {
                memcpy(p_at, arr_sector + u_in, u_step);
            }
        }
        leave(flags);

        if (!b_ok) {
            return (u_done > 0) ? (int64_t)u_done : -EIO;
        }
        u_done += u_step;
    }
    return (int64_t)u_done;
}

int64_t disk_block_read(const struct disk_block *p_block, uint64_t u_offset,
                        void *p_buf, uint64_t u_len)
{
    return block_io(p_block, false, u_offset, p_buf, u_len);
}

int64_t disk_block_write(const struct disk_block *p_block, uint64_t u_offset,
                         const void *p_buf, uint64_t u_len)
{
    /* a write only reads from the bytes it is given, so the const holds */
    return block_io(p_block, true, u_offset, (uint8_t *)(uintptr_t)p_buf,
                    u_len);
}

uint32_t disk_dev(size_t which)
{
    const struct mount *m = at(which);
    for (size_t sz_at = 0; m->ready && sz_at < s_sz_blocks; sz_at++) {
        const struct disk_block *p_block = &s_arr_blocks[sz_at];
        if (ahci_drive(p_block->u_drive) == m->p_drive
            && p_block->u_first == m->first
            && p_block->u_sectors == m->sectors) {
            return p_block->u_rdev;
        }
    }
    return 0;
}

int disk_system_drive(void)
{
    return system_drive;
}
