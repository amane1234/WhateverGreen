//
//  kern_igfx_regbit.hpp
//  WhateverGreen
//
//  Keeps one bit of a register set, as Linux i915 does with its workaround bits. No kernel types, so that
//  Tests/RegisterBit can run it on the host.
//  The includer provides the fixed width integer types.
//

#ifndef kern_igfx_regbit_hpp
#define kern_igfx_regbit_hpp

/**
 *  When to look at the register, and what one look does. The caller serializes run(); due() may be called without that.
 */
struct RegisterBit {
	enum State : uint32_t {
		Unknown,	///< not read yet
		Unreadable,	///< the register reads as all ones (powered down): tried again soon
		AlreadySet,	///< Apple's driver or the firmware has the bit set
		NotSet,		///< the bit is clear and this only reports
		Applied,	///< the bit was clear, was set and reads back
		Refused		///< the bit was set and does not read back: not written again until the next wake or GT reset
	};

	uint32_t reg, bit;
	bool apply {false};		///< set the bit; otherwise only report it
	uint32_t state {Unknown}, before {0}, after {0}, writes {0};
	uint64_t key {UINT64_MAX}, next {0};

	constexpr RegisterBit(uint32_t reg, uint32_t bit) : reg(reg), bit(bit) {}

	/**
	 *  @param now      The time, in the unit of the intervals given to run()
	 *  @param current  Changes at every wake and GT reset; a new value makes the check due at once
	 */
	bool due(uint64_t now, uint64_t current) const {
		if (__atomic_load_n(&key, __ATOMIC_ACQUIRE) != current)
			return now >= __atomic_load_n(&next, __ATOMIC_RELAXED) || __atomic_load_n(&state, __ATOMIC_RELAXED) != Unreadable;
		return __atomic_load_n(&state, __ATOMIC_RELAXED) != Refused && now >= __atomic_load_n(&next, __ATOMIC_RELAXED);
	}

	/**
	 *  Reads the register and, with `apply`, sets the bit when it is clear. All other bits keep their value.
	 *
	 *  @return true if there is something new to report
	 */
	template <typename Read, typename Write>
	bool run(uint64_t now, uint64_t current, uint64_t retry, uint64_t recheck, Read read, Write write) {
		const uint32_t old = state, value = read(reg);
		uint32_t result, last = value;
		if (value == UINT32_MAX) {
			result = Unreadable;
		} else if (value & bit) {
			// Still set by an earlier write of this code
			result = old == Applied ? Applied : AlreadySet;
		} else if (!apply) {
			result = NotSet;
		} else {
			write(reg, value | bit);
			++writes;
			last = read(reg);
			result = last != UINT32_MAX && (last & bit) ? Applied : Refused;
		}
		const bool wrote = apply && value != UINT32_MAX && !(value & bit);
		const bool changed = wrote || result != old;
		if (changed) {
			before = value;
			after = last;
		}
		__atomic_store_n(&next, now + (result == Unreadable ? retry : recheck), __ATOMIC_RELAXED);
		__atomic_store_n(&state, result, __ATOMIC_RELAXED);
		// An unreadable register leaves the old key, so the new power generation is still to be checked
		if (result != Unreadable)
			__atomic_store_n(&key, current, __ATOMIC_RELEASE);
		return changed;
	}
};

#endif /* kern_igfx_regbit_hpp */
