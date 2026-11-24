// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_boot.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the boot protocol, revision 1, held to the bytes a loader writes.
 */

#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

#include <velvet/boot.h>

static int s_i_failures;

#define CHECK(cond, what) do {                                          \
        if (!(cond)) {                                                  \
            printf("  FAIL %s (%s:%d)\n", what, __FILE__, __LINE__);     \
            s_i_failures++;                                             \
        }                                                               \
    } while (0)

/*
 * one field, at the offset and of the size revision 1 gives it. a loader
 * writes these bytes from a declaration of its own, so the numbers are
 * the protocol, and a header that moved a field is a kernel that reads
 * every loader written for it wrong
 */
#define FIELD(type, field, at, size)                                    \
    CHECK(offsetof(struct type, field) == (at)                          \
          && sizeof(((struct type *)0)->field) == (size),               \
          #type "." #field " is at " #at ", " #size " bytes")

#define SIZE(type, size)                                                \
    CHECK(sizeof(struct type) == (size), #type " is " #size " bytes")

static void test_constants(void)
{
    CHECK(BOOT_MAGIC == 0x50484c4d4e30ull, "the magic is PHLMN0");
    CHECK(BOOT_REVISION == 1, "the revision is 1");
    CHECK(BOOT_HHDM == 0xffff800000000000ull,
          "the direct map starts at 0xffff800000000000");
    CHECK(BOOT_TABLE_LBA == 32, "the table is at block 32");

    CHECK(BOOT_MEM_USABLE == 0 && BOOT_MEM_RESERVED == 1
          && BOOT_MEM_ACPI_RECLAIMABLE == 2 && BOOT_MEM_ACPI_NVS == 3
          && BOOT_MEM_BAD == 4 && BOOT_MEM_LOADER == 5
          && BOOT_MEM_KERNEL == 6,
          "every kind of memory has its number");
}

static void test_handoff(void)
{
    FIELD(boot_handoff, magic, 0, 8);
    FIELD(boot_handoff, revision, 8, 8);
    FIELD(boot_handoff, hhdm, 16, 8);
    FIELD(boot_handoff, kernel_phys, 24, 8);
    FIELD(boot_handoff, kernel_virt, 32, 8);
    FIELD(boot_handoff, memmap, 40, 8);
    FIELD(boot_handoff, memmap_count, 48, 8);
    FIELD(boot_handoff, ramdisk, 56, 8);
    FIELD(boot_handoff, ramdisk_size, 64, 8);
    FIELD(boot_handoff, rsdp, 72, 8);
    FIELD(boot_handoff, fb, 80, 56);
    SIZE(boot_handoff, 136);

    FIELD(boot_framebuffer, address, 0, 8);
    FIELD(boot_framebuffer, pitch, 8, 8);
    FIELD(boot_framebuffer, width, 16, 4);
    FIELD(boot_framebuffer, height, 20, 4);
    FIELD(boot_framebuffer, bpp, 24, 4);
    FIELD(boot_framebuffer, red_shift, 28, 4);
    FIELD(boot_framebuffer, red_size, 32, 4);
    FIELD(boot_framebuffer, green_shift, 36, 4);
    FIELD(boot_framebuffer, green_size, 40, 4);
    FIELD(boot_framebuffer, blue_shift, 44, 4);
    FIELD(boot_framebuffer, blue_size, 48, 4);
    SIZE(boot_framebuffer, 56);

    FIELD(boot_memmap_entry, base, 0, 8);
    FIELD(boot_memmap_entry, length, 8, 8);
    FIELD(boot_memmap_entry, type, 16, 8);
    SIZE(boot_memmap_entry, 24);
}

static void test_table(void)
{
    FIELD(boot_table, magic, 0, 8);
    FIELD(boot_table, handoff_lba, 8, 8);
    FIELD(boot_table, handoff_sectors, 16, 8);
    FIELD(boot_table, kernel_lba, 24, 8);
    FIELD(boot_table, kernel_sectors, 32, 8);
    FIELD(boot_table, kernel_size, 40, 8);
    FIELD(boot_table, ramdisk_lba, 48, 8);
    FIELD(boot_table, ramdisk_sectors, 56, 8);
    FIELD(boot_table, ramdisk_size, 64, 8);
    FIELD(boot_table, source_lba, 72, 8);
    FIELD(boot_table, source_sectors, 80, 8);
    FIELD(boot_table, source_size, 88, 8);
    SIZE(boot_table, 96);
}

int main(void)
{
    test_constants();
    test_handoff();
    test_table();

    if (s_i_failures > 0) {
        printf("  %d failed\n", s_i_failures);
        return 1;
    }
    return 0;
}
