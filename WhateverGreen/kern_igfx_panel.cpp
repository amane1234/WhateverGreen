//
//  kern_igfx_panel.cpp
//  WhateverGreen
//
//  The internal panel: refresh rate switching (-igfxdrrs), self refresh (-igfxpsr) and 6 bpc dithering
//  (-igfxdither6).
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
#include "kern_igfx_psr.hpp"
#include "kern_igfx_vbt.hpp"

// MARK: - Panel DRRS and PSR

namespace {
constexpr uint64_t DRRSIdleNs = 1000ULL * 1000 * 1000;
// Leaving and entering PSR is cheap compared with a refresh rate switch
constexpr uint64_t PSRIdleNs = 200ULL * 1000 * 1000;
// Waits in milliseconds: for self refresh to end, and for the idle call to finish talking to the panel
constexpr uint32_t PSRExitWaitMs = 50, PSRPreparingWaitMs = 200;

// DPLL_CTRL1 link rate of DPLL0 as link symbol clocks in kHz
const uint32_t linkClocks[8] {540000, 270000, 162000, 324000, 216000, 432000, 0, 0};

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
// Run a VBT parser on the VBT outside of the OpRegion, or on the one inside of it when that is not a valid one.
// parse returns false for an invalid VBT. False if the OpRegion cannot be read
template <typename Parser>
bool readVBT(uint32_t opRegion, Parser parse) {
	if (!opRegion || opRegion == UINT32_MAX)
		return false;
	auto region = copyFirmwareMemory(opRegion, VBTLocation::OpRegionSize);
	if (!region)
		return false;
	VBTLocation location {};
	if (vbtLocate(region, opRegion, location)) {
		bool valid = false;
		if (location.externalSize) {
			if (auto vbt = copyFirmwareMemory(location.external, location.externalSize)) {
				valid = parse(vbt, location.externalSize);
				IOFree(vbt, location.externalSize);
			}
		}
		if (!valid)
			parse(region + location.offset, location.size);
	}
	IOFree(region, VBTLocation::OpRegionSize);
	return true;
}
} // namespace

const char *IGFX::PanelDRRS::psrRefusal(DeviceInfo *info) {
	if (!checkKernelArgument("-igfxpsr") && !propertyOn(info->videoBuiltin, "enable-psr"))
		return nullptr;
	const auto generation = BaseDeviceInfo::get().cpuGeneration;
	if (!info->videoBuiltin || info->reportedFramebufferIsConnectorLess || callbackIGFX->disableAccel)
		return "off: no accelerated internal display";
	if (generation != CPUInfo::CpuGeneration::KabyLake && generation != CPUInfo::CpuGeneration::CoffeeLake &&
		generation != CPUInfo::CpuGeneration::CometLake)
		return "off: only Kaby, Coffee and Comet Lake are supported";
	// Apple's framebuffer drives PSR itself there (the TCON classes)
	if (info->firmwareVendor == DeviceInfo::FirmwareVendor::Apple)
		return "off: not used on Apple hardware";
	if (callbackIGFX->powerOptions & DisablePSR)
		return "off: disable-psr is set";
	return nullptr;
}

bool IGFX::PanelDRRS::psrRequested(DeviceInfo *info) {
	return (checkKernelArgument("-igfxpsr") || propertyOn(info->videoBuiltin, "enable-psr")) && !psrRefusal(info);
}

void IGFX::PanelDRRS::init() {
	requiresPatchingFramebuffer = true;
	requiresGlobalFramebufferControllersAccess = true;
	requiresMMIORegistersReadAccess = true;
	requiresMMIORegistersWriteAccess = true;
}

void IGFX::PanelDRRS::processKernel(KernelPatcher &, DeviceInfo *info) {
	const auto generation = BaseDeviceInfo::get().cpuGeneration;
	drrs = info->videoBuiltin && !info->reportedFramebufferIsConnectorLess && !callbackIGFX->disableAccel &&
		(generation == CPUInfo::CpuGeneration::KabyLake || generation == CPUInfo::CpuGeneration::CoffeeLake ||
		 generation == CPUInfo::CpuGeneration::CometLake) &&
		(checkKernelArgument("-igfxdrrs") || propertyOn(info->videoBuiltin, "enable-drrs"));
	psr = psrRequested(info);
	if (auto refusal = psrRefusal(info)) {
		SYSLOG("igfx", "PSR: %s", refusal);
		if (info->videoBuiltin)
			info->videoBuiltin->setProperty("weg-psr-status", refusal);
	}
	enabled = drrs || psr;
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
		enabled = drrs = psr = false;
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
		psr = false;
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
		psr = false;
		return;
	}
	routed = true;
	if (psr) {
		// What else needs the screen to be scanned out, and the clock change
		KernelPatcher::RouteRequest more[] {
			{"__ZN31AppleIntelFramebufferController23hwConfigureVBLInterruptEP21AppleIntelFramebufferP21AppleIntelDisplayPathbb", wrapConfigureVBL, orgConfigureVBL},
			{"__ZN31AppleIntelFramebufferController15hwWaitForVBlankEP21AppleIntelFramebufferj", wrapWaitForVBlank, orgWaitForVBlank},
			{"__ZN21AppleIntelFramebuffer23PerformGammaTransactionEP30IOAccelDisplayPipeTransaction2P20GammaTransactionArgs", wrapGammaTransaction, orgGammaTransaction},
			{"__ZN21AppleIntelFramebuffer28PerformPlaneGammaTransactionEP30IOAccelDisplayPipeTransaction2b", wrapPlaneGammaTransaction, orgPlaneGammaTransaction},
			{"__ZN31AppleIntelFramebufferController15UpdateCDClkFreqEv", wrapUpdateCDClk, orgUpdateCDClk}
		};
		KernelPatcher::SolveRequest solve {"__ZN31AppleIntelFramebufferController8WriteAUXEP21AppleIntelFramebufferjtPvP21AppleIntelDisplayPath", orgWriteAUX};
		if (!patcher.routeMultiple(index, more, address, size) || !patcher.solveMultiple(index, &solve, 1, address, size)) {
			patcher.clearError();
			psr = false;
			unsupported = !drrs;
			psrStatus = "off: the framebuffer could not be patched";
			SYSLOG("igfx", "PSR: %s", psrStatus);
			publishPSR();
		}
	}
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

uint64_t IGFX::PanelDRRS::idleTime() const {
	uint64_t time;
	nanoseconds_to_absolutetime(psr ? PSRIdleNs : DRRSIdleNs, &time);
	return time;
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
		arm(lastActivity + idleTime());
	IOSimpleLockUnlockEnableInterrupt(lock, irq);
}

// A flip or cursor update: one of an external display does not change what the panel shows
void IGFX::PanelDRRS::screenUpdate(void *framebuffer) {
	auto panel = __atomic_load_n(&panelFramebuffer, __ATOMIC_ACQUIRE);
	if (!panel || !framebuffer || framebuffer == panel)
		activity();
}

void IGFX::PanelDRRS::restore(void *controller) {
	leavePSR(controller);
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

// AppleBacklightDisplay is the internal panel. Returns its EDID, retained, or nullptr while it is not published
OSData *IGFX::PanelDRRS::copyPanelEDID() {
	auto matching = IOService::serviceMatching("AppleBacklightDisplay");
	if (!matching)
		return nullptr;
	auto iterator = IOService::getMatchingServices(matching);
	matching->release();
	if (!iterator)
		return nullptr;
	OSData *edid = nullptr;
	if (auto display = OSDynamicCast(IOService, iterator->getNextObject())) {
		auto property = display->copyProperty("IODisplayEDID");
		edid = OSDynamicCast(OSData, property);
		if (edid) {
			// IOFramebuffer <- IODisplayConnect <- AppleBacklightDisplay
			for (auto provider = display->getProvider(); provider; provider = provider->getProvider())
				if (provider->metaCast("IOFramebuffer")) {
					__atomic_store_n(&panelFramebuffer, static_cast<void *>(provider), __ATOMIC_RELEASE);
					break;
				}
			SYSLOG_COND(!panelFramebuffer, "igfx", "DRRS: the framebuffer of the panel is unknown, updates of every display count");
		} else {
			OSSafeReleaseNULL(property);
		}
	}
	iterator->release();
	return edid;
}

bool IGFX::PanelDRRS::readEDID() {
	auto data = copyPanelEDID();
	if (!data)
		return false;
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
	data->release();
	return true;
}

// i915 switches only when the VBT declares seamless DRRS for the panel. Returns the reason if it does not
const char *IGFX::PanelDRRS::checkVBT(const uint8_t *edid, size_t size, uint32_t &minRefresh) {
	if (!opRegion || opRegion == UINT32_MAX)
		return "off: the firmware provides no OpRegion with a VBT";
	VBTPanelDRRS panel {};
	auto support = VBTPanelDRRS::Invalid;
	const bool read = readVBT(opRegion, [&](const uint8_t *vbt, size_t vbtSize) {
		support = vbtPanelDRRS(vbt, vbtSize, edid, size, panel);
		return support != VBTPanelDRRS::Invalid;
	});
	if (!read)
		return "off: the OpRegion of the firmware cannot be read";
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

// The only timer: armed by activity, runs once the screen has been still for 200 ms (PSR) or a second (DRRS)
void IGFX::PanelDRRS::idle(thread_call_param_t param0, thread_call_param_t) {
	auto &self = *static_cast<PanelDRRS *>(param0);
	if (self.psr) {
		self.idlePSR();
		return;
	}
	// PSR was given up: tell the panel if it was left on, and publish why
	if (self.sinkEnabled) {
		auto irq = IOSimpleLockLockDisableInterrupt(self.lock);
		if (self.preparing || self.powerChanges) {
			self.arm(mach_absolute_time() + self.idleTime());
			IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
			return;
		}
		__atomic_store_n(&self.preparing, true, __ATOMIC_RELEASE);
		IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
		self.disableSink();
		__atomic_store_n(&self.preparing, false, __ATOMIC_RELEASE);
	}
	self.publishPSR();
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
	const uint64_t deadline = self.lastActivity + self.idleTime();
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

// Before Apple's write of the transcoder or its M/N values
void IGFX::PanelDRRS::registerWritten(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modPanelDRRS;
	self.activity();
	if (!self.psr)
		return;
	auto irq = IOSimpleLockLockDisableInterrupt(self.lock);
	++self.generation;
	self.sinkPrepared = false;
	IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
	// Self refresh has to be over before the transcoder goes off
	if (address == PipeConfEDP && !(value & (1U << 31)) && !self.waitPSRIdle(controller, false))
		self.abandonPSR("off: self refresh did not end before a mode change");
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

// Full rate and no self refresh before the display changes its power state, and no switch while it does
IOReturn IGFX::PanelDRRS::wrapSetPowerState(void *framebuffer, uint32_t state) {
	auto &self = callbackIGFX->modPanelDRRS;
	if (!self.routed)
		return self.orgSetPowerState(framebuffer, state);
	auto irq = IOSimpleLockLockDisableInterrupt(self.lock);
	++self.powerChanges;
	IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
	// The idle call does not start to talk to the panel now, but may be doing so. Bounded: it may itself be waiting
	// for the AUX lock that our caller holds
	for (uint32_t i = 0; i < PSRPreparingWaitMs && __atomic_load_n(&self.preparing, __ATOMIC_ACQUIRE); ++i)
		IOSleep(1);
	self.activity();
	if (self.psr && !self.waitPSRIdle(callbackIGFX->defaultController(), true))
		self.abandonPSR("off: self refresh did not end before a power state change");
	// State 2 is on. The panel is told to stop PSR while it still has power
	const bool panel = framebuffer == static_cast<void *>(self.auxFramebuffer);
	if (panel && state < 2)
		self.disableSink();
	const IOReturn result = self.orgSetPowerState(framebuffer, state);
	irq = IOSimpleLockLockDisableInterrupt(self.lock);
	if (panel) {
		self.panelOn = state >= 2;
		// Without power the panel forgets what it was told
		if (!self.panelOn)
			self.sinkEnabled = false;
	}
	++self.generation;
	self.sinkPrepared = false;
	--self.powerChanges;
	IOSimpleLockUnlockEnableInterrupt(self.lock, irq);
	self.activity();
	return result;
}

// MARK: Panel self refresh

void IGFX::PanelDRRS::setAUX(AppleIntelFramebufferController *controller, IORegistryEntry *framebuffer, void *displayPath, AUXFunction read) {
	if (!psr)
		return;
	auxController = controller;
	auxFramebuffer = framebuffer;
	auxPath = displayPath;
	orgReadAUX = read;
	__atomic_store_n(&auxReady, 1U, __ATOMIC_RELEASE);
}

bool IGFX::PanelDRRS::readDPCD(uint32_t address, void *buffer, uint16_t length) {
	return orgReadAUX(auxController, auxFramebuffer, address, length, buffer, auxPath) == kIOReturnSuccess;
}

bool IGFX::PanelDRRS::writeDPCD(uint32_t address, uint8_t value) {
	return orgWriteAUX(auxController, auxFramebuffer, address, 1, &value, auxPath) == kIOReturnSuccess;
}

void IGFX::PanelDRRS::leavePSR(void *controller) {
	if (!inPSR)
		return;
	const auto epoch = callbackIGFX->token();
	// Without access the next activity tries again
	if (!controller || !callbackIGFX->beginAccess(controller, epoch))
		return;
	const uint32_t control = callbackIGFX->readRegister32(controller, SrdCtlEDP);
	if (control != UINT32_MAX) {
		// Whether the hardware really was in self refresh, for the properties
		srdStatus = callbackIGFX->readRegister32(controller, SrdStatusEDP);
		srdPerfCount = callbackIGFX->readRegister32(controller, SrdPerfCountEDP);
		if (control & PSRControlEnable)
			callbackIGFX->writeRegister32(controller, SrdCtlEDP, control & ~PSRControlEnable);
		inPSR = false;
	}
	callbackIGFX->endAccess();
}

void IGFX::PanelDRRS::exitPSR() {
	if (!routed || !psr)
		return;
	auto controller = callbackIGFX->defaultController();
	auto irq = IOSimpleLockLockDisableInterrupt(lock);
	if (inPSR) {
		lastActivity = mach_absolute_time();
		leavePSR(controller);
		if (!armed && !unsupported)
			arm(lastActivity + idleTime());
	}
	IOSimpleLockUnlockEnableInterrupt(lock, irq);
}

// SRD_STATUS reports idle once the hardware has left self refresh
bool IGFX::PanelDRRS::waitPSRIdle(void *controller, bool canSleep) {
	if (!controller)
		return true;
	for (uint32_t i = 0; i < PSRExitWaitMs; ++i) {
		const uint32_t value = callbackIGFX->readRegister32(controller, SrdStatusEDP);
		// No access: the display is off
		if (value == UINT32_MAX || !(value & PSRStatusState))
			return true;
		if (canSleep)
			IOSleep(1);
		else
			IODelay(1000);
	}
	return false;
}

// DRRS takes over if it was asked for as well
void IGFX::PanelDRRS::abandonPSR(const char *reason) {
	auto controller = callbackIGFX->defaultController();
	bool was = false;
	auto irq = IOSimpleLockLockDisableInterrupt(lock);
	if (psr) {
		was = true;
		lastActivity = mach_absolute_time();
		leavePSR(controller);
		psr = false;
		psrStatus = reason;
		unsupported = !drrs;
		// The idle call publishes the reason and tells the panel
		arm(lastActivity + idleTime());
	}
	IOSimpleLockUnlockEnableInterrupt(lock, irq);
	SYSLOG_COND(was, "igfx", "PSR: %s", reason);
}

const char *IGFX::PanelDRRS::auxFailed() {
	if (++auxFailures < 3)
		return "waiting: the panel did not answer over AUX";
	abandonPSR("off: the panel does not answer over AUX");
	return psrStatus;
}

// Once: whether the panel can do PSR, and with which timings
const char *IGFX::PanelDRRS::checkPanel() {
	uint8_t caps[3] {}, support[2] {}, edpCaps = 0, latency = 8, oui[3] {};
	if (!readDPCD(0x000, caps, sizeof(caps)) || !readDPCD(0x070, support, sizeof(support)) ||
		!readDPCD(0x701, &edpCaps, 1) || !readDPCD(0x400, oui, sizeof(oui)))
		return auxFailed();
	auxFailures = 0;
	if (!readDPCD(DPCDSyncLatency, &latency, 1))
		latency = 8;
	const PSRPanel panel {support[0], support[1], caps[2], edpCaps, latency, {oui[0], oui[1], oui[2]}};
	if (auto problem = psrPanelProblem(panel)) {
		abandonPSR(problem);
		return problem;
	}

	// The VBT gives the timings only: PSR was asked for, so its switch does not matter, as with i915 enable_psr=1
	auto edid = copyPanelEDID();
	if (!edid)
		return "waiting: the display of the panel is not published yet";
	VBTPanelPSR vbt {};
	auto found = VBTPanelPSR::Invalid;
	readVBT(opRegion, [&](const uint8_t *data, size_t size) {
		found = vbtPanelPSR(data, size, static_cast<const uint8_t *>(edid->getBytesNoCopy()), edid->getLength(), vbt);
		return found != VBTPanelPSR::Invalid;
	});
	edid->release();
	if (found == VBTPanelPSR::Found) {
		SYSLOG_COND(!vbt.enabled, "igfx", "PSR: the VBT has PSR switched off, on because it was asked for");
		linkStandby = vbt.fullLink;
		tp1Us = vbt.tp1Us;
		tp23Us = vbt.tp23Us;
	} else {
		SYSLOG("igfx", "PSR: no PSR settings in the VBT, using the longest wake up times");
		vbt.idleFrames = 0;
		linkStandby = false;
		tp1Us = tp23Us = 2500;
	}
	idleFrames = psrIdleFrames(vbt.idleFrames, latency);
	setupUs = psrSetupTimeUs(support[1]);
	// DPCD 1.2 and later: training pattern 3, as i915 drm_dp_tps3_supported()
	sinkTPS3 = caps[0] >= 0x12 && (caps[2] & 0x40);
	panelChecked = true;
	SYSLOG("igfx", "PSR: panel DPCD 0x70 = 0x%02x, caps 0x%02x; %u idle frames, TP1 %u us, TP2/3 %u us, link %s",
		support[0], support[1], idleFrames, tp1Us, tp23Us, linkStandby ? "on" : "off");
	return nullptr;
}

// Before each entry: what the panel and the hardware have to report about the last one
const char *IGFX::PanelDRRS::checkSink(void *controller) {
	uint8_t error = 0, state = 0;
	if (!readDPCD(DPCDPSRErrorStatus, &error, 1) || !readDPCD(DPCDPSRSinkStatus, &state, 1))
		return auxFailed();
	auxFailures = 0;
	if (psrSinkError(error, state)) {
		SYSLOG("igfx", "PSR: DPCD 0x2006 = 0x%02x, 0x2008 = 0x%02x", error, state);
		writeDPCD(DPCDPSRErrorStatus, error);
		abandonPSR("off: the panel reported a PSR error");
		return psrStatus;
	}
	const uint32_t status = callbackIGFX->readRegister32(controller, SrdStatusEDP);
	// bit 15: the hardware could not reach the panel over AUX
	if (status != UINT32_MAX && (status & (1U << 15))) {
		abandonPSR("off: the hardware reported an AUX error");
		return psrStatus;
	}
	return nullptr;
}

// Tell the panel, again after every change of the display
const char *IGFX::PanelDRRS::prepareSink() {
	if (sinkPrepared)
		return nullptr;
	// Also on a partial failure: switched off again with the next power down
	sinkEnabled = true;
	if (!writeDPCD(0x170, psrSinkConfig(linkStandby)) || !writeDPCD(0x600, 1))
		return auxFailed();
	// Errors from before this
	writeDPCD(DPCDPSRErrorStatus, 7);
	sinkPrepared = true;
	return nullptr;
}

void IGFX::PanelDRRS::disableSink() {
	if (!sinkEnabled)
		return;
	if (!writeDPCD(0x170, 0))
		SYSLOG("igfx", "PSR: failed to switch PSR off in the panel");
	sinkEnabled = sinkPrepared = false;
}

const char *IGFX::PanelDRRS::enterPSR(void *controller) {
	const auto epoch = callbackIGFX->token();
	if (!callbackIGFX->beginAccess(controller, epoch))
		return "waiting: the display is changing its power state";
	auto read = [controller](uint32_t address) {
		return callbackIGFX->readRegister32(controller, address);
	};
	auto start = [&]() -> const char * {
		const uint32_t conf = read(PipeConfEDP);
		// bit 31 enable, bits 22:21 interlace
		if (conf == UINT32_MAX || !(conf & (1U << 31)) || (conf & (3U << 21)))
			return "waiting: the eDP transcoder is off or interlaced";
		// bits 1:0: DC5 and DC6 are left out of this, the display could lose its frames
		const uint32_t states = read(DCStateEnable);
		if (states == UINT32_MAX || (states & 3))
			return "waiting: DC5 or DC6 is enabled";
		const uint32_t status = read(SrdStatusEDP);
		if (status == UINT32_MAX || (status & PSRStatusState))
			return "waiting: the last self refresh has not ended";
		const uint32_t link = read(LinkM1), linkN = read(LinkN1), dpll = read(DPLLControl1),
			hTotal = read(HTotalEDP), vTotal = read(VTotalEDP);
		if (link == UINT32_MAX || linkN == UINT32_MAX || dpll == UINT32_MAX || !(dpll & 1) ||
			hTotal == UINT32_MAX || vTotal == UINT32_MAX)
			return "waiting: the link registers are unreadable";
		const uint32_t linkClock = linkClocks[(dpll >> 1) & 7];
		if (!psrSetupTimeFits(setupUs, psrPixelClock(link, linkN, linkClock), hTotal, vTotal))
			return "waiting: the setup time of the panel does not fit into the vertical blank";

		// The VSC packet tells the panel of self refresh. Filled while it is off, as i915 does
		const uint32_t dip = read(VideoDipCtlEDP), control = read(SrdCtlEDP);
		if (dip == UINT32_MAX || control == UINT32_MAX)
			return "waiting: the registers are unreadable";
		callbackIGFX->writeRegister32(controller, VideoDipCtlEDP, dip & ~PSRDipEnableVSC);
		callbackIGFX->writeRegister32(controller, VideoDipVscEDP, PSRVscHeader);
		for (uint32_t i = 1; i < 9; ++i)
			callbackIGFX->writeRegister32(controller, VideoDipVscEDP + i * 4, 0);
		callbackIGFX->writeRegister32(controller, VideoDipCtlEDP, dip | PSRDipEnableVSC);
		callbackIGFX->writeRegister32(controller, SrdDebugEDP, PSRDebugMask);
		callbackIGFX->writeRegister32(controller, SrdCtlEDP,
			psrControl(control, idleFrames, linkStandby, tp1Us, tp23Us, sinkTPS3));
		inPSR = true;
		++psrEntries;
		return "on: self refresh while the screen is still";
	};
	const char *result = start();
	callbackIGFX->endAccess();
	return result;
}

void IGFX::PanelDRRS::publishPSR() {
	if (!device || !psrStatus)
		return;
	// Also in release builds: testers of other panels run those
	device->setProperty("weg-psr-status", psrStatus);
	device->setProperty("weg-psr-entries", psrEntries, 32);
	device->setProperty("weg-psr-srd-status", srdStatus, 32);
	device->setProperty("weg-psr-perf-count", srdPerfCount, 32);
}

// The AUX channel cannot be used under the lock: talk to the panel first, then enter if nothing has changed
void IGFX::PanelDRRS::idlePSR() {
	auto controller = callbackIGFX->defaultController();
	auto irq = IOSimpleLockLockDisableInterrupt(lock);
	const uint64_t deadline = lastActivity + idleTime();
	if (mach_absolute_time() < deadline) {
		arm(deadline);
		IOSimpleLockUnlockEnableInterrupt(lock, irq);
		return;
	}
	armed = false;
	const bool ready = controller && __atomic_load_n(&auxReady, __ATOMIC_ACQUIRE);
	// An AUX transfer powers the display up again: leave a panel alone which is off, e.g. with the lid closed
	const uint32_t conf = ready ? callbackIGFX->readRegister32(controller, PipeConfEDP) : 0;
	const bool scanning = conf != UINT32_MAX && (conf & (1U << 31));
	if (!ready || !scanning || !panelOn || powerChanges || preparing || inPSR) {
		if (!ready)
			psrStatus = "waiting: the AUX channel of the panel is not known yet";
		else if (!scanning)
			psrStatus = "waiting: the eDP transcoder is off or interlaced";
		IOSimpleLockUnlockEnableInterrupt(lock, irq);
		publishPSR();
		return;
	}
	__atomic_store_n(&preparing, true, __ATOMIC_RELEASE);
	const uint32_t before = generation;
	IOSimpleLockUnlockEnableInterrupt(lock, irq);

	const char *reason = panelChecked ? checkSink(controller) : checkPanel();
	if (!reason && psr)
		reason = prepareSink();

	irq = IOSimpleLockLockDisableInterrupt(lock);
	__atomic_store_n(&preparing, false, __ATOMIC_RELEASE);
	if (!reason && psr) {
		if (before != generation || powerChanges || mach_absolute_time() < lastActivity + idleTime()) {
			reason = "waiting: the screen changed";
			if (!armed)
				arm(lastActivity + idleTime());
		} else {
			reason = enterPSR(controller);
		}
	}
	// A permanent reason was set by abandonPSR()
	if (reason && psr)
		psrStatus = reason;
	IOSimpleLockUnlockEnableInterrupt(lock, irq);
	publishPSR();
}

// Apple needs the screen to be scanned out, or is about to change it

uintptr_t IGFX::PanelDRRS::wrapConfigureVBL(void *controller, void *framebuffer, void *displayPath, bool enable, bool locked) {
	auto &self = callbackIGFX->modPanelDRRS;
	if (self.psr && enable)
		self.screenUpdate(framebuffer);
	return self.orgConfigureVBL(controller, framebuffer, displayPath, enable, locked);
}

uintptr_t IGFX::PanelDRRS::wrapWaitForVBlank(void *controller, void *framebuffer, uint32_t count) {
	auto &self = callbackIGFX->modPanelDRRS;
	if (self.psr)
		self.screenUpdate(framebuffer);
	return self.orgWaitForVBlank(controller, framebuffer, count);
}

uintptr_t IGFX::PanelDRRS::wrapGammaTransaction(void *framebuffer, void *pipe, void *arguments) {
	auto &self = callbackIGFX->modPanelDRRS;
	if (self.psr)
		self.screenUpdate(framebuffer);
	return self.orgGammaTransaction(framebuffer, pipe, arguments);
}

uintptr_t IGFX::PanelDRRS::wrapPlaneGammaTransaction(void *framebuffer, void *pipe, bool flag) {
	auto &self = callbackIGFX->modPanelDRRS;
	if (self.psr)
		self.screenUpdate(framebuffer);
	return self.orgPlaneGammaTransaction(framebuffer, pipe, flag);
}

uintptr_t IGFX::PanelDRRS::wrapUpdateCDClk(void *controller) {
	auto &self = callbackIGFX->modPanelDRRS;
	if (self.psr) {
		self.activity();
		if (!self.waitPSRIdle(controller, true))
			self.abandonPSR("off: self refresh did not end before a clock change");
	}
	return self.orgUpdateCDClk(controller);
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
