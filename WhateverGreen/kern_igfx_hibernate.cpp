//
//  kern_igfx_hibernate.cpp
//  WhateverGreen
//
//  The display off and on after hibernation (-igfxs4cycle) and for the dynamic display clock.
//

#include "kern_igfx_pm.hpp"
#include "kern_igfx_handoff.hpp"
#include <Headers/kern_time.hpp>

// MARK: - Hibernate Display Cycle

bool IGFX::HibernateDisplayCycle::wakingFromHibernate() const {
	return hibernateState && __atomic_load_n(hibernateState, __ATOMIC_ACQUIRE) == kWakingFromHibernate;
}

void IGFX::HibernateDisplayCycle::processKernel(KernelPatcher &patcher, DeviceInfo *info) {
	const bool requested = checkKernelArgument("-igfxs4cycle") ||
		(info->videoBuiltin && propertyOn(info->videoBuiltin, "enable-hibernate-display-cycle"));
	// Skylake and newer have the Gen9+ framebuffer drivers
	const bool fix = !checkKernelArgument("-igfxnos4fix") && BaseDeviceInfo::get().cpuGeneration >= CPUInfo::CpuGeneration::Skylake;
	const bool byDefault = BranchDefaults::HibernateDisplayCycle && fix;
	handoffRequested = checkKernelArgument("-igfxs4handoff") ||
		(info->videoBuiltin && propertyOn(info->videoBuiltin, "enable-hibernate-display-handoff"));
	handoff = handoffRequested || (BranchDefaults::HibernateDisplayHandoff && fix && !checkKernelArgument("-igfxnos4handoff") &&
		!(info->videoBuiltin && propertyOn(info->videoBuiltin, "disable-hibernate-display-handoff")));
	// The cycle is what is left if the handoff does not work
	cycles = requested || byDefault || (handoff && fix);
	const bool hibernate = cycles || handoff;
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
			cycles = handoff = false;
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
		enabled = cycles = handoff = false;
		return;
	}

	if (handoff)
		requiresPatchingFramebuffer = requiresMMIORegistersReadAccess = true;
	if (!hibernateState || !cycles)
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
			__atomic_store_n(&self->handoffState, HandoffPending, __ATOMIC_RELEASE);
			thread_call_cancel(static_cast<thread_call_t>(self->cycleCall));
			break;
		case kIOMessageSystemWillPowerOn:
		case kIOMessageSystemHasPoweredOn: {
			if (!self->cycles || !self->wakingFromHibernate())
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

void IGFX::HibernateDisplayCycle::enter(CyclePhase phase, uint64_t generation, uint32_t milliseconds) {
	uint64_t deadline;
	clock_interval_to_deadline(milliseconds, kMillisecondScale, &deadline);
	// The low two bits carry the phase, the rest the wake generation
	thread_call_enter1_delayed(static_cast<thread_call_t>(cycleCall),
		reinterpret_cast<thread_call_param_t>(static_cast<uintptr_t>(generation << 2) | phase), deadline);
}

void IGFX::HibernateDisplayCycle::schedule(const char *reason) {
	if (!__atomic_exchange_n(&armed, false, __ATOMIC_ACQ_REL))
		return;
	const auto generation = __atomic_load_n(&wakeGeneration, __ATOMIC_ACQUIRE);
	__atomic_store_n(&handoffWaits, 0, __ATOMIC_RELAXED);
	DBGLOG("igfx", "HDC: Wake from hibernation (%s), turning the display off and on in %u ms%s.", reason, delay, orgHwSetMode ? " unless the handoff works" : "");
	enter(PhaseOffWake, generation, delay);
}

bool IGFX::HibernateDisplayCycle::cycleSoon() {
	if (!enabled || !cycleCall || !__atomic_load_n(&wrangler, __ATOMIC_ACQUIRE))
		return false;
	enter(PhaseOff, __atomic_load_n(&wakeGeneration, __ATOMIC_ACQUIRE), kDefaultDelay);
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

	if (phase == PhaseOffWake && self->orgHwSetMode) {
		const auto state = __atomic_load_n(&self->handoffState, __ATOMIC_ACQUIRE);
		if (state == HandoffDone) {
			DBGLOG("igfx", "HDC: The handoff worked, the display is not turned off.");
			return;
		}
		// The panel may still be on its way up when the wrangler says that it is on
		if (state != HandoffFailed && __atomic_fetch_add(&self->handoffWaits, 1, __ATOMIC_RELAXED) < kHandoffWaits) {
			self->enter(PhaseOffWake, generation, kHandoffWait);
			return;
		}
	}

	if (phase == PhaseOff || phase == PhaseOffWake) {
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
		self->enter(PhaseOn, generation, kOffTime + kOnMargin);
	} else if (phase == PhaseOn) {
		const bool on = self->request(kOSBooleanFalse);
		SYSLOG_COND(!on, "igfx", "HDC: Failed to turn the display back on.");
		if (on)
			DBGLOG("igfx", "HDC: Turned the display back on.");
	}
}

// MARK: - Hibernate Display Handoff

void IGFX::HibernateDisplayCycle::processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (!handoff)
		return;
	// The KBL framebuffer only when asked for, the handoff has not been run there
	const auto framebuffer = callbackIGFX->getRealFramebuffer(index);
	if (framebuffer != &kextIntelCFLFb && !(framebuffer == &kextIntelKBLFb && handoffRequested)) {
		SYSLOG_COND(handoffRequested, "igfx", "HDH: only the CFL and KBL framebuffers are supported, off");
		return;
	}

	static constexpr const char *symbols[] {
		"__ZN31AppleIntelFramebufferController9hwSetModeEP21AppleIntelFramebufferP21AppleIntelDisplayPathPK29IODetailedTimingInformationV2",
		"__ZN31AppleIntelFramebufferController14DisableDisplayEP21AppleIntelFramebufferP21AppleIntelDisplayPathbh",
		"__ZN31AppleIntelFramebufferController15hwSetPanelPowerEj"
	};
	mach_vm_address_t functions[arrsize(symbols)] {};
	for (size_t i = 0; i < arrsize(symbols); i++) {
		functions[i] = patcher.solveSymbol(index, symbols[i], address, size);
		if (functions[i] < address || functions[i] >= address + size) {
			patcher.clearError();
			SYSLOG("igfx", "HDH: function %lu is missing, off", i);
			return;
		}
	}

	// The functions are 0xCC8 and 0xC32 bytes long in 15.8.2 (CFL), shorter in KBL
	const auto code = [&](size_t i) { return reinterpret_cast<const uint8_t *>(functions[i]); };
	const auto length = [&](size_t i) { return min(static_cast<size_t>(0xD00), static_cast<size_t>(address + size - functions[i])); };
	if (!callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32 || !Handoff::checkLayout(code(1), length(1), code(0), length(0))) {
		SYSLOG("igfx", "HDH: unknown framebuffer driver, off");
		return;
	}
	orgDisableDisplay = reinterpret_cast<decltype(orgDisableDisplay)>(functions[1]);
	orgHwSetPanelPower = reinterpret_cast<decltype(orgHwSetPanelPower)>(functions[2]);

	KernelPatcher::RouteRequest request(symbols[0], wrapHwSetMode, orgHwSetMode);
	if (!patcher.routeMultiple(index, &request, 1, address, size)) {
		patcher.clearError();
		SYSLOG("igfx", "HDH: failed to route hwSetMode, off");
		return;
	}
	DBGLOG("igfx", "HDH: Enabled, the display of the firmware is turned off before the first modeset after an S4 wake.");
}

bool IGFX::HibernateDisplayCycle::turnOffFirmwareDisplay(void *controller, void *framebuffer, void *path) {
	auto read = [controller](uint32_t reg) { return callbackIGFX->nativeReadRegister32(controller, reg); };
	auto &state = getMember<uint32_t>(path, Handoff::PathState);
	const auto conf = read(Handoff::PipeConfEDP), func = read(Handoff::TransDdiEDP);
	// Any other pipe or port would not be the one that DisableDisplay() turns off
	if (state != Handoff::StateOff || getMember<uint32_t>(path, Handoff::PathPipe) != 0 ||
		getMember<uint8_t>(path, Handoff::PathPort) != 0 || !Handoff::showsPipeA(conf, func)) {
		SYSLOG("igfx", "HDH: no display of the firmware to turn off (state %u, pipe %u, 0x%x, 0x%x).", state,
			   getMember<uint32_t>(path, Handoff::PathPipe), conf, func);
		return false;
	}

	// As AppleIntelFramebuffer::enableController() does at boot
	state = Handoff::StateOn;
	orgDisableDisplay(controller, framebuffer, path, true, 0);
	state = Handoff::StateOff;
	// And as doSetPowerState() does when the display goes to sleep. LightUpEDP() powers the panel on again
	orgHwSetPanelPower(controller, 0);

	const auto after = read(Handoff::PipeConfEDP), panel = read(Handoff::PanelStatus);
	if (Handoff::isOff(after, panel))
		return true;
	SYSLOG("igfx", "HDH: the display of the firmware is still on (0x%x, 0x%x).", after, panel);
	return false;
}

int IGFX::HibernateDisplayCycle::wrapHwSetMode(void *controller, void *framebuffer, void *path, const void *timing) {
	auto &self = callbackIGFX->modHibernateDisplayCycle;
	uint32_t expected = HandoffPending;
	// Once per S4 wake, at the first modeset of the internal panel
	if (!path || !self.wakingFromHibernate() || getMember<uint32_t>(path, Handoff::PathType) != Handoff::TypeEDP ||
		!__atomic_compare_exchange_n(&self.handoffState, &expected, HandoffRunning, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		return self.orgHwSetMode(controller, framebuffer, path, timing);

	const auto start = getCurrentTimeNs();
	const bool off = self.turnOffFirmwareDisplay(controller, framebuffer, path);
	const auto middle = getCurrentTimeNs();
	const auto result = self.orgHwSetMode(controller, framebuffer, path, timing);
	const auto conf = callbackIGFX->nativeReadRegister32(controller, Handoff::PipeConfEDP);
	const auto panel = callbackIGFX->nativeReadRegister32(controller, Handoff::PanelStatus);
	const bool done = off && !result && Handoff::isOn(conf, panel);
	const auto dark = (middle - start) / 1000000, lit = (getCurrentTimeNs() - middle) / 1000000;
	if (done)
		DBGLOG("igfx", "HDH: The display of the firmware was turned off in %llu ms and the panel was lit in %llu ms.", dark, lit);
	else
		SYSLOG("igfx", "HDH: No handoff (off %d, modeset 0x%x, 0x%x, 0x%x, %llu and %llu ms)%s.", off, result, conf, panel, dark, lit,
			   self.cycles ? ", the display is cycled" : "");
	// Not if the system has started to sleep again in the meantime, the next wake starts from HandoffPending
	expected = HandoffRunning;
	__atomic_compare_exchange_n(&self.handoffState, &expected, done ? HandoffDone : HandoffFailed, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
	return result;
}
