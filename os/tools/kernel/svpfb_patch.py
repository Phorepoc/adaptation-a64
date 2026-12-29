# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

"""svpfb_patch.py -- the one delta to the 2010 Syborg framebuffer driver that BOARD=virt compiles (virtfb.cpp).

svpframebuffer.cpp allocates the secure-display buffer with its own Epoc::AllocPhysicalRam call, then ignores
the result and maps `ivRamPhys + iSize` -- it assumes the two allocations are adjacent. They were, by luck,
whenever the ROM ran from flash. With the ROM loaded into RAM (CFG_ROMINRAM, the U-Boot boot shape, P3 rung 3)
the RAM layout differs, the guess maps memory owned by someone else (the page directories), and the first user
thread faults on its own stack (the port notes). The fix maps what was allocated. Asserted to match once.
Usage: py tools/kernel/svpfb_patch.py <svpframebuffer.cpp> <out dir>  -> <out>/svpframebuffer.cpp
"""
import os
import sys

SRC, OUT = sys.argv[1], sys.argv[2]
OLD = "\tiSecurevRamPhys = ivRamPhys + iSize;\n"
NEW = "\tiSecurevRamPhys = Syborg::VideoRamPhysSecure;\t// VIRT: map the secure buffer actually allocated\n"
with open(SRC, encoding="latin-1", newline="") as f:
    text = f.read().replace("\r\n", "\n")
n = text.count(OLD)
if n != 1:
    sys.exit(f"svpfb_patch: expected 1 match, found {n}")
# four composition buffers, not two (2026-10-09: the OURS drivers/display.h in src/phorepoc-arm/a64/display/lddinc
# says KDisplayCBMax = 4 so the compositor never waits for a post; the extra buffer is harmless on BOARD=virt)
OLD2 = "\tTUint round = 2*Kern::RoundToPageSize(iSize);\n"
NEW2 = "\tTUint round = 4*Kern::RoundToPageSize(iSize);\t// OURS: 4 composition buffers (lddinc/drivers/display.h)\n"
if text.count(OLD2) != 1:
    sys.exit(f"svpfb_patch: expected 1 match of the composition RAM line, found {text.count(OLD2)}")
# ROW PITCH (2026-10-22): the phone display (BOARD=a64) uses the real phones' framebuffer row pitch, 64-byte aligned
# (360 px -> 368 px = 1472 bytes): the games written for S60 5.2+ hard-code it and write the screen memory directly
# (SkyForce Reloaded: UserSvr::ScreenInfo). iSize, iOffsetBetweenLines and the specified-mode info all use it. The QEMU virt
# board (ramfb, stride width*4) keeps width*4. PHE_A64 = the 64-bit A64 kernel, whose a64_display.cpp scans the same pitch.
# TWO PICTURE SIZES: the memory is reserved for the larger one, the screen starts with the size PHFB_SHOWN gives (a64fb.cpp; elsewhere
# nothing changes). It stands before the video info is filled in, so size and row pitch follow.
SHOWN_DEF = "#ifndef PHFB_SHOWN\n#define PHFB_SHOWN(w, h)\n#endif\n"
OLD_SHOWN = "\tiVideoInfo.iSizeInPixels.iWidth  = width;\n"
if text.count(OLD_SHOWN) != 1:
    sys.exit(f"svpfb_patch: video info anchor not found once: {OLD_SHOWN!r}")
text = text.replace(OLD_SHOWN, "\tPHFB_SHOWN(width, height);\n" + OLD_SHOWN)
PITCH_DEF = SHOWN_DEF + ("#if defined(__A64__) || defined(PHE_A64)\n#define PHFB_PITCH(w) ((((w)*4)+63)&~63)\n#else\n#define PHFB_PITCH(w) ((w)*4)\n#endif\n")
for old, new in (("iVideoInfo.iSizeInPixels.iWidth*4; //Offset depends on width of framebuffer",
                  "PHFB_PITCH(iVideoInfo.iSizeInPixels.iWidth); //Offset depends on width of framebuffer"),
                 ("iSize = 4*width*height; //*4 as 32bits per pixel", "iSize = PHFB_PITCH(width)*height;"),
                 ("iVideoInfo.iOffsetBetweenLines = width*4;", "iVideoInfo.iOffsetBetweenLines = PHFB_PITCH(width);")):
    if text.count(old) != 1:
        sys.exit(f"svpfb_patch: pitch line not found once: {old!r}")
    text = text.replace(old, new)
# FLIPPED SURFACE (2026-10-23, r24): the generic screen driver (screendriver/sgeneric/scnew.cpp DeviceOrientationsAvailable, SetDeviceOrientation)
# asks HAL::Get(EDisplayOffsetBetweenLines) with the in-value  EHalField | EHalFlippedFlag (0x80000000)  for the stride of the
# 90/270-degree surface. The Syborg handler treats the in-value as a mode number, so the flag made it KErrArgument -> the screen
# device claimed only Normal|180 -> WSERV's DSA device was rejected for a rotated scene ("Current Rotation Mode not supported by the
# DSA device") -> RDirectScreenAccess::Construct KErrNotSupported (Dungeon Hunter 2: the intro video player, "Feature is not supported").
# Strip the flag, answer with the flipped geometry (sizes swapped, stride = height*4, as a64dispchan.cpp's iFlipped).
OLD3 = "TInt DLcdPowerHandler::GetSpecifiedDisplayModeInfo(TInt aMode, TVideoInfoV01& aInfo)\n{\n  if(aMode < 0 || aMode >= KConfigLcdNumberOfDisplayModes)"
NEW3 = ("TInt DLcdPowerHandler::GetSpecifiedDisplayModeInfo(TInt aMode, TVideoInfoV01& aInfo)\n{\n"
        "  const TBool phFlipped = (TUint32)aMode & 0x80000000u;\t// TScreenSurfaceUsage::EHalFlippedFlag\n"
        "  aMode = (TInt)((TUint32)aMode & 0x7fffffffu);\n"
        "  if(aMode < 0 || aMode >= KConfigLcdNumberOfDisplayModes)")
OLD4 = "\t  aInfo.iBitsPerPixel       = KConfigBitsPerPixel;\n\t}\n  return KErrNone;\n}"
NEW4 = ("\t  aInfo.iBitsPerPixel       = KConfigBitsPerPixel;\n\t}\n"
        "  if(phFlipped)\n\t{\n"
        "\t  TInt pw = aInfo.iSizeInPixels.iWidth, ph = aInfo.iSizeInPixels.iHeight;\n"
        "\t  aInfo.iSizeInPixels.iWidth = ph; aInfo.iSizeInPixels.iHeight = pw;\n"
        "\t  TInt tw = aInfo.iSizeInTwips.iWidth, th = aInfo.iSizeInTwips.iHeight;\n"
        "\t  aInfo.iSizeInTwips.iWidth = th; aInfo.iSizeInTwips.iHeight = tw;\n"
        "\t  aInfo.iOffsetBetweenLines = ph*4;\n\t}\n"
        "  return KErrNone;\n}")
for o in (OLD3, OLD4):
    if text.count(o) != 1:
        sys.exit(f"svpfb_patch: flipped-mode anchor not found once: {o!r}")
text = text.replace(OLD3, NEW3).replace(OLD4, NEW4)
# DFC QUEUE ORDER (2026-11-26): Create() gives iPowerUpDfc / iPowerDownDfc / iMsgQ the queue iDfcQ while it is still
# NULL -- the extension entry creates it only after Create() returns. The first DPowerManager::PowerDown (an SSM
# shutdown) then queued iPowerDownDfc on no queue and TDfc::DoEnque read 0x48 off NULL (seen on the 64-bit build).
# Once the entry has made the queue, only the two power DFCs are given it. iMsgQ keeps the original order: creating the
# queue inside Create() (first try) made iMsgQ live at boot and changed the display bring-up -- an EWSRV thread then
# died KERN-EXEC 0 after libEGL init on the phone (CI variant boots 3296, 3299; v0.14.7 clean in 3298, 3301, 3302).
OLD6 = "\t\tTInt r = Kern::DfcQCreate(pH->iDfcQ, 29 , &KLitLcd);\n"
NEW6 = (OLD6 + "\t\tif (r == KErrNone)\t// OURS: the power DFCs got a NULL queue in Create()\n"
        "\t\t\t{\n\t\t\tpH->iPowerUpDfc.SetDfcQ(pH->iDfcQ);\n\t\t\tpH->iPowerDownDfc.SetDfcQ(pH->iDfcQ);\n\t\t\t}\n")
if text.count(OLD6) != 1:
    sys.exit(f"svpfb_patch: DFC queue anchor not found once: {OLD6!r}")
text = text.replace(OLD6, NEW6)
# POINTER-SIZED CASTS: the driver narrows its video addresses and the HAL handler's TAny* arguments straight to TInt /
# TBool, which an LP64 compiler refuses. Through TLinAddr first: the same value (a user address is a 32-bit offset in
# the LP64 user ABI; the arguments are small integers). On the 32-bit kernel TLinAddr is 32 bits wide, so the casts
# change nothing there.
for old, new in (("iVideoInfo.iVideoAddress = (TInt)pV;", "iVideoInfo.iVideoAddress = (TInt)(TLinAddr)pV;"),
                 ("iSecureVideoInfo.iVideoAddress = (TInt)pV2;", "iSecureVideoInfo.iVideoAddress = (TInt)(TLinAddr)pV2;"),
                 ("iWsSwitchOnScreen=(TBool)a1;", "iWsSwitchOnScreen=(TBool)(TLinAddr)a1;"),
                 ("SetDisplayMode((TInt)a1);", "SetDisplayMode((TInt)(TLinAddr)a1);"),
                 ("if((TBool)a1)", "if((TBool)(TLinAddr)a1)"),
                 ("GetCurrentDisplayModeInfo(vPckg(), (TBool)a2);", "GetCurrentDisplayModeInfo(vPckg(), (TBool)(TLinAddr)a2);"),
                 ("SwitchDisplay((TBool)a1);", "SwitchDisplay((TBool)(TLinAddr)a1);")):
    if text.count(old) != 1:
        sys.exit(f"svpfb_patch: cast line not found once: {old!r}")
    text = text.replace(old, new)
# THE BOARD'S DISPLAY-CHANNEL PDD (2026-11-30): a board with its own RDisplayChannel PDD (a64dispchan.cpp: vblank-paced
# posts of the composition buffers it maps itself) supplies ekseam_display_pdd_factory; the extension entry installs that
# instead of Syborg's PDD, whose posts re-point the display through a second mapping of the composition RAM (the 32-bit
# phone hung on the first channel open, 2026-10-09; the 64-bit flexible memory model asserts on it, arm64 r69). The
# 32-bit kernel's ekern_fb_glue.cpp makes the same choice in its own copy of this entry.
OLD7 = "\t\tDDisplayPddFactory * device = new DDisplayPddFactory;\n"
NEW7 = ("\t\tDPhysicalDevice * device = ekseam_display_pdd_factory ? ekseam_display_pdd_factory() : new DDisplayPddFactory;"
        "\t// OURS: the board's PDD\n")
if text.count(OLD7) != 1:
    sys.exit(f"svpfb_patch: PDD install anchor not found once: {OLD7!r}")
text = text.replace(OLD7, NEW7)
text = text.replace("DECLARE_STANDARD_EXTENSION()\n",
                    "extern \"C\" DPhysicalDevice* ekseam_display_pdd_factory() __attribute__((weak));\t// OURS (a64dispchan.cpp)\n"
                    "DECLARE_STANDARD_EXTENSION()\n", 1)
text = PITCH_DEF + text
os.makedirs(OUT, exist_ok=True)
with open(os.path.join(OUT, "svpframebuffer.cpp"), "w", encoding="latin-1", newline="\n") as f:
    out = text.replace(OLD, NEW).replace(OLD2, NEW2)
    if os.environ.get("PH_FB_CACHED") == "1":
        # r34 experiment: the legacy video RAM (the DSA surface) CACHED: the compositor reads it every update and an
        # uncached read costs ~15 ms per 640x360 frame
        out = out.replace("DPlatChunkHw::New(iChunk,ivRamPhys,iSize,EMapAttrUserRw|EMapAttrBufferedC)", "DPlatChunkHw::New(iChunk,ivRamPhys,iSize,EMapAttrUserRw|EMapAttrCachedMax)")
    f.write(out)
print(f"svpfb_patch: {SRC} -> {OUT}/svpframebuffer.cpp")
