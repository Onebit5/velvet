/*
 * linker script for the kernel.
 *
 * the __*_start/__*_end symbols exist so the vmm can map each section with
 * the permissions it deserves: text executable but not writable, rodata
 * neither, data writable but never executable. every section boundary is
 * page aligned because permissions come at page granularity.
 *
 * the kernel runs at KERNEL_VIRT and is loaded at KERNEL_PHYS, which is
 * what each segment's physical address says: a hypervisor starting it
 * loads it there, and a loader moves it to wherever it puts kernels by
 * the same amount for every segment. arch/x86_64/pvh.asm has both
 * numbers too, for the code that runs before paging, and they agree.
 */

OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kmain)

KERNEL_VIRT = 0xffffffff80000000;
KERNEL_PHYS = 0x02000000;

PHDRS
{
    text            PT_LOAD;
    rodata          PT_LOAD;
    data            PT_LOAD;
    note            PT_NOTE;
}

SECTIONS
{
    /* higher half, top 2GiB. this is what -mcmodel=kernel expects */
    . = KERNEL_VIRT;

    __kernel_start = .;

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __text_start = .;

    /* every section after this one keeps its distance from its load address */
    .text : AT(ADDR(.text) - KERNEL_VIRT + KERNEL_PHYS) {
        *(.text .text.*)
    } :text

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __text_end = .;
    __rodata_start = .;

    .rodata : {
        *(.rodata .rodata.*)
    } :rodata

    /*
     * where a hypervisor finds the entry point it starts the kernel at.
     * see pvh.asm
     */
    .pvh.note : ALIGN(4) {
        KEEP(*(.pvh.note))
    } :rodata :note

    /*
     * the instructions allowed to fault on a program's memory, each with
     * where to carry on when one does. see uaccess.asm
     */
    .ex_table : ALIGN(8) {
        __ex_table_start = .;
        KEEP(*(__ex_table))
        __ex_table_end = .;
    } :rodata

    /*
     * the symbol table, generated from a first link pass and folded in
     * by a second. it sits after .text deliberately: growing it shifts
     * .data around but can never move a function, which is the whole
     * reason a two-pass build is sound rather than a fixed point we
     * have to iterate towards. read-only and non-executable like the
     * rest of rodata.
     */
    .ksyms : {
        *(.ksyms)
    } :rodata

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __rodata_end = .;
    __data_start = .;

    .data : {
        *(.data .data.*)
    } :data

    .bss : {
        *(.bss .bss.*)
        *(COMMON)
    } :data

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __data_end = .;
    __kernel_end = .;

    /DISCARD/ : {
        *(.eh_frame*)
        *(.note .note.*)
    }
}
