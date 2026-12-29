//
//  kern_igfx_displaypolicy.cpp
//  WhateverGreen
//
//  Filters and reports for the PSR, DC state and eDP link writes of the framebuffer.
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

// igfxpwr=16: the framebuffer enables PSR1/PSR2 with bit 31 of EDP_PSR_CTL/EDP_PSR2_CTL. Clearing it keeps
// the rest of the configuration the driver wrote, so the link stays as the driver set it up; PSR is never
// entered. Writes that disable PSR go through unchanged.
void IGFX::DisplayFilters::filterPSR(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch.displayFilters;
	auto &rps = callbackIGFX->modRPSControlPatch;
	// igfxpwr=512: record what Apple's framebuffer asked for. This is the precondition of any PSR work:
	// if it never enables PSR on this panel, turning PSR on needs a complete bring-up (sink config over AUX).
	if (value & (1U << 31)) {
		const uint32_t bit = address == PSR2Control ? 2U : 1U;
		if ((callbackIGFX->powerOptions & ReportPSR) && !(__atomic_fetch_or(&self.psrSeen, bit, __ATOMIC_ACQ_REL) & bit)) {
			SYSLOG(log, "the framebuffer enables PSR%u (control 0x%x)", bit, value);
			rps.publish(bit == 1 ? "weg-psr1-apple-enable" : "weg-psr2-apple-enable", value);
			rps.publish("weg-psr-report", "the framebuffer enables PSR");
		}
	}
	// Without igfxpwr=16 the write goes through unchanged
	if (callbackIGFX->powerOptions & DisablePSR)
		value &= ~(1U << 31);
	callbackIGFX->writeRegister32(controller, address, value);
}

// igfxpwr=4096: the writes pass through first. When the DDI buffer of port A (the eDP panel) is enabled, the
// transcoder's M/N and DPLL0 hold the link the mode was configured for; DATA_M1/DATA_N1 is the share of the
// link capacity the mode needs. i915 (intel_dp_compute_link_config_wide) wants "max bpp, min clock, min
// lanes": the lowest link rate, then the fewest lanes, that still carries the mode.
void IGFX::DisplayFilters::observeLink(void *controller, uint32_t address, uint32_t value) {
	callbackIGFX->writeRegister32(controller, address, value);
	auto &self = callbackIGFX->modRPSControlPatch.displayFilters;
	auto &rps = callbackIGFX->modRPSControlPatch;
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
	rps.publish("weg-link-report", "see the system log: igfx_pm eDP link");
}

// igfxpwr=32/64: DC_STATE_EN bits 1:0 select the deepest display C-state the DMC may enter (1 = DC5,
// 2 = DC6). Only lower what the driver asks for: 32 turns a DC6 request into DC5, 64 clears both. The
// other bits (e.g. DC9) are left alone.
void IGFX::DisplayFilters::filterDCState(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch.displayFilters;
	auto &rps = callbackIGFX->modRPSControlPatch;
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
	if (rps.observe && (value & 3U))
		rps.snapshotDisplay(controller);
}
