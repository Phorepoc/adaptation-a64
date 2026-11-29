/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

// arm.h stand-in (P64-6): syborg_priv.h includes the ARM memory-model header for Syborg's interrupt controller
// class; svpframebuffer.cpp uses none of it on the LP64 kernel. Provenance: our own.
#pragma once
#include <kernel/kern_priv.h>
