/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* P64-2 image: the A64 bootstrap + nkernsmp + the A64 board, linked high (TTBR1); U-Boot loads slot B at PA 0x40200000.
 * __bss_zero_start..__bss_zero_end = the .bss the board zeroes itself (a raw image carries no .bss; the phone's RAM is
 * not zero like QEMU's), after .bss.pt (the live page tables + the boot stack). Provenance: our own. */
ENTRY(_start)
SECTIONS {
    . = 0xFFFFFF8040200000;
    .head : { *(.head) }
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .init_array : { __init_array_start = .; KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array)) __init_array_end = .; }
    .data : { *(.data*) }
    . = ALIGN(4096);
    .bss (NOLOAD) : { *(.bss.pt) . = ALIGN(16); __bss_zero_start = .; *(.bss*) *(COMMON) . = ALIGN(16); __bss_zero_end = .; }
    _end = .;
    _image_size = _end - 0xFFFFFF8040200000;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.fini_array*) }
}
