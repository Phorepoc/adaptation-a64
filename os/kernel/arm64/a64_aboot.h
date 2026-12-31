/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

// a64_aboot.h -- the Allwinner A64 part of an arm64 board header (adaptation-arm64 board/aboot.cpp, PHE_ABOOT_BOARD):
// UART0 + the RAM log the SD log writes out (a64_hw.h), the crumb page, the GIC-400 and the trial watchdog (WDOG0) at
// the A64's fixed addresses, PSCI reset. Only SoC facts: the board header that includes it defines the board's
//   A64_RAM_BASE, A64_RAM_TOP   the DRAM fitted (the SoC decodes DRAM from PA 1 GB; how much is fitted is the board's)
//   A64_CRUMB_PA                the breadcrumb page (a RAM page above A64_RAM_TOP that survives a reset)
//   A64_SDLOG_SECTOR            where the SD log goes on the board's card layout
// and optionally A64_SLOTB_MAX_MS / A64_IDLE_STALL_MS (the slot B trial watchdog, BoardTickLate) and BOARD_ROM_LIST_MAX.
// The RAM size: A64_RAM_TOP is the board's default and ceiling; a board whose loader stores boot.cmd's RAM word
// {'PHRM', MB} in the image (its board.env BOOTCFG_OFF -> PHE_BOOTCFG_OFF, the word at __bootcfg) gets the user's
// setting, validated as the 32-bit bootstrap's GetRamMb (a64.s): a multiple of 256 MB from 512 to 2816, else the
// default.
// Provenance: basis: the A64 user manual (UART, SMHC, WDOG, the GIC-400 addresses); adaptation-a64 a64_glue.cpp (the
//   32-bit A64 board: the watchdog kick, the SD log). derived: new code (Phorepoc).
#if !defined(A64_RAM_BASE) || !defined(A64_RAM_TOP) || !defined(A64_CRUMB_PA) || !defined(A64_SDLOG_SECTOR)
#error "a64_aboot.h: the board header defines A64_RAM_BASE, A64_RAM_TOP, A64_CRUMB_PA and A64_SDLOG_SECTOR first"
#endif
// PSCI: TF-A on the A64 takes SMC (adaptation-arm64 board/psci.h)
#define BOARD_PSCI_CONDUIT EPsciSmc
// the GIC-400's virtualization extensions (adaptation-arm64 hyp/hv_arm64.cpp): GICH, and GICV for a guest
// Source of the addresses: the public device tree of the A64, node interrupt-controller@1c81000, reg = GICD 0x01c81000,
// GICC 0x01c82000, GICH 0x01c84000, GICV 0x01c86000 (8 KB each but GICD), maintenance interrupt PPI 9 = INTID 25
// (arch/arm64/boot/dts/allwinner/sun50i-a64.dtsi, GPL-2.0+ OR MIT, at torvalds/linux 1e80a0367bca; the facts only)
#define BOARD_GICH_PA 0x01C84000UL
#define BOARD_GICV_PA 0x01C86000UL
// the crumb page's VA once the kernel's tables run: a page of the primary I/O region (KBoardMaps below)
#define A64_CRUMB_KVA (KVA_OFF + 0x3FFFF000UL)

static u64 gCrumbVa = PA2VA(A64_CRUMB_PA);	// the bootstrap's map (soc_boot.inc: PA 2-3 GB); then A64_CRUMB_KVA
#define A64_CRUMB_VA gCrumbVa
// the trial watchdog (WDOG0 CTRL at 0x01C20CB0: 0xA57 << 1 | 1 restarts boot.cmd's 16 s count): fed by the tick while the
// system lives, and right before every SD write (a64_hw.h sd_log_flush, a64_sdblk.cpp) -- no reset may cut a write
static inline void WdogFeed() { *(volatile u32*)PA2VA(0x01C20CB0UL) = (0xA57u << 1) | 1u; }
extern "C" void A64WdogFeed() { WdogFeed(); }
// the bootstrap builds the ROM before the first tick: it restarts the count itself, file by file. Without that the
// count ran out in the middle of it once the ROM had 2173 images, and the trial went back to slot A without a word
#define BOARD_BOOT_ALIVE() WdogFeed()
// the idle handler's skipped ticks (a64_idle64.cpp, tick suppression: CPU 0 slept through them, interrupts off): the
// tick count moves on by them, as the timer queue does, so the trial watchdog's feed and the CPU-0-stall watch see the
// time that went by (a64_idle64.cpp PostWakeup; aboot.cpp's gTicks counts only the ticks that fired)
extern "C" void A64TicksSkipped(TUint32 aTicks) { __atomic_add_fetch(&gTicks, (u64)aTicks, __ATOMIC_RELEASE); }
#define A64_SDLOG_FEED() WdogFeed()
#include "a64_hw.h"

// the print lock's owner at crumb page + 0xF0 ('PLCK', cpu, caller lo, the text's first 3 bytes): a stopped system's
// last print, whoever held it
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
	volatile u32* o = (volatile u32*)(gCrumbVa + 0xF0); o[1] |= 0x100;	// (released)
	__asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(o) : "memory");
	}

// WHERE THE LAST BOOT STOPPED: the RTC's eight general-purpose registers (0x01F00100..) keep their contents over every
// reset, which DRAM does not (the crumb page read back as noise after a watchdog reset and after our own, 2026-12-24).
// word 0 = CPU 0's tick, 1..3 = its interrupted pc / lr / thread (low 32 bits), 4..5 = CPU 1's pc / lr, 6 = the SD
// transfer under way (bit 31 set, bit 30 = write, the sector below; 0 = none), 7 = 'P' << 24 | the log's length.
// Every tick for the first minute, then every 16th. BoardPlatform prints the previous boot's.
static inline volatile u32* LastPos() { return (volatile u32*)PA2VA(0x01F00100UL); }
static inline void NoteLastPos(TInt aCpu, u64 aTick, u64 aPc, u64 aLr, u64 aThread)
	{
	if (aCpu > 1 || (aTick > 60000 && (aTick & 15)))
		return;
	volatile u32* p = LastPos();
	if (aCpu) { p[4] = (u32)aPc; p[5] = (u32)aLr; return; }
	p[0] = (u32)aTick; p[1] = (u32)aPc; p[2] = (u32)aLr; p[3] = (u32)aThread;
	p[7] = ((u32)'P' << 24) | (gLogLen & 0xFFFFFF);
	}

// the SD controller is shared with the block driver (a64_sdblk.cpp, thread context, any core): it holds this around
// each transfer; a flush (the tick ISR) only try-takes it and skips that flush while the driver is mid-transfer (a
// flush cutting into a transfer left the card busy, and a busy card sends the boot ROM past the SD card)
extern "C" { volatile TUint64 gA64SdOwner; }
// the block driver's traffic, kept on the crumb page (+ 0x100, survives the reset): 'SDTR', reads, writes, the last
// transfer's direction / sector / count, the tick it started at, the tick it ended at
static volatile u32 gA64SdIoCalls, gA64SdIoSectors, gA64SdIoMs;	// block-driver I/O since the last [mon] sd io line
extern "C" void A64SdTraffic(TUint aWrite, TUint aSector, TUint aCount, TUint aDone)
	{
	LastPos()[6] = aDone ? 0 : 0x80000000u | (aWrite ? 0x40000000u : 0) | (aSector & 0x3FFFFFFFu);
	volatile u32* c = (volatile u32*)(gCrumbVa + 0x100);
	static TBool fresh;		// (this boot's counts: the area keeps the previous boot's)
	if (!fresh) { fresh = TRUE; c[0] = 0x52544453; c[1] = c[2] = c[7] = 0; }
	if (!aDone) { ++c[1 + (aWrite ? 1 : 0)]; c[3] = aWrite; c[4] = aSector; c[5] = aCount; c[6] = (u32)gTicks; }
	else
		{	// the 5 s monitor line (BoardTickLate, the 32-bit a64_glue.cpp format: the pre-push "SD idle" check)
		c[7] = (u32)gTicks;
		__atomic_add_fetch(&gA64SdIoCalls, 1, __ATOMIC_RELAXED);
		__atomic_add_fetch(&gA64SdIoSectors, aCount, __ATOMIC_RELAXED);
		__atomic_add_fetch(&gA64SdIoMs, c[7] - c[6], __ATOMIC_RELAXED);
		}
	__asm__ __volatile__("dsb sy; dc civac, %0; dsb sy" : : "r"(c) : "memory");
	}
// The final flush (every crash, fatal and reset path: aboot.cpp Die / Arm64CrashFlush / Arm64BoardFatal / exc_fatal,
// the trial's end, the debug link's R): the SD controller is taken from the block driver -- waited for (bounded, the
// watchdog fed meanwhile; the driver's own transfers end within 3 s) and never given back, so no transfer can start
// between the flush and the reset -- then the log is written (sd_log_flush: fed per sector, 4 s at most).
static volatile TBool gSdFinal;			// the controller is ours for good
static void Flush()
	{
	if (!gSdFinal)
		{
		u64 t0; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(t0));
		while (__atomic_exchange_n(&gA64SdOwner, 1, __ATOMIC_ACQUIRE))
			{
			WdogFeed();
			u64 t; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(t));
			if (t - t0 > cntfrq() * 8)
				{	// the driver never gave it back (a write + its retry end within ~6 s): no log write; the reset
					// ends the frozen transfer first (BoardSafeReset)
				kputs("[sdlog] SD controller still held after 8 s: no final flush\n");
				return;
				}
			}
		gSdFinal = TRUE;
		}
	a64_crumb(0x30, gLogLen); a64_crumb(sd_log_flush() ? 0x31 : 0x3F, gLogLen);
	}

// a non-final flush (A64_EARLY_FLUSH debug builds only): only when the block driver is not mid-transfer, the
// controller given back after it
static void PeriodicFlush()
	{
	if (gSdFinal || __atomic_exchange_n(&gA64SdOwner, 1, __ATOMIC_ACQUIRE))
		return;
	a64_crumb(0x30, gLogLen); a64_crumb(sd_log_flush() ? 0x31 : 0x3F, gLogLen);
	__atomic_store_n(&gA64SdOwner, 0, __ATOMIC_RELEASE);
	}

#ifdef A64_EARLY_FLUSH
// A64_EARLY_FLUSH (debug): until the first ticks, every log line goes to the SD log at once -- a hang inside
// KernelMain (before the tick's flushes) otherwise leaves nothing on the card
static volatile TBool gTickRunning;
static void EarlyFlush() { if (!gTickRunning) PeriodicFlush(); }
#else
static void EarlyFlush() {}
#endif

static inline void BoardStartTick() {}

// the last tick at which a core ran its null thread (BoardTickLate's livelock check)
static volatile u64 gA64LastIdle;
static inline void A64NoteIdle(TSubScheduler& ss, u64 t) { if (ss.iCurrentThread == ss.iInitialThread) gA64LastIdle = t; }

// HOTSPOTS (PhoneLab 'H'; the 32-bit a64_glue.cpp's PC sampler, 2026-12-02): each core's tick (CPU 0 here, the others in
// BoardTickAp) adds its interrupted pc / lr and thread to a (thread, pc, lr) histogram every 2 ms while
// a64_phlinkglue.cpp's A64HotStart .. A64HotStop runs. Cores may race on a slot: a sample can be lost, never a crash.
extern "C" {
const TInt KA64HotSlots = 8192;
volatile TBool gA64HotOn;
TUint64 gA64HotThr[KA64HotSlots], gA64HotPc[KA64HotSlots], gA64HotLr[KA64HotSlots];
TUint32 gA64HotHits[KA64HotSlots];
volatile TUint32 gA64HotSamples, gA64HotIdle, gA64HotLost;
}
// memcpy's work is a local function of euser: its lr names memcpy, not the program that copies. memcpy keeps its own return
// address at the top of the stack, so for a pc and lr close together that word is the caller. The address is asked for
// first (AT S1E0R): an unmapped one is left alone.
static inline u64 A64HotCaller(u64 aPc, u64 aLr)
	{
	if ((aPc >> 47) || aPc - aLr + 0x800 >= 0x1000)
		return aLr;
	u64 sp, par;
	__asm__ __volatile__("mrs %0, sp_el0" : "=r"(sp));
	if ((sp & 7) || (sp >> 47))
		return aLr;
	__asm__ __volatile__("at s1e0r, %1; isb; mrs %0, par_el1" : "=r"(par) : "r"(sp));
	if (par & 1)
		return aLr;
	const u64 up = *(volatile u64*)sp;
	return up && !(up >> 47) && !(up & 3) ? up : aLr;
	}
static inline void A64HotNote(TSubScheduler& ss, u64 t, u64 aPc, u64 aLr)
	{
	if (!gA64HotOn || (t & 1))
		return;
	const u64 nt = (u64)ss.iCurrentThread;
	if (!nt || ss.iCurrentThread == ss.iInitialThread)
		{ __atomic_add_fetch(&gA64HotIdle, 1, __ATOMIC_RELAXED); return; }
	__atomic_add_fetch(&gA64HotSamples, 1, __ATOMIC_RELAXED);
	aLr = A64HotCaller(aPc, aLr);
	u64 h = ((aPc >> 2) ^ (aLr * 40503u) ^ (nt >> 4) * 2654435761u) & (KA64HotSlots - 1);
	for (TInt k = 0; k < 16; ++k, h = (h + 1) & (KA64HotSlots - 1))
		{
		if (!gA64HotHits[h]) { gA64HotThr[h] = nt; gA64HotPc[h] = aPc; gA64HotLr[h] = aLr; }
		if (gA64HotThr[h] == nt && gA64HotPc[h] == aPc && gA64HotLr[h] == aLr)
			{ __atomic_add_fetch(&gA64HotHits[h], 1, __ATOMIC_RELAXED); return; }
		}
	__atomic_add_fetch(&gA64HotLost, 1, __ATOMIC_RELAXED);
	}

static inline void BoardTickEarly(TSubScheduler& ss, u64 t, const u64* aFrame)
	{
	A64HotNote(ss, t, aFrame[31], aFrame[30]);
	// where each core was: a ring of its last 16 ticks at crumb page + 0x200 + 0x200 x cpu, each entry 16 bytes =
	// tick, ELR (low 32 bits), interrupted x30 (low 32), the current thread (low 32); word 0 of the slot after the
	// ring = the next index. Survives the reset.
	A64NoteIdle(ss, t);
	const TInt c = ss.iCpuNum & 3;
	NoteLastPos(c, t, aFrame[31], aFrame[30], (u64)ss.iCurrentThread);
	volatile u32* base = (volatile u32*)(gCrumbVa + 0x200 + 0x200 * c);
	const u32 i = base[64] & 15;
	volatile u32* w = base + 4 * i;
	w[0] = (u32)t; w[1] = (u32)aFrame[31]; w[2] = (u32)aFrame[30]; w[3] = (u32)(TUint64)ss.iCurrentThread;
	base[64] = i + 1;
	__asm__ __volatile__("dsb sy; dc civac, %0; dc civac, %1; dsb sy" : : "r"(w), "r"(base + 64) : "memory");
	}

static inline void BoardTickNote()
	{
	if (gUartDead) kputs(" [UART0 stopped answering: RAM log only]");
	}

// the screen at a few milestones, downscaled into the log (a slot B trial has no live link; the SD log replays on
// slot A): a64_dispglue.cpp publishes the framebuffer's kernel address once the display runs. 45 x 80 cells (every
// 8th pixel), one grey nibble each, one "[fb64]" line per row.
extern "C" { volatile TUint64 gA64FbVa; volatile TUint32 gA64FbW, gA64FbH, gA64FbPitch; }
static void A64FbDump(const char* aWhy, u64 t)
	{
	const TUint64 va = gA64FbVa;
	if (va < 0xFFFFFF8000000000ull || (va >> 32) == 0xFFFFFFFFull || gA64FbW < 8 || gA64FbH < 8) return;	// (only a kernel-half address: not a user one, nor a sign-extended 32-bit one)
	kputs("[fb64] "); kputs(aWhy); kputs(" at tick "); kputdec(t); kputs(": ");
	kputdec(gA64FbW / 8); kputs("x"); kputdec(gA64FbH / 8); kputs(" grey nibbles\n");
	for (TUint32 y = 0; y + 8 <= gA64FbH; y += 8)
		{
		char row[96]; TUint32 n = 0;
		const volatile u32* line = (const volatile u32*)(va + (TUint64)y * gA64FbPitch);
		for (TUint32 x = 0; x + 8 <= gA64FbW && n < sizeof(row) - 1; x += 8)
			{
			const u32 px = line[x];
			const u32 g = (((px >> 16) & 0xFF) * 77 + ((px >> 8) & 0xFF) * 150 + (px & 0xFF) * 29) >> 12;
			row[n++] = "0123456789abcdef"[g & 15];
			}
		row[n] = 0;
		kputs("[fb64] "); kputs(row); kputs("\n");
		}
	}

// The slot B trial watchdog. boot.cmd arms WDOG0 (16 s, whole-system reset) before a slot B boot; the tick feeds it
// (CTRL at 0x01C20CB0: 0xA57 << 1 | 1, as the 32-bit board's WdogKick) while the system is alive, which here means
// the null thread ran within A64_IDLE_STALL_MS on some core (a stuck tick = no feed = the hardware reset). The trial
// ends on purpose after A64_SLOTB_MAX_MS, or when no core has idled for A64_IDLE_STALL_MS (a livelock: the tick runs,
// nothing else gets done): then Flush (the final flush: the controller taken for good, the watchdog fed per sector)
// and BoardSafeReset (card idle, our own PSCI reset), and the loader boots slot A and replays the log. The screen is
// dumped (A64FbDump) at 30 s, 90 s, 300 s and before the reset. There is no periodic SD log flush: the log stays in
// RAM and reaches the card only on the final paths (this stop, the debug link's R, a crash).
#ifndef A64_SLOTB_MAX_MS
#ifdef A64_WDOG_FEED_MS
#define A64_SLOTB_MAX_MS A64_WDOG_FEED_MS
#else
#define A64_SLOTB_MAX_MS 600000
#endif
#endif
#ifndef A64_IDLE_STALL_MS
#define A64_IDLE_STALL_MS 60000
#endif

static void BoardSafeReset();
static const char* volatile gA64ForceStop;
extern "C" volatile TUint32 gA64UiPings, gA64UiBootGuardS;	// a64_dispglue.cpp (the power HAL's guard functions)
extern "C" TBool A64AbCard() __attribute__((weak));	// a64_phlinkglue.cpp (A64_USB=1): an A/B card (no bench max time)
#ifndef A64_LIVE_GUARD_S
#define A64_LIVE_GUARD_S 60
#endif
extern "C" void A64DisplayFlipStats() __attribute__((weak));	// a64_display.cpp
extern "C" volatile TUint32 gA64UsbTransfers __attribute__((weak));	// a64_phlinkglue.cpp (A64_USB=1)
static inline void BoardTickLate(u64 t)
	{
#ifdef A64_EARLY_FLUSH
	if (t >= 5000) gTickRunning = TRUE;	// (the per-line flush also covers the first 5 s of kernel init)
#endif
	if (t % 5000 == 0)
		{	// SD I/O over the last 5 s, the 32-bit monitor's line (PhoneLab + the pre-push idle check read it)
		// (8 hex digits, as 32-bit prints them: "calls=0x00000000" must not prefix-match a non-zero 16-digit value)
		const u32 v[3] = { __atomic_exchange_n(&gA64SdIoCalls, 0, __ATOMIC_RELAXED),
			__atomic_exchange_n(&gA64SdIoSectors, 0, __ATOMIC_RELAXED), __atomic_exchange_n(&gA64SdIoMs, 0, __ATOMIC_RELAXED) };
		static const char* const k[3] = { "[EKERN][mon] sd io: calls=", " sectors=", " ms=" };
		char b[11]; b[0] = '0'; b[1] = 'x'; b[10] = 0;
		for (int j = 0; j < 3; j++)
			{
			for (int i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v[j] >> (28 - 4 * i)) & 15];
			kputs(k[j]); kputs(b);
			}
		kputs("\n");
		if (A64DisplayFlipStats && t >= 10000)
			A64DisplayFlipStats();			// the frames posted and the white / black flashes, as the 32-bit monitor
		}
	static const char* stop;			// why the trial ends; 0 = running
	// an upload over the debug link holds the trial's end off until 30 s after its last packet
	static u32 transfers; static u64 transferT;
	if (&gA64UsbTransfers && gA64UsbTransfers != transfers) { transfers = gA64UsbTransfers; transferT = t; }
	const bool uploading = transferT && t - transferT < 30000;
	if (!stop)
		{
		if (t >= A64_SLOTB_MAX_MS && !uploading && !(A64AbCard && A64AbCard()))		// (a dev card's bench run; an A/B card's slot is the system)
			stop = "the slot B trial's time is up";
		else if (t > A64_IDLE_STALL_MS && t - gA64LastIdle > A64_IDLE_STALL_MS)
			stop = "no core idled";
		else if (gA64ForceStop)
			stop = gA64ForceStop;		// (BoardTickAp: CPU 0's tick stopped; this runs on the CPU that noticed)
#ifndef A64_NO_HANG_GUARD
		else
			{	// the UI hang guard, as the 32-bit board's UiGuardTripped: the HWRM power-state plug-in pings the power
				// HAL every 10 s while WSERV and the home screen exist (a64_dispglue.cpp counts them). No first ping
				// within the boot limit (180 s, the developer menu's timeout) = boot incomplete; none for
				// A64_LIVE_GUARD_S after it = the UI hung. A build without the plug-in passes -DA64_NO_HANG_GUARD.
			static u32 pings; static u64 pingT;
			const u32 p = gA64UiPings;
			if (p != pings) { pings = p; pingT = t; }
			else if (!pingT && t >= (u64)gA64UiBootGuardS * 1000)
				stop = "boot incomplete: the UI was not up in time";
			else if (pingT && t - pingT >= (u64)A64_LIVE_GUARD_S * 1000)
				stop = "the UI heartbeat is lost";
			}
#endif
		if (stop)
			{
			kputs("[wdog64] "); kputs(stop); kputs(" at tick "); kputdec(t); kputs(" (last idle "); kputdec(gA64LastIdle);
			kputs("): flush the SD log, reset to slot A\n");
			A64FbDump("before the reset", t);
			}
		}
	if (!stop)
		{
		// every 2 s of ticks, by elapsed count: a tick-suppressed sleep moves t on by up to 2000 at once (A64TicksSkipped),
		// stepping over any exact multiple (boot.cmd's 16 s WDOG0 then resets the board raw -- mid SD transfer = Mobian)
		// fedAt starts at ~0: the FIRST tick feeds (boot.cmd's count started at `go`; a big ROM's bootstrap took most of
		// the 16 s and the old first feed at t = 2000 came too late: v0.22.2/v0.22.3 arm64 raw-reset, 2026-12-17)
		static u64 fedAt = ~(u64)0;
		if (t - fedAt >= 2000 || t < fedAt)
			{
			fedAt = t;
			WdogFeed();
			}
		if (t == 30000 || t == 90000 || t == 300000)
			A64FbDump("milestone", t);
		return;
		}
	// stopping: the final flush, then our own reset (neither returns). This runs in the tick interrupt, which can land
	// on the very CPU whose thread is inside a block-driver transfer (a64_sdblk.cpp holds the controller, a CMD25 or
	// CMD18 open). Waiting here would never let that transfer end, and resetting now leaves the card mid-transfer ->
	// the boot ROM skips the card -> Mobian (boot after r23, 2026-11-30: the first run to reach the 10-minute stop). So
	// the controller is only TRY-taken: while the driver holds it, feed the watchdog and come back on the next tick
	// (a transfer gives up after 3 s, a retry another 3 s); only a driver holding it 10 s (hung) is reset over
	static u64 stopAt;
	if (!stopAt)
		stopAt = t ? t : 1;
	if (!gSdFinal)
		{
		if (!__atomic_exchange_n(&gA64SdOwner, 1, __ATOMIC_ACQUIRE))
			gSdFinal = TRUE;
		else if (t - stopAt < 10000)
			{
			WdogFeed();
			return;
			}
		else
			kputs("[sdlog] SD controller still held 10 s after the stop: reset without the final flush\n");
		}
	Flush();
	BoardSafeReset();
	}

// CPU 0 stuck with interrupts masked stops its tick: no watchdog feed, so WDOG0 resets the board 16 s later with the
// log still in RAM -- a blind boot (slot B 3437, 2026-12-01: the output ended at ~17 s, the replay was the previous
// run's). CPU 1's watch tick (every ARM64_AP_WATCH_MS) sees gTicks unchanged for A64_TICK_STALL_MS and
// reports where CPU 0 was at its last tick (and the others), then runs the trial's stop path itself (the screen dump,
// the final SD flush, our own reset), counting its own ticks.
#ifndef A64_TICK_STALL_MS
// 3 s: above the idle handler's longest tick-suppressed sleep (a64_idle64.cpp KMaxIdleTicks = 2 s, during which the
// tick count stands still), far below boot.cmd's 16 s WDOG0
#define A64_TICK_STALL_MS 3000
#endif
#define BOARD_HAS_TICK_AP 1
#ifndef ARM64_AP_WATCH_MS
#define ARM64_AP_WATCH_MS 1	// ms per BoardTickAp call (adaptation-arm64 aboot.cpp: CPU 1's 100 ms watch tick)
#endif
static void BoardTickAp(TSubScheduler& ss)
	{
	{
	static u64 apT[4]; const TInt hc = ss.iCpuNum & 3;
	A64HotNote(ss, ++apT[hc], gTickPc[hc], gTickLr[hc]);
	NoteLastPos(hc ? hc : 2, apT[hc], gTickPc[hc], gTickLr[hc], 0);
	}
	static volatile u32 owner;			// 1 + the CPU that took over; 0 = CPU 0 alive
	static u64 lastT[4]; static u32 still[4];
	static u64 synth;
	const TInt c = ss.iCpuNum & 3;
	const u32 me = (u32)c + 1;
	const u32 o = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
	if (o && o != me)
		return;
	if (!o)
		{
		const u64 t = gTicks;
		if (t == 0 || t != lastT[c]) { lastT[c] = t; still[c] = 0; return; }
		if ((still[c] += ARM64_AP_WATCH_MS) < A64_TICK_STALL_MS)
			return;
		u32 zero = 0;
		if (!__atomic_compare_exchange_n(&owner, &zero, me, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
			return;
		gPrintLock = 0;					// (CPU 0 may have stopped inside a print, holding the lock)
		kputs("\n[wdog64] CPU 0's tick stopped at tick "); kputdec(t); kputs(" (seen from CPU "); kputdec((u64)c);
		{	// the print lock's last owner (BoardPrintEnter: cpu, caller, the line's first 3 bytes) and the dropped lines
		volatile u32* o = (volatile u32*)(gCrumbVa + 0xF0);
		kputs(") print lock: cpu "); kputhex(o[1]); kputs(" caller "); kputhex(o[2]); kputs(" text "); kputhex(o[3]);
		kputs(" dropped "); kputdec(gPrintDropped);
		}
		kputs("\n");
		for (TInt i = 0; i < 4; i++)
			{
			kputs("[wdog64]   cpu "); kputdec((u64)i); kputs(" last tick: pc "); kputhex(gTickPc[i]); kputs(" lr ");
			kputhex(gTickLr[i]); kputs(" nthread "); kputhex(gTickThread[i]); kputs("\n");
			}
		gA64ForceStop = "CPU 0's tick stopped";
		synth = t - t % ARM64_AP_WATCH_MS;	// (on the watch tick's grid: BoardTickLate's t % n / t == n checks)
		}
	BoardTickLate(synth += ARM64_AP_WATCH_MS);
	}

static void BoardSafeReset()
	{
	// our own reset, never the watchdog's, and NEVER over an open transfer (a card left mid-transfer sends the boot ROM
	// past the SD card: Mobian, five times by 2026-11-30). 1. the controller is taken, waiting (watchdog fed) up to 8 s:
	// a block-driver write with its retry ends within ~6 s on any core still running. 2. still held = its transfer is
	// frozen open (its CPU stopped: a crash in an interrupt on that CPU, or this very tick ISR on top of it): end it
	// ourselves (sd_stop_open_transfer: the manual CMD12). 3. the card idle (STATUS.CARD_DATA_BUSY clear), then reset.
	if (!gSdFinal)
		{
		u64 t0; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(t0));
		for (;;)
			{
			if (!__atomic_exchange_n(&gA64SdOwner, 1, __ATOMIC_ACQUIRE)) { gSdFinal = TRUE; break; }
			WdogFeed();
			u64 t; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(t));
			if (t - t0 > cntfrq() * 8)
				{
				kputs("[sdlog] SD controller held 8 s at the reset: stopping its open transfer (CMD12)\n");
				gSdFinal = TRUE;		// (taken over: the frozen holder never runs again before the reset)
				sd_stop_open_transfer();
				break;
				}
			}
		}
	for (int i = 0; i < 4; ++i)		// up to 8 s of card busy (an R1b stop, a long program), the watchdog fed per 2 s
		{
		WdogFeed();
		if (sd_wait_clear(0x3C, 1u << 9)) break;
		}
	WdogFeed();
	PsciCall(KPsciSystemReset);
	}

// the debug link (phlink, A64_USB): its view of the log, its own lines, and its R command (a flushed SD log, then the
// PSCI reset to the loader)
extern "C" const char* ekseam_board_log_buf(unsigned* aLen) { *aLen = gLinkLen; return gLinkRing; }
// one character of the 32-bit drivers' board log ([EKERN] lines, ekseam_puts), under kputs' print lock: as a bare
// kputc it landed inside another CPU's locked line (phlink's "PATCH OK off=..." came out interleaved, 2026-12-03)
extern "C" void ekseam_board_log(unsigned c) { const char s[2] = { (char)c, 0 }; kputs(s); }
extern "C" void A64BoardReboot()
	{
	kputs("[wdog64] reboot requested over the debug link\n");
	Flush();
	BoardSafeReset();
	}

static inline void BoardEarlyInit()
	{
	// a raw image carries no .bss and DRAM is not zero (bootstrap/link.ld: after the live tables)
	extern char __bss_zero_start[], __bss_zero_end[];
	for (volatile char* p = __bss_zero_start; p < __bss_zero_end; ++p) *p = 0;
	}

// The RAM above the board's first bank (adaptation-arm64 aboot.cpp BOARD_HAS_EXTRA_RAM): the DRAM size U-Boot's SPL
// set up, read back from the A64 DRAM controller (MCTL_COM, PA 0x01C62000: CR = rank 0, +4 = rank 1), as U-Boot's
// dram_sunxi_dw.c writes them -- bit 0 dual rank, bit 2 eight banks, [7:4] row bits - 1, [11:8] fls(page size) - 4
// (page = bytes per row across the bus). The A64 decodes DRAM at PA 1 GB..4 GB, so at most 3 GB. The first bank
// ends below the crumb page (A64_CRUMB_PA, read by golden after a reset): the extra bank starts after it.
// 2026-12-01: the 64-bit kernel had 834 MB on a 3 GB phone. Prints the raw registers (checked against the phone).
#define BOARD_HAS_EXTRA_RAM 1
static TBool gA64RamCapped;		// the card's boot config set the RAM size (BoardPlatform)
static u64 A64RankBytes(u32 cr)
	{
	const u32 rows = ((cr >> 4) & 0xF) + 1, page = 1u << (((cr >> 8) & 0xF) + 3), banks = (cr & (1u << 2)) ? 8 : 4;
	return (u64)page * banks << rows;
	}
static TInt BoardExtraRam(u64* aBase, u64* aEnd, TInt aMax)
	{
	const volatile u32* com = (const volatile u32*)PA2VA(0x01C62000UL);
	const u32 cr0 = com[0], cr1 = com[1];
	const u64 r0 = A64RankBytes(cr0), r1 = (cr0 & 1) ? A64RankBytes(cr1 ? cr1 : cr0) : 0;
	u64 size = r0 + r1;
	Trace("A64 DRAM CR (rank 0)", cr0); Trace("A64 DRAM CR (rank 1)", cr1); Trace("A64 DRAM size from CR", size);
	if (size > (3ull << 30)) size = 3ull << 30;	// the A64's DRAM window
	if (gA64RamCapped) { kputs("  [aboot] the boot config sets the RAM size: no RAM above the first bank\n"); return 0; }
	const u64 top = 0x40000000ull + size, base = A64_CRUMB_PA + 0x1000;
	if (aMax < 1 || size < (1ull << 30) || top <= base)
		{ kputs("  [aboot] no RAM above the first bank\n"); return 0; }
	aBase[0] = base; aEnd[0] = top;
	return 1;
	}

static void BoardPlatform(u64 dtb_pa, u64& ramBase, u64& ramTop)
	{
	// no DTB from the loader: the board's DRAM, the A64's GIC-400
	(void)dtb_pa;
	a64_crumb(0x40, 0);
	{	// where the previous arm64 boot stopped (NoteLastPos), before this boot's first tick replaces it: all there is
		// after a boot that died before its first SD log flush (slot A then replays "stage 1, len 0")
	const volatile u32* p = LastPos();
	if ((p[7] >> 24) == 'P')
		{
		kputs("  [aboot] the previous boot's last tick "); kputdec(p[0]);
		kputs(": cpu 0 pc "); kputhex(p[1]); kputs(" lr "); kputhex(p[2]); kputs(" thread "); kputhex(p[3]);
		kputs(", cpu 1 pc "); kputhex(p[4]); kputs(" lr "); kputhex(p[5]);
		kputs(", sd transfer "); kputhex(p[6]); kputs(", log "); kputdec(p[7] & 0xFFFFFF); kputs(" bytes\n");
		}
	else
		kputs("  [aboot] no record of a previous boot's last tick\n");
	}
	ramBase = A64_RAM_BASE; ramTop = A64_RAM_TOP;
#ifdef PHE_BOOTCFG_OFF
	{	// boot.cmd's RAM word (the user's boot config on the card), written at __bootcfg with the caches off
	extern char __bootcfg[];
	const volatile u32* w = (const volatile u32*)__bootcfg;
	const u32 magic = w[0], mb = w[1];
	if (magic == 0x4D524850)	// 'PHRM'
		{
		const TBool ok = !(mb & 0xFF) && mb >= 512 && mb <= 2816;
		const u64 top = ramBase + ((u64)mb << 20);
		if (ok && top < ramTop)
			ramTop = top;
		if (ok)
			gA64RamCapped = TRUE;	// the user's RAM size: no extra bank above it (BoardExtraRam)
		Trace("A64 boot config RAM MB", mb);
		if (!ok) kputs("  [aboot] the boot config's RAM size is not a multiple of 256 MB in 512..2816: the default\n");
		else if (top > ramTop) kputs("  [aboot] the boot config's RAM size is above the board's ceiling: the ceiling\n");
		}
	}
#endif
	Trace("A64 RAM base", ramBase); Trace("A64 RAM top", ramTop);
	gicd = (volatile u8*)PA2VA(0x01C81000UL); gicc = (volatile u8*)PA2VA(0x01C82000UL);
	}

static const SBoardMap KBoardMaps[] =
	{
	{ PA2VA(0x01C0F000UL), 0x01C0F000UL, KPageSize, 0 },		// SMHC0 (the SD log, the block driver)
	{ PA2VA(0x01C20000UL), 0x01C20000UL, KPageSize, 0 },		// CCU + PIO + WDOG0
	{ PA2VA(0x01C28000UL), 0x01C28000UL, KPageSize, 0 },		// UART0 (+ UART1..3: Bluetooth, the modem)
	{ PA2VA(0x01F00000UL), 0x01F00000UL, KPageSize, 0 },		// RTC (LastPos)
	{ PA2VA(0x01F02000UL), 0x01F02000UL, KPageSize, 0 },		// R_PIO (+0xC00; the drivers' KHwBaseRPio)
	{ PA2VA(0x01C81000UL), 0x01C81000UL, 2 * KPageSize, 0 },	// GICD + GICC
	{ PA2VA(BOARD_GICH_PA), BOARD_GICH_PA, KPageSize, 0 },	// GICH (virtual machines)
	{ A64_CRUMB_KVA, A64_CRUMB_PA, KPageSize, 1 },			// the crumb page (RAM)
	};

static inline void BoardOnKernelTables()
	{
	gCrumbVa = A64_CRUMB_KVA;	// first: any print may flush the SD log (A64_EARLY_FLUSH), which writes a crumb
	a64_crumb(0x41, 0);
	}

static inline void BoardEnterKernel()
	{
	a64_crumb(0x42, 0);
	kputs(sd_log_mark_started() ? "[sdlog] card log marked started (stage 1, len 0)\n"
		: "[sdlog] card log start mark FAILED (a death before the first flush replays an OLD log)\n");
	}
