/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* a64_hw.h -- the Allwinner A64 services of the arm64 board core (aboot.cpp, through a64_aboot.h): UART0 (16550) + a
 * RAM log, the RAM breadcrumb, and the SD log (SMHC0 PIO: the RAM log written to the card for the next boot to read).
 * The includer defines PA2VA, u32/u64, memclr, A64_CRUMB_VA (where the board's crumb page is mapped) and
 * A64_SDLOG_SECTOR (the board's log area on the card: a header sector, then the text).
 * Provenance: basis: adaptation-a64 a64_glue.cpp (the 32-bit A64 console + SD log); the A64 user manual (SMHC, UART).
 *   derived: adapted (Phorepoc). */
/* ---- console: UART0 (16550) + a RAM log for the SD card ---- */
static volatile u32* const uart = (volatile u32*)PA2VA(0x01C28000UL);
static char gLog[128 * 1024];	/* 256 sectors: the log area of the card, as the 32-bit a64_glue.cpp's KSdLogMax */
static volatile u32 gLogLen;
static volatile u32 gUartDead;
extern "C" { volatile u32 gA64UartDrop; }	/* set when the debug link starts (a64_phlinkglue.cpp) */
/* the debug link's copy (phlink streams it): a 256 KB ring and its running length, as the 32-bit LogBuf / LogLen */
static char gLinkRing[0x40000];
static volatile u32 gLinkLen;	/* UART0 stopped answering: the RAM log keeps every character */
static void kputc(char c)
	{
	/* LSR.THRE, bounded in TIME (~0.5 ms at the 24 MHz counter): once UART0's clock or reset is off every read is 0,
	   and a read-count bound then cost several ms a character -- a debug line held the print locks with interrupts
	   masked for seconds, the tick starved and the trial watchdog reset the board. A UART that misses the bound is
	   left alone from then on. */
	/* 2026-12-02: once the debug link runs (gA64UartDrop, a64_phlinkglue.cpp), never WAIT for the UART -- a character
	   that finds the FIFO full is dropped there (the RAM rings below keep it), as the 32-bit Syborg::DebugOutput. A
	   waiting UART (~87 us a character at 115200) held DbgSpinLock with interrupts masked ~13 ms per WSERV trace line:
	   all four cores busy through the arm64 boot, the reschedule and spin-lock samples of the hotspots. */
	if (!gUartDead && gA64UartDrop)
		{
		if (uart[0x14/4] & (1<<5)) uart[0] = (u32)c;
		}
	else if (!gUartDead)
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
		{	/* full: drop the oldest half, keep the newest (a full log that silently stopped read as a hang) */
		const u32 h = sizeof(gLog) / 2;
		for (u32 i = 0; i < h; i++) gLog[i] = gLog[i + h];
		gLogLen = h;
		}
	gLog[gLogLen++] = c;
	gLinkRing[gLinkLen++ & (sizeof(gLinkRing) - 1)] = c;
	}
static void a64_kputs(const char* s) { for (; *s; s++) { if (*s == '\n') kputc('\r'); kputc(*s); } }

/* RAM breadcrumb (survives the watchdog reset; a debugger reads the crumb page): 'P64S', stage, a value; cleaned to
   DRAM */
static void a64_crumb(u32 n, u32 v)
	{
	volatile u32* c = (volatile u32*)(A64_CRUMB_VA);
	c[0] = 0x53343650; c[1] = n; c[2] = v;
	__asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(c) : "memory");
	}

/* ---- the SD log (A64_SDLOG_SECTOR = the 'PHORELOG' header, the text after it), SMHC0 PIO as a64_glue.cpp ---- */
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
/* the reset's last resort, when a block-driver transfer is frozen open (its CPU stopped mid CMD25/CMD18: no auto
   CMD12 will come): end it as Linux sunxi-mmc's sunxi_mmc_send_manual_stop does -- FIFO + DMA reset, then CMD12
   (START | RESP_EXPIRE | STOP_ABORT_CMD | CHECK_RESPONSE_CRC, arg 0, no WAIT_PRE_OVER) and its command-done; the
   caller then waits for the card to leave busy (R1b) */
static void sd_stop_open_transfer()
	{
	SD(0x00) |= (1u << 1) | (1u << 2);							/* GCTL: FIFO + DMA reset */
	sd_wait_clear(0x00, (1u << 1) | (1u << 2));
	SD(0x38) = 0xFFFFFFFFu;										/* RINT */
	SD(0x1C) = 0;
	SD(0x18) = (1u << 31) | (1u << 14) | (1u << 8) | (1u << 6) | 12;
	const u64 end = counter() + cntfrq() * 2;
	while (counter() < end && !(SD(0x38) & ((1u << 2) | 0xBBC2u))) {}	/* command done, or an error */
	SD(0x38) = 0xFFFFFFFFu;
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
/* the log's header alone, length 0 and stage 1 ("started, nothing flushed yet"), written as the kernel starts: a slot B
   boot that dies before its first flush then leaves THIS on the card, never the previous boot's complete (stage 9) log
   -- golden A replays whatever is there, and on 2026-12-01 four stale replays of one older log were read as fresh */
static int sd_log_mark_started()
	{
	static u32 sec[128];
	char* h = (char*)sec;
	SD(0x00) = (SD(0x00) & ~(1u << 5)) | (1u << 1) | (1u << 2);	/* DMA off; FIFO + DMA reset (as SdRecover) */
	sd_wait_clear(0x00, (1u << 1) | (1u << 2));
	memclr(sec, sizeof(sec));
	const char* t = "PHORELOG tot=xxxxxxxx stage=xxxxxxxx flush=xxxxxxxx ring\n";
	for (u32 i = 0; i < 57; i++) h[i] = t[i];
	hexto(h + 13, 0); hexto(h + 28, 1); hexto(h + 43, 0);
	return sd_write(A64_SDLOG_SECTOR, sec);
	}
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
	hexto(h + 13, n); hexto(h + 28, 9); hexto(h + 43, 1);		/* stage 9: a complete log */
	/* no reset may cut a write: the watchdog is fed before every sector (A64_SDLOG_FEED, the includer's), and the whole
	   flush stops at 4 s -- far inside the watchdog's 16 s */
	const u64 deadline = counter() + cntfrq() * 4;
	A64_SDLOG_FEED();
	if (!sd_write(A64_SDLOG_SECTOR, sec)) return 0;
	for (u32 p = 0; p < n; p += 512)
		{
		if (counter() >= deadline) return 0;
		A64_SDLOG_FEED();
		memclr(sec, sizeof(sec));
		for (u32 i = p; i < n && i < p + 512; i++) h[i - p] = gLog[i];
		if (!sd_write(A64_SDLOG_SECTOR + 1 + p / 512, sec)) return 0;
		}
	return 1;
	}
