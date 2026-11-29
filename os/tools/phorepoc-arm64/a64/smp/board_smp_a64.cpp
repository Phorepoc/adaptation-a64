// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

/* a64/smp/board_smp_a64.cpp -- P64-2: the L4 SMP board (nkern/board/board_smp.cpp) on the Allwinner A64 (
 * 4 x Cortex-A53), for the REAL 2010 nkernsmp (LP64). Differences from the QEMU virt board: no DTB (U-Boot's `go`),
 * so the A64's fixed addresses; GIC-400 (GICv2: banked SGI/PPI enables, GICC_IAR/EOIR, GICD_SGIR for the reschedule
 * IPIs = board_sgi, called by arm64s_ncsched.cpp under PHE_GICV2); PSCI via SMC (TF-A); the console = a RAM log
 * written to the slot B SD log at the end (golden slot A replays it into PhoneLab) + UART0 (16550) + RAM breadcrumbs
 * at 0x9FFFF000 (PhoneLab peek after the watchdog reset). The L4 proof itself is unchanged: two worker NThreads per
 * CPU, a periodic NTimer completing through a DFC queue thread on CPU 1, a TDfc added from CPU 2's tick, run on CPU 1.
 * Provenance:
 *   basis:   our nkern/board/board_smp.cpp and a64/kmain.c (P64-1: the SD log, SMHC0 PIO as adaptation-a64
 *            a64_glue.cpp); nkernsmp headers (2010, EPL-1.0); spec: GICv2 (IHI 0048), GIC-400 TRM, PSCI (DEN0022:
 *            CPU_ON = 0xC4000003), Allwinner A64 user manual (GIC 0x01C81000/0x01C82000, UART0 0x01C28000, SMHC0)
 *   derived: adapted (our own)
 *   not-read: Linux irq-gic.c / psci.c / arm_arch_timer.c (GPL)
 */
#define __INCLUDE_NTHREADBASE_DEFINES__ 1
#include <e32def.h>
#include <nkern.h>
#include <nk_priv.h>

typedef unsigned long u64; typedef unsigned int u32; typedef unsigned char u8;
#define KVA_OFF 0xFFFFFF8000000000UL
#define PA2VA(p) ((u64)(p) + KVA_OFF)
#define NCPU 4
#define NWORK 2
#define STKW 2048

extern "C" TSubScheduler& SubScheduler();
extern "C" void __phore_board_trampoline(void);
extern "C" TAny* memclr(TAny*, unsigned int);
extern "C" void send_ipi(TUint32 aCpuId, TUint32 aVector);

/* ---- console: UART0 (16550) + a RAM log for the SD card ---- */
static volatile u32* const uart = (volatile u32*)PA2VA(0x01C28000UL);
static volatile TUint64 gPrintLock;
static char gLog[60 * 1024];
static volatile u32 gLogLen;
static void kputc(char c)
	{
	for (u32 i = 0; i < 100000 && !(uart[0x14/4] & (1<<5)); i++) {}	/* LSR.THRE, bounded: no adapter = no wait */
	uart[0] = (u32)c;
	if (gLogLen < sizeof(gLog)) gLog[gLogLen++] = c;
	}
extern "C" void kputs(const char* s) { for (; *s; s++) { if (*s == '\n') kputc('\r'); kputc(*s); } }
extern "C" void kputdec(unsigned long long v) { char b[21]; int i = 20; b[i] = 0; do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v); kputs(b + i); }
static void kputhex(u64 v) { char b[19]; b[0]='0'; b[1]='x'; for (int i = 0; i < 16; i++) b[2+i] = "0123456789ABCDEF"[(v >> (60-4*i)) & 15]; b[18]=0; kputs(b); }
static TInt klock() { TInt s = NKern::DisableAllInterrupts(); while (__atomic_exchange_n(&gPrintLock, 1, __ATOMIC_ACQUIRE)) __asm__ __volatile__("yield"); return s; }
static void kunlock(TInt s) { __atomic_store_n(&gPrintLock, 0, __ATOMIC_RELEASE); NKern::RestoreInterrupts(s); }

/* RAM breadcrumb (survives the watchdog reset; PhoneLab peek 0x9FFFF000): 'P64S', stage, a value; cleaned to DRAM */
static void crumb(u32 n, u32 v)
	{
	volatile u32* c = (volatile u32*)PA2VA(0x9FFFF000UL);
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

/* ---- GIC-400 (GICv2) ---- */
static volatile u8* const gicd = (volatile u8*)PA2VA(0x01C81000UL);
static volatile u8* const gicc = (volatile u8*)PA2VA(0x01C82000UL);
#define R32(b, o) (*(volatile u32*)((b) + (o)))
#define TIMER_INTID 27											/* the CNTV PPI (A64: PPI 11) */
static void gic_init_cpu(TInt)
	{
	R32(gicd, 0x100) = (1u << TIMER_INTID) | 0xffffu;			/* GICD_ISENABLER0 (banked): SGI 0-15 + CNTV */
	for (int i = 0; i < 32; i++) *(volatile u8*)(gicd + 0x400 + i) = 0x80;	/* GICD_IPRIORITYR (banked) */
	R32(gicc, 0x04) = 0xff;										/* GICC_PMR: everything */
	R32(gicc, 0x00) = 1;										/* GICC_CTLR: enable (the non-secure group) */
	}
extern "C" void board_sgi(TUint32 aCpuId, TUint32 aVector)
	{
	__asm__ __volatile__("dsb ishst" : : : "memory");
	R32(gicd, 0xF00) = ((1u << (aCpuId & 7)) << 16) | (aVector & 0xf);	/* GICD_SGIR: target list, INTID */
	}

/* ---- timer ---- */
static u64 gTval;
static void timer_arm() { __asm__ __volatile__("msr cntv_tval_el0, %0; msr cntv_ctl_el0, %1; isb" : : "r"(gTval), "r"(1UL)); }

/* ---- the L4 proof ---- */
static NThread gIdle[NCPU], gWork[NCPU][NWORK], gDfcThread;
static TUint64 gStack[NCPU][NWORK][STKW], gDfcStack[STKW];
static volatile TUint64 gRuns[NCPU][NWORK], gIters[NCPU][NWORK], gTicks[NCPU];
static volatile TInt gLast[NCPU];
static volatile TBool gDone;
static TDfcQue gDfcQ;
static void dfc_fn(TAny*);
static TDfc gDfc(dfc_fn, 0, &gDfcQ, 1);
static volatile TUint gDfcAdded, gDfcRun; static volatile TInt gDfcCpu = -1;
static void periodic_fn(TAny*);
static NTimer gPeriodic(periodic_fn, 0);
static volatile TUint gTimerFires; static volatile TInt gTimerCpu = -1;

static void dfc_fn(TAny*) { gDfcRun++; gDfcCpu = (TInt)SubScheduler().iCpuNum; }
static void periodic_fn(TAny*)
	{
	gTimerFires++; gTimerCpu = (TInt)SubScheduler().iCpuNum;
	gPeriodic.OneShot(10, ETrue);								/* re-arm: periodic, DFC completion */
	}
static void dfc_thread(TAny*) { TDfcQue::ThreadFunction(&gDfcQ); }
static void worker(TAny* aArg)
	{
	TInt id = (TInt)(TIntPtr)aArg;
	for (;;)
		{
		TInt cpu = NKern::CurrentCpu();
		TInt me = cpu * NWORK + id;
		if (gLast[cpu] != me) { gLast[cpu] = me; gRuns[cpu][id]++; }
		gIters[cpu][id]++;
		}
	}

static void prime(NThread& t, TUint64* stk, TInt pri, void (*entry)(TAny*), TAny* arg)
	{
	t.iPriority = (TUint8)pri;
	t.iStackBase = (TLinAddr)stk;
	t.iStackSize = STKW * (TInt)sizeof(TUint64);
	TLinAddr sp = (((TLinAddr)stk + t.iStackSize) & ~(TLinAddr)0xF) - sizeof(SThreadStack);
	SThreadStack* f = (SThreadStack*)sp;
	memclr(f, sizeof(*f));
	f->iX19 = (TLinAddr)entry; f->iX20 = (TLinAddr)arg; f->iLr = (TLinAddr)__phore_board_trampoline;
	t.iSavedSP = sp;
	}

static void graph_add_ready(TSubScheduler& ss, NThread& t, TInt cpu, TInt pri, TBool initial)
	{
	NSchedulable& s = t;
	s.iParent = &s;
	t.iPriority = (TUint8)pri; t.iBasePri = (TUint8)pri; t.iNominalPri = (TUint8)pri;
	t.iReady = (TUint8)((cpu & NSchedulable::EReadyCpuMask) | NSchedulable::EReadyOffset);
	t.iCurrent = 0; t.iLastCpu = (TUint8)cpu; t.iActiveState = 1;
	t.iSuspended = 0; t.iSuspendCount = 0; t.iPauseCount = 0; t.iCpuChange = 0; t.iNewParent = 0; t.iCsFunction = 0;
	t.iTimeslice = 1; t.iTime = 1;
	t.i_NThread_Initial = initial ? TRUE : FALSE;
	t.iCpuAffinity = cpu;
	t.iLbLink.iNext = &t.iLbLink;
	ss.SSAddEntry(&s);
	}

extern "C" void __phore_thread_unlock(void)
	{
	TSubScheduler& ss = SubScheduler();
	TUint32 ipis = __atomic_exchange_n(&ss.iReschedIPIs, 0, __ATOMIC_SEQ_CST);
	if (ipis) send_resched_ipis(ipis);
	ss.iKernLockCount = 0;
	}

static void init_cpu(TInt cpu)
	{
	TSubScheduler& ss = TheSubSchedulers[cpu];
	u64 mpidr; __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(mpidr));
	ss.iCpuNum = cpu; ss.iCpuMask = 1u << cpu; ss.iScheduler = &TheScheduler;
	ss.iSSX.iCpuId = (TUint32)(mpidr & 0xff);
	ss.iSSX.iIrqNestCount = -1;
	ss.iInitialThread = &gIdle[cpu];
	ss.iKernLockCount = 0;
	SubSchedulerLookupTable[mpidr & 0xff] = &ss;
	__asm__ __volatile__("msr tpidr_el1, %0" : : "r"(&ss));	/* SubScheduler() from here on */
	__atomic_or_fetch(&TheScheduler.iThreadAcceptCpus, 1u << cpu, __ATOMIC_SEQ_CST);
	__atomic_or_fetch(&TheScheduler.iIpiAcceptCpus, 1u << cpu, __ATOMIC_SEQ_CST);
	TInt n = cpu + 1;
	TInt cur = TheScheduler.iNumCpus;
	while (cur < n && !__atomic_compare_exchange_n(&TheScheduler.iNumCpus, &cur, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
	graph_add_ready(ss, gIdle[cpu], cpu, 0, ETrue);
	gIdle[cpu].iCurrent = gIdle[cpu].iReady;
	ss.iCurrentThread = &gIdle[cpu];
	gLast[cpu] = -1;
	for (TInt i = 0; i < NWORK; i++)
		{
		prime(gWork[cpu][i], gStack[cpu][i], 10, worker, (TAny*)(TIntPtr)i);
		graph_add_ready(ss, gWork[cpu][i], cpu, 10, EFalse);
		}
	if (cpu == 1)
		{
		prime(gDfcThread, gDfcStack, 12, dfc_thread, 0);
		graph_add_ready(ss, gDfcThread, cpu, 12, EFalse);
		gDfcQ.iThread = &gDfcThread;
		}
	gic_init_cpu(cpu);
	}

static void report()
	{
	TBool ok = ETrue; TUint64 ipis = 0;
	TInt s = klock();
	kputs("  [P64-2] per CPU: worker runs (switch-ins) / reschedule SGIs taken\n");
	for (TInt c = 0; c < NCPU; c++)
		{
		TSubScheduler& ss = TheSubSchedulers[c];
		kputs("    cpu"); kputdec(c); kputs(": w0 runs "); kputdec(gRuns[c][0]); kputs(" w1 runs "); kputdec(gRuns[c][1]);
		kputs(", ticks "); kputdec(gTicks[c]); kputs(", resched SGIs "); kputdec(ss.iSSX.iIpiCount); kputs("\n");
		if (gRuns[c][0] < 5 || gRuns[c][1] < 5) ok = EFalse;
		ipis += ss.iSSX.iIpiCount;
		}
	kputs("  [P64-2] NTimer fires "); kputdec(gTimerFires); kputs(" (callback on cpu"); kputdec(gTimerCpu);
	kputs("), TDfc added on cpu2 "); kputdec(gDfcAdded); kputs(" ran "); kputdec(gDfcRun); kputs(" (on cpu"); kputdec(gDfcCpu); kputs(")\n");
	if (!ipis || gTimerFires < 5 || gDfcRun < 3) ok = EFalse;
	kputs(ok ? "P64-2 SMP PASS" : "P64-2 SMP FAIL"); kputs(": the 2010 nkernsmp, LP64, 4 x Cortex-A53, "); kputdec(ipis);
	kputs(" cross-CPU reschedule SGIs\n");
	crumb(ok ? 0x20 : 0x2F, (u32)ipis);
	const int sd = sd_log_flush();
	crumb(sd ? 0x21 : 0x2E, gLogLen);
	kunlock(s);
	}

/* ---- IRQ entry (vectors.S) ---- */
extern "C" void irq_dispatch(void)
	{
	const u32 iar = R32(gicc, 0x0C);							/* GICC_IAR */
	u32 id = iar & 0x3ff;
	if (id >= 1020) return;
	TSubScheduler& ss = SubScheduler();
	++ss.iSSX.iIrqNestCount; ++ss.iSSX.iIrqCount;
	if (id == TIMER_INTID) timer_arm();
	R32(gicc, 0x10) = iar;										/* GICC_EOIR (the whole IAR: an SGI's source CPU) */
	if (id == RESCHED_IPI_VECTOR)
		++ss.iSSX.iIpiCount;									/* the neutral side already flagged the reschedule */
	else if (id == TIMER_INTID)
		{
		TInt cpu = ss.iCpuNum;
		gTicks[cpu]++;
		if (cpu == 0)
			{
			TheTimerQ.Tick();
			if (gTicks[0] == 400 && !gDone) { gDone = ETrue; report(); }
			}
		if (cpu == 2 && (gTicks[2] % 20) == 0 && gDfc.Add())	/* TDfc::Add from an ISR; it runs on cpu1 */
			gDfcAdded++;
		NThreadBase* cur = ss.iCurrentThread;
		if (cur) cur->iTime = 0;								/* timeslice over: round-robin at this priority */
		ss.iRescheduleNeededFlag = TRUE;
		}
	--ss.iSSX.iIrqNestCount;
	if (ss.iKernLockCount == 0 && (ss.iRescheduleNeededFlag || ss.iDfcPendingFlag || ss.iExIDfcPendingFlag))
		{
		ss.iKernLockCount = 1;
		TScheduler::Reschedule();								/* returns unlocked, IRQs masked, maybe much later */
		}
	TSubScheduler& ss2 = SubScheduler();
	if (ss2.iKernLockCount == 0)
		{
		TUint32 ipis = __atomic_exchange_n(&ss2.iReschedIPIs, 0, __ATOMIC_SEQ_CST);
		if (ipis) send_resched_ipis(ipis);
		}
	}

extern "C" void exc_fatal(u64 kind, u64 esr, u64 elr, u64 far)
	{
	kputs("\nFATAL exception kind "); kputdec(kind); kputs(" ESR "); kputhex(esr); kputs(" ELR "); kputhex(elr);
	kputs(" FAR "); kputhex(far); kputs("\n");
	crumb(0x2D, (u32)esr);
	sd_log_flush();
	for (;;) __asm__ __volatile__("wfe");
	}

/* vectors.S (grown since L4) has the EL0 paths of the ekern rungs; the nanokernel test runs no user code */
extern "C" void el0_sync(void*) { exc_fatal(100, 0, 0, 0); }
extern "C" void el0_user_callbacks() {}

extern "C" char vectors_el1[];
extern "C" char secondary_entry[];
static volatile TInt gApUp;

extern "C" void ap_main(u64 cpu)
	{
	__asm__ __volatile__("msr vbar_el1, %0; isb" : : "r"(vectors_el1));
	init_cpu((TInt)cpu);
	TInt s = klock(); kputs("  cpu"); kputdec(cpu); kputs(" up (PSCI CPU_ON), GIC CPU interface + timer on\n"); kunlock(s);
	__atomic_add_fetch(&gApUp, 1, __ATOMIC_SEQ_CST);
	timer_arm();
	__asm__ __volatile__("msr daifclr, #2");
	for (;;) __asm__ __volatile__("wfi");						/* this CPU's idle thread */
	}

static u64 psci_smc(u64 fn, u64 a1, u64 a2, u64 a3)
	{
	register u64 x0 __asm__("x0") = fn; register u64 x1 __asm__("x1") = a1;
	register u64 x2 __asm__("x2") = a2; register u64 x3 __asm__("x3") = a3;
	__asm__ __volatile__("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
	return x0;
	}

extern "C" void kmain_high(u64 x0, u64 entry_el)
	{
	extern u64 __bss_zero_start[], __bss_zero_end[];
	for (volatile u64* p = __bss_zero_start; p < __bss_zero_end; p++) *p = 0;	/* .bss (link.ld), before any static */
	crumb(0x10, (u32)entry_el);
	extern void (*__init_array_start[])(void), (*__init_array_end[])(void);
	for (void (**c)(void) = __init_array_start; c < __init_array_end; c++) (*c)();
	kputs("\n[P64-2] PHOREPOC LP64 nkernsmp on the A64 (entered at EL"); kputdec(entry_el); kputs(")\n");
	__asm__ __volatile__("msr vbar_el1, %0; isb" : : "r"(vectors_el1));
	kputs("  GIC-400: GICD 0x01C81000 GICC 0x01C82000, PSCI via SMC (TF-A), no DTB (U-Boot go, x0 "); kputhex(x0); kputs(")\n");
	kputs("  sizes: TSubScheduler "); kputdec(sizeof(TSubScheduler)); kputs(", TScheduler "); kputdec(sizeof(TScheduler));
	kputs(", NThread "); kputdec(sizeof(NThread)); kputs(" bytes (LP64)\n");
	R32(gicd, 0x0) = 1;											/* GICD_CTLR: enable (the non-secure group) */
	const u64 frq = cntfrq();
	gTval = frq / 100;
	init_cpu(0);
	NTimerQ::Init1(10000);										/* 10 ms nanokernel tick (microseconds) */
	NTimerQ::Init3(&gDfcQ);										/* the timer queue's DFC runs on gDfcQ (cpu1) */
	gPeriodic.OneShot(10, ETrue);
	crumb(0x11, 0);
	for (u64 c = 1; c < NCPU; c++)
		{
		u64 r = psci_smc(0xC4000003UL, c, (u64)secondary_entry - KVA_OFF, c);
		if (r) { kputs("  PSCI CPU_ON cpu"); kputdec(c); kputs(" failed "); kputhex(r); kputs("\n"); }
		}
	const u64 end = counter() + frq * 3;
	while (gApUp < NCPU - 1 && counter() < end) __asm__ __volatile__("yield");
	crumb(0x12, (u32)gApUp);
	if (gApUp < NCPU - 1)
		{
		kputs("  [P64-2] only "); kputdec(gApUp); kputs(" secondaries came up in 3 s: SMP FAIL\n");
		sd_log_flush();
		for (;;) __asm__ __volatile__("wfe");
		}
	kputs("  [P64-2] all 4 CPUs up: 2 workers each (never yield) + a DFC queue thread on cpu1\n");
	timer_arm();
	__asm__ __volatile__("msr daifclr, #2");
	for (;;) __asm__ __volatile__("wfi");						/* cpu0's idle thread */
	}

/* L3b's vectors.S routes the FP-access trap here. The SMP board keeps CPACR_EL1.FPEN open (no lazy switching yet,
   and the kernel is -mgeneral-regs-only), so a trap means FPEN was closed by mistake: reopen it. */
extern "C" void fpu_trap(void)
	{
	TUint64 v = 3u << 20;
	__asm__ __volatile__("msr cpacr_el1, %0; isb" : : "r"(v));
	}
