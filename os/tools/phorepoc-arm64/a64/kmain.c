/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* Rung P64-1 (first light on the A64): the L2 bootstrap's C entry, running high (TTBR1) at EL1 with the MMU on.
 * There is no console on the phone, so the boot reports through the slot B SD log: a "PHORELOG" header with stage 9
 * (= a fault, so golden slot A replays it into PhoneLab after the watchdog reset) and the text in the sectors after it.
 * The text also goes to UART0 (16550) for a serial adapter, if one is fitted.
 * Provenance: basis: the SD log format and the SMHC0 PIO sequence of adaptation-a64 a64_glue.cpp (ours);
 *   spec: Allwinner A64 user manual (UART 16550 THR/LSR at 0x01C28000; SMHC0 at 0x01C0F000).
 *   derived: new code (our own). */
typedef unsigned long u64; typedef unsigned int u32;
#define KVA_OFF 0xFFFFFF8000000000UL
#define REG(pa) ((volatile u32 *)(KVA_OFF + (pa)))

/* the log: kept in RAM, written to the SD card at the end */
static char logbuf[4096];
static u32 loglen;

static volatile u32 *const uart = REG(0x01C28000UL);
static void putc_(char c) {
    for (u32 i = 0; i < 100000 && !(uart[0x14 / 4] & (1 << 5)); i++) {}   /* LSR.THRE, bounded: no adapter = no wait */
    uart[0] = (u32)c;
    if (loglen < sizeof(logbuf)) logbuf[loglen++] = c;
}
static void puts_(const char *s) { for (; *s; s++) { if (*s == '\n') putc_('\r'); putc_(*s); } }
static void hex(u64 v) { puts_("0x"); for (int i = 60; i >= 0; i -= 4) putc_("0123456789ABCDEF"[(v >> i) & 15]); }
static u64 sysreg_sctlr(void) { u64 v; __asm__ volatile("mrs %0, sctlr_el1" : "=r"(v)); return v; }
static u64 sysreg_el(void) { u64 v; __asm__ volatile("mrs %0, CurrentEL" : "=r"(v)); return v >> 2; }
static u64 sysreg_midr(void) { u64 v; __asm__ volatile("mrs %0, midr_el1" : "=r"(v)); return v; }
static u64 counter(void) { u64 v; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v)); return v; }
static u64 cntfrq(void) { u64 v; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v)); return v; }

/* SMHC0, polled, as a64_glue.cpp SdWriteSector: U-Boot left the controller and the card initialised */
static volatile u32 *const smhc = REG(0x01C0F000UL);
enum { GCTL = 0x00, TMOUT = 0x08, BLKSZ = 0x10, BYTCNT = 0x14, CMD = 0x18, ARG = 0x1C, RINT = 0x38, STATUS = 0x3C,
       FIFO = 0x200 };
#define SD(o) smhc[(o) / 4]
static const u32 RINT_CMDDONE = 1u << 2, RINT_DATAOVER = 1u << 3, RINT_ERRORS = 0xBBC2u | (1u << 10);
static const u32 ST_FIFOFULL = 1u << 3, ST_BUSY = 1u << 9;

static int wait_clear(u32 off, u32 mask) {
    const u64 end = counter() + cntfrq() * 2;                              /* 2 s, as KSdWaitMs */
    while (counter() < end) if (!(SD(off) & mask)) return 1;
    return 0;
}
static int sd_write(u32 sector, const u32 *data) {
    if (!wait_clear(STATUS, ST_BUSY)) return 0;
    SD(RINT) = 0xFFFFFFFFu;
    SD(GCTL) |= 1u << 31;                                                   /* FIFO through the CPU (AHB) */
    SD(TMOUT) = (0x800000u << 8) | 0x40u;
    SD(BLKSZ) = 512;
    SD(BYTCNT) = 512;
    SD(ARG) = sector;
    /* START | WAIT_PRE_OVER | WRITE | DATA_EXPIRE | CHECK_RESPONSE_CRC | RESP_EXPIRE | CMD24 */
    SD(CMD) = (1u << 31) | (1u << 13) | (1u << 10) | (1u << 9) | (1u << 8) | (1u << 6) | 24;
    for (u32 w = 0; w < 128; w++) {
        const u64 end = counter() + cntfrq() * 2;
        while ((SD(STATUS) & ST_FIFOFULL) && !(SD(RINT) & RINT_ERRORS) && counter() < end) {}
        if (SD(STATUS) & ST_FIFOFULL) return 0;
        SD(FIFO) = data[w];
    }
    const u64 end = counter() + cntfrq() * 2;
    u32 r = 0;
    while (counter() < end) {
        r = SD(RINT);
        if ((r & RINT_ERRORS) || (r & (RINT_CMDDONE | RINT_DATAOVER)) == (RINT_CMDDONE | RINT_DATAOVER)) break;
    }
    SD(RINT) = 0xFFFFFFFFu;
    if ((r & RINT_ERRORS) || !(r & RINT_DATAOVER)) return 0;
    return wait_clear(STATUS, ST_BUSY);
}

static void led(u32 rgb) {                  /* bit 0 red (PD19), 1 green (PD18), 2 blue (PD20) */
    volatile u32 *dat = REG(0x01C2087CUL);
    u32 v = *dat & ~(7u << 18);
    if (rgb & 1) v |= 1u << 19;
    if (rgb & 2) v |= 1u << 18;
    if (rgb & 4) v |= 1u << 20;
    *dat = v;
}

static void hexto(char *p, u32 v) { for (int i = 0; i < 8; i++) p[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; }

/* slot B's log = sector 4608 (a64_glue.cpp KSdLogSectorB): header, then the text from 4609 */
static int sd_log_flush(void) {
    SD(GCTL) = (SD(GCTL) & ~(1u << 5)) | (1u << 1) | (1u << 2);            /* DMA off; FIFO + DMA reset (SdRecover) */
    wait_clear(GCTL, (1u << 1) | (1u << 2));
    static u32 sector[128];
    char *h = (char *)sector;
    for (u32 i = 0; i < 128; i++) sector[i] = 0;
    const char *t = "PHORELOG tot=xxxxxxxx stage=xxxxxxxx flush=xxxxxxxx ring\n";
    for (u32 i = 0; i < 57; i++) h[i] = t[i];
    hexto(h + 13, loglen);
    hexto(h + 28, 9);                                                       /* stage 9: golden A replays it */
    hexto(h + 43, 1);
    if (!sd_write(4608, sector)) return 0;
    for (u32 p = 0; p < loglen; p += 512) {
        for (u32 i = 0; i < 128; i++) sector[i] = 0;
        for (u32 i = p; i < loglen && i < p + 512; i++) h[i - p] = logbuf[i];
        if (!sd_write(4609 + p / 512, sector)) return 0;
    }
    return 1;
}

static void crumb(u32 n) { volatile u32 *c = REG(0x9FFFF000UL); c[0] = 0x53343650; c[1] = n; __asm__ volatile("dsb sy"); }

void kmain_high(u64 x0, u64 entry_el) {
    loglen = 0;                                                             /* .bss is not in the raw image: no zeroing */
    led(3);                                                                 /* yellow: C, MMU on */
    crumb(4);
    puts_("\n[P64] PHOREPOC LP64 FIRST LIGHT (AArch64, A64 slot B)\n");
    puts_("[P64] entered at EL"); putc_('0' + (char)entry_el); puts_(", now EL"); putc_('0' + (char)sysreg_el());
    puts_(", SCTLR_EL1 "); hex(sysreg_sctlr());
    puts_("\n[P64] MIDR_EL1 "); hex(sysreg_midr()); puts_(" (A53 = 0x410FD034)");
    puts_("\n[P64] kmain_high at "); hex((u64)&kmain_high); puts_(" (TTBR1, 64-bit VA), sizeof(void*) = ");
    putc_('0' + (char)sizeof(void *));
    puts_("\n[P64] CNTFRQ "); hex(cntfrq()); puts_(", x0 from U-Boot "); hex(x0);
    puts_("\n[P64] FIRST LIGHT PASS -- waiting for the slot B watchdog (16 s) to return to golden A\n");
    { const int ok = sd_log_flush(); led(ok ? 2 : 5); crumb(ok ? 5 : 6); }  /* green: SD log written; magenta: failed */
    for (;;) __asm__ volatile("wfe");
}
