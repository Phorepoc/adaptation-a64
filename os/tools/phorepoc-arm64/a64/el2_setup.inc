// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

/* el2_setup.inc -- the EL2 state an AArch64 EL1 kernel needs on the A64, for every CPU (the boot CPU from U-Boot's
 * `go`, the secondaries from PSCI CPU_ON): U-Boot / TF-A leave these registers UNKNOWN. As adaptation-a64
 * a53shim/shim.S (the shim that boots the 32-bit kernel here), with HCR_EL2.RW = 1 (EL1 is AArch64) and an AArch64
 * SCTLR_EL1. Clobbers x1, x2. Provenance: our shim.S; Arm ARM D13; Cortex-A53 TRM (CPUECTLR_EL1.SMPEN). */
    .macro  EL2_SETUP
    mov     x1, #(1 << 31)              /* HCR_EL2.RW: EL1 is AArch64; no stage 2, no traps */
    msr     hcr_el2, x1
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
