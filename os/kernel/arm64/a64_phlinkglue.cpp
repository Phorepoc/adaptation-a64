// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_phlinkglue.cpp -- the arm64 kernel's side of the debug link (A64_USB=1): the hooks the 32-bit a64_glue.cpp gives
// phlink.cpp, and its start. In this first step the link carries the log, the screen (a64_display.cpp's
// A64DisplayCaptureSource) and the R and D commands; slot upload, the profiler, hotspots and the file
// service answer KErrNotSupported until they are ported.
// Provenance: basis: adaptation-a64 os/src/phorepoc-arm/a64/specific/a64_glue.cpp (the 32-bit hooks). derived: new
//   code (Phorepoc).
#include <kernel/kern_priv.h>

TInt InitExtension_usbcc();					// a64_usbcc.cpp (renamed)
extern "C" TInt PhLinkStart();				// phlink.cpp
extern "C" void A64BoardReboot();			// a64_aboot.h: SD log flush + PSCI reset

static volatile TBool LinkSeen;
extern "C" void A64UsbLinkUp() { LinkSeen = ETrue; }
extern "C" void A64WatchdogReboot() { A64BoardReboot(); }
// not ported yet
extern "C" TInt A64SlotUploadBegin(TUint, TUint) { return KErrNotSupported; }
extern "C" TInt A64SlotUploadData(const TUint8*, TInt) { return KErrNotSupported; }
extern "C" TInt A64SlotUploadEnd(TUint*) { return KErrNotSupported; }
extern "C" TInt A64SlotHashBlocks(TUint, TUint32*, TInt) { return KErrNotSupported; }
extern "C" TInt A64SlotPatchBegin(TUint, TUint) { return KErrNotSupported; }
extern "C" TInt A64SlotPatchEnd() { return KErrNotSupported; }
extern "C" TInt A64SlotCommit(TUint, TUint32, TUint32*) { return KErrNotSupported; }
extern "C" TInt A64SlotRearm() { return KErrNotSupported; }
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
extern "C" TInt PhFsSubmit(TInt, const TUint8*, TInt) { return KErrNotSupported; }
extern "C" void PhFsInstall() {}

// the start (a64_dispglue.cpp Arm64StartInput, after the display): the USB device controller under the USB client
// PIL, then the CDC ACM debug link
extern "C" void A64PhLinkStartAll()
	{
	TInt r = InitExtension_usbcc();
	Kern::Printf("[phlink64] usbcc (A64 MUSB PSL + PIL) InitExtension r=%d", r);
	if (r == KErrNone)
		{
		r = PhLinkStart();
		Kern::Printf("[phlink64] phlink (CDC ACM debug link) r=%d", r);
		}
	}
