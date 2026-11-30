// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_rtc.cpp -- the A64's battery-backed RTC as the kernel's hardware clock (secure time, UTC), for both kernels: the
// 32-bit Syborg variant (assp.cpp under __A64__) and the arm64 variant (xa_variant.cpp, its board hooks) call
// Arm64BoardRtcRead from P::InitSystemTime (K::Init3) and Arm64BoardRtcWrite on every clock set with the hardware
// flag. sun6i RTC at 0x01F00000 (Linux rtc-sun6i): +0x10 = day[4:0] month[11:8] year[21:16] (from 1970, as Linux's
// sun6i-rtc keeps it: 0x38 = 56 = 2026) leap[22], +0x14 = sec[5:0] min[13:8] hour[20:16]; Linux/Mobian keep it in UTC.
// Provenance: derived: new code (Phorepoc); the register layout from Linux drivers/rtc/rtc-sun6i.c.
#include <kernel/kern_priv.h>
#include <kernel/kernel.h>

static volatile TUint32* A64Rtc()
	{
	static volatile TUint32* rtc;
	if (!rtc)
		{
		DPlatChunkHw* ch = 0;
		NKern::ThreadEnterCS();
		TInt r = DPlatChunkHw::New(ch, 0x01F00000, 0x1000, EMapAttrSupRw | EMapAttrFullyBlocking);
		NKern::ThreadLeaveCS();
		if (r == KErrNone)
			rtc = (volatile TUint32*)ch->LinearAddress();
		}
	return rtc;
	}

static inline TBool A64Leap(TInt aYear) { return aYear % 4 == 0 && (aYear % 100 || aYear % 400 == 0); }
static const TInt KA64CumDays[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };

extern "C" TInt Arm64BoardRtcRead(TInt& aSecondsFrom2000)
	{
	volatile TUint32* rtc = A64Rtc();
	if (!rtc)
		return KErrNotSupported;
	TUint32 date, tod;
	do { date = rtc[0x10 / 4]; tod = rtc[0x14 / 4]; } while (date != rtc[0x10 / 4]);	// no midnight tear
	const TInt y = 1970 + ((date >> 16) & 0x3F), mo = (date >> 8) & 0xF, d = date & 0x1F;
	const TInt hh = (tod >> 16) & 0x1F, mm = (tod >> 8) & 0x3F, ss = tod & 0x3F;
	Kern::Printf("[rtc] date=%08x time=%08x", date, tod);
	if (mo < 1 || mo > 12 || d < 1 || y < 2000)
		return KErrNotReady;				// never set (the backup battery went flat): the kernel uses the ROM time
	TInt days = 0;
	for (TInt yy = 2000; yy < y; ++yy) days += A64Leap(yy) ? 366 : 365;
	days += KA64CumDays[mo - 1] + d - 1 + (mo > 2 && A64Leap(y) ? 1 : 0);
	aSecondsFrom2000 = days * 86400 + hh * 3600 + mm * 60 + ss;
	return KErrNone;
	}

static void A64RtcWaitIdle(volatile TUint32* aRtc)
	{	// LOSC_CTRL bits 7..9: a previous date/time write still crossing into the RTC's 32 kHz domain
	for (TInt i = 0; i < 100000 && (aRtc[0] & 0x380u); ++i) {}
	}

extern "C" TInt Arm64BoardRtcWrite(TInt aSecondsFrom2000)
	{
	volatile TUint32* rtc = A64Rtc();
	if (!rtc || aSecondsFrom2000 < 0)
		return KErrNotSupported;
	TInt days = aSecondsFrom2000 / 86400, s = aSecondsFrom2000 % 86400;
	TInt y = 2000;
	while (days >= (A64Leap(y) ? 366 : 365)) days -= A64Leap(y++) ? 366 : 365;
	TInt mo = 11;
	while (KA64CumDays[mo] + (mo > 1 && A64Leap(y) ? 1 : 0) > days) --mo;
	const TInt d = days - KA64CumDays[mo] - (mo > 1 && A64Leap(y) ? 1 : 0) + 1;
	A64RtcWaitIdle(rtc);
	rtc[0x14 / 4] = ((TUint32)(s / 3600) << 16) | ((TUint32)(s / 60 % 60) << 8) | (TUint32)(s % 60);
	A64RtcWaitIdle(rtc);
	rtc[0x10 / 4] = (A64Leap(y) ? 1u << 22 : 0) | ((TUint32)(y - 1970) << 16) | ((TUint32)(mo + 1) << 8) | (TUint32)d;
	A64RtcWaitIdle(rtc);
	return KErrNone;
	}
