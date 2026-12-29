//
//  kern_igfx_pm.cpp
//  WhateverGreen
//
//  Created by Pb on 22/06/2020.
//  Copyright © 2020 vit9696. All rights reserved.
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

// MARK: - RPS Control Patch

void IGFX::RPSControlPatch::init() {
	// We need to patch both drivers
	requiresPatchingGraphics = true;
	requiresPatchingFramebuffer = true;
	
	// Requires access to global framebuffer controllers
	requiresGlobalFramebufferControllersAccess = true;
	
	// Requires read access to MMIO registers
	requiresMMIORegistersReadAccess = true;
}

void IGFX::RPSControlPatch::publish(const char *key, uint32_t value) {
	if (igpu)
		diagProperty(igpu, key, value, 32);
}

void IGFX::RPSControlPatch::publish(const char *key, const char *value) {
	if (igpu)
		diagProperty(igpu, key, value);
}

void IGFX::RPSControlPatch::unpublish(const char *key) {
	if (igpu)
		igpu->removeProperty(key);
}

void IGFX::RPSControlPatch::processKernel(KernelPatcher &patcher, DeviceInfo *info) {
	uint32_t rpsc = 0;
	if (PE_parse_boot_argn("igfxrpsc", &rpsc, sizeof(rpsc)) ||
		(info->videoBuiltin && WIOKit::getOSDataValue(info->videoBuiltin, "rps-control", rpsc))) {
		// The measure-only mode 3 is observation: Release builds leave the driver alone
		if (!ObservationBuild && rpsc == 3) {
			SYSLOG(log, "igfxrpsc=3 only measures and exists in Debug builds, the option is ignored");
			rpsc = 0;
		}
		if (rpsc > 7) {
			SYSLOG(log, "igfxrpsc=%u is not valid (1 to 7), the option is ignored", rpsc);
			rpsc = 0;
		}
		if (rpsc == 7) {
			// Apple's GuC firmware manages the frequency itself
			interruptRPS.linuxIrq = callbackIGFX->fwLoadMode != FW_APPLE;
			rpsc = 6;
		}
		enabled = rpsc > 0 && available;
		mode = min(rpsc, 2U);
		if (rpsc >= 3) {
			auto cpu = BaseDeviceInfo::get().cpuGeneration;
			mode = available && (cpu == CPUInfo::CpuGeneration::KabyLake ||
				cpu == CPUInfo::CpuGeneration::CoffeeLake || cpu == CPUInfo::CpuGeneration::CometLake) ? rpsc : 0;
			if (!mode) {
				SYSLOG(log, "igfxrpsc=%u is available on Kaby Lake, Coffee Lake and Comet Lake only, the option is ignored", rpsc);
				enabled = false;
			}
			nanoseconds_to_absolutetime(20000000ULL, &busySamplePeriod);
		}
		DBGLOG("weg", "RPS control patch overriden (%u) availabile %d", rpsc, available);
	}

	if (mode == 6) {
		// i915: 32 ms down evaluation interval, 1 s down timeout (GEN6_RP_DOWN_TIMEOUT)
		nanoseconds_to_absolutetime(32000000ULL, &governor.downInterval);
		nanoseconds_to_absolutetime(1000000000ULL, &governor.downTimeout);
		for (uint8_t zone = 0; zone < arrsize(governorIntervals); ++zone)
			nanoseconds_to_absolutetime(RPSGovernor::upIntervalMs(zone) * 1000000ULL, &governorIntervals[zone]);
		// i915 has no switch for this
		flips = !checkKernelArgument("-igfxnointeractive") &&
			!(info->videoBuiltin && propertyOn(info->videoBuiltin, "disable-rps-interactive"));
		nanoseconds_to_absolutetime(2 * 16666667ULL, &flipTime);
		nanoseconds_to_absolutetime(8000000ULL, &animation.minPeriod);
		nanoseconds_to_absolutetime(22000000ULL, &animation.maxPeriod);
		flipBoost = flips && (checkKernelArgument("-igfxflipboost") ||
			(info->videoBuiltin && propertyOn(info->videoBuiltin, "enable-flip-boost")));
	}
	// Modes 5 and 6 share the AC/battery and thermal ceiling
	if (mode >= 5) {
		deadlineBoost = mode == 5 && checkKernelArgument("-igfxvblboost");
		nanoseconds_to_absolutetime(10000000000ULL, &acCheckInterval);
		uint32_t features = 0, ecx = 0;
		if (CPUInfo::getCpuid(1, 0, nullptr, nullptr, &ecx) && !(ecx & (1U << 31)) &&
			CPUInfo::getCpuid(6, 0, &features) && (features & 1)) {
			packageSensor = (features & (1U << 6)) != 0;
			thermalMsr = reinterpret_cast<decltype(thermalMsr)>(patcher.solveSymbol(KernelPatcher::KernelID, "_rdmsr_carefully"));
			if (!thermalMsr)
				patcher.clearError();
		}
	}
	// The RC6 monitor runs in the same pmNotifyWrapper hook, with or without RPS control
	// -igfxrc6fix only reports what Apple's driver read, so it is part of the DEBUG observation
	rc6Fix = ObservationBuild && available && (checkKernelArgument("-igfxrc6fix") ||
		(info->videoBuiltin && propertyOn(info->videoBuiltin, "enable-rc6-fix")));
	observe = ObservationBuild && (callbackIGFX->powerOptions & (Diagnose | RequestDynamicFBC)) != 0;
	frequencyProfile = observe && checkKernelArgument("-igfxfreqprofile");
	diagnostics = observe || (callbackIGFX->powerOptions & RespectEPP);
	gtPower.chickenDCPR.value.apply = available && (callbackIGFX->powerOptions & SetChickenDCPR) != 0;
	gtPower.rc6Latency.value.apply = available && (callbackIGFX->powerOptions & SetRC6EntryLatency) != 0;
	gtPower.chickenDCPR.active = gtPower.chickenDCPR.value.apply || (observe && available);
	gtPower.rc6Latency.active = gtPower.rc6Latency.value.apply || (observe && available);
	const bool workarounds = gtPower.chickenDCPR.active || gtPower.rc6Latency.active;
	// More i915 defaults. The RC6 and RPS registers belong to the GuC firmware when Apple's is loaded, as with gating
	const uint32_t defaults = available ? callbackIGFX->powerOptions : 0;
	const bool hostDriver = callbackIGFX->fwLoadMode != FW_APPLE;
	gtPower.rc6Defaults.set.apply = hostDriver && (defaults & ConfigureRC6);
	gtPower.rpsDefaults.set.apply = hostDriver && (defaults & ConfigureRPS);
	gtPower.tlbDefaults.set.apply = (defaults & RaiseTLB) != 0;
	gtPower.rc6Defaults.active = gtPower.rc6Defaults.set.apply || (observe && available);
	gtPower.rpsDefaults.active = gtPower.rpsDefaults.set.apply || (observe && available);
	gtPower.tlbDefaults.active = gtPower.tlbDefaults.set.apply || (observe && available);
	pcodeClient.ringTable = (defaults & ProgramRing) != 0;
	pcodeClient.efficient = mode == 6 && (defaults & EfficientRatio);
	pcodeClient.ipc = (defaults & EnableIPC) != 0;
	if (workarounds || gtPower.gtDefaults()) {
		nanoseconds_to_absolutetime(500ULL * 1000 * 1000, &gtPower.workaroundRetry);
		nanoseconds_to_absolutetime(10000ULL * 1000 * 1000, &gtPower.workaroundRecheck);
	}
	if (diagnostics) {
		nanoseconds_to_absolutetime(5000000000ULL, &telemetryInterval);
		if (callbackIGFX->powerOptions & RespectEPP) {
			uint32_t features = 0, ecx = 0;
			if (CPUInfo::getCpuid(1, 0, nullptr, nullptr, &ecx) && !(ecx & (1U << 31)) &&
				CPUInfo::getCpuid(6, 0, &features) && (features & (1U << 7)) && (features & (1U << 10))) {
				readMsr = reinterpret_cast<decltype(readMsr)>(patcher.solveSymbol(KernelPatcher::KernelID, "_rdmsr_carefully"));
				if (!readMsr)
					patcher.clearError();
			}
		}
	}
	// igfxpwr=16/32/64 filter the framebuffer's own PSR and DC state writes, so they need the write hook
	displayFilters.displayPolicy = (callbackIGFX->powerOptions & (DisablePSR | ReportPSR | LimitDC5 | DisableDC | ReportSAGV | ReportLink | ManageSAGV | ForceSAGV)) != 0 || observe ||
		pcodeClient.ringTable || pcodeClient.efficient || pcodeClient.ipc;
	pcodeClient.sagv = available && (callbackIGFX->powerOptions & (ManageSAGV | ForceSAGV)) != 0;
	dpst = available && DisplayPowerSaving::requestedLevel(info) != 0;
	gtPower.gating = available && (callbackIGFX->powerOptions & PowerGating) != 0 && callbackIGFX->fwLoadMode != FW_APPLE;
	{
		auto cpu = BaseDeviceInfo::get().cpuGeneration;
		dmcLoader.dmc = available && info->videoBuiltin && (cpu == CPUInfo::CpuGeneration::KabyLake || cpu == CPUInfo::CpuGeneration::CoffeeLake ||
			cpu == CPUInfo::CpuGeneration::CometLake) && (checkKernelArgument("-igfxdmc") || propertyOn(info->videoBuiltin, "enable-dmc-load"));
		if (dmcLoader.dmc) {
			strlcpy(dmcLoader.dmcPath, "/Library/Application Support/WhateverGreen/kbl_dmc_ver1_04.bin", sizeof(dmcLoader.dmcPath));
			auto prop = info->videoBuiltin->getProperty("dmc-firmware-path");
			if (auto str = OSDynamicCast(OSString, prop)) {
				strlcpy(dmcLoader.dmcPath, str->getCStringNoCopy(), sizeof(dmcLoader.dmcPath));
			} else if (auto data = OSDynamicCast(OSData, prop)) {
				if (data->getLength() > 1 && data->getLength() < sizeof(dmcLoader.dmcPath)) {
					memcpy(dmcLoader.dmcPath, data->getBytesNoCopy(), data->getLength());
					dmcLoader.dmcPath[data->getLength()] = '\0';
				}
			}
			SYSLOG(log, "DMC firmware loading is on, the firmware file is %s", dmcLoader.dmcPath);
		}
	}
	if (rc6Fix || diagnostics || mode >= 3 || workarounds || gtPower.gating || pcodeClient.sagv || dmcLoader.dmc || linuxDefaults()) {
		lastWake = reinterpret_cast<const uint64_t *>(patcher.solveSymbol(KernelPatcher::KernelID, "_gIOLastWakeAbsTime"));
		if (!lastWake)
			patcher.clearError();
	}
	// Only what was asked for is worth a message, not a default
	const uint32_t requested = callbackIGFX->powerOptions & callbackIGFX->powerRequested;
	if ((requested & PowerGating) && !gtPower.gating)
		SYSLOG(log, "igfxpwr=1024 is ignored: it needs the host driver (no Apple GuC, igfxfw=2) on a supported GPU");
	if (available && (requested & (ConfigureRC6 | ConfigureRPS)) && !hostDriver)
		SYSLOG(log, "igfxpwr=262144 and 1048576 are ignored: they need the host driver (no Apple GuC, igfxfw=2)");
	if (available && (requested & EfficientRatio) && !pcodeClient.efficient)
		SYSLOG(log, "igfxpwr=4194304 is ignored: it needs igfxrpsc=6");
	if (rc6Fix || diagnostics) {
		enabled = true;
		if (rc6Fix)
			nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &rc6CheckInterval);
		else
			rc6CheckInterval = telemetryInterval;
	}
	if (displayFilters.displayPolicy)
		enabled = true;
	// Only ever set here, as on master: without -igfxrc6fix or an igfxpwr display policy nothing changes
	if (rc6Fix || displayFilters.displayPolicy || mode >= 3 || gtPower.gating || pcodeClient.sagv || dmcLoader.dmc || workarounds || linuxDefaults())
		requiresMMIORegistersWriteAccess = true;
	if (gtPower.gating || pcodeClient.sagv || dmcLoader.dmc || workarounds || linuxDefaults())
		enabled = true;

	// Submissions closer together than this mean the GPU is under sustained load
	nanoseconds_to_absolutetime(8 * 1000 * 1000, &busyInterval);

	// With Apple GuC (igfxfw=2) AGPM sets a minimum frequency (e.g. 500 MHz) that the host driver ignores
	// otherwise. igfxgtfloor=MHz caps it; any value at or below the hardware minimum (RPn) gives RPn.
	uint32_t floorMHz = 0;
	if (available && (PE_parse_boot_argn("igfxgtfloor", &floorMHz, sizeof(floorMHz)) ||
		(info->videoBuiltin && WIOKit::getOSDataValue(info->videoBuiltin, "gt-floor-freq", floorMHz))) && floorMHz > 0) {
		gtFloorCap = min(floorMHz / 50 + static_cast<uint32_t>(floorMHz % 50 != 0), 255U);
		enabled = true;
		DBGLOG(log, "GT floor capped at %u MHz", gtFloorCap * 50);
	}

	if (enabled) {
		if ((mode >= 3 || gtFloorCap || rc6Fix || diagnostics || displayFilters.displayPolicy || gtPower.gating || pcodeClient.sagv || dmcLoader.dmc || workarounds || linuxDefaults()) && info->videoBuiltin && !igpu) {
			igpu = info->videoBuiltin;
			igpu->retain();
		}
		if (gtFloorCap) {
			publish("weg-gt-floor-cap", gtFloorCap * 50);
			publish("weg-gt-floor-status", "waiting for AGPM floor request");
		}
		if (info->videoBuiltin)
			diagProperty(info->videoBuiltin, "weg-rps-control-mode", mode, 32);
		if (observe)
			publish("weg-power-status", "waiting for GPU notifications");
		if (callbackIGFX->powerOptions & DisablePSR)
			publish("weg-power-psr-policy", "PSR1/PSR2 enable writes cleared");
		if (callbackIGFX->powerOptions & ReportPSR)
			publish("weg-psr-report", "waiting for the framebuffer's PSR enable write");
		if (callbackIGFX->powerOptions & ReportSAGV)
			publish("weg-sagv-report", "waiting for a SAGV control write of the framebuffer");
		if (callbackIGFX->powerOptions & ReportLink)
			publish("weg-link-report", "waiting for the eDP DDI buffer enable");
		if (gtPower.gating)
			publish("weg-power-gating", "see the system log: igfx_pm power gating");
		if (pcodeClient.sagv)
			publish("weg-sagv-state", "waiting for a GPU notification");
		if (callbackIGFX->powerOptions & DisableDC)
			publish("weg-power-dc-policy", "DC5/DC6 disabled");
		else if (callbackIGFX->powerOptions & LimitDC5)
			publish("weg-power-dc-policy", "limited to DC5");
		if (rc6Fix)
			publish("weg-rc6-status", "waiting for native readback");
	}
}

void IGFX::RPSControlPatch::deinit() {
	__atomic_fetch_or(&rc6Sampler, 2U, __ATOMIC_ACQ_REL);
	while (__atomic_load_n(&rc6Sampler, __ATOMIC_ACQUIRE) & 1)
		IOSleep(1);
	if (rc6LogCall) {
		auto call = static_cast<thread_call_t>(rc6LogCall);
		// No more producers. Wait for the sole consumer to finish using
		// the registry entry before releasing it; this also works on XNU
		// versions without thread_call_cancel_wait.
		for (;;) {
			auto irq = IOSimpleLockLockDisableInterrupt(logLock);
			bool scheduled = logScheduled;
			IOSimpleLockUnlockEnableInterrupt(logLock, irq);
			if (!scheduled)
				break;
			IOSleep(1);
		}
		while (!thread_call_free(call))
			IOSleep(1);
		rc6LogCall = nullptr;
	}
	if (logLock) {
		IOSimpleLockFree(logLock);
		logLock = nullptr;
	}
	if (dmcLoader.dmcCall) {
		// The notification no longer runs (rc6Sampler is closed above is not enough: wait for the reader itself)
		while (__atomic_load_n(&dmcLoader.dmcFile, __ATOMIC_ACQUIRE) == 1)
			IOSleep(1);
		while (!thread_call_free(static_cast<thread_call_t>(dmcLoader.dmcCall)))
			IOSleep(1);
		dmcLoader.dmcCall = nullptr;
	}
	if (dmcLoader.dmcImage) {
		Buffer::deleter(dmcLoader.dmcImage);
		dmcLoader.dmcImage = nullptr;
	}
	if (acNotifier) {
		acNotifier->remove();
		acNotifier = nullptr;
	}
	OSSafeReleaseNULL(acProvider);
	OSSafeReleaseNULL(timingFramebuffer);
	OSSafeReleaseNULL(igpu);
}

void IGFX::RPSControlPatch::invalidatePower() {
	__atomic_fetch_add(&resetGeneration, 1U, __ATOMIC_ACQ_REL);
	__atomic_fetch_add(&acGeneration, 1U, __ATOMIC_ACQ_REL);
	__atomic_store_n(&rpCaps, 0U, __ATOMIC_RELEASE);
	__atomic_store_n(&policyAt, 0ULL, __ATOMIC_RELEASE);
	__atomic_store_n(&seenDisplay, 0U, __ATOMIC_RELEASE);
	__atomic_store_n(&lastGTReleaseAck, UINT32_MAX, __ATOMIC_RELEASE);
	__atomic_store_n(&deferBoostUntil, 0ULL, __ATOMIC_RELEASE);
	__atomic_store_n(&fastBoostUntil, 0ULL, __ATOMIC_RELEASE);
}

void IGFX::RPSControlPatch::processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if ((mode >= 3 || rc6Fix || diagnostics) && !rc6LogCall) {
		logLock = IOSimpleLockAlloc();
		if (logLock)
			rc6LogCall = thread_call_allocate(logRC6, this);
		if (!rc6LogCall) {
			if (mode >= 3) {
				mode = 0;
				publish("weg-rps-busy-status", "disabled: worker unavailable");
			}
			if (logLock) {
				IOSimpleLockFree(logLock);
				logLock = nullptr;
			}
			if (rc6Fix)
				publish("weg-rc6-status", "disabled: log allocation failed");
			if (diagnostics)
				publish("weg-power-status", "disabled: log allocation failed");
			rc6Fix = observe = frequencyProfile = diagnostics = false;
		}
	}
	if (dmcLoader.dmc && !dmcLoader.dmcCall) {
		dmcLoader.dmcCall = thread_call_allocate(DMCLoader::readDMC, &dmcLoader);
		if (!dmcLoader.dmcCall) {
			SYSLOG(log, "DMC firmware: no worker for reading the file, the load is off");
			dmcLoader.dmc = false;
		}
	}
	// The power gating report, the SAGV management, the DMC firmware load and the workaround bits ride on the same notification
	if (mode != 0 || rc6Fix || diagnostics || gtPower.gating || pcodeClient.sagv || dmcLoader.dmc || gtPower.chickenDCPR.active || gtPower.rc6Latency.active || linuxDefaults()) {
		KernelPatcher::RouteRequest routeRequest = {
			"__ZL15pmNotifyWrapperjjPyPj",
			wrapPmNotifyWrapper,
			orgPmNotifyWrapper
		};

		if (!patcher.routeMultiple(index, &routeRequest, 1, address, size)) {
			SYSLOG(log, "Failed to route pmNotifyWrapper.");
			patcher.clearError();
			mode = 0;
			pcodeClient.sagv = false; // SAGV is managed from this notification
			dmcLoader.dmc = false;
			gtPower.chickenDCPR.active = gtPower.chickenDCPR.value.apply = gtPower.rc6Latency.active = false;
			pcodeClient.ringTable = pcodeClient.efficient = pcodeClient.ipc = dpst = false;
			gtPower.rc6Defaults.active = gtPower.rpsDefaults.active = gtPower.tlbDefaults.active = false;
			if (rc6LogCall && !orgPmNotifyWrapper) {
				thread_call_free(static_cast<thread_call_t>(rc6LogCall));
				rc6LogCall = nullptr;
				IOSimpleLockFree(logLock);
				logLock = nullptr;
				if (rc6Fix)
					publish("weg-rc6-status", "disabled: pmNotifyWrapper not found");
				if (diagnostics)
					publish("weg-power-status", "disabled: pmNotifyWrapper not found");
				rc6Fix = observe = frequencyProfile = diagnostics = false;
			}
		}
	}

	// The limits work through that notification
	if (mode == 6 && orgPmNotifyWrapper)
		registerSysctls();

	if (interruptRPS.linuxIrq) {
		interruptRPS.irqInterruptLock = reinterpret_cast<decltype(interruptRPS.irqInterruptLock)>(patcher.solveSymbol(index, "__ZN31AppleIntelFramebufferController13interruptLockEv", address, size));
		interruptRPS.irqInterruptUnlock = reinterpret_cast<decltype(interruptRPS.irqInterruptUnlock)>(patcher.solveSymbol(index, "__ZN31AppleIntelFramebufferController15interruptUnlockEv", address, size));
		KernelPatcher::RouteRequest requests[] {
			{"__ZN18InterruptThreshold8updateHWEj", InterruptRPS::updateThresholds, interruptRPS.orgUpdateThresholds},
			{"__ZN31AppleIntelFramebufferController15invokePMHandlerEj", InterruptRPS::pmHandler, interruptRPS.orgPMHandler},
			{"__ZN31AppleIntelFramebufferController16ProcessInterruptEv", InterruptRPS::processInterrupt, interruptRPS.orgProcessInterrupt}
		};
		if (!interruptRPS.irqInterruptLock || !interruptRPS.irqInterruptUnlock || !patcher.routeMultiple(index, requests, address, size)) {
			SYSLOG(log, "igfxrpsc=7: the framebuffer's interrupt functions are missing, using the sampled policy of 6");
			patcher.clearError();
			interruptRPS.linuxIrq = false;
			interruptRPS.irqRoute = "failed in the framebuffer";
		}
	}
	// The doPMWork command numbers were verified on the KBL and CFL framebuffers only
	auto framebuffer = callbackIGFX->getRealFramebuffer(index);
	if (flips && !callbackIGFX->modPanelDRRS.enabled) {
		KernelPatcher::RouteRequest request("__ZN21AppleIntelFramebuffer22PerformFlipTransactionEP30IOAccelDisplayPipeTransaction2yP21FlipTransactionParams",
			wrapPerformFlip, orgPerformFlip);
		if (!patcher.routeMultiple(index, &request, 1, address, size)) {
			SYSLOG(log, "Failed to route PerformFlipTransaction, igfxrpsc=6 does not favour page flips.");
			patcher.clearError();
			flips = false;
		}
	}
	if (gtFloorCap && framebuffer != &kextIntelKBLFb && framebuffer != &kextIntelCFLFb) {
		SYSLOG(log, "GT floor cap is only supported with the KBL and CFL framebuffers, disabled.");
		publish("weg-gt-floor-status", "disabled: not the KBL or CFL framebuffer");
		gtFloorCap = 0;
	}

	if (gtFloorCap) {
		KernelPatcher::RouteRequest routeRequest = {
			"__ZN31AppleIntelFramebufferController8doPMWorkEjPvS0_S0_",
			wrapDoPMWork,
			orgDoPMWork
		};

		if (!patcher.routeMultiple(index, &routeRequest, 1, address, size)) {
			SYSLOG(log, "Failed to route doPMWork, GT floor cap disabled.");
			publish("weg-gt-floor-status", "disabled: doPMWork not found");
			gtFloorCap = 0;
		}
	}
	if (displayFilters.displayPolicy && !displayFilters.displayPolicyRegistered) {
		displayFilters.displayPolicyRegistered = true;
		if (callbackIGFX->powerOptions & (DisablePSR | ReportPSR)) {
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&displayFilters.dPSR1);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&displayFilters.dPSR2);
		}
		// The filter passes every write through unless igfxpwr=32/64 is on; the Debug observation counts them
		if ((callbackIGFX->powerOptions & (LimitDC5 | DisableDC)) || observe)
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&displayFilters.dDCState);
		if ((callbackIGFX->powerOptions & (ReportSAGV | ManageSAGV | ForceSAGV)) || observe || pcodeClient.ringTable || pcodeClient.efficient || pcodeClient.ipc) {
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPcodeMailbox);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPcodeData);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPcodeData1);
		}
		if (pcodeClient.sagv) {
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPipeConfA);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPipeConfB);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPipeConfC);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPipeConfEDP);
		}
		if (callbackIGFX->powerOptions & ReportLink)
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&displayFilters.dDDIBuffer);
	}
	// Apple's own writes of the register must not clear the bit again (i915 also sets another bit of it before DC5/DC6)
	if (gtPower.chickenDCPR.value.apply && !gtPower.chickenDCPRRegistered) {
		gtPower.chickenDCPRRegistered = true;
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&gtPower.dChickenDCPR);
	}
	if (pcodeClient.ipc && !pcodeClient.ipcRegistered) {
		pcodeClient.ipcRegistered = true;
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dDisplayArbiter2);
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPlaneWatermarkA);
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPlaneWatermarkB);
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&pcodeClient.dPlaneWatermarkC);
	}
	if (mode < 3 && !gtFloorCap && !rc6Fix && !diagnostics && !displayFilters.displayPolicy && !gtPower.gating && !pcodeClient.sagv && !dmcLoader.dmc &&
		!gtPower.chickenDCPR.active && !gtPower.rc6Latency.active && !linuxDefaults())
		OSSafeReleaseNULL(igpu);
}

IOReturn IGFX::RPSControlPatch::wrapDoPMWork(void *controller, uint32_t cmd, void *arg1, void *arg2, void *arg3) {
	auto &self = callbackIGFX->modRPSControlPatch;

	if (callbackIGFX->admitted() && (cmd == PMWORK_GT2_FLOOR || cmd == PMWORK_GT3_FLOOR) && arg1 && self.gtFloorCap) {
		uint32_t requested = *static_cast<uint32_t *>(arg1);

		// Never go below the hardware minimum (RPn) or above the maximum (RP0)
		uint32_t cap = self.readCaps(controller);
		if (!cap)
			return self.orgDoPMWork(controller, cmd, arg1, arg2, arg3);
		uint32_t rp0 = cap & 0xFF;
		uint32_t rpn = (cap >> 16) & 0xFF;
		uint32_t floor = self.gtFloorCap;
		if (floor < rpn)
			floor = rpn;
		if (rp0 && floor > rp0)
			floor = rp0;

		// doPMWork runs on the framebuffer's command gate, so publishing (registry lock) is fine here
		const auto diagnosticMHz = min(requested, UINT32_MAX / 50) * 50;
		if (self.gtFloorLogged != diagnosticMHz + 1) {
			self.gtFloorLogged = diagnosticMHz + 1;
			self.publish("weg-gt-floor-agpm", diagnosticMHz);
			self.publish("weg-gt-floor-applied", (requested > floor ? floor : requested) * 50);
			self.publish("weg-gt-floor-rpn", rpn * 50);
			self.publish("weg-gt-floor-status", requested > floor ? "lowered AGPM floor" : "AGPM floor already low enough");
			DBGLOG(log, "GT%u floor: AGPM requested %u MHz, using %u MHz (RPn %u MHz)",
				   cmd == PMWORK_GT2_FLOOR ? 2 : 3, diagnosticMHz, (requested > floor ? floor : requested) * 50, rpn * 50);
		}

		// Only lower the floor AGPM asks for, so a lower request still works
		if (requested > floor) {
			// Pass a copy: the argument points into the caller's stack frame
			uint32_t value = floor;
			return self.orgDoPMWork(controller, cmd, &value, arg2, arg3);
		}
	}

	return self.orgDoPMWork(controller, cmd, arg1, arg2, arg3);
}

void IGFX::RPSControlPatch::processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	// Some supported GPUs use the original Apple ForceWake implementation.
	if (wantsWakeHook() && !callbackIGFX->modForceWakeWorkaround.enabled) {
		KernelPatcher::RouteRequest route {
			"__ZN16IntelAccelerator26SafeForceWakeMultithreadedEbjj", observeWake, orgObservedWake
		};
		if (!patcher.routeMultiple(index, &route, 1, address, size))
			patcher.clearError();
	}
	if (interruptRPS.linuxIrq) {
		interruptRPS.irqForceWake = reinterpret_cast<decltype(interruptRPS.irqForceWake)>(patcher.solveSymbol(index, "__ZN16IntelAccelerator13SafeForceWakeEbj", address, size));
		interruptRPS.irqLock = IOLockAlloc();
		interruptRPS.irqCall = thread_call_allocate(InterruptRPS::irqWork, &interruptRPS);
		interruptRPS.irqTick = thread_call_allocate(InterruptRPS::irqWork, &interruptRPS);
		KernelPatcher::RouteRequest routes[] {
			{"__ZN17IGInterruptBridge15systemWillSleepEv", InterruptRPS::bridgeSleep, interruptRPS.orgBridgeSleep},
			{"__ZN17IGInterruptBridge19initInterruptBridgeEP22IOGraphicsAccelerator2P9IOService", InterruptRPS::initBridge, interruptRPS.orgInitBridge}
		};
		if (!interruptRPS.irqForceWake || !interruptRPS.irqLock || !interruptRPS.irqCall || !interruptRPS.irqTick || !patcher.routeMultiple(index, routes, address, size)) {
			SYSLOG(log, "igfxrpsc=7: no PM interrupts, using the sampled policy of 6");
			patcher.clearError();
			interruptRPS.linuxIrq = false;
			interruptRPS.irqRoute = "failed";
		} else {
			interruptRPS.irqRoute = "installed";
		}
	}
	// The RC6 monitor alone needs no RPS changes
	if (mode == 0 || mode >= 3)
		return;

	// Address of `IGHardwareCommandStreamer2::submitExecList`
	mach_vm_address_t orgSubmitExecList;
	
	KernelPatcher::SolveRequest request = {
		getKernelVersion() >= KernelVersion::Catalina ? "__ZN26IGHardwareCommandStreamer514submitExecListEj" : "__ZN26IGHardwareCommandStreamer214submitExecListEj",
		orgSubmitExecList
	};
	
	if (!patcher.solveMultiple(index, &request, 1, address, size)) {
		SYSLOG(log, "Failed to solve the symbol for submitExecList.");
		return;
	}
	
	// `submitExecList()` only controls RPS for RCS type streamers
	// Patch it to enable control for any kind of streamer
	if (!patchRCSCheck(orgSubmitExecList))
		SYSLOG(log, "Failed to patch RCS check.");
}

int IGFX::RPSControlPatch::wrapPmNotifyWrapper(unsigned int a0, unsigned int a1, unsigned long long *a2, unsigned int *freq) {
	const int ret = pmNotify(a0, a1, a2, freq);
	if (!ret && freq)
		callbackIGFX->modRPSControlPatch.limitRequest(*freq);
	return ret;
}

int IGFX::RPSControlPatch::pmNotify(unsigned int a0, unsigned int a1, unsigned long long *a2, unsigned int *freq) {
	auto &self = callbackIGFX->modRPSControlPatch;

	int ret = self.orgPmNotifyWrapper(a0, a1, a2, freq);
	if (!callbackIGFX->admitted())
		return ret;
	if (self.rc6Fix || self.diagnostics)
		self.checkRC6();
	if (self.gtPower.gating)
		self.gtPower.reportPowerGating();
	if (self.pcodeClient.sagv)
		self.pcodeClient.manageSAGV();
	if (self.dmcLoader.dmc)
		self.dmcLoader.manageDMC();
	if (self.dpst)
		callbackIGFX->modDisplayPowerSaving.activity();
	if (self.gtPower.chickenDCPR.active) {
		self.gtPower.checkWorkaround(self.gtPower.chickenDCPR);
		self.gtPower.reportWorkaround(self.gtPower.chickenDCPR);
	}
	if (self.gtPower.rc6Latency.active)
		self.gtPower.reportWorkaround(self.gtPower.rc6Latency);
	if (self.gtPower.rc6Defaults.active)
		self.gtPower.reportGTDefaults(self.gtPower.rc6Defaults);
	if (self.gtPower.rpsDefaults.active)
		self.gtPower.reportGTDefaults(self.gtPower.rpsDefaults);
	if (self.gtPower.tlbDefaults.active)
		self.gtPower.reportGTDefaults(self.gtPower.tlbDefaults);
	if (self.pcodeClient.ringTable)
		self.pcodeClient.programRingTable();
	if (self.pcodeClient.efficient)
		self.pcodeClient.readEfficientRatio();
	if (self.pcodeClient.ipc)
		self.pcodeClient.manageIPC();
	if (self.mode == 0 || !freq || ret != 0)
		return ret;
	unsigned tier = 2;
	if (self.mode >= 3) {
		__atomic_store_n(&self.measurementStarted, true, __ATOMIC_RELEASE);
		tier = self.hardwareBusy(mach_absolute_time());
		// Mode 7 drives the GT itself, the sample above only keeps the AC/thermal policy current
		if (self.interruptRPS.linuxIrq && self.interruptRPS.irqCall) {
			// In this order, irqWork looks in the opposite one: either it sees the submission or this sees the park
			__atomic_store_n(&self.interruptRPS.irqSubmitted, 1, __ATOMIC_SEQ_CST);
			auto ratio = __atomic_load_n(&self.interruptRPS.irqRatio, __ATOMIC_ACQUIRE);
			if (__atomic_load_n(&self.interruptRPS.irqParked, __ATOMIC_SEQ_CST)) {
				thread_call_enter(self.interruptRPS.irqCall);
				// Apple writes this answer, maybe after irqWork wrote its own: it must not be the parked minimum
				if (ratio)
					ratio = __atomic_load_n(&self.interruptRPS.irqResume, __ATOMIC_ACQUIRE);
			}
			if (ratio && freq && ret == 0) {
				*freq = ratio << GEN9_FREQUENCY_SHIFT;
				return ret;
			}
		}
		if (self.mode == 3 || !tier || (self.currentEPP() && mach_absolute_time() < __atomic_load_n(&self.deferBoostUntil, __ATOMIC_RELAXED)))
			return ret;
	}
	if (self.mode == 1) {
		auto now = mach_absolute_time();
		if (!self.sustainedSubmissions(now) || (self.currentEPP() && now < __atomic_load_n(&self.deferBoostUntil, __ATOMIC_RELAXED)))
			return ret;
	}

	// Mode 6: tier is the i915 policy's ratio, requested whether it is above or below Apple's
	if (self.mode == 6) {
		auto sample = __atomic_load_n(&self.policyAt, __ATOMIC_ACQUIRE);
		auto now = mach_absolute_time();
		if (__atomic_load_n(&self.acGeneration, __ATOMIC_ACQUIRE) != __atomic_load_n(&self.policyGeneration, __ATOMIC_ACQUIRE) || !sample || now < sample || now - sample > 150 * self.busySamplePeriod ||
			(self.lastWake && sample < __atomic_load_n(self.lastWake, __ATOMIC_RELAXED)) ||
			!(__atomic_load_n(&self.policyLimit, __ATOMIC_RELAXED) & ~BatteryPolicy))
			return ret;
#ifdef DEBUG
		__atomic_store_n(&self.appleRatio, *freq / (GEN9_FREQ_SCALER << GEN9_FREQUENCY_SHIFT), __ATOMIC_RELAXED);
#endif
		const auto requested = (GEN9_FREQ_SCALER << GEN9_FREQUENCY_SHIFT) * (tier & ~GovernorStrict);
		// Without a measured load or an idle GT behind it, the policy only raises Apple's request
		*freq = (tier & GovernorStrict) ? requested : max(*freq, requested);
		return ret;
	}

	const auto caps = self.readCaps(callbackIGFX->defaultController());
	uint32_t rp0 = caps & 0xFF;
	if (self.mode == 5) {
		auto sample = __atomic_load_n(&self.policyAt, __ATOMIC_ACQUIRE);
		auto now = mach_absolute_time();
		if (__atomic_load_n(&self.acGeneration, __ATOMIC_ACQUIRE) != __atomic_load_n(&self.policyGeneration, __ATOMIC_ACQUIRE) || !sample || now < sample || now - sample > 150 * self.busySamplePeriod ||
			(self.lastWake && sample < __atomic_load_n(self.lastWake, __ATOMIC_RELAXED)))
			return ret;
		auto policy = __atomic_load_n(&self.policyLimit, __ATOMIC_RELAXED);
		auto ceiling = policy & ~BatteryPolicy;
		if (tier == 1 && ceiling == 2 && self.deadlineBoost && self.nearVBL(now)) {
			tier = 2;
		}
		const unsigned requestedTier = tier;
		tier = min(tier, ceiling);
		if (!tier || !rp0)
			return ret;
		if (tier == 1) {
			auto minRatio = (caps >> 16) & 0xff;
			// On battery withdraw the supplemental floor as load drops from
			// tier 2 to tier 1. Sustained high load retains the midrange floor.
			if ((policy & BatteryPolicy) && requestedTier == 1)
				return ret;
			rp0 = minRatio + (rp0 - minRatio) / 2;
		}
		// Only ever raise Apple's request
		*freq = max(*freq, (GEN9_FREQ_SCALER << GEN9_FREQUENCY_SHIFT) * rp0);
		return ret;
	}
	if (rp0)
		*freq = (GEN9_FREQ_SCALER << GEN9_FREQUENCY_SHIFT) * rp0;
	return ret;
}

bool IGFX::RPSControlPatch::postRC6Event(uint32_t event, uint32_t v0, uint32_t v1, uint32_t v2) {
	auto irq = IOSimpleLockLockDisableInterrupt(logLock);
	const bool queued = logCount < arrsize(logQueue);
	if (queued) {
		logQueue[(logHead + logCount) % arrsize(logQueue)] = {event, v0, v1, v2,
			lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0,
			__atomic_load_n(&resetGeneration, __ATOMIC_ACQUIRE)};
		++logCount;
	}
	bool schedule = !logScheduled;
	logScheduled = true;
	IOSimpleLockUnlockEnableInterrupt(logLock, irq);
	if (schedule)
		thread_call_enter(static_cast<thread_call_t>(rc6LogCall));
	return queued;
}

void IGFX::RPSControlPatch::logRC6(void *param0, void *) {
	auto &self = *static_cast<RPSControlPatch *>(param0);
	for (;;) {
		auto irq = IOSimpleLockLockDisableInterrupt(self.logLock);
		if (!self.logCount) {
			self.logScheduled = false;
			IOSimpleLockUnlockEnableInterrupt(self.logLock, irq);
			return;
		}
		auto event = self.logQueue[self.logHead];
		self.logHead = (self.logHead + 1) % arrsize(self.logQueue);
		--self.logCount;
		IOSimpleLockUnlockEnableInterrupt(self.logLock, irq);
		if (callbackIGFX->admitted() && (!self.lastWake || event.epoch == __atomic_load_n(self.lastWake, __ATOMIC_RELAXED)) &&
			event.generation == __atomic_load_n(&self.resetGeneration, __ATOMIC_ACQUIRE))
			self.reportEvent(event);
	}
}

void IGFX::RPSControlPatch::reportEvent(const Event &event) {
	if (event.kind == RefreshVBL) {
		sampleVBL();
		return;
	}
	if (event.kind == RPSEventBusy) {
		if (mode >= 5) {
			refreshPolicy();
		}
#ifdef DEBUG
		if (mode == 6) {
			// Racy reads of the sampler's state are fine for a report about once a second
			static constexpr const char *zones[] {"low power", "between", "high power"};
			const auto ratio = __atomic_load_n(&governorRatio, __ATOMIC_RELAXED);
			const auto zone = __atomic_load_n(&governor.power, __ATOMIC_RELAXED);
			if (event.v0 == UINT32_MAX)
				unpublish("weg-rps-busy-permille");
			else
				publish("weg-rps-busy-permille", event.v0);
			publish("weg-rps-busy-status", busyStatus[event.v2 < BusyResultCount ? event.v2 : BusyNoController]);
			publish("weg-rps-gov-mhz", ratio * 50);
			publish("weg-rps-gov-zone", !ratio ? "Apple in control (AC/thermal policy)" :
				__atomic_load_n(&governor.parked, __ATOMIC_RELAXED) ? "parked (GT idle)" : zones[zone < 3 ? zone : 0]);
			publish("weg-rps-gov-strict", static_cast<uint32_t>(__atomic_load_n(&governorStrict, __ATOMIC_RELAXED)));
			publish("weg-rps-gov-interactive", !flips ? "off" : __atomic_load_n(&governor.interactive, __ATOMIC_RELAXED) ? "page flips" : "no page flips");
			publish("weg-rps-late-frames", __atomic_load_n(&animation.lateFrames, __ATOMIC_RELAXED));
			publish("weg-rps-flip-boosts", __atomic_load_n(&flipBoosts, __ATOMIC_RELAXED));
			publish("weg-rps-apple-mhz", __atomic_load_n(&appleRatio, __ATOMIC_RELAXED) * 50);
			publish("weg-rps-irq-route", interruptRPS.irqRoute);
			publish("weg-rps-irq-filter-calls", __atomic_load_n(&interruptRPS.irqFilterCalls, __ATOMIC_RELAXED));
			publish("weg-rps-irq-steps", __atomic_load_n(&interruptRPS.irqSteps, __ATOMIC_RELAXED));
			publish("weg-rps-irq-accelerator", static_cast<uint32_t>(__atomic_load_n(&interruptRPS.irqAccelerator, __ATOMIC_RELAXED) != nullptr));
			publish("weg-rps-irq-linux", static_cast<uint32_t>(interruptRPS.linuxIrq));
			publish("weg-rps-irq-sleeps", interruptRPS.irqSleeps);
			publish("weg-rps-irq-replaced", interruptRPS.irqReplaced);
			publish("weg-rps-irq-wait-boosts", __atomic_load_n(&interruptRPS.irqWaitBoosts, __ATOMIC_RELAXED));
			publish("weg-rps-irq-late-boosts", __atomic_load_n(&interruptRPS.irqLateBoosts, __ATOMIC_RELAXED));
			// As found before the last unmask
			publish("weg-rps-irq-imr", interruptRPS.irqIMR);
			publish("weg-rps-irq-ier", interruptRPS.irqIER);
		}
		else if (mode == 3) {
			// Measure-only mode: the measurement is its whole output
			if (event.v0 == UINT32_MAX)
				unpublish("weg-rps-busy-permille");
			else
				publish("weg-rps-busy-permille", event.v0);
			publish("weg-rps-busy-status", busyStatus[event.v2 < BusyResultCount ? event.v2 : BusyNoController]);
			publish("weg-rps-high-load", event.v1 >> 16);
			if ((event.v1 & 0xffff) != 0xffff)
				publish("weg-rps-busy-upper-bound-permille", event.v1 & 0xffff);
			else
				unpublish("weg-rps-busy-upper-bound-permille");
		}
#endif
		return;
	}
	if (event.kind == RPSEventEPP) {
		sampleEPP();
		return;
	}
#ifdef DEBUG
	const auto events = event.kind;
	const auto v0 = event.v0;
	if (events == RC6EventTelemetry) {
		publishTelemetry(event);
		if (igpu && frequencyProfile) publishFrequency();
		auto ack = __atomic_load_n(&lastGTReleaseAck, __ATOMIC_RELAXED);
		if (ack != UINT32_MAX) publish("weg-power-last-gt-release-ack", ack);
		else unpublish("weg-power-last-gt-release-ack");
		if (callbackIGFX->euLimit) publish("weg-eu-limit", callbackIGFX->euLimit);
		auto eus = __atomic_load_n(&euAwakeMax, __ATOMIC_RELAXED);
		if (eus) publish("weg-eu-awake-max", eus);
		return;
	}
	if (events == NativeRC6State && event.v1 == currentGeneration()) {
		publish("weg-gt-observed-reset-generation", __atomic_load_n(&resetRequests, __ATOMIC_RELAXED));
		publish("weg-gt-counter-discontinuities", __atomic_load_n(&discontinuities, __ATOMIC_RELAXED));
		publish("weg-gt-invalidation-epoch", currentGeneration());
		if (v0 == UINT32_MAX) unpublish("weg-rc6-control");
		else publish("weg-rc6-control", v0);
		publish("weg-rc6-status", v0 == UINT32_MAX ? "waiting for native readback" :
			(v0 & GEN6_RC_CTL_RC6_ENABLE) ? "enabled by Apple driver" : "disabled by Apple driver");
	}
#endif
}

void IGFX::RPSControlPatch::checkRC6() {
	const uint64_t now = mach_absolute_time();
	if (now < __atomic_load_n(&rc6NextCheck, __ATOMIC_RELAXED))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&rc6Sampler, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	if (now >= __atomic_load_n(&rc6NextCheck, __ATOMIC_RELAXED)) {
		__atomic_store_n(&rc6NextCheck, now + rc6CheckInterval, __ATOMIC_RELAXED);
		sampleRC6(now);
	}
	__atomic_fetch_and(&rc6Sampler, ~1U, __ATOMIC_RELEASE);
}

void IGFX::RPSControlPatch::sampleRC6(uint64_t now) {
#ifdef DEBUG
	auto controller = callbackIGFX->defaultController();
#endif
	if (diagnostics && now >= nextTelemetry) {
		nextTelemetry = now + telemetryInterval;
		auto epoch = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
		if (callbackIGFX->lifecycle) epoch = callbackIGFX->token();
		if (epoch != telemetryEpoch) {
			telemetryEpoch = epoch;
			__atomic_store_n(&lastGTReleaseAck, UINT32_MAX, __ATOMIC_RELAXED);
			sampleTime = sampleWall = 0;
			if (!callbackIGFX->lifecycle)
				__atomic_store_n(&seenDisplay, 0U, __ATOMIC_RELEASE);
			__atomic_store_n(&deferBoostUntil, 0ULL, __ATOMIC_RELAXED);
			__atomic_store_n(&fastBoostUntil, 0ULL, __ATOMIC_RELAXED);
		}
		if (callbackIGFX->powerOptions & RespectEPP)
			postRC6Event(RPSEventEPP, 0);
#ifdef DEBUG
		if (observe && controller && callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32)
			sampleTelemetry(controller);
#endif
	}
#ifdef DEBUG
	if (rc6Fix) {
		auto wake = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
		if (wake != nativeWake) {
			nativeWake = wake;
			__atomic_fetch_add(&resetGeneration, 1U, __ATOMIC_ACQ_REL);
		}
		if (!observe && controller && callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32)
			trackCounter(callbackIGFX->readRegister32(controller, GEN6_GT_GFX_RC6), now);
		auto generation = currentGeneration();
		auto sample = __atomic_load_n(&nativeRC6Sample, __ATOMIC_ACQUIRE);
		auto value = static_cast<uint32_t>(sample);
		if (generation != sample >> 32)
			value = UINT32_MAX;
		if ((value != lastReportedControl || generation != snapshotGeneration) &&
			postRC6Event(NativeRC6State, value, generation)) {
			lastReportedControl = value;
			snapshotGeneration = generation;
		}
	}
#endif
}

bool IGFX::RPSControlPatch::patchRCSCheck(mach_vm_address_t& start) {
	constexpr unsigned ninsts_max {256};
	
	hde64s dis;
	
	bool found_cmp = false;
	bool found_jmp = false;

	for (size_t i = 0; i < ninsts_max; i++) {
		auto sz = Disassembler::hdeDisasm(start, &dis);

		if (dis.flags & F_ERROR) {
			SYSLOG(log, "Error disassembling submitExecList");
			break;
		}

		/* cmp byte ptr [rcx], 0 */
		if (!found_cmp && dis.opcode == 0x80 && dis.modrm_reg == 7 && dis.modrm_rm == 1)
			found_cmp = true;
		/* jnz rel32 */
		if (found_cmp && dis.opcode == 0x0f && dis.opcode2 == 0x85) {
			found_jmp = true;
			break;
		}

		start += sz;
	}
	
	if (found_jmp) {
		auto status = MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock);
		if (status == KERN_SUCCESS) {
			constexpr uint8_t nop6[] {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
			lilu_os_memcpy(reinterpret_cast<void*>(start), nop6, arrsize(nop6));
			MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
			DBGLOG(log, "Patched submitExecList");
			return true;
		} else {
			DBGLOG(log, "Failed to set kernel writing");
			return false;
		}
	} else {
		SYSLOG(log, "jnz in submitExecList not found");
		return false;
	}
}

void IGFX::RPSControlPatch::wakeRequest(bool set, uint32_t domains, uint32_t context) {
	if (!callbackIGFX->admitted() || !(domains & DOM_BLITTER) || context >= 15)
		return;
	// The render/media power gating registers sit in the blitter ForceWake range: program them only while
	// the driver holds the domain, as it does for its own accesses to the same range
	if (set && gtPower.gating)
		gtPower.tryPowerGating();
	// FBC_LLC_READ_CTRL (0x9044) is in the same range (i915 __gen9_fw_ranges: 0x8d00-0x93ff)
	if (set && gtPower.rc6Latency.active)
		gtPower.checkWorkaround(gtPower.rc6Latency);
	if (set && gtPower.gtDefaults())
		gtPower.checkGTDefaults();
#ifdef DEBUG
	if (!set && observe && callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32) {
		auto controller = callbackIGFX->defaultController();
		if (controller)
			__atomic_store_n(&lastGTReleaseAck, callbackIGFX->readRegister32(controller, FORCEWAKE_ACK_BLITTER_GEN9), __ATOMIC_RELAXED);
		// ForceWake is still held here. A sleeping GT reads 0, so the maximum is what counts
		if (controller && (callbackIGFX->readRegister32(controller, 0x804C) & 0x80000001) == 1) {
			const auto ss01 = callbackIGFX->readRegister32(controller, 0x805C);
			const auto ss2 = callbackIGFX->readRegister32(controller, 0x8060);
			if (ss01 != UINT32_MAX && ss2 != UINT32_MAX && poweredEUs(ss01, ss2) > __atomic_load_n(&euAwakeMax, __ATOMIC_RELAXED))
				__atomic_store_n(&euAwakeMax, poweredEUs(ss01, ss2), __ATOMIC_RELAXED);
		}
	}
#endif
	if (__atomic_load_n(&measurementStarted, __ATOMIC_ACQUIRE))
		hardwareBusy(mach_absolute_time(), 1U << context);
}

void IGFX::RPSControlPatch::observeWake(void *accelerator, bool set, uint32_t domains, uint32_t context) {
	auto &self = callbackIGFX->modRPSControlPatch;
	if (!set)
		self.wakeRequest(false, domains, context);
	self.orgObservedWake(accelerator, set, domains, context);
	if (set)
		self.wakeRequest(true, domains, context);
}
