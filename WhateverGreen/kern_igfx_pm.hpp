//
//  kern_igfx_pm.hpp
//  WhateverGreen
//
//  Registers and names the power management sources share.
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

#ifndef kern_igfx_pm_hpp
#define kern_igfx_pm_hpp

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

#endif /* kern_igfx_pm_hpp */
