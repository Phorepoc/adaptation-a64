/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* Rung P64-1: the L2 bootstrap for an A64 board (slot B, `go 0x40200000` from U-Boot in EL2); was, for QEMU virt: entered from QEMU -kernel (Linux arm64 boot protocol: x0 = DTB,
 * MMU off) at EL2 or EL1. Drops EL2 -> EL1, builds TTBR0 identity + TTBR1 high tables (4K granule, 39-bit VA,
 * 1 GB blocks), sets MAIR/TCR/SCTLR, jumps to the high-linked C entry.
 * Provenance:
 *   basis:   spec: Arm ARM (DDI 0487) D5 (VMSAv8-64 translation), D13 (HCR_EL2, SPSR, MAIR, TCR, SCTLR);
 *            the arm64 Image header layout from the Linux kernel's booting document (a format spec, read only for
 *            the 64-byte header fields: code0/1, text_offset, image_size, flags, magic "ARM\x64")
 *   derived: new code (our own)
 *   not-read: Linux head.S, U-Boot, TF-A (GPL / not consulted)
 */
#include "el2_setup.inc"
#define KVA_OFF 0xFFFFFF8000000000      /* TTBR1 VA = PA + KVA_OFF for the first 2 GB of PA */
    .section .head, "ax"
    .globl _start
_start:
    b       entry                       /* code0 */
    .long   0                           /* code1 */
    .quad   0x80000                     /* text_offset */
    .quad   _image_size                 /* image_size (from the link) */
    .quad   0xA                         /* flags: LE, 4K pages, anywhere */
    .quad   0, 0, 0
    .ascii  "ARM\x64"                   /* magic */
    .long   0
entry:
    mov     x19, x0                     /* DTB */
    /* P64-1 breadcrumb (PhoneLab peek 0x9FFFF000 after the reset): 'P64S', stage 1 */
    ldr     x1, =0x9FFFF000
    ldr     w2, =0x53343650
    str     w2, [x1]
    mov     w2, #1
    str     w2, [x1, #4]
    mrs     x2, CurrentEL
    str     w2, [x1, #8]
    dsb     sy
    /* P64-1 LED: red only (PD19; PD18 green, PD20 blue; port D DAT = 0x01C2087C, outputs set up by boot.cmd) */
    ldr     x1, =0x01C2087C
    ldr     w2, [x1]
    bic     w2, w2, #(7 << 18)
    orr     w2, w2, #(1 << 19)
    str     w2, [x1]
    mrs     x20, CurrentEL
    lsr     x20, x20, #2
    cmp     x20, #2
    b.ne    at_el1
    /* EL2 -> EL1: AArch64 EL1, no traps of EL1 timer/counter, EL1h with DAIF masked */
    EL2_SETUP
    mov     x1, #0x3c5                  /* SPSR: DAIF + EL1h */
    msr     spsr_el2, x1
    adr     x1, at_el1
    msr     elr_el2, x1
    eret
at_el1:
    /* P64-1 breadcrumb (PhoneLab peek 0x9FFFF000 after the reset): 'P64S', stage 2 */
    ldr     x1, =0x9FFFF000
    ldr     w2, =0x53343650
    str     w2, [x1]
    mov     w2, #2
    str     w2, [x1, #4]
    mrs     x2, CurrentEL
    str     w2, [x1, #8]
    dsb     sy
    /* P64-1 LED: magenta = at EL1 (or entered below EL2), before the tables */
    ldr     x1, =0x01C2087C
    ldr     w2, [x1]
    bic     w2, w2, #(7 << 18)
    ldr     w3, =(1 << 19) | (1 << 20)
    orr     w2, w2, w3
    str     w2, [x1]
    /* clear the page-table area (PC-relative: we still run at the physical address) */
    adrp    x1, pt_l1_ttbr0                /* adrp: the image (with the L8 euser.dll blob) outgrew adr range */
    add     x1, x1, :lo12:pt_l1_ttbr0
    mov     x2, #(2 * 4096 / 8)
1:  str     xzr, [x1], #8
    subs    x2, x2, #1
    b.ne    1b
    /* L1 block descriptors: [0] PA 0 1 GB device (attr 0), [1] PA 1 GB 1 GB normal (attr 1) */
    ldr     x3, =0x0000000000000401 | (1 << 10) | (0 << 2) | (1 << 54) | (1 << 53)  /* AF, device, XN */
    ldr     x4, =0x0000000040000000 | 0x401 | (3 << 8) | (1 << 2)                    /* AF, ISH, normal */
    adrp    x1, pt_l1_ttbr0                /* adrp: the image (with the L8 euser.dll blob) outgrew adr range */
    add     x1, x1, :lo12:pt_l1_ttbr0
    str     x3, [x1, #0]
    str     x4, [x1, #8]
    ldr     x5, =0x0000000080000000 | 0x401 | (3 << 8) | (1 << 2)   /* PA 2-3 GB normal (the breadcrumb) */
    str     x5, [x1, #16]
    adrp    x1, pt_l1_ttbr1                /* adrp: the image (with the L8 euser.dll blob) outgrew adr range */
    add     x1, x1, :lo12:pt_l1_ttbr1             /* the same two GB, seen high */
    str     x3, [x1, #0]
    str     x4, [x1, #8]
    ldr     x5, =0x0000000080000000 | 0x401 | (3 << 8) | (1 << 2)   /* PA 2-3 GB normal (the breadcrumb) */
    str     x5, [x1, #16]
    ldr     x1, =0x000000000044FF00     /* MAIR: attr0 = Device-nGnRnE, attr1 = Normal WB RA WA, attr2 = Normal NC (mmboot.h KDescAttrNormalNC) */
    msr     mair_el1, x1
    /* TCR: T0SZ=T1SZ=25 (39-bit; L6/D4: the user window is [4 GB, 8 GB) = L1 entries 4-7 of a per-ASID table) (39-bit), 4K both, inner+outer WB WA, inner shareable, IPS=40 bit */
    ldr     x1, =(25) | (1 << 8) | (1 << 10) | (3 << 12) | (25 << 16) | (1 << 24) | (1 << 26) | (3 << 28) | (2 << 30) | (2 << 32)
    msr     tcr_el1, x1
    adrp    x1, pt_l1_ttbr0                /* adrp: the image (with the L8 euser.dll blob) outgrew adr range */
    add     x1, x1, :lo12:pt_l1_ttbr0
    msr     ttbr0_el1, x1
    adrp    x1, pt_l1_ttbr1                /* adrp: the image (with the L8 euser.dll blob) outgrew adr range */
    add     x1, x1, :lo12:pt_l1_ttbr1
    msr     ttbr1_el1, x1
    isb
    tlbi    vmalle1
    dsb     nsh
    mov     x1, #(3 << 20)              /* CPACR_EL1.FPEN: no trap (the compiler may use FP regs) */
    msr     cpacr_el1, x1
    /* a defined SCTLR_EL1 (its reset value is UNKNOWN on silicon): the RES1 bits 29:28, 23:22, 20, 11 + M, C, I */
    ldr     x1, =0x30D00800 | (1 << 0) | (1 << 2) | (1 << 12)
    msr     sctlr_el1, x1
    isb
    /* P64-1 LED: cyan = MMU on, still at the low (identity) address */
    ldr     x1, =0x01C2087C
    ldr     w2, [x1]
    bic     w2, w2, #(7 << 18)
    ldr     w3, =(1 << 18) | (1 << 20)
    orr     w2, w2, w3
    str     w2, [x1]
    /* P64-1 breadcrumb (PhoneLab peek 0x9FFFF000 after the reset): 'P64S', stage 3 */
    ldr     x1, =0x9FFFF000
    ldr     w2, =0x53343650
    str     w2, [x1]
    mov     w2, #3
    str     w2, [x1, #4]
    mrs     x2, CurrentEL
    str     w2, [x1, #8]
    dsb     sy
    /* now jump high: absolute addresses from the literal pool are high-linked */
    ldr     x1, =stack_top
    mov     sp, x1
    mov     x0, x19
    mov     x1, x20
    ldr     x2, =kmain_high
    br      x2

    .section .bss.pt, "aw", %nobits
    .balign 4096
    .global pt_l1_ttbr0, pt_l1_ttbr1    /* L4: the APs load the same tables (nkern/board/smp_entry.S) */
pt_l1_ttbr0: .space 4096
pt_l1_ttbr1: .space 4096
    .balign 16
    .space 16384
stack_top:
