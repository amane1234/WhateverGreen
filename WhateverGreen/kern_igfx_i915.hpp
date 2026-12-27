//
//  kern_igfx_i915.hpp
//  WhateverGreen
//
//  Values Linux i915 programs by default on Kaby, Coffee and Comet Lake, and the code that keeps a set of registers at
//  them. No kernel types, so that Tests/I915Defaults can run it on the host.
//  The includer provides the fixed width integer types.
//

#ifndef kern_igfx_i915_hpp
#define kern_igfx_i915_hpp

/**
 *  A few registers with the value each of them should have. The caller serializes run() and withdraw(); due() may be
 *  called without that.
 */
struct RegisterSet {
	static constexpr unsigned MaxEntries = 4;

	enum State : uint32_t {
		Unknown,	///< not read yet
		Waiting,	///< the caller is not ready or a register reads as all ones (powered down): tried again soon
		AlreadySet,	///< every register had its value
		Different,	///< a register has another value and this only reports
		Applied,	///< values were written and read back
		Refused		///< a value does not read back: nothing is written again until the next wake or GT reset
	};

	struct Entry {
		uint32_t reg, value, mask;	///< the mask limits the comparison; the write is always the full value
		bool use {true}, ours {false};		///< part of the set right now, holds a value of this code
		uint32_t before {0}, after {0};		///< the last write that changed something, or the last value seen
	};

	Entry entries[MaxEntries];
	unsigned count;
	bool apply {false};
	uint32_t state {Unknown}, writes {0};
	uint32_t waiting {0};
	uint64_t key {UINT64_MAX}, next {0};

	/**
	 *  @param now      The time, in the unit of the intervals given to run()
	 *  @param current  Changes at every wake and GT reset; a new value makes the check due at once
	 */
	bool due(uint64_t now, uint64_t current) const {
		if (__atomic_load_n(&key, __ATOMIC_ACQUIRE) != current)
			return now >= __atomic_load_n(&next, __ATOMIC_RELAXED) || !__atomic_load_n(&waiting, __ATOMIC_RELAXED);
		return __atomic_load_n(&state, __ATOMIC_RELAXED) != Refused && now >= __atomic_load_n(&next, __ATOMIC_RELAXED);
	}

	/**
	 *  Compares the registers and, with `apply`, writes those that differ.
	 *
	 *  @param ready  false while the registers must not be touched: only the next look is scheduled
	 *  @return true if there is something new to report
	 */
	template <typename Read, typename Write>
	bool run(uint64_t now, uint64_t current, uint64_t retry, uint64_t recheck, bool ready, Read read, Write write) {
		uint32_t seen[MaxEntries] {};
		for (unsigned i = 0; ready && i < count; ++i)
			if (entries[i].use)
				ready = (seen[i] = read(entries[i].reg)) != UINT32_MAX;
		if (!ready) {
			// The old key stays, so a new power generation is still to be checked
			__atomic_store_n(&waiting, 1U, __ATOMIC_RELAXED);
			__atomic_store_n(&next, now + retry, __ATOMIC_RELAXED);
			if (state != Unknown)
				return false;
			__atomic_store_n(&state, static_cast<uint32_t>(Waiting), __ATOMIC_RELAXED);
			return true;
		}
		bool differs = false, refused = false;
		for (unsigned i = 0; i < count; ++i) {
			auto &e = entries[i];
			if (!e.use)
				continue;
			if (!((seen[i] ^ e.value) & e.mask)) {
				if (!e.ours)
					e.before = e.after = seen[i];
				continue;
			}
			differs = true;
			e.before = e.after = seen[i];
			e.ours = false;
			if (!apply)
				continue;
			write(e.reg, e.value);
			++writes;
			e.after = read(e.reg);
			e.ours = e.after != UINT32_MAX && !((e.after ^ e.value) & e.mask);
			refused |= !e.ours;
		}
		const uint32_t old = state;
		uint32_t result = old == Applied ? Applied : AlreadySet;
		if (differs)
			result = !apply ? Different : (refused ? Refused : Applied);
		__atomic_store_n(&waiting, 0U, __ATOMIC_RELAXED);
		__atomic_store_n(&next, now + recheck, __ATOMIC_RELAXED);
		__atomic_store_n(&state, result, __ATOMIC_RELAXED);
		__atomic_store_n(&key, current, __ATOMIC_RELEASE);
		return (differs && apply) || result != old;
	}

	/**
	 *  Takes one register out of the set. A value of this code that is still in it is replaced by the one before.
	 */
	template <typename Read, typename Write>
	void withdraw(unsigned index, Read read, Write write) {
		auto &e = entries[index];
		e.use = false;
		if (!e.ours)
			return;
		const uint32_t value = read(e.reg);
		if (value == UINT32_MAX)
			return; // unreadable: `ours` stays, so the next call tries again
		if (!((value ^ e.value) & e.mask))
			write(e.reg, e.before);
		e.ours = false;
	}
};

namespace I915 {
	/**
	 *  A core display clock of the 8100 MHz PLL.
	 *  intel_cdclk.c, skl_set_cdclk(): the clock select in bits 27:26 and the clock in bits 10:0 of CDCLK_CTL.
	 */
	struct DisplayClock {
		static constexpr uint32_t Mask = 0x0C0007FF;	///< the bits of CDCLK_CTL that `control` holds
		uint32_t mhz;		///< the value of igfxcdclk
		uint32_t control;	///< CDCLK_CTL
		uint32_t limit;		///< the fastest pixel rate in Hz, from Apple's CalculateOptimalCDClk
		uint32_t voltage;	///< skl_calc_voltage_level() and Apple's GetCdClkPunitSelection: the level for the pcode
	};

	static constexpr DisplayClock DisplayClocks[] {
		{337, 0x080002A1, 337000000, 0}, {450, 0x00000382, 449000000, 1},
		{540, 0x04000436, 539000000, 2}, {675, 0x0C000544, 675000000, 3}
	};
	static constexpr unsigned DisplayClockCount = 4;

	/**
	 *  @return nullptr if there is no such clock
	 */
	inline const DisplayClock *displayClock(uint32_t mhz) {
		for (auto &clock : DisplayClocks)
			if (clock.mhz == mhz)
				return &clock;
		return nullptr;
	}

	/**
	 *  skl_calc_cdclk(): the slowest clock that can feed a pixel rate in Hz
	 */
	inline const DisplayClock *displayClockForRate(uint64_t rate) {
		for (auto &clock : DisplayClocks)
			if (rate <= clock.limit)
				return &clock;
		return &DisplayClocks[DisplayClockCount - 1];
	}

	/**
	 *  The clock CDCLK_CTL selects. The four values of the select bits are the four clocks.
	 */
	inline const DisplayClock *selectedDisplayClock(uint32_t control) {
		for (auto &clock : DisplayClocks)
			if (!((clock.control ^ control) & (3U << 26)))
				return &clock;
		return nullptr;
	}

	/**
	 *  igfxpwr=4: when to change the display clock. The clock can change only while no pipe is on, so a change waits
	 *  for a modeset. As in Apple's CalculateOptimalCDClk an external display asks for the fastest clock.
	 */
	struct DisplayClockPolicy {
		enum Action : uint32_t {
			Keep,	///< nothing to do, or nothing that can be done now
			Change,	///< no pipe is on: change the clock now
			Cycle	///< a display is lit up that the clock cannot feed, while another is on: all of them have to go off
		};

		bool external {false};	///< an external display was there at the last look that can be trusted
		bool started {false};	///< the driver has lit up a display itself, so it can do so again
		uint32_t cycles {0};	///< displays off and on since the last quiet time
		uint64_t lastCycle {0};	///< when the last of them was, in ns

		static constexpr uint32_t MaxCycles = 3;
		static constexpr uint64_t QuietTime = 60000000000ULL; // ns

		// Not reset by the count of external displays: it reads 0 for a moment during a wake, which a cycle causes itself
		bool mayCycle(uint64_t now) {
			if (now - lastCycle >= QuietTime)
				cycles = 0;
			return cycles < MaxCycles;
		}

		void cycled(uint64_t now) {
			++cycles;
			lastCycle = now;
		}

		const DisplayClock *target(uint64_t rate) const {
			return external ? &DisplayClocks[DisplayClockCount - 1] : displayClockForRate(rate);
		}

		/**
		 *  A mode is about to be set.
		 *
		 *  @param rate       The pixel rate of the new mode with its downscaling
		 *  @param externals  The number of external displays the driver counts
		 *  @param control    CDCLK_CTL
		 *  @param panelOn    The eDP pipe is on. While nothing is on the displays wake up and the count may lag behind
		 *  @param othersOn   Another pipe is on
		 *  @return true if the display has to go off and on for the clock
		 */
		bool modeset(uint64_t rate, uint32_t externals, uint32_t control, bool panelOn, bool othersOn) {
			if (externals)
				external = true;
			else if (panelOn && !othersOn)
				external = false;
			auto current = selectedDisplayClock(control), wanted = target(rate);
			if (othersOn || !current || current == wanted)
				return false;
			// Not at boot, where the panel still shows what the firmware lit up
			return wanted->mhz > current->mhz || started;
		}

		/**
		 *  The clocks of a display are about to be enabled, which is the first step of lighting it up.
		 *
		 *  @param anyOn   A pipe is on
		 *  @param wanted  The clock for Change
		 */
		Action enable(uint64_t rate, uint32_t externals, uint32_t control, bool anyOn, const DisplayClock *&wanted) {
			if (externals)
				external = true;
			wanted = target(rate);
			auto current = selectedDisplayClock(control);
			if (!current)
				return Keep;
			if (!anyOn) {
				started = true;
				return current == wanted ? Keep : Change;
			}
			// i915 wants 432 MHz for DisplayPort audio with 4 lanes of HBR2
			return rate > current->limit || (external && current->mhz < 432) ? Cycle : Keep;
		}
	};

	/**
	 *  The clock in Hz Apple's GetCurrentCDClk reports for a value of CDCLK_CTL
	 */
	inline uint32_t reportedClock(uint32_t control) {
		static constexpr uint32_t clocks[] {450000000, 540000000, 337000000, 675000000};
		return clocks[(control >> 26) & 3];
	}

	/**
	 *  intel_dram.c, skl_dram_get_channel_info(): one half of MAD_DIMM_CHn, the larger DIMM in bits 15:0 and the smaller
	 *  one in bits 31:16. Size in bits 5:0 (8 Gbit), width in bits 9:8 (8, 16, 32; 3 is unknown), ranks - 1 in bit 10.
	 *  An empty slot has no width and no ranks.
	 */
	inline uint32_t dimm(uint32_t half) {
		const uint32_t size = half & 0x3F, width = (half >> 8) & 3, ranks = ((half >> 10) & 1) + 1;
		return size ? size | (width == 3 ? 0U : width + 1) << 8 | ranks << 16 : 0;
	}

	/**
	 *  intel_is_dram_symmetric(): both channels hold the same DIMMs, and a channel with two DIMMs holds two equal ones.
	 *  One channel only is not symmetric.
	 */
	inline bool symmetricMemory(uint32_t channel0, uint32_t channel1) {
		const uint32_t large = dimm(channel0 & 0xFFFF), small = dimm(channel0 >> 16);
		if (!large && !small)
			return false;
		return large == dimm(channel1 & 0xFFFF) && small == dimm(channel1 >> 16) && (!small || large == small);
	}

	/**
	 *  Display WA #1141 (WaIncreaseLatencyIPCEnabled): 4 us more on every watermark level the pcode reports.
	 *
	 *  @param packed     An answer of GEN9_PCODE_READ_MEM_LATENCY: four levels of 8 bits in microseconds
	 *  @param first      Levels 0 to 3; levels 4 to 7 otherwise
	 *  @param zeroStart  Level 0 is reported as 0. A driver then adds the read latency of 2 us to every level itself
	 *                    (WaWmMemoryReadLatency), which it no longer sees a reason for, so it is added here
	 */
	inline uint32_t raiseLatency(uint32_t packed, bool first, bool zeroStart) {
		const uint32_t add = zeroStart ? 4 + 2 : 4;
		uint32_t result = 0;
		for (unsigned i = 0; i < 4; ++i) {
			const uint32_t level = (packed >> (8 * i)) & 0xFF;
			// A level of 0 is off, and so are the levels after it. Level 0 is always in use
			if (!level && !(first && i == 0))
				break;
			result |= (level + add > 0xFF ? 0xFFU : level + add) << (8 * i);
		}
		return result;
	}

	/**
	 *  intel_llc.c, calc_ia_freq() and gen6_update_ring_freq(): the ring runs at twice the GT frequency. GT ratios count
	 *  50 MHz and ring ratios 100 MHz, so both numbers are the same. No CPU frequency is asked for.
	 */
	inline uint32_t ringRequest(uint32_t gpuRatio) {
		return gpuRatio << 16 | gpuRatio;
	}

	/**
	 *  GEN9_FREQUENCY() of a ratio in 50 MHz units: the register counts 16.67 MHz in bits 31:23
	 */
	inline uint32_t gen9Frequency(uint32_t ratio) {
		return (ratio * 3) << 23;
	}
}

#endif /* kern_igfx_i915_hpp */
