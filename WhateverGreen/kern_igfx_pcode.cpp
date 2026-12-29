//
//  kern_igfx_pcode.cpp
//  WhateverGreen
//
//  What goes through the pcode mailbox: SAGV, IPC, the ring frequency table and the efficient frequency.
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

// i915 gen6_update_ring_freq(): one pcode write for every GT ratio from RP0 down to RPn. Runs from the PM notification, a
// few ratios at a time. A ratio the pcode rejects is skipped, as in i915, which does not look at the result.
void IGFX::PcodeClient::programRingTable() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	if (__atomic_load_n(&ringFailed, __ATOMIC_RELAXED))
		return;
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = rps.powerKey(epoch);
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
		const uint32_t caps = rps.readCaps(controller), rp0 = caps & 0xFF, rpn = (caps >> 16) & 0xFF;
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
			rps.publish("weg-ring-frequency-table", status);
			__atomic_store_n(&ringDone, 1U, __ATOMIC_RELEASE);
		}
		__atomic_store_n(&ringNext, wait ? now + wait : 0, __ATOMIC_RELAXED);
		callbackIGFX->endAccess();
	}
	__atomic_store_n(&ringBusy, 0U, __ATOMIC_RELEASE);
}

// i915 gen6_rps_init(): HSW_PCODE_DYNAMIC_DUTY_CYCLE_CONTROL answers the efficient ratio (50 MHz units) in bits 15:8. The
// value belongs to the chip, so one answer is enough
void IGFX::PcodeClient::readEfficientRatio() {
	auto &rps = callbackIGFX->modRPSControlPatch;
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
		const uint32_t rp1 = (rps.readCaps(controller) >> 8) & 0xFF;
		if (result[0] == 'o') {
			const uint32_t ratio = (data >> 8) & 0xFF;
			SYSLOG(log, "efficient frequency: %u MHz from the pcode, the fused RP1 is %u MHz", ratio * 50, rp1 * 50);
			rps.publish("weg-rps-efficient-mhz", ratio * 50);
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
uint32_t IGFX::PcodeClient::memoryChannels(void *controller) {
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
uint32_t IGFX::PcodeClient::filterPcodeData(void *controller, uint32_t value) {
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
void IGFX::PcodeClient::observeWatermark(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch.pcodeClient;
	callbackIGFX->writeRegister32(controller, address, value);
	if ((value & (1U << 31)) && __atomic_load_n(&self.latencyRaised, __ATOMIC_ACQUIRE) == 3)
		__atomic_fetch_or(&self.ipcPipes, 1U << ((address - PlaneWatermarkA) / 0x1000), __ATOMIC_ACQ_REL);
}

// Passes Apple's write of DISP_ARB_CTL2 through with the IPC bit WhateverGreen decided on
void IGFX::PcodeClient::keepIPC(void *controller, uint32_t address, uint32_t value) {
	const uint32_t want = __atomic_load_n(&callbackIGFX->modRPSControlPatch.pcodeClient.ipcWant, __ATOMIC_ACQUIRE);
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
void IGFX::PcodeClient::manageIPC() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	const uint64_t now = mach_absolute_time();
	const auto epoch = callbackIGFX->token();
	const uint64_t key = rps.powerKey(epoch);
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
		rps.publish("weg-ipc-state", status);
	}
	__atomic_store_n(&ipcBusy, 0U, __ATOMIC_RELEASE);
}

// igfxpwr=2048: i915 enables SAGV only while the watermarks tolerate its block time (skl_watermark.c: a single
// pipe, every plane able to enable watermarks for latencies >= the SAGV block time, no interlace), otherwise
// the display engine underruns or the system hangs. WhateverGreen cannot know Apple's watermarks, so this only
// reports what the framebuffer asks the pcode for and passes every write through unchanged.
void IGFX::PcodeClient::observePcode(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch.pcodeClient;
	auto &rps = callbackIGFX->modRPSControlPatch;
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
			rps.publish("weg-sagv-state", "left alone: the framebuffer controls SAGV itself");
		}
		// Report each distinct request once: bit 0 = enable (3), bit 1 = disable (0), bit 2 = anything else
		const uint32_t bit = data == 3 ? 1U : (data == 0 ? 2U : 4U);
		if ((callbackIGFX->powerOptions & ReportSAGV) && !(__atomic_fetch_or(&self.sagvSeen, bit, __ATOMIC_ACQ_REL) & bit)) {
			const char *what = bit == 1 ? "enables SAGV" : (bit == 2 ? "requests SAGV disabled" : "writes an unknown SAGV value");
			SYSLOG(log, "the framebuffer %s (pcode mailbox 0x%x, data 0x%x)", what, value, data);
			rps.publish("weg-sagv-report", what);
		}
	}
	// A request of WhateverGreen that is running takes some 10 us, at most 2 ms unless its thread is interrupted
	unsigned waits = 0;
	self.pcode.apple(address == PcodeMailbox, [] { return mach_absolute_time(); },
		[&] { IODelay(10); return ++waits < 2000; },
		[&] { callbackIGFX->writeRegister32(controller, address, value); });
}

// Only changes are published; the string literals make the pointer comparison enough
void IGFX::PcodeClient::setSAGVStatus(const char *status) {
	auto &rps = callbackIGFX->modRPSControlPatch;
	if (status != sagvPublished) {
		sagvPublished = status;
		rps.publish("weg-sagv-state", status);
	}
}

// One pcode request, as i915 snb_pcode_read() and snb_pcode_write(): the input goes to DATA0 and the answer comes back
// there. The mailbox must be idle (bit 31 clear) before and answers by clearing bit 31 and putting the error code into
// bits 7:0. Returns "busy" (nothing was sent), "timeout", "unsupported", "rejected" or "ok".
const char *IGFX::PcodeClient::pcodeRequest(void *controller, uint32_t command, uint32_t &data, bool native) {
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
const char *IGFX::PcodeClient::pcodeSAGV(void *controller, bool enable, bool native) {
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
void IGFX::PcodeClient::checkSAGVKey(uint64_t key) {
	if (key == sagvKey)
		return;
	__atomic_store_n(&sagvState, 0U, __ATOMIC_RELEASE); // the pcode forgets the setting over sleep and GT resets
	wmLatencyValid = false;
	__atomic_store_n(&sagvKey, key, __ATOMIC_RELEASE);
}

// i915 intel_sagv_pre_plane_update(): SAGV goes off before the display needs it off. The framebuffer enables a pipe with
// bit 31 of PIPECONF (bits 22:21 interlace); the write goes out once SAGV is off. manageSAGV() turns SAGV on again when
// the new configuration allows it.
void IGFX::PcodeClient::filterPipeConf(void *controller, uint32_t address, uint32_t value) {
	auto &self = callbackIGFX->modRPSControlPatch.pcodeClient;
	if (self.sagv && (value & (1U << 31))) {
		const uint32_t current = callbackIGFX->nativeReadRegister32(controller, address);
		if (current == UINT32_MAX || !(current & (1U << 31)) || ((value & ~current) & (3U << 21)))
			self.prepareSAGV(controller);
	}
	callbackIGFX->writeRegister32(controller, address, value);
}

void IGFX::PcodeClient::prepareSAGV(void *controller) {
	auto &rps = callbackIGFX->modRPSControlPatch;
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
	checkSAGVKey(rps.powerKey(callbackIGFX->token()));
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
IGFX::PcodeClient::WmCheck IGFX::PcodeClient::sagvWatermarks(void *controller, unsigned pipe, unsigned &level, unsigned &latency) {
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
void IGFX::PcodeClient::manageSAGV() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	if (__atomic_load_n(&sagvStandDown, __ATOMIC_ACQUIRE))
		return;
	const uint64_t now = mach_absolute_time();
	if (now < __atomic_load_n(&sagvNext, __ATOMIC_RELAXED) &&
		rps.powerKey(callbackIGFX->token()) == __atomic_load_n(&sagvKey, __ATOMIC_ACQUIRE))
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
		checkSAGVKey(rps.powerKey(epoch));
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
