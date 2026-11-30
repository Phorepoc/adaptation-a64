// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_phlinkglue.cpp -- the arm64 kernel's side of the debug link (A64_USB=1): the hooks the 32-bit a64_glue.cpp gives
// phlink.cpp, and its start. In this first step the link carries the log, the screen (a64_display.cpp's
// A64DisplayCaptureSource) and the R command; slot upload, the profiler, hotspots, the thread dump and the file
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
extern "C" void A64ThreadDump() { Kern::Printf("[phlink64] thread dump: not ported"); }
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
