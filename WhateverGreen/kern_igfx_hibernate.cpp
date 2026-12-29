//
//  kern_igfx_hibernate.cpp
//  WhateverGreen
//
//  The display off and on after hibernation (-igfxs4cycle) and for the dynamic display clock.
//

#include "kern_igfx_pm.hpp"

// MARK: - Hibernate Display Cycle

bool IGFX::HibernateDisplayCycle::wakingFromHibernate() const {
	return hibernateState && __atomic_load_n(hibernateState, __ATOMIC_ACQUIRE) == kWakingFromHibernate;
}

void IGFX::HibernateDisplayCycle::processKernel(KernelPatcher &patcher, DeviceInfo *info) {
	const bool requested = checkKernelArgument("-igfxs4cycle") ||
		(info->videoBuiltin && propertyOn(info->videoBuiltin, "enable-hibernate-display-cycle"));
	// Skylake and newer have the Gen9+ framebuffer drivers
	const bool byDefault = BranchDefaults::HibernateDisplayCycle && !checkKernelArgument("-igfxnos4fix") &&
		BaseDeviceInfo::get().cpuGeneration >= CPUInfo::CpuGeneration::Skylake;
	const bool hibernate = requested || byDefault;
	// igfxpwr=4 only calls cycleSoon(). Its submodule comes first in the list, so it has read its options already
	const bool clock = callbackIGFX->modCoreDisplayClockLimit.needsDisplayCycle();
	enabled = hibernate || clock;
	if (!enabled)
		return;

	uint32_t value = 0;
	if (PE_parse_boot_argn("igfxs4cycledelay", &value, sizeof(value)) ||
		(info->videoBuiltin && WIOKit::getOSDataValue(info->videoBuiltin, "hibernate-display-cycle-delay", value)))
		delay = value > kMaxDelay ? kMaxDelay : value;

	// The restore sets kIOHibernateStateWakingFromHibernate and the next sleep clears it,
	// so it tells an S4 wake apart from an S3 wake for the whole time the system is awake.
	// Without it no wake counts as one from hibernation, and only cycleSoon() is left.
	if (hibernate) {
		hibernateState = reinterpret_cast<const uint32_t *>(patcher.solveSymbol(KernelPatcher::KernelID, "_gIOHibernateState"));
		if (!hibernateState) {
			patcher.clearError();
			SYSLOG("igfx", "HDC: Failed to resolve gIOHibernateState, the hibernate display cycle stays off.");
			if (!clock) {
				enabled = false;
				return;
			}
		}
	}

	cycleCall = thread_call_allocate(reinterpret_cast<thread_call_func_t>(cycle), this);
	auto rootDomain = IOService::getPMRootDomain();
	auto matching = IOService::serviceMatching("IODisplayWrangler");
	if (cycleCall && rootDomain && matching) {
		// Same registration as registerSleepWakeInterest(): system sleep and wake messages
		systemNotifier = rootDomain->registerInterest(gIOGeneralInterest, systemPowerChanged, this);
		if (systemNotifier)
			publishNotifier = IOService::addMatchingNotification(gIOFirstPublishNotification, matching, wranglerPublished, this);
	}
	OSSafeReleaseNULL(matching);

	if (!systemNotifier || !publishNotifier) {
		SYSLOG("igfx", "HDC: Failed to register the power notifications, the display cycle stays off.");
		deinit();
		enabled = false;
		return;
	}

	if (!hibernateState)
		return;
	if (info->videoBuiltin)
		diagProperty(info->videoBuiltin, "weg-hibernate-display-cycle-delay", delay, 32);
	DBGLOG("igfx", "HDC: Enabled, the display is cycled %u ms after it powers on after an S4 wake.", delay);
}

void IGFX::HibernateDisplayCycle::deinit() {
	if (systemNotifier) {
		systemNotifier->remove();
		systemNotifier = nullptr;
	}
	if (publishNotifier) {
		publishNotifier->remove();
		publishNotifier = nullptr;
	}
	if (wranglerNotifier) {
		wranglerNotifier->remove();
		wranglerNotifier = nullptr;
	}
	if (cycleCall) {
		auto call = static_cast<thread_call_t>(cycleCall);
		thread_call_cancel(call);
		while (!thread_call_free(call))
			IOSleep(1);
		cycleCall = nullptr;
	}
	OSSafeReleaseNULL(wrangler);
}

IOReturn IGFX::HibernateDisplayCycle::systemPowerChanged(void *target, void *, UInt32 messageType, IOService *, void *, vm_size_t) {
	auto self = static_cast<HibernateDisplayCycle *>(target);
	switch (messageType) {
		case kIOMessageSystemWillSleep:
			// A new sleep invalidates whatever the previous wake scheduled
			__atomic_add_fetch(&self->wakeGeneration, 1, __ATOMIC_ACQ_REL);
			__atomic_store_n(&self->armed, false, __ATOMIC_RELEASE);
			thread_call_cancel(static_cast<thread_call_t>(self->cycleCall));
			break;
		case kIOMessageSystemWillPowerOn:
		case kIOMessageSystemHasPoweredOn: {
			if (!self->wakingFromHibernate())
				break;
			// Arm once per wake: both messages arrive, and a dark wake may precede the full wake
			const auto generation = __atomic_load_n(&self->wakeGeneration, __ATOMIC_ACQUIRE);
			if (__atomic_exchange_n(&self->armedGeneration, generation, __ATOMIC_ACQ_REL) == generation)
				break;
			__atomic_store_n(&self->armed, true, __ATOMIC_RELEASE);
			// The display may already be on when the system message arrives
			auto wrangler = __atomic_load_n(&self->wrangler, __ATOMIC_ACQUIRE);
			if (wrangler && wrangler->getPowerState() >= kWranglerPowerStateMax)
				self->schedule("display already on");
			break;
		}
		default:
			break;
	}
	// Acknowledge right away: returnValue stays 0, so no reply is awaited
	return kIOReturnSuccess;
}

bool IGFX::HibernateDisplayCycle::wranglerPublished(void *target, void *, IOService *newService, IONotifier *) {
	auto self = static_cast<HibernateDisplayCycle *>(target);
	// There is one display wrangler, published once; keep the first one until deinit()
	if (!newService || __atomic_load_n(&self->wrangler, __ATOMIC_ACQUIRE))
		return true;
	newService->retain();
	// Released in deinit(). A plain aligned pointer store after a release fence publishes it to the
	// atomic loads elsewhere (and keeps the reference visible to the static analyzer).
	__atomic_thread_fence(__ATOMIC_RELEASE);
	self->wrangler = newService;
	// IOPMrootDomain follows the display power the same way (displayWranglerNotification)
	self->wranglerNotifier = newService->registerInterest(gIOGeneralInterest, wranglerPowerChanged, self);
	SYSLOG_COND(!self->wranglerNotifier, "igfx", "HDC: Failed to follow the display wrangler power state.");
	return true;
}

IOReturn IGFX::HibernateDisplayCycle::wranglerPowerChanged(void *target, void *, UInt32 messageType, IOService *, void *messageArgument, vm_size_t) {
	auto self = static_cast<HibernateDisplayCycle *>(target);
	if (messageType == kIOMessageDeviceHasPoweredOn && messageArgument) {
		auto params = static_cast<IOPowerStateChangeNotification *>(messageArgument);
		if (params->stateNumber >= kWranglerPowerStateMax)
			self->schedule("display on");
	}
	// Not a client that needs to be waited for
	return kIOReturnUnsupported;
}

void IGFX::HibernateDisplayCycle::schedule(const char *reason) {
	if (!__atomic_exchange_n(&armed, false, __ATOMIC_ACQ_REL))
		return;
	const auto generation = __atomic_load_n(&wakeGeneration, __ATOMIC_ACQUIRE);
	uint64_t deadline;
	clock_interval_to_deadline(delay, kMillisecondScale, &deadline);
	DBGLOG("igfx", "HDC: Wake from hibernation (%s), turning the display off and on in %u ms.", reason, delay);
	// The low two bits carry the phase, the rest the wake generation
	thread_call_enter1_delayed(static_cast<thread_call_t>(cycleCall),
		reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(generation << 2) | PhaseOff), deadline);
}

bool IGFX::HibernateDisplayCycle::cycleSoon() {
	if (!enabled || !cycleCall || !__atomic_load_n(&wrangler, __ATOMIC_ACQUIRE))
		return false;
	const auto generation = __atomic_load_n(&wakeGeneration, __ATOMIC_ACQUIRE);
	uint64_t deadline;
	clock_interval_to_deadline(kDefaultDelay, kMillisecondScale, &deadline);
	thread_call_enter1_delayed(static_cast<thread_call_t>(cycleCall),
		reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(generation << 2) | PhaseOff), deadline);
	return true;
}

bool IGFX::HibernateDisplayCycle::request(OSObject *idle) {
	auto wrangler = __atomic_load_n(&this->wrangler, __ATOMIC_ACQUIRE);
	auto dict = OSDictionary::withCapacity(1);
	if (!wrangler || !dict || !dict->setObject("IORequestIdle", idle)) {
		OSSafeReleaseNULL(dict);
		return false;
	}
	// IODisplayWrangler::setProperties: a number idles the display for that many ms (display sleep),
	// false clears the idle period and tickles it back on. pmset displaysleepnow uses the same key.
	auto result = wrangler->setProperties(dict);
	dict->release();
	return result == kIOReturnSuccess;
}

void IGFX::HibernateDisplayCycle::cycle(void *param0, void *param1) {
	auto self = static_cast<HibernateDisplayCycle *>(param0);
	const auto value = reinterpret_cast<uintptr_t>(param1);
	const auto phase = value & 3;
	const auto generation = static_cast<uint64_t>(value >> 2);
	auto wrangler = __atomic_load_n(&self->wrangler, __ATOMIC_ACQUIRE);
	if (!wrangler || generation != __atomic_load_n(&self->wakeGeneration, __ATOMIC_ACQUIRE))
		return;

	if (phase == PhaseOff) {
		if (wrangler->getPowerState() < kWranglerPowerStateMax) {
			SYSLOG("igfx", "HDC: The display is no longer on, the cycle is skipped.");
			return;
		}
		auto idle = OSNumber::withNumber(kOffTime, 32);
		const bool off = idle && self->request(idle);
		OSSafeReleaseNULL(idle);
		if (!off) {
			SYSLOG("igfx", "HDC: Failed to turn the display off.");
			return;
		}
		uint64_t deadline;
		clock_interval_to_deadline(kOffTime + kOnMargin, kMillisecondScale, &deadline);
		thread_call_enter1_delayed(static_cast<thread_call_t>(self->cycleCall),
			reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(generation << 2) | PhaseOn), deadline);
	} else if (phase == PhaseOn) {
		const bool on = self->request(kOSBooleanFalse);
		SYSLOG_COND(!on, "igfx", "HDC: Failed to turn the display back on.");
		if (on)
			DBGLOG("igfx", "HDC: Turned the display back on.");
	}
}
