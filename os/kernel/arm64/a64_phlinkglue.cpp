// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_phlinkglue.cpp -- the arm64 kernel's side of the debug link (A64_USB=1): the hooks the 32-bit a64_glue.cpp gives
// phlink.cpp, and its start. In this first step the link carries the log, the screen (a64_display.cpp's
// A64DisplayCaptureSource), the R and D commands and slot B (upload, delta patch, commit, rearm: a64_sdblk.cpp's
// A64SdSlotIo); the profiler and hotspots answer empty until they are ported. The file service is phfs_ldd.cpp (board.env).
// Provenance: basis: adaptation-a64 os/src/phorepoc-arm/a64/specific/a64_glue.cpp (the 32-bit hooks). derived: new
//   code (Phorepoc).
#include <kernel/kern_priv.h>

TInt InitExtension_usbcc();					// a64_usbcc.cpp (renamed)
#ifdef A64_USBHOST
TInt InitExtension_usbhost();				// usbhost/ekern/phe_usb_ekern.cpp: the FreeBSD USB host stack (board.env)
#endif
extern "C" TInt PhLinkStart();				// phlink.cpp
extern "C" void A64BoardReboot();			// a64_aboot.h: SD log flush + PSCI reset

static volatile TBool LinkSeen;
extern "C" void A64UsbLinkUp() { LinkSeen = ETrue; }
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
static TBool CtlWrite(TUint32 aState, TUint32 aLen, TUint32 aSum)
	{
	memclr(CtlBuf, sizeof(CtlBuf));
	CtlBuf[0] = KCtlMagic; CtlBuf[1] = aState; CtlBuf[2] = aLen; CtlBuf[3] = aSum;
	return A64SdSlotIo(KA64CtlSector, 1, CtlBuf, ETrue);
	}

// phlink 'B': arm slot B again (PENDING) for one more one-shot boot (boot.cmd); the caller reboots
extern "C" TInt A64SlotRearm()
	{
	TUint32 c[4];
	if (!CtlRead(c) || c[0] != KCtlMagic || c[2] == 0)
		return KErrNotFound;
	return CtlWrite(KStPending, c[2], c[3]) ? KErrNone : KErrGeneral;
	}

const TUint KUpRun = 128;					// sectors per SD write (64 KB) = the delta block size
const TUint KUpBytes = KUpRun * 512;
static TUint32 UpBuf[KUpRun * 128];
static TUint UpFill, UpLen, UpDone, UpSum, UpNext;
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
	UpReset(KA64SlotBSector, aLen);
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
	for (TUint sec = KA64SlotBSector; sec < UpNext; sec += KUpRun)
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
	TInt n = 0;
	for (TUint s = 0; s < sectors && n < aMax; s += KUpRun)
		{
		const TUint c = sectors - s < KUpRun ? sectors - s : KUpRun;
		if (!A64SdSlotIo(KA64SlotBSector + s, c, UpBuf, EFalse))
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
	UpReset(KA64SlotBSector + aOff / 512, aLen);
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
extern "C" TInt A64ProfileSnapshot(TUint8*, TInt) { return 0; }
extern "C" void A64HotStart() {}
extern "C" TInt A64HotStop(TUint8*, TInt) { return 0; }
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
			Kern::Printf("[dump] %S ms=%x%s%S", &name, ms, t->iWaitObj ? " waits on " : "", &wn);
			continue;
			}
		Kern::Printf("[dump] %S ms=%x%s%S pc=%lx lr=%lx sp=%lx", &name, ms, t->iWaitObj ? " waits on " : "", &wn,
			f[31], f[30], f[33]);
		Lp64RomWhere("pc", f[31]); Lp64RomWhere("lr", f[30]);
		TUint64 stk[16];
		if (Kern::ThreadRawRead(t, (const TAny*)f[33], stk, sizeof(stk)) == KErrNone)
			Kern::Printf("[dump]   s= %lx %lx %lx %lx %lx %lx %lx %lx %lx %lx %lx %lx %lx %lx %lx %lx", stk[0], stk[1],
				stk[2], stk[3], stk[4], stk[5], stk[6], stk[7], stk[8], stk[9], stk[10], stk[11], stk[12], stk[13], stk[14],
				stk[15]);
		if (Kern::ThreadRawRead(t, (const TAny*)f[33], stk, sizeof(stk)) == KErrNone)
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
		Kern::Printf("[phlink64] phlink (CDC ACM debug link) r=%d", r);
		}
	}
