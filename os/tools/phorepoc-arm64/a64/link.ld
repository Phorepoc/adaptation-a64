/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* Rung P64-1: the L2 bootstrap linked high (TTBR1) for an A64 board: boot.cmd loads slot B at PA 0x40200000 and
 * `go`es there in AArch64 EL2. Provenance: our own. */
ENTRY(_start)
SECTIONS {
    . = 0xFFFFFF8040200000;
    .head : { *(.head) }
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    . = ALIGN(4096);
    .bss (NOLOAD) : { *(.bss.pt) *(.bss*) *(COMMON) }
    _end = .;
    _image_size = _end - 0xFFFFFF8040200000;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
