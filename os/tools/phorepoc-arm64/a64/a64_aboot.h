/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

// a64_aboot.h -- the Allwinner A64 board of the arm64 ekern board core (aboot.cpp, -DPHE_ABOOT_BOARD=a64_aboot.h with
// -I this folder; with -DPHE_GICV2): UART0 + the RAM log the slot B SD log replays (a64_hw.h), the crumb page, the
// GIC-400 at the fixed A64 addresses, the slot B trial watchdog (WDOG0), the stall-watchdog CPU (A64_WDOG_CPU).
// Provenance: cut out of aboot.cpp unchanged (our own; the A64 addresses from the A64 user manual).

static u64 gCrumbVa = PA2VA(0x9FFFF000UL);	// the bootstrap's map; the EKA2 tables map it in the primary I/O region
#define A64_CRUMB_VA gCrumbVa
#include "a64_hw.h"

// (P64-14) the print lock's owner at phys 0x9FFFF0F0 ('PLCK', cpu, caller lo, the text's first 4 bytes): a stopped
// system's last print, whoever held it
static inline void BoardPrintEnter(const char* s, u64 aCaller)
	{
	u64 cpu; __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(cpu));
	volatile u32* o = (volatile u32*)(gCrumbVa + 0xF0);
	o[0] = 0x4B434C50; o[1] = (u32)(cpu & 0xFF); o[2] = (u32)aCaller;
	o[3] = (u32)(u8)s[0] | (u32)(u8)(s[0] ? s[1] : 0) << 8 | (u32)(u8)(s[0] && s[1] ? s[2] : 0) << 16;
	__asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(o) : "memory");
	}

static inline void BoardPrintLeave()
	{
	{ volatile u32* o = (volatile u32*)(gCrumbVa + 0xF0); o[1] |= 0x100;	// (released)
	  __asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(o) : "memory"); }
	}

// the SD controller is shared with the block driver (am_sdblk.cpp, thread context, any core): it holds this around each
// transfer, a flush (the tick ISR) only try-takes it and skips that flush when the driver is mid-transfer (2026-11-25:
// without it a flush could cut into an E: transfer -- the log stopped at 7 s, and a card left busy sends the boot ROM
// to the eMMC)
extern "C" { volatile TUint64 gA64SdOwner; }
// (P64-14) the block driver's traffic, kept where the crumb is (survives the reset; peek 0x9FFFF100): 'SDTR', reads,
// writes, the last transfer's direction / sector / count, the tick it started at, the tick it ended at
extern "C" void A64SdTraffic(TUint aWrite, TUint aSector, TUint aCount, TUint aDone)
	{
	volatile u32* c = (volatile u32*)(gCrumbVa + 0x100);
	static TBool fresh;		// (this boot's counts: the area keeps the previous boot's)
	if (!fresh) { fresh = TRUE; c[0] = 0x52544453; c[1] = c[2] = c[7] = 0; }
	if (!aDone) { ++c[1 + (aWrite ? 1 : 0)]; c[3] = aWrite; c[4] = aSector; c[5] = aCount; c[6] = (u32)gTicks; }
	else c[7] = (u32)gTicks;
	__asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(c) : "memory");
	}
static void Flush()
	{
	static TInt skipped;
	if (__atomic_exchange_n(&gA64SdOwner, 1, __ATOMIC_ACQUIRE))
		{
		// (P64-14) a driver transfer holds the controller; 5 skipped flushes in a row (5 s, the tick flushes every 1 s)
		// = it never gave it back (boots 3182-3188: the log ended at 26 s, ticks still running) -> take it over, say so
		if (++skipped < 5)
			return;
		kputs("[sdlog] SD controller held for 5 flushes: taken over\n");
		}
	skipped = 0;
	a64_crumb(0x30, gLogLen); a64_crumb(sd_log_flush() ? 0x31 : 0x3F, gLogLen);
	__atomic_store_n(&gA64SdOwner, 0, __ATOMIC_RELEASE);
	}	// golden A replays it

#ifdef A64_EARLY_FLUSH
// A64_EARLY_FLUSH (debug): until the first tick, every log line goes to the SD log at once -- a hang inside
// KernelMain (before the tick's flushes) otherwise leaves nothing to replay (P64-7, crumb 0x42 and no log)
static volatile TBool gTickRunning;
static void EarlyFlush() { if (!gTickRunning) Flush(); }
#else
static void EarlyFlush() {}
#endif

#ifdef A64_WDOG_CPU
extern "C" char secondary_entry[];	// a64/smp/smp_entry.S: an AP's entry at its PA (MMU off)
#endif
static inline void BoardStartTick()
	{
#ifdef A64_WDOG_CPU
	{	// (P64-13) CPU 1 as the stall watchdog (ap_main): PSCI CPU_ON through TF-A, as the L4 board started its APs
	register u64 x0 __asm__("x0") = 0xC4000003UL; register u64 x1 __asm__("x1") = 1;
	register u64 x2 __asm__("x2") = (u64)secondary_entry - KVA_OFF; register u64 x3 __asm__("x3") = 1;
	__asm__ __volatile__("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
	kputs("[aboot] watchdog CPU 1: PSCI CPU_ON -> "); kputhex(x0); kputs("\n");
	}
#endif
	}

#ifdef A64_WDOG_CPU
#define BOARD_HAS_AP_MAIN 1
// (P64-13) the stall watchdog: CPU 1, started by PSCI CPU_ON (Arm64_StartTick), runs OUTSIDE the kernel on the
// bootstrap's tables (TTBR1 = PA + KVA_OFF: the kernel image, the RAM log and the devices), interrupts masked. It
// watches CPU 0's tick count against the free-running counter: no tick for 0.5 s = CPU 0 stuck with interrupts off
// (a launcher tap stopped the tick, boots 3140-3143) -> CPU 0's scheduler state into the RAM log, then a log flush
// from here (CPU 0's tick flushes no more), every 5 s.
static const char NL[] = {10, 0};
static inline u64 now() { u64 c; __asm__ __volatile__("isb; mrs %0, cntvct_el0" : "=r"(c)); return c; }
extern "C" void ap_main(u64 aCpu)
	{
	u64 frq; __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(frq));
	kputs("[wdog] cpu"); kputdec(aCpu); kputs(" up: watching CPU 0's tick\n");
	u64 last = gTicks, t0 = now();
	for (;;)
		{
		for (const u64 e = now() + frq / 20; now() < e;)
			__asm__ __volatile__("yield");
		const u64 t = gTicks, n = now();
		static TBool said;
		if (t >= 20000 && !said && (said = TRUE))	// (late: the boot's first lines leave the 60 KB RAM log)
			{ kputs("[wdog] watching CPU 0, tick "); kputdec(t); kputs("\n"); }
		static u64 beat;
		if (t >= 25000 && n / frq != beat)	// (P64-13) a 1 s heartbeat: does CPU 1 stop with CPU 0?
			{ beat = n / frq; kputs("[wdog] beat, CPU 0 tick "); kputdec(t); kputs(NL); }
		{	// (P64-13) CPU 1's own crumb, word 3 of the crumb page (survives the reset; PhoneLab peek 0x9FFFF00C):
			// 0x77 << 24 | CPU 0's tick (low 24 bits) = CPU 1 still running, whatever the SD log shows
		volatile u32* c = (volatile u32*)gCrumbVa;
		c[3] = (0x77u << 24) | ((u32)t & 0xFFFFFFu) | (n - t0 >= frq / 2 ? 0x800000u : 0);
		__asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(c) : "memory");
		}
		if (t != last)
			{
			last = t; t0 = n;
			continue;
			}
		if (n - t0 < frq / 2)
			continue;
		// CPU 0 is stuck: if it stopped holding the print lock or the SD controller (boot 3151: no report at all),
		// take them over -- nothing else runs any more
		const u32 heldPrint = __atomic_exchange_n(&gPrintLock, 0, __ATOMIC_ACQ_REL);
		const u64 heldSd = __atomic_exchange_n(&gA64SdOwner, 0, __ATOMIC_ACQ_REL);
		TSubScheduler& s0 = TheSubSchedulers[0];
		NThreadBase* cur = s0.iCurrentThread;
		kputs("[wdog] (print lock was "); kputdec(heldPrint); kputs(", SD owner "); kputdec(heldSd); kputs(")\n");
		kputs("[wdog] CPU 0 stalled at tick "); kputdec(t); kputs(" for "); kputdec((n - t0) * 1000 / frq);
		kputs(" ms: current thread "); kputhex((u64)cur); kputs(cur == s0.iInitialThread ? " (null)" : "");
		kputs(", kernel lock "); kputdec((u64)s0.iKernLockCount); kputs(", irq nest "); kputdec((u64)(TInt)s0.iSSX.iIrqNestCount);
		kputs(", irqs "); kputdec(s0.iSSX.iIrqCount); kputs("\n");
		if (cur)
			{	// the thread's DThread name (DThread embeds its NThread: iNThread), read raw -- a bad pointer here only
				// stops this core
			DThread* dt = _LOFF(cur, DThread, iNThread);
			const HBuf* nm = dt->iName;
			if (nm && nm->Length() > 0 && nm->Length() < 64)
				{
				char b[65]; TInt i = 0;
				for (; i < nm->Length(); i++) b[i] = (char)(*nm)[i];
				b[i] = 0;
				kputs("[wdog]   = "); kputs(b); kputs("\n");
				}
			}
		Flush();
#ifdef A64_WDOG_RESET
		{	// (P64-13) reset at once: the time from the push to the golden boot then tells whether CPU 1 outlived CPU 0
		register u64 r0 __asm__("x0") = 0x84000009UL;	// PSCI SYSTEM_RESET
		__asm__ __volatile__("smc #0" : "+r"(r0) : : "memory");
		}
#endif
		t0 = n + frq * 5;	// next report in ~5.5 s
		}
	}
#endif

static inline void BoardTickEarly(TSubScheduler& ss, u64 t, const u64* aFrame)
	{
	{	// (P64-14) where each core was: a ring of its last 16 ticks at phys 0x9FFFF200 + 0x200 x cpu, each entry
		// 16 bytes = tick, ELR (low 32 bits: the kernel is at 0xffffff80........), interrupted x30 (low 32), the
		// current thread (low 32); word 0 of the slot after the ring = the next index. Survives the reset.
	const TInt c = ss.iCpuNum & 3;
	volatile u32* base = (volatile u32*)(gCrumbVa + 0x200 + 0x200 * c);
	const u32 i = base[64] & 15;
	volatile u32* w = base + 4 * i;
	w[0] = (u32)t; w[1] = (u32)aFrame[31]; w[2] = (u32)aFrame[30]; w[3] = (u32)(TUint64)ss.iCurrentThread;
	base[64] = i + 1;
	__asm__ __volatile__("dsb sy; dc civac, %0; dc civac, %1; dsb sy" : : "r"(w), "r"(base + 64) : "memory");
	}
	}

static inline void BoardTickNote()
	{
	if (gUartDead) kputs(" [UART0 stopped answering: RAM log only]");
	}

static inline void BoardTickLate(u64 t)
	{
	// the slot B trial watchdog (WDOG0, CTRL at 0x01C20CB0: 0xA57 << 1 | 1 restarts its ~16 s count, as the 32-bit
	// board's WdogKick): fed every 2 s while the tick runs, up to A64_WDOG_FEED_MS -- a hang still resets at once, and
	// every test image returns to golden A by then (no phlink here to re-arm it). The SD log is flushed every second
	// over the same window (a flush only replays what the RAM log holds; the last one lands before the reset).
#ifndef A64_WDOG_FEED_MS
#define A64_WDOG_FEED_MS 60000
#endif
#ifdef A64_EARLY_FLUSH
	if (t >= 5000) gTickRunning = TRUE;	// (the per-line flush also covers the first 5 s of kernel init)
#endif
	if ((t % 2000) == 0 && t < A64_WDOG_FEED_MS)
		*(volatile u32*)PA2VA(0x01C20CB0UL) = (0xA57u << 1) | 1u;
	// the last flush ends >= 3 s before the earliest reset (last feed at FEED_MS - 2000, + the ~16 s count): a reset in
	// the middle of an SD write left the card busy, the boot ROM then skipped the SD card and booted the eMMC (Mobian)
	// -- twice (2026-11-24, 2026-11-25), each after a slot B run
	if ((t % 1000) == 0 && t <= A64_WDOG_FEED_MS + 10000) Flush();
	}

static void BoardSafeReset()
	{
	sd_wait_clear(0x3C, 1u << 9);		// SMHC STATUS.CARD_DATA_BUSY, bounded (2 s)
	sd_wait_clear(0x3C, 1u << 9);
	{ register u64 r0 __asm__("x0") = 0x84000009UL; __asm__ __volatile__("smc #0" : "+r"(r0) : : "memory"); }
	}

#define BOARD_ROM_LIST_MAX 40

static inline void BoardEarlyInit()
	{
	{	// a raw slot B image carries no .bss and the phone's RAM is not zero (a64/smp/link.ld: after the live tables)
	extern char __bss_zero_start[], __bss_zero_end[];
	for (volatile char* p = __bss_zero_start; p < __bss_zero_end; ++p) *p = 0;
	}
	}

static void BoardPlatform(u64 dtb_pa, u64& ramBase, u64& ramTop)
	{
	// ---- an A64 phone board: no DTB from U-Boot's `go`; RAM from 1 GB, the bank ends below the breadcrumb page
	(void)dtb_pa;
	a64_crumb(0x40, 0);
	ramBase = 0x40000000UL; ramTop = 0x9FE00000UL;
	Trace("A64 RAM base", ramBase); Trace("A64 RAM top", ramTop);
	gicd = (volatile u8*)PA2VA(0x01C81000UL); gicc = (volatile u8*)PA2VA(0x01C82000UL);
	}

static const SBoardMap KBoardMaps[] =
	{
	{ PA2VA(0x01C0F000UL), 0x01C0F000UL, KPageSize, 0 },		// SMHC0 (the SD log)
	{ PA2VA(0x01C20000UL), 0x01C20000UL, KPageSize, 0 },		// CCU + PIO (LEDs)
	{ PA2VA(0x01C28000UL), 0x01C28000UL, KPageSize, 0 },		// UART0
	{ PA2VA(0x01C81000UL), 0x01C81000UL, 2 * KPageSize, 0 },	// GICD + GICC
	{ KVA_OFF + 0x3FFFF000UL, 0x9FFFF000UL, KPageSize, 1 },	// the breadcrumb page (RAM)
	};

static inline void BoardOnKernelTables()
	{
	gCrumbVa = KVA_OFF + 0x3FFFF000UL;	// first: any print may flush the SD log (A64_EARLY_FLUSH), which writes a crumb
	a64_crumb(0x41, 0);
	}

static inline void BoardEnterKernel()
	{
	a64_crumb(0x42, 0);
	}
