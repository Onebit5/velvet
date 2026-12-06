// SPDX-License-Identifier: GPL-2.0-only
/*
 * arch/x86_64/pvh.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the start info a hypervisor leaves, read into the handoff a loader
 * would have written.
 */

#include <asm/pvh.h>
#include <asm/acpi.h>
#include <velvet/string.h>

#define PAGE        4096ull

/* real mode's megabyte. the page the other cores wake on is in it */
#define LOW_END     0x100000ull

/* what the kernel keeps of usable memory: its image and the archive */
#define KEPT_MAX    2

/*
 * where the acpi tables are found when nobody says: the segment of the
 * bios's extended data area, which its own data area holds at 0x40e,
 * and the bios's 128 KiB below a megabyte
 */
#define BDA_EBDA        0x40eull
#define EBDA_LOOK       1024ull
#define BIOS_AREA       0xe0000ull
#define BIOS_AREA_LOOK  0x20000ull
#define RSDP_LEN        20

struct span {
    uint64_t u_start;
    uint64_t u_end;
};

static struct boot_handoff s_handoff;
static struct boot_memmap_entry s_arr_map[PVH_MAP_MAX];
static size_t s_sz_map;
static struct hvm_memmap_table_entry s_arr_e820[PVH_MAP_MAX];

static uint64_t type_of(uint32_t u_e820)
{
    switch (u_e820) {
    case PVH_E820_USABLE:
        return BOOT_MEM_USABLE;
    case PVH_E820_ACPI:
        return BOOT_MEM_ACPI_RECLAIMABLE;
    case PVH_E820_NVS:
        return BOOT_MEM_ACPI_NVS;
    case PVH_E820_BAD:
        return BOOT_MEM_BAD;
    default:
        return BOOT_MEM_RESERVED;
    }
}

/*
 * what a piece of usable memory is to the kernel. its image and the
 * archive are its own. below a megabyte is the loader's, the way a
 * loader leaves it: the other cores wake on a page there before the
 * boot is over, and the loader's is the memory nobody is handed until
 * the boot is over. the rest is free
 */
static uint64_t kind_of(uint64_t u_at, const struct span *arr_kept,
                        size_t sz_kept)
{
    for (size_t sz_at = 0; sz_at < sz_kept; sz_at++) {
        if (u_at >= arr_kept[sz_at].u_start && u_at < arr_kept[sz_at].u_end) {
            return BOOT_MEM_KERNEL;
        }
    }
    return (u_at < LOW_END) ? BOOT_MEM_LOADER : BOOT_MEM_USABLE;
}

/*
 * [u_base, u_end) onto the map: the last entry made longer when it ends
 * where this starts and is of the same kind, a new one otherwise, and
 * nothing for nothing. false when the map is full
 */
static bool add(uint64_t u_base, uint64_t u_end, uint64_t u_type)
{
    if (u_end <= u_base) {
        return true;
    }
    if (s_sz_map > 0) {
        struct boot_memmap_entry *p_last = &s_arr_map[s_sz_map - 1];
        if (p_last->type == u_type
            && p_last->base + p_last->length == u_base) {
            p_last->length += u_end - u_base;
            return true;
        }
    }
    if (s_sz_map == PVH_MAP_MAX) {
        return false;
    }
    s_arr_map[s_sz_map++] = (struct boot_memmap_entry){
        .base = u_base, .length = u_end - u_base, .type = u_type,
    };
    return true;
}

static void sort_cuts(uint64_t *arr_cuts, size_t sz_cuts)
{
    for (size_t sz_at = 1; sz_at < sz_cuts; sz_at++) {
        uint64_t u_cut = arr_cuts[sz_at];
        size_t sz_to = sz_at;
        for (; sz_to > 0 && arr_cuts[sz_to - 1] > u_cut; sz_to--) {
            arr_cuts[sz_to] = arr_cuts[sz_to - 1];
        }
        arr_cuts[sz_to] = u_cut;
    }
}

/*
 * usable memory, cut wherever what it is to the kernel changes inside
 * it, each piece of it the kind its first byte is
 */
static bool add_usable(uint64_t u_base, uint64_t u_end,
                       const struct span *arr_kept, size_t sz_kept)
{
    uint64_t arr_cuts[2 * KEPT_MAX + 2];
    size_t sz_cuts = 0;

    arr_cuts[sz_cuts++] = LOW_END;
    for (size_t sz_at = 0; sz_at < sz_kept; sz_at++) {
        arr_cuts[sz_cuts++] = arr_kept[sz_at].u_start;
        arr_cuts[sz_cuts++] = arr_kept[sz_at].u_end;
    }
    arr_cuts[sz_cuts++] = u_end;
    sort_cuts(arr_cuts, sz_cuts);

    uint64_t u_from = u_base;
    for (size_t sz_at = 0; sz_at < sz_cuts && u_from < u_end; sz_at++) {
        uint64_t u_to = arr_cuts[sz_at] < u_end ? arr_cuts[sz_at] : u_end;
        if (u_to > u_from) {
            if (!add(u_from, u_to, kind_of(u_from, arr_kept, sz_kept))) {
                return false;
            }
            u_from = u_to;
        }
    }
    return true;
}

/* the firmware's map in the order of its addresses, which it need not be */
static void sort_e820(size_t sz_count)
{
    for (size_t sz_at = 1; sz_at < sz_count; sz_at++) {
        struct hvm_memmap_table_entry e = s_arr_e820[sz_at];
        size_t sz_to = sz_at;
        for (; sz_to > 0 && s_arr_e820[sz_to - 1].addr > e.addr; sz_to--) {
            s_arr_e820[sz_to] = s_arr_e820[sz_to - 1];
        }
        s_arr_e820[sz_to] = e;
    }
}

/*
 * the rsdp, for a start info that leaves it 0: "RSD PTR " on a
 * sixteen-byte boundary in the first KiB of the extended data area or
 * in the bios's area, at the start of twenty bytes that add up to zero.
 * 0 when it is in neither, which is a machine with no acpi tables
 */
static uint64_t find_rsdp(const void *(*p_read)(uint64_t u_at))
{
    const uint16_t *p_segment = p_read(BDA_EBDA);
    uint64_t u_ebda = (p_segment != NULL) ? (uint64_t)*p_segment << 4 : 0;
    struct span arr_places[2] = {
        { u_ebda, (u_ebda != 0) ? u_ebda + EBDA_LOOK : 0 },
        { BIOS_AREA, BIOS_AREA + BIOS_AREA_LOOK },
    };

    for (size_t sz_at = 0; sz_at < 2; sz_at++) {
        for (uint64_t u_at = arr_places[sz_at].u_start;
             u_at + RSDP_LEN <= arr_places[sz_at].u_end; u_at += 16) {
            const uint8_t *p_here = p_read(u_at);
            if (p_here != NULL && memcmp(p_here, "RSD PTR ", 8) == 0
                && acpi_checksum_ok(p_here, RSDP_LEN)) {
                return u_at;
            }
        }
    }
    return 0;
}

static uint64_t page_down(uint64_t u_at)
{
    return u_at & ~(PAGE - 1);
}

static uint64_t page_up(uint64_t u_at)
{
    return (u_at + PAGE - 1) & ~(PAGE - 1);
}

const struct boot_handoff *pvh_handoff(uint64_t u_info, uint64_t u_phys,
                                       uint64_t u_virt, uint64_t u_bytes,
                                       const void *(*p_read)(uint64_t u_at))
{
    const struct hvm_start_info *p_info = p_read(u_info);

    /*
     * a start info of version 0 has no memory map in it, and a kernel
     * that guessed where the memory is would be wrong somewhere
     */
    if (p_info == NULL || p_info->magic != PVH_START_MAGIC
        || p_info->version < 1 || p_info->memmap_entries == 0
        || p_info->memmap_entries > PVH_MAP_MAX) {
        return NULL;
    }
    const struct hvm_memmap_table_entry *p_e820 =
        p_read(p_info->memmap_paddr);
    const struct hvm_modlist_entry *p_archive =
        (p_info->nr_modules > 0) ? p_read(p_info->modlist_paddr) : NULL;
    if (p_e820 == NULL || (p_info->nr_modules > 0 && p_archive == NULL)) {
        return NULL;
    }

    size_t sz_e820 = p_info->memmap_entries;
    memcpy(s_arr_e820, p_e820, sz_e820 * sizeof *p_e820);
    sort_e820(sz_e820);

    struct span arr_kept[KEPT_MAX];
    size_t sz_kept = 0;
    arr_kept[sz_kept++] = (struct span){
        page_down(u_phys), page_up(u_phys + u_bytes),
    };
    if (p_archive != NULL) {
        arr_kept[sz_kept++] = (struct span){
            page_down(p_archive->paddr),
            page_up(p_archive->paddr + p_archive->size),
        };
    }

    s_sz_map = 0;
    for (size_t sz_at = 0; sz_at < sz_e820; sz_at++) {
        const struct hvm_memmap_table_entry *p_e = &s_arr_e820[sz_at];
        uint64_t u_end = p_e->addr + p_e->size;
        bool b_room = (p_e->type == PVH_E820_USABLE)
                      ? add_usable(p_e->addr, u_end, arr_kept, sz_kept)
                      : add(p_e->addr, u_end, type_of(p_e->type));
        if (!b_room) {
            return NULL;
        }
    }

    memset(&s_handoff, 0, sizeof s_handoff);
    s_handoff.magic = BOOT_MAGIC;
    s_handoff.revision = BOOT_REVISION;
    s_handoff.hhdm = BOOT_HHDM;
    s_handoff.kernel_phys = u_phys;
    s_handoff.kernel_virt = u_virt;
    s_handoff.memmap = (uint64_t)(uintptr_t)s_arr_map;
    s_handoff.memmap_count = s_sz_map;
    s_handoff.ramdisk = (p_archive != NULL) ? BOOT_HHDM + p_archive->paddr : 0;
    s_handoff.ramdisk_size = (p_archive != NULL) ? p_archive->size : 0;
    s_handoff.rsdp = (p_info->rsdp_paddr != 0) ? p_info->rsdp_paddr
                                                : find_rsdp(p_read);
    return &s_handoff;
}
