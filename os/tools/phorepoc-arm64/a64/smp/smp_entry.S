/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* a64/smp/smp_entry.S -- P64-2 (A64): the L4 smp_entry.S with the shared EL2 setup (a64/el2_setup.inc). Was, rung L4: where PSCI CPU_ON starts an application processor (MMU off, at the
 * physical address, at EL2 or EL1, x0 = the context id = our CPU index). Drops EL2 -> EL1 like the bootstrap,
 * loads the SAME translation tables (pt_l1_ttbr0/1 from bootstrap/boot.S) and MAIR/TCR values, turns the MMU on,
 * jumps high onto its own stack and calls ap_main(cpu). Also the SMP park/resume halves of the context switch.
 * Provenance: basis: Arm ARM (EL2->EL1, MAIR/TCR/SCTLR); PSCI spec DEN0022 (CPU_ON entry state); our
 *   bootstrap/boot.S and tools/phorepoc-x86/port/x64_ctxsw.S (__phore_resched_park / __phore_resume).
 *   derived: new code (our own). not-read: Linux head.S / TF-A (GPL / not consulted). */
#include "../el2_setup.inc"
    .text
    .global secondary_entry
secondary_entry:
    mov     x19, x0                     /* cpu index */
    mrs     x1, CurrentEL
    lsr     x1, x1, #2
    cmp     x1, #2
    b.ne    1f
    EL2_SETUP
    mov     x1, #0x3c5
    msr     spsr_el2, x1
    adr     x1, 1f
    msr     elr_el2, x1
    eret
1:  ldr     x1, =0x000000000000FF00
    msr     mair_el1, x1
    ldr     x1, =(25) | (1 << 8) | (1 << 10) | (3 << 12) | (25 << 16) | (1 << 24) | (1 << 26) | (3 << 28) | (2 << 30) | (2 << 32)
    msr     tcr_el1, x1
    adrp    x1, pt_l1_ttbr0             /* PC-relative: the PHYSICAL address, we run at PA */
    add     x1, x1, :lo12:pt_l1_ttbr0
    msr     ttbr0_el1, x1
    adrp    x1, pt_l1_ttbr1
    add     x1, x1, :lo12:pt_l1_ttbr1
    msr     ttbr1_el1, x1
    isb
    tlbi    vmalle1
    dsb     nsh
    mov     x1, #(3 << 20)
    msr     cpacr_el1, x1
    ldr     x1, =0x30D00800 | (1 << 0) | (1 << 2) | (1 << 12)   /* a defined SCTLR_EL1 + M, C, I */
    msr     sctlr_el1, x1
    isb
    ldr     x1, =ap_stacks              /* high VA from here on */
    add     x2, x19, #1
    lsl     x2, x2, #14                 /* 16 KB per AP */
    add     sp, x1, x2
    mov     x0, x19
    ldr     x2, =ap_main
    br      x2

    .global __phore_switch            /* void __phore_switch(void** aOldSPSlot, void* aNewSP) */
__phore_switch:
    sub     sp, sp, #96
    stp     x19, x20, [sp, #0]
    stp     x21, x22, [sp, #16]
    stp     x23, x24, [sp, #32]
    stp     x25, x26, [sp, #48]
    stp     x27, x28, [sp, #64]
    stp     x29, x30, [sp, #80]
    mov     x2, sp
    str     x2, [x0]
    mov     x0, x1
    b       __phore_resume

    /* void __phore_resched_park(void** aOldSPSlot, void* const* aTempSPSlot, void (*aFn)(void*), void* aArg):
       park this context like __phore_switch, THEN read the temporary stack (for a CPU's initial thread the two
       slots are the same), move to it and call aFn(aArg), which never returns (it ends in __phore_resume). */
    .global __phore_resched_park
__phore_resched_park:
    sub     sp, sp, #96
    stp     x19, x20, [sp, #0]
    stp     x21, x22, [sp, #16]
    stp     x23, x24, [sp, #32]
    stp     x25, x26, [sp, #48]
    stp     x27, x28, [sp, #64]
    stp     x29, x30, [sp, #80]
    mov     x4, sp
    str     x4, [x0]
    ldr     x1, [x1]
    sub     x1, x1, #512                /* below the parked frame of the initial thread */
    and     x1, x1, #~15
    mov     sp, x1
    mov     x0, x3
    blr     x2
    brk     #0x3fe

    .global __phore_resume            /* void __phore_resume(void* aNewSP) */
__phore_resume:
    mov     sp, x0
    ldp     x19, x20, [sp, #0]
    ldp     x21, x22, [sp, #16]
    ldp     x23, x24, [sp, #32]
    ldp     x25, x26, [sp, #48]
    ldp     x27, x28, [sp, #64]
    ldp     x29, x30, [sp, #80]
    add     sp, sp, #96
    ret

    /* First run of a board-primed thread: x19 = entry, x20 = arg. */
    .global __phore_board_trampoline
__phore_board_trampoline:
    bl      __phore_thread_unlock
    msr     daifclr, #2
    mov     x0, x20
    blr     x19
2:  wfe
    b       2b

    .bss
    .balign 16
    .global ap_stacks
ap_stacks:
    .space  16384 * 8
