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

extern "C" void ekseam_puts(const char* s) { Kern::Printf("%s", s); }
extern "C" void ekseam_puthex(unsigned v) { Kern::Printf("%08x", v); }
extern "C" void A64CpuInputBoost() { }			// no CPU frequency governor on this kernel yet (power/a64_cpufreq.cpp)
extern "C" { TPhysAddr ekseam_dsa_backing_phys = 0; }	// no NGA direct-screen-access chunk yet

extern "C" TInt A64IoMap();
extern "C" TInt A64PmicMap();
extern "C" void A64DisplayStart();
extern "C" void ekseam_load_input_drivers();
TInt InitExtension_a64fb() __attribute__((weak));
DLogicalDevice* CreateLogicalDevice_disp() __attribute__((weak));

// The power HAL. Once a power controller registers, the kernel's power HAL group is the power manager's, which hands
// every call to a registered DPowerHal and answers KErrNotSupported without one -- UserSvr::TestBootSequence() takes
// that as TRUE and EWSRV never starts the shell. This answers as the kernel's default HAL does (sinit.cpp), as the
// 32-bit board's DA64PowerHal does, until this kernel has the battery monitor.
class DArm64PowerHal : public DPowerHal
	{
public:
	TInt PowerHalFunction(TInt aFunction, TAny* a1, TAny* /*a2*/)
		{
		if (aFunction == EPowerHalTestBootSequence)
			return 0;
		if (aFunction == EPowerHalSupplyInfo)
			{
			TSupplyInfoV1 info;
			memclr(&info, sizeof(info));
			info.iMainBatteryStatus = EGood;
			info.iMainBatteryMilliVolts = 3700;
			info.iMainBatteryMaxMilliVolts = 4200;
			info.iBackupBatteryStatus = EGood;
			info.iBackupBatteryMilliVolts = 3000;
			info.iBackupBatteryMaxMilliVolts = 3000;
			info.iExternalPowerPresent = ETrue;
			Kern::InfoCopy(*(TDes8*)a1, TPtrC8((const TUint8*)&info, sizeof(info)));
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
static void BattRun(TAny*)
	{
	static TInt n, low;
	TInt b[6];
	const TInt r = A64PmicReadBatt(b);
	if (r == KErrNone)
		A64StatusBattery(b[3], b[4] > 0, b[2]);		// fuel %, charge current flowing, mV
	if (n++ == 0)
		Kern::Printf("[batt64] first read r %d: %d mV, %d %%, charge %d mA", r, b[2], b[3], b[4]);
	const TInt KBattOffMv = 3300;
	const TBool charging = (b[1] & 0x40) || b[4] > 0;
	low = (r == KErrNone && b[2] > 0 && b[2] < KBattOffMv && !charging) ? low + 1 : 0;
	if (low >= 2)
		{
		Kern::Printf("[batt64] POWER OFF: battery critical (%d mV), not charging", b[2]);
		const TInt rp = A64PmicPowerOff();
		Kern::Printf("[batt64] power-off FAILED r %d", rp);
		}
	BattTimer->OneShot(NKern::TimerTicks(5000));
	}
static void BattTick(TAny*) { BattDfc->Add(); }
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
	for (TInt c = 0; c < NKern::NumberOfCpus() && c < KMaxCpus; ++c)
		if (TheSubSchedulers[c].iCurrentThread == aT && aNow > aT->iLastStartTime.i64)
			t += aNow - aT->iLastStartTime.i64;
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
