//
//  kern_igfx_pcode.hpp
//  WhateverGreen
//
//  Who may use the pcode mailbox: Apple's framebuffer driver or WhateverGreen. A request is a write of the data
//  registers, a write of the mailbox and the answer in the same registers, and Apple's driver takes no lock that
//  WhateverGreen could share. No kernel types, so that Tests/PcodeArbiter can run it on the host.
//  The includer provides the fixed width integer types.
//

#ifndef kern_igfx_pcode_hpp
#define kern_igfx_pcode_hpp

/**
 *  Each side announces itself before it looks at the other one, so of two requests that start together at least one
 *  sees the other: WhateverGreen then backs off, and Apple's driver waits for the few microseconds of a request that
 *  is already running.
 */
struct PcodeArbiter {
	uint64_t last {0};	///< time of Apple's last write to the mailbox or its data registers
	uint32_t open {0};	///< Apple wrote (or is about to write) data and has not sent the command yet
	uint32_t own {0};	///< WhateverGreen's request is running

	/**
	 *  One write of Apple's driver to the mailbox or its data registers
	 *
	 *  @param command  true for the mailbox itself, whose write completes Apple's use of the data registers
	 *  @param clock    Returns the time
	 *  @param pause    Waits a moment; returns false when waiting took too long, the write goes out then
	 *  @param write    Does the write
	 */
	template <typename Clock, typename Pause, typename Write>
	void apple(bool command, Clock clock, Pause pause, Write write) {
		__atomic_store_n(&last, clock(), __ATOMIC_SEQ_CST);
		__atomic_store_n(&open, 1U, __ATOMIC_SEQ_CST);
		while (__atomic_load_n(&own, __ATOMIC_SEQ_CST) && pause()) {}
		write();
		__atomic_store_n(&last, clock(), __ATOMIC_SEQ_CST);
		if (command)
			__atomic_store_n(&open, 0U, __ATOMIC_SEQ_CST);
	}

	/**
	 *  Start a request of WhateverGreen
	 *
	 *  @param clock  Returns the time
	 *  @param quiet  Time since Apple's last write after which its driver has read the answer
	 *  @param stale  Time after which data without a command is taken as abandoned
	 *  @return false if Apple's driver uses the mailbox; end() only follows true
	 */
	template <typename Clock>
	bool begin(Clock clock, uint64_t quiet, uint64_t stale) {
		uint32_t idle = 0;
		if (!__atomic_compare_exchange_n(&own, &idle, 1U, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
			return false;
		const uint32_t pending = __atomic_load_n(&open, __ATOMIC_SEQ_CST);
		const uint64_t before = __atomic_load_n(&last, __ATOMIC_SEQ_CST);
		// Read after `last`, so the difference cannot wrap around
		const uint64_t now = clock();
		if (now - before >= (pending ? stale : quiet))
			return true;
		end();
		return false;
	}

	void end() {
		__atomic_store_n(&own, 0U, __ATOMIC_SEQ_CST);
	}
};

#endif /* kern_igfx_pcode_hpp */
