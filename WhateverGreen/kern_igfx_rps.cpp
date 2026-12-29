//
//  kern_igfx_rps.cpp
//  WhateverGreen
//
//  The load of the GPU, the AC and temperature policy and the page flips behind igfxrpsc=3 to 6.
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

uint32_t IGFX::RPSControlPatch::readCaps(void *controller) {
	const uint32_t generation = currentGeneration();
	const auto cached = __atomic_load_n(&rpCaps, __ATOMIC_ACQUIRE);
	if ((cached >> 32) == generation && static_cast<uint32_t>(cached))
		return static_cast<uint32_t>(cached);
	if (!controller || !callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32)
		return 0;
	const auto value = callbackIGFX->readRegister32(controller, GEN6_RP_STATE_CAP);
	const auto rp0 = value & 0xFF;
	const auto rpn = (value >> 16) & 0xFF;
	if (value == UINT32_MAX || !rpn || rp0 < rpn || rp0 > (UINT32_MAX >> GEN9_FREQUENCY_SHIFT) / GEN9_FREQ_SCALER)
		return 0;
	__atomic_store_n(&rpCaps, (static_cast<uint64_t>(generation) << 32) | value, __ATOMIC_RELEASE);
	return generation == currentGeneration() ? value : 0;
}

bool IGFX::RPSControlPatch::sustainedSubmissions(uint64_t now) {
	// A pair of submissions in the same frame is common even at idle.
	// Require short gaps spanning a full sampling window. Out-of-order
	// observations must not move the clock backward or create a boost.
	if (__atomic_exchange_n(&samplingLoad, true, __ATOMIC_ACQUIRE))
		return false;
	bool boost = false;
	if (submissionEpoch != callbackIGFX->token()) {
		submissionEpoch = callbackIGFX->token();
		lastNotify = burstStart = 0;
	}
	if (now > lastNotify) {
		if (!lastNotify || now - lastNotify > busyInterval)
			burstStart = now;
		else
			// Sustained load normally needs two busy intervals; one while the CPU prefers performance
			boost = now - burstStart >= (currentEPP() && now < __atomic_load_n(&fastBoostUntil, __ATOMIC_RELAXED) ? 1 : 2) * busyInterval;
		lastNotify = now;
	}
	__atomic_store_n(&samplingLoad, false, __ATOMIC_RELEASE);
	return boost;
}

// Serialized with the busy and telemetry samplers. A backwards jump can be a
// 32-bit wrap. Invalidate history only if the modulo delta cannot fit in time.
void IGFX::RPSControlPatch::trackCounter(uint32_t ticks, uint64_t now) {
	if (!ticks || ticks == UINT32_MAX)
		return;
	auto generation = currentGeneration();
	if (counterGeneration != generation)
		sampleTime = sampleWall = 0;
	auto wake = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
	if (counterTime && counterTime >= wake && counterGeneration == generation &&
		now > counterTime && ticks < counterTicks) {
		uint64_t elapsed = 0;
		absolutetime_to_nanoseconds(now - counterTime, &elapsed);
		uint64_t delta = static_cast<uint32_t>(ticks - counterTicks) * 1280ULL;
		if (elapsed <= 60000000000ULL && delta > elapsed + 1000000 &&
			__atomic_compare_exchange_n(&resetGeneration, &generation, generation + 1, false,
				__ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			++generation;
			__atomic_fetch_add(&discontinuities, 1U, __ATOMIC_RELAXED);
			sampleTime = sampleWall = 0;
		}
	}
	counterTicks = ticks;
	counterTime = now;
	counterGeneration = generation;
}

IOReturn IGFX::RPSControlPatch::wrapPerformFlip(void *framebuffer, void *transaction, unsigned long long id, void *params) {
	auto &self = callbackIGFX->modRPSControlPatch;
	self.flipped(framebuffer);
	return self.orgPerformFlip(framebuffer, transaction, id, params);
}

// Sample during native notifications. No timer or ForceWake request is issued.
unsigned IGFX::RPSControlPatch::hardwareBusy(uint64_t now, uint32_t heldMask) {
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&rc6Sampler, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return false;
	auto generation = __atomic_load_n(&resetGeneration, __ATOMIC_ACQUIRE);
	if (generation != busyGeneration || (lastWake && busyNext && previousBusySample < __atomic_load_n(lastWake, __ATOMIC_RELAXED))) {
		busyGeneration = generation;
		lastHeldSample = nextVBLRefresh = previousBusySample = 0;
		lastDownWindow = lastIdle = 0;
		busyNext = busyUntil = busyPublish = 0;
		busyStreak = holdStreak = lastWindow = lastBusy = measuredTier = 0;
		governor.reset();
		governorRatio = 0;
		governorAt = 0;
		governorStrict = false;
		governorBusy = false;
		busyRc6 = 0;
		busyRc6At = 0;
	}
	uint64_t sinceHeld = now >= lastHeldSample ? now - lastHeldSample : 0;
	uint64_t heldPeriod = busySamplePeriod;
	if (mode == 6) {
		const uint64_t flip = __atomic_load_n(&lastFlip, __ATOMIC_ACQUIRE);
		// A flip on another CPU can be a little later than now
		governor.markInteractive(flip && (now < flip || now - flip < flipTime));
		heldPeriod = governorIntervals[governor.power];
	}
	const bool heldDue = heldMask && (!lastHeldSample || sinceHeld >= heldPeriod);
	const bool idleDue = !heldMask && now >= busyNext && (!lastHeldSample || sinceHeld >= 4 * busySamplePeriod);
	if (heldDue || idleDue) {
		if (heldMask)
			lastHeldSample = now;
		const bool stale = !previousBusySample || now < previousBusySample || now - previousBusySample > 3 * busySamplePeriod;
		auto controller = callbackIGFX->defaultController();
		uint32_t load = UINT32_MAX;
		uint32_t result = BusyNoController, bound = UINT32_MAX;
		if (controller && callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32) {
			auto read = [&](uint32_t reg) { return callbackIGFX->readRegister32(controller, reg); };
			auto ack = heldMask ? read(FORCEWAKE_ACK_BLITTER_GEN9) : UINT32_MAX;
			const bool forcewake = heldMask && ack != UINT32_MAX && (ack & heldMask);
			// An ACK of 0 only means nobody holds ForceWake: the GT can still be awake and running work.
			// The RC6 residency counter is uncore, so it tells whether the GT was awake since the last sample.
			const uint32_t rc6 = read(GEN6_GT_GFX_RC6);
			trackCounter(rc6, now);
			const bool rc6Valid = rc6 && rc6 != UINT32_MAX;
			uint32_t idlePermille = UINT32_MAX;
			if (rc6Valid && busyRc6 && busyRc6At && now > busyRc6At) {
				uint64_t elapsed = 0;
				absolutetime_to_nanoseconds(now - busyRc6At, &elapsed);
				const uint64_t resident = static_cast<uint32_t>(rc6 - busyRc6) * 1280ULL;
				if (elapsed && elapsed <= 60000000000ULL && resident <= elapsed + 1000000)
					idlePermille = static_cast<uint32_t>(min(resident, elapsed) * 1000 / elapsed);
			}
			busyRc6 = rc6Valid ? rc6 : 0;
			busyRc6At = rc6Valid ? now : 0;
			// Observing somebody else's ACK does not give this sampler a reference.
			auto stillAwake = [&]() {
				auto current = read(FORCEWAKE_ACK_BLITTER_GEN9);
				return current != UINT32_MAX && (current & heldMask);
			};
			uint32_t ctl = UINT32_MAX;
			if (forcewake) {
				ctl = read(0xa024);
				result = ctl == UINT32_MAX ? BusyGTAsleep : BusyRPMode;
			} else {
				if (idlePermille != UINT32_MAX) bound = 1000 - idlePermille;
				result = idlePermille == UINT32_MAX ? BusyGTAsleep : BusyRC6Bound;
			}
			if (ctl != UINT32_MAX && (ctl & 0xb8) == 0x90) { // RP enabled, UP_BUSY_AVG
				auto begin = read(0xa050);
				auto busy = read(0xa054);
				auto end = read(0xa050);
				result = BusyImplausible;
				if (end <= 0xffffff && begin >= 128 && end >= begin && busy <= end &&
					end - begin <= 1 + begin / 50 && read(0xa024) == ctl && stillAwake()) {
					result = BusyUnchanged;
					if (begin != lastWindow || busy != lastBusy) {
						load = static_cast<uint32_t>(1000ULL * busy / end);
						result = BusySampled;
					}
				}
				lastWindow = begin;
				lastBusy = busy;
			}
			if (load == UINT32_MAX && ctl != UINT32_MAX && (ctl & 0x87) == 0x82) {
				auto first = read(0xa05c), idleTicks = read(0xa060), end = read(0xa05c);
				if (first >= 128 && end <= 0xffffff && first <= end && idleTicks <= end &&
					end - first <= 1 + first / 50 && read(0xa024) == ctl &&
					stillAwake() && (first != lastDownWindow || idleTicks != lastIdle)) {
					load = 1000 - static_cast<uint32_t>(1000ULL * idleTicks / end);
					result = BusyDownSampled;
				}
				lastDownWindow = first;
				lastIdle = idleTicks;
			}
		}
		if (__atomic_load_n(&resetGeneration, __ATOMIC_ACQUIRE) != generation) {
			load = UINT32_MAX;
			result = BusyImplausible;
		}
		// Mode 5 thresholds sit 5 points above mode 4's, so ordinary work stays at Apple's request longer
		const uint32_t holdLoad = mode == 5 ? 650 : 600, boostLoad = mode == 5 ? 900 : 850;
		if (stale || load == UINT32_MAX || load < holdLoad) {
			busyStreak = holdStreak = 0;
			busyUntil = 0;
		} else if (holdStreak < 2) {
			++holdStreak;
		}
		if (load != UINT32_MAX && load >= boostLoad) {
			if (busyStreak < 3)
				++busyStreak;
		} else if (!busyUntil || now >= busyUntil) {
			busyStreak = 0;
		}
		// Mode 5 rises slowly and falls quickly: the middle tier needs two samples in a row at holdLoad, and
		// RP0 is held for two sample periods (mode 4: three) after the last sample at boostLoad
		if (load != UINT32_MAX && busyStreak == 3)
			busyUntil = now + (mode == 5 ? 2 : 3) * busySamplePeriod;
		measuredTier = now < busyUntil ? 2 : holdStreak >= (mode == 5 ? 2U : 1U) ? 1 : 0;
		if (mode == 6) {
			// i915 policy on this sample, limited by the AC/battery and thermal ceiling (0: Apple keeps control)
			const auto caps = controller ? readCaps(controller) : 0;
			const uint32_t rp0 = caps & 0xFF, rpn = (caps >> 16) & 0xFF;
			const auto ceiling = __atomic_load_n(&policyLimit, __ATOMIC_RELAXED) & ~BatteryPolicy;
			if (rp0 && rpn && ceiling) {
				const uint32_t top = ceiling >= 2 ? rp0 : rpn + (rp0 - rpn) / 2;
				// i915: the efficient frequency of the pcode, the fused RP1 until it answered or if it does not. Without
				// igfxpwr=4194304 the base ratio stands in for both. The governor keeps them within RPn and the ceiling
				const uint32_t fused = (caps >> 8) & 0xFF, known = __atomic_load_n(&pcodeClient.efficientRatio, __ATOMIC_ACQUIRE);
				const uint32_t base = pcodeClient.efficient && fused ? fused : RPSGovernorBaseRatio;
				governorRatio = governor.update(now, load, bound, rpn, base, rp0, top,
					pcodeClient.efficient && (known & PcodeClient::RatioKnown) ? max(known & 0xFFU, rpn) : 0);
				governorStrict = load != UINT32_MAX || governor.parked;
				governorAt = now;
				governorTop = top;
				// An upper bound says nothing about a busy GPU: keep the last measurement unless the GT idled
				if (load != UINT32_MAX || governor.parked)
					governorBusy = !governor.parked && load >= FlipBoostLoad;
			} else {
				governorRatio = 0;
			}
		}
		previousBusySample = now;
		unsigned periods = mode >= 5 && (load == UINT32_MAX || load < 300) ? 4 : 1;
		busyNext = now + periods * busySamplePeriod;
		if (deadlineBoost && measuredTier && now >= nextVBLRefresh) {
			auto period = __atomic_load_n(&vblPeriod, __ATOMIC_RELAXED);
			nextVBLRefresh = now + (period ? 2 * period : 3 * busySamplePeriod);
			postRC6Event(RefreshVBL, 0);
		}
		if (mode != 4 && now >= busyPublish) {
			postRC6Event(RPSEventBusy, load, (now < busyUntil ? 1U << 16 : 0) |
				(bound == UINT32_MAX ? 0xffffU : bound), result);
			busyPublish = now + 50 * busySamplePeriod;
		}
	}
	// An older sample stops raising Apple's request, so Apple's own down steps go through sooner in mode 5
	const bool fresh = lastHeldSample && now >= lastHeldSample && now - lastHeldSample <= (mode == 5 ? 2 : 3) * busySamplePeriod;
	unsigned boost = fresh ? (mode == 5 ? measuredTier : static_cast<unsigned>(now < busyUntil)) : 0;
	// Mode 6 returns the governor's ratio while it is recent; idle samples keep it current between holds
	if (mode == 6) {
		boost = governorRatio && governorAt && now >= governorAt && now - governorAt <= 10 * busySamplePeriod ?
			governorRatio | (governorStrict ? GovernorStrict : 0U) : 0;
		// Without GovernorStrict the top ratio only raises Apple's request
		if (boost && flipBoost && governorBusy && animation.late(now)) {
			boost = governorTop;
			const uint64_t flip = __atomic_load_n(&animation.last, __ATOMIC_RELAXED);
			if (flip != boostedFlip) {
				boostedFlip = flip;
				__atomic_fetch_add(&flipBoosts, 1U, __ATOMIC_RELAXED);
			}
		}
	}
	__atomic_fetch_and(&rc6Sampler, ~1U, __ATOMIC_RELEASE);
	return boost;
}

// Look up the AC state at most every 10 s and after each wake: the registry walk is the expensive part.
// The first power source that reports ExternalConnected wins (other IOPMPowerSource services may not).
IOReturn IGFX::RPSControlPatch::powerChanged(void *target, void *, UInt32 type, IOService *, void *, vm_size_t) {
	auto self = static_cast<RPSControlPatch *>(target);
	if (type == kIOMessageServiceIsTerminated)
		__atomic_fetch_add(&self->acGeneration, 1U, __ATOMIC_RELEASE);
	else if (type == kIOPMMessageBatteryStatusHasChanged)
		// Battery updates arrive regularly with an unchanged power source: the worker compares the state and
		// invalidates the policy only when the AC state really changed
		__atomic_store_n(&self->acDirty, 1U, __ATOMIC_RELEASE);
	return kIOReturnSuccess;
}

int IGFX::RPSControlPatch::externalPower(uint64_t now) {
	const uint64_t wake = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
	const auto change = __atomic_load_n(&acGeneration, __ATOMIC_ACQUIRE);
	if (change == acConsumed && acCheckedAt && now - acCheckedAt < acCheckInterval && acEpoch == wake &&
		!__atomic_load_n(&acDirty, __ATOMIC_ACQUIRE))
		return acState;
	__atomic_store_n(&acDirty, 0U, __ATOMIC_RELEASE);
	const int previousState = acState;
	acConsumed = change;
	acCheckedAt = now;
	acEpoch = wake;
	acState = -1;
	auto dict = IOService::serviceMatching("IOPMPowerSource");
	auto iter = dict ? IOService::getMatchingServices(dict) : nullptr;
	OSSafeReleaseNULL(dict);
	while (iter && acState < 0) {
		auto object = iter->getNextObject();
		if (!object) break;
		auto source = OSDynamicCast(IOService, object);
		if (!source || source->isInactive())
			continue;
		auto property = source->copyProperty(kIOPMPSExternalConnectedKey);
		if (auto ac = OSDynamicCast(OSBoolean, property)) {
			acState = ac->isTrue() ? 1 : 0;
			if (source != acProvider || !acNotifier) {
				if (acNotifier)
					acNotifier->remove();
				OSSafeReleaseNULL(acProvider);
				source->retain();
				acProvider = source;
				acNotifier = source->registerInterest(gIOGeneralInterest, powerChanged, this);
				auto fresh = source->copyProperty(kIOPMPSExternalConnectedKey);
				auto connected = OSDynamicCast(OSBoolean, fresh);
				acState = connected ? static_cast<int>(connected->isTrue()) : -1;
				OSSafeReleaseNULL(fresh);
			}
		}
		OSSafeReleaseNULL(property);
	}
	OSSafeReleaseNULL(iter);
	// A desktop has no battery and usually no IOPMPowerSource at all: it runs on external power. On a laptop a missing
	// power source stays unknown (its battery driver may be absent or not started yet)
	if (acState < 0 && BaseDeviceInfo::get().modelType == WIOKit::ComputerModel::ComputerDesktop)
		acState = 1;
	if (previousState != acState) {
		// A real change of the power source: the previous policy no longer applies
		uint32_t expected = change;
		if (__atomic_compare_exchange_n(&acGeneration, &expected, change + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			acConsumed = change + 1;
	}
	return acState;
}

void IGFX::RPSControlPatch::sampleVBL() {
	auto generation = currentGeneration();
	uint64_t anchor = 0, period = 0;
	if (discoveryGeneration != generation) {
		discoveryGeneration = generation;
		OSSafeReleaseNULL(timingFramebuffer);
		nextVBLDiscovery = 0;
	}
	if (timingFramebuffer && timingFramebuffer->isInactive())
		OSSafeReleaseNULL(timingFramebuffer);
	auto now = mach_absolute_time();
	auto iter = igpu && !timingFramebuffer && now >= nextVBLDiscovery ? IORegistryIterator::iterateOver(igpu, gIOServicePlane, kIORegistryIterateRecursively) : nullptr;
	if (iter) {
		while (auto obj = iter->getNextObject()) {
			auto fb = static_cast<IOFramebuffer *>(obj->metaCast("IOFramebuffer"));
			uint32_t index;
			if (fb && !fb->isInactive() && AppleIntelFramebufferExplorer::getIndex(fb, index) && !index) {
				fb->retain();
				timingFramebuffer = fb;
				break;
			}
		}
		iter->release();
		nextVBLDiscovery = now + 50 * busySamplePeriod;
	}
	if (timingFramebuffer)
		static_cast<IOFramebuffer *>(timingFramebuffer)->getVBLTime(&anchor, &period);
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(period, &ns);
	if (ns < 4000000 || ns > 50000000)
		period = 0;
	__atomic_fetch_add(&vblSequence, 1U, __ATOMIC_SEQ_CST);
	__atomic_store_n(&vblGeneration, generation, __ATOMIC_SEQ_CST);
	__atomic_store_n(&vblAnchor, anchor, __ATOMIC_SEQ_CST);
	__atomic_store_n(&vblPeriod, period, __ATOMIC_SEQ_CST);
	__atomic_fetch_add(&vblSequence, 1U, __ATOMIC_SEQ_CST);
}

bool IGFX::RPSControlPatch::nearVBL(uint64_t now) {
	auto seq = __atomic_load_n(&vblSequence, __ATOMIC_SEQ_CST);
	auto anchor = __atomic_load_n(&vblAnchor, __ATOMIC_SEQ_CST);
	auto period = __atomic_load_n(&vblPeriod, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&vblGeneration, __ATOMIC_SEQ_CST) != currentGeneration() || (seq & 1) || seq != __atomic_load_n(&vblSequence, __ATOMIC_SEQ_CST) ||
		!period || !anchor || now < anchor || now - anchor >= 6 * period ||
		(lastWake && anchor < __atomic_load_n(lastWake, __ATOMIC_RELAXED)))
		return false;
	return period - (now - anchor) % period <= period / 10;
}

void IGFX::RPSControlPatch::refreshPolicy() {
	unsigned limit = 0;
	const int ac = externalPower(mach_absolute_time());
	uint32_t lo = 0, hi = 0;
	if (interruptRPS.linuxIrq && !__atomic_load_n(&interruptRPS.irqDead, __ATOMIC_RELAXED)) {
		// The hotter one of this core and the package counts
		bool known = thermalMsr && !thermalMsr(0x19c, &lo, &hi) && (lo & (1U << 31));
		uint32_t margin = (lo & 1) ? 0 : (lo >> 16) & 0x7f;
		if (known && packageSensor) {
			known = !thermalMsr(0x1b1, &lo, &hi) && lo != UINT32_MAX;
			margin = min(margin, (lo & 1) ? 0U : (lo >> 16) & 0x7fU);
		}
		__atomic_store_n(&policyLimit, RPSGovernor::thermalCeiling(known, margin) | (ac == 0 ? BatteryPolicy : 0U), __ATOMIC_RELAXED);
		__atomic_store_n(&policyGeneration, acConsumed, __ATOMIC_RELEASE);
		__atomic_store_n(&policyAt, mach_absolute_time(), __ATOMIC_RELEASE);
		return;
	}
	// Read the executing core's digital thermal sensor. Unknown input leaves Apple's request intact.
	if (ac >= 0 && thermalMsr && !thermalMsr(0x19c, &lo, &hi) && (lo & (1U << 31))) {
		unsigned margin = (lo >> 16) & 0x7f;
		if (!(lo & 1) && margin >= 15)
			limit = ac == 1 && margin >= 25 ? 2 : 1;
	}
	if (packageSensor) {
		if (!thermalMsr || thermalMsr(0x1b1, &lo, &hi) || lo == UINT32_MAX) {
			limit = 0;
		} else {
			unsigned margin = (lo >> 16) & 127;
			if ((lo & 1) || margin < 15)
				limit = 0;
			else if (margin < 25)
				limit = min(1U, limit);
		}
	}
	// Publish the power source with its ceiling as one snapshot.
	__atomic_store_n(&policyLimit, limit | (ac == 0 ? BatteryPolicy : 0U), __ATOMIC_RELAXED);
	__atomic_store_n(&policyGeneration, acConsumed, __ATOMIC_RELEASE);
	__atomic_store_n(&policyAt, mach_absolute_time(), __ATOMIC_RELEASE);
}

void IGFX::RPSControlPatch::sampleEPP() {
	uint32_t epp = UINT32_MAX, lo = 0, hi = 0;
	// Sample the worker CPU. Respect package delegation when its local EPP is not valid.
	auto irq = IOSimpleLockLockDisableInterrupt(logLock);
	auto epoch = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
	if (callbackIGFX->lifecycle) epoch = callbackIGFX->token();
	if (readMsr && !readMsr(0x770, &lo, &hi) && (lo & 1) &&
		!readMsr(0x774, &lo, &hi)) {
		// Bit 42 of IA32_HWP_REQUEST selects package control: then the package request holds the preference
		if (!(hi & (1U << 10)))
			epp = lo >> 24;
		else if (!readMsr(0x772, &lo, &hi))
			epp = lo >> 24;
	}
	IOSimpleLockUnlockEnableInterrupt(logLock, irq);
	// Both directions follow the CPU's own preference: EPP 128-255 (power saving) defers the extra RP0
	// boost, EPP 0-63 (performance) boosts after one busy interval instead of two, 64-127 keeps the default.
	// Each hint lasts two sampling intervals and expires on a read failure. No MSR is written.
	const bool known = (mode == 1 || mode == 4 || mode == 5) && epp != UINT32_MAX;
	const bool defer = known && epp >= 128;
	const bool fast = mode == 1 && known && epp <= 63;
	const uint64_t until = mach_absolute_time() + 2 * telemetryInterval;
	__atomic_store_n(&deferBoostUntil, defer ? until : 0, __ATOMIC_RELAXED);
	__atomic_store_n(&fastBoostUntil, fast ? until : 0, __ATOMIC_RELAXED);
	__atomic_store_n(&eppEpoch, epoch, __ATOMIC_RELEASE);
#ifdef DEBUG
	if (!observe)
		return;
	if (epp == UINT32_MAX)
		unpublish("weg-power-hwp-epp");
	else
		publish("weg-power-hwp-epp", epp);
	publish("weg-power-defer-rp0", static_cast<uint32_t>(defer));
	publish("weg-power-boost-bias", defer ? "power saving: RP0 boost deferred" :
			fast ? "performance: RP0 boost after one busy interval" : "balanced: default RP0 boost");
#endif
}
