#!/bin/bash
# SPDX-License-Identifier: EPL-1.0
# A/B boot.cmd harness: the slot section of boot.cmd run by U-Boot (qemu_arm64, Debian u-boot-qemu) as boot.scr on a
# card image file; `mmc` -> `virtio`. Usage (in debian:trixie): run.sh <boot.cmd> <case>
#   cases: dev (no PHAB), prod (PHAB active B), trial (PHAB armed trial of A), failed (PHAB trial state 2)
set -e
CMD=$1; CASE=$2
apt-get update -qq >/dev/null
apt-get install -y -qq u-boot-qemu u-boot-tools qemu-system-arm dosfstools mtools fdisk python3 >/dev/null 2>&1
W=/tmp/ab; mkdir -p $W; cd $W
# the slot section only (the PMIC/GPIO prologue needs the board)
awk '/^mmc read 0x7F000000 0x1800 1/{on=1} /^# LOAD HIGH/{on=0} on' "$CMD" | sed 's/^\(\s*\)mmc /\1virtio /; s/\([; ]\)mmc /\1virtio /g; s/^\(\s*\)gpio .*/\1true/' > slot.cmd
printf '%s\n' 'echo "RESULT phslot=${phslot} phsector=${phsector} phsize=${phsize} phstate=${phstate}"' \
  'echo "STEP ${phstep}"' 'virtio read 0x7F000000 0x1800 1' 'md.l 0x7F000000 4' 'md.l 0x7F000020 8' 'poweroff' >> slot.cmd
mkimage -A arm64 -T script -C none -d slot.cmd boot.scr >/dev/null
truncate -s 1100M card.img
printf 'start=8192, size=122880, type=c, bootable\n' | sfdisk -q card.img
mkfs.vfat -F 32 --offset 8192 card.img 61440 >/dev/null 2>&1 || mkfs.vfat --offset 8192 card.img 61440 >/dev/null
mcopy -i card.img@@4M boot.scr ::boot.scr
python3 - "$CASE" <<'PY'
import struct, sys
case = sys.argv[1]
f = open("card.img", "r+b"); f.seek(0x1800 * 512)
ctl = struct.pack("<4I", 0x4C534850, 3, 0x1000, 0x1234)
if case != "dev":
    trial, ts = {"prod": (0, 0), "trial": (0x41, 1), "failed": (0x41, 2)}[case]
    ctl += bytes(0x10) + struct.pack("<8I", 0x42414850, 0x42, trial, ts, 0x2000, 0x5678, 0x1000, 0x1234)
f.write(ctl)
PY
timeout 60 qemu-system-aarch64 -M virt -cpu cortex-a53 -m 3G -nographic -no-reboot \
  -bios /usr/lib/u-boot/qemu_arm64/u-boot.bin -drive if=none,file=card.img,format=raw,id=d0 \
  -device virtio-blk-device,drive=d0 < /dev/null 2>&1 | tr -d '\r' | grep -E "Phorepoc|RESULT|STEP|^7f0000|Unknown command|syntax error" | head -20
