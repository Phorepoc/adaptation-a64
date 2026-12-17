/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

// pheota_api.h -- the user/kernel contract of the OTA slot-writer LDD "PheOta.A64" (pheota_ldd.cpp), used by the update
// agent pheupdagent.exe (the 2010 FOTA stack's vendor half: fotaserver writes update.req and restarts with
// EFirmwareUpdate; the startup adaptation runs the agent, which writes the package into the INACTIVE A/B slot).
// Only a process with TCB may open it. All controls are synchronous:
//   Info:  -> TPheOtaInfo (an A/B card or not, the active slot, the trial slot + state)
//   Begin: a1 = TPheOtaBegin* {len, word sum}: starts writing the inactive slot (the A/B record: no trial while it runs)
//   Data:  a1 = TDesC8* (any length up to KPheOtaMaxChunk): the next bytes of the image
//   End:   a1 = TUint32* (out: the word sum read back): reads the slot back, checks the sum, arms its one trial boot
#ifndef PHEOTA_API_H
#define PHEOTA_API_H
#include <e32cmn.h>
#include <e32ver.h>
#ifndef __KERNEL_MODE__
#include <e32std.h>
#endif

_LIT(KPheOtaLddName, "PheOta.A64");
const TInt KPheOtaMaxChunk = 64 * 1024;

struct TPheOtaInfo
	{
	TUint32 iAbCard;		// 1 = an A/B (production) card; 0 = a dev card (the writer targets slot B, as phlink's)
	TUint32 iActive;		// 0x41 'A' / 0x42 'B' (A/B cards)
	TUint32 iTrial;			// the trial slot, 0 = none
	TUint32 iTrialState;	// 0 none, 1 armed, 2 trying, 3 the last trial FAILED
	TUint32 iSlotMax;		// the largest image a slot holds, bytes
	};

struct TPheOtaBegin
	{
	TUint32 iLen;
	TUint32 iSum;			// the 32-bit sum of the image's little-endian words (as phlink's upload)
	};

class RPheOta : public RBusLogicalChannel
	{
public:
	enum { EMajorVersion = 1 };
	enum TControl { EControlInfo = 0, EControlBegin = 1, EControlData = 2, EControlEnd = 3 };
#ifndef __KERNEL_MODE__
	inline TInt Open()
		{ return DoCreate(KPheOtaLddName, TVersion(EMajorVersion, 0, 0), KNullUnit, NULL, NULL, EOwnerThread); }
	inline TInt Info(TPheOtaInfo& aInfo)				{ return DoControl(EControlInfo, &aInfo); }
	inline TInt Begin(TUint32 aLen, TUint32 aSum)
		{ TPheOtaBegin b; b.iLen = aLen; b.iSum = aSum; return DoControl(EControlBegin, &b); }
	inline TInt Data(const TDesC8& aData)				{ return DoControl(EControlData, (TAny*)&aData); }
	inline TInt End(TUint32& aSumBack)					{ return DoControl(EControlEnd, &aSumBack); }
#endif
	};
#endif
