// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_pvh.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a hypervisor's start info, read into the handoff a loader writes.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include <asm/pvh.h>

static int s_i_failures;
#define CHECK(c, m) \
    do { if (!(c)) { printf("FAIL: %s\n", m); s_i_failures++; } } while (0)

/*
 * a pretend physical memory, so the start info, its map and its module
 * list have addresses, and so do the bios areas below a megabyte. the
 * machine the map describes is much bigger, and none of it needs to be
 * here, since nothing reads it
 */
static uint8_t s_arr_mem[0x110000];
static const void *read_phys(uint64_t u_at)
{
    return (u_at < sizeof s_arr_mem) ? s_arr_mem + u_at : NULL;
}

#define INFO_AT     0x100000
#define MAP_AT      0x101000
#define MODS_AT     0x102000

#define PAGE        4096ull
#define K_PHYS      0x02000000ull
#define K_VIRT      0xffffffff80000000ull
#define K_BYTES     0x00244123ull           /* ends inside a page */
#define A_AT        0x3fcad800ull           /* and starts inside one */
#define A_BYTES     0x00329a00ull
#define EDGES_MAX   64

/* what qemu's firmware hands a q35 with 1 GiB, as the kernel printed it */
static const struct hvm_memmap_table_entry s_arr_qemu[] = {
    { 0x0000000000, 0x000009fc00, PVH_E820_USABLE,   0 },
    { 0x000009fc00, 0x0000000400, PVH_E820_RESERVED, 0 },
    { 0x00000f0000, 0x0000010000, PVH_E820_RESERVED, 0 },
    { 0x0000100000, 0x003fedf000, PVH_E820_USABLE,   0 },
    { 0x003ffdf000, 0x0000021000, PVH_E820_RESERVED, 0 },
    { 0x00b0000000, 0x0010000000, PVH_E820_RESERVED, 0 },
    { 0x00fed1c000, 0x0000004000, PVH_E820_RESERVED, 0 },
    { 0x00fffc0000, 0x0000040000, PVH_E820_RESERVED, 0 },
    { 0xfd00000000, 0x0300000000, PVH_E820_RESERVED, 0 },
};
#define QEMU_N (sizeof s_arr_qemu / sizeof s_arr_qemu[0])

static struct hvm_start_info *info(void)
{
    return (struct hvm_start_info *)(s_arr_mem + INFO_AT);
}

static void machine(const struct hvm_memmap_table_entry *arr_map,
                    uint32_t u_count, uint32_t u_mods)
{
    memset(s_arr_mem, 0, sizeof s_arr_mem);
    struct hvm_start_info *p_info = info();
    p_info->magic = PVH_START_MAGIC;
    p_info->version = 1;
    p_info->nr_modules = u_mods;
    p_info->modlist_paddr = MODS_AT;
    p_info->memmap_paddr = MAP_AT;
    p_info->memmap_entries = u_count;
    memcpy(s_arr_mem + MAP_AT, arr_map, u_count * sizeof *arr_map);
    struct hvm_modlist_entry *p_mod =
        (struct hvm_modlist_entry *)(s_arr_mem + MODS_AT);
    p_mod->paddr = A_AT;
    p_mod->size = A_BYTES;
}

static const struct boot_handoff *start(void)
{
    return pvh_handoff(INFO_AT, K_PHYS, K_VIRT, K_BYTES, read_phys);
}

static const struct boot_memmap_entry *map_of(const struct boot_handoff *p_h)
{
    return (const struct boot_memmap_entry *)(uintptr_t)p_h->memmap;
}

/* the type the map gives an address, or -1 for none */
static int64_t type_at(const struct boot_handoff *p_h, uint64_t u_at)
{
    const struct boot_memmap_entry *arr_map = map_of(p_h);
    for (uint64_t u_i = 0; u_i < p_h->memmap_count; u_i++) {
        if (u_at >= arr_map[u_i].base
            && u_at < arr_map[u_i].base + arr_map[u_i].length) {
            return (int64_t)arr_map[u_i].type;
        }
    }
    return -1;
}

static uint64_t down(uint64_t u_at)
{
    return u_at & ~(PAGE - 1);
}

static uint64_t up(uint64_t u_at)
{
    return (u_at + PAGE - 1) & ~(PAGE - 1);
}

/*
 * what an address should be, said plainly: the firmware's type, and for
 * usable memory, the kernel's when it is under the kernel or the archive
 * by the page, the loader's below a megabyte, usable otherwise
 */
static int64_t wanted(const struct hvm_memmap_table_entry *arr_map,
                      size_t sz_count, bool b_archive, uint64_t u_at)
{
    for (size_t sz_i = 0; sz_i < sz_count; sz_i++) {
        if (u_at < arr_map[sz_i].addr
            || u_at >= arr_map[sz_i].addr + arr_map[sz_i].size) {
            continue;
        }
        switch (arr_map[sz_i].type) {
        case PVH_E820_USABLE:
            break;
        case PVH_E820_ACPI:
            return BOOT_MEM_ACPI_RECLAIMABLE;
        case PVH_E820_NVS:
            return BOOT_MEM_ACPI_NVS;
        case PVH_E820_BAD:
            return BOOT_MEM_BAD;
        default:
            return BOOT_MEM_RESERVED;
        }
        bool b_kernel = u_at >= down(K_PHYS) && u_at < up(K_PHYS + K_BYTES);
        bool b_in_archive = b_archive && u_at >= down(A_AT)
                            && u_at < up(A_AT + A_BYTES);
        if (b_kernel || b_in_archive) {
            return BOOT_MEM_KERNEL;
        }
        return (u_at < 0x100000) ? BOOT_MEM_LOADER : BOOT_MEM_USABLE;
    }
    return -1;
}

/*
 * the map against the plain rule at every edge there is, and its shape:
 * in order, nothing overlapping, nothing touching that is the same, and
 * as much memory as the firmware said
 */
static bool map_ok(const struct boot_handoff *p_h,
                   const struct hvm_memmap_table_entry *arr_map,
                   size_t sz_count, bool b_archive)
{
    const struct boot_memmap_entry *arr_out = map_of(p_h);
    uint64_t u_in = 0;
    uint64_t u_out = 0;
    bool b_ok = true;

    for (size_t sz_i = 0; sz_i < sz_count; sz_i++) {
        u_in += arr_map[sz_i].size;
    }
    for (uint64_t u_i = 0; u_i < p_h->memmap_count; u_i++) {
        u_out += arr_out[u_i].length;
        if (u_i > 0) {
            uint64_t u_end = arr_out[u_i - 1].base + arr_out[u_i - 1].length;
            b_ok = b_ok && arr_out[u_i].base >= u_end;
            b_ok = b_ok && !(arr_out[u_i].base == u_end
                             && arr_out[u_i].type == arr_out[u_i - 1].type);
        }
    }
    b_ok = b_ok && u_in == u_out;

    uint64_t arr_edges[EDGES_MAX];
    size_t sz_edges = 0;
    arr_edges[sz_edges++] = 0x100000;
    arr_edges[sz_edges++] = K_PHYS;
    arr_edges[sz_edges++] = K_PHYS + K_BYTES;
    arr_edges[sz_edges++] = A_AT;
    arr_edges[sz_edges++] = A_AT + A_BYTES;
    for (size_t sz_i = 0; sz_i < sz_count && sz_edges + 2 <= EDGES_MAX;
         sz_i++) {
        arr_edges[sz_edges++] = arr_map[sz_i].addr;
        arr_edges[sz_edges++] = arr_map[sz_i].addr + arr_map[sz_i].size;
    }
    for (size_t sz_i = 0; sz_i < sz_edges; sz_i++) {
        uint64_t u_edge = arr_edges[sz_i];
        uint64_t arr_near[] = { u_edge - PAGE, u_edge - 1, u_edge,
                                u_edge + 1, u_edge + PAGE };
        for (size_t sz_j = 0; sz_j < sizeof arr_near / sizeof arr_near[0];
             sz_j++) {
            int64_t i_got = type_at(p_h, arr_near[sz_j]);
            int64_t i_want = wanted(arr_map, sz_count, b_archive,
                                    arr_near[sz_j]);
            if (i_got != i_want) {
                printf("  at %#llx: %lld, wanted %lld\n",
                       (unsigned long long)arr_near[sz_j],
                       (long long)i_got, (long long)i_want);
                b_ok = false;
            }
        }
    }
    return b_ok;
}

static void put_rsdp(uint64_t u_at, bool b_good)
{
    uint8_t *p_rsdp = s_arr_mem + u_at;
    memcpy(p_rsdp, "RSD PTR ", 8);
    p_rsdp[15] = 0;
    uint8_t u_sum = 0;
    for (int i_at = 0; i_at < 20; i_at++) {
        u_sum = (uint8_t)(u_sum + p_rsdp[i_at]);
    }
    p_rsdp[8] = (uint8_t)(p_rsdp[8] - u_sum + (b_good ? 0 : 1));
}

int main(void)
{
    const struct boot_handoff *p_h;

    /* the machine qemu makes */
    machine(s_arr_qemu, QEMU_N, 1);
    p_h = start();
    CHECK(p_h != NULL, "qemu's start info is read");
    if (p_h == NULL) {
        return 1;
    }
    CHECK(p_h->magic == BOOT_MAGIC && p_h->revision == BOOT_REVISION,
          "into a handoff with the boot magic, of this revision");
    CHECK(p_h->hhdm == BOOT_HHDM, "with the direct map where the loader's is");
    CHECK(p_h->kernel_phys == K_PHYS && p_h->kernel_virt == K_VIRT,
          "saying where the kernel is and where it is linked");
    CHECK(p_h->ramdisk == BOOT_HHDM + A_AT && p_h->ramdisk_size == A_BYTES,
          "the first module is the archive, through the direct map");
    CHECK(p_h->fb.width == 0, "and there is no video mode");
    CHECK(map_ok(p_h, s_arr_qemu, QEMU_N, true),
          "the map is the firmware's, with the kernel's and the loader's "
          "taken out of what is usable");

    struct boot_memmap_entry arr_first[PVH_MAP_MAX];
    uint64_t u_first = p_h->memmap_count;
    memcpy(arr_first, map_of(p_h), u_first * sizeof arr_first[0]);

    /* the same map in the reverse order */
    struct hvm_memmap_table_entry arr_backwards[QEMU_N];
    for (size_t sz_i = 0; sz_i < QEMU_N; sz_i++) {
        arr_backwards[sz_i] = s_arr_qemu[QEMU_N - 1 - sz_i];
    }
    machine(arr_backwards, QEMU_N, 1);
    p_h = start();
    CHECK(p_h != NULL && p_h->memmap_count == u_first
          && memcmp(map_of(p_h), arr_first,
                    u_first * sizeof arr_first[0]) == 0,
          "a map out of order comes out as the same map, in order");

    /* no archive */
    machine(s_arr_qemu, QEMU_N, 0);
    p_h = start();
    CHECK(p_h != NULL && p_h->ramdisk == 0 && p_h->ramdisk_size == 0,
          "no modules is no archive");
    CHECK(p_h != NULL && map_ok(p_h, s_arr_qemu, QEMU_N, false),
          "and the memory it would have been in is usable");

    /* an archive across the edge between two usable entries */
    {
        struct hvm_memmap_table_entry arr_split[QEMU_N + 1];
        size_t sz_split = 0;
        for (size_t sz_i = 0; sz_i < QEMU_N; sz_i++) {
            const struct hvm_memmap_table_entry *p_e = &s_arr_qemu[sz_i];
            if (p_e->addr != 0x100000) {
                arr_split[sz_split++] = *p_e;
                continue;
            }
            uint64_t u_cut = 0x3fe00000;
            arr_split[sz_split++] = (struct hvm_memmap_table_entry){
                0x100000, u_cut - 0x100000, PVH_E820_USABLE, 0 };
            arr_split[sz_split++] = (struct hvm_memmap_table_entry){
                u_cut, p_e->addr + p_e->size - u_cut, PVH_E820_USABLE, 0 };
        }
        machine(arr_split, (uint32_t)sz_split, 1);
        p_h = start();
        CHECK(p_h != NULL && map_ok(p_h, arr_split, sz_split, true),
              "an archive across two usable entries is kept in both");
        CHECK(p_h != NULL && p_h->memmap_count == u_first,
              "and the firmware cutting its memory in two cuts nothing");
    }

    /* where the acpi tables are */
    machine(s_arr_qemu, QEMU_N, 1);
    info()->rsdp_paddr = 0xfe300;
    p_h = start();
    CHECK(p_h != NULL && p_h->rsdp == 0xfe300,
          "an rsdp the start info names is the one used");

    machine(s_arr_qemu, QEMU_N, 1);
    put_rsdp(0xf5a00, true);
    p_h = start();
    CHECK(p_h != NULL && p_h->rsdp == 0xf5a00,
          "one it leaves out is found in the bios's area");

    machine(s_arr_qemu, QEMU_N, 1);
    s_arr_mem[0x40e] = 0xc0;
    s_arr_mem[0x40f] = 0x9f;
    put_rsdp(0x9fc10, true);
    put_rsdp(0xf5a00, true);
    p_h = start();
    CHECK(p_h != NULL && p_h->rsdp == 0x9fc10,
          "or in the extended data area first, by the segment the bios "
          "leaves at 0x40e");

    machine(s_arr_qemu, QEMU_N, 1);
    put_rsdp(0xf5a00, false);
    put_rsdp(0xf5a08, true);
    p_h = start();
    CHECK(p_h != NULL && p_h->rsdp == 0,
          "and never by a bad checksum or off a sixteen-byte boundary");

    /* what is refused */
    machine(s_arr_qemu, QEMU_N, 1);
    info()->magic ^= 1;
    CHECK(start() == NULL, "a start info without its magic is refused");

    machine(s_arr_qemu, QEMU_N, 1);
    info()->version = 0;
    CHECK(start() == NULL, "and one too old to have a memory map");

    machine(s_arr_qemu, 0, 1);
    CHECK(start() == NULL, "and one whose map is empty");

    machine(s_arr_qemu, QEMU_N, 1);
    info()->memmap_entries = PVH_MAP_MAX + 1;
    CHECK(start() == NULL, "and one with more memory than the map holds");

    machine(s_arr_qemu, QEMU_N, 1);
    info()->memmap_paddr = sizeof s_arr_mem;
    CHECK(start() == NULL, "and one whose map cannot be read");

    machine(s_arr_qemu, QEMU_N, 1);
    info()->modlist_paddr = sizeof s_arr_mem;
    CHECK(start() == NULL, "and one whose modules cannot be read");

    CHECK(pvh_handoff(sizeof s_arr_mem, K_PHYS, K_VIRT, K_BYTES,
                      read_phys) == NULL,
          "and nothing at all");

    /*
     * as many entries as the map holds, the kernel inside one of them:
     * cut in three, it is two more than there is room for
     */
    {
        static struct hvm_memmap_table_entry s_arr_many[PVH_MAP_MAX];
        for (size_t sz_i = 0; sz_i < PVH_MAP_MAX; sz_i++) {
            s_arr_many[sz_i] = (struct hvm_memmap_table_entry){
                0x1c00000 + sz_i * 0x1000000, 0x800000, PVH_E820_USABLE, 0 };
        }
        machine(s_arr_many, PVH_MAP_MAX, 0);
        CHECK(start() == NULL,
              "a map that does not fit once it is cut is refused, not cut "
              "short");
    }

    if (!s_i_failures) printf("all good\n");
    return s_i_failures;
}
