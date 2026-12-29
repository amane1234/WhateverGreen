//
//  kern_igfx_gtpower.cpp
//  WhateverGreen
//
//  Coarse power gating, the workaround bits and the RC6, RPS and TLB registers Linux i915 programs.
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

// igfxpwr=1024: i915 gen9_enable_rc6 turns coarse power gating on right after RC6. Apple's driver programs RC6
// itself; this adds GEN9_PG_ENABLE only where Apple left it off. It never turns RC6 on: without it the idle
// hysteresis the wells need is not configured. Runs while the driver holds the blitter ForceWake domain.
const char *IGFX::GTPower::programPowerGating(void *controller) {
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

void IGFX::GTPower::tryPowerGating() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	// Once per power generation, wake and GT reset; a failed or unready attempt is retried at most every 500 ms
	const uint64_t now = mach_absolute_time();
	const uint64_t key = rps.powerKey(callbackIGFX->token());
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
void IGFX::GTPower::reportPowerGating() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	auto status = __atomic_load_n(&gatingStatus, __ATOMIC_ACQUIRE);
	if (status && status != gatingLogged) {
		gatingLogged = status;
		SYSLOG(log, "power gating: %s", status);
		rps.publish("weg-power-gating-status", status);
	}
}

// igfxpwr=32768 and 65536: i915 intel_display_gen9_init_clock_gating() and cfl_init_clock_gating() set these bits once at
// every boot and resume (see powerKey). The display can also lose its registers while it is off and the system stays
// awake, hence the check every 10 s. No logging here: this also runs in the ForceWake path.
void IGFX::GTPower::checkWorkaround(Workaround &wa) {
	auto &rps = callbackIGFX->modRPSControlPatch;
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = rps.powerKey(epoch);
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
void IGFX::GTPower::reportWorkaround(Workaround &wa) {
	auto &rps = callbackIGFX->modRPSControlPatch;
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
	rps.publish(wa.property, text[state]);
}

// Passes Apple's write of GEN8_CHICKEN_DCPR_1 through with MASK_WAKEMEM set
void IGFX::GTPower::keepChickenDCPR(void *controller, uint32_t address, uint32_t value) {
	callbackIGFX->writeRegister32(controller, address, value | callbackIGFX->modRPSControlPatch.gtPower.chickenDCPR.value.bit);
}

// i915 gen9_rc6_enable(), gen9_rps_enable() and gtt_write_workarounds() program these registers at every boot and resume,
// the last one also after a GT reset. Runs while the driver holds the blitter ForceWake domain, at once after a wake or
// reset and then every 10 s, because Apple's driver may program its own values again. No logging here (see checkWorkaround).
void IGFX::GTPower::checkGTDefaults() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = rps.powerKey(epoch);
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
			const uint32_t rp1 = (rps.readCaps(controller) >> 8) & 0xFF;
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
void IGFX::GTPower::reportGTDefaults(GTDefaults &group) {
	auto &rps = callbackIGFX->modRPSControlPatch;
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
	rps.publish(group.property, text[state]);
}
