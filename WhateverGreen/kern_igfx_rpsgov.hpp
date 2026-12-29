//
//  kern_igfx_rpsgov.hpp
//  WhateverGreen
//
//  igfxrpsc=6: the GT frequency policy of Linux i915 (drivers/gpu/drm/i915/gt/intel_rps.c), driven by
//  the busy samples igfxrpsc=3-5 already take instead of RP interrupts. Apple's driver keeps its RP
//  registers and interrupts; nothing here touches hardware. Header only and free of kernel dependencies,
//  so the policy can be exercised outside the kext. The includer provides the fixed width integer types.
//

#ifndef kern_igfx_rpsgov_hpp
#define kern_igfx_rpsgov_hpp

/**
 *  Page flips of one steady animation, and whether its next frame is late (-igfxflipboost). i915 boosts for a frame that
 *  is not ready at the vblank; here only the flips are seen, so a frame is late 1.5 to 4 periods after the last one.
 *  30 and 24 fps content never counts as steady. One thread feeds flip(), others only call late().
 */
struct FlipTracker {
	// Intervals in a row, each within 15% of their running average, that make an animation
	static constexpr uint32_t Steady = 8;
	// Absolute time units, set once: the periods that count (8 to 22 ms, 48 to 120 Hz)
	uint64_t minPeriod {0}, maxPeriod {0};
	// shortcut: one animation at a time, two displays that flip together are never steady. Track each framebuffer if wanted
	const void *source {nullptr};
	uint64_t last {0}, period {0};
	uint32_t streak {0}, lateFrames {0};

	static bool overdue(uint64_t gap, uint64_t p) { return gap * 2 >= p * 3 && gap <= p * 4; }

	void flip(uint64_t now, const void *framebuffer) {
		const uint64_t gap = framebuffer == source && last && now > last ? now - last : 0;
		uint64_t p = period;
		uint32_t n = streak;
		if (n >= Steady && overdue(gap, p)) {
			__atomic_fetch_add(&lateFrames, 1U, __ATOMIC_RELAXED);
			n = 0;
		} else if (gap < minPeriod || gap > maxPeriod) {
			n = 0;
		} else if (n && gap * 100 >= p * 85 && gap * 100 <= p * 115) {
			p = (p * 7 + gap) / 8;
			if (n < Steady) ++n;
		} else {
			p = gap;
			n = 1;
		}
		source = framebuffer;
		__atomic_store_n(&period, p, __ATOMIC_RELAXED);
		__atomic_store_n(&last, now, __ATOMIC_RELAXED);
		__atomic_store_n(&streak, n, __ATOMIC_RELEASE);
	}

	bool late(uint64_t now) const {
		if (__atomic_load_n(&streak, __ATOMIC_ACQUIRE) < Steady)
			return false;
		const uint64_t previous = __atomic_load_n(&last, __ATOMIC_RELAXED);
		return now > previous && overdue(now - previous, __atomic_load_n(&period, __ATOMIC_RELAXED));
	}
};

struct RPSGovernor {
	// i915 power zones (rps->power.mode)
	enum Power : uint8_t { LowPower, Between, HighPower };

	// i915 rps_set_power, in permille: up / down busy over an evaluation interval. One busy sample stands in for an up
	// interval; the kext takes one that often if the GT gives it the chance. The down interval is 32 ms.
	static uint32_t upIntervalMs(uint8_t zone) { return zone == LowPower ? 16 : zone == Between ? 13 : 10; }
	static uint32_t upThreshold(uint8_t zone) { return zone == LowPower ? 950 : zone == Between ? 900 : 850; }
	static uint32_t downThreshold(uint8_t zone) { return zone == LowPower ? 850 : zone == Between ? 750 : 600; }
	// Doubling steps stop growing here (i915 clamps the result to the soft limits instead)
	static constexpr int32_t MaxAdj = 64;
	// A sample whose RC6 upper bound is below this means the GT idled for the whole window (i915 parks)
	static constexpr uint32_t ParkBound = 50;

	// Absolute time units, set once: the down evaluation interval (i915: 32 ms) and the down timeout
	// (i915 programs GEN6_RP_DOWN_TIMEOUT to 1 s)
	uint64_t downInterval {0}, downTimeout {0};

	// Target ratio in 50 MHz units, 0 until the first sample. i915 steps in 16.67 MHz bins on Gen9; Apple's
	// driver only ever requests whole 50 MHz ratios, so the policy keeps to those.
	uint32_t freq {0};
	int32_t lastAdj {0};
	uint8_t power {LowPower};
	bool parked {false};
	// i915 rps->power.interactive: a page flip is under way, which merits a small bias towards upclocking
	bool interactive {false};
	// downStart: start of the current down interval; lastStep: last frequency step or sample busy enough to
	// hold the current frequency (down timeout reference);
	// lastSample: previous sample, which ends the interval the next sample covers
	uint64_t downStart {0}, lastStep {0}, lastSample {0};
	uint32_t downSum {0}, downCount {0};

	void reset() {
		freq = 0;
		lastAdj = 0;
		power = LowPower;
		parked = interactive = false;
		downStart = lastStep = lastSample = 0;
		downSum = downCount = 0;
	}

	static uint32_t clamp(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

	// The user's floor and cap (debug.weg_gt_min_mhz and weg_gt_max_mhz, 0: unset) inside [lo, hi] in 16.67 MHz
	// units, MHz rounded as i915 intel_freq_opcode. The floor never passes the cap
	static void userRange(uint32_t minMHz, uint32_t maxMHz, uint32_t &lo, uint32_t &hi) {
		if (maxMHz)
			hi = clamp((maxMHz * 3 + 25) / 50, lo, hi);
		if (minMHz)
			lo = clamp((minMHz * 3 + 25) / 50, lo, hi);
	}

	// i915 rps_set_power: the zone follows the new frequency
	void setPower(uint32_t next, uint32_t minF, uint32_t maxF, uint32_t eff, uint32_t rp1, uint32_t rp0) {
		uint8_t zone = power;
		switch (power) {
			case LowPower:
				if (next > eff + 1 && next > freq) zone = Between;
				break;
			case Between:
				if (next <= eff && next < freq) zone = LowPower;
				else if (next >= rp0 && next > freq) zone = HighPower;
				break;
			case HighPower:
				if (next < (rp1 + rp0) / 2 && next < freq) zone = Between;
				break;
		}
		// The minimum and maximum bins are special
		if (next <= minF) zone = LowPower;
		if (next >= maxF) zone = HighPower;
		if (interactive) zone = HighPower;
		power = zone;
	}

	// rps-control=7 runs i915 4.19 as it is: RP interrupts instead of samples, ratios in 16.67 MHz units.
	// GEN6_PM_RPS_EVENTS, the bits of the PM interrupt registers
	static constexpr uint32_t DownThreshold = 1U << 4, UpThreshold = 1U << 5, DownTimeout = 1U << 6;
	static constexpr uint32_t Events = DownThreshold | UpThreshold | DownTimeout;

	// i915 GT_INTERVAL_FROM_US of Gen9: the RP registers count 1.33 us
	static uint32_t interval(uint32_t us) { return us * 3 >> 2; }

	// i915 gen6_rps_pm_mask: the interrupts which can still move the frequency, the rest is masked. GuC needs
	// the ARAT interrupt, without GuC the bit that would redirect to GuC stays clear
	static uint32_t pmMask(uint32_t val, uint32_t minF, uint32_t maxF, bool guc) {
		uint32_t mask = 0;
		if (val > minF) mask |= DownThreshold | DownTimeout;
		if (val < maxF) mask |= UpThreshold;
		return ~mask & ~(guc ? 1U << 9 : 1U << 31);
	}

	// i915 intel_rps_limits: no down interrupt below the minimum
	static uint32_t interruptLimits(uint32_t val, uint32_t minF, uint32_t maxF) {
		return maxF << 23 | (val <= minF ? minF << 14 : 0);
	}

	// The ceiling of rps-control=7: 2 is RP0, 1 the middle between RPn and RP0, 0 leaves the GT to Apple. Linux has no
	// ceiling of its own and does not look at the power source. Here a CPU within 25 degrees of its limit takes the middle,
	// and keeps it however hot it gets: Apple's own requests can be higher
	static uint32_t thermalCeiling(bool known, uint32_t margin) { return !known ? 0 : margin >= 25 ? 2 : 1; }

	// The frequency to start with and to resume from after a park
	uint32_t resume(uint32_t minF, uint32_t maxF, uint32_t eff) const { return clamp(freq > eff ? freq : eff, minF, maxF); }
	uint32_t unpark(uint32_t minF, uint32_t maxF, uint32_t eff, uint32_t rp1, uint32_t rp0) {
		parked = false;
		freq = resume(minF, maxF, eff);
		setPower(freq, minF, maxF, eff, rp1, rp0);
		return freq;
	}

	// i915 intel_rps_park: the next start is one step lower
	void park(uint32_t minF, uint32_t eff) {
		parked = true;
		lastAdj = lastAdj < 0 ? (lastAdj > -MaxAdj ? lastAdj * 2 : -MaxAdj) : -2;
		freq = freq > minF + static_cast<uint32_t>(-lastAdj) ? freq + lastAdj : minF;
		if (freq < eff) {
			freq = eff;
			lastAdj = 0;
		}
	}

	// i915 rps work for the events of one interrupt, returns the ratio to request. A boost (i915 client_boost) takes
	// the GT to the ceiling at once and keeps the down events away
	uint32_t interrupt(uint32_t events, uint32_t minF, uint32_t maxF, uint32_t eff, uint32_t rp1, uint32_t rp0, bool boost = false) {
		int32_t adj = lastAdj;
		uint32_t next = clamp(freq, minF, maxF);
		if (boost && next < maxF) {
			next = maxF;
			adj = 0;
		} else if (events & UpThreshold) {
			adj = adj > 0 ? (adj < MaxAdj ? adj * 2 : MaxAdj) : 1;
			if (next >= maxF) adj = 0;
		} else if (boost) {
			adj = 0;
		} else if (events & DownTimeout) {
			if (next > eff) next = eff;
			else if (next > minF) next = minF;
			adj = 0;
		} else if (events & DownThreshold) {
			adj = adj < 0 ? (adj > -MaxAdj ? adj * 2 : -MaxAdj) : -1;
			if (next <= minF) adj = 0;
		} else {
			adj = 0;
		}
		lastAdj = adj;
		const int64_t stepped = static_cast<int64_t>(next) + adj;
		next = stepped < minF ? minF : stepped > maxF ? maxF : static_cast<uint32_t>(stepped);
		if (next != freq)
			setPower(next, minF, maxF, eff, rp1, rp0);
		freq = next;
		return freq;
	}

	/**
	 *  i915 intel_rps_mark_interactive: the first flip puts a GT that is not parked into the high power zone at once, and
	 *  setPower() keeps it there. The end changes nothing by itself: the zone follows the next frequency step.
	 */
	void markInteractive(bool now) {
		if (now && !interactive && !parked && freq)
			power = HighPower;
		interactive = now;
	}

	/**
	 *  One busy sample. load is the measured busy permille (UINT32_MAX when unavailable) and bound the
	 *  RC6 upper bound of busy (UINT32_MAX when unavailable). rpn, rp1 and rp0 are the fused ratios, efficient the
	 *  one the pcode reports (0: rp1, as i915 when the pcode does not answer), ceiling the highest ratio the AC/thermal
	 *  policy allows. Without igfxpwr=4194304 the kext passes 300 MHz as rp1. Returns the ratio to request.
	 */
	uint32_t update(uint64_t now, uint32_t load, uint32_t bound, uint32_t rpn, uint32_t rp1, uint32_t rp0, uint32_t ceiling, uint32_t efficient = 0) {
		const uint64_t previous = lastSample;
		lastSample = now;
		const uint32_t minF = rpn;
		const uint32_t maxF = clamp(ceiling, rpn, rp0);
		const uint32_t eff = clamp(efficient ? efficient : rp1, minF, maxF);
		if (!freq) {
			freq = eff;
			lastAdj = 0;
			power = freq <= minF ? LowPower : freq >= maxF ? HighPower : Between;
			parked = false;
			downStart = 0;
			lastStep = now;
		}
		// The policy ceiling can drop (battery, heat) between samples
		if (freq > maxF) {
			setPower(maxF, minF, maxF, eff, rp1, rp0);
			freq = maxF;
		}
		freq = clamp(freq, minF, maxF);

		// An upper bound below a threshold means the true load is below it as well
		const uint32_t busy = load != UINT32_MAX ? load : bound;
		if (busy == UINT32_MAX)
			return parked ? minF : freq;

		// i915 intel_rps_park: idle at the minimum, and treat the idle point as a down step for resume
		if (load == UINT32_MAX && bound < ParkBound) {
			if (!parked) {
				parked = true;
				lastAdj = lastAdj < 0 ? (lastAdj > -MaxAdj ? lastAdj * 2 : -MaxAdj) : -1;
				freq = freq > minF + static_cast<uint32_t>(-lastAdj) ? freq + lastAdj : minF;
				if (freq < eff) {
					freq = eff;
					lastAdj = 0;
				}
			}
			downStart = 0;
			lastStep = now;
			return minF;
		}
		// i915 intel_rps_unpark: resume from the previous request, at least RPe
		if (parked) {
			parked = false;
			freq = clamp(freq > eff ? freq : eff, minF, maxF);
			// The park moved the frequency without the zone. As in i915, a resume keeps the zone except in the minimum
			// and maximum bins
			setPower(freq, minF, maxF, eff, rp1, rp0);
			downStart = 0;
			lastStep = now;
		}

		int32_t adj = lastAdj;
		uint32_t next = freq;
		bool event = false;
		if (load != UINT32_MAX && load >= upThreshold(power)) {
			// GEN6_PM_RP_UP_THRESHOLD: a real measurement, not an upper bound, can raise the frequency
			adj = adj > 0 ? (adj < MaxAdj ? adj * 2 : MaxAdj) : 1;
			if (freq >= maxF) adj = 0;
			event = true;
			lastStep = now;
			downStart = 0;
		} else {
			if (!downStart || now < downStart) {
				// A sample covers the time since the previous one
				downStart = previous && previous < now && now - previous <= downInterval ? previous : now;
				downSum = downCount = 0;
			}
			downSum += busy;
			++downCount;
			// Work at or above the down threshold holds the frequency: the timeout is for a GT that keeps too
			// little load for its frequency, never for a steady load between the thresholds (e.g. a stress test)
			if (busy >= downThreshold(power))
				lastStep = now;
			if (now - downStart >= downInterval) {
				const uint32_t average = downSum / downCount;
				// The next interval starts where this one ended
				downStart = now;
				downSum = downCount = 0;
				if (average < downThreshold(power)) {
					// GEN6_PM_RP_DOWN_THRESHOLD
					adj = adj < 0 ? (adj > -MaxAdj ? adj * 2 : -MaxAdj) : -1;
					if (freq <= minF) adj = 0;
					event = true;
				}
			}
			if (!event && now >= lastStep && now - lastStep >= downTimeout) {
				// GEN6_PM_RP_DOWN_TIMEOUT: a second without a step or holding load, fall to RPe, then the minimum
				if (freq > eff) next = eff;
				else if (freq > minF) next = minF;
				adj = 0;
				event = true;
				lastStep = now;
			}
		}
		if (!event)
			return freq;

		// Steps in one direction double in every zone. i915 stepped slowly down in the high power zone and slowly up in the
		// low power zone until Linux 5.4, and no longer does in 5.10 and later
		lastAdj = adj;
		const int64_t stepped = static_cast<int64_t>(next) + adj;
		next = stepped < minF ? minF : stepped > maxF ? maxF : static_cast<uint32_t>(stepped);
		// As i915 rps_set, which leaves the zone alone while the frequency stays
		if (next != freq) {
			setPower(next, minF, maxF, eff, rp1, rp0);
			lastStep = now;
		}
		freq = next;
		return freq;
	}
};

#endif /* kern_igfx_rpsgov_hpp */
