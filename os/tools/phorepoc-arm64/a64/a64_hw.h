/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* a64_hw.h -- the Allwinner A64 board services shared by the P64 ekern board (ekern/board/aboot.cpp under
 * PHE_A64): UART0 (16550) + a RAM log, the RAM breadcrumb, and the slot B SD log (SMHC0 PIO), as smp/board_smp_a64.cpp
 * (P64-2). The includer defines PA2VA, u32/u64, memclr and A64_CRUMB_VA (where PA 0x9FFFF000 is mapped).
 * Provenance: our own (after adaptation-a64 a64_glue.cpp); A64 user manual (SMHC, UART). */
/* ---- console: UART0 (16550) + a RAM log for the SD card ---- */
static volatile u32* const uart = (volatile u32*)PA2VA(0x01C28000UL);
static char gLog[128 * 1024];	/* = golden A's replay bound (a64_glue.cpp KSdLogMax 0x20000); 257 sectors from 4609, below the control sector 6144 */
static volatile u32 gLogLen;
static volatile u32 gUartDead;	/* (P64-14) UART0 stopped answering: the RAM log keeps every character */
static void kputc(char c)
	{
	/* LSR.THRE, bounded in TIME (~0.5 ms at the 24 MHz counter): the old 100000-read bound cost several ms a
	   character once UART0's clock/reset went off (every read 0) -- a debug line then held the print locks with
	   interrupts masked for seconds, the tick starved and the trial watchdog reset the board (the Control Panel
	   boots' "26 s stop", boot 3214's tick ring: CPU 0 spinning in A::DebugPrint). A UART that misses it is
	   left alone from then on. */
	if (!gUartDead)
		{
		u64 t0; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(t0));
		for (;;)
			{
			if (uart[0x14/4] & (1<<5)) { uart[0] = (u32)c; break; }
			u64 t; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(t));
			if (t - t0 > 12000) { gUartDead = 1; break; }
			}
		}
	if (gLogLen >= sizeof(gLog))
		{	/* full: drop the oldest half, keep the newest (P64-13: a full log silently stopped, read as a hang) */
		const u32 h = sizeof(gLog) / 2;
		for (u32 i = 0; i < h; i++) gLog[i] = gLog[i + h];
		gLogLen = h;
		}
	gLog[gLogLen++] = c;
	}
static void a64_kputs(const char* s) { for (; *s; s++) { if (*s == '\n') kputc('\r'); kputc(*s); } }

/* RAM breadcrumb (survives the watchdog reset; PhoneLab peek 0x9FFFF000): 'P64S', stage, a value; cleaned to DRAM */
static void a64_crumb(u32 n, u32 v)
	{
	volatile u32* c = (volatile u32*)(A64_CRUMB_VA);
	c[0] = 0x53343650; c[1] = n; c[2] = v;
	__asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(c) : "memory");
	}

/* ---- the slot B SD log (sector 4608 = the 'PHORELOG' header, the text from 4609), SMHC0 PIO as a64_glue.cpp ---- */
static volatile u32* const smhc = (volatile u32*)PA2VA(0x01C0F000UL);
#define SD(o) smhc[(o) / 4]
static u64 counter() { u64 v; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(v)); return v; }
static u64 cntfrq() { u64 v; __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(v)); return v; }
static int sd_wait_clear(u32 off, u32 mask)
	{
	const u64 end = counter() + cntfrq() * 2;					/* 2 s, as KSdWaitMs */
	while (counter() < end) if (!(SD(off) & mask)) return 1;
	return 0;
	}
static int sd_write(u32 sector, const u32* data)
	{
	const u32 RINT_ERRORS = 0xBBC2u | (1u << 10), DONE = (1u << 2) | (1u << 3);
	if (!sd_wait_clear(0x3C, 1u << 9)) return 0;				/* STATUS: card busy */
	SD(0x38) = 0xFFFFFFFFu;										/* RINT */
	SD(0x00) |= 1u << 31;										/* GCTL: FIFO through the CPU (AHB) */
	SD(0x08) = (0x800000u << 8) | 0x40u;						/* TMOUT */
	SD(0x10) = 512; SD(0x14) = 512; SD(0x1C) = sector;
	/* START | WAIT_PRE_OVER | WRITE | DATA_EXPIRE | CHECK_RESPONSE_CRC | RESP_EXPIRE | CMD24 */
	SD(0x18) = (1u << 31) | (1u << 13) | (1u << 10) | (1u << 9) | (1u << 8) | (1u << 6) | 24;
	for (u32 w = 0; w < 128; w++)
		{
		const u64 end = counter() + cntfrq() * 2;
		while ((SD(0x3C) & (1u << 3)) && !(SD(0x38) & RINT_ERRORS) && counter() < end) {}
		if (SD(0x3C) & (1u << 3)) return 0;
		SD(0x200) = data[w];
		}
	const u64 end = counter() + cntfrq() * 2;
	u32 r = 0;
	while (counter() < end) { r = SD(0x38); if ((r & RINT_ERRORS) || (r & DONE) == DONE) break; }
	SD(0x38) = 0xFFFFFFFFu;
	if ((r & RINT_ERRORS) || !(r & (1u << 3))) return 0;
	return sd_wait_clear(0x3C, 1u << 9);
	}
static void hexto(char* p, u32 v) { for (int i = 0; i < 8; i++) p[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; }
static int sd_log_flush()
	{
	static u32 sec[128];
	char* h = (char*)sec;
	SD(0x00) = (SD(0x00) & ~(1u << 5)) | (1u << 1) | (1u << 2);	/* DMA off; FIFO + DMA reset (as SdRecover) */
	sd_wait_clear(0x00, (1u << 1) | (1u << 2));
	memclr(sec, sizeof(sec));
	const char* t = "PHORELOG tot=xxxxxxxx stage=xxxxxxxx flush=xxxxxxxx ring\n";
	for (u32 i = 0; i < 57; i++) h[i] = t[i];
	const u32 n = gLogLen;
	hexto(h + 13, n); hexto(h + 28, 9); hexto(h + 43, 1);		/* stage 9: golden A replays it */
	if (!sd_write(4608, sec)) return 0;
	for (u32 p = 0; p < n; p += 512)
		{
		memclr(sec, sizeof(sec));
		for (u32 i = p; i < n && i < p + 512; i++) h[i - p] = gLog[i];
		if (!sd_write(4609 + p / 512, sec)) return 0;
		}
	return 1;
	}

