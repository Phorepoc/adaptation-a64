// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_idle64.cpp -- power plan P5 on the arm64 kernel: idle tick suppression (ITS) on the 2010 SMP idle framework
// (drivers/power/smppower: DSMPIdleHandler + TIdleSupport; kernel-lp64 carries their LP64 fixes, adaptation-arm64
// drivers/smppower/idlehelper_gicv2.cpp their AArch64 half), as the 32-bit board's power/a64_idle.cpp part 1.
//
// Once every engaged core is idle, the last one asks NTimerQ::IdleTime() how many ticks are empty (GetLowPowerMode).
// The tick is CPU 0's generic PHYSICAL timer (aboot.cpp: CVAL += TheTickReload each ms, from CVAL itself, so a moved
// compare value keeps its phase); the APs run only their 100 ms watch tick. CPU 0 (EnterLowPowerMode) moves its
// compare value to the tick that has work, then every core does WFI. After the wake-up (PostWakeup, before any core
// leaves the handler) CPU 0 counts the whole ticks that went by, NTimerQ::Advance()s the queue by them and puts CVAL
// back on the 1 ms phase. CNTPCT never stops.
//
// Core retirement (the 32-bit part 2) needs an AArch64 save/resume path through PSCI CPU_ON; until then an ERetire
// request is refused (the core simply stays), as the 32-bit handler refuses CPU 0.
// Provenance: basis: adaptation-a64 os/src/phorepoc-arm/a64/power/a64_idle.cpp (the ITS algorithm); the 2010
//   NaviEngine ne1_tb power.cpp (the DSMPIdleHandler model). derived: adapted to AArch64 system registers (Phorepoc).
#include <kernel/kernel.h>
#include <kernel/kern_priv.h>
#include <smppower/sample_idlehandler/smpidlehandler.h>

#ifdef __SMP__

extern "C" TUint32 TheTickReload;		// aboot.cpp Arm64_StartTick: CNTFRQ/1000, the 1 ms tick's compare increment

namespace
{
const TLinAddr KGicDistVa = 0xFFFFFF8001C81000ul;	// the GIC-400 at the board's I/O map (KBoardMaps: PA + KVA_OFF)
const TLinAddr KGicCpuVa  = 0xFFFFFF8001C82000ul;

const TInt KMinIdleTicks = 2;
const TInt KMaxIdleTicks = 2000;		// at most 2 s per sleep
TUint64 TooCloseToTick;					// 200 us in counter ticks

inline TUint64 CntPct() { TUint64 v; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(v) : : "memory"); return v; }
inline TUint64 CntpCval() { TUint64 v; __asm__ __volatile__("mrs %0, cntp_cval_el0" : "=r"(v)); return v; }
inline void SetCntpCval(TUint64 v) { __asm__ __volatile__("msr cntp_cval_el0, %0; isb" : : "r"(v) : "memory"); }
inline TUint64 CntpCtl() { TUint64 v; __asm__ __volatile__("mrs %0, cntp_ctl_el0" : "=r"(v)); return v; }

volatile TInt ItsTicks;					// set by GetLowPowerMode: ticks to skip (0 = plain WFI until the tick)
TBool ItsOn;							// CPU 0 moved CVAL for this sleep
TInt ItsN;
TUint64 ItsT0;
TUint32 ItsSleeps, ItsSkipped, ItsLate, Refusals;
TUint32 Rounds, NearTimer;				// global-idle rounds; of them, the next timer under KMinIdleTicks away
}
extern "C" TUint32 TheIdleForeignAcks;
// which timer keeps the next expiry under KMinIdleTicks: its callback, counted (4 slots + the rest)
const TInt KNearSlots = 16;
namespace { TLinAddr NearFn[KNearSlots]; TUint32 NearFnN[KNearSlots], NearFnOther, NearHolding, NearR0; }
static void NoteNearTimer(TInt aIdleTime)
	{
	NTimerQ& q = TheTimerQ;
	const TUint32 idx = (q.iMsCount + (TUint32)aIdleTime) & 31;
	NTimer* t = 0;
	if (q.iPresent & (1u << idx))
		{
		if (!q.iTickQ[idx].iIntQ.IsEmpty()) t = (NTimer*)q.iTickQ[idx].iIntQ.First();
		else if (!q.iTickQ[idx].iDfcQ.IsEmpty()) t = (NTimer*)q.iTickQ[idx].iDfcQ.First();
		}
	if (aIdleTime == 0) ++NearR0;
	if (!t) { ++NearHolding; return; }		// the holding/ordered queue's 16-tick sort, not a due timer
	const TLinAddr f = (TLinAddr)t->iFn;
	for (TInt i = 0; i < KNearSlots; ++i)
		{
		if (NearFn[i] == f) { ++NearFnN[i]; return; }
		if (!NearFn[i]) { NearFn[i] = f; NearFnN[i] = 1; return; }
		}
	++NearFnOther;
	}	// adaptation-arm64 idlehelper_gicv2.cpp: interrupts ClearIdleIPI put back

class DA64IdleHandler : public DSMPIdleHandler
	{
public:
	DA64IdleHandler() : DSMPIdleHandler() {}
protected:
	TBool DoEnterIdle(TInt aCpuMask, TInt aStage, volatile TAny* aU);
	TBool GetLowPowerMode(TInt aIdleTime, TInt& aLowPowerMode);
	TBool EnterLowPowerMode(TInt aMode, TInt aCpuMask, TBool aLastCpu);
	void PostWakeup(TInt aCpuMask, TBool aLastCpu);
	};

static DA64IdleHandler* TheHandler;

TBool DA64IdleHandler::GetLowPowerMode(TInt aIdleTime, TInt& aLowPowerMode)
	{
	// the last core to go idle, interrupts off, everyone else waiting: aIdleTime = empty ticks ahead
	aLowPowerMode = 0;
	++Rounds;
	if (aIdleTime < KMinIdleTicks)
		{
		++NearTimer;
		NoteNearTimer(aIdleTime);
		}
#ifdef A64_NO_ITS
	ItsTicks = 0;
#else
	ItsTicks = aIdleTime < KMinIdleTicks ? 0 : (aIdleTime > KMaxIdleTicks ? KMaxIdleTicks : aIdleTime);
#endif
	return ETrue;			// always wait (a nearby tick wakes us in <= 1 ms)
	}

TBool DA64IdleHandler::EnterLowPowerMode(TInt /*aMode*/, TInt aCpuMask, TBool /*aLastCpu*/)
	{
	// every engaged core after the sync point; CPU 0 (the tick's owner) moves its own compare value first
	if ((aCpuMask & 1) && ItsTicks > 0)
		{
		const TUint64 t0 = CntpCval();		// the next tick's deadline
		const TUint64 now = CntPct();
		if ((CntpCtl() & 3) == 1 && t0 > now + TooCloseToTick)
			{
			ItsN = ItsTicks;
			ItsT0 = t0;
			SetCntpCval(t0 + (TUint64)ItsN * TheTickReload);
			ItsOn = ETrue;
			}
		}
	TIdleSupport::DoWFI();
	return ETrue;			// rouse the others after the wake-up (every core leaves together)
	}

void DA64IdleHandler::PostWakeup(TInt aCpuMask, TBool /*aLastCpu*/)
	{
	// still inside the idle handler (interrupts off); no core leaves before CPU 0 has been here
	if ((aCpuMask & 1) && ItsOn)
		{
		ItsOn = EFalse;
		const TUint64 now = CntPct();
		TInt s = 0;
		if (now >= ItsT0)
			{
			const TUint64 q = (now - ItsT0) / TheTickReload + 1;		// tick boundaries passed since T0
			s = q > (TUint64)ItsN ? ItsN : (TInt)q;
			}
		SetCntpCval(ItsT0 + (TUint64)s * TheTickReload);			// back on the 1 ms phase
		if (s > 0)
			NTimerQ::Advance(s);
		++ItsSleeps;
		ItsSkipped += (TUint32)s;
		if (now >= ItsT0 + (TUint64)ItsN * TheTickReload)
			++ItsLate;
		}
	}

TBool DA64IdleHandler::DoEnterIdle(TInt /*aCpuMask*/, TInt aStage, volatile TAny* /*aU*/)
	{
	if (aStage & SCpuIdleHandler::ERetire)
		{
		++Refusals;			// no AArch64 core power-down yet: the core stays engaged (the kernel's core control backs off)
		return EFalse;
		}
	return ETrue;
	}

extern "C" TInt A64IdleStart()
	{
#ifdef A64_NO_IDLEHANDLER
	return KErrNone;
#else
	TUint64 frq; __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(frq));
	TooCloseToTick = frq / 5000;
	TInt r = KErrNone;
	NKern::ThreadEnterCS();
	TheHandler = new DA64IdleHandler;
	if (TheHandler)
		TheHandler->Initialise(KGicDistVa, KGicCpuVa);	// binds the handler (NKern::CpuIdleHandler)
	else
		r = KErrNoMemory;
	NKern::ThreadLeaveCS();
	Kern::Printf("[EKERN][power] idle handler (tick suppression %s, core retirement off) r=%d",
#ifndef A64_NO_ITS
		"on",
#else
		"off",
#endif
		r);
	return r;
#endif
	}

// the 30 s line (power/a64_cpufreq.cpp governor summary)
extern "C" void A64IdleReport()
	{
	Kern::Printf("[EKERN][power] idle: rounds=%u near-timer=%u its sleeps=%u ticks skipped=%u late=%u ipi put back=%u"
		" retire refused=%u", Rounds, NearTimer, ItsSleeps, ItsSkipped, ItsLate, TheIdleForeignAcks, Refusals);
	Kern::Printf("[EKERN][power] near timers: due next tick %u, other %u, sort %u", NearR0, NearFnOther, NearHolding);
	extern TUint32 TheUsbShortRearms, TheUsbLongRearms; extern TLinAddr TheUsbShortFn[4]; extern TUint32 TheUsbShortFnN[4];
	Kern::Printf("[EKERN][power] usb tick: short %u long %u; short callouts %lx*%u %lx*%u %lx*%u %lx*%u",
		TheUsbShortRearms, TheUsbLongRearms, TheUsbShortFn[0], TheUsbShortFnN[0], TheUsbShortFn[1], TheUsbShortFnN[1],
		TheUsbShortFn[2], TheUsbShortFnN[2], TheUsbShortFn[3], TheUsbShortFnN[3]);
	for (TInt i = 0; i < KNearSlots && NearFn[i]; ++i)
		Kern::Printf("[EKERN][power]   near %lx*%u", NearFn[i], NearFnN[i]);
	}
extern "C" TInt A64CoreRetireRefusals() { return (TInt)Refusals; }
extern "C" TBool A64CoreRetireReady() { return EFalse; }

#endif
