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

#include <IOKit/IOService.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_cpu.hpp>
#include <Headers/kern_disasm.hpp>
#include <Headers/kern_iokit.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <mach/clock.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread_call.h>

#include "kern_igfx.hpp"
#include <Headers/kern_file.hpp>
#include "kern_igfx_kexts.hpp"
#include "kern_igfx_drrs.hpp"
#include "kern_igfx_vbt.hpp"

namespace {
constexpr const char* log = "igfx_pm";

// For debugging
struct [[gnu::packed]] IGHwCsDesc {
  char type;
  char gap[4];
  char *title;
  char unk0[48];
  char unk1[12];
};

constexpr uint32_t MCHBAR_MIRROR_BASE_SNB = 0x140000;
constexpr uint32_t GEN6_RP_STATE_CAP = MCHBAR_MIRROR_BASE_SNB + 0x5998;

[[maybe_unused]] constexpr uint32_t GEN6_RC_CTL_RC6_ENABLE = 1U << 18;
// How the GT decides that it idled long enough for RC6: per evaluation interval (i915) or after a timeout
constexpr uint32_t GEN6_RC_CTL_EI_MODE = 1U << 27;

// Powered EUs of slice 0 from GEN9_SS01_EU_PGCTL_ACK (0x805C) and GEN9_SS23_EU_PGCTL_ACK (0x8060), as i915
// gen9_sseu_device_status: subslice 0 and 2 in bits 0,2,4,6, subslice 1 in bits 8,10,12,14, two EUs a bit
[[maybe_unused]] constexpr uint32_t poweredEUs(uint32_t ss01, uint32_t ss2) {
	uint32_t count = 0;
	for (uint32_t bit = 0; bit < 16; bit += 2)
		count += 2 * ((ss01 >> bit) & 1) + (bit < 8 ? 2 * ((ss2 >> bit) & 1) : 0);
	return count;
}
static_assert(poweredEUs(0x5555, 0x55) == 24 && poweredEUs(0x1515, 0x15) == 18 && poweredEUs(0, 0) == 0, "EU count");
constexpr uint32_t GEN7_RC_CTL_TO_MODE = 1U << 28;
constexpr uint32_t GEN6_GT_GFX_RC6 = 0x138108;
// i915 gen9_enable_rc6: coarse power gating follows RC6, with 250 (x 1280 ns) as the idle hysteresis of both wells
constexpr uint32_t GEN6_RC_CONTROL = 0xA090;
constexpr uint32_t GEN9_MEDIA_PG_IDLE_HYSTERESIS = 0xA0C4;
constexpr uint32_t GEN9_RENDER_PG_IDLE_HYSTERESIS = 0xA0C8;
constexpr uint32_t GEN9_PG_ENABLE = 0xA210; // Linux i915_reg.h / intel_gt_regs.h (0xA218 was wrong)
constexpr uint32_t GEN9_PG_ENABLE_BITS = 3; // render (bit 0) and media (bit 1)
// i915 writes 250 for Gen9 (Bspec says 25 us, i915 uses a more conservative value for the CS interrupt latency)
constexpr uint32_t GEN9_PG_HYSTERESIS = 250;
enum RC6Event : uint32_t {
	NativeRC6State = 1U << 14, RefreshVBL = 1U << 13,
	RPSEventEPP = 1U << 9, RPSEventBusy = 1U << 8, RC6EventTelemetry = 1U << 5
};

/**
 *  AppleIntelFramebufferController::doPMWork commands that set the minimum GPU frequency (GuC mode),
 *  sent from AGPM attributes ' g2f' and ' g3f'. The argument points to the floor in 50 MHz units.
 */
constexpr uint32_t PMWORK_GT2_FLOOR = 6;
constexpr uint32_t PMWORK_GT3_FLOOR = 7;

constexpr uint32_t GEN9_FREQUENCY_SHIFT = 23;
constexpr uint32_t GEN9_FREQ_SCALER  = 3;
// Without igfxpwr=4194304 (or with -igfxnorpe) igfxrpsc=6 uses 300 MHz (in 50 MHz ratios) in place of the pcode's efficient (base) frequency:
// where it starts, where the down timeout falls to and the least it resumes at after idle
constexpr uint32_t RPSGovernorBaseRatio = 300 / 50;

constexpr uint32_t FORCEWAKE_KERNEL_FALLBACK = 1 << 15;

constexpr uint32_t FORCEWAKE_ACK_TIMEOUT_MS = 50;

constexpr uint32_t FORCEWAKE_MEDIA_GEN9 = 0xa270;
constexpr uint32_t FORCEWAKE_RENDER_GEN9 = 0xa278;
constexpr uint32_t FORCEWAKE_BLITTER_GEN9 = 0xa188;

constexpr uint32_t FORCEWAKE_ACK_MEDIA_GEN9 = 0x0D88;
constexpr uint32_t FORCEWAKE_ACK_RENDER_GEN9 = 0x0D84;
constexpr uint32_t FORCEWAKE_ACK_BLITTER_GEN9 = 0x130044;

enum FORCEWAKE_DOM_BITS : unsigned {
	DOM_RENDER = 0b001,
	DOM_MEDIA = 0b010,
	DOM_BLITTER = 0b100,
	DOM_LAST = DOM_BLITTER,
	DOM_FIRST = DOM_RENDER
};

constexpr uint32_t regForDom(unsigned d) {
	if (d == DOM_RENDER)
		return FORCEWAKE_RENDER_GEN9;
	if (d == DOM_MEDIA)
		return FORCEWAKE_MEDIA_GEN9;
	if (d == DOM_BLITTER)
		return FORCEWAKE_BLITTER_GEN9;
	assertf(false, "Unknown force wake domain %d", d);
	return 0;
}

constexpr uint32_t ackForDom(unsigned d) {
	if (d == DOM_RENDER)
		return FORCEWAKE_ACK_RENDER_GEN9;
	if (d == DOM_MEDIA)
		return FORCEWAKE_ACK_MEDIA_GEN9;
	if (d == DOM_BLITTER)
		return FORCEWAKE_ACK_BLITTER_GEN9;
	assertf(false, "Unknown force wake domain %d", d);
	return 0;
}

constexpr uint32_t masked_field(uint32_t mask, uint32_t value) {
	return (mask << 16) | value;
}

constexpr uint32_t fw_set(uint32_t v) {
	return masked_field(v, v);
}

constexpr uint32_t fw_clear(uint32_t v) {
	return masked_field(v, 0);
}
}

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
			linuxIrq = callbackIGFX->fwLoadMode != FW_APPLE;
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
	chickenDCPR.value.apply = available && (callbackIGFX->powerOptions & SetChickenDCPR) != 0;
	rc6Latency.value.apply = available && (callbackIGFX->powerOptions & SetRC6EntryLatency) != 0;
	chickenDCPR.active = chickenDCPR.value.apply || (observe && available);
	rc6Latency.active = rc6Latency.value.apply || (observe && available);
	const bool workarounds = chickenDCPR.active || rc6Latency.active;
	// More i915 defaults. The RC6 and RPS registers belong to the GuC firmware when Apple's is loaded, as with gating
	const uint32_t defaults = available ? callbackIGFX->powerOptions : 0;
	const bool hostDriver = callbackIGFX->fwLoadMode != FW_APPLE;
	rc6Defaults.set.apply = hostDriver && (defaults & ConfigureRC6);
	rpsDefaults.set.apply = hostDriver && (defaults & ConfigureRPS);
	tlbDefaults.set.apply = (defaults & RaiseTLB) != 0;
	rc6Defaults.active = rc6Defaults.set.apply || (observe && available);
	rpsDefaults.active = rpsDefaults.set.apply || (observe && available);
	tlbDefaults.active = tlbDefaults.set.apply || (observe && available);
	ringTable = (defaults & ProgramRing) != 0;
	efficient = mode == 6 && (defaults & EfficientRatio);
	ipc = (defaults & EnableIPC) != 0;
	if (workarounds || gtDefaults()) {
		nanoseconds_to_absolutetime(500ULL * 1000 * 1000, &workaroundRetry);
		nanoseconds_to_absolutetime(10000ULL * 1000 * 1000, &workaroundRecheck);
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
	displayPolicy = (callbackIGFX->powerOptions & (DisablePSR | ReportPSR | LimitDC5 | DisableDC | ReportSAGV | ReportLink | ManageSAGV | ForceSAGV)) != 0 || observe ||
		ringTable || efficient || ipc;
	sagv = available && (callbackIGFX->powerOptions & (ManageSAGV | ForceSAGV)) != 0;
	dpst = available && DisplayPowerSaving::requestedLevel(info) != 0;
	gating = available && (callbackIGFX->powerOptions & PowerGating) != 0 && callbackIGFX->fwLoadMode != FW_APPLE;
	{
		auto cpu = BaseDeviceInfo::get().cpuGeneration;
		dmc = available && info->videoBuiltin && (cpu == CPUInfo::CpuGeneration::KabyLake || cpu == CPUInfo::CpuGeneration::CoffeeLake ||
			cpu == CPUInfo::CpuGeneration::CometLake) && (checkKernelArgument("-igfxdmc") || propertyOn(info->videoBuiltin, "enable-dmc-load"));
		if (dmc) {
			strlcpy(dmcPath, "/Library/Application Support/WhateverGreen/kbl_dmc_ver1_04.bin", sizeof(dmcPath));
			auto prop = info->videoBuiltin->getProperty("dmc-firmware-path");
			if (auto str = OSDynamicCast(OSString, prop)) {
				strlcpy(dmcPath, str->getCStringNoCopy(), sizeof(dmcPath));
			} else if (auto data = OSDynamicCast(OSData, prop)) {
				if (data->getLength() > 1 && data->getLength() < sizeof(dmcPath)) {
					memcpy(dmcPath, data->getBytesNoCopy(), data->getLength());
					dmcPath[data->getLength()] = '\0';
				}
			}
			SYSLOG(log, "DMC firmware loading is on, the firmware file is %s", dmcPath);
		}
	}
	if (rc6Fix || diagnostics || mode >= 3 || workarounds || gating || sagv || dmc || linuxDefaults()) {
		lastWake = reinterpret_cast<const uint64_t *>(patcher.solveSymbol(KernelPatcher::KernelID, "_gIOLastWakeAbsTime"));
		if (!lastWake)
			patcher.clearError();
	}
	// Only what was asked for is worth a message, not a default
	const uint32_t requested = callbackIGFX->powerOptions & callbackIGFX->powerRequested;
	if ((requested & PowerGating) && !gating)
		SYSLOG(log, "igfxpwr=1024 is ignored: it needs the host driver (no Apple GuC, igfxfw=2) on a supported GPU");
	if (available && (requested & (ConfigureRC6 | ConfigureRPS)) && !hostDriver)
		SYSLOG(log, "igfxpwr=262144 and 1048576 are ignored: they need the host driver (no Apple GuC, igfxfw=2)");
	if (available && (requested & EfficientRatio) && !efficient)
		SYSLOG(log, "igfxpwr=4194304 is ignored: it needs igfxrpsc=6");
	if (rc6Fix || diagnostics) {
		enabled = true;
		if (rc6Fix)
			nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &rc6CheckInterval);
		else
			rc6CheckInterval = telemetryInterval;
	}
	if (displayPolicy)
		enabled = true;
	// Only ever set here, as on master: without -igfxrc6fix or an igfxpwr display policy nothing changes
	if (rc6Fix || displayPolicy || mode >= 3 || gating || sagv || dmc || workarounds || linuxDefaults())
		requiresMMIORegistersWriteAccess = true;
	if (gating || sagv || dmc || workarounds || linuxDefaults())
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
		if ((mode >= 3 || gtFloorCap || rc6Fix || diagnostics || displayPolicy || gating || sagv || dmc || workarounds || linuxDefaults()) && info->videoBuiltin && !igpu) {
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
		if (gating)
			publish("weg-power-gating", "see the system log: igfx_pm power gating");
		if (sagv)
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
	if (dmcCall) {
		// The notification no longer runs (rc6Sampler is closed above is not enough: wait for the reader itself)
		while (__atomic_load_n(&dmcFile, __ATOMIC_ACQUIRE) == 1)
			IOSleep(1);
		while (!thread_call_free(static_cast<thread_call_t>(dmcCall)))
			IOSleep(1);
		dmcCall = nullptr;
	}
	if (dmcImage) {
		Buffer::deleter(dmcImage);
		dmcImage = nullptr;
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
	if (dmc && !dmcCall) {
		dmcCall = thread_call_allocate(readDMC, this);
		if (!dmcCall) {
			SYSLOG(log, "DMC firmware: no worker for reading the file, the load is off");
			dmc = false;
		}
	}
	// The power gating report, the SAGV management, the DMC firmware load and the workaround bits ride on the same notification
	if (mode != 0 || rc6Fix || diagnostics || gating || sagv || dmc || chickenDCPR.active || rc6Latency.active || linuxDefaults()) {
		KernelPatcher::RouteRequest routeRequest = {
			"__ZL15pmNotifyWrapperjjPyPj",
			wrapPmNotifyWrapper,
			orgPmNotifyWrapper
		};

		if (!patcher.routeMultiple(index, &routeRequest, 1, address, size)) {
			SYSLOG(log, "Failed to route pmNotifyWrapper.");
			patcher.clearError();
			mode = 0;
			sagv = false; // SAGV is managed from this notification
			dmc = false;
			chickenDCPR.active = chickenDCPR.value.apply = rc6Latency.active = false;
			ringTable = efficient = ipc = dpst = false;
			rc6Defaults.active = rpsDefaults.active = tlbDefaults.active = false;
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

	if (linuxIrq) {
		irqInterruptLock = reinterpret_cast<decltype(irqInterruptLock)>(patcher.solveSymbol(index, "__ZN31AppleIntelFramebufferController13interruptLockEv", address, size));
		irqInterruptUnlock = reinterpret_cast<decltype(irqInterruptUnlock)>(patcher.solveSymbol(index, "__ZN31AppleIntelFramebufferController15interruptUnlockEv", address, size));
		KernelPatcher::RouteRequest requests[] {
			{"__ZN18InterruptThreshold8updateHWEj", updateThresholds, orgUpdateThresholds},
			{"__ZN31AppleIntelFramebufferController15invokePMHandlerEj", pmHandler, orgPMHandler},
			{"__ZN31AppleIntelFramebufferController16ProcessInterruptEv", processInterrupt, orgProcessInterrupt}
		};
		if (!irqInterruptLock || !irqInterruptUnlock || !patcher.routeMultiple(index, requests, address, size)) {
			SYSLOG(log, "igfxrpsc=7: the framebuffer's interrupt functions are missing, using the sampled policy of 6");
			patcher.clearError();
			linuxIrq = false;
			irqRoute = "failed in the framebuffer";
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
	if (displayPolicy && !displayPolicyRegistered) {
		displayPolicyRegistered = true;
		if (callbackIGFX->powerOptions & (DisablePSR | ReportPSR)) {
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPSR1);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPSR2);
		}
		// The filter passes every write through unless igfxpwr=32/64 is on; the Debug observation counts them
		if ((callbackIGFX->powerOptions & (LimitDC5 | DisableDC)) || observe)
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dDCState);
		if ((callbackIGFX->powerOptions & (ReportSAGV | ManageSAGV | ForceSAGV)) || observe || ringTable || efficient || ipc) {
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPcodeMailbox);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPcodeData);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPcodeData1);
		}
		if (sagv) {
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPipeConfA);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPipeConfB);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPipeConfC);
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPipeConfEDP);
		}
		if (callbackIGFX->powerOptions & ReportLink)
			callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dDDIBuffer);
	}
	// Apple's own writes of the register must not clear the bit again (i915 also sets another bit of it before DC5/DC6)
	if (chickenDCPR.value.apply && !chickenDCPRRegistered) {
		chickenDCPRRegistered = true;
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dChickenDCPR);
	}
	if (ipc && !ipcRegistered) {
		ipcRegistered = true;
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dDisplayArbiter2);
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPlaneWatermarkA);
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPlaneWatermarkB);
		callbackIGFX->modMMIORegistersWriteSupport.replacerList.add(&dPlaneWatermarkC);
	}
	if (mode < 3 && !gtFloorCap && !rc6Fix && !diagnostics && !displayPolicy && !gating && !sagv && !dmc &&
		!chickenDCPR.active && !rc6Latency.active && !linuxDefaults())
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
	if (linuxIrq) {
		irqForceWake = reinterpret_cast<decltype(irqForceWake)>(patcher.solveSymbol(index, "__ZN16IntelAccelerator13SafeForceWakeEbj", address, size));
		irqLock = IOLockAlloc();
		irqCall = thread_call_allocate(irqWork, this);
		irqTick = thread_call_allocate(irqWork, this);
		KernelPatcher::RouteRequest routes[] {
			{"__ZN17IGInterruptBridge15systemWillSleepEv", bridgeSleep, orgBridgeSleep},
			{"__ZN17IGInterruptBridge19initInterruptBridgeEP22IOGraphicsAccelerator2P9IOService", initBridge, orgInitBridge}
		};
		if (!irqForceWake || !irqLock || !irqCall || !irqTick || !patcher.routeMultiple(index, routes, address, size)) {
			SYSLOG(log, "igfxrpsc=7: no PM interrupts, using the sampled policy of 6");
			patcher.clearError();
			linuxIrq = false;
			irqRoute = "failed";
		} else {
			irqRoute = "installed";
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
	if (self.gating)
		self.reportPowerGating();
	if (self.sagv)
		self.manageSAGV();
	if (self.dmc)
		self.manageDMC();
	if (self.dpst)
		callbackIGFX->modDisplayPowerSaving.activity();
	if (self.chickenDCPR.active) {
		self.checkWorkaround(self.chickenDCPR);
		self.reportWorkaround(self.chickenDCPR);
	}
	if (self.rc6Latency.active)
		self.reportWorkaround(self.rc6Latency);
	if (self.rc6Defaults.active)
		self.reportGTDefaults(self.rc6Defaults);
	if (self.rpsDefaults.active)
		self.reportGTDefaults(self.rpsDefaults);
	if (self.tlbDefaults.active)
		self.reportGTDefaults(self.tlbDefaults);
	if (self.ringTable)
		self.programRingTable();
	if (self.efficient)
		self.readEfficientRatio();
	if (self.ipc)
		self.manageIPC();
	if (self.mode == 0 || !freq || ret != 0)
		return ret;
	unsigned tier = 2;
	if (self.mode >= 3) {
		__atomic_store_n(&self.measurementStarted, true, __ATOMIC_RELEASE);
		tier = self.hardwareBusy(mach_absolute_time());
		// Mode 7 drives the GT itself, the sample above only keeps the AC/thermal policy current
		if (self.linuxIrq && self.irqCall) {
			// In this order, irqWork looks in the opposite one: either it sees the submission or this sees the park
			__atomic_store_n(&self.irqSubmitted, 1, __ATOMIC_SEQ_CST);
			auto ratio = __atomic_load_n(&self.irqRatio, __ATOMIC_ACQUIRE);
			if (__atomic_load_n(&self.irqParked, __ATOMIC_SEQ_CST)) {
				thread_call_enter(self.irqCall);
				// Apple writes this answer, maybe after irqWork wrote its own: it must not be the parked minimum
				if (ratio)
					ratio = __atomic_load_n(&self.irqResume, __ATOMIC_ACQUIRE);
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

namespace {
// Result of one igfxrpsc=3/4/5 sample, published as weg-rps-busy-status in measure-only mode 3
enum BusyResult : uint32_t {
	BusySampled, BusyNoController, BusyGTAsleep, BusyRPMode, BusyImplausible, BusyUnchanged,
	BusyRC6Bound, BusyDownSampled, BusyResultCount
};
[[maybe_unused]] constexpr const char *busyStatus[BusyResultCount] {
	"sampled",
	"counter unavailable: no framebuffer controller or register read hook",
	"counter unavailable: no ForceWake ACK and the GT may be in RC6",
	"counter unavailable: RP_CONTROL not in RP-enabled busy-average mode",
	"counter unavailable: implausible or changing counter values",
	"counter unavailable: counters unchanged since the last sample",
	"busy unavailable: only an RC6 upper bound was observed",
	"sampled from down idle average",
};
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

// The GPU's interrupt handler belongs to the framebuffer: it reads and clears the RP events of bank 2, which
// Apple's accelerator only takes over (IGInterruptBridge) when it cannot register there
bool IGFX::RPSControlPatch::processInterrupt(void *that) {
	auto &self = callbackIGFX->modRPSControlPatch;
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

bool IGFX::RPSControlPatch::initBridge(void *that, void *accelerator, void *service) {
	auto &self = callbackIGFX->modRPSControlPatch;
	const bool result = FunctionCast(initBridge, self.orgInitBridge)(that, accelerator, service);
	if (result)
		__atomic_store_n(&self.irqAccelerator, accelerator, __ATOMIC_RELEASE);
	return result;
}

void IGFX::RPSControlPatch::bridgeSleep(void *that) {
	auto &self = callbackIGFX->modRPSControlPatch;
	IOLockLock(self.irqLock); // irqWork is done with the registers before the GPU goes away
	if (self.lastWake)
		self.irqSleepStamp = __atomic_load_n(self.lastWake, __ATOMIC_RELAXED);
	__atomic_store_n(&self.irqRatio, 0, __ATOMIC_RELEASE);
	self.irqParked = true;
	self.irqSleeps++;
	IOLockUnlock(self.irqLock);
	FunctionCast(bridgeSleep, self.orgBridgeSleep)(that);
}

// Apple's own frequency steps, from the RP interrupts and from its busyness timer
void IGFX::RPSControlPatch::pmHandler(void *that, uint32_t index) {
	auto &self = callbackIGFX->modRPSControlPatch;
	if (!__atomic_load_n(&self.irqRatio, __ATOMIC_ACQUIRE))
		FunctionCast(pmHandler, self.orgPMHandler)(that, index);
}

void IGFX::RPSControlPatch::processAccelKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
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
IOReturn IGFX::RPSControlPatch::waitForStamp(void *that, int32_t index, uint32_t stamp, uint32_t *result) {
	auto &self = callbackIGFX->modRPSControlPatch;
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
void IGFX::RPSControlPatch::eventInterrupt(void *that) {
	auto &self = callbackIGFX->modRPSControlPatch;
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

void IGFX::RPSControlPatch::updateThresholds(void *that, uint32_t index) {
	auto &self = callbackIGFX->modRPSControlPatch;
	if (!self.linuxIrq || !__atomic_load_n(&self.irqRatio, __ATOMIC_ACQUIRE))
		FunctionCast(updateThresholds, self.orgUpdateThresholds)(that, index);
}

void IGFX::RPSControlPatch::irqWork(thread_call_param_t param, thread_call_param_t) {
	auto &self = *static_cast<RPSControlPatch *>(param);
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
	int value = limit ? __atomic_load_n(limit, __ATOMIC_RELAXED) : self.actualMHz();
	const int error = sysctl_handle_int(oid, &value, 0, req);
	if (error || !req->newptr || !limit)
		return error;
	if (value < 0 || value > 5000)
		return EINVAL;
	__atomic_store_n(limit, value, __ATOMIC_RELAXED);
	// Mode 7 has its own request to redo, the other modes ask with every submission
	if (self.linuxIrq && self.irqCall)
		thread_call_enter(self.irqCall);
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
uint32_t IGFX::RPSControlPatch::actualMHz() {
	if (!linuxIrq || !irqLock)
		return 0;
	uint32_t ratio = 0;
	IOLockLock(irqLock);
	auto accelerator = __atomic_load_n(&irqAccelerator, __ATOMIC_ACQUIRE);
	const uint64_t wake = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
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
bool IGFX::RPSControlPatch::gucSubmitted() {
	if (!linuxIrq || irqDead || !irqCall || !__atomic_load_n(&irqRatio, __ATOMIC_ACQUIRE))
		return false;
	// In the order of pmNotify
	__atomic_store_n(&irqSubmitted, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&irqParked, __ATOMIC_SEQ_CST))
		thread_call_enter(irqCall);
	return true;
}

// i915 4.19 gen9_enable_rps(), gen6_rps_busy(), gen6_pm_rps_work() and gen6_rps_idle() in one, under irqLock
void IGFX::RPSControlPatch::irqStep() {
	__atomic_fetch_add(&irqSteps, 1, __ATOMIC_RELAXED);
	auto accelerator = __atomic_load_n(&irqAccelerator, __ATOMIC_ACQUIRE);
	const uint64_t wake = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
	if (!linuxIrq || irqDead || !accelerator || wake == irqSleepStamp || !callbackIGFX->admitted())
		return;
	// A sleep loses the registers: program all of them again
	if (wake != irqWakeSeen) {
		irqWakeSeen = wake;
		irqParked = true;
	}
	auto controller = callbackIGFX->defaultController();
	const auto caps = controller ? readCaps(controller) : 0;
	const uint32_t limit = __atomic_load_n(&policyLimit, __ATOMIC_RELAXED) & ~BatteryPolicy;
	// Without a limit the AC/thermal policy leaves the GT to Apple
	if (!caps || (!limit && irqParked))
		return;

	const uint32_t rp0 = (caps & 0xFF) * GEN9_FREQ_SCALER, rp1 = ((caps >> 8) & 0xFF) * GEN9_FREQ_SCALER,
		rpn = ((caps >> 16) & 0xFF) * GEN9_FREQ_SCALER;
	uint32_t minF = rpn, maxF = limit >= 2 ? rp0 : rpn + (rp0 - rpn) / 2;
	// i915's soft limits
	RPSGovernor::userRange(__atomic_load_n(&userMinMHz, __ATOMIC_RELAXED), __atomic_load_n(&userMaxMHz, __ATOMIC_RELAXED), minF, maxF);
	const uint32_t range = minF << 16 | maxF;
	const uint32_t known = __atomic_load_n(&efficientRatio, __ATOMIC_ACQUIRE);
	const uint32_t eff = RPSGovernor::clamp((known & RatioKnown) ? (known & 0xFF) * GEN9_FREQ_SCALER : rp1, minF, maxF);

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
	const uint64_t flip = __atomic_load_n(&lastFlip, __ATOMIC_ACQUIRE), at = mach_absolute_time();
	irqGovernor.markInteractive(flips && flip && (at < flip || at - flip < flipTime));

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
		publish("weg-rps-irq-down", irqCounts[0]);
		publish("weg-rps-irq-up", irqCounts[1]);
		publish("weg-rps-irq-timeout", irqCounts[2]);
		publish("weg-rps-irq-mhz", __atomic_load_n(&irqRatio, __ATOMIC_RELAXED) * 50 / GEN9_FREQ_SCALER);
		publish("weg-rps-irq-max-mhz", maxF * 50 / GEN9_FREQ_SCALER);
		publish("weg-rps-irq-status", irqDead ? "no interrupts, sampled" : irqParked ? "parked" : "interrupts");
	}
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
				const uint32_t fused = (caps >> 8) & 0xFF, known = __atomic_load_n(&efficientRatio, __ATOMIC_ACQUIRE);
				const uint32_t base = efficient && fused ? fused : RPSGovernorBaseRatio;
				governorRatio = governor.update(now, load, bound, rpn, base, rp0, top,
					efficient && (known & RatioKnown) ? max(known & 0xFFU, rpn) : 0);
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

// Cache a short projection of framebuffer zero's VBL timing outside the PM callback.
void IGFX::RPSControlPatch::observeFrequency(uint32_t value, uint32_t generation) {
#ifdef DEBUG
	if (!frequencyProfile || __atomic_exchange_n(&recordingFrequency, true, __ATOMIC_ACQUIRE))
		return;
	auto now = mach_absolute_time();
	auto wake = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
	uint32_t ratio = value == UINT32_MAX ? 0 : value >> 23;
	unsigned band = ratio ? min(ratio / 3, 31U) : 32;
	if (generation == currentGeneration()) {
		if (previousFrequencyAt && previousFrequencyAt >= wake && now > previousFrequencyAt &&
			frequencyGeneration == generation) {
			uint64_t ns = 0;
			absolutetime_to_nanoseconds(now - previousFrequencyAt, &ns);
			__atomic_fetch_add(&frequencyWindow, ns, __ATOMIC_RELAXED);
			if (band < 32 && band == previousBand && ns <= 250000000)
				__atomic_fetch_add(&frequencyBins[band], ns, __ATOMIC_RELAXED);
		}
		frequencyGeneration = generation;
		previousFrequencyAt = now;
		previousBand = band;
	}
	__atomic_store_n(&recordingFrequency, false, __ATOMIC_RELEASE);
#endif
}

void IGFX::RPSControlPatch::publishFrequency() {
#ifdef DEBUG
	uint64_t bins[32], covered = 0;
	for (unsigned i = 0; i < arrsize(bins); ++i) {
		auto ns = __atomic_load_n(&frequencyBins[i], __ATOMIC_RELAXED);
		covered += ns;
		bins[i] = ns / 1000000;
	}
	diagProperty(igpu, "weg-gt-50mhz-bins-ms", bins, sizeof(bins));
	diagProperty(igpu, "weg-gt-frequency-covered-ms", covered / 1000000, 64);
	diagProperty(igpu, "weg-gt-frequency-window-ms", __atomic_load_n(&frequencyWindow, __ATOMIC_RELAXED) / 1000000, 64);
#endif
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
	if (linuxIrq && !__atomic_load_n(&irqDead, __ATOMIC_RELAXED)) {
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
			publish("weg-rps-irq-route", irqRoute);
			publish("weg-rps-irq-filter-calls", __atomic_load_n(&irqFilterCalls, __ATOMIC_RELAXED));
			publish("weg-rps-irq-steps", __atomic_load_n(&irqSteps, __ATOMIC_RELAXED));
			publish("weg-rps-irq-accelerator", static_cast<uint32_t>(__atomic_load_n(&irqAccelerator, __ATOMIC_RELAXED) != nullptr));
			publish("weg-rps-irq-linux", static_cast<uint32_t>(linuxIrq));
			publish("weg-rps-irq-sleeps", irqSleeps);
			publish("weg-rps-irq-replaced", irqReplaced);
			publish("weg-rps-irq-wait-boosts", __atomic_load_n(&irqWaitBoosts, __ATOMIC_RELAXED));
			publish("weg-rps-irq-late-boosts", __atomic_load_n(&irqLateBoosts, __ATOMIC_RELAXED));
			// As found before the last unmask
			publish("weg-rps-irq-imr", irqIMR);
			publish("weg-rps-irq-ier", irqIER);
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

void IGFX::RPSControlPatch::sampleTelemetry(void *controller) {
#ifdef DEBUG
	// Gen9 mainstream RC6 residency is an uncore register
	uint32_t ticks = callbackIGFX->readRegister32(controller, GEN6_GT_GFX_RC6);
	// 0x138108 lies outside the Gen9 GT ForceWake ranges. Sample it independently
	// of the advisory ACK snapshot and reject ambiguous zero / all-ones baselines.
	if (!ticks)
		ticks = UINT32_MAX;
	// The same registers Linux prints in i915_dmc_info. A display register read can itself end DC6, so a count that
	// rises once per sample may come from the sample and not from idling
	static constexpr uint32_t dcRegisters[6] {0x45504, 0x80030, 0x8002C, 0x8F004, 0x8F074, 0x45520};
	for (unsigned i = 0; i < 6; ++i)
		__atomic_store_n(&dcSample[i], callbackIGFX->readRegister32(controller, dcRegisters[i]), __ATOMIC_RELAXED);
	// CDCLK_CTL: Apple's driver may never read it after boot (weg-power-cdclk-control-raw), so read it here. Nothing is written
	__atomic_store_n(&cdclkSample, callbackIGFX->readRegister32(controller, 0x46000), __ATOMIC_RELAXED);
	// FBC control and status: Apple's driver may never read them either, so weg-power-fbc-* would stay unpublished
	static constexpr uint32_t fbcRegisters[2] {0x43208, 0x43214};
	for (uint32_t reg : fbcRegisters)
		observeDisplayRead(reg, callbackIGFX->readRegister32(controller, reg), callbackIGFX->token());
	// Power wells (HSW_PWR_WELL_CTL1..4): DC5 and DC6 need the display's wells down, so which wells are still up while
	// DC_STATE_EN allows a DC state tells what holds the DMC back
	for (unsigned i = 0; i < 4; ++i)
		__atomic_store_n(&pwSample[i], callbackIGFX->readRegister32(controller, 0x45400 + i * 4), __ATOMIC_RELAXED);
	{
		const uint32_t en = __atomic_load_n(&dcSample[0], __ATOMIC_RELAXED);
		if (en != UINT32_MAX && (en & 3U) && pwSample[0] != UINT32_MAX) {
			for (unsigned i = 0; i < 4; ++i)
				__atomic_store_n(&pwAllowed[i], pwSample[i], __ATOMIC_RELAXED);
			// A pipe, transcoder, DDI or plane that is still enabled keeps the display wells up, so DC6 cannot start
			// UTIL_PIN_CTL: i915 assert_can_enable_dc6 warns when the utility pin is enabled in PWM mode (bit 31 and 27:24 = 1)
			static constexpr uint32_t engineRegisters[6] {0x70008, 0x7F008, 0x6F400, 0x64000, 0x70180, 0x48400};
			for (unsigned i = 0; i < 6; ++i)
				__atomic_store_n(&enginesAllowed[i], callbackIGFX->readRegister32(controller, engineRegisters[i]), __ATOMIC_RELAXED);
		}
	}
	const uint64_t now = mach_absolute_time();
	trackCounter(ticks, now);
	uint64_t uptime = 0, elapsed = 0;
	absolutetime_to_nanoseconds(now, &uptime);
	if (sampleTime && now > sampleTime)
		absolutetime_to_nanoseconds(now - sampleTime, &elapsed);
	uint32_t permille = UINT32_MAX;
	clock_sec_t sec = 0;
	clock_usec_t usec = 0;
	clock_get_calendar_microtime(&sec, &usec);
	// Absolute time may stop across sleep. Discard windows spanning sleep or a clock step.
	uint64_t wall = sec * 1000000000ULL + usec * 1000ULL;
	uint64_t wallElapsed = wall >= sampleWall ? wall - sampleWall : UINT64_MAX;
	uint64_t skew = wallElapsed > elapsed ? wallElapsed - elapsed : elapsed - wallElapsed;
	if (ticks != UINT32_MAX && elapsed && elapsed <= 60000000000ULL && skew < 100000000ULL) {
		// KBL/CFL/CML GT residency has a 32-bit counter with 1.28 us ticks.
		uint64_t resident = static_cast<uint32_t>(ticks - sampleTicks) * 1280ULL;
		// Allow up to 1 ms for MMIO and timestamp acquisition skew.
		if (resident <= elapsed + 1000000)
			permille = static_cast<uint32_t>(min(resident, elapsed) * 1000 / elapsed);
	}
	sampleTicks = ticks;
	sampleTime = ticks == UINT32_MAX ? 0 : now;
	sampleWall = wall;
	postRC6Event(RC6EventTelemetry, permille,
		permille == UINT32_MAX ? 0 : static_cast<uint32_t>(elapsed / 1000000),
		static_cast<uint32_t>(uptime / 1000000000));
#endif
}

// igfxpwr=1024: i915 gen9_enable_rc6 turns coarse power gating on right after RC6. Apple's driver programs RC6
// itself; this adds GEN9_PG_ENABLE only where Apple left it off. It never turns RC6 on: without it the idle
// hysteresis the wells need is not configured. Runs while the driver holds the blitter ForceWake domain.
const char *IGFX::RPSControlPatch::programPowerGating(void *controller) {
	auto &s = *callbackIGFX;
	auto read = [&](uint32_t reg) { return s.modMMIORegistersReadSupport.orgReadRegister32(controller, reg); };
	const uint32_t rc = read(GEN6_RC_CONTROL);
	if (rc == UINT32_MAX)
		return "waiting: RC_CONTROL unreadable";
	if (!(rc & GEN6_RC_CTL_RC6_ENABLE))
		return "not requested: Apple's driver has RC6 off";
	// i915 NEEDS_WaRsDisableCoarsePowerGating is Skylake GT3/GT4 only; Kaby, Coffee and Comet Lake of any GT
	// get coarse power gating, so there is no slice check here
	uint32_t pg = read(GEN9_PG_ENABLE);
	if (pg == UINT32_MAX)
		return "waiting: GEN9_PG_ENABLE unreadable";
	if ((pg & GEN9_PG_ENABLE_BITS) == GEN9_PG_ENABLE_BITS)
		return gatingOurs ? "enabled by WhateverGreen" : "already enabled by Apple's driver";
	if (!read(GEN9_MEDIA_PG_IDLE_HYSTERESIS))
		s.writeRegister32(controller, GEN9_MEDIA_PG_IDLE_HYSTERESIS, GEN9_PG_HYSTERESIS);
	if (!read(GEN9_RENDER_PG_IDLE_HYSTERESIS))
		s.writeRegister32(controller, GEN9_RENDER_PG_IDLE_HYSTERESIS, GEN9_PG_HYSTERESIS);
	s.writeRegister32(controller, GEN9_PG_ENABLE, pg | GEN9_PG_ENABLE_BITS);
	pg = read(GEN9_PG_ENABLE);
	gatingOurs = pg != UINT32_MAX && (pg & GEN9_PG_ENABLE_BITS) == GEN9_PG_ENABLE_BITS;
	if (gatingOurs)
		return "enabled by WhateverGreen";
	// The write was made with the blitter ForceWake domain held and the value stayed: a bit that does not take
	// a write here is not writable on this GPU. (The Comet Lake GT2 9B41 measurement where only the render bit
	// read back was made at 0xA218, the wrong address: it says nothing about 0xA210.) Retrying every 500 ms
	// changes nothing: final until the next power generation or GT reset ("skipped" is final).
	if (pg != UINT32_MAX && (pg & 1))
		return "skipped: the media bit does not take the write, only the render gating Apple's driver set is on";
	return "skipped: GEN9_PG_ENABLE does not take the write";
}

void IGFX::RPSControlPatch::tryPowerGating() {
	// Once per power generation, wake and GT reset; a failed or unready attempt is retried at most every 500 ms
	const uint64_t now = mach_absolute_time();
	const uint64_t key = powerKey(callbackIGFX->token());
	if (key == __atomic_load_n(&gatingKey, __ATOMIC_ACQUIRE) || now < __atomic_load_n(&gatingNext, __ATOMIC_RELAXED))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&gatingBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	auto controller = callbackIGFX->defaultController();
	const auto epoch = callbackIGFX->token();
	uint64_t retry;
	nanoseconds_to_absolutetime(500ULL * 1000 * 1000, &retry);
	__atomic_store_n(&gatingNext, now + retry, __ATOMIC_RELAXED);
	if (controller && callbackIGFX->beginAccess(controller, epoch)) {
		const char *status = programPowerGating(controller);
		callbackIGFX->endAccess();
		__atomic_store_n(&gatingStatus, status, __ATOMIC_RELEASE);
		// "enabled", "already enabled" and "skipped" are final until the next power generation or GT reset;
		// "waiting" and "not requested" (Apple may enable RC6 later) are retried
		if (status[0] == 'e' || status[0] == 'a' || status[0] == 's')
			__atomic_store_n(&gatingKey, key, __ATOMIC_RELEASE);
	}
	__atomic_fetch_and(&gatingBusy, ~1U, __ATOMIC_RELEASE);
}

// Logged from the PM notification, which runs on an ordinary thread, not from the ForceWake path
void IGFX::RPSControlPatch::reportPowerGating() {
	auto status = __atomic_load_n(&gatingStatus, __ATOMIC_ACQUIRE);
	if (status && status != gatingLogged) {
		gatingLogged = status;
		SYSLOG(log, "power gating: %s", status);
		publish("weg-power-gating-status", status);
	}
}

// igfxpwr=32768 and 65536: i915 intel_display_gen9_init_clock_gating() and cfl_init_clock_gating() set these bits once at
// every boot and resume (see powerKey). The display can also lose its registers while it is off and the system stays
// awake, hence the check every 10 s. No logging here: this also runs in the ForceWake path.
void IGFX::RPSControlPatch::checkWorkaround(Workaround &wa) {
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = powerKey(epoch);
	if (!wa.value.due(now, key))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&wa.busy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	auto &read = callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32;
	auto controller = callbackIGFX->defaultController();
	if (controller && read && callbackIGFX->modMMIORegistersWriteSupport.orgWriteRegister32 &&
		callbackIGFX->beginAccess(controller, epoch)) {
		const bool changed = wa.value.run(now, key, workaroundRetry, workaroundRecheck,
			[&](uint32_t reg) { return read(controller, reg); },
			[&](uint32_t reg, uint32_t value) { callbackIGFX->writeRegister32(controller, reg, value); });
		callbackIGFX->endAccess();
		if (changed)
			__atomic_fetch_add(&wa.reports, 1U, __ATOMIC_RELAXED);
	}
	__atomic_store_n(&wa.busy, 0U, __ATOMIC_RELEASE);
}

// Logged from the PM notification, which runs on an ordinary thread
void IGFX::RPSControlPatch::reportWorkaround(Workaround &wa) {
	if (__atomic_load_n(&wa.reports, __ATOMIC_RELAXED) == __atomic_load_n(&wa.reported, __ATOMIC_RELAXED))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&wa.busy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	__atomic_store_n(&wa.reported, __atomic_load_n(&wa.reports, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
	const uint32_t state = wa.value.state, before = wa.value.before, after = wa.value.after, writes = wa.value.writes;
	__atomic_store_n(&wa.busy, 0U, __ATOMIC_RELEASE);
	static const char * const text[] {
		"not read yet", "waiting: the register is unreadable", "already set by Apple's driver or the firmware",
		"not set, reported only", "set by WhateverGreen", "skipped: the register does not take the write"
	};
	// A bit that something keeps clearing would otherwise fill the log
	if (wa.logged < 16) {
		++wa.logged;
		SYSLOG(log, "%s: %s (0x%x: 0x%x -> 0x%x, %u writes)", wa.name, text[state], wa.value.reg, before, after, writes);
	}
	publish(wa.property, text[state]);
}

// Passes Apple's write of GEN8_CHICKEN_DCPR_1 through with MASK_WAKEMEM set
void IGFX::RPSControlPatch::keepChickenDCPR(void *controller, uint32_t address, uint32_t value) {
	callbackIGFX->writeRegister32(controller, address, value | callbackIGFX->modRPSControlPatch.chickenDCPR.value.bit);
}

// i915 gen9_rc6_enable(), gen9_rps_enable() and gtt_write_workarounds() program these registers at every boot and resume,
// the last one also after a GT reset. Runs while the driver holds the blitter ForceWake domain, at once after a wake or
// reset and then every 10 s, because Apple's driver may program its own values again. No logging here (see checkWorkaround).
void IGFX::RPSControlPatch::checkGTDefaults() {
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = powerKey(epoch);
	const bool rc6Due = rc6Defaults.active && rc6Defaults.set.due(now, key);
	const bool rpsDue = rpsDefaults.active && rpsDefaults.set.due(now, key);
	const bool tlbDue = tlbDefaults.active && tlbDefaults.set.due(now, key);
	if (!rc6Due && !rpsDue && !tlbDue)
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&gtDefaultsBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	auto &org = callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32;
	auto controller = callbackIGFX->defaultController();
	if (controller && org && callbackIGFX->modMMIORegistersWriteSupport.orgWriteRegister32 &&
		callbackIGFX->beginAccess(controller, epoch)) {
		auto read = [&](uint32_t reg) { return org(controller, reg); };
		auto write = [&](uint32_t reg, uint32_t value) { callbackIGFX->writeRegister32(controller, reg, value); };
		auto run = [&](GTDefaults &group, bool ready) {
			if (group.set.run(now, key, workaroundRetry, workaroundRecheck, ready, read, write))
				__atomic_fetch_add(&group.reports, 1U, __ATOMIC_RELAXED);
		};
		if (rc6Due) {
			const uint32_t rc = read(GEN6_RC_CONTROL);
			const bool ready = rc != UINT32_MAX && (rc & GEN6_RC_CTL_RC6_ENABLE) && (rc & (GEN6_RC_CTL_EI_MODE | GEN7_RC_CTL_TO_MODE));
			if (ready) {
				// The threshold means something else in timeout mode: 37500 would keep the GT out of RC6 for 48 ms after
				// all work. Apple's driver chose the mode, so its threshold stays then
				const bool intervals = !(rc & GEN7_RC_CTL_TO_MODE);
				rc6CountMode = intervals ? 1 : 2;
				if (intervals)
					rc6Defaults.set.entries[RC6ThresholdEntry].use = true;
				else
					rc6Defaults.set.withdraw(RC6ThresholdEntry, read, write);
			}
			run(rc6Defaults, ready);
		}
		if (rpsDue) {
			const uint32_t rp1 = (readCaps(controller) >> 8) & 0xFF;
			rpsDefaults.set.entries[0].value = I915::gen9Frequency(rp1);
			run(rpsDefaults, rp1 != 0);
		}
		if (tlbDue)
			run(tlbDefaults, true);
		callbackIGFX->endAccess();
	}
	__atomic_store_n(&gtDefaultsBusy, 0U, __ATOMIC_RELEASE);
}

// Logged from the PM notification, which runs on an ordinary thread
void IGFX::RPSControlPatch::reportGTDefaults(GTDefaults &group) {
	if (__atomic_load_n(&group.reports, __ATOMIC_RELAXED) == __atomic_load_n(&group.reported, __ATOMIC_RELAXED))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&gtDefaultsBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	__atomic_store_n(&group.reported, __atomic_load_n(&group.reports, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
	RegisterSet::Entry entries[RegisterSet::MaxEntries] {};
	const unsigned count = group.set.count;
	for (unsigned i = 0; i < count; ++i)
		entries[i] = group.set.entries[i];
	const uint32_t state = group.set.state, writes = group.set.writes, countMode = rc6CountMode;
	// Something that keeps changing the values back would otherwise fill the log
	const bool print = group.logged < 16;
	if (print)
		++group.logged;
	__atomic_store_n(&gtDefaultsBusy, 0U, __ATOMIC_RELEASE);
	static const char * const text[] {
		"not read yet", "waiting: unreadable, or Apple's driver has RC6 off", "already as in i915",
		"not as in i915, reported only", "set by WhateverGreen", "skipped: a register does not take the write"
	};
	if (print) {
		SYSLOG(log, "%s: %s (%u writes)", group.name, text[state], writes);
		if (state >= RegisterSet::AlreadySet) {
			for (unsigned i = 0; i < count; ++i) {
				if (entries[i].use)
					SYSLOG(log, "%s: 0x%x: 0x%x -> 0x%x (i915: 0x%x)", group.name, entries[i].reg, entries[i].before, entries[i].after, entries[i].value);
			}
			if (&group == &rc6Defaults && countMode == 2)
				SYSLOG(log, "%s: Apple's driver uses the RC6 timeout mode, its threshold is left alone", group.name);
		}
	}
	publish(group.property, text[state]);
}

// i915 gen6_update_ring_freq(): one pcode write for every GT ratio from RP0 down to RPn. Runs from the PM notification, a
// few ratios at a time. A ratio the pcode rejects is skipped, as in i915, which does not look at the result.
void IGFX::RPSControlPatch::programRingTable() {
	if (__atomic_load_n(&ringFailed, __ATOMIC_RELAXED))
		return;
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = powerKey(epoch);
	if (__atomic_load_n(&ringKey, __ATOMIC_ACQUIRE) == key &&
		(__atomic_load_n(&ringDone, __ATOMIC_ACQUIRE) || now < __atomic_load_n(&ringNext, __ATOMIC_RELAXED)))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&ringBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	uint64_t soon, later;
	nanoseconds_to_absolutetime(50ULL * 1000 * 1000, &soon);
	nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &later);
	auto controller = callbackIGFX->defaultController();
	if (controller && callbackIGFX->beginAccess(controller, epoch)) {
		if (ringKey != key) {
			ringRatio = ringRejected = ringTimeouts = 0;
			__atomic_store_n(&ringDone, 0U, __ATOMIC_RELEASE);
			__atomic_store_n(&ringKey, key, __ATOMIC_RELEASE);
		}
		const uint32_t caps = readCaps(controller), rp0 = caps & 0xFF, rpn = (caps >> 16) & 0xFF;
		const char *status = nullptr;
		uint64_t wait = 0;
		// The table entry of the highest ratio before and after, for the log: the ring ratio is in bits 15:8
		auto entry = [&]() {
			uint32_t data = rp0;
			return pcodeRequest(controller, PcodeReadRingTable, data)[0] == 'o' ? (data >> 8) & 0xFF : UINT32_MAX;
		};
		if (!caps) {
			wait = later;
		} else if (rp0 <= rpn) {
			status = "not needed: the GT has one frequency"; // i915 leaves the table alone as well
		} else {
			if (!ringRatio) {
				ringRatio = rp0;
				ringBefore = entry();
			}
			for (unsigned n = 0; n < 4 && ringRatio >= rpn && !status && !wait; ++n) {
				uint32_t data = I915::ringRequest(ringRatio);
				const char *result = pcodeRequest(controller, PcodeWriteRingTable, data);
				if (result[0] == 'b') {
					wait = soon; // Apple's driver uses the mailbox: the same ratio again
				} else if (result[0] == 'u') {
					__atomic_store_n(&ringFailed, true, __ATOMIC_RELAXED);
					status = "not supported by the pcode";
				} else if (result[0] == 't') {
					if (++ringTimeouts >= 3)
						status = "gave up: the pcode does not answer";
					wait = later;
				} else {
					if (result[0] == 'r')
						++ringRejected;
					--ringRatio;
				}
			}
			if (!status && ringRatio < rpn)
				status = ringRejected > rp0 - rpn ? "rejected by the pcode" : "set by WhateverGreen";
		}
		if (status) {
			if (ringLogged < 16) {
				++ringLogged;
				const uint32_t after = rp0 > rpn && !ringFailed ? entry() : UINT32_MAX;
				SYSLOG(log, "ring frequency table: %s (GT %u to %u MHz, %u ratios rejected; ring at %u MHz: %d -> %d MHz)", status,
					rpn * 50, rp0 * 50, ringRejected, rp0 * 50, ringBefore == UINT32_MAX ? -1 : static_cast<int>(ringBefore * 100),
					after == UINT32_MAX ? -1 : static_cast<int>(after * 100));
			}
			publish("weg-ring-frequency-table", status);
			__atomic_store_n(&ringDone, 1U, __ATOMIC_RELEASE);
		}
		__atomic_store_n(&ringNext, wait ? now + wait : 0, __ATOMIC_RELAXED);
		callbackIGFX->endAccess();
	}
	__atomic_store_n(&ringBusy, 0U, __ATOMIC_RELEASE);
}

// i915 gen6_rps_init(): HSW_PCODE_DYNAMIC_DUTY_CYCLE_CONTROL answers the efficient ratio (50 MHz units) in bits 15:8. The
// value belongs to the chip, so one answer is enough
void IGFX::RPSControlPatch::readEfficientRatio() {
	const uint64_t now = mach_absolute_time();
	if (__atomic_load_n(&efficientRatio, __ATOMIC_ACQUIRE) || now < __atomic_load_n(&efficientNext, __ATOMIC_RELAXED))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&efficientBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	uint64_t retry;
	nanoseconds_to_absolutetime(100ULL * 1000 * 1000, &retry);
	__atomic_store_n(&efficientNext, now + retry, __ATOMIC_RELAXED);
	auto controller = callbackIGFX->defaultController();
	const auto epoch = callbackIGFX->token();
	if (!__atomic_load_n(&efficientRatio, __ATOMIC_ACQUIRE) && controller && callbackIGFX->beginAccess(controller, epoch)) {
		uint32_t data = 0;
		const char *result = pcodeRequest(controller, PcodeEfficientRatio, data);
		const uint32_t rp1 = (readCaps(controller) >> 8) & 0xFF;
		if (result[0] == 'o') {
			const uint32_t ratio = (data >> 8) & 0xFF;
			SYSLOG(log, "efficient frequency: %u MHz from the pcode, the fused RP1 is %u MHz", ratio * 50, rp1 * 50);
			publish("weg-rps-efficient-mhz", ratio * 50);
			__atomic_store_n(&efficientRatio, RatioKnown | ratio, __ATOMIC_RELEASE);
		} else if (result[0] == 'u' || result[0] == 'r' || (result[0] == 't' && ++efficientTimeouts >= 3)) {
			SYSLOG(log, "efficient frequency: no answer of the pcode (%s), using the fused RP1 of %u MHz", result, rp1 * 50);
			__atomic_store_n(&efficientRatio, static_cast<uint32_t>(RatioFailed), __ATOMIC_RELEASE);
		}
		callbackIGFX->endAccess();
	}
	__atomic_store_n(&efficientBusy, 0U, __ATOMIC_RELEASE);
}

// i915 skl_dram_get_channels_info(). The memory does not change while the system runs, not even over a sleep.
// Returns 0 while the registers are unreadable, 1 for symmetric channels, 2 otherwise
uint32_t IGFX::RPSControlPatch::memoryChannels(void *controller) {
	uint32_t known = __atomic_load_n(&ipcMemory, __ATOMIC_ACQUIRE);
	if (!known) {
		const uint32_t channel0 = callbackIGFX->nativeReadRegister32(controller, MemoryChannel0);
		const uint32_t channel1 = callbackIGFX->nativeReadRegister32(controller, MemoryChannel1);
		if (channel0 != UINT32_MAX && channel1 != UINT32_MAX && (channel0 || channel1)) {
			known = I915::symmetricMemory(channel0, channel1) ? 1 : 2;
			__atomic_store_n(&ipcMemory, known, __ATOMIC_RELEASE);
		}
	}
	return known;
}

// Display WA #1141: with IPC every watermark must tolerate 4 us more. Apple's driver computes its watermarks from the
// memory latency it reads from the pcode, so it gets the higher value there. Without equal memory channels IPC stays off
// and nothing is changed.
uint32_t IGFX::RPSControlPatch::filterPcodeData(void *controller, uint32_t value) {
	const uint32_t request = __atomic_load_n(&latencyRequest, __ATOMIC_ACQUIRE);
	if (!ipc || !request || value == UINT32_MAX || memoryChannels(controller) != 1)
		return value;
	// The answer counts once the pcode is done and reports no error
	const uint32_t mailbox = callbackIGFX->nativeReadRegister32(controller, PcodeMailbox);
	if (mailbox & ((1U << 31) | 0xFF))
		return value;
	const bool first = request == 1;
	if (first)
		__atomic_store_n(&latencyZeroStart, (value & 0xFF) ? 0U : 1U, __ATOMIC_RELEASE);
	const uint32_t raised = I915::raiseLatency(value, first, __atomic_load_n(&latencyZeroStart, __ATOMIC_ACQUIRE));
	__atomic_fetch_or(&latencyRaised, request, __ATOMIC_ACQ_REL);
	return raised;
}

// Level 0 of the first plane, which every enabled plane has: the framebuffer programs the pipe with its own watermarks
void IGFX::RPSControlPatch::observeWatermark(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch;
	callbackIGFX->writeRegister32(controller, address, value);
	if ((value & (1U << 31)) && __atomic_load_n(&self.latencyRaised, __ATOMIC_ACQUIRE) == 3)
		__atomic_fetch_or(&self.ipcPipes, 1U << ((address - PlaneWatermarkA) / 0x1000), __ATOMIC_ACQ_REL);
}

// Passes Apple's write of DISP_ARB_CTL2 through with the IPC bit WhateverGreen decided on
void IGFX::RPSControlPatch::keepIPC(void *controller, uint32_t address, uint32_t value) {
	const uint32_t want = __atomic_load_n(&callbackIGFX->modRPSControlPatch.ipcWant, __ATOMIC_ACQUIRE);
	if (want == 1)
		value |= DisplayArbiter2IPC;
	else if (want == 2)
		value &= ~DisplayArbiter2IPC;
	callbackIGFX->writeRegister32(controller, address, value);
}

// The pipe the eDP transcoder is fed from, TRANS_DDI_FUNC_CTL_EDP bits 14:12: 0 and 4 pipe A, 5 pipe B, 6 pipe C.
// 3 if it cannot be told
static unsigned edpTranscoderPipe(uint32_t func) {
	const uint32_t input = (func >> 12) & 7;
	return func == UINT32_MAX ? 3 : (input == 0 || input == 4 ? 0 : (input == 5 ? 1 : (input == 6 ? 2 : 3)));
}

// i915 skl_watermark_ipc_init() and skl_watermark_ipc_update(). Runs from the PM notification: once a second while it
// waits for Apple's watermarks, at once after a wake or GT reset and then every 10 s, as the display can lose the register.
void IGFX::RPSControlPatch::manageIPC() {
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = powerKey(epoch);
	if (now < __atomic_load_n(&ipcNext, __ATOMIC_RELAXED) && key == __atomic_load_n(&ipcKey, __ATOMIC_ACQUIRE))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&ipcBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	auto controller = callbackIGFX->defaultController();
	const char *status = nullptr;
	static const char * const on = "on, set by WhateverGreen", * const refused = "skipped: DISP_ARB_CTL2 does not take the write";
	bool settled = false;
	if (controller && callbackIGFX->beginAccess(controller, epoch)) {
		if (key != ipcKey) {
			ipcFailed = false;
			__atomic_store_n(&ipcKey, key, __ATOMIC_RELEASE);
		}
		const uint32_t memory = memoryChannels(controller);
		const uint32_t arbiter = callbackIGFX->readRegister32(controller, DisplayArbiter2);
		if (!memory || arbiter == UINT32_MAX) {
			status = "waiting: the memory configuration or DISP_ARB_CTL2 is unreadable";
		} else if (memory == 2) {
			__atomic_store_n(&ipcWant, 2U, __ATOMIC_RELEASE);
			settled = true;
			if (arbiter & DisplayArbiter2IPC) {
				callbackIGFX->writeRegister32(controller, DisplayArbiter2, arbiter & ~DisplayArbiter2IPC);
				ipcOurs = true;
			}
			status = ipcOurs ? "off: Apple's driver had it on, but the memory channels are not equal" : "off: the memory channels are not equal, as in i915";
		} else if (arbiter & DisplayArbiter2IPC) {
			settled = true;
			status = ipcOurs ? on : "on, set by Apple's driver or the firmware";
		} else if (ipcFailed) {
			settled = true;
			status = refused;
		} else if (__atomic_load_n(&latencyRaised, __ATOMIC_ACQUIRE) != 3) {
			status = "waiting: Apple's driver has not read the memory latency from the pcode";
		} else {
			// Every pipe that is on needs watermarks written after the higher latency was read. One the firmware left on
			// still has the firmware's
			static const uint32_t pipeConf[] {PipeConfA, PipeConfB, PipeConfC, PipeConfEDP};
			const uint32_t ready = __atomic_load_n(&ipcPipes, __ATOMIC_ACQUIRE);
			bool safe = true;
			for (unsigned i = 0; i < 4 && safe; ++i) {
				const uint32_t conf = callbackIGFX->readRegister32(controller, pipeConf[i]);
				if (conf == UINT32_MAX) {
					safe = false;
				} else if (conf & (1U << 31)) {
					const unsigned pipe = i < 3 ? i : edpTranscoderPipe(callbackIGFX->readRegister32(controller, 0x6F400));
					safe = pipe < 3 && (ready & (1U << pipe));
				}
			}
			if (!safe) {
				status = "waiting: Apple's driver has not written watermarks for the active pipes";
			} else {
				__atomic_store_n(&ipcWant, 1U, __ATOMIC_RELEASE);
				callbackIGFX->writeRegister32(controller, DisplayArbiter2, arbiter | DisplayArbiter2IPC);
				const uint32_t after = callbackIGFX->readRegister32(controller, DisplayArbiter2);
				settled = true;
				ipcOurs = after != UINT32_MAX && (after & DisplayArbiter2IPC);
				ipcFailed = !ipcOurs;
				status = ipcOurs ? on : refused;
			}
		}
		callbackIGFX->endAccess();
	}
	uint64_t wait;
	nanoseconds_to_absolutetime((settled ? 10ULL : 1ULL) * 1000 * 1000 * 1000, &wait);
	__atomic_store_n(&ipcNext, now + wait, __ATOMIC_RELAXED);
	if (status && status != ipcLogged) {
		ipcLogged = status;
		SYSLOG(log, "IPC: %s (memory channels 0x%x and 0x%x)", status, callbackIGFX->readRegister32(controller, MemoryChannel0),
			callbackIGFX->readRegister32(controller, MemoryChannel1));
		publish("weg-ipc-state", status);
	}
	__atomic_store_n(&ipcBusy, 0U, __ATOMIC_RELEASE);
}

// igfxpwr=16: the framebuffer enables PSR1/PSR2 with bit 31 of EDP_PSR_CTL/EDP_PSR2_CTL. Clearing it keeps
// the rest of the configuration the driver wrote, so the link stays as the driver set it up; PSR is never
// entered. Writes that disable PSR go through unchanged.
void IGFX::RPSControlPatch::filterPSR(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch;
	// igfxpwr=512: record what Apple's framebuffer asked for. This is the precondition of any PSR work:
	// if it never enables PSR on this panel, turning PSR on needs a complete bring-up (sink config over AUX).
	if (value & (1U << 31)) {
		const uint32_t bit = address == PSR2Control ? 2U : 1U;
		if ((callbackIGFX->powerOptions & ReportPSR) && !(__atomic_fetch_or(&self.psrSeen, bit, __ATOMIC_ACQ_REL) & bit)) {
			SYSLOG(log, "the framebuffer enables PSR%u (control 0x%x)", bit, value);
			self.publish(bit == 1 ? "weg-psr1-apple-enable" : "weg-psr2-apple-enable", value);
			self.publish("weg-psr-report", "the framebuffer enables PSR");
		}
	}
	// Without igfxpwr=16 the write goes through unchanged
	if (callbackIGFX->powerOptions & DisablePSR)
		value &= ~(1U << 31);
	callbackIGFX->writeRegister32(controller, address, value);
}

// igfxpwr=2048: i915 enables SAGV only while the watermarks tolerate its block time (skl_watermark.c: a single
// pipe, every plane able to enable watermarks for latencies >= the SAGV block time, no interlace), otherwise
// the display engine underruns or the system hangs. WhateverGreen cannot know Apple's watermarks, so this only
// reports what the framebuffer asks the pcode for and passes every write through unchanged.
void IGFX::RPSControlPatch::observePcode(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch;
	// WhateverGreen's own requests do not come through here
	if (address == PcodeMailbox && (value & (1U << 31))) {
		const uint32_t command = value & 0xFF;
		if (command < 64)
			__atomic_fetch_or(&self.pcodeSeen, 1ULL << command, __ATOMIC_RELAXED);
		// GEN9_PCODE_READ_MEM_LATENCY: the data asks for the levels 0 to 3 (0) or 4 to 7 (1)
		const uint32_t set = __atomic_load_n(&self.pcodeData, __ATOMIC_RELAXED);
		__atomic_store_n(&self.latencyRequest, command == PcodeReadMemLatency && set < 2 ? set + 1 : 0U, __ATOMIC_RELEASE);
		if (command == 0x22) {
			const uint32_t data = __atomic_load_n(&self.pcodeData, __ATOMIC_RELAXED);
			if (__atomic_fetch_add(&self.dc6Mailbox[data == 0 ? 0 : (data == 1 ? 1 : 2)], 1U, __ATOMIC_RELAXED) == 0)
				SYSLOG(log, "the framebuffer writes pcode command 0x22 with data 0x%x", data);
		}
	}
	if (address == PcodeData) {
		__atomic_store_n(&self.pcodeData, value, __ATOMIC_RELAXED);
	} else if (address == PcodeMailbox && (value & (1U << 31)) && (value & 0xFF) == 0x21) { // GEN6_PCODE_READY | GEN9_PCODE_SAGV_CONTROL
		const uint32_t data = __atomic_load_n(&self.pcodeData, __ATOMIC_RELAXED);
		// The framebuffer controls SAGV itself (it knows its watermarks): leave it alone from now on
		if (self.sagv && (callbackIGFX->powerOptions & ForceSAGV)) {
			// igfxpwr=16384: keep managing SAGV. Take the framebuffer's request as the current state; the next
			// evaluation (within a second) puts SAGV back where i915 would have it
			if (data == 3 || data == 0)
				__atomic_store_n(&self.sagvState, data == 3 ? 1U : 2U, __ATOMIC_RELEASE);
			if (!(__atomic_fetch_or(&self.sagvSeen, 8U, __ATOMIC_ACQ_REL) & 8U))
				SYSLOG(log, "SAGV: the framebuffer writes SAGV itself (data 0x%x), WhateverGreen keeps managing it (igfxpwr=16384)", data);
		} else if (self.sagv && !__atomic_exchange_n(&self.sagvStandDown, 1U, __ATOMIC_ACQ_REL)) {
			SYSLOG(log, "SAGV: the framebuffer controls SAGV itself (data 0x%x), WhateverGreen leaves it alone", data);
			self.publish("weg-sagv-state", "left alone: the framebuffer controls SAGV itself");
		}
		// Report each distinct request once: bit 0 = enable (3), bit 1 = disable (0), bit 2 = anything else
		const uint32_t bit = data == 3 ? 1U : (data == 0 ? 2U : 4U);
		if ((callbackIGFX->powerOptions & ReportSAGV) && !(__atomic_fetch_or(&self.sagvSeen, bit, __ATOMIC_ACQ_REL) & bit)) {
			const char *what = bit == 1 ? "enables SAGV" : (bit == 2 ? "requests SAGV disabled" : "writes an unknown SAGV value");
			SYSLOG(log, "the framebuffer %s (pcode mailbox 0x%x, data 0x%x)", what, value, data);
			self.publish("weg-sagv-report", what);
		}
	}
	// A request of WhateverGreen that is running takes some 10 us, at most 2 ms unless its thread is interrupted
	unsigned waits = 0;
	self.pcode.apple(address == PcodeMailbox, [] { return mach_absolute_time(); },
		[&] { IODelay(10); return ++waits < 2000; },
		[&] { callbackIGFX->writeRegister32(controller, address, value); });
}

// Only changes are published; the string literals make the pointer comparison enough
void IGFX::RPSControlPatch::setSAGVStatus(const char *status) {
	if (status != sagvPublished) {
		sagvPublished = status;
		publish("weg-sagv-state", status);
	}
}

// One pcode request, as i915 snb_pcode_read() and snb_pcode_write(): the input goes to DATA0 and the answer comes back
// there. The mailbox must be idle (bit 31 clear) before and answers by clearing bit 31 and putting the error code into
// bits 7:0. Returns "busy" (nothing was sent), "timeout", "unsupported", "rejected" or "ok".
const char *IGFX::RPSControlPatch::pcodeRequest(void *controller, uint32_t command, uint32_t &data, bool native) {
	auto &s = *callbackIGFX;
	auto read = [&](uint32_t reg) { return native ? s.nativeReadRegister32(controller, reg) : s.readRegister32(controller, reg); };
	// The framebuffer used the mailbox a moment ago (CDCLK changes use it): try again later. In the middle of its modeset
	// (native) the request cannot wait that long, and its earlier requests on this thread are complete
	uint64_t quiet, stale;
	nanoseconds_to_absolutetime((native ? 1ULL : 20ULL) * 1000 * 1000, &quiet);
	nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &stale);
	if (!pcode.begin([] { return mach_absolute_time(); }, quiet, stale))
		return "busy";
	const char *result = "busy";
	const uint32_t idleMailbox = read(PcodeMailbox);
	if (idleMailbox != UINT32_MAX && !(idleMailbox & (1U << 31))) {
		result = "timeout";
		s.writeRegister32(controller, PcodeData, data);
		s.writeRegister32(controller, PcodeData1, 0);
		s.writeRegister32(controller, PcodeMailbox, (1U << 31) | command);
		for (unsigned i = 0; i < 200; ++i) {
			const uint32_t mailbox = read(PcodeMailbox);
			if (mailbox != UINT32_MAX && !(mailbox & (1U << 31))) {
				const uint32_t error = mailbox & 0xFF;
				// GEN6_PCODE_ILLEGAL_CMD: i915 maps only this one to -ENXIO, "no SAGV found on system"; the others
				// (timeout, illegal data, locked, ...) say something about this request, not about the pcode
				result = !error ? "ok" : (error == 1 ? "unsupported" : "rejected");
				if (!error)
					data = read(PcodeData);
				break;
			}
			IODelay(10);
		}
	}
	pcode.end();
	return result;
}

// i915 skl_sagv_enable(): pcode write 0x21 = 3, no wait for the effect. skl_sagv_disable(): the same command
// with 0, repeated for at least 1 ms until the answer has GEN9_SAGV_IS_DISABLED (bit 0) set.
const char *IGFX::RPSControlPatch::pcodeSAGV(void *controller, bool enable, bool native) {
	const char *result = "busy";
	// Inside Apple's modeset there is no later attempt: wait up to 10 ms for the mailbox
	unsigned waits = native ? 100 : 0;
	for (unsigned attempt = 0; attempt < (enable ? 1U : 8U);) {
		uint32_t data = enable ? 3U : 0U;
		result = pcodeRequest(controller, 0x21, data, native);
		if (result[0] == 'b' && waits) {
			--waits;
			IODelay(100);
			continue;
		}
		if (result[0] != 'o' || enable || (data & 1)) // GEN9_SAGV_IS_DISABLED
			return result;
		result = "not disabled";
		++attempt;
		IODelay(150);
	}
	return result;
}

// Called with sagvBusy held
void IGFX::RPSControlPatch::checkSAGVKey(uint64_t key) {
	if (key == sagvKey)
		return;
	__atomic_store_n(&sagvState, 0U, __ATOMIC_RELEASE); // the pcode forgets the setting over sleep and GT resets
	wmLatencyValid = false;
	__atomic_store_n(&sagvKey, key, __ATOMIC_RELEASE);
}

// i915 intel_sagv_pre_plane_update(): SAGV goes off before the display needs it off. The framebuffer enables a pipe with
// bit 31 of PIPECONF (bits 22:21 interlace); the write goes out once SAGV is off. manageSAGV() turns SAGV on again when
// the new configuration allows it.
void IGFX::RPSControlPatch::filterPipeConf(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch;
	if (self.sagv && (value & (1U << 31))) {
		const uint32_t current = callbackIGFX->nativeReadRegister32(controller, address);
		if (current == UINT32_MAX || !(current & (1U << 31)) || ((value & ~current) & (3U << 21)))
			self.prepareSAGV(controller);
	}
	callbackIGFX->writeRegister32(controller, address, value);
}

void IGFX::RPSControlPatch::prepareSAGV(void *controller) {
	if (__atomic_load_n(&sagvStandDown, __ATOMIC_ACQUIRE))
		return;
	// Planes and watermarks follow the pipe: no enable for the next second. Set before the lock is taken, so a
	// manageSAGV() that is running either sees it or is waited for here
	uint64_t settle;
	nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &settle);
	__atomic_store_n(&sagvHold, mach_absolute_time() + settle, __ATOMIC_SEQ_CST);
	uint32_t idle = 0;
	for (unsigned waits = 0; !__atomic_compare_exchange_n(&sagvBusy, &idle, 1U, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED); idle = 0) {
		if (++waits > 2000) {
			__atomic_store_n(&sagvNext, 0ULL, __ATOMIC_RELAXED);
			SYSLOG(log, "SAGV: not turned off before a pipe is enabled (busy), will retry");
			return;
		}
		IODelay(10);
	}
	checkSAGVKey(powerKey(callbackIGFX->token()));
	if (__atomic_load_n(&sagvState, __ATOMIC_ACQUIRE) != 2) {
		const char *result = pcodeSAGV(controller, false, true);
		if (result[0] == 'o') {
			__atomic_store_n(&sagvState, 2U, __ATOMIC_RELEASE);
			setSAGVStatus("disabled while the display is being configured");
		} else if (result[0] == 'u') {
			__atomic_store_n(&sagvStandDown, 1U, __ATOMIC_RELEASE);
			SYSLOG(log, "SAGV: the pcode has no SAGV control, WhateverGreen leaves it alone");
			setSAGVStatus("not controllable: the pcode has no SAGV control");
		} else {
			__atomic_store_n(&sagvState, 0U, __ATOMIC_RELEASE);
			SYSLOG(log, "SAGV: not turned off before a pipe is enabled (%s), will retry", result);
		}
	}
	__atomic_store_n(&sagvNext, 0ULL, __ATOMIC_RELAXED);
	__atomic_store_n(&sagvBusy, 0U, __ATOMIC_RELEASE);
}

// i915 skl_crtc_can_enable_sagv() for Gen9: take the highest watermark level that every enabled plane of the pipe
// (three planes and the cursor) has enabled; SAGV is possible only if the memory latency of that level is at least
// the SAGV block time (30 us). The levels are the ones Apple's driver programmed (PLANE_WM, CUR_WM bit 31), the
// latencies come from the pcode (GEN9_PCODE_READ_MEM_LATENCY, 1 us units). i915's latency adjustments only raise
// the values, so leaving them out can only refuse SAGV, never allow it wrongly.
IGFX::RPSControlPatch::WmCheck IGFX::RPSControlPatch::sagvWatermarks(void *controller, unsigned pipe, unsigned &level, unsigned &latency) {
	if (!wmLatencyValid) {
		for (uint32_t set = 0; set < 2; ++set) {
			uint32_t val = set; // data0: 0 for levels 0-3, 1 for levels 4-7
			if (pcodeRequest(controller, PcodeReadMemLatency, val)[0] != 'o')
				return WmUnknown;
			for (unsigned i = 0; i < 4; ++i)
				wmLatency[set * 4 + i] = (val >> (8 * i)) & 0xFF;
		}
		wmLatencyValid = true;
	}
	// PLANE_WM(pipe, plane, level) 0x70240 + 0x1000 * pipe + 0x100 * plane + 4 * level, CUR_WM(pipe, level) 0x70140 + ...
	static const uint32_t base[] {0x70240, 0x70340, 0x70440, 0x70140};
	unsigned common = UINT_MAX;
	for (auto b : base) {
		unsigned top = 0;
		bool enabled = false;
		for (unsigned l = 0; l < 8; ++l) {
			const uint32_t wm = callbackIGFX->readRegister32(controller, b + 0x1000 * pipe + 4 * l);
			if (wm == UINT32_MAX)
				return WmUnknown;
			if (wm & (1U << 31)) {
				if (l == 0)
					enabled = true;
				top = l;
			}
		}
		if (enabled && top < common)
			common = top;
	}
	if (common == UINT_MAX) // no enabled plane: nothing to judge by
		return WmUnknown;
	level = common;
	latency = wmLatency[common];
	return latency >= SagvBlockTimeUs ? WmAllow : WmDeny;
}

// i915 enables SAGV while the watermarks tolerate its block time: at most one pipe, no interlace and the watermark
// check of sagvWatermarks(). Runs from the PM notification, not from the ForceWake path, at most once per second and at
// once after a wake or GT reset. prepareSAGV() turns SAGV off when a pipe is enabled in between.
void IGFX::RPSControlPatch::manageSAGV() {
	if (__atomic_load_n(&sagvStandDown, __ATOMIC_ACQUIRE))
		return;
	const uint64_t now = mach_absolute_time();
	if (now < __atomic_load_n(&sagvNext, __ATOMIC_RELAXED) &&
		powerKey(callbackIGFX->token()) == __atomic_load_n(&sagvKey, __ATOMIC_ACQUIRE))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&sagvBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	uint64_t period;
	nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &period);
	__atomic_store_n(&sagvNext, now + period, __ATOMIC_RELAXED);
	auto controller = callbackIGFX->defaultController();
	const auto epoch = callbackIGFX->token();
	if (!controller || !callbackIGFX->beginAccess(controller, epoch))
		setSAGVStatus("waiting: no access to the controller");
	else {
		checkSAGVKey(powerKey(epoch));
		// PIPECONF of pipes A, B, C and the eDP transcoder: bit 31 enable, bits 22:21 interlace
		static const uint32_t pipeConf[] = {0x70008, 0x71008, 0x72008, 0x7F008};
		unsigned active = 0, activeIndex = 0;
		bool interlaced = false, unknown = false;
		for (unsigned idx = 0; idx < 4; ++idx) {
			const uint32_t conf = callbackIGFX->readRegister32(controller, pipeConf[idx]);
			if (conf == UINT32_MAX) {
				unknown = true;
				break;
			}
			if (conf & (1U << 31)) {
				++active;
				activeIndex = idx;
				if ((conf >> 21) & 3)
					interlaced = true;
			}
		}
		// The watermark check needs the pipe: transcoders A, B, C sit on their own pipe
		bool wmAllow = true, wmUnknown = false;
		if (!unknown && active == 1 && !interlaced) {
			unsigned pipe = activeIndex, level = 0, latency = 0;
			if (activeIndex == 3)
				pipe = edpTranscoderPipe(callbackIGFX->readRegister32(controller, 0x6F400));
			const WmCheck check = pipe > 2 ? WmUnknown : sagvWatermarks(controller, pipe, level, latency);
			wmUnknown = check == WmUnknown;
			wmAllow = check == WmAllow;
			const uint32_t summary = (static_cast<uint32_t>(check) << 16) | (level << 8) | latency;
			if (!wmUnknown && summary != wmLast) {
				wmLast = summary;
				SYSLOG(log, "SAGV: pipe %c, highest common watermark level %u has %u us of latency, the SAGV block time is %u us: %s",
					'A' + pipe, level, latency, SagvBlockTimeUs, wmAllow ? "allowed" : "not allowed");
			}
		}
		if (unknown)
			setSAGVStatus("waiting: PIPECONF unreadable");
		else if (wmUnknown)
			setSAGVStatus("waiting: the watermarks or the memory latency are unreadable");
		else {
			const bool want = active <= 1 && !interlaced && wmAllow;
			const uint32_t wantState = want ? 1U : 2U;
			if (__atomic_load_n(&sagvState, __ATOMIC_ACQUIRE) == wantState)
				setSAGVStatus(want ? "enabled by WhateverGreen" : "disabled by WhateverGreen");
			else if (want && mach_absolute_time() < __atomic_load_n(&sagvHold, __ATOMIC_SEQ_CST))
				setSAGVStatus("waiting: the display is being configured");
			else {
				const char *result = pcodeSAGV(controller, want);
				if (result[0] == 'o') {
					__atomic_store_n(&sagvState, wantState, __ATOMIC_RELEASE);
					SYSLOG(log, "SAGV: %s (%u active pipe%s%s)", want ? "enabled" : "disabled", active, active == 1 ? "" : "s",
						interlaced ? ", interlaced" : "");
					setSAGVStatus(want ? "enabled by WhateverGreen" : "disabled by WhateverGreen");
				} else if (result[0] == 'u') {
					__atomic_store_n(&sagvStandDown, 1U, __ATOMIC_RELEASE);
					SYSLOG(log, "SAGV: the pcode has no SAGV control, WhateverGreen leaves it alone");
					setSAGVStatus("not controllable: the pcode has no SAGV control");
				} else {
					// Something was sent and not confirmed: the setting is unknown now
					if (result[0] != 'b')
						__atomic_store_n(&sagvState, 0U, __ATOMIC_RELEASE);
					if (result != sagvLogged) {
						sagvLogged = result;
						SYSLOG(log, "SAGV: not changed (%s), will retry", result);
					}
					setSAGVStatus(result[0] == 'b' ? "retrying: the pcode mailbox is busy" : "retrying: the pcode did not accept the request");
				}
			}
		}
		callbackIGFX->endAccess();
	}
	__atomic_fetch_and(&sagvBusy, ~1U, __ATOMIC_RELEASE);
}

// i915 intel_dmc.c (parse_dmc_fw): the Kaby, Coffee and Comet Lake file is a 128 byte CSS header, a 256 byte package
// header (16 bytes and 20 entries of 12 bytes), the DMC header v1 (128 bytes) and the payload. This takes the entry
// for every stepping ('*' '*'), which is the only one of i915/kbl_dmc_ver1_04.bin. Returns an error text or nullptr.
const char *IGFX::RPSControlPatch::parseDMC(const uint8_t *data, size_t size) {
	constexpr size_t cssSize = 128, packageSize = 256, headerSize = 128, maxPayload = 0x3000;
	auto word = [&](size_t offset) { uint32_t value; memcpy(&value, data + offset, sizeof(value)); return value; };
	if (size < cssSize + packageSize + headerSize)
		return "the file is too small";
	if (word(0) != 9 || word(4) * 4ULL != cssSize)
		return "not a DMC firmware file (CSS header)";
	const uint8_t *package = data + cssSize;
	if (package[1] != 1 || package[0] * 4U != packageSize)
		return "unsupported package header";
	const uint32_t entries = word(cssSize + 12);
	if (!entries || entries > 20)
		return "wrong number of firmware entries";
	uint64_t offset = UINT64_MAX;
	for (uint32_t i = 0; i < entries; ++i) {
		const uint8_t *entry = package + 16 + i * 12;
		if (entry[2] == '*' && entry[3] == '*') {
			uint32_t dwords;
			memcpy(&dwords, entry + 4, sizeof(dwords));
			offset = cssSize + packageSize + dwords * 4ULL;
			break;
		}
	}
	if (offset == UINT64_MAX)
		return "no firmware entry for every stepping";
	if (offset > size || size - offset < headerSize)
		return "the file is truncated";
	const size_t header = static_cast<size_t>(offset);
	if (word(header) != 0x40403E3E || data[header + 4] != headerSize || data[header + 5] != 1)
		return "unsupported DMC header";
	const uint32_t dwords = word(header + 12), count = word(header + 20);
	if (!count || count > 8)
		return "wrong number of MMIO writes";
	if (!dwords || dwords > maxPayload / 4 || size - header - headerSize < dwords * 4ULL)
		return "wrong payload size";
	// intel_dmc.c dmc_mmio_addr_sanity_check: DMC_MMIO_START_RANGE to DMC_MMIO_END_RANGE
	for (uint32_t i = 0; i < count; ++i) {
		dmcMmioAddr[i] = word(header + 24 + i * 4);
		dmcMmioData[i] = word(header + 56 + i * 4);
		if (dmcMmioAddr[i] < 0x80000 || dmcMmioAddr[i] > 0x8FFFF)
			return "the MMIO writes of the file are outside the DMC range";
	}
	dmcMmioCount = count;
	dmcPayloadDwords = dwords;
	dmcPayload = reinterpret_cast<const uint32_t *>(data + header + headerSize);
	return nullptr;
}

void IGFX::RPSControlPatch::readDMC(void *param0, void *) {
	auto &self = *static_cast<RPSControlPatch *>(param0);
	size_t size = 0;
	auto image = FileIO::readFileToBuffer(self.dmcPath, size);
	const char *error = image ? self.parseDMC(image, size) : "the firmware file cannot be read";
	if (error) {
		// Only one reading at a time, so nothing else touches dmcReadLogged
		if (error != self.dmcReadLogged) {
			self.dmcReadLogged = error;
			SYSLOG(log, "DMC firmware: %s (%s)%s", error, self.dmcPath, image ? "" : ", trying again every 30 s");
		}
		if (image)
			Buffer::deleter(image);
		uint64_t period;
		// A missing file may only mean the volume is not mounted yet. A file that is wrong stays refused
		nanoseconds_to_absolutetime(30ULL * 1000 * 1000 * 1000, &period);
		__atomic_store_n(&self.dmcReadNext, mach_absolute_time() + period, __ATOMIC_RELAXED);
		__atomic_store_n(&self.dmcFile, image ? 3U : 0U, __ATOMIC_RELEASE);
		return;
	}
	self.dmcImage = image;
	SYSLOG(log, "DMC firmware: read %zu bytes, %u dwords of program and %u register writes", size, self.dmcPayloadDwords, self.dmcMmioCount);
	__atomic_store_n(&self.dmcFile, 2U, __ATOMIC_RELEASE);
}

// i915 dmc_load_program and gen9_set_dc_state_debugmask: the program goes to the DMC program storage, then the register
// writes of the file (event handler and base pointers), then DC_STATE_DEBUG gets MASK_CORES | MASK_MEMORY_UP. i915 reads
// the first program dword and every written register back (assert_dmc_loaded); the last dword is read here as well,
// because a power well that is off drops the writes.
const char *IGFX::RPSControlPatch::loadDMC(void *controller) {
	auto &s = *callbackIGFX;
	for (uint32_t i = 0; i < dmcPayloadDwords; ++i)
		s.writeRegister32(controller, DMCProgram + i * 4, dmcPayload[i]);
	for (uint32_t i = 0; i < dmcMmioCount; ++i)
		s.writeRegister32(controller, dmcMmioAddr[i], dmcMmioData[i]);
	const uint32_t debug = s.readRegister32(controller, DCStateDebug);
	if (debug != UINT32_MAX)
		s.writeRegister32(controller, DCStateDebug, debug | 3U);
	if (s.readRegister32(controller, DMCProgram) != dmcPayload[0] ||
		s.readRegister32(controller, DMCProgram + (dmcPayloadDwords - 1) * 4) != dmcPayload[dmcPayloadDwords - 1])
		return "the program was not accepted (the display power well may be off)";
	for (uint32_t i = 0; i < dmcMmioCount; ++i)
		if (s.readRegister32(controller, dmcMmioAddr[i]) != dmcMmioData[i])
			return "a register of the firmware did not read back";
	return nullptr;
}

// HSW_PWR_WELL_CTL1 and 2 (BIOS and driver): SKL_PW_CTL_IDX_PW_1 is 14, its state bit 1 << (14 * 2)
static bool displayWellOn(uint32_t bios, uint32_t driver) {
	return (bios != UINT32_MAX && (bios & (1U << 28))) || (driver != UINT32_MAX && (driver & (1U << 28)));
}

// Reads the DMC registers once a second from the notification. Loads only while DMC_SSP_BASE and DMC_HTP_SKL both read
// zero (a firmware that is present, from the EFI or from a previous load, is left alone) and DC_STATE_EN is 0, as
// i915 loads with the DC states off. Gives up after three loads in a row that did not last until the next look, until the
// next wake; a firmware that ran and was lost later (display sleep) is loaded again.
void IGFX::RPSControlPatch::manageDMC() {
	const uint64_t now = mach_absolute_time();
	if (now < __atomic_load_n(&dmcNext, __ATOMIC_RELAXED))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&dmcBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	uint64_t period;
	nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &period);
	__atomic_store_n(&dmcNext, now + period, __ATOMIC_RELAXED);
	const char *status = nullptr;
	const uint32_t file = __atomic_load_n(&dmcFile, __ATOMIC_ACQUIRE);
	if (file == 0) {
		uint32_t zero = 0;
		if (now >= __atomic_load_n(&dmcReadNext, __ATOMIC_RELAXED) && dmcCall &&
			__atomic_compare_exchange_n(&dmcFile, &zero, 1U, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			thread_call_enter(static_cast<thread_call_t>(dmcCall));
		status = "waiting for the firmware file";
	} else if (file == 1) {
		status = "waiting for the firmware file";
	} else if (file == 3) {
		status = "off: the firmware file is refused";
	} else {
		auto controller = callbackIGFX->defaultController();
		const auto epoch = callbackIGFX->token();
		if (!controller || !callbackIGFX->beginAccess(controller, epoch)) {
			status = "waiting: no access to the controller";
		} else {
			const uint64_t key = powerKey(epoch);
			if (key != dmcKey) {
				dmcKey = key;
				dmcAttempts = 0;
				dmcOurs = false;
			}
			const uint32_t ssp = callbackIGFX->readRegister32(controller, DMCSspBase);
			const uint32_t htp = callbackIGFX->readRegister32(controller, DMCHtp);
			const uint32_t dc = callbackIGFX->readRegister32(controller, DCStateEnable);
			if (ssp == UINT32_MAX || htp == UINT32_MAX || dc == UINT32_MAX)
				status = "waiting: the DMC registers are unreadable";
			else if (ssp || htp) {
				status = dmcOurs ? "loaded by WhateverGreen" : "present";
				dmcAttempts = 0;
				// i915 sets DC_STATE_DEBUG (MASK_CORES | MASK_MEMORY_UP) after every load of the firmware; one that
				// the EFI loaded may have left it clear, which could keep the DMC out of DC5. Once per wake
				const uint32_t debug = callbackIGFX->readRegister32(controller, DCStateDebug);
				if (!dc && debug != UINT32_MAX && (debug & 3U) != 3U && dmcDebugKey != key) {
					dmcDebugKey = key;
					callbackIGFX->writeRegister32(controller, DCStateDebug, debug | 3U);
					SYSLOG(log, "DMC firmware: DC_STATE_DEBUG 0x%x -> 0x%x", debug, callbackIGFX->readRegister32(controller, DCStateDebug));
				}
			}
			else if (dc)
				status = "not loaded: DC states are enabled";
			else if (dmcAttempts >= 3)
				status = "gave up: three loads in a row failed";
			else if (!displayWellOn(callbackIGFX->readRegister32(controller, 0x45400), callbackIGFX->readRegister32(controller, 0x45404)))
				// The display sleeps: a write would be dropped and count as a failed attempt
				status = "waiting: the display power well is off";
			else {
				++dmcAttempts;
				const char *error = loadDMC(controller);
				dmcOurs = !error;
				// The display can lose the firmware every time it sleeps: do not fill the log
				if (dmcLoadsLogged < 16) {
					++dmcLoadsLogged;
					if (error)
						SYSLOG(log, "DMC firmware: attempt %u: %s", dmcAttempts, error);
					else
						SYSLOG(log, "DMC firmware: loaded (%u dwords)", dmcPayloadDwords);
				}
				status = error ? "load failed, retrying" : "loaded by WhateverGreen";
			}
			callbackIGFX->endAccess();
		}
	}
	if (status != dmcLogged) {
		dmcLogged = status;
		SYSLOG(log, "DMC firmware: %s", status);
		publish("weg-dmc-status", status);
	}
	__atomic_fetch_and(&dmcBusy, ~1U, __ATOMIC_RELEASE);
}

// igfxpwr=4096: the writes pass through first. When the DDI buffer of port A (the eDP panel) is enabled, the
// transcoder's M/N and DPLL0 hold the link the mode was configured for; DATA_M1/DATA_N1 is the share of the
// link capacity the mode needs. i915 (intel_dp_compute_link_config_wide) wants "max bpp, min clock, min
// lanes": the lowest link rate, then the fewest lanes, that still carries the mode.
void IGFX::RPSControlPatch::observeLink(void *controller, uint32_t address, uint32_t value) {
	callbackIGFX->writeRegister32(controller, address, value);
	auto &self = callbackIGFX->modRPSControlPatch;
	auto readReg = callbackIGFX->modMMIORegistersReadSupport.orgReadRegister32;
	if (!readReg || !(value & (1U << 31)))
		return;
	const uint32_t dpll = readReg(controller, DPLLControl1), m = readReg(controller, EDPDataM1), n = readReg(controller, EDPDataN1);
	if (dpll == UINT32_MAX || m == UINT32_MAX || n == UINT32_MAX || !(dpll & 1))
		return;
	// DPLL_CTRL1_LINK_RATE of DPLL0: 0 = 5.4 Gbps (0x14), 1 = 2.7 (0x0A), 2 = 1.62 (0x06), 3 = 3.24 (0x0C), 4 = 2.16 (0x08), 5 = 4.32 (0x10)
	static const uint32_t rateCode[8] = {0x14, 0x0A, 0x06, 0x0C, 0x08, 0x10, 0, 0};
	const uint32_t rate = rateCode[(dpll >> 1) & 7];
	// DDI_PORT_WIDTH: 0 = x1, 1 = x2, 3 = x4 (4 = x3)
	const uint32_t field = (value >> 1) & 7, lanes = field == 4 ? 3 : field + 1;
	const uint64_t dm = m & 0xFFFFFF, dn = n & 0xFFFFFF;
	if (!rate || !dn || !dm)
		return;
	const uint32_t usedPermille = static_cast<uint32_t>(dm * 1000 / dn);
	const uint32_t signature = (rate << 24) ^ (lanes << 16) ^ usedPermille;
	if (__atomic_exchange_n(&self.linkSignature, signature, __ATOMIC_ACQ_REL) == signature)
		return;
	// Lowest rate first, then fewest lanes; a candidate fits when the mode's share of the current capacity
	// fits the candidate's capacity (capacity is proportional to rate code x lanes)
	static const uint32_t candidateRates[] = {0x06, 0x0A, 0x14};
	static const uint32_t candidateLanes[] = {1, 2, 4};
	uint32_t bestRate = rate, bestLanes = lanes;
	bool found = false;
	for (auto r : candidateRates) {
		for (auto l : candidateLanes) {
			if (r * l > rate * lanes)
				continue;
			if (dm * rate * lanes <= dn * r * l) {
				bestRate = r; bestLanes = l; found = true;
				break;
			}
		}
		if (found)
			break;
	}
	SYSLOG(log, "eDP link: %u lanes at rate 0x%02x, the mode uses %u permille of it; lowest link that fits: %u lanes at rate 0x%02x%s",
		lanes, rate, usedPermille, bestLanes, bestRate,
		(bestRate == rate && bestLanes == lanes) ? " (the same)" : " (set dpcd-max-link-rate and dpcd-max-lane-count with -igfxmlr to try it)");
	self.publish("weg-link-report", "see the system log: igfx_pm eDP link");
}

// igfxpwr=32/64: DC_STATE_EN bits 1:0 select the deepest display C-state the DMC may enter (1 = DC5,
// 2 = DC6). Only lower what the driver asks for: 32 turns a DC6 request into DC5, 64 clears both. The
// other bits (e.g. DC9) are left alone.
void IGFX::RPSControlPatch::filterDCState(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch;
	const uint32_t requested = value & 3U;
	if (__atomic_fetch_add(&self.dcApple[requested], 1U, __ATOMIC_RELAXED) == 0)
		SYSLOG(log, "the framebuffer writes DC_STATE_EN 0x%x for the first time (request %u)", value, requested);
	__atomic_store_n(&self.dcAppleLast, value, __ATOMIC_RELAXED);
	uint32_t allowed = requested;
	if (callbackIGFX->powerOptions & DisableDC)
		allowed = 0;
	else if ((callbackIGFX->powerOptions & LimitDC5) && requested == 2)
		allowed = 1;
	if (allowed != requested)
		value = (value & ~3U) | allowed;
	callbackIGFX->writeRegister32(controller, address, value);
	// The telemetry only samples on GPU notifications, which stop while the display sleeps: take the state of the
	// wells, pipes and utility pin the moment the framebuffer allows a DC state
	if (self.observe && (value & 3U))
		self.snapshotDisplay(controller);
}

// Debug observation: the state weg-pwr-well-dc-allowed and weg-display-enabled-dc-allowed describe
void IGFX::RPSControlPatch::snapshotDisplay([[maybe_unused]] void *controller) {
#ifdef DEBUG
	uint32_t wells[4], engines[6];
	static constexpr uint32_t engineRegisters[6] {0x70008, 0x7F008, 0x6F400, 0x64000, 0x70180, 0x48400};
	for (unsigned i = 0; i < 4; ++i)
		wells[i] = callbackIGFX->readRegister32(controller, 0x45400 + i * 4);
	for (unsigned i = 0; i < 6; ++i)
		engines[i] = callbackIGFX->readRegister32(controller, engineRegisters[i]);
	if (wells[0] == UINT32_MAX)
		return;
	for (unsigned i = 0; i < 4; ++i)
		__atomic_store_n(&pwAllowed[i], wells[i], __ATOMIC_RELAXED);
	for (unsigned i = 0; i < 6; ++i)
		__atomic_store_n(&enginesAllowed[i], engines[i], __ATOMIC_RELAXED);
#endif
}

namespace {
// i915 intel_display_regs.h: HSW_PWR_WELL_CTL_REQ(idx) = 0x2 << (idx * 2), HSW_PWR_WELL_CTL_STATE(idx) = 0x1 << (idx * 2);
// SKL indexes: MISC_IO 0, DDI_A_E 1, DDI_B 2, DDI_C 3, DDI_D 4, PW_1 14, PW_2 15. A well is on when REQ and STATE are
// set (the registers are OR-ed, as i915 does). Letters after the name: S state on, then the requesters b(ios) d(river)
// k(vmr) g(debug)
[[maybe_unused]] void describeWells(const uint32_t regs[4], char *buf, size_t size) {
	static constexpr struct { unsigned idx; const char *name; } wells[] {
		{0, "MISC_IO"}, {1, "DDI_A_E"}, {2, "DDI_B"}, {3, "DDI_C"}, {4, "DDI_D"}, {14, "PW1"}, {15, "PW2"}
	};
	size_t len = 0;
	buf[0] = '\0';
	for (const auto &well : wells) {
		bool state = false;
		char who[5] = {}, *w = who;
		static constexpr char letters[4] {'b', 'd', 'k', 'g'};
		for (unsigned r = 0; r < 4; ++r) {
			state |= (regs[r] & (0x1U << (well.idx * 2))) != 0;
			if (regs[r] & (0x2U << (well.idx * 2)))
				*w++ = letters[r];
		}
		if (!state && !who[0])
			continue;
		len += snprintf(buf + len, size - len, "%s%s[%s%s%s]", len ? " " : "", well.name, state ? "S" : "", who[0] ? " req:" : "", who);
		if (len >= size)
			return;
	}
	if (!len)
		snprintf(buf, size, "all off");
}

// KBL/CFL eDP transcoder and display engine. Observe only Apple framebuffer reads.
struct DisplayObservation { uint32_t address; const char *property; };
[[maybe_unused]] constexpr DisplayObservation displayRegisters[] = {
	{0x6F840, "weg-power-psr1-status-raw"}, {0x6F940, "weg-power-psr2-status-raw"},
	{0x45504, "weg-power-dc-policy-raw"}, {0x80030, "weg-power-dc3-dc5-count"},
	{0x8002C, "weg-power-dc5-dc6-count"}, {0x43208, "weg-power-fbc-control-raw"},
	{0x46000, "weg-power-cdclk-control-raw"}, {0x43214, "weg-power-fbc-status2-raw"}
};
}

void IGFX::RPSControlPatch::observeDisplayRead(uint32_t address, uint32_t value, uint64_t epoch) {
#ifdef DEBUG
	static_assert(arrsize(displayRegisters) == DisplayRegisterCount, "display register cache size");
	if (value == UINT32_MAX)
		return;
	for (unsigned i = 0; i < arrsize(displayRegisters); ++i) {
		if (address == displayRegisters[i].address) {
			__atomic_store_n(&displayValues[i], (epoch << 32) | value, __ATOMIC_RELAXED);
			__atomic_fetch_or(&seenDisplay, 1U << i, __ATOMIC_RELEASE);
			return;
		}
	}
#endif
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

void IGFX::RPSControlPatch::publishTelemetry(const Event &event) {
#ifdef DEBUG
	if (!igpu)
		return;
	if (event.v0 == UINT32_MAX)
		unpublish("weg-power-rc6-permille");
	else
		publish("weg-power-rc6-permille", event.v0);
	publish("weg-power-window-ms", event.v1);
	publish("weg-power-uptime-s", event.v2);
	static constexpr const char *dcNames[6] {"weg-dc-state-en", "weg-dc3-dc5-count", "weg-dc5-dc6-count", "weg-dmc-htp", "weg-dmc-ssp-base", "weg-dc-state-debug"};
	const bool dcHidden = dcHide != 0;
	if (dcHide)
		--dcHide;
	for (unsigned i = 0; i < 6; ++i) {
		const uint32_t value = __atomic_load_n(&dcSample[i], __ATOMIC_RELAXED);
		if (dcHidden || value == UINT32_MAX)
			unpublish(dcNames[i]);
		else
			publish(dcNames[i], value);
	}
	{
		// Bits 10:0 of CDCLK_CTL hold the clock in 0.5 MHz steps minus 1 MHz (i915 skl_cdclk_decimal), 0x2A1 = 337.5 MHz
		const uint32_t cdclk = __atomic_load_n(&cdclkSample, __ATOMIC_RELAXED);
		if (dcHidden || cdclk == UINT32_MAX || !(cdclk & 0x7ff)) {
			unpublish("weg-cdclk-ctl");
			unpublish("weg-cdclk-khz");
		} else {
			publish("weg-cdclk-ctl", cdclk);
			publish("weg-cdclk-khz", (cdclk & 0x7ff) * 500 + 1000);
		}
	}
	// What Apple's framebuffer asked for: a count per request in bits 1:0 of DC_STATE_EN (0 none, 1 DC5, 2 DC6)
	char writes[80];
	const uint32_t last = __atomic_load_n(&dcAppleLast, __ATOMIC_RELAXED);
	snprintf(writes, sizeof(writes), "none:%u dc5:%u dc6:%u other:%u last 0x%x",
		__atomic_load_n(&dcApple[0], __ATOMIC_RELAXED), __atomic_load_n(&dcApple[1], __ATOMIC_RELAXED),
		__atomic_load_n(&dcApple[2], __ATOMIC_RELAXED), __atomic_load_n(&dcApple[3], __ATOMIC_RELAXED), last == UINT32_MAX ? 0U : last);
	publish("weg-dc-apple-writes", writes);
	char wells[200];
	uint32_t now4[4], allowed4[4];
	for (unsigned i = 0; i < 4; ++i) {
		now4[i] = __atomic_load_n(&pwSample[i], __ATOMIC_RELAXED);
		allowed4[i] = __atomic_load_n(&pwAllowed[i], __ATOMIC_RELAXED);
	}
	if (dcHidden || now4[0] == UINT32_MAX) {
		unpublish("weg-pwr-well");
		unpublish("weg-pwr-well-raw");
	} else {
		describeWells(now4, wells, sizeof(wells));
		publish("weg-pwr-well", wells);
		snprintf(wells, sizeof(wells), "0x%x 0x%x 0x%x 0x%x", now4[0], now4[1], now4[2], now4[3]);
		publish("weg-pwr-well-raw", wells);
	}
	{
		static constexpr const char *engineNames[6] {"PIPE_A", "PIPE_EDP", "TRANS_DDI_EDP", "DDI_BUF_A", "PLANE1_A", "UTIL_PIN_PWM"};
		uint32_t engines[6];
		for (unsigned i = 0; i < 6; ++i)
			engines[i] = __atomic_load_n(&enginesAllowed[i], __ATOMIC_RELAXED);
		if (engines[0] == UINT32_MAX) {
			unpublish("weg-display-enabled-dc-allowed");
		} else {
			size_t len = 0;
			for (unsigned i = 0; i < 6 && len < sizeof(wells); ++i) {
				// the utility pin blocks DC6 only when enabled in PWM mode; the others when their bit 31 is set
				const bool on = i == 5 ? (engines[i] & 0x8F000000U) == 0x81000000U : (engines[i] >> 31) != 0;
				len += snprintf(wells + len, sizeof(wells) - len, "%s%s:%s(0x%x)", i ? " " : "", engineNames[i],
					engines[i] == UINT32_MAX ? "?" : (on ? "on" : "off"), engines[i]);
			}
			publish("weg-display-enabled-dc-allowed", wells);
		}
	}
	if (allowed4[0] == UINT32_MAX) {
		unpublish("weg-pwr-well-dc-allowed");
	} else {
		describeWells(allowed4, wells, sizeof(wells));
		publish("weg-pwr-well-dc-allowed", wells);
	}
	char mailbox[96];
	snprintf(mailbox, sizeof(mailbox), "off:%u on:%u other:%u", __atomic_load_n(&dc6Mailbox[0], __ATOMIC_RELAXED),
		__atomic_load_n(&dc6Mailbox[1], __ATOMIC_RELAXED), __atomic_load_n(&dc6Mailbox[2], __ATOMIC_RELAXED));
	publish("weg-dc6-mailbox-writes", mailbox);
	snprintf(mailbox, sizeof(mailbox), "0x%llx", __atomic_load_n(&pcodeSeen, __ATOMIC_RELAXED));
	publish("weg-pcode-commands", mailbox);
	if (callbackIGFX->lifecycle) {
		publish("weg-gpu-ready-generation", static_cast<uint32_t>(callbackIGFX->token() >> 3));
		publish("weg-fbc-surface-valid", static_cast<uint32_t>(__atomic_load_n(&callbackIGFX->surfaceToken, __ATOMIC_ACQUIRE) == callbackIGFX->token() &&
			__atomic_load_n(&callbackIGFX->surfaceMode, __ATOMIC_ACQUIRE) == __atomic_load_n(&callbackIGFX->modeGeneration, __ATOMIC_ACQUIRE)));
	}
	publish("weg-power-status", event.v0 == UINT32_MAX ? "waiting for a valid window" : "sampled");
	auto wake = callbackIGFX->lifecycle ? callbackIGFX->token() : lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
	if (wake != publishedEpoch) {
		publishedEpoch = wake;
		lastClock = UINT32_MAX;
		dcHide = 3;
		for (auto &value : pwAllowed)
			value = UINT32_MAX;
		for (auto &value : enginesAllowed)
			value = UINT32_MAX;
		for (const auto &reg : displayRegisters)
			unpublish(reg.property);
		unpublish("weg-power-fbc-enabled");
		unpublish("weg-power-fbc-compressing");
		unpublish("weg-power-cdclk-transition-observed");
	}
	const uint32_t seen = __atomic_exchange_n(&seenDisplay, 0U, __ATOMIC_ACQUIRE);
	for (unsigned i = 0; i < arrsize(displayRegisters); ++i)
		if (seen & (1U << i)) {
			const auto observation = __atomic_load_n(&displayValues[i], __ATOMIC_ACQUIRE);
			if (callbackIGFX->lifecycle && static_cast<uint32_t>(observation >> 32) != static_cast<uint32_t>(wake))
				continue;
			auto value = static_cast<uint32_t>(observation);
			publish(displayRegisters[i].property, value);
			if (displayRegisters[i].address == 0x43208)
				publish("weg-power-fbc-enabled", value >> 31);
			if (displayRegisters[i].address == 0x43214)
				publish("weg-power-fbc-compressing", static_cast<uint32_t>((value & 0xfff) != 0));
			if (displayRegisters[i].address == 0x46000) {
				auto clock = value & 0x7ff;
				if (lastClock != UINT32_MAX && lastClock != clock)
					publish("weg-power-cdclk-transition-observed", 1U);
				lastClock = clock;
			}
		}
#endif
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

void IGFX::RPSControlPatch::wakeRequest(bool set, uint32_t domains, uint32_t context) {
	if (!callbackIGFX->admitted() || !(domains & DOM_BLITTER) || context >= 15)
		return;
	// The render/media power gating registers sit in the blitter ForceWake range: program them only while
	// the driver holds the domain, as it does for its own accesses to the same range
	if (set && gating)
		tryPowerGating();
	// FBC_LLC_READ_CTRL (0x9044) is in the same range (i915 __gen9_fw_ranges: 0x8d00-0x93ff)
	if (set && rc6Latency.active)
		checkWorkaround(rc6Latency);
	if (set && gtDefaults())
		checkGTDefaults();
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

void IGFX::ForceWakeWorkaround::processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	KernelPatcher::RouteRequest request = {
		"__ZN16IntelAccelerator26SafeForceWakeMultithreadedEbjj",
		forceWake,
		orgForceWake
	};
	
	if (!patcher.routeMultiple(index, &request, 1, address, size))
		SYSLOG("igfx", "Failed to route SafeForceWake.");
}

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
