// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// pheota_ldd.cpp -- the OTA slot-writer LDD "PheOta.A64" (contract: pheota_api.h): the update agent's way into the
// kernel slot writer (a64_glue.cpp A64SlotUploadBegin/Data/End -- the same code phlink's USB upload uses, which on an
// A/B card writes the INACTIVE slot and arms its trial). One channel at a time, TCB only.
#include <kernel/kernel.h>
#include <kernel/kern_priv.h>
#include "pheota_api.h"

extern "C" void ekseam_puts(const char*);
extern "C" void ekseam_puthex(TUint32);
extern "C" TInt A64SlotUploadBegin(TUint aLen, TUint aSum);		// a64_glue.cpp
extern "C" TInt A64SlotUploadData(const TUint8* aData, TInt aLen);
extern "C" TInt A64SlotUploadEnd(TUint* aSum);
extern "C" void A64AbInfo(TUint32* aOut5);						// {ab card, active, trial, trial state, slot max}

class DPheOtaDevice : public DLogicalDevice
	{
public:
	virtual TInt Install() { return SetName(&KPheOtaLddName); }
	virtual void GetCaps(TDes8& aDes) const { Kern::InfoCopy(aDes, KNullDesC8); }
	virtual TInt Create(DLogicalChannelBase*& aChannel);
	};

class DPheOtaChannel : public DLogicalChannelBase
	{
public:
	virtual ~DPheOtaChannel();
	virtual TInt DoCreate(TInt aUnit, const TDesC8* aInfo, const TVersion& aVer);
	virtual TInt Request(TInt aReqNo, TAny* a1, TAny* a2);
private:
	TUint8* iBuf;
	TBool iWriting;
	};

static DPheOtaChannel* TheChannel;

TInt DPheOtaDevice::Create(DLogicalChannelBase*& aChannel)
	{
	aChannel = new DPheOtaChannel;
	return aChannel ? KErrNone : KErrNoMemory;
	}

TInt DPheOtaChannel::DoCreate(TInt, const TDesC8*, const TVersion& aVer)
	{
	if (!Kern::QueryVersionSupported(TVersion(RPheOta::EMajorVersion, 0, 0), aVer))
		return KErrNotSupported;
	// it rewrites the phone's system image: only a process trusted with the TCB
	if (!Kern::CurrentThreadHasCapability(ECapabilityTCB, __PLATSEC_DIAGNOSTIC_STRING("PheOta.A64 needs TCB")))
		return KErrPermissionDenied;
	NKern::LockSystem();
	const TBool busy = TheChannel != NULL;
	if (!busy)
		TheChannel = this;
	NKern::UnlockSystem();
	if (busy)
		return KErrInUse;
	iBuf = (TUint8*)Kern::Alloc(KPheOtaMaxChunk);
	return iBuf ? KErrNone : KErrNoMemory;
	}

DPheOtaChannel::~DPheOtaChannel()
	{
	if (iWriting)
		ekseam_puts("[EKERN][ota] the agent closed mid-write: the slot stays unarmed\n");
	if (iBuf)
		Kern::Free(iBuf);
	NKern::LockSystem();
	if (TheChannel == this)
		TheChannel = NULL;
	NKern::UnlockSystem();
	}

TInt DPheOtaChannel::Request(TInt aReqNo, TAny* a1, TAny*)
	{
	switch (aReqNo)
		{
	case RPheOta::EControlInfo:
		{
		TUint32 v[5];
		A64AbInfo(v);
		TPheOtaInfo info;
		info.iAbCard = v[0]; info.iActive = v[1]; info.iTrial = v[2]; info.iTrialState = v[3]; info.iSlotMax = v[4];
		kumemput32(a1, &info, sizeof(info));
		return KErrNone;
		}
	case RPheOta::EControlBegin:
		{
		TPheOtaBegin b;
		kumemget32(&b, a1, sizeof(b));
		const TInt r = A64SlotUploadBegin(b.iLen, b.iSum);
		iWriting = (r == KErrNone);
		ekseam_puts("[EKERN][ota] begin len="); ekseam_puthex(b.iLen); ekseam_puts(" r="); ekseam_puthex((TUint32)r);
		return r;
		}
	case RPheOta::EControlData:
		{
		if (!iWriting)
			return KErrNotReady;
		TPtr8 dst(iBuf, 0, KPheOtaMaxChunk);
		const TInt r = Kern::ThreadDesRead(&Kern::CurrentThread(), a1, dst, 0, KChunkShiftBy0);
		if (r != KErrNone)
			return r;
		return A64SlotUploadData(iBuf, dst.Length());
		}
	case RPheOta::EControlEnd:
		{
		if (!iWriting)
			return KErrNotReady;
		iWriting = EFalse;
		TUint sum = 0;
		const TInt r = A64SlotUploadEnd(&sum);
		TUint32 s32 = sum;
		kumemput32(a1, &s32, sizeof(s32));
		ekseam_puts("[EKERN][ota] end sum="); ekseam_puthex(s32); ekseam_puts(" r="); ekseam_puthex((TUint32)r);
		return r;
		}
	default:
		return KErrNotSupported;
		}
	}

extern "C" void PheOtaInstall()
	{
	DPheOtaDevice* d = new DPheOtaDevice;
	const TInt r = d ? Kern::InstallLogicalDevice(d) : KErrNoMemory;
	ekseam_puts("[EKERN][ota] InstallLogicalDevice(PheOta.A64) r="); ekseam_puthex((TUint32)r);
	}
