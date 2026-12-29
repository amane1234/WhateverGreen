//
//  kern_igfx_panel.cpp
//  WhateverGreen
//
//  The internal panel: refresh rate switching (-igfxdrrs) and 6 bpc dithering (-igfxdither6).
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
#include "kern_igfx_drrs.hpp"
#include "kern_igfx_vbt.hpp"

// MARK: - Panel DRRS

namespace {
constexpr uint64_t DRRSIdleNs = 1000ULL * 1000 * 1000;

uint64_t drrsIdleTime() {
	uint64_t time;
	nanoseconds_to_absolutetime(DRRSIdleNs, &time);
	return time;
}

// Copy physical memory of the firmware (not RAM macOS manages). The caller frees the buffer with IOFree
uint8_t *copyFirmwareMemory(uint64_t address, size_t size) {
	auto descriptor = IOMemoryDescriptor::withPhysicalAddress(static_cast<IOPhysicalAddress>(address), size, kIODirectionIn);
	if (!descriptor)
		return nullptr;
	uint8_t *copy = nullptr;
	if (auto map = descriptor->map(kIOMapReadOnly)) {
		copy = static_cast<uint8_t *>(IOMalloc(size));
		if (copy)
			lilu_os_memcpy(copy, reinterpret_cast<const void *>(map->getVirtualAddress()), size);
		map->release();
	}
	descriptor->release();
	return copy;
}

// 1 on external power, 0 on battery, -1 when the power source does not tell
int externalPowerOf(IOService *source) {
	auto property = source->copyProperty(kIOPMPSExternalConnectedKey);
	auto connected = OSDynamicCast(OSBoolean, property);
	const int result = connected ? static_cast<int>(connected->isTrue()) : -1;
	OSSafeReleaseNULL(property);
	return result;
}
} // namespace

void IGFX::PanelDRRS::init() {
	requiresPatchingFramebuffer = true;
	requiresGlobalFramebufferControllersAccess = true;
	requiresMMIORegistersReadAccess = true;
	requiresMMIORegistersWriteAccess = true;
}

void IGFX::PanelDRRS::processKernel(KernelPatcher &, DeviceInfo *info) {
	const auto generation = BaseDeviceInfo::get().cpuGeneration;
	enabled = info->videoBuiltin && !info->reportedFramebufferIsConnectorLess && !callbackIGFX->disableAccel &&
		(generation == CPUInfo::CpuGeneration::KabyLake || generation == CPUInfo::CpuGeneration::CoffeeLake ||
		 generation == CPUInfo::CpuGeneration::CometLake) &&
		(checkKernelArgument("-igfxdrrs") || propertyOn(info->videoBuiltin, "enable-drrs"));
	if (!enabled)
		return;
	device = info->videoBuiltin;
	ignoreVBT = checkKernelArgument("-igfxdrrsforce") || propertyOn(info->videoBuiltin, "force-drrs");
	batteryOnly = checkKernelArgument("-igfxdrrsbat") || propertyOn(info->videoBuiltin, "drrs-battery-only");
	opRegion = WIOKit::readPCIConfigValue(info->videoBuiltin, PCIConfigASLS, 0, 32);
	lock = IOSimpleLockAlloc();
	idleCall = thread_call_allocate(idle, this);
	if (!lock || !idleCall) {
		SYSLOG("igfx", "DRRS: out of memory, off");
		deinit();
		enabled = false;
	}
}

void IGFX::PanelDRRS::deinit() {
	routed = false;
	if (idleCall) {
		auto call = static_cast<thread_call_t>(idleCall);
		thread_call_cancel(call);
		while (!thread_call_free(call))
			IOSleep(1);
		idleCall = nullptr;
	}
	releasePowerSource();
	if (lock) {
		IOSimpleLockFree(lock);
		lock = nullptr;
	}
}

void IGFX::PanelDRRS::processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	const auto framebuffer = callbackIGFX->getRealFramebuffer(index);
	if (framebuffer != &kextIntelKBLFb && framebuffer != &kextIntelCFLFb) {
		SYSLOG("igfx", "DRRS: only the KBL and CFL framebuffers are supported, off");
		return;
	}
	KernelPatcher::RouteRequest requests[] {
		{"__ZN21AppleIntelFramebuffer22PerformFlipTransactionEP30IOAccelDisplayPipeTransaction2yP21FlipTransactionParams", wrapPerformFlip, orgPerformFlip},
		{"__ZN31AppleIntelFramebufferController16hwSetCursorStateEP21AppleIntelFramebufferiibb", wrapSetCursorState, orgSetCursorState},
		{"__ZN21AppleIntelFramebuffer15doSetPowerStateEj", wrapSetPowerState, orgSetPowerState}
	};
	// All or nothing: a missed kind of activity would leave the panel at the low rate
	if (!patcher.routeMultiple(index, requests, address, size)) {
		SYSLOG("igfx", "DRRS: failed to route the framebuffer, off");
		patcher.clearError();
		return;
	}
	routed = true;
	auto &writes = callbackIGFX->modMMIORegistersWriteSupport.prologueList;
	writes.add(&dPipeConf);
	writes.add(&dDataM);
	writes.add(&dDataN);
	writes.add(&dLinkM);
	writes.add(&dLinkN);
}

void IGFX::PanelDRRS::arm(uint64_t deadline) {
	armed = true;
	thread_call_enter_delayed(static_cast<thread_call_t>(idleCall), deadline);
}

// Anything that changes the screen or its configuration: back to Apple's values before it goes on
void IGFX::PanelDRRS::activity() {
	if (!routed)
		return;
	auto controller = callbackIGFX->defaultController();
	// The driver can move the cursor from its interrupt handler, also on the CPU that holds the lock
	auto irq = IOSimpleLockLockDisableInterrupt(lock);
	lastActivity = mach_absolute_time();
	restore(controller);
	if (!armed && !unsupported)
		arm(lastActivity + drrsIdleTime());
	IOSimpleLockUnlockEnableInterrupt(lock, irq);
}

// A flip or cursor update: one of an external display does not change what the panel shows
void IGFX::PanelDRRS::screenUpdate(void *framebuffer) {
	auto panel = __atomic_load_n(&panelFramebuffer, __ATOMIC_ACQUIRE);
	if (!panel || !framebuffer || framebuffer == panel)
		activity();
}

void IGFX::PanelDRRS::restore(void *controller) {
	if (!low)
		return;
	// Without access the display is changing its power state, and Apple programs M/N again afterwards
	const auto epoch = callbackIGFX->token();
	if (controller && callbackIGFX->beginAccess(controller, epoch)) {
		// Only undo our own values: anything else was written by someone else since
		if (callbackIGFX->readRegister32(controller, LinkM1) == linkLow) {
			callbackIGFX->writeRegister32(controller, DataM1, dataHigh);
			callbackIGFX->writeRegister32(controller, LinkM1, linkHigh);
			callbackIGFX->writeRegister32(controller, LinkN1, callbackIGFX->readRegister32(controller, LinkN1));
		}
		callbackIGFX->endAccess();
	}
	low = false;
}

const char *IGFX::PanelDRRS::downclock(void *controller) {
	const uint32_t conf = callbackIGFX->readRegister32(controller, PipeConfEDP);
	// bit 31 enable, bits 22:21 interlace
	if (conf == UINT32_MAX || !(conf & (1U << 31)) || (conf & (3U << 21)))
		return "waiting: the eDP transcoder is off or interlaced";
	const uint32_t data = callbackIGFX->readRegister32(controller, DataM1);
	const uint32_t link = callbackIGFX->readRegister32(controller, LinkM1);
	const uint32_t linkN = callbackIGFX->readRegister32(controller, LinkN1);
	const uint32_t dpll = callbackIGFX->readRegister32(controller, DPLLControl1);
	if (data == UINT32_MAX || link == UINT32_MAX || linkN == UINT32_MAX || dpll == UINT32_MAX || !(dpll & 1))
		return "waiting: the link registers are unreadable";
	// DPLL_CTRL1 link rate of DPLL0 as link symbol clocks in kHz
	static const uint32_t linkClocks[8] {540000, 270000, 162000, 324000, 216000, 432000, 0, 0};
	// The mode in use must be the panel's preferred one, otherwise the low clock is not known to work
	if (!drrsClockMatches(link, linkN, linkClocks[(dpll >> 1) & 7], highClock))
		return "off: the current pixel clock is not the preferred mode of the panel";
	dataHigh = data;
	linkHigh = link;
	linkLow = drrsScaleM(link, lowClock, highClock);
	callbackIGFX->writeRegister32(controller, DataM1, drrsScaleM(data, lowClock, highClock));
	callbackIGFX->writeRegister32(controller, LinkM1, linkLow);
	// Writing LINK_N1 arms the double buffered M/N update
	callbackIGFX->writeRegister32(controller, LinkN1, linkN);
	low = true;
	++switches;
	return "low refresh rate";
}

// AppleBacklightDisplay is the internal panel
bool IGFX::PanelDRRS::readEDID() {
	auto matching = IOService::serviceMatching("AppleBacklightDisplay");
	if (!matching)
		return false;
	auto iterator = IOService::getMatchingServices(matching);
	matching->release();
	if (!iterator)
		return false;
	bool found = false;
	if (auto display = OSDynamicCast(IOService, iterator->getNextObject())) {
		auto property = display->copyProperty("IODisplayEDID");
		if (auto data = OSDynamicCast(OSData, property)) {
			found = true;
			// IOFramebuffer <- IODisplayConnect <- AppleBacklightDisplay
			for (auto provider = display->getProvider(); provider; provider = provider->getProvider())
				if (provider->metaCast("IOFramebuffer")) {
					__atomic_store_n(&panelFramebuffer, static_cast<void *>(provider), __ATOMIC_RELEASE);
					break;
				}
			SYSLOG_COND(!panelFramebuffer, "igfx", "DRRS: the framebuffer of the panel is unknown, updates of every display count");
			auto edid = static_cast<const uint8_t *>(data->getBytesNoCopy());
			uint32_t high = 0, lower = 0, minRefresh = 0;
			auto refusal = BranchDefaults::DRRSWithoutVBT ? nullptr : checkVBT(edid, data->getLength(), minRefresh);
			if (refusal && ignoreVBT)
				SYSLOG("igfx", "DRRS: forced, but the VBT check says %s", refusal);
			if (refusal && !ignoreVBT) {
				unsupported = true;
				status = refusal;
				SYSLOG("igfx", "DRRS: %s (-igfxdrrsforce ignores this)", status);
			} else if (drrsFindModes(edid, data->getLength(), minRefresh, high, lower)) {
				highClock = high;
				lowClock = lower;
				SYSLOG("igfx", "DRRS: the panel switches between %u and %u kHz", high, lower);
			} else {
				unsupported = true;
				status = "off: the EDID lists no lower refresh rate";
				SYSLOG("igfx", "DRRS: %s", status);
			}
		}
		OSSafeReleaseNULL(property);
	}
	iterator->release();
	return found;
}

// i915 switches only when the VBT declares seamless DRRS for the panel. Returns the reason if it does not
const char *IGFX::PanelDRRS::checkVBT(const uint8_t *edid, size_t size, uint32_t &minRefresh) {
	if (!opRegion || opRegion == UINT32_MAX)
		return "off: the firmware provides no OpRegion with a VBT";
	auto region = copyFirmwareMemory(opRegion, VBTLocation::OpRegionSize);
	if (!region)
		return "off: the OpRegion of the firmware cannot be read";
	VBTLocation location {};
	VBTPanelDRRS panel {};
	auto support = VBTPanelDRRS::Invalid;
	if (vbtLocate(region, opRegion, location)) {
		if (location.externalSize) {
			if (auto vbt = copyFirmwareMemory(location.external, location.externalSize)) {
				support = vbtPanelDRRS(vbt, location.externalSize, edid, size, panel);
				IOFree(vbt, location.externalSize);
			}
		}
		if (support == VBTPanelDRRS::Invalid)
			support = vbtPanelDRRS(region + location.offset, location.size, edid, size, panel);
	}
	IOFree(region, VBTLocation::OpRegionSize);
	switch (support) {
		case VBTPanelDRRS::Seamless:
			SYSLOG("igfx", "DRRS: VBT %u declares seamless DRRS for panel %u, lowest rate %u Hz (0: no limit)",
				panel.version, panel.panel, panel.minRefresh);
			minRefresh = panel.minRefresh;
			return nullptr;
		case VBTPanelDRRS::Static:
			return "off: the VBT allows a refresh rate change with a modeset only";
		case VBTPanelDRRS::Off:
			return "off: the VBT declares no DRRS for the panel";
		case VBTPanelDRRS::UnknownPanel:
			return "off: the VBT does not know the panel";
		default:
			return "off: the firmware provides no valid VBT";
	}
}

void IGFX::PanelDRRS::releasePowerSource() {
	if (powerNotifier) {
		powerNotifier->remove();
		powerNotifier = nullptr;
	}
	OSSafeReleaseNULL(powerSource);
}

// Only a power source that says so counts as battery power: desktops and laptops without a battery driver do not
bool IGFX::PanelDRRS::onBattery() {
	if (__atomic_exchange_n(&powerSourceGone, 0U, __ATOMIC_ACQ_REL))
		releasePowerSource();
	if (!powerSource) {
		auto matching = IOService::serviceMatching("IOPMPowerSource");
		auto iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
		OSSafeReleaseNULL(matching);
		while (iterator && !powerSource) {
			auto object = iterator->getNextObject();
			if (!object)
				break;
			auto source = OSDynamicCast(IOService, object);
			if (!source || source->isInactive() || externalPowerOf(source) < 0)
				continue;
			source->retain();
			powerSource = source;
			// Without the notification the next screen update notices the change
			powerNotifier = source->registerInterest(gIOGeneralInterest, powerSourceChanged, this);
		}
		OSSafeReleaseNULL(iterator);
	}
	const bool battery = powerSource && externalPowerOf(powerSource) == 0;
	__atomic_store_n(&externalPower, battery ? 0U : 1U, __ATOMIC_RELEASE);
	return battery;
}

// Battery updates arrive regularly: only a change between battery and external power matters. It counts as activity,
// which restores the full rate at once and has the idle call look at the power source again
IOReturn IGFX::PanelDRRS::powerSourceChanged(void *target, void *, UInt32 type, IOService *provider, void *, vm_size_t) {
	auto &self = *static_cast<PanelDRRS *>(target);
	if (type == kIOMessageServiceIsTerminated) {
		__atomic_store_n(&self.powerSourceGone, 1U, __ATOMIC_RELEASE);
		self.activity();
	} else if (type == kIOPMMessageBatteryStatusHasChanged && provider) {
		const uint32_t external = externalPowerOf(provider) != 0;
		if (__atomic_exchange_n(&self.externalPower, external, __ATOMIC_ACQ_REL) != external)
			self.activity();
	}
	return kIOReturnSuccess;
}

void IGFX::PanelDRRS::publish() {
	if (status) {
		diagProperty(device, "weg-drrs-status", status);
		diagProperty(device, "weg-drrs-switches", switches, 32);
	}
}

// Debug: the refresh rate the pipe actually runs at while downclocked, from its frame counter
void IGFX::PanelDRRS::measure([[maybe_unused]] void *controller) {
#ifdef DEBUG
	if (!controller || !__atomic_load_n(&low, __ATOMIC_RELAXED))
		return;
	const uint32_t count = __atomic_load_n(&switches, __ATOMIC_RELAXED);
	const uint32_t first = callbackIGFX->readRegister32(controller, FrameCount);
	const uint64_t start = mach_absolute_time();
	IOSleep(500);
	const uint32_t last = callbackIGFX->readRegister32(controller, FrameCount);
	uint64_t elapsed = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &elapsed);
	// Activity during the sample ends the downclock: that sample says nothing
	if (elapsed && first != UINT32_MAX && last != UINT32_MAX && __atomic_load_n(&low, __ATOMIC_RELAXED) &&
		__atomic_load_n(&switches, __ATOMIC_RELAXED) == count)
		diagProperty(device, "weg-drrs-hz", static_cast<uint32_t>(((last - first) * 1000000000ULL + elapsed / 2) / elapsed), 32);
#endif
}

// The only timer: armed by activity, runs once the screen has been still for a second
void IGFX::PanelDRRS::idle(thread_call_param_t param0, thread_call_param_t) {
	auto &self = *static_cast<PanelDRRS *>(param0);
	if (!self.highClock && !self.unsupported && !self.readEDID()) {
		// The display is not published yet: the next activity tries again
		auto irq = IOSimpleLockLockDisableInterrupt(self.lock);
		self.armed = false;
		IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
		return;
	}
	auto controller = callbackIGFX->defaultController();
	// A change after this counts as activity: it moves the deadline checked below, or restores the full rate
	const bool allowed = !self.batteryOnly || self.unsupported || self.onBattery();
	auto irq = IOSimpleLockLockDisableInterrupt(self.lock);
	const uint64_t deadline = self.lastActivity + drrsIdleTime();
	if (self.unsupported) {
		self.armed = false;
	} else if (mach_absolute_time() < deadline) {
		self.arm(deadline);
	} else {
		self.armed = false;
		const auto epoch = callbackIGFX->token();
		if (!allowed)
			self.status = "waiting: not on battery power";
		else if (!self.low && !self.powerChanges && controller && callbackIGFX->beginAccess(controller, epoch)) {
			self.status = self.downclock(controller);
			callbackIGFX->endAccess();
		}
	}
	IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
	self.publish();
	self.measure(controller);
}

void IGFX::PanelDRRS::registerWritten(void *, uint32_t, uint32_t) {
	callbackIGFX->modPanelDRRS.activity();
}

IOReturn IGFX::PanelDRRS::wrapPerformFlip(void *framebuffer, void *transaction, unsigned long long id, void *params) {
	auto &self = callbackIGFX->modPanelDRRS;
	callbackIGFX->modRPSControlPatch.flipped(framebuffer);
	self.screenUpdate(framebuffer);
	return self.orgPerformFlip(framebuffer, transaction, id, params);
}

uintptr_t IGFX::PanelDRRS::wrapSetCursorState(void *controller, void *framebuffer, int x, int y, bool visible, bool force) {
	auto &self = callbackIGFX->modPanelDRRS;
	self.screenUpdate(framebuffer);
	return self.orgSetCursorState(controller, framebuffer, x, y, visible, force);
}

// Full rate before the display changes its power state, and no switch while it does
IOReturn IGFX::PanelDRRS::wrapSetPowerState(void *framebuffer, uint32_t state) {
	auto &self = callbackIGFX->modPanelDRRS;
	if (!self.routed)
		return self.orgSetPowerState(framebuffer, state);
	auto irq = IOSimpleLockLockDisableInterrupt(self.lock);
	++self.powerChanges;
	IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
	self.activity();
	const IOReturn result = self.orgSetPowerState(framebuffer, state);
	irq = IOSimpleLockLockDisableInterrupt(self.lock);
	--self.powerChanges;
	IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
	self.activity();
	return result;
}

// MARK: - 6 bpc panel dithering

void IGFX::PanelDithering::init() {
	requiresPatchingFramebuffer = true;
	requiresMMIORegistersReadAccess = true;
	requiresMMIORegistersWriteAccess = true;
}

void IGFX::PanelDithering::deinit() {
	if (edidCall) {
		thread_call_cancel(edidCall);
		while (!thread_call_free(edidCall))
			IOSleep(1);
		edidCall = nullptr;
	}
}

void IGFX::PanelDithering::processKernel(KernelPatcher &, DeviceInfo *info) {
	enabled = checkKernelArgument("-igfxdither6") || propertyOn(info->videoBuiltin, "enable-dither-6bpc");
	if (!enabled)
		return;
	const auto generation = BaseDeviceInfo::get().cpuGeneration;
	if (generation != CPUInfo::CpuGeneration::KabyLake && generation != CPUInfo::CpuGeneration::CoffeeLake &&
		generation != CPUInfo::CpuGeneration::CometLake) {
		SYSLOG("igfx", "DITHER: only Kaby, Coffee and Comet Lake are supported, off");
		enabled = false;
		return;
	}
	device = info->videoBuiltin;
}

void IGFX::PanelDithering::processFramebufferKext(KernelPatcher &, size_t index, mach_vm_address_t, size_t) {
	const auto framebuffer = callbackIGFX->getRealFramebuffer(index);
	if (framebuffer != &kextIntelKBLFb && framebuffer != &kextIntelCFLFb) {
		SYSLOG("igfx", "DITHER: only the KBL and CFL framebuffers are supported, off");
		return;
	}
	edidCall = thread_call_allocate(readPanel, this);
	if (!edidCall) {
		SYSLOG("igfx", "DITHER: no thread call, off");
		return;
	}
	callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPipeMisc);
}

// The registry cannot be searched from inside Apple's register write, so this runs on its own thread
void IGFX::PanelDithering::readPanel(thread_call_param_t param0, thread_call_param_t) {
	auto self = static_cast<PanelDithering *>(param0);
	auto matching = IOService::serviceMatching("AppleBacklightDisplay");
	if (!matching)
		return;
	auto iterator = IOService::getMatchingServices(matching);
	matching->release();
	if (!iterator)
		return;
	if (auto display = OSDynamicCast(IOService, iterator->getNextObject())) {
		auto property = display->copyProperty("IODisplayEDID");
		if (auto data = OSDynamicCast(OSData, property)) {
			const bool six = edidIsSixBit(static_cast<const uint8_t *>(data->getBytesNoCopy()), data->getLength());
			__atomic_store_n(&self->panel, six ? 1 : -1, __ATOMIC_RELEASE);
			SYSLOG("igfx", "DITHER: %s", six ? "6 bpc panel, dithering to 6 bpc from the next modeset" : "off, the panel is not 6 bpc");
			diagProperty(self->device, "weg-dither-status", six ? "on: 6 bpc panel" : "off: the panel is not 6 bpc");
		}
		OSSafeReleaseNULL(property);
	}
	iterator->release();
}

void IGFX::PanelDithering::wrapPipeMisc(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modPanelDithering;
	// Synchronous inside Apple's own write, so not gated even with -igfxpmlifecycle
	const uint32_t ddi = callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32(controller, TransDdiEDP);
	const int panel = __atomic_load_n(&self.panel, __ATOMIC_ACQUIRE);
	uint32_t written = value;
	// Only pipe A while it drives the internal panel: an external display may use it otherwise
	if (edpUsesPipeA(ddi)) {
		if (panel > 0)
			written = pipeMiscDitherSixBit(value);
		else if (panel == 0)
			// shortcut: asks again on every such write until the panel's display exists, which is early in the boot
			thread_call_enter(self.edidCall);
		diagProperty(self.device, "weg-dither-pipe-misc", (static_cast<uint64_t>(value) << 32) | written, 64);
		diagProperty(self.device, "weg-dither-trans-ddi", ddi, 32);
	}
	callbackIGFX->modMMIORegistersWriteSupport.orgWriteRegister32(controller, address, written);
}
