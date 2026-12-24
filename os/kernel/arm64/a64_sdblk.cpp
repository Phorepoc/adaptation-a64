// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_sdblk.cpp -- the AArch64 LP64 sibling of os/src/phorepoc-arm/a64/blk/a64sdblk.cpp (the 32-bit A64 driver): a
// block device on the SD card = Syborg's NVMemory media driver (syborg_mednvmemory.cpp; phe_mednvmemory.cpp below = it with the transfer engine rewritten)
// over SMHC0 PIO. Built twice by the board.env fragment beside it, under the entry names adaptation-arm64
// board/am_media.cpp starts: InitExtension_nvmem / CreatePhysicalDevice_nvmem = C: (local drive 1) and, with
// -DA64SDBLK_E, InitExtension_nvmemE / CreatePhysicalDevice_nvmemE = E: (local drive 2).
// Where each drive lives on the card is the board's card layout, from its board.env:
//   A64SD_C_START, A64SD_C_SECTORS   C: = a raw sector range of its own (formatted empty by ESTART on first boot)
//   A64SD_E_MBR_PART                 E: = the FAT partition in that MBR entry (0-based), shared with other images
// Each copy writes only inside its own range. Changes from the 32-bit driver: no read cache / histograms / DMA (PIO
// multi-block only), a 64-bit transfer-buffer address (TPhysAddr), the SD code inline (the 32-bit one lives in
// a64_glue.cpp), Kern::Printf.
// Provenance: basis: a64sdblk.cpp + a64_glue.cpp SdMulti/SdReadSector (Phorepoc); the A64 user manual (SMHC).
//   derived: adapted (Phorepoc). not-read: Linux sunxi-mmc (only as the 32-bit driver's comments cite it).
#include "locmedia.h"
#include "platform.h"
#include <kernel/kern_priv.h>
#include <assp.h>
#include <mmboot.h>	// KPrimaryIOBase
#include "syborg_mednvmemory.h"

const TUint KHwNVMemoryDevice = 0;		// the driver's base argument: unused by the model
#if !defined(A64SD_C_START) || !defined(A64SD_C_SECTORS) || !defined(A64SD_E_MBR_PART)
#error "a64_sdblk.cpp: the board's card layout (A64SD_C_START, A64SD_C_SECTORS, A64SD_E_MBR_PART) comes from its board.env"
#endif
const TInt KMbrPart = A64SD_E_MBR_PART;	// E:'s MBR entry
const TUint KC64Start = A64SD_C_START, KC64Sectors = A64SD_C_SECTORS;
const TBool KWritable = ETrue;
static TUint WriteLo, WriteHi;			// the only sectors this copy may write (set from its partition)
#ifdef A64SDBLK_E
#define SDBLK_NAME "[sdblk64 E:] "
#define SdNvInterrupt SdNvInterruptE
#else
#define SDBLK_NAME "[sdblk64] "
#endif
static inline TBool IsFatType(TUint8 t) { return t == 0x06 || t == 0x0E || t == 0x0B || t == 0x0C; }

/* ---- SMHC0 PIO (a64_glue.cpp: SdMulti / SdReadSector), polled, under one fast mutex ---- */
static volatile TUint32* const Smhc = (volatile TUint32*)(KPrimaryIOBase + 0x01C0F000u);	// a64_aboot.h maps it
enum { KSdGctl = 0x00, KSdTmout = 0x08, KSdBlkSz = 0x10, KSdBytCnt = 0x14, KSdCmd = 0x18, KSdArg = 0x1C, KSdRint = 0x38,
	   KSdStatus = 0x3C, KSdFifo = 0x200 };
const TUint32 KSdRintDataOver = 1u << 3, KSdRintAutoCmdDone = 1u << 14, KSdRintErrors = 0xBBC2u | (1u << 10);
const TUint32 KSdStatusFifoEmpty = 1u << 2, KSdStatusFifoFull = 1u << 3, KSdStatusCardBusy = 1u << 9;
const TUint KSdMultiMax = 256;
static inline volatile TUint32& Sd(TUint aOffset) { return Smhc[aOffset >> 2]; }
static TUint64 Cnt() { TUint64 v; __asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(v)); return v; }
static TUint64 Frq() { TUint64 v; __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(v)); return v; }
extern "C" void A64WdogFeed();				// a64_aboot.h: restart the trial watchdog's count
static TBool SdWaitClear(TUint aOffset, TUint32 aMask)
	{
	const TUint64 end = Cnt() + Frq() * 2;
	while (Cnt() < end) if (!(Sd(aOffset) & aMask)) return ETrue;
	return EFalse;
	}
static TBool SdWaitFifo(TUint32 aMask)		// wait while the FIFO status bit aMask is set (empty on read, full on write)
	{
	const TUint64 end = Cnt() + Frq() * 2;
	while ((Sd(KSdStatus) & aMask) && !(Sd(KSdRint) & KSdRintErrors) && Cnt() < end) {}
	return !(Sd(KSdStatus) & aMask);
	}
static TUint32 SdWaitRint(TUint32 aWant)
	{
	const TUint64 end = Cnt() + Frq() * 2;
	TUint32 r = 0;
	while (Cnt() < end) { r = Sd(KSdRint); if ((r & KSdRintErrors) || (r & aWant) == aWant) break; }
	return r;
	}
static void SdRecover()
	{
	Sd(KSdGctl) |= (1u << 1) | (1u << 2);				// FIFO + DMA reset
	SdWaitClear(KSdGctl, (1u << 1) | (1u << 2));
	Sd(KSdRint) = 0xFFFFFFFFu;
	}
// one CMD18 (read multiple, auto CMD12) of aCount sectors into aBuf, PIO through the FIFO
static TBool SdReadMulti(TUint aSector, TUint aCount, TUint32* aBuf)
	{
	if (!SdWaitClear(KSdStatus, KSdStatusCardBusy)) return EFalse;
	Sd(KSdGctl) = (Sd(KSdGctl) & ~(1u << 5)) | (1u << 31);	// no DMA; FIFO through the CPU (AHB)
	Sd(KSdTmout) = (0x800000u << 8) | 0x40u;
	Sd(KSdRint) = 0xFFFFFFFFu;
	Sd(KSdBlkSz) = 512; Sd(KSdBytCnt) = aCount * 512; Sd(KSdArg) = aSector;
	// START | WAIT_PRE_OVER | SEND_AUTO_STOP | DATA_EXPIRE | CHECK_RESPONSE_CRC | RESP_EXPIRE | CMD18
	Sd(KSdCmd) = (1u << 31) | (1u << 13) | (1u << 12) | (1u << 9) | (1u << 8) | (1u << 6) | 18;
	TBool ok = ETrue;
	for (TUint w = 0; w < aCount * 128 && ok; ++w)
		{
		ok = SdWaitFifo(KSdStatusFifoEmpty);
		if (ok) aBuf[w] = Sd(KSdFifo);
		}
	const TUint32 want = KSdRintDataOver | KSdRintAutoCmdDone;
	const TUint32 r = ok ? SdWaitRint(want) : Sd(KSdRint);
	ok = ok && !(r & KSdRintErrors) && (r & want) == want;
	Sd(KSdRint) = 0xFFFFFFFFu;
	if (!ok) { SdRecover(); return EFalse; }
	return SdWaitClear(KSdStatus, KSdStatusCardBusy);
	}
// one CMD25 (write multiple, auto CMD12) of aCount sectors from aBuf (a64_glue.cpp SdMulti, the write side)
static TBool SdWriteMulti(TUint aSector, TUint aCount, const TUint32* aBuf, TUint aLo, TUint aHi)
	{
	if (!aHi || aSector < aLo || aSector + aCount > aHi) return EFalse;	// never outside the caller's range (this copy's partition)
	if (!SdWaitClear(KSdStatus, KSdStatusCardBusy)) return EFalse;
	// no reset may cut an SD write (a card left busy sends the boot ROM past the SD card): the trial watchdog is fed
	// right before every write, and a write gives up after 3 s of data -- far inside the watchdog's 16 s
	A64WdogFeed();
	const TUint64 deadline = Cnt() + Frq() * 3;
	Sd(KSdGctl) = (Sd(KSdGctl) & ~(1u << 5)) | (1u << 31);
	Sd(KSdTmout) = (0x800000u << 8) | 0x40u;
	Sd(KSdRint) = 0xFFFFFFFFu;
	Sd(KSdBlkSz) = 512; Sd(KSdBytCnt) = aCount * 512; Sd(KSdArg) = aSector;
	// START | WAIT_PRE_OVER | SEND_AUTO_STOP | WRITE | DATA_EXPIRE | CHECK_RESPONSE_CRC | RESP_EXPIRE | CMD25
	Sd(KSdCmd) = (1u << 31) | (1u << 13) | (1u << 12) | (1u << 10) | (1u << 9) | (1u << 8) | (1u << 6) | 25;
	TBool ok = ETrue;
	for (TUint w = 0; w < aCount * 128 && ok; ++w)
		{
		ok = SdWaitFifo(KSdStatusFifoFull) && ((w & 127) || Cnt() < deadline);
		if (ok) Sd(KSdFifo) = aBuf[w];
		}
	const TUint32 want = KSdRintDataOver | KSdRintAutoCmdDone;
	const TUint32 r = ok ? SdWaitRint(want) : Sd(KSdRint);
	ok = ok && !(r & KSdRintErrors) && (r & want) == want;
	Sd(KSdRint) = 0xFFFFFFFFu;
	if (!ok) { SdRecover(); return EFalse; }
	return SdWaitClear(KSdStatus, KSdStatusCardBusy);
	}
// ONE mutex for both copies of this file (C: and E:): with one each, a thread of one copy could spin in SdOwn below for
// a controller whose owner -- the other copy's thread, pre-empted mid-transfer on the same core -- never runs again
#ifdef A64SDBLK_E
extern NFastMutex gA64SdMutex;
#else
NFastMutex gA64SdMutex;
#endif
extern "C" volatile TUint64 gA64SdOwner;		// a64_aboot.h: shared with the tick ISR's SD log flush
static void SdOwn()
	{	// (no deadlock with the tick ISR on this core: it only try-takes; a flush running on another core ends soon)
	while (__atomic_exchange_n(&gA64SdOwner, 1, __ATOMIC_ACQUIRE))
		__asm__ __volatile__("yield");
	}
static void SdFree() { __atomic_store_n(&gA64SdOwner, 0, __ATOMIC_RELEASE); }
extern "C" void A64SdTraffic(TUint aWrite, TUint aSector, TUint aCount, TUint aDone);	// a64_aboot.h
// (aLo, aHi = the only sectors the write may touch: this copy's partition, or the slot writer's range -- A64SdSlotIo)
static TBool SdWrite(TUint aSector, TUint aCount, const TUint32* aBuf, TUint aLo = WriteLo, TUint aHi = WriteHi)
	{
	TBool ok = ETrue;
	for (TUint done = 0; done < aCount && ok; )
		{
		const TUint n = aCount - done < KSdMultiMax ? aCount - done : KSdMultiMax;
		NKern::FMWait(&gA64SdMutex);
		SdOwn();
		A64SdTraffic(1, aSector + done, n, 0);
		// feed -> transfer -> done as one unit no other thread can stretch: pre-emption locked (each try <= 3 s)
		NKern::Lock();
		ok = SdWriteMulti(aSector + done, n, aBuf + done * 128, aLo, aHi);
		NKern::Unlock();
		if (!ok)
			{
			NKern::Lock();
			ok = SdWriteMulti(aSector + done, n, aBuf + done * 128, aLo, aHi);
			NKern::Unlock();
			}
		A64SdTraffic(1, aSector + done, n, 1);
		SdFree();
		NKern::FMSignal(&gA64SdMutex);
		done += n;
		}
	return ok;
	}
static TBool SdRead(TUint aSector, TUint aCount, TUint32* aBuf)
	{
	TBool ok = ETrue;
	for (TUint done = 0; done < aCount && ok; )
		{
		const TUint n = aCount - done < KSdMultiMax ? aCount - done : KSdMultiMax;
		NKern::FMWait(&gA64SdMutex);
		SdOwn();
		A64SdTraffic(0, aSector + done, n, 0);
		ok = SdReadMulti(aSector + done, n, aBuf + done * 128);
		if (!ok) ok = SdReadMulti(aSector + done, n, aBuf + done * 128);	// one retry after the recovery
		A64SdTraffic(0, aSector + done, n, 1);
		SdFree();
		NKern::FMSignal(&gA64SdMutex);
		done += n;
		}
	return ok;
	}

#ifndef A64SDBLK_E
/* ---- the debug link's slot writer (a64_phlinkglue.cpp: phlink upload / delta patch / commit / rearm) ----
   The card layout of the 32-bit a64_glue.cpp (tools/phorepoc-arm/sd_layout.py, boot.cmd): the boot-control sector
   {'PHSL', state, len, sum} and slot B. This kernel's C: window (A64SD_C_START) lies inside slot B's 1 GiB, after the
   image: the slot writer stops before it. Nothing else is reachable through here -- never slot A, never a partition. */
extern "C" const TUint KA64CtlSector = 6144;
extern "C" const TUint KA64SlotBSector = 0x220000;
extern "C" const TUint KA64SlotBEnd = (TUint)A64SD_C_START > 0x220000u ? (TUint)A64SD_C_START : 0x220000u + (0x40000000u >> 9);
// slot A (raw 0x20000..0x220000) exists on A/B (production) cards only; a64_phlinkglue.cpp sets this once it has read
// the control sector's 'PHAB' record (on a dev card the range is the unused gap after P1)
extern "C" volatile TBool gA64SlotAOk = EFalse;
extern "C" const TUint KA64SlotASector = 0x20000;
extern "C" TBool A64SdSlotIo(TUint aSector, TUint aCount, TUint32* aBuf, TBool aWrite)
	{
	TUint lo = KA64SlotBSector, hi = KA64SlotBEnd;
	if (gA64SlotAOk && aSector >= KA64SlotASector && aSector < KA64SlotBSector)
		{ lo = KA64SlotASector; hi = KA64SlotBSector; }
	if (aSector == KA64CtlSector && aCount == 1)
		{ lo = KA64CtlSector; hi = KA64CtlSector + 1; }
	if (aCount == 0 || aSector < lo || aSector > hi || aCount > hi - aSector)
		return EFalse;
	return aWrite ? SdWrite(aSector, aCount, aBuf, lo, hi) : SdRead(aSector, aCount, aBuf);
	}
#endif

/* ---- the Syborg NVMemory device model (a64sdblk.cpp) ---- */
static struct
	{
	TBool iInit;
	TUint iStart, iSectors;
	TPhysAddr iShared;
	TUint32 iSharedSize, iOffset, iSize, iDirection, iMoved, iFails, iDone, iFmtSkipped;
	TBool iFormatting;				// a FORMAT request's zero-fill is in the buffer (the hooks at the bottom)
	DPlatChunkHw* iBufChunk;
	TUint32* iBuf;
	TIsr iIsr;
	TAny* iIsrPtr;
	} S;

static void SdDone() { if (S.iIsr) S.iIsr(S.iIsrPtr); }		// the completion "interrupt" (the driver's own Isr)

class SdNvInterrupt
	{
public:
	static TInt Bind(TInt, TIsr aIsr, TAny* aPtr) { S.iIsr = aIsr; S.iIsrPtr = aPtr; return KErrNone; }
	static TInt Unbind(TInt) { S.iIsr = 0; return KErrNone; }
	static TInt Enable(TInt) { return KErrNone; }
	static TInt Disable(TInt) { return KErrNone; }
	static TInt Clear(TInt) { return KErrNone; }
	};

// (both copies, 2026-12-17: C:'s phorepoc.ini clamp needs the card size too)
// the card's size in sectors from its CSD (CMD7 deselect, CMD3 RCA, CMD9 CSD, CMD7 select: the 32-bit a64_glue.cpp
// A64SdCardSectors); 0 = could not tell. SDHC/SDXC (CSD v2) only, as every card the phone takes.
static TBool SdCommand(TUint32 aCmd, TUint32 aArg)
	{
	Sd(KSdRint) = 0xFFFFFFFFu;
	Sd(KSdArg) = aArg;
	Sd(KSdCmd) = (1u << 31) | (1u << 13) | aCmd;			// START | WAIT_PRE_OVER
	const TUint32 r = SdWaitRint(1u << 2);					// command done
	Sd(KSdRint) = 0xFFFFFFFFu;
	return (r & (1u << 2)) && !(r & KSdRintErrors);
	}
static TUint SdCardSectors()
	{
	const TUint32 KResp = 1u << 6, KLong = 1u << 7, KCrc = 1u << 8;
	NKern::FMWait(&gA64SdMutex);
	SdOwn();								// (the tick's SD log flush must not cut into the CMD7 .. CMD7 sequence)
	TUint32 csd[4] = { 0, 0, 0, 0 }, rca = 0;
	TBool ok = SdWaitClear(KSdStatus, KSdStatusCardBusy) && SdCommand(7, 0);
	if (ok) ok = SdCommand(KResp | KCrc | 3, 0);
	if (ok)
		{
		rca = Sd(0x20) & 0xFFFF0000u;
		ok = rca != 0 && SdCommand(KResp | KLong | KCrc | 9, rca);
		if (ok) for (TInt i = 0; i < 4; ++i) csd[i] = Sd(0x20 + 4 * i);
		}
	const TBool sel = rca && SdCommand(KResp | KCrc | 7, rca) && SdWaitClear(KSdStatus, KSdStatusCardBusy);
	SdFree();
	NKern::FMSignal(&gA64SdMutex);
	Kern::Printf(SDBLK_NAME "csd rca %x selected %d csd %08x %08x %08x %08x", rca, sel, csd[3], csd[2], csd[1], csd[0]);
	if (!(ok && sel && (csd[3] >> 30) == 1)) return 0;
	return ((((csd[2] & 0x3F) << 16) | (csd[1] >> 16)) + 1) * 1024;
	}

// PRODUCTION CARDS (2026-12-17, sd_layout.py PHOREPOC_CARD_LAYOUT=production): C: is the MBR's P3, which starts at this
// kernel's C: sector (A64SD_C_START) -- its SIZE comes from the MBR (phorepoc.ini may change it), not A64SD_C_SECTORS.
// A dev card's P3 lies elsewhere (the 32-bit C:): the fixed window. Returns C:'s sector count.
static TUint CSectorsFromMbr(const TUint32* aMbr)
	{
	const TUint8* m = (const TUint8*)aMbr;
	const TUint8* p3 = m + 446 + 16 * 2;
	const TUint start = p3[8] | (p3[9] << 8) | (p3[10] << 16) | ((TUint)p3[11] << 24);
	const TUint size = p3[12] | (p3[13] << 8) | (p3[14] << 16) | ((TUint)p3[15] << 24);
	if (m[510] == 0x55 && m[511] == 0xAA && IsFatType(p3[4]) && start == KC64Start && size)
		return size;
	return KC64Sectors;
	}

#ifndef A64SDBLK_E
// PHOREPOC.INI on a production card (the 32-bit a64sdblk.cpp PhorepocIni, same rules): boot.cmd copied P1's
// phorepoc.ini into the control sector at +0x100 on the card's first boot; applied to the MBR once, then cleared.
//   c_size_mib=<MiB> (never a multiple of 4096: one MiB less)   e=rest | none
static TUint IniDec(const char* aP, const char* aEnd)
	{
	TUint v = 0;
	while (aP < aEnd && *aP >= '0' && *aP <= '9' && v < 0x10000000u) v = v * 10 + (TUint)(*aP++ - '0');
	return v;
	}
static TBool IniKey(const char* aP, const char* aEnd, const char* aKey, const char*& aVal)
	{
	while (*aKey && aP < aEnd && *aP == *aKey) { ++aP; ++aKey; }
	if (*aKey) return EFalse;
	while (aP < aEnd && (*aP == ' ' || *aP == '\t')) ++aP;
	if (aP >= aEnd || *aP != '=') return EFalse;
	++aP;
	while (aP < aEnd && (*aP == ' ' || *aP == '\t')) ++aP;
	aVal = aP;
	return ETrue;
	}
static void PhorepocIni(TUint32* aMbr)
	{
	const TUint KCtl = 6144, KIni = 0x100;
	TUint32 ctl[128];
	if (!SdRead(KCtl, 1, ctl)) return;
	char* t = (char*)ctl + KIni;
	if (!t[0]) return;
	const char* end = t + 0xFF;
	TUint cmib = 0;
	TInt eNone = -1;
	for (const char* q = t; q < end && *q; )
		{
		while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) ++q;
		const char* v;
		if (IniKey(q, end, "c_size_mib", v)) cmib = IniDec(v, end);
		else if (IniKey(q, end, "e", v)) eNone = (v + 4 <= end && v[0] == 'n' && v[1] == 'o' && v[2] == 'n' && v[3] == 'e') ? 1 : 0;
		while (q < end && *q && *q != '\n') ++q;
		}
	TUint8* w = (TUint8*)aMbr + 446;
	const TUint p3Start = w[32 + 8] | (w[32 + 9] << 8) | (w[32 + 10] << 16) | ((TUint)w[32 + 11] << 24);
	TUint cSectors = CSectorsFromMbr(aMbr);
	TBool changed = EFalse;
	if (p3Start == KC64Start)
		{
		const TUint card = SdCardSectors();
		if (cmib && card > p3Start + 2 * 2048)
			{
			if ((cmib & 4095) == 0) --cmib;
			const TUint maxMib = (card - p3Start) / 2048 - 1;
			if (cmib > maxMib) cmib = maxMib;
			cSectors = cmib * 2048;
			for (TInt i = 0; i < 4; ++i) w[32 + 12 + i] = (TUint8)(cSectors >> (8 * i));
			changed = ETrue;
			}
		const TUint eStart = p3Start + cSectors + 2048;
		if (eNone == 1) { for (TInt i = 0; i < 16; ++i) w[48 + i] = 0; changed = ETrue; }
		else if (changed && w[48 + 4])
			for (TInt i = 0; i < 4; ++i) { w[48 + 8 + i] = (TUint8)(eStart >> (8 * i)); w[48 + 12 + i] = 0; }
		TBool ok = ETrue;
		if (changed)
			{
			ok = SdWrite(0, 1, aMbr, 0, 1);
			if (ok && eNone != 1 && eStart + 0x40 < card)
				{
				static TUint32 zero[128];
				for (TUint i = 0; i < 0x40 && ok; ++i) ok = SdWrite(eStart + i, 1, zero, eStart, eStart + 0x40);
				}
			}
		Kern::Printf(SDBLK_NAME "phorepoc.ini: c_size_mib %d e_none %d -> C: sectors %x, E: start %x, ok %d", cmib, eNone,
			cSectors, eNone == 1 ? 0 : eStart, ok);
		}
	for (TInt i = 0; i < 0x100; ++i) t[i] = 0;
	SdWrite(KCtl, 1, ctl, KCtl, KCtl + 1);
	}
#endif

static void SdBlkInit()
	{
	if (S.iInit) return;
	S.iInit = ETrue;
#ifndef A64SDBLK_E
	S.iStart = KC64Start; S.iSectors = KC64Sectors;
	{	// a production card: C: = P3 (its size from the MBR, after phorepoc.ini); a dev card: the fixed window
	TUint32 mbr[128];
	if (SdRead(0, 1, mbr))
		{
		PhorepocIni(mbr);
		S.iSectors = CSectorsFromMbr(mbr);
		}
	}
	WriteLo = S.iStart; WriteHi = S.iStart + S.iSectors;
	Kern::Printf(SDBLK_NAME "C: = sectors %x + %x", S.iStart, S.iSectors);
#ifdef A64SD_C_ERASE
	// a test image that starts from an empty C:: zero the window's first A64SD_C_ERASE sectors (boot sector, FSInfo,
	// backup boot sector, start of the FAT), inside the write guard; the first mount then fails and ESTART formats it
	{
	static TUint32 zero[128 * 8];
	TBool ok = ETrue;
	for (TUint s = 0; ok && s < (TUint)(A64SD_C_ERASE); s += 8)
		ok = SdWrite(S.iStart + s, 8, zero);
	Kern::Printf(SDBLK_NAME "C: erased (first %d sectors): %s", (TInt)(A64SD_C_ERASE), ok ? "ok" : "FAILED");
	}
#endif
#else
	TUint32 mbr[128];
	if (!SdRead(0, 1, mbr)) { Kern::Printf(SDBLK_NAME "MBR read FAILED -- no medium"); return; }
	const TUint8* m = (const TUint8*)mbr;
	const TUint8* e = m + 446 + 16 * KMbrPart;
	if (m[510] != 0x55 || m[511] != 0xAA || !IsFatType(e[4]))
		{ Kern::Printf(SDBLK_NAME "no FAT partition P%d (type %x, signature %x)", KMbrPart + 1, e[4], m[510] | (m[511] << 8)); return; }
	S.iStart = e[8] | (e[9] << 8) | (e[10] << 16) | ((TUint)e[11] << 24);
	S.iSectors = e[12] | (e[13] << 8) | (e[14] << 16) | ((TUint)e[15] << 24);
	// E: must end at the end of the card. Size 0 = a new card ("to the end of the card": sd_layout.py): measure the
	// card and write E:'s size into the MBR, as the 32-bit a64sdblk.cpp does (2026-12-10: a new 64-bit card left E:
	// at 0 sectors and the media driver faulted on the zero size -> reset -> boot loop). Never a zero-size E:.
	{	// phorepoc.ini still pending (the C: driver applies it, possibly moving E:): no E: on this one boot
	TUint32 ctl[128];
	if (SdRead(6144, 1, ctl) && ((const char*)ctl)[0x100])
		{ Kern::Printf(SDBLK_NAME "phorepoc.ini not applied yet: no E: this boot"); S.iStart = 0; S.iSectors = 0; return; }
	}
	const TUint cEnd = KC64Start + CSectorsFromMbr(mbr);		// C:'s end: P3's on a production card, the fixed window else
	if (S.iSectors == 0 && S.iStart >= cEnd)
		{
		const TUint card = SdCardSectors();
		if (card > S.iStart + 2048)
			{
			S.iSectors = card - S.iStart;
			TUint8* w = (TUint8*)mbr + 446 + 16 * KMbrPart;
			for (TInt i = 0; i < 4; ++i) w[12 + i] = (TUint8)(S.iSectors >> (8 * i));
			const TBool ok = SdWrite(0, 1, mbr, 0, 1);
			Kern::Printf(SDBLK_NAME "P%d set to the end of the card: %x sectors, MBR write %s", KMbrPart + 1, S.iSectors, ok ? "ok" : "FAILED");
			if (!ok) S.iSectors = 0;
			}
		}
	if (S.iSectors == 0)
		{ Kern::Printf(SDBLK_NAME "P%d has no size (card not measured): no E:", KMbrPart + 1); S.iStart = 0; return; }
	// writable only when E: lies past C: (the 32-bit image's first boot writes E:'s real size into the MBR)
	if (S.iStart >= cEnd && S.iSectors) { WriteLo = S.iStart; WriteHi = S.iStart + S.iSectors; }
	Kern::Printf(SDBLK_NAME "P%d: type %x start %x sectors %x (%s)", KMbrPart + 1, e[4], S.iStart, S.iSectors,
		WriteHi ? "writable" : "READ-ONLY: not after C:");
#endif
	}

static void SdBlkExecute()
	{
	S.iMoved = 0;
	if (!S.iBuf && S.iShared)
		{
		NKern::ThreadEnterCS();
		TInt r = DPlatChunkHw::New(S.iBufChunk, S.iShared, S.iSharedSize, EMapAttrSupRw | EMapAttrFullyBlocking);
		NKern::ThreadLeaveCS();
		Kern::Printf("[sdblk64] transfer buffer phys %lx size %x mapped r %d", (unsigned long)S.iShared, S.iSharedSize, r);
		if (r == KErrNone) S.iBuf = (TUint32*)S.iBufChunk->LinearAddress();
		}
	const TBool write = S.iDirection == NVMEM_TRANSACTION_WRITE;
	if (S.iFormatting && write && S.iSize && S.iOffset + S.iSize <= S.iSectors)
		{	// (a64sdblk.cpp) a FAT full format's blanking: acknowledged, not written (an SD card needs no zero-fill; the
			// format's own boot sector / FATs / root directory come through ordinary writes after it)
		S.iMoved = S.iSize;
		if (S.iFmtSkipped++ == 0) Kern::Printf(SDBLK_NAME "format: zero-fill skipped from sector %x", S.iOffset);
		SdDone();
		return;
		}
	const TBool fits = S.iBuf && S.iSize && S.iOffset + S.iSize <= S.iSectors && S.iSize * KDiskSectorSize <= S.iSharedSize;
	if (fits && (write ? (KWritable && SdWrite(S.iStart + S.iOffset, S.iSize, S.iBuf)) : SdRead(S.iStart + S.iOffset, S.iSize, S.iBuf)))
		{
		S.iMoved = S.iSize;
		if (++S.iDone <= 4) Kern::Printf("[sdblk64] %s sector %x count %x ok", write ? "write" : "read", S.iOffset, S.iSize);
		}
	else if (++S.iFails <= 8)
		Kern::Printf("[sdblk64] %s REFUSED/FAILED sector %x count %x", write ? "write" : "read", S.iOffset, S.iSize);
	SdDone();
	}

#ifndef A64SDBLK_E
TBool BoardDiskPresent() { return ETrue; }	// am_media.cpp's gate
#endif

static TUint32 SdBlkReadReg(TUint32 /*aBase*/, TUint32 aReg)
	{
	SdBlkInit();
	switch (aReg)
		{
	case R_NVMEM_NV_MEMORY_SIZE: return S.iSectors;
	case R_NVMEM_STATUS: return S.iMoved;
	default: return 0;
		}
	}
static void SdBlkWriteReg(TUint32 /*aBase*/, TUint32 aReg, TPhysAddr aVal)	// 64-bit: the buffer address
	{
	SdBlkInit();
	switch (aReg)
		{
	case R_NVMEM_SHARED_MEMORY_BASE: S.iShared = aVal; break;
	case R_NVMEM_SHARED_MEMORY_SIZE: S.iSharedSize = (TUint32)aVal; break;
	case R_NVMEM_TRANSACTION_OFFSET: S.iOffset = (TUint32)aVal; break;
	case R_NVMEM_TRANSACTION_SIZE: S.iSize = (TUint32)aVal; break;
	case R_NVMEM_TRANSACTION_DIRECTION: S.iDirection = (TUint32)aVal; break;
	case R_NVMEM_TRANSACTION_EXECUTE: SdBlkExecute(); break;
	default: break;
		}
	}

#ifdef A64SDBLK_E
// the second copy of the driver (a64sdblk.cpp): its own names, its own media slot + local drive
#include "variantmediadef.h"
#define DPhysicalDeviceMediaNVMemory DPhysicalDeviceMediaNVMemoryE
#define DMediaDriverNVMemory DMediaDriverNVMemoryE
#define EFixedMedia1 EFixedMedia2
_LIT(KNVMemPddNameE, "Media.MEDNVMEMORY.E");
#define SetName(aName) SetName(&KNVMemPddNameE)
#undef NVMEM1_DRIVELIST
#define NVMEM1_DRIVELIST 2				// E: = local drive 2 (estart.txt)
#undef NVMEM1_DRIVENAME
#define NVMEM1_DRIVENAME "NVMemE"
#endif
// FORMAT = no zero-fill (as a64sdblk.cpp): memset is only in the driver's Format() (the zero buffer), and every
// real write first copies the client's data with ReadRemote: a memset marks "formatting", the next ReadRemote unmarks it
static inline void memclr8(TAny* aPtr, TInt aLen) { TUint8* p = (TUint8*)aPtr; while (aLen-- > 0) *p++ = 0; }
#define memset(aPtr, aVal, aLen) (S.iFormatting = ETrue, memclr8((aPtr), (aLen)))
#define ReadRemote(aDes, aOffset) ReadRemote((S.iFormatting = EFalse, (aDes)), (aOffset))
// the driver's DoCreate computes the size in 32 bits (a64sdblk.cpp: E: > 4 GiB came out modulo 4 GiB)
#define SetTotalSizeInBytes(aSize) SetTotalSizeInBytes((Int64)GetNVMemSize() << KDiskSectorShift)
// ...and DoCreate's zero check before it: a C: of exactly 4 or 8 GiB truncated to 0 and hit Kern::Fault("zero size nv
// memory array"). Declaration and definition say GetNVMemSize( void ), the one call GetNVMemSize(): the call becomes
// a 64-bit value, the function keeps its name and type.
#define GetNVMemSize(...) PhNvSize_ ## __VA_ARGS__
#define PhNvSize_void GetNVMemSize32(void)
#define PhNvSize_ ((Int64)GetNVMemSize32())
#ifdef A64SDBLK_E
// E: only: a P4 that could not be sized is logged, not Kern::Fault()ed -- a missing E: must not reset the phone
#define Fault(aMsg, aCode) Printf("[sdblk64 E:] %s (no E:)", aMsg)
#endif
#define ReadReg SdBlkReadReg
#define WriteReg SdBlkWriteReg
#define Interrupt SdNvInterrupt
#define EIntNVMemoryDevice 0
#include "../../src/phorepoc-arm/a64/blk/phe_mednvmemory.cpp"	// the upstream driver with a rewritten transfer engine
