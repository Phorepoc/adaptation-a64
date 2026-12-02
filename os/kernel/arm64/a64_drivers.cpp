// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// a64_drivers.cpp -- the A64's device drivers on the arm64 kernel, started in the 32-bit kernel's order
// (os/src/phorepoc-arm/a64/specific/a64_glue.cpp: after the media and the USB, A64SoundInstall, A64PipeInstall,
// A64KeysInstall, A64UartInstall, ...). Each one is the 32-bit driver's own source, built by board.env; a driver the
// board's build leaves out is a weak symbol here and is skipped. Arm64StartInput (a64_dispglue.cpp) calls this after
// the USB debug link.
// Provenance: basis: adaptation-a64 os/src/phorepoc-arm/a64/specific/a64_glue.cpp (the start list). derived: new code
//   (Phorepoc).
#include <kernel/kern_priv.h>

extern "C" void A64SoundInstall() __attribute__((weak));	// sound/a64sound.cpp: the shared-chunk sound LDD + the codec PDD
extern "C" void A64PipeInstall() __attribute__((weak));		// specific/a64_pipe.cpp: the pipe LDD (Open C pipe())
extern "C" void A64KeysInstall() __attribute__((weak));		// input/a64keys.cpp: the volume buttons (LRADC)
extern "C" void A64UartInstall() __attribute__((weak));		// bt/a64uart.cpp: the serial LDD + Comm.A64 (UART1 Bluetooth,
															// UART3 the modem with PHE_MODEM)
extern "C" void A64SdioInstall() __attribute__((weak));		// wlan/a64sdio.cpp: the SMHC1 SDIO host (the WiFi chip)
extern "C" void A64SensorsInstall() __attribute__((weak));	// sensors/a64twi.cpp: the TWI1 sensor bus + the Sensors.A64 LDD
extern "C" void A64DeOvInstall() __attribute__((weak));		// display/a64deov.cpp: the DE2 video overlay plane (RPheDeOv)
extern "C" void A64VdeInstall() __attribute__((weak));		// a64/vde/phevde_a64.cpp: the video engine (RPheVde)
extern "C" void A64MaliInstall() __attribute__((weak));		// a64/gpu/mali_a64.cpp: the Mali-400 GPU (RMaliChannel)
extern "C" void A64WlanInstall() __attribute__((weak));		// wlan/a64wlan.cpp: rtw88 + the WHA PDD + the wlanldd

extern "C" void A64DriversStart()
	{
	if (&A64SoundInstall) A64SoundInstall(); else Kern::Printf("[drv64] sound: not in this build");
	if (&A64PipeInstall) A64PipeInstall(); else Kern::Printf("[drv64] pipe: not in this build");
	if (&A64KeysInstall) A64KeysInstall(); else Kern::Printf("[drv64] volume keys: not in this build");
	if (&A64UartInstall) A64UartInstall(); else Kern::Printf("[drv64] serial: not in this build");
	if (&A64SdioInstall) A64SdioInstall(); else Kern::Printf("[drv64] SDIO: not in this build");
	if (&A64WlanInstall) A64WlanInstall(); else Kern::Printf("[drv64] WiFi: not in this build");
	if (&A64SensorsInstall) A64SensorsInstall(); else Kern::Printf("[drv64] sensors: not in this build");
	if (&A64DeOvInstall) A64DeOvInstall(); else Kern::Printf("[drv64] video overlay: not in this build");
	if (&A64VdeInstall) A64VdeInstall(); else Kern::Printf("[drv64] video engine: not in this build");
	if (&A64MaliInstall) A64MaliInstall(); else Kern::Printf("[drv64] GPU: not in this build");
	}
