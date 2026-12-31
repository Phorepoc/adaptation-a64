// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
//
// a64_led.h -- the board's switch pins of the PIO that programs reach through the power HAL: the vibration motor and
// the LEDs (phhal.h EPhHalPowerVibra, EPhHalPowerLed). Included once per kernel: a64_glue.cpp (32 bit),
// a64_dispglue.cpp (64 bit). The pins are the board's (a64_board_config.h), all active high.
#ifndef A64_LED_H
#define A64_LED_H

// The motor and the LED can be on one port: its data register is read, changed and written under one lock.
static TSpinLock A64PinLock(TSpinLock::EOrderGenericIrqLow3);

// The LED has the colours of the start until the first colour is set through the HAL: nothing here touches its pins before.
static void A64PinSet(TUint aPort, TUint aPin, TBool aHigh)
	{
	// PIO port n is at PIO + 0x800 + n * 0x24: CFG0..3 = 4 bits per pin (1 = output), DAT at +0x10
	volatile TUint32* const port = (volatile TUint32*)(KHwBaseCcuPio + 0x800 + aPort * 0x24);
	const TUint sh = (aPin % 8) * 4;
	const TInt irq = __SPIN_LOCK_IRQSAVE(A64PinLock);
	port[0x10 / 4] = aHigh ? (port[0x10 / 4] | (1u << aPin)) : (port[0x10 / 4] & ~(1u << aPin));
	port[aPin / 8] = (port[aPin / 8] & ~(0xFu << sh)) | (1u << sh);
	__SPIN_UNLOCK_IRQRESTORE(A64PinLock, irq);
	}

static void A64Vibra(TBool aOn)
	{
	A64PinSet(A64_VIBRA_PORT, A64_VIBRA_PIN, aOn);
	}

// EPhHalPowerLed. The status LED has three channels that are on or off; on = those at least half as bright as the brightest one.
// The torch is an SGM3140 (Linux drivers/leds/flash/leds-sgm3140.c): FLASH low and EN high = its steady light. FLASH high
// is the short flash of a camera, which must be ended after a fraction of a second: never set here.
static TInt A64LedHal(TInt aLed, TUint32 aColour)
	{
#ifdef A64_TORCH_EN_PORT
	if (aLed != KPhLedStatus && aLed != KPhLedTorch)
#else
	if (aLed != KPhLedStatus)
#endif
		return KErrArgument;
	if (aColour != KPhLedQuery)
		{
		if (!Kern::CurrentThreadHasCapability(ECapabilityWriteDeviceData, __PLATSEC_DIAGNOSTIC_STRING("Checked by EPhHalPowerLed")))
			return KErrPermissionDenied;
#ifdef A64_TORCH_EN_PORT
		if (aLed == KPhLedTorch)
			{
			A64PinSet(A64_TORCH_FLASH_PORT, A64_TORCH_FLASH_PIN, EFalse);
			A64PinSet(A64_TORCH_EN_PORT, A64_TORCH_EN_PIN, (aColour & 0xFFFFFF) != 0);
			return 0xFFFFFF;
			}
#endif
		const TInt r = (aColour >> 16) & 0xFF, g = (aColour >> 8) & 0xFF, b = aColour & 0xFF;
		const TInt half = (Max(Max(r, g), b) + 1) / 2;
		A64PinSet(A64_LED_RED_PORT, A64_LED_RED_PIN, r && r >= half);
		A64PinSet(A64_LED_GREEN_PORT, A64_LED_GREEN_PIN, g && g >= half);
		A64PinSet(A64_LED_BLUE_PORT, A64_LED_BLUE_PIN, b && b >= half);
		}
	return 0xFFFFFF;
	}

#endif
