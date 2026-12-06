; where the kernel begins when a hypervisor starts it, with no loader.
;
; qemu's -kernel, and any hypervisor that follows the same direct boot
; abi, looks in the elf for a note naming a 32-bit entry point, loads
; every segment at its physical address and jumps there: protected
; mode, paging off, flat segments, interrupts off, and ebx holding the
; physical address of a start info. a loader would have climbed into
; long mode and mapped the kernel before handing over, so this does the
; same climb onto the same three windows, 2 MiB pages throughout:
;
;   the first 4 GiB at 0, so this code keeps running when paging starts
;   the same 4 GiB again at the direct map, 0xffff800000000000
;   64 MiB from where the kernel is, at 0xffffffff80000000
;
; then pvh_handoff() reads the start info into the handoff a loader
; would have written, and kmain is entered the way a loader enters it,
; with that handoff in rdi and nothing to return to. a start info it
; cannot read gives it NULL, which kmain refuses before doing anything.
;
; the code before paging runs at physical addresses, and the linker
; puts the kernel at KERNEL_PHYS for KERNEL_VIRT, so PHYS() is that
; difference. the two numbers are linker.ld's too, and have to agree
; with it: a stub that disagreed would jump somewhere that is not this.

KERNEL_VIRT equ 0xffffffff80000000
KERNEL_PHYS equ 0x02000000
%define PHYS(x) ((x) - KERNEL_VIRT + KERNEL_PHYS)

BOOT_HHDM   equ 0xffff800000000000

XEN_ELFNOTE_PHYS32_ENTRY equ 18

PAGE        equ 4096
LARGE       equ 0x83            ; present, writable, a 2 MiB page
TABLE       equ 0x03            ; present, writable
STACK_BYTES equ 64 * 1024

CODE64      equ 0x08
DATA64      equ 0x10

extern kmain
extern pvh_handoff
extern __kernel_start
extern __kernel_end

; the note the hypervisor looks for. its address field is read as a
; whole word on a 64-bit elf, so it is one
section .pvh.note progbits alloc noexec nowrite align=4
    dd 4                        ; the name's length, its nul with it
    dd 8                        ; the address's
    dd XEN_ELFNOTE_PHYS32_ENTRY
    db "Xen", 0
    dq PHYS(pvh_start)

section .text
bits 32

global pvh_start
pvh_start:
    cli
    cld
    mov esi, ebx                ; the start info, for later
    mov esp, PHYS(pvh_stack_top)

    ; nothing assumed about what is in them: a stray bit in an unused
    ; entry is a fault with no obvious cause
    mov edi, PHYS(pvh_tables)
    mov ecx, PVH_TABLES_BYTES / 4
    xor eax, eax
    rep stosd

    mov edi, PHYS(pvh_pml4)
    mov dword [edi], PHYS(pvh_pdpt_low) + TABLE
    mov dword [edi + 256 * 8], PHYS(pvh_pdpt_low) + TABLE
    mov dword [edi + 511 * 8], PHYS(pvh_pdpt_high) + TABLE

    ; four directories, a gigabyte each, which the identity window and
    ; the direct map share, since they describe the same memory
    mov edi, PHYS(pvh_pdpt_low)
    mov eax, PHYS(pvh_pd_low) + TABLE
    mov ecx, 4
.pdpt:
    mov [edi], eax
    add edi, 8
    add eax, PAGE
    dec ecx
    jnz .pdpt

    mov edi, PHYS(pvh_pd_low)
    mov eax, LARGE
    mov ecx, 4 * 512
.pd:
    mov [edi], eax
    add edi, 8
    add eax, 0x200000
    dec ecx
    jnz .pd

    ; KERNEL_VIRT is entry 510 of the top directory pointer table
    mov edi, PHYS(pvh_pdpt_high)
    mov dword [edi + 510 * 8], PHYS(pvh_pd_kernel) + TABLE
    mov edi, PHYS(pvh_pd_kernel)
    mov eax, KERNEL_PHYS + LARGE
    mov ecx, 32
.pdk:
    mov [edi], eax
    add edi, 8
    add eax, 0x200000
    dec ecx
    jnz .pdk

    lgdt [PHYS(pvh_gdt_ptr)]

    mov eax, cr4
    or eax, 1 << 5              ; physical address extension
    mov cr4, eax
    mov eax, PHYS(pvh_pml4)
    mov cr3, eax
    mov ecx, 0xc0000080         ; long mode is enabled in an msr
    rdmsr
    or eax, 1 << 8
    wrmsr
    mov eax, cr0
    or eax, 1 << 31             ; and starts with paging
    mov cr0, eax

    jmp dword CODE64:PHYS(pvh_long_start)

bits 64
pvh_long_start:
    mov ax, DATA64
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov fs, ax
    mov gs, ax

    ; out of the identity window, onto the kernel's own addresses
    mov rax, .high
    jmp rax
.high:
    mov rsp, pvh_stack_top
    xor ebp, ebp

    mov edi, esi                ; the start info, as a physical address
    mov rsi, PHYS(__kernel_start)
    mov rdx, __kernel_start
    mov rcx, __kernel_end
    sub rcx, rdx
    lea r8, [rel pvh_read_direct]
    call pvh_handoff

    mov rdi, rax
    push 0
    jmp kmain

; a physical address through the direct map, which is how pvh_handoff
; reads the start info and what it points at
pvh_read_direct:
    mov rax, BOOT_HHDM
    add rax, rdi
    ret

section .rodata
align 8
pvh_gdt:
    dq 0
    dq 0x00af9a000000ffff       ; ring 0 code, long mode
    dq 0x00cf92000000ffff       ; ring 0 data
pvh_gdt_end:
pvh_gdt_ptr:
    dw pvh_gdt_end - pvh_gdt - 1
    dd PHYS(pvh_gdt)

; the tables and the stack are the kernel's own memory, so nothing hands
; them out while they are in use and nothing needs to give them back.
; the boot thread runs on this stack until it ends
section .bss nobits alloc noexec write align=4096
alignb PAGE
pvh_tables:
pvh_pml4:       resb PAGE
pvh_pdpt_low:   resb PAGE
pvh_pdpt_high:  resb PAGE
pvh_pd_low:     resb 4 * PAGE
pvh_pd_kernel:  resb PAGE
PVH_TABLES_BYTES equ $ - pvh_tables

alignb 16
pvh_stack:      resb STACK_BYTES
pvh_stack_top:
