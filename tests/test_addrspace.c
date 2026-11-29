// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_addrspace.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * per-process address spaces: what they share, what they own, and whether
 * letting one go really hands everything back.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

#define ARENA_PAGES 8192
static uint8_t *arena;
static uint8_t taken[ARENA_PAGES];
static uint64_t next_free = 1;
static uint64_t outstanding;            /* frames handed out and not returned */

/* -1 means as much as the arena holds. */
static long budget = -1;

uint64_t pmm_alloc_pages(size_t count)
{
    if (budget >= 0) {
        if (budget < (long)count) return 0;
        budget -= (long)count;
    }
    if (next_free + count > ARENA_PAGES) return 0;
    uint64_t phys = next_free * 4096;

    /* whatever was in it before, which is what a real allocator hands back. */
    memset(arena + phys, 0xde, count * 4096);
    for (size_t i = 0; i < count; i++) {
        if (taken[next_free + i]) { printf("FAIL: pmm handed out a live frame\n"); exit(1); }
        taken[next_free + i] = 1;
    }
    next_free += count;
    outstanding += count;
    return phys;
}
void pmm_free_pages(uint64_t phys, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint64_t idx = phys / 4096 + i;
        if (idx >= ARENA_PAGES || !taken[idx]) {
            printf("FAIL: freed frame %#lx which was not allocated (double free?)\n",
                   (unsigned long)(idx * 4096));
            exit(1);
        }
        taken[idx] = 0;
    }
    outstanding -= count;
}
void *pmm_phys_to_virt(uint64_t phys)
{
    return arena + phys;
}
uint64_t pmm_alloc(void)
{
    return pmm_alloc_pages(1);
}
void     pmm_free(uint64_t phys)
{
    pmm_free_pages(phys, 1);
}

/*
 * how many *extra* holders each frame has, which is what copy on write
 * needs and the real pmm keeps as one byte per frame. zero means one
 * owner, which is every frame nobody ever shared
 */
static uint8_t shares[ARENA_PAGES];

void pmm_ref(uint64_t phys)
{
    uint64_t i = phys / 4096;
    if (i < ARENA_PAGES) shares[i]++;
}
bool pmm_unref(uint64_t phys)
{
    uint64_t i = phys / 4096;
    if (i < ARENA_PAGES && shares[i] > 0) {
        shares[i]--;
        return false;
    }
    pmm_free_pages(phys, 1);
    return true;
}
/*
 * the real one answers false on a machine too small to hold the share
 * table, and a fork has to refuse rather than go ahead. the arena here
 * is always big enough
 */
static bool can_share = true;
bool pmm_can_share(void)
{
    return can_share;
}

unsigned pmm_shares(uint64_t phys)
{
    uint64_t i = phys / 4096;
    return (i < ARENA_PAGES) ? shares[i] : 0;
}

/*
 * nothing to flush on a host, but it has to exist for the fault handler
 * to link, and forgetting it on the real thing means a write that
 * faults for ever, since the tlb keeps saying read-only
 */
static int flushes;
void vmm_flush_page(uint64_t virt)
{
    (void)virt; flushes++;
}
/*
 * the slab caches turn an object pointer back into a physical address
 * by subtracting this, so it has to be where the arena really is
 */
uint64_t pmm_hhdm_offset(void)
{
    return (uint64_t)arena;
}

/*
 * on a machine with one core there is nobody to tell, but a frame let go
 * of before the telling would be one another core could still write
 * through, so each says how many frames were out when it was made
 */
static int s_i_shootdowns;
static uint64_t s_u_out_at_shootdown;
void smp_tlb_shootdown(void)
{
    s_i_shootdowns++;
    s_u_out_at_shootdown = outstanding;
}
void kprintf(const char *f, ...)
{
    (void)f;
}
void panic(const char *f, ...)
{
    (void)f; printf("PANIC\n"); exit(1);
}
void *kmalloc(size_t n)
{
    return malloc(n);
}
void kfree(void *p)
{
    free(p);
}

#include <velvet/vmm.h>
#include <velvet/addrspace.h>
#include <velvet/file.h>
#include <velvet/shared.h>

/*
 * a file the test makes up, which a region reads its pages out of: its
 * bytes count up from zero, it is s_u_file_size long, and its holders are
 * counted, since every region holds the file it reads and a hold not let
 * go of is a file that is never closed
 */
static struct file s_file;
static uint64_t s_u_file_size = 8192;
static int s_i_holds;
static bool s_b_file_fails;

void file_get(struct file *p_file)
{
    if (p_file == &s_file) {
        s_i_holds++;
    }
}
void file_put(struct file *p_file)
{
    if (p_file == &s_file) {
        s_i_holds--;
    }
}
int64_t vfs_read_file(struct file *p_file, uint64_t u_offset, void *p_buf,
                      size_t sz_len)
{
    if (p_file != &s_file || s_b_file_fails) {
        return -5;
    }
    size_t sz_at = 0;
    for (; sz_at < sz_len && u_offset + sz_at < s_u_file_size; sz_at++) {
        ((uint8_t *)p_buf)[sz_at] = (uint8_t)((u_offset + sz_at) & 0xff);
    }
    return (int64_t)sz_at;
}

/*
 * the file as the shared pages read it, by its node, and what they write
 * back to it, kept to be looked at
 */
static uint8_t s_arr_back[3 * 4096];
static uint64_t s_u_back_end;
static int s_i_backs;

int64_t vfs_read_store(const struct vfs_file *p_node, uint64_t u_offset,
                       void *p_buf, uint64_t u_len)
{
    (void)p_node;
    return vfs_read_file(&s_file, u_offset, p_buf, (size_t)u_len);
}
/* the node's size is the one this test gives it */
void vfs_refresh(struct vfs_file *p_node)
{
    (void)p_node;
}
int64_t vfs_write_store(struct vfs_file *p_node, uint64_t u_offset,
                        const void *p_buf, uint64_t u_len)
{
    (void)p_node;
    memcpy(s_arr_back + u_offset, p_buf, (size_t)u_len);
    if (u_offset + u_len > s_u_back_end) {
        s_u_back_end = u_offset + u_len;
    }
    s_i_backs++;
    return (int64_t)u_len;
}

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

static uint64_t kernel_space;

/*
 * another core, which is another host thread: each has a core of its
 * own here, and this one loads a space on it and leaves it there, as a
 * core running another thread of the space has it
 */
static void *load_it(void *p_arg)
{
    addrspace_switch(p_arg);
    return NULL;
}

static void run_elsewhere(struct addrspace *p_sp)
{
    pthread_t other;
    pthread_create(&other, NULL, load_it, p_sp);
    pthread_join(other, NULL);
}

/* a program's page is refused when it would take the machine below its reserve. */
uint64_t pmm_free_bytes(void)
{
    return 1024ull * 1024 * 1024;
}

/* how many regions a space holds */
static int regions(const struct addrspace *p_sp)
{
    int i_count = 0;
    for (size_t sz_at = 0; sz_at < VMA_MAX; sz_at++) {
        i_count += (p_sp->vmas[sz_at].kind != VMA_NONE) ? 1 : 0;
    }
    return i_count;
}

int main(void)
{
    arena = aligned_alloc(4096, (size_t)ARENA_PAGES * 4096);
    memset(arena, 0, (size_t)ARENA_PAGES * 4096);

    /* a stand-in kernel: a direct map high up, and the kernel image */
    kernel_space = vmm_new_address_space();
    vmm_map_range(kernel_space, 0xffff800000000000ull, 0, 4 * 1024 * 1024,
                  PTE_WRITE | PTE_NX);
    vmm_map_range(kernel_space, 0xffffffff80000000ull, 0x100000, 0x8000, 0);


    struct addrspace *a = addrspace_create(kernel_space);
    CHECK(a != NULL && a->pml4 != 0, "a space is born");

    CHECK(vmm_translate(a->pml4, 0xffff800000000000ull) == 0,
          "the direct map is visible in it");
    CHECK(vmm_translate(a->pml4, 0xffffffff80001000ull) == 0x101000,
          "and so is the kernel image, it must be, the stack is up there");
    CHECK(vmm_translate(a->pml4, 0x400000) == VMM_NO_MAPPING,
          "but the lower half starts empty");

    /*
     * shared by reference, not by copy: a change the kernel makes later
     * has to be visible in spaces that already exist
     */
    uint64_t late = pmm_alloc_pages(1);
    vmm_map_range(kernel_space, 0xffff800000400000ull, late, 4096, PTE_WRITE);
    CHECK(vmm_translate(a->pml4, 0xffff800000400000ull) == late,
          "a later kernel mapping shows up in a space made before it");

    addrspace_put(a);

    /*
     * everything outstanding now belongs to the kernel and nothing
     * else, which makes it the reference the leak check needs
     */
    uint64_t kernel_only = outstanding;

    /*
     * the frames come from the pmm the way elf_load gets them, so
     * destroying a space hands back exactly what was taken
     */
    struct addrspace *x = addrspace_create(kernel_space);
    struct addrspace *y = addrspace_create(kernel_space);

    uint64_t page_x = pmm_alloc_pages(1);
    uint64_t page_y = pmm_alloc_pages(1);
    vmm_map_range(x->pml4, 0x400000, page_x, 4096, PTE_USER | PTE_WRITE);
    vmm_map_range(y->pml4, 0x400000, page_y, 4096, PTE_USER | PTE_WRITE);

    CHECK(vmm_translate(x->pml4, 0x400000) == page_x, "x sees its own page");
    CHECK(vmm_translate(y->pml4, 0x400000) == page_y, "y sees a different one");
    CHECK(vmm_translate(x->pml4, 0x400000) != vmm_translate(y->pml4, 0x400000),
          "the same address means different memory in each, the whole point");

    CHECK(addrspace_frames(x) == 1, "x is holding one page");
    uint64_t more = pmm_alloc_pages(4);
    vmm_map_range(x->pml4, 0x800000, more, 4 * 4096, PTE_USER | PTE_WRITE);
    CHECK(addrspace_frames(x) == 5, "and five after a bigger mapping");
    CHECK(addrspace_frames(y) == 1, "without disturbing y's count");


    uint64_t before = outstanding;
    addrspace_put(y);
    CHECK(outstanding < before, "destroying a space returns frames");

    CHECK(vmm_translate(x->pml4, 0x400000) == page_x,
          "x still works after y was destroyed");
    CHECK(vmm_translate(x->pml4, 0xffff800000000000ull) == 0,
          "and the shared kernel half was not freed with y");

    addrspace_put(x);
    CHECK(outstanding == kernel_only,
          "with both spaces gone the pmm is exactly level again, nothing "
          "leaked, and nothing shared was taken with them");

    /* the kernel's own mappings must have survived all of that */
    CHECK(vmm_translate(kernel_space, 0xffff800000000000ull) == 0,
          "the kernel direct map is intact");
    CHECK(vmm_translate(kernel_space, 0xffffffff80001000ull) == 0x101000,
          "and so is the kernel image");
    CHECK(vmm_translate(kernel_space, 0xffff800000400000ull) == late,
          "including the mapping made while spaces existed");

    /*
     * the whole claim of copy on write is that forking is cheap and
     * stays correct, and both halves of that are checkable here: the
     * frames outstanding after a fork, and whether writing through one
     * space is visible in the other
     */
    {
        uint64_t level = outstanding;

        struct addrspace *p = addrspace_create(kernel_space);
        uint64_t code = pmm_alloc_pages(1);
        uint64_t data = pmm_alloc_pages(1);
        vmm_map_range(p->pml4, 0x400000, code, 4096, PTE_USER);
        vmm_map_range(p->pml4, 0x401000, data, 4096, PTE_USER | PTE_WRITE);
        addrspace_add_region(p, 0x400000, 0x401000, PTE_USER, VMA_ANON,
                             NULL, 0, 0);
        addrspace_add_region(p, 0x401000, 0x402000, PTE_USER | PTE_WRITE,
                             VMA_ANON, NULL, 0, 0);

        uint8_t *code_bytes = pmm_phys_to_virt(code);
        uint8_t *data_bytes = pmm_phys_to_virt(data);
        memset(code_bytes, 0xc3, 4096);
        memset(data_bytes, 'a', 4096);

        uint64_t before_fork = outstanding;
        struct addrspace *c = addrspace_fork(p, kernel_space);
        CHECK(c != NULL, "a space can be forked");

        /* the tables are copied and the pages are not. */
        /*
         * four tables, and the page the space's own record takes: with
         * room for 64 regions, one record fills a page of the slab
         */
        CHECK(outstanding == before_fork + 5,
              "forking costs the page tables and not one page of memory");

        CHECK(vmm_translate(c->pml4, 0x401000) == data,
              "the child points at the very same frame");
        CHECK(vmm_translate(c->pml4, 0x400000) == code, "for all of them");

        /* both sides gave up the right to write. */
        CHECK(!(vmm_flags(p->pml4, 0x401000) & PTE_WRITE),
              "the parent's writable page stopped being writable");
        CHECK(vmm_flags(p->pml4, 0x401000) & PTE_COW,
              "and says why, which is the difference between copying the "
              "page and killing the program");
        CHECK(!(vmm_flags(c->pml4, 0x401000) & PTE_WRITE),
              "and so did the child's");

        /*
         * a page that was already read-only is not marked: there is
         * nothing to copy on, because nobody may write it
         */
        CHECK(!(vmm_flags(p->pml4, 0x400000) & PTE_COW),
              "a read-only page needs no note, nobody will ever write it");
        CHECK(pmm_shares(data) == 1, "the frame knows it has two holders");


        uint64_t was = outstanding;
        CHECK(addrspace_fault(c, 0x401000, true, true),
              "a write to a shared page is handled rather than fatal");
        CHECK(outstanding == was + 1, "by taking exactly one new frame");

        uint64_t child_data = vmm_translate(c->pml4, 0x401000);
        CHECK(child_data != data, "the child has its own now");
        CHECK(vmm_flags(c->pml4, 0x401000) & PTE_WRITE, "and may write to it");
        CHECK(!(vmm_flags(c->pml4, 0x401000) & PTE_COW), "with the note gone");
        CHECK(memcmp(pmm_phys_to_virt(child_data), data_bytes, 4096) == 0,
              "holding a copy of what was there, which is the whole point");

        /* writing to it now must not reach the parent */
        memset(pmm_phys_to_virt(child_data), 'z', 4096);
        CHECK(data_bytes[0] == 'a',
              "and a write through the child leaves the parent alone");

        /*
         * the parent is the last holder, so its own first write costs
         * nothing at all, there is nobody left to protect it from
         */
        CHECK(pmm_shares(data) == 0, "the frame is down to one holder");
        was = outstanding;
        CHECK(addrspace_fault(p, 0x401000, true, true),
              "the parent's write is handled too");
        CHECK(outstanding == was,
              "and takes no frame, because the last holder needs no copy of "
              "anything, which is what stops a chain of forks leaving "
              "copies behind");
        CHECK(vmm_flags(p->pml4, 0x401000) & PTE_WRITE, "it just gets it back");

        /*
         * what is *not* a copy-on-write fault has to be refused, or a
         * wild pointer becomes a page silently conjured out of nowhere
         */
        CHECK(!addrspace_fault(p, 0x400000, true, true),
              "a write to a genuinely read-only page is still a real fault");
        CHECK(!addrspace_fault(p, 0x900000, true, false),
              "and so is one to an address nobody ever agreed to");
        CHECK(!addrspace_fault(p, 0x401000, false, true),
              "a read never needs one of these");

        addrspace_put(c);
        addrspace_put(p);
        CHECK(outstanding == level,
              "and with both gone the books are level, a shared frame "
              "freed twice is the failure this is really looking for");
    }

    /* forking, then letting the child go without it ever writing. */
    {
        uint64_t level = outstanding;
        struct addrspace *p = addrspace_create(kernel_space);
        uint64_t page = pmm_alloc_pages(1);
        vmm_map_range(p->pml4, 0x400000, page, 4096, PTE_USER | PTE_WRITE);
        addrspace_add_region(p, 0x400000, 0x401000, PTE_USER | PTE_WRITE,
                             VMA_ANON, NULL, 0, 0);

        struct addrspace *c = addrspace_fork(p, kernel_space);
        addrspace_put(c);
        CHECK(vmm_translate(p->pml4, 0x400000) == page,
              "a child that never wrote leaves the parent's page alone");

        /* and the parent may write again without paying for a copy */
        CHECK(addrspace_fault(p, 0x400000, true, true), "the parent takes it back");
        CHECK(vmm_translate(p->pml4, 0x400000) == page,
              "the same frame it always had");

        addrspace_put(p);
        CHECK(outstanding == level, "with nothing left over");
    }

    /* running out of memory halfway through a fork must leave nothing behind. */
    {
        uint64_t level = outstanding;
        struct addrspace *p = addrspace_create(kernel_space);
        /*
         * two pages far enough apart to need two page tables, so the
         * walk has somewhere to fail halfway down
         */
        uint64_t one = pmm_alloc_pages(1);
        uint64_t two = pmm_alloc_pages(1);
        vmm_map_range(p->pml4, 0x400000, one, 4096, PTE_USER | PTE_WRITE);
        vmm_map_range(p->pml4, 0x40000000, two, 4096, PTE_USER | PTE_WRITE);

        /*
         * enough for the new pml4 and a table or two, and then no
         * more, so the walk gets partway down and stops
         */
        budget = 3;
        struct addrspace *c = addrspace_fork(p, kernel_space);
        CHECK(c == NULL, "a fork with no memory left fails");
        budget = -1;
        addrspace_put(p);
        CHECK(outstanding == level,
              "and leaves nothing behind, the half-built tree is nobody's "
              "to free but its own");
    }

    /* a machine with nowhere to keep the counts cannot fork at all. */
    {
        struct addrspace *p = addrspace_create(kernel_space);
        can_share = false;
        CHECK(addrspace_fork(p, kernel_space) == NULL,
              "a fork with nowhere to count holders is refused");
        can_share = true;
        addrspace_put(p);
    }

    /* a fault could already mean "copy this page". */
    {
        uint64_t level = outstanding;
        struct addrspace *p = addrspace_create(kernel_space);
        uint64_t flags = PTE_USER | PTE_WRITE;

        /*
         * measured from here, so the space's own pml4 is not counted
         * as something a region cost
         */
        uint64_t empty = outstanding;

        CHECK(addrspace_add_region(p, 0x700000, 0x710000, flags,
                                   VMA_ANON, NULL, 0, 0),
              "a range can be agreed to");
        CHECK(outstanding == empty,
              "and agreeing to sixteen pages costs not one of them");
        CHECK(vmm_translate(p->pml4, 0x700000) == VMM_NO_MAPPING,
              "with nothing behind any of it yet");

        /* touching it is answerable */
        CHECK(addrspace_fault(p, 0x704abc, true, false),
              "touching a page inside it is answered rather than fatal");
        CHECK(vmm_translate(p->pml4, 0x704000) != VMM_NO_MAPPING,
              "and there is a page there now");
        CHECK(vmm_translate(p->pml4, 0x705000) == VMM_NO_MAPPING,
              "but only the one that was touched");

        /*
         * it has to be zeroes. handing a program a page with somebody
         * else's data still in it is the oldest leak there is
         */
        const uint8_t *fresh = pmm_phys_to_virt(
            vmm_translate(p->pml4, 0x704000));
        int nonzero = 0;
        for (int i = 0; i < 4096; i++) {
            if (fresh[i] != 0) nonzero++;
        }
        CHECK(nonzero == 0, "and it is zeroes, not whatever was in it before");

        /*
         * and what is *not* agreed to stays fatal, which is the entire
         * reason the record exists
         */
        CHECK(!addrspace_fault(p, 0x6fffff, true, false),
              "a page just below the range is still a wild pointer");
        CHECK(!addrspace_fault(p, 0x710000, true, false),
              "and so is one just above it, that is the guard page, and "
              "it costs nothing because there is nothing there");

        /* a read-only region must not be written into */
        CHECK(addrspace_add_region(p, 0x800000, 0x801000, PTE_USER,
                                   VMA_ANON, NULL, 0, 0),
              "a read-only range can be agreed to");
        CHECK(!addrspace_fault(p, 0x800000, true, false),
              "and a write to it is refused rather than quietly served");
        CHECK(addrspace_fault(p, 0x800000, false, false),
              "though a read of it is fine");

        /*
         * overlapping records are refused: two of them disagreeing
         * about one address is worse than not having the second
         */
        CHECK(!addrspace_add_region(p, 0x708000, 0x720000, flags,
                                    VMA_ANON, NULL, 0, 0),
              "a range overlapping one already there is refused");

        /* taking it back frees whatever was ever touched */
        uint64_t before_drop = outstanding;
        CHECK(addrspace_unmap(p, 0x700000, 0x10000),
              "a range can be taken back");
        CHECK(outstanding == before_drop - 1,
              "and the one page that was made goes back with it");
        CHECK(vmm_translate(p->pml4, 0x704000) == VMM_NO_MAPPING,
              "with nothing left mapped");
        CHECK(!addrspace_fault(p, 0x704000, true, false),
              "and touching it is a wild pointer again");
        CHECK(addrspace_unmap(p, 0x700000, 0x10000)
              && outstanding == before_drop - 1,
              "taking it back twice is nothing to take back, not an error");

        addrspace_put(p);
        CHECK(outstanding == level, "and nothing leaked");
    }

    /* the same record, with somewhere for the bytes to come from. */
    {
        uint64_t level = outstanding;
        uint8_t fake_image[8192];
        vfs_read_file(&s_file, 0, fake_image, sizeof fake_image);

        struct addrspace *p = addrspace_create(kernel_space);

        /*
         * a segment of 6000 bytes in a range of two pages: the tail of
         * the second page is bss, and one page is both
         */
        CHECK(addrspace_add_region(p, 0x400000, 0x402000, PTE_USER,
                                   VMA_FILE, &s_file, 0, 0x400000 + 6000)
              && s_i_holds == 1,
              "a file-backed range can be agreed to, and holds the file");

        CHECK(addrspace_fault(p, 0x400000, false, false), "the first page arrives");
        const uint8_t *page0 = pmm_phys_to_virt(vmm_translate(p->pml4, 0x400000));
        CHECK(memcmp(page0, fake_image, 4096) == 0,
              "holding the bytes that were in the file");

        CHECK(addrspace_fault(p, 0x401000, false, false), "and so does the second");
        const uint8_t *page1 = pmm_phys_to_virt(vmm_translate(p->pml4, 0x401000));
        CHECK(memcmp(page1, fake_image + 4096, 6000 - 4096) == 0,
              "with the bytes that exist");
        int tail_nonzero = 0;
        for (int i = 6000 - 4096; i < 4096; i++) {
            if (page1[i] != 0) tail_nonzero++;
        }
        CHECK(tail_nonzero == 0,
              "and zeroes past where the file stopped, one page being both "
              "is exactly what the end of a segment looks like");

        /*
         * given back, a page comes back as it first came, out of the
         * file again; and a file that cannot be read is a fault the
         * program gets, not a page of whatever was in the frame
         */
        CHECK(addrspace_discard(p, 0x400000, 4096)
              && addrspace_fault(p, 0x400000, false, false)
              && memcmp(pmm_phys_to_virt(vmm_translate(p->pml4, 0x400000)),
                        fake_image, 4096) == 0,
              "a page given back is read out of the file again");
        s_b_file_fails = true;
        CHECK(addrspace_discard(p, 0x400000, 4096)
              && !addrspace_fault(p, 0x400000, false, false),
              "and one the file cannot give is a real fault");
        s_b_file_fails = false;

        /*
         * the holds: a fork's regions hold the file too, a region cut
         * in two holds it twice, and every one is let go of
         */
        struct addrspace *p_kid = addrspace_fork(p, kernel_space);
        CHECK(p_kid != NULL && s_i_holds == 2, "a fork's region holds it");
        CHECK(addrspace_unmap(p_kid, 0x400000, 4096) && s_i_holds == 2
              && addrspace_unmap(p_kid, 0x401000, 4096) && s_i_holds == 1,
              "and lets go of it when the last of the region goes");
        addrspace_put(p_kid);
        CHECK(addrspace_protect(p, 0x401000, 4096, PTE_USER | PTE_NX)
              && s_i_holds == 2, "a region cut in two holds it twice");

        /* and a file mapped where mmap puts things, read from an offset */
        s_u_file_size = 4096 + 100;
        uint64_t u_at = addrspace_map_file(p, 0, 2 * 4096, PTE_USER, false,
                                           &s_file, 4096, true);
        CHECK(u_at != 0 && s_i_holds == 3
              && addrspace_fault(p, u_at, false, false)
              && memcmp(pmm_phys_to_virt(vmm_translate(p->pml4, u_at)),
                        fake_image + 4096, 100) == 0
              && ((uint8_t *)pmm_phys_to_virt(
                      vmm_translate(p->pml4, u_at)))[100] == 0,
              "a file mapped from an offset reads from there, and zeroes "
              "past its end");
        s_u_file_size = 8192;

        addrspace_put(p);
        CHECK(outstanding == level && s_i_holds == 0,
              "with nothing left over, the file let go of");
    }

    /*
     * a file mapped shared: one frame a page, whichever space touches it
     * first, kept writable across a fork, and what was stored written
     * back to the file as far as it goes when the last mapping goes
     */
    {
        uint64_t u_level = outstanding;
        uint64_t u_rw = PTE_USER | PTE_WRITE;
        s_file.node.u_ino = 7;
        s_file.node.size = 4096 + 100;
        s_u_file_size = 4096 + 100;
        struct addrspace *p_a = addrspace_create(kernel_space);
        struct addrspace *p_b = addrspace_create(kernel_space);
        struct shared_pages *p_set = shared_of_file(&s_file);
        CHECK(p_set != NULL && shared_of_file(&s_file) == p_set,
              "a file has one set of shared pages, however often it is "
              "asked for");
        shared_put(p_set);
        uint64_t u_a = addrspace_map_shared(p_a, 0, 2 * 4096, u_rw, false,
                                            p_set, &s_file, 0, true);
        uint64_t u_b = addrspace_map_shared(p_b, 0, 2 * 4096, PTE_USER,
                                            false, p_set, &s_file, 0, false);
        shared_put(p_set);
        CHECK(u_a != 0 && u_b != 0 && s_i_holds == 3,
              "two spaces map it, each region holding the file, and the "
              "set holding it too");
        CHECK(addrspace_fault(p_a, u_a + 4096, true, false)
              && addrspace_fault(p_b, u_b + 4096, false, false)
              && vmm_translate(p_a->pml4, u_a + 4096)
                 == vmm_translate(p_b->pml4, u_b + 4096),
              "and a page of it is one frame in both");
        uint8_t *p_page = pmm_phys_to_virt(vmm_translate(p_a->pml4,
                                                         u_a + 4096));
        CHECK(p_page[0] == 0 && p_page[99] == 99 && p_page[100] == 0,
              "read in from the file, and zeroes past its end");
        CHECK(!addrspace_may_write(p_b, u_b, 4096)
              && addrspace_may_write(p_a, u_a, 4096),
              "one mapped through a descriptor that may not write it may "
              "not be made writable");

        struct addrspace *p_kid = addrspace_fork(p_a, kernel_space);
        CHECK(p_kid != NULL && addrspace_fault(p_kid, u_a, true, false)
              && vmm_translate(p_kid->pml4, u_a + 4096)
                 == vmm_translate(p_a->pml4, u_a + 4096),
              "a fork maps the same frames, a page touched after it too");
        uint8_t *p_first = pmm_phys_to_virt(vmm_translate(p_kid->pml4, u_a));
        CHECK(addrspace_fault(p_a, u_a, true, false)
              && pmm_phys_to_virt(vmm_translate(p_a->pml4, u_a)) == p_first,
              "and the page the child made is the parent's when it looks");
        p_first[5] = 0xaa;
        p_page[7] = 0xbb;
        p_page[200] = 0xcc;

        int i_backs = s_i_backs;
        CHECK(addrspace_sync(p_a, u_a, 2 * 4096) == 0
              && s_i_backs == i_backs + 2 && s_arr_back[5] == 0xaa
              && s_arr_back[4096 + 7] == 0xbb && s_u_back_end == 4096 + 100,
              "msync writes back what was stored, and the file is no "
              "longer for a store past its end");
        CHECK(addrspace_sync(p_a, u_a, 3 * 4096) == -12,
              "a range not all mapped is ENOMEM");

        addrspace_put(p_kid);
        addrspace_put(p_a);
        CHECK(s_i_holds == 2, "spaces gone, their regions let go");
        memset(s_arr_back, 0, sizeof s_arr_back);
        s_i_backs = 0;
        addrspace_put(p_b);
        CHECK(s_i_backs == 2 && s_arr_back[4096 + 7] == 0xbb
              && s_i_holds == 0 && outstanding == u_level,
              "and with the last the set writes back and lets the file "
              "and its frames go");

        /* memory of no file, shared across a fork */
        struct addrspace *p_m = addrspace_create(kernel_space);
        struct shared_pages *p_anon = shared_anon();
        uint64_t u_m = addrspace_map_shared(p_m, 0, 4096, u_rw, false,
                                            p_anon, NULL, 0, true);
        shared_put(p_anon);
        struct addrspace *p_mk = addrspace_fork(p_m, kernel_space);
        CHECK(u_m != 0 && p_mk != NULL
              && addrspace_fault(p_mk, u_m, true, false)
              && addrspace_fault(p_m, u_m, false, false)
              && vmm_translate(p_m->pml4, u_m)
                 == vmm_translate(p_mk->pml4, u_m),
              "memory mapped shared is one frame on both sides of a fork");
        addrspace_put(p_mk);
        addrspace_put(p_m);
        CHECK(outstanding == u_level, "and goes with the last of them");
        s_file.node.u_ino = 0;
        s_u_file_size = 8192;
    }


    {
        uint64_t level = outstanding;
        struct addrspace *p = addrspace_create(kernel_space);
        uint64_t flags = PTE_USER | PTE_WRITE;

        uint64_t empty = outstanding;

        uint64_t a = addrspace_map_anon(p, 0, 4096, flags, false);
        uint64_t b = addrspace_map_anon(p, 0, 100 * 4096, flags, false);
        CHECK(a != 0 && b != 0, "two ranges can be asked for");
        CHECK(a != b, "and they are different");
        CHECK(b >= a + 4096 || a >= b + 100 * 4096, "and do not overlap");
        CHECK(outstanding == empty,
              "and a hundred and one pages of address space cost not one "
              "page of memory, which is what makes asking for a lot "
              "reasonable rather than rude");

        CHECK(addrspace_fault(p, b + 50 * 4096, true, false),
              "touching the middle of one works");
        CHECK(vmm_translate(p->pml4, b + 50 * 4096) != VMM_NO_MAPPING,
              "and makes exactly that page");

        CHECK(addrspace_map_anon(p, 0, 0, flags, false) == 0,
              "asking for nothing gets nothing");

        uint64_t u_before = outstanding;
        CHECK(addrspace_discard(p, b + 50 * 4096, 4096)
              && vmm_translate(p->pml4, b + 50 * 4096) == VMM_NO_MAPPING
              && outstanding == u_before - 1,
              "a page can be given back with its range kept");
        CHECK(addrspace_fault(p, b + 50 * 4096, false, false),
              "and the next touch makes it again");
        CHECK(!addrspace_discard(p, b + 100 * 4096, 4096),
              "though not past the end of the range");

        CHECK(addrspace_unmap(p, b, 100 * 4096), "and it can be given back");
        CHECK(!addrspace_fault(p, b + 50 * 4096, true, false),
              "after which it is nobody's memory again");

        addrspace_put(p);
        CHECK(outstanding == level, "with nothing leaked");
    }

    /*
     * a child whose stack cannot grow is a child that dies the first
     * time it calls anything
     */
    {
        uint64_t level = outstanding;
        struct addrspace *p = addrspace_create(kernel_space);
        addrspace_add_region(p, 0x700000, 0x710000, PTE_USER | PTE_WRITE,
                             VMA_ANON, NULL, 0, 0);

        struct addrspace *c = addrspace_fork(p, kernel_space);
        CHECK(c != NULL, "a space with a region can be forked");
        CHECK(addrspace_fault(c, 0x707000, true, false),
              "and the child can still grow into it");
        CHECK(vmm_translate(c->pml4, 0x707000) != VMM_NO_MAPPING,
              "getting a page of its own");
        CHECK(vmm_translate(p->pml4, 0x707000) == VMM_NO_MAPPING,
              "which the parent knows nothing about");

        addrspace_put(c);
        addrspace_put(p);
        CHECK(outstanding == level, "and nothing leaked");
    }


    /*
     * ranges: mapped, unmapped and protected wherever they fall, which
     * cuts regions where they cross an edge and merges neighbours that
     * are alike
     */
    {
        uint64_t u_level = outstanding;
        uint64_t u_rw = PTE_USER | PTE_WRITE;
        struct addrspace *p_sp = addrspace_create(kernel_space);

        uint64_t u_a = addrspace_map_anon(p_sp, 0, 4 * 4096, u_rw, false);
        uint64_t u_b = addrspace_map_anon(p_sp, 0, 4 * 4096, u_rw, false);
        CHECK(u_a != 0 && u_b == u_a + 4 * 4096 && regions(p_sp) == 1,
              "two mappings side by side with the same flags are one region");

        for (uint64_t u_at = u_a; u_at < u_a + 8 * 4096; u_at += 4096) {
            addrspace_fault(p_sp, u_at, true, false);
        }
        uint64_t u_made = outstanding;
        CHECK(addrspace_unmap(p_sp, u_a + 2 * 4096, 3 * 4096)
              && regions(p_sp) == 2,
              "a hole in the middle cuts the region in two");
        CHECK(outstanding == u_made - 3, "and gives back the pages in it");
        CHECK(!addrspace_fault(p_sp, u_a + 3 * 4096, false, false)
              && vmm_translate(p_sp->pml4, u_a + 1 * 4096) != VMM_NO_MAPPING
              && vmm_translate(p_sp->pml4, u_a + 5 * 4096) != VMM_NO_MAPPING,
              "nothing is there any more, and either side is untouched");

        CHECK(addrspace_protect(p_sp, u_a, 2 * 4096, PTE_USER)
              && !(vmm_flags(p_sp->pml4, u_a) & PTE_WRITE)
              && !addrspace_fault(p_sp, u_a, true, true),
              "a range made read-only takes the pages already there with it");
        CHECK(addrspace_protect(p_sp, u_a, 2 * 4096, u_rw)
              && (vmm_flags(p_sp->pml4, u_a) & PTE_WRITE),
              "and gives them back when it is made writable again");
        CHECK(!addrspace_protect(p_sp, u_a, 6 * 4096, PTE_USER)
              && (vmm_flags(p_sp->pml4, u_a) & PTE_WRITE),
              "a range with a hole in it is refused, with nothing changed");

        CHECK(addrspace_protect(p_sp, u_a + 6 * 4096, 4096, 0)
              && !(vmm_flags(p_sp->pml4, u_a + 6 * 4096) & PTE_USER)
              && !addrspace_fault(p_sp, u_a + 6 * 4096, false, true),
              "a range that allows nothing keeps ring 3 out of its pages");
        addrspace_unmap(p_sp, u_a + 6 * 4096, 4096);
        CHECK(addrspace_protect(p_sp, u_a + 7 * 4096, 4096, 0)
              && addrspace_map_anon(p_sp, u_a + 6 * 4096, 4096, 0, true) != 0
              && !addrspace_fault(p_sp, u_a + 6 * 4096, false, false),
              "and one never touched is never made");

        /* fixed: there and nowhere else, over whatever was there */
        u_made = outstanding;
        CHECK(addrspace_map_anon(p_sp, u_a + 4096, 2 * 4096, u_rw, true)
                 == u_a + 4096
              && outstanding == u_made - 1
              && vmm_translate(p_sp->pml4, u_a + 4096) == VMM_NO_MAPPING,
              "a fixed mapping replaces what it lands on");
        CHECK(addrspace_map_anon(p_sp, 0, 4096, u_rw, true) == 0
              && addrspace_map_anon(p_sp, 0x1000, 4096, u_rw, true) == 0,
              "but not at the bottom, where NULL points");
        CHECK(addrspace_map_anon(p_sp, u_a + 4096 * 7, 4096, u_rw,
                                 false) != u_a + 4096 * 7,
              "and a hint over something already there is only a hint");

        /* the break */
        p_sp->u_brk_start = p_sp->u_brk = 0x500000;
        CHECK(addrspace_brk(p_sp, 0, u_rw) == 0x500000
              && addrspace_brk(p_sp, 0x4ff000, u_rw) == 0x500000,
              "asking below where the break began says where it is");
        CHECK(addrspace_brk(p_sp, 0x503010, u_rw) == 0x503010
              && addrspace_brk(p_sp, 0x505000, u_rw) == 0x505000,
              "it grows");
        int i_heap = regions(p_sp);
        CHECK(addrspace_fault(p_sp, 0x504fff, true, false)
              && addrspace_fault(p_sp, 0x500000, true, false),
              "into memory the program may use");
        u_made = outstanding;
        CHECK(addrspace_brk(p_sp, 0x501000, u_rw) == 0x501000
              && outstanding == u_made - 1 && regions(p_sp) == i_heap
              && !addrspace_fault(p_sp, 0x502000, true, false),
              "and shrinks, giving back what it leaves");
        addrspace_add_region(p_sp, 0x510000, 0x520000, u_rw, VMA_ANON,
                             NULL, 0, 0);
        CHECK(addrspace_brk(p_sp, 0x518000, u_rw) == 0x501000,
              "and does not grow over something else");

        struct addrspace *p_kid = addrspace_fork(p_sp, kernel_space);
        CHECK(p_kid != NULL && addrspace_brk(p_kid, 0, u_rw) == 0x501000
              && addrspace_brk(p_kid, 0x502000, u_rw) == 0x502000,
              "a forked child's break is where its parent's was, and "
              "grows from there");
        addrspace_put(p_kid);

        struct addrspace *p_none = addrspace_create(kernel_space);
        CHECK(addrspace_brk(p_none, 0x2000, u_rw) == 0
              && regions(p_none) == 0,
              "a space with no break has none to grow, least of all from "
              "address 0");
        addrspace_put(p_none);

        addrspace_put(p_sp);
        CHECK(outstanding == u_level, "with nothing leaked");
    }

    /* a page still shared after a fork, in a range made read-only */
    {
        uint64_t u_level = outstanding;
        uint64_t u_rw = PTE_USER | PTE_WRITE;
        struct addrspace *p_parent = addrspace_create(kernel_space);
        uint64_t u_at = addrspace_map_anon(p_parent, 0, 4096, u_rw, false);
        addrspace_fault(p_parent, u_at, true, false);
        struct addrspace *p_child = addrspace_fork(p_parent, kernel_space);

        CHECK(addrspace_protect(p_child, u_at, 4096, PTE_USER)
              && !addrspace_fault(p_child, u_at, true, true),
              "is not copied to be written: it may not be written");
        CHECK(addrspace_protect(p_child, u_at, 4096, u_rw)
              && !(vmm_flags(p_child->pml4, u_at) & PTE_WRITE)
              && addrspace_fault(p_child, u_at, true, true)
              && vmm_translate(p_child->pml4, u_at)
                 != vmm_translate(p_parent->pml4, u_at),
              "and made writable again, it is still shared until a write "
              "makes the copy");

        addrspace_put(p_child);
        addrspace_put(p_parent);
        CHECK(outstanding == u_level, "and nothing leaked");
    }

    /* one region becoming two needs somewhere to put the second */
    {
        uint64_t u_rw = PTE_USER | PTE_WRITE;
        struct addrspace *p_sp = addrspace_create(kernel_space);
        uint64_t u_big = addrspace_map_anon(p_sp, 0, 16 * 4096, u_rw, false);
        for (size_t sz_at = 1; sz_at < VMA_MAX; sz_at++) {
            addrspace_add_region(p_sp, 0x10000000 + sz_at * 0x10000,
                                 0x10000000 + sz_at * 0x10000 + 4096, u_rw,
                                 VMA_FILE, NULL, 0, 0);
        }
        CHECK(regions(p_sp) == VMA_MAX
              && !addrspace_unmap(p_sp, u_big + 4096, 4096)
              && regions(p_sp) == VMA_MAX,
              "so with no room, a hole is refused and nothing changes");
        CHECK(addrspace_unmap(p_sp, u_big, 4096),
              "while trimming an end needs no room at all");
        addrspace_put(p_sp);
    }

    /*
     * a space a process's threads share: a use each, the faults one
     * thread makes about what another has already answered, and a frame
     * let go of only once no core can still be translating to it
     */
    {
        uint64_t u_rw = PTE_USER | PTE_WRITE;
        before = outstanding;
        struct addrspace *p_sp = addrspace_create(kernel_space);
        uint64_t u_at = addrspace_map_anon(p_sp, 0, 160 * 4096, u_rw, false);
        addrspace_fault(p_sp, u_at + 150 * 4096, true, false);
        int i_alone = s_i_shootdowns;
        CHECK(addrspace_unmap(p_sp, u_at + 150 * 4096, 4096)
              && s_i_shootdowns == i_alone,
              "a space no other core is running tells no core anything, "
              "none of them holding a translation into it");
        run_elsewhere(p_sp);
        CHECK(addrspace_fault(p_sp, u_at, true, false), "a page is made");
        uint64_t u_phys = vmm_translate(p_sp->pml4, u_at);
        *(uint8_t *)pmm_phys_to_virt(u_phys) = 0x5a;
        uint64_t u_made = outstanding;
        CHECK(addrspace_fault(p_sp, u_at, true, false)
              && outstanding == u_made
              && vmm_translate(p_sp->pml4, u_at) == u_phys
              && *(uint8_t *)pmm_phys_to_virt(u_phys) == 0x5a,
              "a second thread's fault on it, from before it was made, "
              "finds it there and makes no second one over what the first "
              "wrote");
        CHECK(addrspace_fault(p_sp, u_at, false, false)
              && outstanding == u_made,
              "and so does a read that found nothing there");
        CHECK(addrspace_fault(p_sp, u_at, true, true),
              "and a write fault on a page already writable is a "
              "translation from before, made again");
        CHECK(!addrspace_fault(p_sp, u_at, false, true),
              "while a read of a present page is still a real fault");

        int i_shot = s_i_shootdowns;
        CHECK(addrspace_unmap(p_sp, u_at + 40 * 4096, 4096)
              && s_i_shootdowns == i_shot,
              "dropping a page that was never made tells no core anything");

        for (uint64_t u_page = 1; u_page < 150; u_page++) {
            addrspace_fault(p_sp, u_at + u_page * 4096, true, false);
        }
        uint64_t u_full = outstanding;
        i_shot = s_i_shootdowns;
        CHECK(addrspace_unmap(p_sp, u_at, 10 * 4096)
              && outstanding == u_full - 10
              && s_i_shootdowns == i_shot + 1
              && s_u_out_at_shootdown == u_full,
              "and dropping some tells every core before one frame of "
              "them is given back");
        i_shot = s_i_shootdowns;
        CHECK(addrspace_unmap(p_sp, u_at + 10 * 4096, 150 * 4096)
              && outstanding == u_full - 149
              && s_i_shootdowns == i_shot + 3,
              "more than one batch is told a batch at a time");

        CHECK(addrspace_get(p_sp) == p_sp && p_sp->u_users == 2,
              "a second thread is a second use of the space");
        addrspace_put(p_sp);
        CHECK(p_sp->u_users == 1 && outstanding > before,
              "and the first to let go leaves it to the other");
        addrspace_put(p_sp);
        CHECK(outstanding == before, "which frees it with the last");
    }

    /* a copy made for a write is told to every core before the write */
    {
        uint64_t u_rw = PTE_USER | PTE_WRITE;
        struct addrspace *p_par = addrspace_create(kernel_space);
        uint64_t u_at = addrspace_map_anon(p_par, 0, 4096, u_rw, false);
        addrspace_fault(p_par, u_at, true, false);
        run_elsewhere(p_par);
        run_elsewhere(p_par);
        struct addrspace *p_kid = addrspace_fork(p_par, kernel_space);
        run_elsewhere(p_kid);
        uint64_t u_shared = vmm_translate(p_par->pml4, u_at);
        int i_shot = s_i_shootdowns;
        CHECK(addrspace_fault(p_par, u_at, true, true)
              && vmm_translate(p_par->pml4, u_at) != u_shared
              && s_i_shootdowns == i_shot + 1,
              "a write to a page a fork shares makes a copy, and every "
              "core forgets the shared one before the write is let "
              "through");
        CHECK(addrspace_fault(p_kid, u_at, true, true)
              && vmm_translate(p_kid->pml4, u_at) == u_shared
              && s_i_shootdowns == i_shot + 1,
              "and the last holder takes it back where it is, with "
              "nobody to tell");
        addrspace_put(p_kid);
        addrspace_put(p_par);
    }

    before = outstanding;
    struct addrspace *empty = addrspace_create(kernel_space);
    addrspace_put(empty);
    CHECK(outstanding == before, "an unused space costs nothing once freed");

    if (!failures) printf("all good\n");
    return failures;
}
