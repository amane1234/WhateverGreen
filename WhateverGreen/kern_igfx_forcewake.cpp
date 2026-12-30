//
//  kern_igfx_forcewake.cpp
//  WhateverGreen
//
//  Force wake workaround.
//

/*
* Portions Copyright © 2013 Intel Corporation
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice (including the next
* paragraph) shall be included in all copies or substantial portions of the
* Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
* IN THE SOFTWARE.
*/

#include "kern_igfx_pm.hpp"

// MARK: - Force Wake Workaround

static uint64_t forceWakeDeadline(uint32_t milliseconds = FORCEWAKE_ACK_TIMEOUT_MS) {
	uint64_t deadline;
	clock_interval_to_deadline(milliseconds, kMillisecondScale, &deadline);
	return deadline;
}

// SafeForceWakeMultithreaded can run in an IRQ or under a spinlock. Never
// sleep here. Space out slow MMIO reads while keeping the common ACK fast.
bool IGFX::ForceWakeWorkaround::pollRegister(void *controller, uint32_t reg, uint32_t val, uint32_t mask, uint64_t deadline) {
	unsigned delay = 0;
	while (mach_absolute_time() < deadline && callbackIGFX->admitted()) {
		auto rd = callbackIGFX->readRegister32(controller, reg);
		if (rd == UINT32_MAX)
			return false;
		if ((rd & mask) == val)
			return true;
		if (delay)
			IODelay(delay);
		delay = delay ? min(16U, delay * 2) : 1;
	}
	return false;
}

bool IGFX::ForceWakeWorkaround::forceWakeWaitAckFallback(void *controller, uint32_t d, uint32_t val, uint32_t mask, uint64_t deadline) {
	auto &self = callbackIGFX->modForceWakeWorkaround;
	// All contexts share bit 15 on a domain. Never clear another caller's pulse.
	if (__atomic_fetch_or(&self.fallbackDomains, d, __ATOMIC_ACQUIRE) & d)
		return false;
	bool ack = false;
	for (unsigned pass = 1; pass <= 10 && mach_absolute_time() < deadline; ++pass) {
		if (!pollRegister(controller, ackForDom(d), 0, FORCEWAKE_KERNEL_FALLBACK, deadline))
			break;
		callbackIGFX->writeRegister32(controller, regForDom(d), fw_set(FORCEWAKE_KERNEL_FALLBACK));
		IODelay(10 * pass);
		const bool pulse = pollRegister(controller, ackForDom(d), FORCEWAKE_KERNEL_FALLBACK, FORCEWAKE_KERNEL_FALLBACK, deadline);
		auto rd = callbackIGFX->readRegister32(controller, ackForDom(d));
		callbackIGFX->writeRegister32(controller, regForDom(d), fw_clear(FORCEWAKE_KERNEL_FALLBACK));
		ack = pulse && rd != UINT32_MAX && (rd & mask) == val;
		if (!pulse || ack)
			break;
	}
	__atomic_fetch_and(&self.fallbackDomains, ~d, __ATOMIC_RELEASE);
	return ack;
}

void IGFX::ForceWakeWorkaround::forceWake(void *accelerator, bool set, uint32_t dom, uint32_t ctx) {
	auto &self = callbackIGFX->modForceWakeWorkaround;
	if (!callbackIGFX->admitted())
		return self.orgForceWake(accelerator, set, dom, ctx);
	auto &rps = callbackIGFX->modRPSControlPatch;
	if (!set && rps.wantsWakeHook())
		rps.wakeRequest(false, dom, ctx);
	auto controller = callbackIGFX->defaultController();
	if (!controller || !callbackIGFX->modMMIORegistersWriteSupport.orgWriteRegister32 ||
		!callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32 ||
		ctx >= 15 || (dom & ~(DOM_RENDER | DOM_MEDIA | DOM_BLITTER))) {
		self.orgForceWake(accelerator, set, dom, ctx);
		if (set && rps.wantsWakeHook())
			rps.wakeRequest(true, dom, ctx);
		return;
	}

	const uint32_t mask = 1U << ctx;
	const uint32_t expected = set ? mask : 0;
	const auto deadline = forceWakeDeadline();
	const auto epoch = callbackIGFX->token();
	for (unsigned d = DOM_FIRST; d <= DOM_LAST; d <<= 1) {
		if (!(dom & d))
			continue;
		if (mach_absolute_time() >= deadline || !callbackIGFX->beginAccess(controller, epoch)) {
			self.orgForceWake(accelerator, set, dom & ~(d - 1U), ctx);
			break;
		}
		callbackIGFX->writeRegister32(controller, regForDom(d), masked_field(mask, expected));
		IOPause(100);
		const bool failed = !pollRegister(controller, ackForDom(d), expected, mask, min(deadline, forceWakeDeadline(1))) &&
			!forceWakeWaitAckFallback(controller, d, expected, mask, deadline) &&
			!pollRegister(controller, ackForDom(d), expected, mask, deadline);
		callbackIGFX->endAccess();
		if (failed) {
			// The ABI has no error return. Hand the unresolved request to
			// Apple's original routine, with its own recovery/failure policy.
			self.orgForceWake(accelerator, set, d, ctx);
		}
	}
	if (set && rps.wantsWakeHook())
		rps.wakeRequest(true, dom, ctx);
}

void IGFX::ForceWakeWorkaround::init() {
	// We only need to patch the acceleration driver
	requiresPatchingGraphics = true;
	
	// Requires access to global framebuffer controllers
	requiresGlobalFramebufferControllersAccess = true;
	
	// Requires read and write access to MMIO registers
	requiresMMIORegistersReadAccess = true;
	requiresMMIORegistersWriteAccess = true;
}

void IGFX::ForceWakeWorkaround::processKernel(KernelPatcher &, DeviceInfo *info) {
	// Apple's own function then, which RPSControlPatch::observeWake watches for the features that need it
	if (enabled && (checkKernelArgument("-igfxnofwwa") ||
		(info->videoBuiltin && propertyOn(info->videoBuiltin, "disable-force-wake-workaround")))) {
		SYSLOG("igfx", "the force wake workaround is off");
		enabled = false;
	}
}

void IGFX::ForceWakeWorkaround::processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	KernelPatcher::RouteRequest request = {
		"__ZN16IntelAccelerator26SafeForceWakeMultithreadedEbjj",
		forceWake,
		orgForceWake
	};
	
	if (!patcher.routeMultiple(index, &request, 1, address, size))
		SYSLOG("igfx", "Failed to route SafeForceWake.");
}
