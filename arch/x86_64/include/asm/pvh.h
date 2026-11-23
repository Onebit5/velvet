// SPDX-License-Identifier: GPL-2.0-only
/*
 * arch/x86_64/include/asm/pvh.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the kernel started by a hypervisor, with no loader in between.
 */

#ifndef ARCH_X86_64_ASM_PVH_H
#define ARCH_X86_64_ASM_PVH_H

#include <stdint.h>
#include <stddef.h>
#include <velvet/boot.h>

/*
 * a hypervisor starts a kernel itself, qemu's -kernel among them, when
 * the kernel's elf carries a note naming a 32-bit entry point. the cpu
 * arrives there in protected mode with paging off, and ebx holds the
 * physical address of a start info: where the memory is, the modules it
 * was handed, the first of them the archive -initrd names, and where the
 * acpi tables are, when it says, which qemu's does not. the layout is
 * the hypervisor's, so the names are too.
 *
 * pvh.asm makes the climb into long mode the loader makes, onto the same
 * three windows of 2 MiB pages, and pvh_handoff() reads the start info
 * into the handoff the loader would have written. from kmain on, the
 * kernel cannot tell which of the two started it, except that a machine
 * started this way has no video mode set, so its console is serial only.
 */

#define PVH_START_MAGIC     0x336ec578u     /* "xEn3", read as a number */

/* the memory map's types are the e820's */
#define PVH_E820_USABLE     1
#define PVH_E820_RESERVED   2
#define PVH_E820_ACPI       3
#define PVH_E820_NVS        4
#define PVH_E820_BAD        5

/* the most entries the handoff's memory map holds */
#define PVH_MAP_MAX         128

struct hvm_start_info {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;
    uint32_t nr_modules;
    uint64_t modlist_paddr;
    uint64_t cmdline_paddr;
    uint64_t rsdp_paddr;
    /* from version 1 on */
    uint64_t memmap_paddr;
    uint32_t memmap_entries;
    uint32_t reserved;
};

struct hvm_modlist_entry {
    uint64_t paddr;
    uint64_t size;
    uint64_t cmdline_paddr;
    uint64_t reserved;
};

struct hvm_memmap_table_entry {
    uint64_t addr;
    uint64_t size;
    uint32_t type;
    uint32_t reserved;
};

/*
 * the handoff for the start info at u_info, with the kernel u_bytes long
 * at u_phys and linked at u_virt, every physical address read through
 * p_read. NULL when what is there is not a start info this can read,
 * which boot_take_handoff() refuses as it refuses anything without the
 * boot magic. the handoff and its memory map are this file's own, so
 * there is one, for the one boot
 */
const struct boot_handoff *pvh_handoff(uint64_t u_info, uint64_t u_phys,
                                       uint64_t u_virt, uint64_t u_bytes,
                                       const void *(*p_read)(uint64_t u_at));

#endif
