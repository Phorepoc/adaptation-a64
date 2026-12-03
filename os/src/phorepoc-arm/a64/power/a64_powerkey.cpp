// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_powerkey.cpp -- the A64 power key and the power-path trace, every 50 ms on DFC queue 0, for both kernels (the
// 32-bit board's a64_glue.cpp and the arm64 kernel's a64_dispglue.cpp call A64PowerKeyStart). The board provides
// A64BatteryRefresh (a fresh battery reading for the status strip), ekseam_puts / ekseam_puthex and
// A64CpuInputBoost; a64_display.cpp the AXP803 reads.
// Provenance: moved unchanged from a64_glue.cpp (2026-12-01), plus A64PowerKeyStart. derived: new code (Phorepoc).
#include <kernel/kernel.h>
#include <kernel/kern_priv.h>
#include <e32keys.h>

extern "C" void ekseam_puts(const char* s);
extern "C" void ekseam_puthex(unsigned v);
extern "C" void A64CpuInputBoost();
extern "C" void A64BatteryRefresh();

// THE POWER KEY (2026-10-08): every 50 ms a DFC asks the AXP803 for latched PEK edges (a64_display.cpp
// A64PmicKeyPoll) and posts them as EStdKeyDevice2 -- the power key, as the x86 board's F9 and virtinput -- for
// SysAp: a short press = the power menu (lock, profiles), a long press = off.
extern "C" TInt A64PmicKeyPoll();
static void PowerKeyDfcFn(TAny*);
static TDfc* PowerKeyDfc;
static void PowerKeyTimerFn(TAny*) { if (PowerKeyDfc) PowerKeyDfc->Add(); }
static NTimer PowerKeyTimer(PowerKeyTimerFn, 0);
static void PowerKeyEvent(TBool aDown)
	{
	static TBool down;
	if (aDown == down)
		return;
	down = aDown;
	TRawEvent ev;
	ev.Set(aDown ? TRawEvent::EKeyDown : TRawEvent::EKeyUp, EStdKeyDevice2, 0);
	A64CpuInputBoost();
	Kern::AddEvent(ev);
	ekseam_puts(aDown ? "[EKERN][key] power down\n" : "[EKERN][key] power up\n");
	}
// The press edge (0x20) = down, the release edge (0x40) = up -- the key is down exactly as long as it is held, so the
// window server's key repeat lets SysAp time a long press; a key never stays down past 12 s on its own.
static TInt PowerKeyHeld;		// polls since the press; < 0 = a long press (polls left)
static TInt PowerKeyUpIn;		// polls until the pending release is posted (0 = none)
// POWER PATH TRACE (2026-11-18): every 200 ms (from the power-key poll) one AXP803 snapshot (a64_display.cpp
// A64PmicPowerSnap: input status, input limit, VBUS volts/amps, IRQ1..4, battery). The last 16 samples are kept; any
// change of the power input, an ACIN/VBUS IRQ, an input-limit reset, a VBUS under 4.5 V or a discharge step of 250 mA
// prints the ring (the lead-up) and the next 4 s of samples; otherwise one sample every 2 s. A user-side request
// (A64PowerTraceBurst, the modem unit's RTS: pheltsy asks on a registration change or a RING) prints 8 s of samples.
// A change of the power input also tells the USB device controller (A64UsbccVbus): cable out = off the bus, back = a
// controller reset and a new attach.
extern "C" TInt A64PmicPowerSnap(TInt* aOut);
extern "C" void A64PmicBcRedetect();
extern "C" void A64UsbccVbus(TBool aPresent) __attribute__((weak));
static volatile TInt PsBurst;
extern "C" void A64PowerTraceBurst() { PsBurst = 40; }
static TInt PsRing[16][13];
static TInt PsFill, PsHead;
static void PsPrint(const char* aTag, const TInt* v)
	{
	ekseam_puts("[EKERN][vbus] "); ekseam_puts(aTag); ekseam_puts(" tick="); ekseam_puthex((unsigned)NKern::TickCount());
	ekseam_puts("[EKERN][vbus]   reg00/01/30/35="); ekseam_puthex((unsigned)(((v[0] & 0xFF) << 24) | ((v[1] & 0xFF) << 16) | ((v[2] & 0xFF) << 8) | (v[3] & 0xFF)));
	ekseam_puts("[EKERN][vbus]   reg2f/irq1/2/3="); ekseam_puthex((unsigned)(((v[4] & 0xFF) << 24) | ((v[5] & 0xFF) << 16) | ((v[6] & 0xFF) << 8) | (v[7] & 0xFF)));
	ekseam_puts("[EKERN][vbus]   vbusV/vbusI raw="); ekseam_puthex((unsigned)(((v[9] & 0xFFF) << 16) | (v[10] & 0xFFF)));
	ekseam_puts("[EKERN][vbus]   dis mA/bat mV raw="); ekseam_puthex((unsigned)(((v[11] & 0xFFF) << 16) | (v[12] & 0xFFF)));
	}
static void PowerSample()
	{
	static TInt n, vbus = -1, lastLim = -1, lastDis = -1, lastBeat;
	if (++n % 4)
		return;
	TInt s[13];
	if (A64PmicPowerSnap(s) != KErrNone)
		return;
	memcpy(PsRing[PsHead], s, sizeof(s));
	PsHead = (PsHead + 1) & 15;
	if (PsFill < 16) ++PsFill;
	const TBool present = (s[0] & 0xF0) != 0;
	TBool trig = EFalse;
	// The input is acted on only once it has been stable: gone for 5 samples (1 s), back for 10 (2 s). A supply that flickers
	// (the modem's GSM bursts on a weak port, boot 2790: ~100 ms cycles) must not reset the USB core each time; the trace
	// still prints every change below.
	static TInt acted = -1, seen = -1, stable, fastLeft;
	if (present != (seen != 0))
		{
		seen = present ? 1 : 0;
		stable = 0;
		trig = ETrue;
		// The battery reading the user sees (HWRM's charging indicator, the status bar) follows the cable at once, not with
		// the USB debounce below and not with the 5/30 s battery tick: refresh now and for the next 4 samples (~3 s), while
		// the charge current settles after REG00 flips.
		fastLeft = 5;
		}
	else
		++stable;
	if (fastLeft > 0)
		{
		--fastLeft;
		A64BatteryRefresh();
		}
	if (acted < 0)
		acted = seen;							// the state at start-up: nothing to do
	else if (seen != acted && stable >= (seen ? 10 : 5))
		{
		acted = seen;
		A64PmicBcRedetect();					// Linux: re-arm the BC1.2 detection when VBUS comes or goes
		if (A64UsbccVbus)
			A64UsbccVbus(seen != 0);
		}
	vbus = present ? 1 : 0;
	const TInt lim = (s[3] >> 4) & 0xF;
	if (lastLim >= 0 && lim != lastLim) trig = ETrue;
	lastLim = lim;
	if ((s[5] | s[6] | s[7] | s[8]) & 0x7E) trig = ETrue;
	if (present && s[9] > 0 && s[9] < 2650) trig = ETrue;		// VBUS < 4.5 V
	if (lastDis >= 0 && s[11] >= 0 && (s[11] - lastDis > 250 || lastDis - s[11] > 250)) trig = ETrue;
	lastDis = s[11];
	if (trig && PsBurst < 20)
		{
		for (TInt i = 0; i < PsFill - 1; ++i)					// the lead-up, oldest first (the newest is printed below)
			PsPrint("before", PsRing[(PsHead + 16 - PsFill + i) & 15]);
		PsBurst = 20;
		PsPrint("EVENT", s);
		return;
		}
	if (PsBurst > 0)
		{
		--PsBurst;
		PsPrint("burst", s);
		return;
		}
	if (++lastBeat >= 10)
		{
		lastBeat = 0;
		PsPrint("beat", s);
		}
	}

static void PowerKeyDfcFn(TAny*)
	{
	PowerSample();
	const TInt s = A64PmicKeyPoll();
	if (s > 0)
		{
		ekseam_puts("[EKERN][key] pek bits="); ekseam_puthex((unsigned)s); ekseam_puts("\n");
		// The edges, measured on the phone (boot 468, a held key): bit 5 (0x20) arrives AT THE PRESS, bit 3 (0x08, the
		// PMIC's long-press flag) ~1.5 s later, bit 6 (0x40) AT THE RELEASE -- the PEK pin is active low (the press is its
		// falling edge). Until 2026-10-15 they were read the other way round: a held key went "down" only at the long
		// flag and the menu came at the release. Now: 0x20 = down, 0x40 = up (a tap seen in one poll is held 3 polls =
		// 150 ms: a zero-length key reached no handler); SysAp times the hold itself (2 s menu, 5 s off -- its delta).
		if (s & 0x20)
			{
			PowerKeyEvent(ETrue);
			PowerKeyHeld = 0;
			PowerKeyUpIn = 0;
			}
		if (s & 0x40)
			PowerKeyUpIn = (s & 0x20) ? 3 : 1;
		}
	if (PowerKeyUpIn > 0 && --PowerKeyUpIn == 0)
		PowerKeyEvent(EFalse);
	else if (PowerKeyUpIn == 0 && ++PowerKeyHeld == 240)
		PowerKeyEvent(EFalse);				// safety: no release in 12 s (the PMIC's own 10 s power-off stays untouched)
	PowerKeyTimer.OneShot(NKern::TimerTicks(50));
	}

// started by the board (a64_glue.cpp A64StartSdTimer, a64_dispglue.cpp Arm64StartDisplay): thread context
extern "C" void A64PowerKeyStart()
	{
	if (PowerKeyDfc)
		return;
	NKern::ThreadEnterCS();
	PowerKeyDfc = new TDfc(PowerKeyDfcFn, 0, Kern::DfcQue0(), 4);
	NKern::ThreadLeaveCS();
	if (PowerKeyDfc)
		PowerKeyTimer.OneShot(NKern::TimerTicks(50));
	}
