# Vendored rtw88 (Linux) -- the RTL8703B subset

These files are the Realtek rtw88 driver from the Linux kernel, `drivers/net/wireless/realtek/rtw88/`, at torvalds/linux
master commit `9f2948010764d708bda27369d09ce6f194abe8e3` (2026-07-30, "wifi: rtw88: Fix potential memory leak in
rtw_txq_push_skb()"), fetched 2026-10-10. Licence: **GPL-2.0 OR BSD-3-Clause** (every file's SPDX line) -- the BSD
alternative is what lets this sit next to the Symbian (EPL) code; the copyright is Realtek's and the named authors'.

The driver compiles as is against Phorepoc's freestanding "Linux"
(`../shim/include`: `shim_core.h` + thin `linux/*.h`, `net/{cfg80211,mac80211}.h`, `linux/ieee80211.h`), written from
the driver's usage of the Linux interface, not copied from Linux headers. The parts of rtw88 not vendored here are
no-op stubs with the real signatures in `../shim/rtw88_stubs.c` (regd, bf, sar, led, debugfs); `rtw8723cs.c`
(the module/probe table) is replaced by `../a64wlan_glue.c`. `mac80211.c` (rtw88's `rtw_ops`, the driver's side of
mac80211) is vendored too, same commit: the glue calls those ops in the order mac80211
does.

Built into the kernel by `tools/kernel/link_ekern.sh` (the `wl_*.o` loop).

`WIFI_DRV=rtw88` (link_ekern.sh) builds this driver instead of the default `rtl8703b/`. It compiles with
`-DPHE_RTW88_VENDOR_DIFF`, which turns on the only edits in this directory, each a difference of the
vendor's driver: no external-XTAL/CLK_REQ bits in the pre-enable sequence (rtw8703b.c);
management frames through the HIGH FIFO/queue, not EXTRA (rtw8703b.c rqpn, sdio.c); HWSEQ_CTRL 0xFF (mac.c);
the WiFi-only coex table 0xAAAAAAAA with BT disabled (coex.c). Without the define the code is upstream as fetched.
`../shim/include/rtw88_config.h` defines `__LITTLE_ENDIAN`, which the bitfields of these files need.
