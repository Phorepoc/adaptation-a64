// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_dispglue.cpp -- the display stack of os/src/phorepoc-arm/a64 (a64_display.cpp, a64fb.cpp, a64_bars.cpp,
// power/a64_pwrres.cpp, input/a64touch.cpp, the NuttX DE2 / TCON0 / DSI C) on the arm64 kernel: what those drivers
// expect from the 32-bit kernel image (its ekseam console, the CPU busy sampler, the DSA chunk), the power HAL, the
// battery poll for the status strip, and the two adaptation-arm64 hooks that start them:
//   Arm64StartDisplay   (xa_variant.cpp, extension init 1) the I/O and PMIC maps, then Syborg's framebuffer driver
//                       on a64fb.cpp's register model (InitExtension_a64fb: its enable write starts the panel), the
//                       generic RDisplayChannel LDD (CreateLogicalDevice_disp)
//   Arm64StartInput     (am_media.cpp, after the display) the touch panel (a64touch.cpp: the mouse HAL + its poll)
// The board.env fragment beside it builds these with renamed entry points. Battery thresholds as the 32-bit board's
// a64_glue.cpp.
// Provenance: basis: a64_glue.cpp (the 32-bit A64 board: A64BatteryRefresh, DA64PowerHal, MonCpuTime / A64CpuBusy);
//   the extern declarations of a64_display.cpp / a64_bars.cpp / a64touch.cpp. derived: new code (Phorepoc).
#include <kernel/kernel.h>
#include <kernel/kpower.h>
#include <videodriver.h>
#include <platform.h>
#include <nk_priv.h>
#include "syborg_priv.h"		// KHwBaseCcuPio (the arm64 I/O bases, virt/specific/syborg.h)
#include "a64_board_config.h"	// the board's pins (the vibrator)
#include "phhal.h"				// the Phorepoc power HAL functions (core os/src/phorepoc/inc)

extern "C" TInt A64PmicChargeSetup();			// display/a64_display.cpp (the AXP803)
extern "C" TInt A64PmicChargeAssert();
extern "C" TInt A64ThsInit();					// power/a64_ths.cpp
extern "C" TBool A64ThsTick();

// the 32-bit board's console contract: raw text, a line ends at the caller's newline (the drivers build one line out
// of several puts / puthex calls). Until 2026-12-01 these went through Kern::Printf, which ends every call with a newline:
// one line per fragment on arm64. aboot.cpp's kputs = the raw console under the print lock.
extern "C" void kputs(const char* s);
extern "C" void ekseam_puts(const char* s) { kputs(s); }
extern "C" void ekseam_puthex(unsigned v)
	{
	// as ekern_seam.cpp: "0x" + 8 digits + the line end (each hex value closes its line)
	char b[12];
	b[0] = '0'; b[1] = 'x';
	for (TInt i = 0; i < 8; ++i)
		b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
	b[10] = 10; b[11] = 0;
	kputs(b);
	}
// The CPU frequency governor (power/a64_cpufreq.cpp, power plan P3, as the 32-bit board). Its core control retires idle
// cores through the SMP idle handler (a64_idle64.cpp, P5: tick suppression; it refuses retirement for now).
extern "C" TInt A64CpuFreqInit();
extern "C" TInt A64CpuGovernorStart();
// (ekseam_dsa_backing_phys + ekseam_display_memory_handle: tools/kernel/ekern_dsa_glue.cpp, linked by board.env as on 32-bit)
extern "C" TInt A64IdleStart();

extern "C" TInt A64IoMap();
extern "C" TInt A64PmicMap();
extern "C" void A64DisplayStart();
extern "C" void ekseam_load_input_drivers();
TInt InitExtension_a64fb() __attribute__((weak));
DLogicalDevice* CreateLogicalDevice_disp() __attribute__((weak));

// The battery as the 32-bit board keeps it (a64_glue.cpp): the newest AXP803 read (A64PmicReadBatt's six values) and
// its thresholds
static TInt BattLast[6];
const TInt KBattBootMv = 3450, KBattOffMv = 3300;
static TBool BattCharging(const TInt* b) { return (b[1] & 0x40) || b[4] > 0; }
static TBool BattChargeFlowing(const TInt* b) { return b[4] > 0; }

// The UI hang guard's inputs (a64_glue.cpp's UiGuardPing / UiBootGuardS): the HWRM power-state plug-in pings every 10 s
// while WSERV and the home screen exist; the trial watchdog (a64_aboot.h, BoardTickLate) notes when the count moves
extern "C" void A64AbCommit();
extern "C" { volatile TUint32 gA64UiPings; volatile TUint32 gA64UiBootGuardS = 180; }

// the vibration motor's switch pin (the board's a64_board_config.h), active high, as a64_glue.cpp's A64Vibra
static void A64Vibra(TBool aOn)
	{
	volatile TUint32* port = (volatile TUint32*)(KHwBaseCcuPio + 0x800 + A64_VIBRA_PORT * 0x24);
	const TUint sh = (A64_VIBRA_PIN % 8) * 4;
	const TInt irq = NKern::DisableAllInterrupts();
	port[A64_VIBRA_PIN / 8] = (port[A64_VIBRA_PIN / 8] & ~(0xFu << sh)) | (1u << sh);
	port[0x10 / 4] = aOn ? (port[0x10 / 4] | (1u << A64_VIBRA_PIN)) : (port[0x10 / 4] & ~(1u << A64_VIBRA_PIN));
	NKern::RestoreInterrupts(irq);
	}

extern "C" TBool A64WlanEnsureProbed(TInt aTimeoutMs) __attribute__((weak));	// wlan/a64wlan.cpp (WiFi builds)
extern "C" void a64wlan_mac_addr(unsigned char out[6]) __attribute__((weak));

// The power HAL, the 32-bit board's DA64PowerHal function for function. Once a power controller registers, the
// kernel's power HAL group is the power manager's, which hands every call to a registered DPowerHal and answers
// KErrNotSupported without one -- UserSvr::TestBootSequence() takes that as TRUE and EWSRV never starts the shell.
class DArm64PowerHal : public DPowerHal
	{
public:
	TInt PowerHalFunction(TInt aFunction, TAny* a1, TAny* /*a2*/)
		{
		if (aFunction == EPowerHalTestBootSequence)
			return 0;
		if (aFunction == EPowerHalSupplyInfo)
			{
			const TInt mv = BattLast[2];
			TSupplyInfoV1 info;
			memclr(&info, sizeof(info));
			info.iMainBatteryStatus = mv <= 0 ? EGood : mv < KBattOffMv ? EZero : mv < KBattBootMv ? EVeryLow
				: mv < 3650 ? ELow : EGood;
			info.iMainBatteryMilliVolts = mv > 0 ? mv : 3700;
			info.iMainBatteryMaxMilliVolts = 4200;
			info.iBackupBatteryStatus = EGood;
			info.iBackupBatteryMilliVolts = 3000;
			info.iBackupBatteryMaxMilliVolts = 3000;
			info.iExternalPowerPresent = BattCharging(BattLast);
			Kern::InfoCopy(*(TDes8*)a1, TPtrC8((const TUint8*)&info, sizeof(info)));
			return KErrNone;
			}
		if (aFunction == EPhHalPowerWlanMac)
			{	// the chip's MAC (its efuse, read by the rtw88 probe) for wlanhwinit.dll; probed now if it is not yet
			if (!&A64WlanEnsureProbed || !&a64wlan_mac_addr)
				return KErrNotSupported;
			if (!A64WlanEnsureProbed(20000))
				return KErrNotReady;
			TUint8 mac[6];
			a64wlan_mac_addr(mac);
			Kern::InfoCopy(*(TDes8*)a1, TPtrC8(mac, 6));
			return KErrNone;
			}
		if (aFunction == EPhHalPowerVibra)
			{
			A64Vibra((TLinAddr)a1 != 0);
			return KErrNone;
			}
		if (aFunction == EPhHalPowerGuardPing)
			{
			if (__atomic_add_fetch(&gA64UiPings, 1, __ATOMIC_RELAXED) == 1)
				A64AbCommit();		// the first "UI up" = a good boot (a64_phlinkglue.cpp: an A/B trial becomes active)
			return KErrNone;
			}
		if (aFunction == EPhHalPowerGuardTimeout)
			{	// the developer menu's boot-guard timeout in seconds, 30..3600
			const TInt secs = (TInt)(TLinAddr)a1;
			if (secs < 30 || secs > 3600)
				return KErrArgument;
			gA64UiBootGuardS = (TUint32)secs;
			return KErrNone;
			}
		if (aFunction == EPhHalPowerBattery)
			{	// HWRM's power-state plug-in: [0] fuel %, [1] charging, [2] mV, [3] VBUS/ACIN present
			TInt out[4] = { BattLast[3], BattChargeFlowing(BattLast), BattLast[2], (BattLast[0] & 0xA0) != 0 };
			if (BattLast[2] <= 0)
				return KErrNotReady;
			Kern::InfoCopy(*(TDes8*)a1, TPtrC8((const TUint8*)out, sizeof(out)));
			return KErrNone;
			}
		return KErrNotSupported;
		}
	};

// The battery for the status strip: a64_glue.cpp's A64BatteryRefresh every 5 s on a DFC thread of its own (the
// AXP803 reader is a64_display.cpp's), with its low-battery guard: two reads in a row under KBattOffMv with nothing
// going in = switch off (the AXP803 still charges while off), rather than a flat cell browning out in a reset loop.
extern "C" TInt A64PmicReadBatt(TInt* aB);
extern "C" void A64StatusBattery(TInt aPct, TBool aCharging, TInt aMv);
extern "C" TInt A64PmicPowerOff();
static TDfcQue* BattQ;
static TDfc* BattDfc;
static NTimer* BattTimer;
static void BattPowerOff(const char* aWhy)
	{
	Kern::Printf("[batt64] POWER OFF: %s", aWhy);
	const TInt rp = A64PmicPowerOff();
	Kern::Printf("[batt64] power-off FAILED r %d", rp);
	}
// every 5 s, as the 32-bit board's A64BatteryTick: the thermal check, the charger re-assert (BC detection at plug-in
// resets the input limit), the battery read with its low-battery guard
static void BattRun(TAny*)
	{
	static TInt n, low, lastInput = -1;
	if (n == 0)
		{
		const TInt rc = A64PmicChargeSetup();
		const TInt ri = A64PmicChargeAssert();		// + the TS pin (temperature gate off) and the input limit
		const TInt rt = A64ThsInit();
		Kern::Printf("[batt64] charger setup r %d, input REG84/2F/35/30 at boot %08x, thermal init r %d", rc, ri, rt);
		}
	else
		{
		if (A64ThsTick())							// 110 C twice in a row
			BattPowerOff("thermal critical, >= 110 C");
		const TInt in = A64PmicChargeAssert();
		if (in >= 0 && lastInput >= 0 && (in & 3) != (lastInput & 3))
			Kern::Printf("[batt64] input changed %08x -> %08x", lastInput, in);
		if (in >= 0)
			lastInput = in;
		}
	TInt b[6];
	const TInt r = A64PmicReadBatt(b);
	if (r == KErrNone)
		{
		memcpy(BattLast, b, sizeof(b));
		A64StatusBattery(b[3], BattChargeFlowing(b), b[2]);	// fuel %, charge current flowing, mV
		}
	if (n++ == 0)
		Kern::Printf("[batt64] first read r %d: %d mV, %d %%, charge %d mA", r, b[2], b[3], b[4]);
	low = (r == KErrNone && b[2] > 0 && b[2] < KBattOffMv && !BattCharging(b)) ? low + 1 : 0;
	if (low >= 2)
		BattPowerOff("battery critical, not charging");
	BattTimer->OneShot(NKern::TimerTicks(5000));
	}
static void BattTick(TAny*) { BattDfc->Add(); }
// a fresh reading now, for the power-path sampler (power/a64_powerkey.cpp) when the cable comes or goes: the status
// strip follows the cable at once, as a64_glue.cpp's A64BatteryRefresh
extern "C" void A64BatteryRefresh()
	{
	TInt b[6];
	if (A64PmicReadBatt(b) != KErrNone)
		return;
	memcpy(BattLast, b, sizeof(b));
	A64StatusBattery(b[3], BattChargeFlowing(b), b[2]);
	}
extern "C" void A64PowerKeyStart();				// power/a64_powerkey.cpp: the power key + the power-path trace
static void BattStart()
	{
	_LIT(KBattQ, "A64Batt");
	NKern::ThreadEnterCS();
	if (!BattQ && Kern::DfcQCreate(BattQ, 24, &KBattQ) == KErrNone)
		{
		BattDfc = new TDfc(BattRun, NULL, BattQ, 0);
		BattTimer = new NTimer(BattTick, NULL);
		}
	NKern::ThreadLeaveCS();
	if (BattDfc && BattTimer)
		BattTimer->OneShot(NKern::TimerTicks(1000));
	}

extern "C" volatile TUint64 gA64FbVa;		// a64_aboot.h
extern "C" volatile TUint32 gA64FbW, gA64FbH, gA64FbPitch;

void Arm64StartDisplay()
	{
	BattStart();
	NKern::ThreadEnterCS();
	DArm64PowerHal* hal = new DArm64PowerHal;
	if (hal)
		hal->Register();
	NKern::ThreadLeaveCS();
	Kern::Printf("[disp64] power HAL %s; TestBootSequence -> %d", hal ? "registered" : "NOT registered",
		Kern::HalFunction(EHalGroupPower, EPowerHalTestBootSequence, NULL, NULL));
	const TInt ri = A64IoMap();
	const TInt rp = A64PmicMap();
	Kern::Printf("[disp64] io map %d pmic map %d -> display bring-up", ri, rp);
	if (rp == KErrNone)
		{
		A64PowerKeyStart();			// (as the 32-bit board starts it with its SD timer, after the PMIC map)
		const TInt rf = A64CpuFreqInit();		// the OPP driver (no change at boot: U-Boot's frequency stays)
		const TInt rg = A64CpuGovernorStart();	// the load-monitor governor
		Kern::Printf("[disp64] cpufreq init r %d, governor r %d", rf, rg);
		A64IdleStart();							// the SMP idle handler (tick suppression), as the 32-bit board
		}
	if (!&InitExtension_a64fb)
		{
		A64DisplayStart();		// the panel alone, no framebuffer driver
		return;
		}
	const TInt rf = InitExtension_a64fb();
	TVideoInfoV01Buf vb;
	const TInt rm = Kern::HalFunction(EHalGroupDisplay, EDisplayHalCurrentModeInfo, &vb, NULL);
	Kern::Printf("[disp64] svpframebuffer InitExtension -> %d; mode info r %d: video %x offset %x line %x size %dx%d bpp %d",
		rf, rm, vb().iVideoAddress, vb().iOffsetToFirstPixel, vb().iOffsetBetweenLines,
		vb().iSizeInPixels.iWidth, vb().iSizeInPixels.iHeight, vb().iBitsPerPixel);
	// the tick's screen dumps into the SD log (a64_aboot.h A64FbDump) read the frame buffer through the driver's own
	// kernel mapping: the screen info's iScreenAddress (a pointer, the chunk's linear address). TVideoInfoV01's
	// iVideoAddress is a TInt -- under LP64 it holds only the low 32 bits, sign-extended (the dump at 30 s aborted
	// on FAR 0xFFFFFFFF9A800000)
	TPckgBuf<TScreenInfoV01> si;
	const TInt rs = Kern::HalFunction(EHalGroupDisplay, EDisplayHalScreenInfo, &si, NULL);
	if (rm == KErrNone && rs == KErrNone && si().iScreenAddressValid && vb().iBitsPerPixel == 32)
		{
		gA64FbPitch = vb().iOffsetBetweenLines; gA64FbW = vb().iSizeInPixels.iWidth; gA64FbH = vb().iSizeInPixels.iHeight;
		gA64FbVa = (TUint64)(TLinAddr)si().iScreenAddress + (TUint64)(TUint32)vb().iOffsetToFirstPixel;
		Kern::Printf("[disp64] screen dumps from %lx (pitch %d)", (TUint64)gA64FbVa, (TInt)gA64FbPitch);
		}
	if (&CreateLogicalDevice_disp)
		{
		NKern::ThreadEnterCS();
		const TInt rl = Kern::InstallLogicalDevice(CreateLogicalDevice_disp());
		NKern::ThreadLeaveCS();
		Kern::Printf("[disp64] RDisplayChannel LDD -> %d", rl);
		}
	}

extern "C" void A64PhLinkStartAll() __attribute__((weak));	// a64_phlinkglue.cpp (A64_USB=1)
extern "C" void A64DriversStart();							// a64_drivers.cpp
void Arm64StartInput()
	{
	ekseam_load_input_drivers();		// the touch panel (input/a64touch.cpp)
	if (&A64PhLinkStartAll)
		A64PhLinkStartAll();			// the USB debug link (and the USB host)
	A64DriversStart();					// sound, pipe, keys, serial: the 32-bit start list's order
	}

// per-core busy % for the status strip (a64_bars.cpp's 1 s sampler): a64_glue.cpp's MonCpuTime + A64CpuBusy (the
// idle thread's CPU time against the timestamp)
static TUint64 CpuTime(NThread* aT, TUint64 aNow)
	{
	TUint64 t = aT->iTotalCpuTime.i64;
	// the stretch since the core last rescheduled (what UpdateThreadTimes banks against): a thread's own
	// iLastStartTime is never written, see a64_glue.cpp MonCpuTime
	for (TInt c = 0; c < NKern::NumberOfCpus() && c < KMaxCpus; ++c)
		if (TheSubSchedulers[c].iCurrentThread == aT)
			{
			const TUint64 last = TheSubSchedulers[c].iLastTimestamp.i64;
			if (aNow > last)
				t += aNow - last;
			}
	return t;
	}
extern "C" TInt A64CpuBusy(TUint64* aLastNow, TUint64* aLastIdle, TUint* aBusy, TInt aMax)
	{
	const TUint64 now = NKern::Timestamp();
	const TInt n = NKern::NumberOfCpus() < aMax ? NKern::NumberOfCpus() : aMax;
	for (TInt c = 0; c < n && c < KMaxCpus; ++c)
		{
		NThread* idle = TheSubSchedulers[c].iInitialThread;
		const TUint64 t = idle ? CpuTime(idle, now) : 0;
		aBusy[c] = 0;
		if (*aLastNow && now > *aLastNow)
			{
			const TUint64 di = t - aLastIdle[c], dn = now - *aLastNow;
			aBusy[c] = di >= dn ? 0 : (TUint)(100 - (di * 100) / dn);
			}
		aLastIdle[c] = t;
		}
	*aLastNow = now;
	return n;
	}
