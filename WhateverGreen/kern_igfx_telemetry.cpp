//
//  kern_igfx_telemetry.cpp
//  WhateverGreen
//
//  The observation of Debug builds: weg-* properties of clocks, RC6, DC states, FBC and power wells.
//

#include "kern_igfx_pm.hpp"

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
	const uint32_t last = __atomic_load_n(&displayFilters.dcAppleLast, __ATOMIC_RELAXED);
	snprintf(writes, sizeof(writes), "none:%u dc5:%u dc6:%u other:%u last 0x%x",
		__atomic_load_n(&displayFilters.dcApple[0], __ATOMIC_RELAXED), __atomic_load_n(&displayFilters.dcApple[1], __ATOMIC_RELAXED),
		__atomic_load_n(&displayFilters.dcApple[2], __ATOMIC_RELAXED), __atomic_load_n(&displayFilters.dcApple[3], __ATOMIC_RELAXED), last == UINT32_MAX ? 0U : last);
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
	snprintf(mailbox, sizeof(mailbox), "off:%u on:%u other:%u", __atomic_load_n(&pcodeClient.dc6Mailbox[0], __ATOMIC_RELAXED),
		__atomic_load_n(&pcodeClient.dc6Mailbox[1], __ATOMIC_RELAXED), __atomic_load_n(&pcodeClient.dc6Mailbox[2], __ATOMIC_RELAXED));
	publish("weg-dc6-mailbox-writes", mailbox);
	snprintf(mailbox, sizeof(mailbox), "0x%llx", __atomic_load_n(&pcodeClient.pcodeSeen, __ATOMIC_RELAXED));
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
