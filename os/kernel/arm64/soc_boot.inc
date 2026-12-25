// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

/* soc_boot.inc -- the A64's hooks into the generic arm64 bootstrap (adaptation-arm64 bootstrap/boot_hooks.inc), for
 * the boot CPU (entered from the loader in EL2) and the secondaries (PSCI CPU_ON):
 *   EL2_SETUP        U-Boot / TF-A leave these EL2 registers UNKNOWN on the A64. As adaptation-a64 a53shim/shim.S
 *                    (the shim that boots the 32-bit kernel here), with HCR_EL2.RW = 1 (EL1 is AArch64) and a defined
 *                    SCTLR_EL1. Clobbers x1, x2.
 *   BOOT_EXTRA_MAPS  PA 2-3 GB as normal memory (L1 entry 2): the A64 decodes DRAM from PA 1 GB to 4 GB, and the
 *                    generic tables cover only 1-2 GB -- the board's crumb page lies above. Clobbers x5.
 * Provenance: basis: a53shim/shim.S (Phorepoc); Arm ARM D13; Cortex-A53 TRM (CPUECTLR_EL1.SMPEN). */
#define HAVE_EL2_SETUP 1
    .macro  EL2_SETUP
    mov     x1, #(1 << 31)              /* HCR_EL2.RW: EL1 is AArch64; no stage 2, no traps */
    msr     hcr_el2, x1
    msr     vttbr_el2, xzr              /* VMID 0 on every CPU: TLB entries carry the VMID without stage 2, too, and a
                                         * broadcast invalidation only reaches entries with the sender's VMID */
    mov     x1, #3                      /* CNTHCTL_EL2: EL1 owns the physical timer + counter */
    msr     cnthctl_el2, x1
    msr     cntvoff_el2, xzr
    mov     x1, #0x33ff                 /* CPTR_EL2: no FP/SIMD traps */
    msr     cptr_el2, x1
    msr     hstr_el2, xzr
    mrs     x1, midr_el1
    msr     vpidr_el2, x1
    mrs     x1, mpidr_el1
    msr     vmpidr_el2, x1
    mrs     x1, pmcr_el0                /* MDCR_EL2: HPMN = all counters, no PMU traps */
    ubfx    x1, x1, #11, #5
    msr     mdcr_el2, x1
    mrs     x1, actlr_el2
    mov     x2, #0x32
    orr     x1, x1, x2
    msr     actlr_el2, x1
    mrs     x1, s3_1_c15_c2_1           /* CPUECTLR_EL1.SMPEN before caches + MMU (A53 TRM) */
    tbnz    x1, #6, 6f
    orr     x1, x1, #(1 << 6)
    msr     s3_1_c15_c2_1, x1
    isb
6:
    ldr     x1, =0x30D00800             /* SCTLR_EL1: MMU + caches OFF, the RES1 bits */
    msr     sctlr_el1, x1
    .endm

#define HAVE_BOOT_EXTRA_MAPS 1
    .macro  BOOT_EXTRA_MAPS
    ldr     x5, =0x0000000080000000 | 0x401 | (3 << 8) | (1 << 2)   /* PA 2-3 GB: AF, ISH, normal */
    str     x5, [x1, #16]
    .endm
