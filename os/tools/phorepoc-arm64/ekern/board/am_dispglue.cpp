// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// am_dispglue.cpp -- P64-6: the seams the phone's display stack (adaptation-a64 a64/display/a64_display.cpp) expects
// from the 32-bit kernel image that the LP64 ekern does not have yet: the ekseam console, the soft-key bars (a64_bars.cpp,
// a later rung) and the touch poll rate (input/a64touch.cpp, a later rung).
// Provenance: our own (seam stubs; signatures from a64_display.cpp's extern declarations).
#include <kernel/kernel.h>
#include <videodriver.h>
#include <platform.h>

extern "C" void ekseam_puts(const char* s) { Kern::Printf("%s", s); }
extern "C" void ekseam_puthex(unsigned v) { Kern::Printf("%08x", v); }
// A64BarsStart: the real a64_bars.cpp (the status strip: clock, CPU, RAM; the soft-key bar)
extern "C" void A64CpuInputBoost() { }			// no CPU frequency governor yet (power/a64_cpufreq.cpp)

// the bring-up, as the 32-bit board does it (a64_glue.cpp: A64IoMap + A64PmicMap at variant init; a64fb.cpp then
// A64DisplayStart): xa_variant.cpp calls this at ExtensionInit1
extern "C" TInt A64IoMap();
extern "C" TInt A64PmicMap();
extern "C" void A64DisplayStart();
TInt InitExtension_a64fb() __attribute__((weak));
extern "C" void ekseam_load_input_drivers();
DLogicalDevice* CreateLogicalDevice_disp() __attribute__((weak));

// P64-7b (2026-11-25): the power HAL. Once a power controller registers, the kernel's power HAL group is the power
// manager's, which hands every call to a registered DPowerHal and answers KErrNotSupported (-5) without one --
// UserSvr::TestBootSequence() took that as TRUE and EWSRV never started ESHELL (a blue console, no shell). The
// 32-bit board hit the same on 2026-10-07 (a64_glue.cpp DA64PowerHal); this answers as the kernel's default HAL does
// (sinit.cpp), until the LP64 board has the battery monitor.
#include <kernel/kpower.h>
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

// The screen probe (2026-11-25, the user: never ask what the screen shows): 25 s after the display starts, the live
// scan-out picture (a64_display.cpp's capture accessor, what phlink's screenshot reads) as a 60 x 32 character map
// into the log -- ' ' = the background colour (the top-left pixel of the source), '#' = anything else -- plus the
// picture's size and background. A slot B image has no live screenshot; this is how it reports what it drew.
extern "C" TInt A64DisplayCaptureSource(TInt aWhich, TLinAddr* aLin, TInt* aW, TInt* aH);
static TDfcQue* ShotQ;
static TDfc* ShotDfc;
static NTimer* ShotTimer;
// one map of rows [aY0, aY1) of a picture: aCols x aRows cells, the background = the pixel at (1, aY0 + 1)
static void ShotMap(const char* aTag, const TUint32* aPx, TInt aW, TInt aPitch, TInt aY0, TInt aY1, TInt aCols, TInt aRows,
	TBool aAlpha = EFalse)
	{
	const TInt h = aY1 - aY0;
	TUint32 bg = aPx[(aY0 + 1) * aPitch + 1] & 0xFFFFFF;
	{	// the background = the most common colour of a 32 x 32 sample grid (a window frame at the corner is not it)
	TUint32 col[16]; TInt cnt[16]; TInt nc = 0;
	for (TInt sy = 0; sy < 32; ++sy)
		for (TInt sx = 0; sx < 32; ++sx)
			{
			const TUint32 v = aPx[(aY0 + (2 * sy + 1) * h / 64) * aPitch + (2 * sx + 1) * aW / 64] & 0xFFFFFF;
			TInt i = 0;
			while (i < nc && col[i] != v) ++i;
			if (i == nc && nc < 16) { col[nc] = v; cnt[nc++] = 0; }
			if (i < nc) ++cnt[i];
			}
	TInt best = 0;
	for (TInt i = 1; i < nc; ++i) if (cnt[i] > cnt[best]) best = i;
	if (nc) bg = col[best];
	}
	TInt marked = 0;
	Kern::Printf("[shot] %s: %d px wide, rows %d..%d, background %06x (# = any other colour)", aTag, aW, aY0, aY1, bg);
	for (TInt row = 0; row < aRows; ++row)
		{
		char line[129];
		for (TInt col = 0; col < aCols && col < 128; ++col)
			{
			TBool other = EFalse;
			for (TInt y = aY0 + row * h / aRows; y < aY0 + (row + 1) * h / aRows && !other; y += 2)
				for (TInt x = col * aW / aCols; x < (col + 1) * aW / aCols && !other; x += 2)
					other = (aPx[y * aPitch + x] & 0xFFFFFF) != bg;
			if (aAlpha)
				{	// a panel layer cell: ' ' = all see-through, '.' = opaque black only, '#' = any other opaque colour
				TInt k = 0;
				for (TInt y = aY0 + row * h / aRows; y < aY0 + (row + 1) * h / aRows && k < 2; y += 2)
					for (TInt x = col * aW / aCols; x < (col + 1) * aW / aCols && k < 2; x += 2)
						{
						const TUint32 v = aPx[y * aPitch + x];
						if (v >> 24)
							k = (v & 0xFFFFFF) ? 2 : (k > 1 ? k : 1);
						}
				line[col] = k == 2 ? '#' : k ? '.' : ' ';
				marked += k == 2;
				continue;
				}
			line[col] = other ? '#' : ' ';
			marked += other;
			}
		line[aCols < 128 ? aCols : 128] = 0;
		Kern::Printf("[shot] |%s|", line);
		}
	Kern::Printf("[shot] %s: %d of %d cells not background", aTag, marked, aCols * aRows);
	}
static TUint32 ShotSum(TInt aY0, TInt aY1)
	{	// (P64-11) an FNV-1a over the OS picture's rows aY0..aY1: did the input change what the app drew
	TLinAddr lin = 0;
	TInt w = 0, h = 0;
	if (A64DisplayCaptureSource(0, &lin, &w, &h) != KErrNone || !lin || w <= 0 || h <= 0)
		return 0;
	const TInt pitch = ((w * 4 + 63) & ~63) / 4;
	TUint32 s = 2166136261u;
	for (TInt y = aY0; y < aY1 && y < h; ++y)
		for (TInt x = 0; x < w; ++x)
			s = (s ^ ((const TUint32*)lin)[y * pitch + x]) * 16777619u;
	return s;
	}
static void ShotLuma(TInt aY0, TInt aY1, TInt aCols, TInt aRows)
	{	// (P64-11) brightness map (10 levels, ' ' dark .. '@' bright) of the OS picture's rows aY0..aY1: the keypad
	TLinAddr lin = 0;
	TInt w = 0, h = 0;
	if (A64DisplayCaptureSource(0, &lin, &w, &h) != KErrNone || !lin || w <= 0 || h <= 0)
		return;
	const TInt pitch = ((w * 4 + 63) & ~63) / 4;
	const char* lv = " .:-=+*#%@";
	Kern::Printf("[shot] luma rows %d..%d (%d x %d cells)", aY0, aY1, aCols, aRows);
	for (TInt r = 0; r < aRows; ++r)
		{
		char line[130];
		TInt n = 0;
		line[n++] = '|';
		for (TInt c = 0; c < aCols && n < 127; ++c)
			{
			const TInt x = c * w / aCols + w / aCols / 2, y = aY0 + r * (aY1 - aY0) / aRows + (aY1 - aY0) / aRows / 2;
			const TUint32 p = ((const TUint32*)lin)[y * pitch + x];
			const TUint l = (((p >> 16) & 255) * 3 + ((p >> 8) & 255) * 6 + (p & 255)) / 10;
			line[n++] = lv[l * 10 / 256];
			}
		line[n++] = '|'; line[n] = 0;
		Kern::Printf("[shot] %s", line);
		}
	}
static void ShotRun(TAny*)
	{
	static TBool tapped;
	static TUint32 sumTop, sumAll;
#ifdef SHOT_TAPS		// (P64-12) SHOT_TAPS=n: n taps on the same point, 1 s apart (a list/grid focuses on the first)
	static TInt taps = 1;
	if (tapped && taps < SHOT_TAPS)
		{
		++taps;
		void ShotTap();
		ShotTap();
		ShotTimer->OneShot(NKern::TimerTicks(1000));
		return;
		}
	{	// (P64-13) after the last tap: one line a second for 3 s, then the maps -- the lines stopping = the system hung
	static TInt alive;
	if (tapped && alive < 3)
		{
		Kern::Printf("[shot] alive %d s after the last tap", ++alive);
		ShotTimer->OneShot(NKern::TimerTicks(1000));
		return;
		}
	}
#endif
	if (tapped)
		Kern::Printf("[shot] checksum after the input: rows 0-200 %08x (before %08x), all %08x (before %08x)",
			ShotSum(0, 200), sumTop, ShotSum(0, 640), sumAll);
	if (tapped)
		ShotLuma(0, 640, 60, 32);	// the whole picture after the input (Calculator: the digit lands in y 225-280)
	if (!tapped && (tapped = ETrue))
		{	// the input, then the maps 3 s later (the app redraws first; boot 3117 mapped the same instant)
		sumTop = ShotSum(0, 200); sumAll = ShotSum(0, 640);
		ShotLuma(0, 640, 60, 32);	// the whole picture before the input
		void ShotTap();
		ShotTap();
#ifdef SHOT_TAPS
		ShotTimer->OneShot(NKern::TimerTicks(SHOT_TAPS > 1 ? 1000 : 3000));
#else
		ShotTimer->OneShot(NKern::TimerTicks(3000));
#endif
		return;
		}
	// (the input first: the maps are long and a slow ROM's last log flush can come before their end)
	for (TInt which = 0; which < 2; ++which)
		{
		TLinAddr lin = 0;
		TInt w = 0, h = 0;
		const TInt r = A64DisplayCaptureSource(which, &lin, &w, &h);
		if (r != KErrNone || !lin || w <= 0 || h <= 0)
			{
			Kern::Printf("[shot] source %d: no picture (r %d lin %lx %dx%d)", which, r, (TUint64)lin, w, h);
			continue;
			}
		const TInt pitch = ((w * 4 + 63) & ~63) / 4;	// pixels per line (the A64 DE's 64-byte-aligned pitch)
		const TUint32* px = (const TUint32*)lin;
		if (which == 0)
			ShotMap("OS picture", px, w, pitch, 0, h, 60, 32);
		else
			{	// the panel layer (a64_bars.cpp): the top bar (rows 0-79) and the soft-key bar at the bottom
			ShotMap("panel top bar", px, w, pitch, 0, 80 < h ? 80 : h, 90, 8);
			if (h > 160)
				ShotMap("panel bottom bar", px, w, pitch, h - 160, h, 90, 8, ETrue);
			}
		}
	}
#ifndef SHOT_TAP_X		// (P64-11) the tap point, OS-picture coordinates: A64DBG="-DSHOT_TAP_X=.. -DSHOT_TAP_Y=.."
#define SHOT_TAP_X 100
#define SHOT_TAP_Y 100
#endif
static TInt ShotTapN;	// (P64-13) taps so far: the 2nd and later go to SHOT_TAP2_X/Y when given (into what the 1st opened)
void ShotTap()
	{	// (P64-8b) a tap through the kernel's event queue, as the touch driver posts it (a64touch.cpp: Kern::AddEvent):
		// the window server's pointer path without a finger (a slot B run has no remote input) -- phetapwin
		// (GUIINI=wsini_tap.ini) logs "L10 POINTER PASS" when it reaches its window
	TInt x = SHOT_TAP_X, y = SHOT_TAP_Y;
#ifdef SHOT_TAP2_X
	if (ShotTapN > 0)
		x = SHOT_TAP2_X, y = SHOT_TAP2_Y;
#endif
	++ShotTapN;
	TRawEvent e;
	e.Set(TRawEvent::EButton1Down, x, y);
	const TInt rd = Kern::AddEvent(e);
	e.Set(TRawEvent::EButton1Up, x, y);
	const TInt ru = Kern::AddEvent(e);
	Kern::Printf("[shot] synthetic tap at %d,%d: down %d up %d", x, y, rd, ru);
#ifdef SHOT_NO_KEY
	return;
#endif
	// and a key ('A'), for a CONE control (phecone: "L10b CONE PASS" when a key reaches its CCoeControl)
	e.Set(TRawEvent::EKeyDown, 'A');
	const TInt kd = Kern::AddEvent(e);
	e.Set(TRawEvent::EKeyUp, 'A');
	const TInt ku = Kern::AddEvent(e);
	Kern::Printf("[shot] synthetic key A: down %d up %d", kd, ku);
	}
static void ShotTick(TAny*) { ShotDfc->Add(); }

// The battery for the status strip (2026-11-25: the top bar repeated the RAM text -- nothing posted a battery):
// the 32-bit board's A64BatteryRefresh (a64_glue.cpp), every 5 s on the same DFC thread; the AXP803 reader is
// a64_display.cpp's. (Not yet: the low-battery boot guard and power-off of a64_glue.cpp.)
extern "C" TInt A64PmicReadBatt(TInt* aB);
extern "C" void A64StatusBattery(TInt aPct, TBool aCharging, TInt aMv);
extern "C" TInt A64PmicPowerOff();
static TDfc* BattDfc;
static NTimer* BattTimer;
static void BattRun(TAny*)
	{
	static TInt n;
	TInt b[6];
	const TInt r = A64PmicReadBatt(b);
	if (r == KErrNone)
		A64StatusBattery(b[3], b[4] > 0, b[2]);		// fuel %, charge current flowing, mV
	if (n++ == 0)
		Kern::Printf("[batt64] first read r %d: %d mV, %d %%, charge %d mA", r, b[2], b[3], b[4]);
	// the low-battery guard (a64_glue.cpp A64BatteryTick, its thresholds): two reads in a row under KBattOffMv with
	// nothing going in = switch off (the AXP803 still charges while off) -- a flat cell browning out in a reset loop
	// is what flattened the phone on 2026-10-07. (Not ported: the boot-time charge wait, too long for a slot B run.)
	static TInt low;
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

static void ShotArm(TInt aMs)
	{
	_LIT(KShotQ, "PheShot");
	NKern::ThreadEnterCS();
	if (!ShotQ && Kern::DfcQCreate(ShotQ, 24, &KShotQ) == KErrNone)
		{
		ShotDfc = new TDfc(ShotRun, NULL, ShotQ, 0);
		ShotTimer = new NTimer(ShotTick, NULL);
		BattDfc = new TDfc(BattRun, NULL, ShotQ, 0);
		BattTimer = new NTimer(BattTick, NULL);
		}
	NKern::ThreadLeaveCS();
	if (ShotDfc && ShotTimer)
		ShotTimer->OneShot(NKern::TimerTicks(aMs));
	if (BattDfc && BattTimer)
		BattTimer->OneShot(NKern::TimerTicks(1000));
	}

void Arm64StartDisplay()
	{
	ShotArm(25000);
	{
	NKern::ThreadEnterCS();
	DArm64PowerHal* hal = new DArm64PowerHal;
	if (hal)
		hal->Register();
	NKern::ThreadLeaveCS();
	Kern::Printf("[disp64] power HAL %s; TestBootSequence -> %d", hal ? "registered" : "NOT registered",
		Kern::HalFunction(EHalGroupPower, EPowerHalTestBootSequence, NULL, NULL));
	}
	TInt ri = A64IoMap();
	TInt rp = A64PmicMap();
	Kern::Printf("[disp64] io map %d pmic map %d -> display bring-up", ri, rp);
	// the framebuffer: Syborg's real svpframebuffer.cpp on a64fb.cpp's register model, its extension entry renamed
	// (ekern_census_lp64.sh RENFILES); its FB_ENABLED write starts the panel (A64DisplayStart), as on the 32-bit board
	if (&InitExtension_a64fb)
		{
		TInt rf = InitExtension_a64fb();
		Kern::Printf("[disp64] svpframebuffer InitExtension -> %d", rf);
		{	// what the HAL hands EWSRV's screen driver (edisp: EDisplayMemoryAddress + the mode's offset)
		TVideoInfoV01Buf vb;
		TInt mode = 0;
		TInt rm = Kern::HalFunction(EHalGroupDisplay, EDisplayHalCurrentModeInfo, &vb, NULL);
		Kern::Printf("[disp64] mode info r %d: video %x offset %x line %x size %dx%d bpp %d", rm,
			vb().iVideoAddress, vb().iOffsetToFirstPixel, vb().iOffsetBetweenLines,
			vb().iSizeInPixels.iWidth, vb().iSizeInPixels.iHeight, vb().iBitsPerPixel);
		(void)mode;
		TScreenInfoV01 si; TPckg<TScreenInfoV01> sp(si);
		TInt rs = Kern::HalFunction(EHalGroupDisplay, EDisplayHalScreenInfo, &sp, NULL);
		Kern::Printf("[disp64] screen info r %d: screen address %lx", rs, (TUint64)(TLinAddr)si.iScreenAddress);
		}
		if (&CreateLogicalDevice_disp)
			{
			NKern::ThreadEnterCS();
			TInt rl = Kern::InstallLogicalDevice(CreateLogicalDevice_disp());
			NKern::ThreadLeaveCS();
			Kern::Printf("[disp64] RDisplayChannel LDD -> %d", rl);
			}
		ekseam_load_input_drivers();		// the touch panel (input/a64touch.cpp: the mouse HAL + the GT917S poll)
		return;
		}
	A64DisplayStart();
	}

// per-core busy % for the status strip (a64_bars.cpp's 1 s sampler): adaptation-a64 specific/a64_glue.cpp's
// MonCpuTime + A64CpuBusy (the idle thread's CPU time against the timestamp), unchanged
#include <nk_priv.h>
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

// the NGA direct-screen-access chunk (ekern_dsa_glue.cpp on the 32-bit board): none yet = 0
extern "C" { TPhysAddr ekseam_dsa_backing_phys = 0; }
