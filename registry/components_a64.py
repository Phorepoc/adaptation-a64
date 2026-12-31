# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

"""components_a64 -- the adaptation-a64 components (merged into core's registry when this adaptation is built:
PHOREPOC_ADAPTATIONS, see the pdk's tools/emitter/paths.py). Paths are relative to the merged OS tree."""
import os

from paths import OS_ROOT, EPOC32_ROOT  # noqa: F401

COMPONENTS = {
    "ssya64": dict(mmp=os.path.join(OS_ROOT, "src/ssya64/group/ssya64.mmp")),
    # OURS (NGA G1a): RDisplayChannel flip test -- red/blue composition buffers, vblank-paced post rate
    "tdispflip": dict(mmp=os.path.join(OS_ROOT, "src/tdispflip/tdispflip.mmp"), test=True),
    # OURS (GPU G3-K2): the first Mali-400 frame -- a GP + PP clear job built by hand, pixel-checked, shown
    "tmaliclear": dict(mmp=os.path.join(OS_ROOT, "src/tmaliclear/tmaliclear.mmp"), test=True),
    # OURS (NGA G1b): the LoadLogicalDevice freeze probe
    "tldd": dict(mmp=os.path.join(OS_ROOT, "src/tldd/tldd.mmp"), test=True),
    # OURS (VDU V4): the DevVideo decoder hw device (ECOM, interface 0x101FB4BE) on the A64 Video Engine: H.264 + MPEG-2;
    # src/phevdec/phevdec.h. (The software decoder, MPEG-4 Part 2 here, is the codec pack's phevdecsw since 2026-10-27.) Needs devvideo + puresolverutils + codecapiresolver (+ ecom) in the ROM.
    "phevdec": dict(mmp=os.path.join(OS_ROOT, "src/phevdec/phevdec.mmp")),
    # OURS (VDU V4): drives the phevdec plug-in through CMMFDevVideoPlay over the phevdetest clips ("PH: dvp");
    # SSM_TEST=phevdectest ROM_TAIL="devvideo,puresolverutils,codecapiresolver,phevdec,phevdectest"
    "phevdectest": dict(mmp=os.path.join(OS_ROOT, "src/phevdectest/phevdectest.mmp"), test=True, stack=0x20000,   # the plug-in decodes on this thread's stack
                        rom_data=["resource\\phevde\\ipb.m2v=src/phevdetest/data/ipb.m2v",
                                  "resource\\phevde\\ipb.nv12=src/phevdetest/data/ipb.nv12"] +
                                 [f"resource\\phevde\\{s}.{x}=src/phevdetest/data/{s}.{x}"
                                  for s in ("hbase", "hmain", "hh8x8", "hcqm", "hhigh", "hmbaffm", "hmbaffh", "hpaff1", "hpaff2", "hpaff3", "hpaff4", "hpaffl") for x in ("h264", "fnv")]),
    # decoded back with the phevdec cores; "PH: venc" lines. SSM_TEST=phevenctest (no ROM data, no extra ROM_TAIL)
    "phevenctest": dict(mmp=os.path.join(OS_ROOT, "src/phevenctest/phevenctest.mmp"), test=True),
    # OURS (VE encoder rung 2): 640x480 + 1280x720, IDR + 15 P, fixed QP 28 and rate control, decoded back
    # with the phevdec cores; "PH: venc2" lines. SSM_TEST=phevenctest2 (no ROM data, no extra ROM_TAIL)
    "phevenctest2": dict(mmp=os.path.join(OS_ROOT, "src/phevenctest2/phevenctest2.mmp"), test=True),
    "phevdetest": dict(mmp=os.path.join(OS_ROOT, "src/phevdetest/phevdetest.mmp"), test=True,
                       rom_data=["resource\\phevde\\t320.m2v=src/phevdetest/data/t320.m2v",
                                 "resource\\phevde\\t320.nv12=src/phevdetest/data/t320.nv12",
                                 "resource\\phevde\\ipb.m2v=src/phevdetest/data/ipb.m2v",
                                 "resource\\phevde\\ipb.nv12=src/phevdetest/data/ipb.nv12"] +
                                [f"resource\\phevde\\{s}.{x}=src/phevdetest/data/{s}.{x}"
                                 for s in ("hbase", "hmain", "hh8x8", "hcqm", "hhigh", "hmbaffm", "hmbaffh", "hpaff1", "hpaff2", "hpaff3", "hpaff4", "hpaffl") for x in ("h264", "fnv")]),   # VE driver test (VDU V0-V3)
    # hardware-scaled into the panel, DE register readback + 240 vblank-paced flips; "PH: de2ov" lines, ends PH: de2ov PASS/FAIL.
    #   ARM_VFP=1 CPUS=4 JOBS=4 ./ph arm phedetest ; SSM_TEST=phedetest (no ROM data, no extra ROM_TAIL; needs the kernel with a64deov.cpp)
    "phedetest": dict(mmp=os.path.join(OS_ROOT, "src/phedetest/phedetest.mmp"), test=True),
    # GPU plan G6b: RSgImage <-> GLES2 zero copy (eglCreatePixmapSurface / eglCreateImageKHR on an RSgImage*); "PH: sg" lines.
    #   ARM_VFP=1 ./ph arm phgl libegl phesgtest   (+ the Mali LDD for EMaliCtrlImportAddress); SSM_TEST=phesgtest
    "phesgtest": dict(mmp=os.path.join(OS_ROOT, "src/phesgtest/phesgtest.mmp"), test=True),
    #   NEON: the colour-conversion intrinsics need -march=armv7-a -mfpu=neon-vfpv4 (softfp: links with the rest of the ROM; D16-D31 are saved)
    "pheencbench": dict(needs="codecpack", mmp=os.path.join(OS_ROOT, "src/pheencbench/pheencbench.mmp"), test=True, device=True, cdriver=True, allow_wsd=True,
                        static_ctors=True, rtti=False, defs=["__SOFTFP="], stack=0x40000,
                        flags=["-march=armv7-a", "-mfpu=neon-vfpv4", "-mfloat-abi=softfp", "-mword-relocations"],
                        arm_archives=[".codecpack/openh264-arm/lib/libopenh264enc.a"]),
    # through the "PhFs.A64" LDD); started by the SSM's non-critical list (r_cmd_phfs)
    "phfs": dict(mmp=os.path.join(OS_ROOT, "src/phfs/phfs.mmp")),
    # pheupdagent.exe (2026-12-17, OTA): the update agent -- writes fotaserver's package into the inactive A/B slot through
    # the "PheOta.A64" LDD ("apply", from the startup adaptation's EFirmwareUpdate reset) and reports it in update.resp
    "pheupdagent": dict(mmp=os.path.join(OS_ROOT, "src/pheupdagent/pheupdagent.mmp")),
    # phekeys.exe: PhoneLab type_chars (phfs op 14) through the window server; UI image only (the golden has no ws32)
    "phekeys": dict(mmp=os.path.join(OS_ROOT, "src/phekeys/phekeys.mmp")),
    # pherec.exe (2026-11-06): the screen recorder server phfs starts for PhoneLab's "record"; the H.264 encoder is
    # pherecenc.dll below (not in the image). NEON flags for its colour conversion (src/pheencbench/csc.cpp), as pheencbench
    "pherec": dict(mmp=os.path.join(OS_ROOT, "src/pherec/pherec.mmp"),
                   flags=["-march=armv7-a", "-mfpu=neon-vfpv4", "-mfloat-abi=softfp", "-mword-relocations"]),
    # pherecenc.dll (2026-11-06): the recorder's H.264 encoder plug-in (the VE). device-only = never in an image (H.264 is
    # patent-encumbered): it ships as this repository's Catalogue package (package.conf, recipes/sis.sh)
    "pherecenc": dict(mmp=os.path.join(OS_ROOT, "src/pherecenc/pherecenc.mmp"), device=True,
                      **{"def": os.path.join(OS_ROOT, "src/pherecenc/pherecenc.def")}),
    # phecam: the TestCamera plug-in with its pixel source replaced by RDevCameraSc (the 2010 shared-chunk camera driver, built into ekern on x86). Generated
    # CAMERA_RAW=1: Bayer raw8 + our debayer (kernel side A64DEFS=-DA64_CAMERA_RAW)
    # not in images: it shows a moving square where the driver gives nothing, so programs would count a camera that takes no pictures
    "phecam": dict(mmp=os.path.join(OS_ROOT, "src/phecam/phecam.mmp"), test=True, defs=(["PHE_CAM_RAW"] if os.environ.get("CAMERA_RAW") == "1" else [])),
    # a minimal CCamera client with a full-screen viewfinder (SSM_TEST=phecamtest): the C0/C1 proof when the S60 test app is not usable
    "phecamtest": dict(mmp=os.path.join(OS_ROOT, "src/phecamtest/phecamtest.mmp"), test=True),
    "testcameraapp": dict(mmp=os.path.join(OS_ROOT, "src/phecam/testcameraapp.mmp"), test=True, rsc_incs=["toolchain/shims/techview_rh"]),
}

# the 64-bit builds (lp64_flags): the video engine's C code includes <stdint.h>, which the 32-bit ARM build takes from the
# compiler; the 64-bit builds read no compiler headers, so they get the Open C ones (stdapis, as an Open C client mmp)
for _k in ("phevdec", "pherec", "pherecenc", "phevenctest", "phevenctest2", "phevdetest", "phesgtest"):
    COMPONENTS[_k]["lp64_flags"] = ["-I", os.path.join(EPOC32_ROOT, "include", "stdapis")]

# pherec's colour conversion uses NEON (csc.cpp: <arm_neon.h> when __ARM_NEON): the 64-bit builds read no compiler headers,
# so arm64 gets the cross compiler's own include directory LAST (-idirafter: it supplies arm_neon.h and shadows nothing).
# x64 never includes it (no __ARM_NEON).
def _gcc_include(cc):
    import subprocess
    try:
        d = subprocess.run([cc, "-print-file-name=include"], capture_output=True, text=True, timeout=20).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return None
    return d if d and os.path.isfile(os.path.join(d, "arm_neon.h")) else None
_neon = _gcc_include(os.environ.get("PHOREPOC_ARM64_CC", "aarch64-linux-gnu-gcc"))
if _neon:
    COMPONENTS["pherec"]["lp64_flags"] += ["-idirafter", _neon]
# phesgtest and phevdetest read the Symbian GLES2 headers (gl2platform.h: GL_APICALL = __declspec(dllimport) under
# __SYMBIAN32__), and the 64-bit builds' GCC has no __declspec: an import needs no attribute there
for _k in ("phesgtest", "phevdetest"):
    COMPONENTS[_k]["lp64_flags"] += ["-D__declspec(x)="]

# core components that get this SoC's hardware (core registry: EXTEND)
EXTEND = {
    # phgl's GPU channel: the Mali-400 (src/symgl/symmali.cpp over RMaliChannel) instead of core's null one
    "phgl": dict(drop=["symgpu_null.cpp"], extra=["src/symgl/symmali.cpp"]),
}
