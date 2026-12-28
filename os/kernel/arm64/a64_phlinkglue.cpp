// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_phlinkglue.cpp -- the arm64 kernel's side of the debug link (A64_USB=1): the hooks the 32-bit a64_glue.cpp gives
// phlink.cpp, and its start. In this first step the link carries the log, the screen (a64_display.cpp's
// A64DisplayCaptureSource), the R and D commands and slot B (upload, delta patch, commit, rearm: a64_sdblk.cpp's
// A64SdSlotIo); the profiler and hotspots answer empty until they are ported. The file service is phfs_ldd.cpp (board.env).
// Provenance: basis: adaptation-a64 os/src/phorepoc-arm/a64/specific/a64_glue.cpp (the 32-bit hooks). derived: new
//   code (Phorepoc).
#include <kernel/kern_priv.h>
#include <nk_priv.h>				// TheSubSchedulers (the profile snapshot's per-core idle time)

TInt InitExtension_usbcc();					// a64_usbcc.cpp (renamed)
#ifdef A64_USBHOST
TInt InitExtension_usbhost();				// usbhost/ekern/phe_usb_ekern.cpp: the FreeBSD USB host stack (board.env)
#endif
extern "C" TInt PhLinkStart();
extern "C" volatile TUint32 gA64UartDrop;		// a64_hw.h				// phlink.cpp
extern "C" void A64BoardReboot();			// a64_aboot.h: SD log flush + PSCI reset

static volatile TBool LinkSeen;
extern "C" void A64UsbLinkUp() { LinkSeen = ETrue; }
extern "C" { volatile TUint32 gA64UsbTransfers; }		// uploads' packets so far: a slot B trial does not end while they come (a64_aboot.h)
extern "C" void A64UsbTransfer() { ++gA64UsbTransfers; }
extern "C" void A64WatchdogReboot() { A64BoardReboot(); }
// ---- SLOT B: phlink's upload ('U'), delta patch ('Y' hashes, 'X' patch, 'Z' commit) and rearm ('B') ----
// The 32-bit a64_glue.cpp's, over a64_sdblk.cpp's A64SdSlotIo (slot B below this kernel's C: window, and the boot-control
// sector; nothing else). Synchronous 64 KB writes, as the 32-bit default (its writer thread, A64_UP_ASYNC, is off). The
// word sum of a whole ROM is the same for every image (rombuild's checksum): it catches corruption; the delta upload's
// per-block FNV-1a hash (the same function as PhoneLab's BlockHashes) identifies blocks.
extern "C" TBool A64SdSlotIo(TUint aSector, TUint aCount, TUint32* aBuf, TBool aWrite);
extern "C" const TUint KA64CtlSector, KA64SlotBSector, KA64SlotBEnd;
enum { KCtlMagic = 0x4C534850, KStPending = 1, KStTrying = 2, KStGood = 3, KStBad = 4 };	// 'PHSL' {magic, state, len, sum} (boot.cmd)
static TUint SlotBMax() { return (KA64SlotBEnd - KA64SlotBSector) * 512u; }
static TUint32 CtlBuf[128];
static TBool CtlRead(TUint32* aCtl)
	{
	if (!A64SdSlotIo(KA64CtlSector, 1, CtlBuf, EFalse))
		return EFalse;
	memcpy(aCtl, CtlBuf, 16);
	return ETrue;
	}
// an A/B card ('PHAB', words 8..15; boot.cmd + the 32-bit a64_glue.cpp's CtlWrite): the writer targets the INACTIVE
// slot; BAD = no trial, PENDING = arm that slot's trial with its len/sum; the 'PHSL' words stay. Dev cards: 'PHSL' only.
extern "C" volatile TBool gA64SlotAOk;
extern "C" const TUint KA64SlotASector;
static TBool AbCardRead()
	{
	const TBool ab = A64SdSlotIo(KA64CtlSector, 1, CtlBuf, EFalse) && CtlBuf[0] == KCtlMagic && CtlBuf[8] == 0x42414850;
	if (ab)
		gA64SlotAOk = ETrue;
	return ab;
	}
static TUint32 AbInactive() { return CtlBuf[9] == 0x42 ? 0x41 : 0x42; }	// (CtlBuf as AbCardRead left it)
static TUint SlotTarget()
	{
	return (AbCardRead() && AbInactive() == 0x41) ? KA64SlotASector : KA64SlotBSector;
	}
static TBool CtlWrite(TUint32 aState, TUint32 aLen, TUint32 aSum)
	{
	if (AbCardRead())
		{
		const TUint32 slot = AbInactive();
		const TUint w = slot == 0x41 ? 12 : 14;
		if (aState == KStPending)
			{ CtlBuf[w] = aLen; CtlBuf[w + 1] = aSum; CtlBuf[10] = slot; CtlBuf[11] = 1; }
		else
			{ CtlBuf[10] = 0; CtlBuf[11] = 0; }
		return A64SdSlotIo(KA64CtlSector, 1, CtlBuf, ETrue);
		}
	memclr(CtlBuf, sizeof(CtlBuf));
	CtlBuf[0] = KCtlMagic; CtlBuf[1] = aState; CtlBuf[2] = aLen; CtlBuf[3] = aSum;
	return A64SdSlotIo(KA64CtlSector, 1, CtlBuf, ETrue);
	}

// A/B (production cards; the 32-bit a64_glue.cpp's A64AbCommit, boot.cmd's 'PHAB' record at the control sector's
// words 8..15 {magic, active, trial slot, trial state, lenA, sumA, lenB, sumB}): the first "UI up" ping (a64_dispglue.cpp,
// the HWRM plug-in's thread) makes a TRYING trial the active slot. No 'PHAB' (dev cards) = nothing.
const TUint32 KAbMagic = 0x42414850;
static TUint32 AbBootSlot;
static TBool AbRead()
	{
	return A64SdSlotIo(KA64CtlSector, 1, CtlBuf, EFalse) && CtlBuf[0] == KCtlMagic && CtlBuf[8] == KAbMagic;
	}
static void AbBootInfo()
	{
	if (!AbRead())
		return;
	AbBootSlot = (CtlBuf[11] == 2) ? CtlBuf[10] : CtlBuf[9];
	Kern::Printf("[EKERN][ab] A/B card: active=%x trial=%x state=%x running=%x", CtlBuf[9], CtlBuf[10], CtlBuf[11], AbBootSlot);
	if (CtlBuf[11] == 3)
		Kern::Printf("[EKERN][ab] the last update's trial boot FAILED: still on the active slot");
	}
// an A/B (production) card: its slots are the phone's system, not a bench run -- the trial watchdog's max time
// (a64_aboot.h BoardTickLate) does not apply; a trial that never brings the UI up still ends by the UI boot guard
extern "C" TBool A64AbCard()
	{
	return AbBootSlot != 0;
	}
// the OTA LDD's Info (a64/specific/pheota_ldd.cpp): {A/B card, active slot, trial slot, trial state, the largest image}
extern "C" void A64AbInfo(TUint32* aOut5)
	{
	const TBool ab = AbRead();
	// a dev card has no A/B record: "active" = the slot this kernel runs (as the 32-bit a64_glue.cpp)
	TUint32 c[4];
	const TUint32 running = (CtlRead(c) && c[0] == KCtlMagic && (c[1] == KStTrying || c[1] == KStGood)) ? 0x42 : 0x41;
	aOut5[0] = ab; aOut5[1] = ab ? CtlBuf[9] : running; aOut5[2] = ab ? CtlBuf[10] : 0; aOut5[3] = ab ? CtlBuf[11] : 0;
	aOut5[4] = 1024u << 20;		// both slots are 1 GiB (as the 32-bit a64_glue.cpp)
	}
extern "C" void A64AbCommit()
	{
	static TBool done;
	if (done || !AbBootSlot)
		return;
	done = ETrue;
	if (!AbRead() || CtlBuf[11] != 2 || CtlBuf[10] != AbBootSlot)
		return;
	CtlBuf[9] = AbBootSlot; CtlBuf[10] = 0; CtlBuf[11] = 0;
	const TBool ok = A64SdSlotIo(KA64CtlSector, 1, CtlBuf, ETrue);
	Kern::Printf("[EKERN][ab] trial boot good: slot %x %s", AbBootSlot, ok ? "is now the active slot" : "-- commit write FAILED");
	}

// A DELIBERATE restart (the power menu's Restart: board/am_power.cpp, adaptation-arm64) from slot B arms slot B again,
// so the same image comes back; from golden A it stays A. A fault's restart (Kern::Restart) does not come here and the
// one-shot trial falls back to A, so a crashing slot B image cannot loop. The 32-bit a64_glue.cpp's RestartDeliberate
// (2026-10-15/16), which the arm64 port did not have until 2026-12-02 (a Restart from slot B came back in golden A).
extern "C" void Arm64BoardRestartDeliberate()
	{
	TUint32 c[4];
	if (AbBootSlot)
		return;				// an A/B card boots its active slot anyway: nothing to re-arm
	if (CtlRead(c) && c[0] == KCtlMagic && c[2] != 0 && (c[1] == KStTrying || c[1] == KStGood))
		{
		const TBool ok = CtlWrite(KStPending, c[2], c[3]);
		Kern::Printf("[EKERN][slot] deliberate restart from slot B: slot B armed again %s", ok ? "(ok)" : "(FAILED)");
		}
	}

// phlink 'B': arm slot B again (PENDING) for one more one-shot boot (boot.cmd); the caller reboots
extern "C" TInt A64SlotRearm()
	{
	TUint32 c[4];
	if (AbCardRead())
		{	// an A/B card: arm the inactive slot again with ITS length + sum
		const TUint w = AbInactive() == 0x41 ? 12 : 14;
		if (CtlBuf[w] == 0)
			return KErrNotFound;
		return CtlWrite(KStPending, CtlBuf[w], CtlBuf[w + 1]) ? KErrNone : KErrGeneral;
		}
	if (!CtlRead(c) || c[0] != KCtlMagic || c[2] == 0)
		return KErrNotFound;
	return CtlWrite(KStPending, c[2], c[3]) ? KErrNone : KErrGeneral;
	}

const TUint KUpRun = 128;					// sectors per SD write (64 KB) = the delta block size
const TUint KUpBytes = KUpRun * 512;
static TUint32 UpBuf[KUpRun * 128];
static TUint UpFill, UpLen, UpDone, UpSum, UpNext;
static TUint UpBase = 0x220000;				// the slot being written (SlotTarget at the upload's start)
static TBool UpOk;
static TUint32 UpStartTick, UpWriteTicks;

// an upload in progress (as a64_glue.cpp): the CPU governor holds its frequency while one streams
static volatile TUint32 UpActiveSince;
extern "C" TBool A64UploadActive() { return UpActiveSince != 0; }

static void UpReset(TUint aFirstSector, TUint aLen)
	{
	UpActiveSince = NKern::TickCount() | 1;
	UpLen = aLen; UpDone = 0; UpFill = 0; UpNext = aFirstSector; UpOk = ETrue;
	memclr(UpBuf, sizeof(UpBuf));
	}

// write the buffered bytes (whole sectors; a partial last sector is zero-padded) and start a new run
static void UpFlush()
	{
	const TUint sectors = (UpFill + 511) / 512;
	if (sectors)
		{
		const TUint32 t0 = NKern::TickCount();
		UpOk = UpOk && A64SdSlotIo(UpNext, sectors, UpBuf, ETrue);
		UpWriteTicks += NKern::TickCount() - t0;
		}
	UpNext += sectors;
	memclr(UpBuf, KUpBytes);
	UpFill = 0;
	}

extern "C" TInt A64SlotUploadBegin(TUint aLen, TUint aSum)
	{
	if (aLen == 0 || aLen > SlotBMax())
		return KErrArgument;
	UpReset(UpBase = SlotTarget(), aLen);
	UpSum = aSum;
	UpWriteTicks = 0;
	UpStartTick = NKern::TickCount();
	return CtlWrite(KStBad, 0, 0) ? KErrNone : KErrCorrupt;	// slot B is not bootable while it is half-written
	}

extern "C" TInt A64SlotUploadData(const TUint8* aData, TInt aLen)
	{
	TInt i = 0;
	while (i < aLen && UpDone < UpLen)
		{
		TUint n = (TUint)(aLen - i);
		if (n > UpLen - UpDone) n = UpLen - UpDone;
		if (n > KUpBytes - UpFill) n = KUpBytes - UpFill;
		memcpy((TUint8*)UpBuf + UpFill, aData + i, n);
		UpFill += n; UpDone += n; i += (TInt)n;
		if (UpFill == KUpBytes)
			UpFlush();
		}
	return UpOk ? KErrNone : KErrCorrupt;
	}

extern "C" TInt A64SlotUploadEnd(TUint* aSum)
	{
	UpFlush();
	UpActiveSince = 0;
	const TUint32 tStream = NKern::TickCount();
	if (!UpOk)
		return KErrCorrupt;
	TUint32 sum = 0;
	for (TUint sec = UpBase; sec < UpNext; sec += KUpRun)
		{
		const TUint n = UpNext - sec < KUpRun ? UpNext - sec : KUpRun;
		if (!A64SdSlotIo(sec, n, UpBuf, EFalse))
			return KErrCorrupt;
		for (TUint w = 0; w < n * 128; ++w)
			sum += UpBuf[w];
		}
	*aSum = sum;
	Kern::Printf("[slot64] upload ms: stream %d (sd writes %d), verify %d", (TInt)(tStream - UpStartTick),
		(TInt)UpWriteTicks, (TInt)(NKern::TickCount() - tStream));
	if (sum != UpSum)
		return KErrCorrupt;
	return CtlWrite(KStPending, UpLen, UpSum) ? KErrNone : KErrCorrupt;
	}

static TUint32 BlockHash(const TUint32* aW, TUint aWords)
	{
	TUint32 h = 2166136261u;
	for (TUint i = 0; i < aWords; ++i)
		h = (h ^ aW[i]) * 16777619u;
	return h;
	}

extern "C" TInt A64SlotHashBlocks(TUint aLen, TUint32* aOut, TInt aMax)
	{
	if (aLen == 0 || aLen > SlotBMax())
		return KErrArgument;
	const TUint sectors = (aLen + 511) / 512;
	const TUint base = SlotTarget();
	TInt n = 0;
	for (TUint s = 0; s < sectors && n < aMax; s += KUpRun)
		{
		const TUint c = sectors - s < KUpRun ? sectors - s : KUpRun;
		if (!A64SdSlotIo(base + s, c, UpBuf, EFalse))
			return KErrCorrupt;
		aOut[n++] = BlockHash(UpBuf, c * 128);
		}
	return n;
	}

extern "C" TInt A64SlotPatchBegin(TUint aOff, TUint aLen)
	{
	if ((aOff & 511) || aLen == 0 || aOff > SlotBMax() || aLen > SlotBMax() - aOff)
		return KErrArgument;
	if (!CtlWrite(KStBad, 0, 0))				// not bootable until 'Z' has checked the whole image
		return KErrCorrupt;
	UpReset((UpBase = SlotTarget()) + aOff / 512, aLen);
	return KErrNone;
	}

extern "C" TInt A64SlotPatchEnd()
	{
	UpFlush();
	UpActiveSince = 0;
	return UpOk ? KErrNone : KErrCorrupt;
	}

extern "C" TInt A64SlotCommit(TUint aLen, TUint32 aHash, TUint32* aGot)
	{
	static TUint32 hashes[(0x40000000u / 512 + KUpRun - 1) / KUpRun];
	const TInt n = A64SlotHashBlocks(aLen, hashes, sizeof(hashes) / sizeof(hashes[0]));
	if (n <= 0)
		return n < 0 ? n : KErrCorrupt;
	*aGot = BlockHash(hashes, (TUint)n);
	if (*aGot != aHash)
		return KErrCorrupt;
	return CtlWrite(KStPending, aLen, aHash) ? KErrNone : KErrCorrupt;
	}
// PROFILE SNAPSHOT (PhoneLab 'Q'): the 32-bit a64_glue.cpp's, the same text lines (pdk lib/device/phlink parses them):
//   N <timestamp> <timestamp Hz> <cores> / I <core> <idle CPU time> / P <pid> <name> / T <tid> <pid> <CPU time> <name>
//   C <owner pid, 0 = global> <committed bytes> <name> / M <free RAM KB> <kernel heap KB>   (hex values)
static TInt ProfPut(TUint8* aBuf, TInt aMax, TInt aN, const char* aS)
	{
	while (*aS && aN < aMax) aBuf[aN++] = (TUint8)*aS++;
	return aN;
	}
static TInt ProfHex(TUint8* aBuf, TInt aMax, TInt aN, TUint64 aV)
	{
	char t[17]; TInt k = 16;
	t[16] = 0;
	do { t[--k] = "0123456789abcdef"[aV & 15]; aV >>= 4; } while (aV && k);
	aN = ProfPut(aBuf, aMax, aN, t + k);
	return ProfPut(aBuf, aMax, aN, " ");
	}
static TInt ProfName(TUint8* aBuf, TInt aMax, TInt aN, DObject* aObj)
	{
	TBuf8<KMaxKernelName> nm;
	aObj->Name(nm);
	for (TInt i = 0; i < nm.Length() && aN < aMax - 1; ++i)
		aBuf[aN++] = nm[i] == '\n' ? ' ' : nm[i];
	return ProfPut(aBuf, aMax, aN, "\n");
	}
static TUint64 ProfCpuTime(NThread* aT, TUint64 aNow)		// a64_dispglue.cpp's CpuTime (a64_glue.cpp MonCpuTime)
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
extern "C" TUint64 Lp64FreeRamInBytes();	// kernel-lp64 flexible mmu.cpp (exact; Kern::FreeRamInBytes saturates)
extern "C" TInt A64ProfileSnapshot(TUint8* aBuf, TInt aMax)
	{
	TInt n = 0;
	NKern::ThreadEnterCS();
	const TUint64 now = NKern::Timestamp();
	n = ProfPut(aBuf, aMax, n, "N ");
	n = ProfHex(aBuf, aMax, n, now);
	n = ProfHex(aBuf, aMax, n, NKern::TimestampFrequency());
	n = ProfHex(aBuf, aMax, n, (TUint)NKern::NumberOfCpus());
	n = ProfPut(aBuf, aMax, n, "\n");
	for (TInt c = 0; c < NKern::NumberOfCpus() && c < KMaxCpus; ++c)
		{
		NThread* idle = TheSubSchedulers[c].iInitialThread;
		n = ProfPut(aBuf, aMax, n, "I ");
		n = ProfHex(aBuf, aMax, n, (TUint)c);
		n = ProfHex(aBuf, aMax, n, idle ? ProfCpuTime(idle, now) : 0);
		n = ProfPut(aBuf, aMax, n, "\n");
		}
	DObjectCon* const* cons = Kern::Containers();
	DObjectCon& procs = *cons[EProcess];
	procs.Wait();
	for (TInt i = 0; i < procs.Count(); ++i)
		{
		DProcess* p = (DProcess*)procs[i];
		n = ProfPut(aBuf, aMax, n, "P ");
		n = ProfHex(aBuf, aMax, n, p->iId);
		n = ProfName(aBuf, aMax, n, p);
		}
	procs.Signal();
	DObjectCon& thrs = *cons[EThread];
	thrs.Wait();
	for (TInt i = 0; i < thrs.Count(); ++i)
		{
		DThread* t = (DThread*)thrs[i];
		n = ProfPut(aBuf, aMax, n, "T ");
		n = ProfHex(aBuf, aMax, n, t->iId);
		n = ProfHex(aBuf, aMax, n, t->iOwningProcess ? t->iOwningProcess->iId : 0);
		n = ProfHex(aBuf, aMax, n, &t->iNThread == NKern::CurrentThread() ? (TUint64)t->iNThread.iTotalCpuTime.i64
			: ProfCpuTime(&t->iNThread, now));
		n = ProfName(aBuf, aMax, n, t);
		}
	thrs.Signal();
	DObjectCon& chks = *cons[EChunk];
	chks.Wait();
	for (TInt i = 0; i < chks.Count(); ++i)
		{
		DChunk* c = (DChunk*)chks[i];
		n = ProfPut(aBuf, aMax, n, "C ");
		n = ProfHex(aBuf, aMax, n, c->iOwningProcess ? c->iOwningProcess->iId : 0);
		n = ProfHex(aBuf, aMax, n, (TUint64)c->Size());
		n = ProfName(aBuf, aMax, n, c);
		}
	chks.Signal();
	n = ProfPut(aBuf, aMax, n, "M ");
	n = ProfHex(aBuf, aMax, n, Lp64FreeRamInBytes() >> 10);
	n = ProfHex(aBuf, aMax, n, (TUint64)K::Allocator->Size() >> 10);
	n = ProfPut(aBuf, aMax, n, "\n");
	NKern::ThreadLeaveCS();
	return n;
	}
// HOTSPOTS (PhoneLab 'H'): the sampler in a64_aboot.h; the 32-bit a64_glue.cpp's output lines (pdk lib/device/phlink):
//   S <samples> <idle> <lost> <ms per sample> / X <nthread> <pc> <hits> <lr> / W <nthread> <process> / <thread>
extern "C" { extern const TInt KA64HotSlots; extern volatile TBool gA64HotOn; extern TUint64 gA64HotThr[], gA64HotPc[], gA64HotLr[];
	extern TUint32 gA64HotHits[]; extern volatile TUint32 gA64HotSamples, gA64HotIdle, gA64HotLost; }
extern "C" void A64HotStart()
	{
	gA64HotOn = EFalse;
	__asm__ __volatile__("dsb sy" ::: "memory");
	for (TInt s = 0; s < 8192; ++s) { gA64HotThr[s] = gA64HotPc[s] = gA64HotLr[s] = 0; gA64HotHits[s] = 0; }
	gA64HotSamples = gA64HotIdle = gA64HotLost = 0;
	__asm__ __volatile__("dsb sy" ::: "memory");
	gA64HotOn = ETrue;
	}
extern "C" TInt A64HotStop(TUint8* aBuf, TInt aMax)
	{
	gA64HotOn = EFalse;
	__asm__ __volatile__("dsb sy" ::: "memory");
	TInt n = ProfPut(aBuf, aMax, 0, "S ");
	n = ProfHex(aBuf, aMax, n, gA64HotSamples);
	n = ProfHex(aBuf, aMax, n, gA64HotIdle);
	n = ProfHex(aBuf, aMax, n, gA64HotLost);
	n = ProfHex(aBuf, aMax, n, 2);
	n = ProfPut(aBuf, aMax, n, "\n");
	for (TInt s = 0; s < 8192; ++s)
		if (gA64HotHits[s])
			{
			n = ProfPut(aBuf, aMax, n, "X ");
			n = ProfHex(aBuf, aMax, n, gA64HotThr[s]);
			n = ProfHex(aBuf, aMax, n, gA64HotPc[s]);
			n = ProfHex(aBuf, aMax, n, gA64HotHits[s]);
			n = ProfHex(aBuf, aMax, n, gA64HotLr[s]);
			n = ProfPut(aBuf, aMax, n, "\n");
			}
	NKern::ThreadEnterCS();
	DObjectCon& thrs = *Kern::Containers()[EThread];
	thrs.Wait();
	for (TInt i = 0; i < thrs.Count(); ++i)
		{
		DThread* t = (DThread*)thrs[i];
		n = ProfPut(aBuf, aMax, n, "W ");
		n = ProfHex(aBuf, aMax, n, (TUint64)&t->iNThread);
		if (t->iOwningProcess)
			{
			TBuf8<KMaxKernelName> pn;
			t->iOwningProcess->Name(pn);
			for (TInt j = 0; j < pn.Length() && n < aMax - 1; ++j) aBuf[n++] = pn[j];
			}
		n = ProfPut(aBuf, aMax, n, " / ");
		n = ProfName(aBuf, aMax, n, t);
		}
	thrs.Signal();
	NKern::ThreadLeaveCS();
	return n;
	}
// THREAD DUMP (the 32-bit a64_glue.cpp's, for the arm64 frame): per thread its name, DThread::iMState, the object it
// waits on, and for a user thread blocked in an exec call its pc / lr / sp and the top of its user stack, from the
// EL0 entry frame at the top of its supervisor stack (nkern/vectors.S SAVE_EL0: 36 words, x30 [30], ELR [31],
// SPSR [32], SP_EL0 [33])
extern "C" void Lp64RomWhere(const char* aWhat, TUint64 aAddr);	// kernel-lp64 p64rom.inc: "[where] what = dll+off"
extern "C" void A64ThreadDump()
	{
	Kern::Printf("[dump] ===== thread dump =====");
	DObjectCon& threads = *Kern::Containers()[EThread];
	NKern::ThreadEnterCS();
	threads.Wait();
	for (TInt i = 0; i < threads.Count(); ++i)
		{
		DThread* t = (DThread*)threads[i];
		TBuf8<KMaxFullName> name; t->FullName(name);
		TBuf8<64> wn;
		if (t->iWaitObj) ((DObject*)t->iWaitObj)->Name(wn);
		const TUint ms = (TUint)t->iWaitLink.iSpare1;
		NThread& nt = t->iNThread;
		const TUint64* f = 0;
		if (t->iThreadType == EThreadUser && nt.iStackBase && ms != DThread::EDead)
			{
			f = (const TUint64*)((TUint8*)nt.iStackBase + nt.iStackSize) - 36;
			if ((f[32] & 0xf) != 0) f = 0;				// SPSR M[3:0] = 0: an EL0 frame (blocked in an exec call)
			}
		if (!f)
			{
			Kern::Printf("[dump] %S ms=0x%x%s%S", &name, ms, t->iWaitObj ? " waits on " : "", &wn);
			continue;
			}
		// the 32-bit format (PhoneLab pdk lib/device/phlink/threads.go parses it): 0x values, the head line with
		// pc/lr/sp, the stack words as continuation lines that start with a space (" s=0x..." per word)
		if (f[32] & 0x10)
			{	// an AArch32 (32-bit app) frame: lr = x14, sp = x13; its memory is the process's at 4 GB + address
			const TUint32 sp32 = (TUint32)f[13];
			Kern::Printf("[dump] %S ms=0x%x%s%S pc=0x%lx lr=0x%lx sp=0x%lx aarch32", &name, ms,
				t->iWaitObj ? " waits on " : "", &wn, f[31] & 0xffffffffu, f[14] & 0xffffffffu, (TUint64)sp32);
			TUint32 s32[32];
			if (Kern::ThreadRawRead(t, (const TAny*)((TUint64)sp32 + 0x100000000ull), s32, sizeof(s32)) == KErrNone)
				for (TUint k = 0; k < 32; k += 4)
					Kern::Printf(" s=0x%x s=0x%x s=0x%x s=0x%x", s32[k], s32[k + 1], s32[k + 2], s32[k + 3]);
			continue;
			}
		Kern::Printf("[dump] %S ms=0x%x%s%S pc=0x%lx lr=0x%lx sp=0x%lx", &name, ms, t->iWaitObj ? " waits on " : "",
			&wn, f[31], f[30], f[33]);
		TUint64 stk[16];
		const TBool sok = Kern::ThreadRawRead(t, (const TAny*)f[33], stk, sizeof(stk)) == KErrNone;
		if (sok)
			for (TUint k = 0; k < 16; k += 4)
				Kern::Printf(" s=0x%lx s=0x%lx s=0x%lx s=0x%lx", stk[k], stk[k + 1], stk[k + 2], stk[k + 3]);
		Lp64RomWhere("pc", f[31]); Lp64RomWhere("lr", f[30]);
		if (sok)
			for (TUint k = 0; k < sizeof(stk) / sizeof(stk[0]); ++k)
				Lp64RomWhere("s", stk[k]);						// the callers on its user stack, named
		}
	threads.Signal();
	NKern::ThreadLeaveCS();
	Kern::Printf("[dump] ===== end =====");
	}

// the start (a64_dispglue.cpp Arm64StartInput, after the display): the USB device controller under the USB client
// PIL, then the CDC ACM debug link
extern "C" void A64PhLinkStartAll()
	{
	// which slot this is, in the 32-bit a64_glue.cpp's words (A64SlotBootInfo): PhoneLab files the boot by this line
	TUint32 c[4];
	if (!CtlRead(c) || c[0] != KCtlMagic)
		Kern::Printf("[EKERN][slot] running slot A (no slot B)");
	else
		Kern::Printf("[EKERN][slot] %s, slot B len=%08x", c[1] == KStTrying ? "running slot B (one-shot boot)" :
			c[1] == KStGood ? "running slot B (good)" :
			c[1] == KStBad ? "running slot A (back from slot B's one-shot boot)" : "running slot A", c[2]);
	AbBootInfo();
	TInt r;
#ifdef A64_USBHOST
	// the USB host first, as the 32-bit a64_glue.cpp starts it (the modem on USB1)
	r = InitExtension_usbhost();
	Kern::Printf("[EKERN][usb] usbhost (FreeBSD EHCI/OHCI on USB1) InitExtension r=%d", r);
#endif
	r = InitExtension_usbcc();
	Kern::Printf("[phlink64] usbcc (A64 MUSB PSL + PIL) InitExtension r=%d", r);
	if (r == KErrNone)
		{
		r = PhLinkStart();
		gA64UartDrop = 1;	// a64_hw.h kputc: the UART no longer waits
		Kern::Printf("[phlink64] phlink (CDC ACM debug link) r=%d", r);
		}
	}
