//
//  kern_igfx_rpsirq.cpp
//  WhateverGreen
//
//  igfxrpsc=7: the RPS of Linux i915 4.19 on the interrupts of the GPU, and the clock limits set with sysctl.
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

// The GPU's interrupt handler belongs to the framebuffer: it reads and clears the RP events of bank 2, which
// Apple's accelerator only takes over (IGInterruptBridge) when it cannot register there
bool IGFX::InterruptRPS::processInterrupt(void *that) {
	auto &self = callbackIGFX->modRPSControlPatch.interruptRPS;
	__atomic_fetch_add(&self.irqFilterCalls, 1, __ATOMIC_RELAXED);
	if (auto accelerator = __atomic_load_n(&self.irqAccelerator, __ATOMIC_ACQUIRE)) {
		auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
		const uint32_t events = mmio ? *reinterpret_cast<volatile uint32_t *>(mmio + 0x44328) & RPSGovernor::Events : 0;
		if (events) {
			__atomic_fetch_or(&self.irqEvents, events, __ATOMIC_ACQ_REL);
			thread_call_enter(self.irqCall);
		}
	}
	return FunctionCast(processInterrupt, self.orgProcessInterrupt)(that);
}

bool IGFX::InterruptRPS::initBridge(void *that, void *accelerator, void *service) {
	auto &self = callbackIGFX->modRPSControlPatch.interruptRPS;
	const bool result = FunctionCast(initBridge, self.orgInitBridge)(that, accelerator, service);
	if (result)
		__atomic_store_n(&self.irqAccelerator, accelerator, __ATOMIC_RELEASE);
	return result;
}

void IGFX::InterruptRPS::bridgeSleep(void *that) {
	auto &self = callbackIGFX->modRPSControlPatch.interruptRPS;
	auto &rps = callbackIGFX->modRPSControlPatch;
	IOLockLock(self.irqLock); // irqWork is done with the registers before the GPU goes away
	if (rps.lastWake)
		self.irqSleepStamp = __atomic_load_n(rps.lastWake, __ATOMIC_RELAXED);
	__atomic_store_n(&self.irqRatio, 0, __ATOMIC_RELEASE);
	self.irqParked = true;
	self.irqSleeps++;
	IOLockUnlock(self.irqLock);
	FunctionCast(bridgeSleep, self.orgBridgeSleep)(that);
}

// Apple's own frequency steps, from the RP interrupts and from its busyness timer
void IGFX::InterruptRPS::pmHandler(void *that, uint32_t index) {
	auto &self = callbackIGFX->modRPSControlPatch.interruptRPS;
	if (!__atomic_load_n(&self.irqRatio, __ATOMIC_ACQUIRE))
		FunctionCast(pmHandler, self.orgPMHandler)(that, index);
}

void IGFX::InterruptRPS::processAccelKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	// The stamps and display pipe offsets are the same in 13.7.7, 14.8.10, 15.8.2 and 26.7.5, only Sequoia was booted
	const auto version = getKernelVersion();
	if (!linuxIrq || (version != KernelVersion::Ventura && version != KernelVersion::Sonoma &&
		version != KernelVersion::Sequoia && version != KernelVersion::Tahoe))
		return;
	KernelPatcher::RouteRequest requests[] {
		{"__ZN20IOAccelEventMachine212waitForStampEijPj", waitForStamp, orgWaitForStamp},
		{"__ZN18IOAccelDisplayPipe21event_interrupt_gatedEv", eventInterrupt, orgEventInterrupt}
	};
	if (!patcher.routeMultiple(index, requests, address, size)) {
		SYSLOG(log, "igfxrpsc=7: IOAcceleratorFamily2 is not recognised, no boosts");
		patcher.clearError();
	}
}

// i915 gen6_rps_boost() from i915_request_wait(): a wait for work the GPU has not started holds the clock at the
// ceiling until it is over. i915 does it for the waits of processes only, the kernel's own count here too
IOReturn IGFX::InterruptRPS::waitForStamp(void *that, int32_t index, uint32_t stamp, uint32_t *result) {
	auto &self = callbackIGFX->modRPSControlPatch.interruptRPS;
	bool boost = false;
	if (__atomic_load_n(&self.irqRatio, __ATOMIC_ACQUIRE)) {
		auto stamps = getMember<uint32_t **>(that, 0x28);
		auto current = stamps ? stamps[index] : nullptr;
		// The work before it has not finished either, so it has not started
		boost = current && static_cast<int32_t>(stamp - 1 - __atomic_load_n(current, __ATOMIC_ACQUIRE)) > 0;
	}
	if (boost) {
		__atomic_fetch_add(&self.irqWaiters, 1, __ATOMIC_ACQ_REL);
		__atomic_fetch_add(&self.irqWaitBoosts, 1, __ATOMIC_RELAXED);
		thread_call_enter(self.irqCall);
	}
	const auto ret = FunctionCast(waitForStamp, self.orgWaitForStamp)(that, index, stamp, result);
	if (boost)
		__atomic_fetch_sub(&self.irqWaiters, 1, __ATOMIC_ACQ_REL);
	return ret;
}

// i915 do_rps_boost(): a flip still waiting for its GPU work at the next vblank. IOAccelDisplayPipe calls this for
// every vblank while one waits. Its queue (24H232): 0x238 flips taken, 0x23c queued, 0x248 the one the framebuffer
// has, 0x284 the pipe number
void IGFX::InterruptRPS::eventInterrupt(void *that) {
	auto &self = callbackIGFX->modRPSControlPatch.interruptRPS;
	FunctionCast(eventInterrupt, self.orgEventInterrupt)(that);
	if (!__atomic_load_n(&self.irqRatio, __ATOMIC_ACQUIRE))
		return;

	const uint32_t pipe = getMember<uint32_t>(that, 0x284) & 3;
	const uint32_t head = getMember<uint32_t>(that, 0x238);
	const bool waiting = !getMember<void *>(that, 0x248) && getMember<uint32_t>(that, 0x23C) != head;
	uint64_t now = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	if (!waiting || !self.irqHeadSince[pipe] || self.irqHead[pipe] != head) {
		if (self.irqHeadSince[pipe])
			__atomic_store_n(&self.irqLateUntil, 0, __ATOMIC_RELEASE);
		self.irqHead[pipe] = head;
		self.irqHeadSince[pipe] = waiting ? now : 0;
		return;
	}
	// A vblank later, not the same one again
	if (now - self.irqHeadSince[pipe] < 8000000)
		return;
	const bool boosted = now < __atomic_load_n(&self.irqLateUntil, __ATOMIC_ACQUIRE);
	// Ends by itself if the calls stop without the flip being taken
	__atomic_store_n(&self.irqLateUntil, now + 100000000, __ATOMIC_RELEASE);
	if (!boosted) {
		__atomic_fetch_add(&self.irqLateBoosts, 1, __ATOMIC_RELAXED);
		thread_call_enter(self.irqCall);
	}
}

void IGFX::InterruptRPS::updateThresholds(void *that, uint32_t index) {
	auto &self = callbackIGFX->modRPSControlPatch.interruptRPS;
	if (!self.linuxIrq || !__atomic_load_n(&self.irqRatio, __ATOMIC_ACQUIRE))
		FunctionCast(updateThresholds, self.orgUpdateThresholds)(that, index);
}

void IGFX::InterruptRPS::irqWork(thread_call_param_t param, thread_call_param_t) {
	auto &self = *static_cast<InterruptRPS *>(param);
	IOLockLock(self.irqLock);
	const bool ran = !self.irqParked;
	self.irqStep();
	// A submission during that step may have found the GT not parked yet, and did not call
	if (ran && self.irqParked && __atomic_load_n(&self.irqSubmitted, __ATOMIC_SEQ_CST))
		self.irqStep();
	const bool again = !self.irqParked && !self.irqDead;
	IOLockUnlock(self.irqLock);
	if (again) {
		uint64_t deadline = 0;
		clock_interval_to_deadline(100, kMillisecondScale, &deadline);
		thread_call_enter_delayed(self.irqTick, deadline);
	}
}

int IGFX::RPSControlPatch::sysctlClock(struct sysctl_oid *oid, void *, int which, struct sysctl_req *req) {
	auto &self = callbackIGFX->modRPSControlPatch;
	uint32_t *limit = which == 0 ? &self.userMinMHz : which == 1 ? &self.userMaxMHz : nullptr;
	int value = limit ? __atomic_load_n(limit, __ATOMIC_RELAXED) : self.interruptRPS.actualMHz();
	const int error = sysctl_handle_int(oid, &value, 0, req);
	if (error || !req->newptr || !limit)
		return error;
	if (value < 0 || value > 5000)
		return EINVAL;
	__atomic_store_n(limit, value, __ATOMIC_RELAXED);
	// Mode 7 has its own request to redo, the other modes ask with every submission
	if (self.interruptRPS.linuxIrq && self.interruptRPS.irqCall)
		thread_call_enter(self.interruptRPS.irqCall);
	return 0;
}

void IGFX::RPSControlPatch::registerSysctls() {
	// Linux's gt_min_freq_mhz, gt_max_freq_mhz (root writes them) and gt_act_freq_mhz
	static SYSCTL_PROC(_debug, OID_AUTO, weg_gt_min_mhz, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0,
		sysctlClock, "I", "WhateverGreen: GT clock floor in MHz, 0 for none");
	static SYSCTL_PROC(_debug, OID_AUTO, weg_gt_max_mhz, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 1,
		sysctlClock, "I", "WhateverGreen: GT clock cap in MHz, 0 for none");
	static SYSCTL_PROC(_debug, OID_AUTO, weg_gt_act_mhz, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 2,
		sysctlClock, "I", "WhateverGreen: GT clock now in MHz (igfxrpsc=7), 0 while idle");
	sysctl_register_oid(&sysctl__debug_weg_gt_min_mhz);
	sysctl_register_oid(&sysctl__debug_weg_gt_max_mhz);
	sysctl_register_oid(&sysctl__debug_weg_gt_act_mhz);
}

// GEN9 CAGF of RPSTAT1, which reads 0 in RC6
uint32_t IGFX::InterruptRPS::actualMHz() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	if (!linuxIrq || !irqLock)
		return 0;
	uint32_t ratio = 0;
	IOLockLock(irqLock);
	auto accelerator = __atomic_load_n(&irqAccelerator, __ATOMIC_ACQUIRE);
	const uint64_t wake = rps.lastWake ? __atomic_load_n(rps.lastWake, __ATOMIC_RELAXED) : 0;
	if (accelerator && wake != irqSleepStamp && callbackIGFX->admitted()) {
		auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
		irqForceWake(accelerator, true, 7);
		ratio = *reinterpret_cast<volatile uint32_t *>(mmio + 0xA01C) >> GEN9_FREQUENCY_SHIFT;
		irqForceWake(accelerator, false, 7);
	}
	IOLockUnlock(irqLock);
	return (ratio * 50 + 1) / GEN9_FREQ_SCALER;
}

// The user's limits on a ratio that goes to the framebuffer. They only ever narrow what the AC/thermal policy allows
void IGFX::RPSControlPatch::limitRequest(uint32_t &freq) {
	const uint32_t minMHz = __atomic_load_n(&userMinMHz, __ATOMIC_RELAXED), maxMHz = __atomic_load_n(&userMaxMHz, __ATOMIC_RELAXED);
	if ((!minMHz && !maxMHz) || !freq || !callbackIGFX->admitted())
		return;
	const auto caps = readCaps(callbackIGFX->defaultController());
	const uint32_t rp0 = (caps & 0xFF) * GEN9_FREQ_SCALER, rpn = ((caps >> 16) & 0xFF) * GEN9_FREQ_SCALER;
	if (!rp0)
		return;
	const uint32_t policy = __atomic_load_n(&policyLimit, __ATOMIC_RELAXED) & ~BatteryPolicy;
	uint32_t floor = rpn, top = !policy ? rpn : policy >= 2 ? rp0 : rpn + (rp0 - rpn) / 2;
	RPSGovernor::userRange(minMHz, maxMHz, floor, top);
	uint32_t bottom = rpn, cap = rp0;
	RPSGovernor::userRange(0, maxMHz, bottom, cap);
	uint32_t value = freq >> GEN9_FREQUENCY_SHIFT;
	if (minMHz && value < floor)
		value = floor;
	if (maxMHz && value > cap)
		value = cap;
	freq = value << GEN9_FREQUENCY_SHIFT;
}

// i915 gen6_rps_busy() for a submission to GuC. False while the interrupts do not drive the clock
bool IGFX::InterruptRPS::gucSubmitted() {
	if (!linuxIrq || irqDead || !irqCall || !__atomic_load_n(&irqRatio, __ATOMIC_ACQUIRE))
		return false;
	// In the order of pmNotify
	__atomic_store_n(&irqSubmitted, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&irqParked, __ATOMIC_SEQ_CST))
		thread_call_enter(irqCall);
	return true;
}

// i915 4.19 gen9_enable_rps(), gen6_rps_busy(), gen6_pm_rps_work() and gen6_rps_idle() in one, under irqLock
void IGFX::InterruptRPS::irqStep() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	__atomic_fetch_add(&irqSteps, 1, __ATOMIC_RELAXED);
	auto accelerator = __atomic_load_n(&irqAccelerator, __ATOMIC_ACQUIRE);
	const uint64_t wake = rps.lastWake ? __atomic_load_n(rps.lastWake, __ATOMIC_RELAXED) : 0;
	if (!linuxIrq || irqDead || !accelerator || wake == irqSleepStamp || !callbackIGFX->admitted())
		return;
	// A sleep loses the registers: program all of them again
	if (wake != irqWakeSeen) {
		irqWakeSeen = wake;
		irqParked = true;
	}
	auto controller = callbackIGFX->defaultController();
	const auto caps = controller ? rps.readCaps(controller) : 0;
	const uint32_t limit = __atomic_load_n(&rps.policyLimit, __ATOMIC_RELAXED) & ~RPSControlPatch::BatteryPolicy;
	// Without a limit the AC/thermal policy leaves the GT to Apple
	if (!caps)
		return;
	if (!limit && irqParked) {
		__atomic_store_n(&irqRatio, 0, __ATOMIC_RELEASE); // a park leaves RPn there, pmNotify would go on answering for Apple
		return;
	}

	const uint32_t rp0 = (caps & 0xFF) * GEN9_FREQ_SCALER, rp1 = ((caps >> 8) & 0xFF) * GEN9_FREQ_SCALER,
		rpn = ((caps >> 16) & 0xFF) * GEN9_FREQ_SCALER;
	uint32_t minF = rpn, maxF = limit >= 2 ? rp0 : rpn + (rp0 - rpn) / 2;
	// i915's soft limits
	RPSGovernor::userRange(__atomic_load_n(&rps.userMinMHz, __ATOMIC_RELAXED), __atomic_load_n(&rps.userMaxMHz, __ATOMIC_RELAXED), minF, maxF);
	const uint32_t range = minF << 16 | maxF;
	const uint32_t known = __atomic_load_n(&rps.pcodeClient.efficientRatio, __ATOMIC_ACQUIRE);
	const uint32_t eff = RPSGovernor::clamp((known & PcodeClient::RatioKnown) ? (known & 0xFF) * GEN9_FREQ_SCALER : rp1, minF, maxF);

	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	auto thresholds = [&]() {
		const uint8_t zone = irqZone = irqGovernor.power;
		const uint32_t up = RPSGovernor::upIntervalMs(zone) * 1000;
		*reg(0xA068) = RPSGovernor::interval(up);                                            // GEN6_RP_UP_EI
		*reg(0xA02C) = RPSGovernor::interval(up * RPSGovernor::upThreshold(zone) / 1000);    // GEN6_RP_UP_THRESHOLD
		*reg(0xA06C) = RPSGovernor::interval(32000);                                         // GEN6_RP_DOWN_EI
		*reg(0xA030) = RPSGovernor::interval(32000 / 1000 * RPSGovernor::downThreshold(zone)); // GEN6_RP_DOWN_THRESHOLD
	};
	auto request = [&](uint32_t value, uint32_t mask) {
		*reg(0xA014) = RPSGovernor::interruptLimits(value, minF, maxF); // GEN6_RP_INTERRUPT_LIMITS
		*reg(0xA168) = mask;                                           // GEN6_PMINTRMSK
		*reg(0xA008) = value << GEN9_FREQUENCY_SHIFT;                  // GEN6_RPNSWREQ
		__atomic_store_n(&irqRatio, value, __ATOMIC_RELEASE);
		irqRange = range;
	};
	// Read here: igfxfw=1 can still fall back to the host scheduler when the accelerator driver is patched
	const bool guc = callbackIGFX->fwLoadMode == FW_GENERIC;
	const uint32_t off = RPSGovernor::pmMask(0, 0, 0, guc); // every event masked

	const uint32_t events = __atomic_exchange_n(&irqEvents, 0, __ATOMIC_ACQ_REL);
	for (unsigned i = 0; i < 3; i++)
		if (events & (RPSGovernor::DownThreshold << i))
			irqCounts[i]++;
	uint64_t now = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	const uint64_t flip = __atomic_load_n(&rps.lastFlip, __ATOMIC_ACQUIRE), at = mach_absolute_time();
	irqGovernor.markInteractive(rps.flips && flip && (at < flip || at - flip < rps.flipTime));

	const bool boost = __atomic_load_n(&irqWaiters, __ATOMIC_ACQUIRE) || now < __atomic_load_n(&irqLateUntil, __ATOMIC_ACQUIRE);

	irqForceWake(accelerator, true, 7);
	const uint32_t rc6 = *reg(0x138108);
	if (!limit) {
		*reg(0xA168) = off;
		__atomic_store_n(&irqRatio, 0, __ATOMIC_RELEASE);
		irqParked = true;
	} else if (irqParked) {
		if (__atomic_exchange_n(&irqSubmitted, 0, __ATOMIC_ACQ_REL) || boost) {
			irqParked = false;
			uint32_t value = irqGovernor.unpark(minF, maxF, eff, rp1, rp0);
			if (boost)
				value = irqGovernor.interrupt(0, minF, maxF, eff, rp1, rp0, true);
			// All of it on every start, a sleep or a GPU reset loses the registers
			*reg(0xA00C) = rp1 << GEN9_FREQUENCY_SHIFT;        // GEN6_RC_VIDEO_FREQ
			*reg(0xA010) = RPSGovernor::interval(1000000);      // GEN6_RP_DOWN_TIMEOUT
			*reg(0xA070) = 0xA;                                 // GEN6_RP_IDLE_HYSTERSIS
			// Media turbo, hardware normal mode, media is GFX, enable, busy average up, idle average down
			*reg(0xA024) = 1U << 11 | 2U << 9 | 1U << 8 | 1U << 7 | 2U << 3 | 2U;
			thresholds();
			request(value, RPSGovernor::pmMask(value, minF, maxF, guc));
			irqRc6 = rc6;
			irqRc6At = now;
		}
	} else {
		// A changed range moves the request and the masks without an interrupt
		const bool step = events || boost || range != irqRange;
		const uint32_t value = step ? irqGovernor.interrupt(events, minF, maxF, eff, rp1, rp0, boost) : irqRatio;
		// markInteractive() above changes the zone without a step
		if (irqGovernor.power != irqZone)
			thresholds();
		if (step) {
			request(value, RPSGovernor::pmMask(value, minF, maxF, guc));
		} else if (*reg(0xA008) >> GEN9_FREQUENCY_SHIFT != value) {
			// An answer to pmNotify from before the last step was written after it
			irqReplaced++;
			request(value, RPSGovernor::pmMask(value, minF, maxF, guc));
		}
		// i915 parks once no request is left. Here: nothing submitted and the GT in RC6 for 100 ms
		if (now - irqRc6At >= 100000000) {
			const uint64_t resting = static_cast<uint32_t>(rc6 - irqRc6) * 1280ULL * 1000 / (now - irqRc6At);
			if (!__atomic_exchange_n(&irqSubmitted, 0, __ATOMIC_ACQ_REL) && resting >= 950 && !boost) {
				irqGovernor.park(minF, eff);
				__atomic_store_n(&irqResume, irqGovernor.resume(minF, maxF, eff), __ATOMIC_RELEASE);
				// First, so that a submission from here on calls irqWork
				__atomic_store_n(&irqParked, true, __ATOMIC_SEQ_CST);
				request(rpn, off); // i915 parks below the soft minimum, at RPn
			} else if (minF < maxF && !irqCounts[0] && !irqCounts[1] && !irqCounts[2] && resting < 500 && ++irqDeadTicks >= 100) {
				// 10 s: a steady load between the thresholds raises no interrupt either
				irqDead = true;
				*reg(0xA168) = off;
				__atomic_store_n(&irqRatio, 0, __ATOMIC_RELEASE);
				SYSLOG(log, "igfxrpsc=7: busy and no PM interrupt, using the sampled policy of 6");
			}
			irqRc6 = rc6;
			irqRc6At = now;
		}
	}
	irqForceWake(accelerator, false, 7);

	// Apple keeps the RP events masked and writes IMR/IER from its own copy, so check them on every pass
	if (!irqParked && !irqDead) {
		irqInterruptLock(controller);
		irqIMR = *reg(0x44324);
		irqIER = *reg(0x4432C);
		if (irqIMR & RPSGovernor::Events)
			*reg(0x44324) = irqIMR & ~RPSGovernor::Events;
		if ((irqIER & RPSGovernor::Events) != RPSGovernor::Events)
			*reg(0x4432C) = irqIER | RPSGovernor::Events;
		irqInterruptUnlock(controller);
	}

	if (now >= irqPublishAt || irqParked || irqDead) {
		irqPublishAt = now + 1000000000;
		rps.publish("weg-rps-irq-down", irqCounts[0]);
		rps.publish("weg-rps-irq-up", irqCounts[1]);
		rps.publish("weg-rps-irq-timeout", irqCounts[2]);
		rps.publish("weg-rps-irq-mhz", __atomic_load_n(&irqRatio, __ATOMIC_RELAXED) * 50 / GEN9_FREQ_SCALER);
		rps.publish("weg-rps-irq-max-mhz", maxF * 50 / GEN9_FREQ_SCALER);
		rps.publish("weg-rps-irq-status", irqDead ? "no interrupts, sampled" : irqParked ? "parked" : "interrupts");
	}
}
