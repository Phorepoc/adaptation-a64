# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

"""surfmgr_lp64_patch.py -- the LP64 delta to the 2010 surface manager (surfacemgrcommon) the arm64 kernel compiles.

Under LP64 a TAny* request argument no longer casts to TInt, and Kern::ChunkPhysicalAddress and Kern::ChunkCommitContiguous take TPhysAddr (64
bits) and TLinAddr where the driver passes TUint32. The changes: the addresses and the page list at their LP64
types, and the int-in-a-pointer arguments cast through TLinAddr. Each one is asserted to match exactly as often as expected.
Usage: python3 surfmgr_lp64_patch.py <surfacemgrcommon/src> <out dir>  -> <out>/extension.cpp, surfacemanagerdriver.cpp
"""
import os
import sys

SRC, OUT = sys.argv[1], sys.argv[2]
EDITS = {
    "extension.cpp": [
        ("\tTUint32 physAddr;\n", "\tTPhysAddr physAddr;\t// LP64: Kern::ChunkPhysicalAddress takes TPhysAddr\n", 2),
        ("\tTUint32* physAddr2 = new TUint32[pageList];\n", "\tTPhysAddr* physAddr2 = new TPhysAddr[pageList];\t// LP64\n", 2),
        ("\tTUint32 paddr;\n", "\tTPhysAddr paddr;\t// LP64: Kern::ChunkCommitContiguous takes TPhysAddr&\n", 1),
        ("\tTUint32 kernAddr;\n", "\tTLinAddr kernAddr;\t// LP64: Kern::ChunkPhysicalAddress takes TLinAddr&\n", 1),
        ("TInt buffer = (TInt)param.iBuffer;", "TInt buffer = (TInt)(TLinAddr)param.iBuffer;\t// LP64", 1),
        ("TInt bufferNumber = (TInt) param.iBuffer;", "TInt bufferNumber = (TInt)(TLinAddr)param.iBuffer;\t// LP64", 1),
    ],
    "surfacemanagerdriver.cpp": [
        ("RSurfaceManagerDriver::TDeviceParam*>(a1), (TInt)a2);",
         "RSurfaceManagerDriver::TDeviceParam*>(a1), (TInt)(TLinAddr)a2);\t// LP64", 1),
    ],
}
os.makedirs(OUT, exist_ok=True)
for name, edits in EDITS.items():
    with open(os.path.join(SRC, name), encoding="latin-1", newline="") as f:
        text = f.read().replace("\r\n", "\n")
    for old, new, want in edits:
        n = text.count(old)
        if n != want:
            sys.exit(f"surfmgr_lp64_patch: {name}: expected {want} match(es) of {old.strip()!r}, found {n}")
        text = text.replace(old, new)
    with open(os.path.join(OUT, name), "w", encoding="latin-1", newline="\n") as f:
        f.write(text)
