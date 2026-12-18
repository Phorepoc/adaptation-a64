// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// pheupdagent.cpp -- the OTA update agent: the vendor half of the 2010 FOTA stack (sf.mw.remotemgmt fotaapplication).
// fotaserver (CFotaUpdate::UpdateL) writes update.req into its private folder and restarts with EFirmwareUpdate.
//  "pheupdagent apply"  (run by the startup adaptation's EExecuteReset when the reason is EFirmwareUpdate): parse
//      update.req, write the package (a raw system image, the release's -update image) through the "PheOta.A64" LDD
//      into the INACTIVE A/B slot -- the kernel reads it back, checks the word sum and arms its one trial boot -- and
//      leave a note of the slot it armed. The restart that follows boots the trial; its first "UI up" makes it active.
//  "pheupdagent result" (every start, from the SSM's non-critical list): with a note, the A/B record tells how the
//      trial went; update.resp {uint32 result, uint32 message length, message} reports it to fotaserver, which reads
//      it on its next start (CFotaUpdate::CheckUpdateResults / ExecuteUpdateResultFileL) and shows the outcome.
#include <e32base.h>
#include <e32debug.h>
#include <f32file.h>
#include <s32file.h>
#include <ezgzip.h>
#include "pheota_api.h"

_LIT(KFotaDir, "c:\\private\\102072C4\\");				// fotaserver's private folder (UID 0x102072C4)
_LIT(KUpdateReq, "c:\\private\\102072C4\\update.req");	// fotaupdate.h KUpdateRequestFile / KUpdateResultFile
_LIT(KUpdateResp, "c:\\private\\102072C4\\update.resp");
_LIT(KNote, "c:\\private\\E7015760\\armed.slot");		// this agent's own note: the slot it armed
_LIT(KNoteDir, "c:\\private\\E7015760\\");
_LIT(KUnpacked, "c:\\private\\E7015760\\update.img");		// a gzipped package, unpacked (deleted once written)
_LIT(KFotaDownloadFile, "c:\\system\\fota\\fotadownload.dd");	// fotaserver's download destination (fotadownload.h)

// fotaUpdateAgentComms.h InstallationResult
enum { UPD_OK = 0, UPD_INSTALL_REQUEST_IS_INVALID = 1, UPD_UPDATE_PACKAGE_IS_ABSENT = 2,
	UPD_UPDATE_PACKAGE_IS_CORRUPTED = 3, UPD_UPDATE_PACKAGE_CONTENTS_IS_INVALID = 4 };

static void Log(TRefByValue<const TDesC> aFmt, ...)
	{
	TBuf<200> b;
	VA_LIST l;
	VA_START(l, aFmt);
	b.AppendFormatList(aFmt, l);
	TBuf8<200> b8;
	b8.Copy(b);
	RDebug::Printf("[pheupdagent] %S", &b8);		// the 8-bit call: the 16-bit RDebug::Print never reaches the board's debug log
	}

static void WriteResultL(RFs& aFs, TUint32 aResult, const TDesC8& aMsg)
	{
	RFileWriteStream w;
	User::LeaveIfError(w.Replace(aFs, KUpdateResp, EFileWrite));
	CleanupClosePushL(w);
	w.WriteUint32L(aResult);
	w.WriteUint32L(aMsg.Length());
	w.WriteL(aMsg);
	w.CommitL();
	CleanupStack::PopAndDestroy(&w);
	Log(_L("update.resp result=%u"), aResult);
	}

// update.req (CFotaUpdate::UpdateL): int16 version 1, int32 count 1, int16 request id, int32 len (+1 for the null),
// the package path (UTF-16, len - 1 chars), int16 0
static TInt ReadRequestL(RFs& aFs, TFileName& aPackage)
	{
	RFileReadStream r;
	TInt err = r.Open(aFs, KUpdateReq, EFileRead | EFileShareReadersOnly);
	if (err != KErrNone)
		return err;
	CleanupClosePushL(r);
	const TInt16 version = r.ReadInt16L();
	const TInt32 count = r.ReadInt32L();
	r.ReadInt16L();
	const TInt32 len = r.ReadInt32L() - 1;
	if (version != 1 || count != 1 || len <= 0 || len > KMaxFileName)
		{
		CleanupStack::PopAndDestroy(&r);
		return KErrCorrupt;
		}
	aPackage.SetLength(len);
	for (TInt i = 0; i < len; ++i)
		aPackage[i] = r.ReadUint16L();
	CleanupStack::PopAndDestroy(&r);
	return KErrNone;
	}

static void GunzipL(RFs& aFs, const TDesC& aGz, RFile& aOut)
	{
	CEZGZipToFile* gz = CEZGZipToFile::NewLC(aFs, aGz, aOut);
	while (gz->InflateL())
		{
		}
	CleanupStack::PopAndDestroy(gz);
	}

static TInt ApplyL(RFs& aFs)
	{
	TFileName pkg;
	TInt err = ReadRequestL(aFs, pkg);
	if (err != KErrNone)
		{
		Log(_L("no valid update.req (%d)"), err);
		WriteResultL(aFs, UPD_INSTALL_REQUEST_IS_INVALID, _L8("the update request could not be read"));
		return err;
		}
	Log(_L("package %S"), &pkg);
	// update.req names the package store's <id>.swupd; a package served as a plain file (a release asset) is in
	// fotaserver's own download destination instead (CFotaDownload::CreateDownloadL's c:\system\fota\fotadownload.dd)
	TEntry entry;
	if (aFs.Entry(pkg, entry) != KErrNone && aFs.Entry(KFotaDownloadFile, entry) == KErrNone)
		{
		pkg = KFotaDownloadFile;
		Log(_L("package from the download file %S (%d bytes)"), &pkg, entry.iSize);
		}
	// a release's update asset is gzipped (the board's -update.img.gz): unpack it next to this agent's note. Told by
	// its magic (1f 8b), not the name: fotaserver's package store calls every package <id>.swupd
	TBool gzip = EFalse;
		{
		RFile g;
		if (g.Open(aFs, pkg, EFileRead | EFileShareReadersOnly) == KErrNone)
			{
			TBuf8<2> magic;
			gzip = g.Read(magic) == KErrNone && magic.Length() == 2 && magic[0] == 0x1F && magic[1] == 0x8B;
			g.Close();
			}
		}
	if (gzip)
		{
		aFs.MkDirAll(KNoteDir);
		RFile raw;
		err = raw.Replace(aFs, KUnpacked, EFileWrite);
		if (err == KErrNone)
			{
			CleanupClosePushL(raw);
			TRAP(err, GunzipL(aFs, pkg, raw));
			CleanupStack::PopAndDestroy(&raw);
			}
		if (err != KErrNone)
			{
			Log(_L("unpacking failed %d"), err);
			aFs.Delete(KUnpacked);
			WriteResultL(aFs, UPD_UPDATE_PACKAGE_IS_CORRUPTED, _L8("the update package could not be unpacked"));
			return err;
			}
		pkg = KUnpacked;
		}
	RFile f;
	err = f.Open(aFs, pkg, EFileRead | EFileShareReadersOnly);
	if (err != KErrNone)
		{
		WriteResultL(aFs, UPD_UPDATE_PACKAGE_IS_ABSENT, _L8("the update package is missing"));
		return err;
		}
	CleanupClosePushL(f);
	TInt size = 0;
	User::LeaveIfError(f.Size(size));
	RPheOta ota;
	User::LeaveIfError(ota.Open());
	CleanupClosePushL(ota);
	TPheOtaInfo info;
	User::LeaveIfError(ota.Info(info));
	if (size <= 0 || (size & 3) || (TUint32)size > info.iSlotMax)
		{
		WriteResultL(aFs, UPD_UPDATE_PACKAGE_CONTENTS_IS_INVALID, _L8("the update package is not a system image"));
		CleanupStack::PopAndDestroy(2, &f);
		return KErrCorrupt;
		}
	// the word sum first (the kernel checks the slot against it after the write)
	HBufC8* buf = HBufC8::NewLC(KPheOtaMaxChunk);
	TPtr8 p = buf->Des();
	TUint32 sum = 0;
	for (TInt off = 0; off < size; off += KPheOtaMaxChunk)
		{
		User::LeaveIfError(f.Read(off, p, KPheOtaMaxChunk));
		const TUint32* w = (const TUint32*)p.Ptr();
		for (TInt i = 0; i < p.Length() / 4; ++i)
			sum += w[i];
		}
	const TUint32 target = info.iAbCard ? (info.iActive == 0x42 ? 0x41 : 0x42) : 0x42;
	Log(_L("writing %d bytes (sum %08x) to slot %c"), size, sum, (TUint)target);
	err = ota.Begin(size, sum);
	for (TInt off = 0; err == KErrNone && off < size; off += KPheOtaMaxChunk)
		{
		err = f.Read(off, p, KPheOtaMaxChunk);
		if (err == KErrNone)
			err = ota.Data(p);
		}
	TUint32 back = 0;
	if (err == KErrNone)
		err = ota.End(back);
	CleanupStack::PopAndDestroy(3, &f);
	aFs.Delete(KUnpacked);					// (only there for a gzipped package)
	if (err != KErrNone)
		{
		Log(_L("write failed %d (sum back %08x)"), err, back);
		WriteResultL(aFs, UPD_UPDATE_PACKAGE_IS_CORRUPTED, _L8("writing the update failed"));
		return err;
		}
	aFs.MkDirAll(KNoteDir);
	RFile note;
	if (note.Replace(aFs, KNote, EFileWrite) == KErrNone)
		{
		TBuf8<4> t;
		t.Append((TUint8)target);
		note.Write(t);
		note.Close();
		}
	Log(_L("slot %c armed: the restart boots it once"), (TUint)target);
	return KErrNone;
	}

static TInt ResultL(RFs& aFs)
	{
	RFile note;
	if (note.Open(aFs, KNote, EFileRead) != KErrNone)
		return KErrNone;				// no update in flight
	TBuf8<4> t;
	note.Read(t);
	note.Close();
	if (t.Length() < 1)
		return aFs.Delete(KNote);
	const TUint32 target = t[0];
	RPheOta ota;
	User::LeaveIfError(ota.Open());
	TPheOtaInfo info;
	const TInt err = ota.Info(info);
	ota.Close();
	User::LeaveIfError(err);
	if (info.iTrialState == 2 && info.iTrial == target)
		return KErrNone;				// the trial is running and the UI is not up yet: decided on a later start
	if (info.iActive == target && info.iTrialState == 0)
		WriteResultL(aFs, UPD_OK, _L8("the update is installed"));
	else
		WriteResultL(aFs, UPD_UPDATE_PACKAGE_CONTENTS_IS_INVALID, _L8("the new system did not start; the previous one is running"));
	return aFs.Delete(KNote);
	}

static TInt MainL()
	{
	TBuf<16> cmd;
	User::CommandLine(cmd);
	cmd.TrimAll();
	RFs fs;
	User::LeaveIfError(fs.Connect());
	CleanupClosePushL(fs);
	fs.MkDirAll(KFotaDir);
	const TInt r = (cmd == _L("apply")) ? ApplyL(fs) : ResultL(fs);
	CleanupStack::PopAndDestroy(&fs);
	return r;
	}

GLDEF_C TInt E32Main()
	{
	__UHEAP_MARK;
	CTrapCleanup* cleanup = CTrapCleanup::New();
	TInt r = KErrNoMemory;
	if (cleanup)
		{
		TRAPD(leave, r = MainL());
		if (leave != KErrNone)
			r = leave;
		delete cleanup;
		}
	Log(_L("exit %d"), r);
	__UHEAP_MARKEND;
	return r;
	}
