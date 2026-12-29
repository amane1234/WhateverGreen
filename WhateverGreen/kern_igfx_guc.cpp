//
//  kern_igfx_guc.cpp
//  WhateverGreen
//
//  GuC scheduling with the firmware of Intel (igfxfw=1): loading, sleep and wake, recovery from a GPU hang.
//

#include "kern_igfx.hpp"
#include "kern_guc.hpp"
#include "kern_igfx_kexts.hpp"
#include "kern_igfx_uuid.hpp"

#include <Headers/kern_api.hpp>
#include <Headers/kern_cpu.hpp>
#include <Headers/kern_file.hpp>

#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread_call.h>

// GDRST, the bits of i915: 0 is the whole GPU, 5 is GuC
static void resetGPUDomain(uint8_t *mmio, uint32_t domain) {
	auto gdrst = reinterpret_cast<volatile uint32_t *>(mmio + 0x941C);
	*gdrst = domain;
	for (size_t i = 0; i < 500 && (*gdrst & domain); i++)
		IODelay(10);
	if (*gdrst & domain)
		SYSLOG("igfx", "reset %X did not finish", domain);
}

bool IGFX::wrapLoadGuCBinary(void *that, bool flag) {
	bool r = false;
	DBGLOG("igfx", "attempting to load firmware for %d scheduler for cpu gen %d",
		   callbackIGFX->fwLoadMode, BaseDeviceInfo::get().cpuGeneration);

	// i915 resets GuC before every load, Apple never does. ForceWake is held until GuC is set up, as i915 does.
	// SafeForceWake is solved past Mojave only, as the offsets are
	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(callbackIGFX->orgSafeForceWake);
	void *accelerator = nullptr;
	uint8_t *mmio = nullptr;
	if (forceWake) {
		accelerator = getMember<void *>(that, 0x38);
		mmio = getMember<uint8_t *>(accelerator, 0x11F8);
		forceWake(accelerator, true, 7);
	}

	// i915 tries the load up to three times on Gen9, with a reset before each one
	for (uint32_t attempt = 1; ; attempt++) {
		if (mmio)
			resetGPUDomain(mmio, 1U << 5); // GEN9_GRDOM_GUC

		if (callbackIGFX->firmwareSizePointer)
			callbackIGFX->performingFirmwareLoad = true;

		r = FunctionCast(wrapLoadGuCBinary, callbackIGFX->orgLoadGuCBinary)(that, flag);
		SYSLOG("igfx", "loadGuCBinary returned %d on attempt %u", r, attempt);

		callbackIGFX->performingFirmwareLoad = false;
		if (r || !mmio || attempt == 3)
			break;
	}

	if (r && mmio) {
		// The reset drops what IGHardwareGuC::initInterrupts wrote before the load. i915 writes these after
		// it (guc_interrupts_capture), here with the values of Apple
		*reinterpret_cast<volatile uint32_t *>(mmio + 0xC550) = 0xFFEEFFEE; // GUC_BCS_RCS_IER
		*reinterpret_cast<volatile uint32_t *>(mmio + 0xC554) = 0xFFFFFFEE; // GUC_VCS2_VCS1_IER
		*reinterpret_cast<volatile uint32_t *>(mmio + 0xC558) = 0xFFFFFFEE; // GUC_WD_VECS_IER
		// GUC_MAX_IDLE_COUNT, i915 sets it with its RC6 setup, Apple never writes it
		*reinterpret_cast<volatile uint32_t *>(mmio + 0xC3E4) = 0xA;
		callbackIGFX->gucMMIO = mmio;
	}

	// i915 4.19 sends SAMPLE_FORCEWAKE (action 6, render and media) before it enables GuC submission,
	// Apple never does. Sent after every firmware load
	if (r && callbackIGFX->orgHostToGuCAction) {
		uint32_t status = 0;
		reinterpret_cast<bool (*)(void *, uint32_t, uint32_t, int, uint32_t *)>(callbackIGFX->orgHostToGuCAction)(that, 6, 3, 1500, &status);
		if (status != 0xF0000000)
			SYSLOG("igfx", "GuC did not accept SAMPLE_FORCEWAKE, status %08X", status);
#ifdef DEBUG
		callbackIGFX->gucForceWakeStatus = status;
#endif
	}

	if (accelerator)
		forceWake(accelerator, false, 7);

#ifdef DEBUG
	if (r && callbackIGFX->orgGetVirtualAddress && callbackIGFX->orgSafeForceWake) {
		callbackIGFX->gucProbeObject = that; // a new one after wake
		if (!callbackIGFX->gucProbeCall)
			callbackIGFX->gucProbeCall = thread_call_allocate(probeGuC, nullptr);
		if (callbackIGFX->gucProbeCall)
			scheduleGuCProbe(2);
	}
#endif

	return r;
}

static mach_vm_address_t orgRoutedHostToGuC, gucSafeForceWake;

#ifdef DEBUG
// shortcut: the last commands to GuC and what it answered, for the black screen after wake. Log flush
// acknowledgements (0x30) would crowd out the rest, they are only counted
static struct GuCCommand {
	uint32_t ms, action, data, status, freeDoorbells, awake;
} gucCommands[48];
static uint32_t gucCommandCount, gucFlushCount;
#endif

// i915 takes ForceWake around every command to GuC (intel_guc_send_mmio), Apple around none. After sleep nothing
// else keeps the GT awake: the command is lost, the answer reads 0 and no doorbell is allocated
static bool wrapHostToGuC(void *that, uint32_t action, uint32_t data, int timeout, uint32_t *status) {
	auto call = reinterpret_cast<bool (*)(void *, uint32_t, uint32_t, int, uint32_t *)>(orgRoutedHostToGuC);
	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucSafeForceWake);
	auto accelerator = getMember<void *>(that, 0x38);
	uint32_t response = 0;
	forceWake(accelerator, true, 7);
#ifdef DEBUG
	GuCCommand *entry = nullptr;
	if (action == 0x30) {
		__atomic_fetch_add(&gucFlushCount, 1, __ATOMIC_RELAXED);
	} else {
		entry = &gucCommands[__atomic_fetch_add(&gucCommandCount, 1, __ATOMIC_RELAXED) % arrsize(gucCommands)];
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
		auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
		*entry = {static_cast<uint32_t>(ns / 1000000), action, data, UINT32_MAX /* still waiting */,
			getMember<uint32_t>(that, 0xEC), *reinterpret_cast<volatile uint32_t *>(mmio + 0x130044)};
	}
#endif
	bool r = call(that, action, data, timeout, &response);
#ifdef DEBUG
	if (entry)
		entry->status = response;
#endif
	forceWake(accelerator, false, 7);
	if (status)
		*status = response;
	return r;
}

// Recovery from a GPU hang. IGScheduler4 cannot tell which context is on an engine (getActiveContexts returns
// nothing) and does nothing on a reset, so Apple skips the restart and the screen freezes. Keep what was
// submitted, name the hung context, and after the reset by Apple reset the whole GPU, start it again as on
// wake and submit the unfinished work again. Offsets are of 24H232
static struct GuCRecovery {
	// The three vtable slots are zero unless everything below was resolved
	mach_vm_address_t push, activeContexts, processReset, contextFree;
	mach_vm_address_t beginReset, endReset, resetRing, resubmitStamp, startEngine, disableCollector, forceWake, bufferAddress;
	// Apple's engine reset, routed for the one through GuC
	mach_vm_address_t resetEngine;
	// Set while Apple's engine reset runs with GuC having done the reset
	bool byGuC;
	uint64_t byGuCTime;
	uint32_t byGuCCount, byGuCEngine;
	IOSimpleLock *lock;
	void *hung, *replay;
	uint64_t lastTime;
	// shortcut: only submissions with a stamp, the last 512 of them. The tail of the next one of the same
	// context covers those without
	GuCSubmissions submitted;
	// The ring interrupt masks at the hang
	uint32_t interruptMask[4];
	// The last recovery, for the probe
	uint32_t count, engine, ringStart, stamp, replayed;
	bool started;
} gucRecovery;

// The interrupt mask registers of the four rings. A reset of the GPU masks everything again, while
// IGInterruptBridge counts what it has enabled and writes a mask only when a count leaves zero. Without
// putting the masks back, whoever waits for a stamp never wakes up and the display stops updating
static constexpr uint32_t GuCRingIMR[] {0x20A8, 0x120A8, 0x220A8, 0x1A0A8};

static void gucRestoreInterrupts(void *accelerator) {
	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
	for (size_t i = 0; i < arrsize(GuCRingIMR); i++)
		*reinterpret_cast<volatile uint32_t *>(mmio + GuCRingIMR[i]) &= gucRecovery.interruptMask[i];
}

// Whether the GPU has not written this stamp yet. The stamps are those of the event machine
static bool gucUnfinished(void *accelerator, const GuCSubmissions::Entry &submission) {
	auto stamps = getMember<volatile uint32_t **>(getMember<void *>(accelerator, 0x380), 0x28);
	return static_cast<int32_t>(*stamps[submission.index] - submission.stamp) < 0;
}

// Apple sends pmNotify, on which its own requests for a GPU clock and the power features of WhateverGreen ride,
// from the execlist command streamer only. Do what submitExecList does from the submissions to GuC: ask, write
// the answer to RPNSWREQ and ask again while the GPU works: every 40 ms, or 100 ms while the interrupts of
// igfxrpsc=7 drive the clock and a submission wakes it
static struct {
	thread_call_t call;
	bool (*drivesGT)(); // whether igfxrpsc=7 writes the request itself
	void *accelerator;
	uint32_t type;    // of the context submitted last on the render engine, an argument of the notification
	uint32_t pushes, pending, asleep;
	// Between two notifications
	uint32_t interval;
	// Of the last tick
	uint32_t seen, rc6, idle;
	uint64_t time;
	// For the probe
	uint32_t count, busy, request;
} gucNotify;

// With the screen off the framebuffer enters DC6 and turns all GPU interrupts off once the accelerator's dpsm timer
// finds IGScheduler::isGpuIdle, until dpsmKickTimer reports work. isGpuIdle of IGScheduler4 reads what Apple's GuC
// writes, and its submissions report nothing. Report each as the host scheduler does, and call the GPU idle as
// i915 intel_engine_is_idle does
static struct {
	mach_vm_address_t original, kick; // both or neither
	uint32_t pushing;
	uint64_t lastPush; // mach time
	// Answers, busy and idle, of Apple's isGpuIdle and of the one used
	uint32_t apple[2], ours[2];
} gucIdle;

bool IGFX::gucClockSubmitted() {
	return callbackIGFX->modRPSControlPatch.interruptRPS.gucSubmitted();
}

// Only one call is ever queued or running
static void gucNotifyKick() {
	if (!__atomic_exchange_n(&gucNotify.pending, 1, __ATOMIC_ACQ_REL))
		thread_call_enter(gucNotify.call);
}

static void gucNotifyTick(thread_call_param_t, thread_call_param_t) {
	// Nothing while the GPU sleeps or is being started again after a hang
	if (__atomic_load_n(&gucNotify.asleep, __ATOMIC_ACQUIRE) || gucRecovery.replay) {
		gucNotify.time = 0;
		__atomic_store_n(&gucNotify.pending, 0, __ATOMIC_RELEASE);
		return;
	}

	auto accelerator = gucNotify.accelerator;
	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
	auto pushes = __atomic_load_n(&gucNotify.pushes, __ATOMIC_ACQUIRE);

	// The host scheduler measures the load from the context status events, which GuC gets instead. Take the
	// time out of RC6, its counter counts 1.28 us. Full load after a pause, as Apple's timer assumes
	uint32_t rc6 = *reinterpret_cast<volatile uint32_t *>(mmio + 0x138108);
	uint64_t now = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	uint64_t busy = 100;
	if (gucNotify.time && now > gucNotify.time) {
		uint64_t resting = static_cast<uint64_t>(rc6 - gucNotify.rc6) * 1280 * 100 / (now - gucNotify.time);
		busy = resting < 100 ? 100 - resting : 0;
	}
	gucNotify.rc6 = rc6;
	gucNotify.time = now;

	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucRecovery.forceWake);
	forceWake(accelerator, true, 7);
	// The framebuffer's pmNotifyWrapper, WhateverGreen's own handling included
	auto notify = getMember<int (*)(uint32_t, uint32_t, uint64_t *, uint32_t *)>(getMember<void *>(accelerator, 0xDE0), 0x48);
	uint64_t load = busy;
	uint32_t request = 0;
	// igfxrpsc=7 writes the register itself, its later request would be lost here
	if (!notify(gucNotify.type, 1, &load, &request) && request && !gucNotify.drivesGT()) {
		*reinterpret_cast<volatile uint32_t *>(mmio + 0xA008) = request;
		gucNotify.request = request;
	}
	forceWake(accelerator, false, 7);
	gucNotify.busy = static_cast<uint32_t>(busy);
	gucNotify.count++;

	gucNotify.idle = pushes != gucNotify.seen || busy > 5 ? 0 : gucNotify.idle + 1;
	gucNotify.seen = pushes;
	const uint32_t interval = __atomic_load_n(&gucNotify.interval, __ATOMIC_RELAXED);
	// 200 ms of idle ends the calls
	if (gucNotify.idle < 200 / interval) {
		uint64_t deadline = 0;
		clock_interval_to_deadline(interval, kMillisecondScale, &deadline);
		thread_call_enter_delayed(gucNotify.call, deadline);
		return;
	}
#ifdef DEBUG
	if (gucIdle.original) {
		char text[96];
		snprintf(text, sizeof(text), "apple busy %u idle %u, used busy %u idle %u", gucIdle.apple[0], gucIdle.apple[1],
			gucIdle.ours[0], gucIdle.ours[1]);
		static_cast<IOService *>(accelerator)->setProperty("weg-guc-idle", text);
	}
#endif
	gucNotify.time = 0;
	__atomic_store_n(&gucNotify.pending, 0, __ATOMIC_RELEASE);
	// A submission in between saw the call still pending
	if (__atomic_load_n(&gucNotify.pushes, __ATOMIC_ACQUIRE) != pushes)
		gucNotifyKick();
}

static bool gucPush(void *that, void *context, uint32_t tail, uint32_t unused, bool stamped, bool flag) {
	auto push = reinterpret_cast<bool (*)(void *, void *, uint32_t, uint32_t, bool, bool)>(gucRecovery.push);
	if (!gucIdle.kick)
		return push(that, context, tail, unused, stamped, flag);
	__atomic_fetch_add(&gucIdle.pushing, 1, __ATOMIC_ACQ_REL);
	// Before the GPU can finish the work, so that its interrupt is on by then
	reinterpret_cast<void (*)(void *)>(gucIdle.kick)(getMember<void *>(that, 0x10));
	bool r = push(that, context, tail, unused, stamped, flag);
	__atomic_store_n(&gucIdle.lastPush, mach_absolute_time(), __ATOMIC_RELEASE);
	__atomic_fetch_sub(&gucIdle.pushing, 1, __ATOMIC_ACQ_REL);
	return r;
}

// Every submitted stamp written and every ring stopped
static bool gucEnginesIdle(void *accelerator) {
	bool idle = true;
	IOSimpleLockLock(gucRecovery.lock);
	for (uint32_t i = gucRecovery.submitted.oldest(); i < gucRecovery.submitted.count && idle; i++)
		idle = !gucUnfinished(accelerator, gucRecovery.submitted.at(i));
	IOSimpleLockUnlock(gucRecovery.lock);
	if (!idle)
		return false;

	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
	auto read = [mmio](uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(mmio + reg); };
	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucRecovery.forceWake);
	forceWake(accelerator, true, 7);
	// As ring_is_idle of i915: HEAD caught up with TAIL, and MODE_IDLE in MI_MODE
	for (size_t i = 0; i < arrsize(GuCRingIMR) && idle; i++) {
		uint32_t ring = GuCRingIMR[i] - 0xA8;
		idle = (read(ring + 0x34) & 0x1FFFFC) == (read(ring + 0x30) & 0x1FFFF8) && (read(ring + 0x9C) & 0x200);
	}
	forceWake(accelerator, false, 7);
	return idle;
}

static bool wrapGuCIsGpuIdle(void *that) {
	bool apple = reinterpret_cast<bool (*)(void *)>(gucIdle.original)(that);
	bool idle = !__atomic_load_n(&gucIdle.pushing, __ATOMIC_ACQUIRE);
	if (idle) {
		uint64_t since = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - __atomic_load_n(&gucIdle.lastPush, __ATOMIC_ACQUIRE), &since);
		idle = since > 50 * NSEC_PER_MSEC && gucEnginesIdle(getMember<void *>(that, 0x10));
	}
	gucIdle.apple[apple]++;
	gucIdle.ours[idle]++;
	return idle;
}

static bool wrapGuCPush(void *that, void *context, uint32_t tail, uint32_t unused, bool stamped, bool flag) {
	// Without GuC, after it did not load again, Apple would dereference a null pointer
	if (!getMember<void *>(that, 0x478))
		return false;
	if (stamped) {
		auto stamp = getMember<uint32_t>(getMember<void *>(context, 0x98), 0x44);
		auto index = getMember<uint32_t>(getMember<void *>(context, 0xA0), 0x20);
		IOSimpleLockLock(gucRecovery.lock);
		gucRecovery.submitted.add({context, tail, stamp, index, flag});
		IOSimpleLockUnlock(gucRecovery.lock);
	}
	bool r = gucPush(that, context, tail, unused, stamped, flag);
	// Not from here: WhateverGreen's handling writes to the registry, among others
	if (gucNotify.call) {
		if (!getMember<uint8_t>(context, 0x62))
			gucNotify.type = getMember<uint8_t>(context, 0x66);
		gucNotify.accelerator = getMember<void *>(that, 0x10);
		__atomic_fetch_add(&gucNotify.pushes, 1, __ATOMIC_RELEASE);
		__atomic_store_n(&gucNotify.interval, IGFX::gucClockSubmitted() ? 100 : 40, __ATOMIC_RELAXED);
		gucNotifyKick();
	}
	return r;
}

static void wrapGuCContextFree(void *that) {
	IOSimpleLockLock(gucRecovery.lock);
	gucRecovery.submitted.forget(that);
	if (gucRecovery.hung == that)
		gucRecovery.hung = nullptr;
	IOSimpleLockUnlock(gucRecovery.lock);
	reinterpret_cast<void (*)(void *)>(gucRecovery.contextFree)(that);
}

// Asked by IGAccelEventMachine::eventTimeout when a stamp did not arrive in time
static void wrapGuCActiveContexts(void *that, uint32_t engine, void **context, uint64_t *runtime, void **next) {
	*context = nullptr;
	*runtime = 0; // none means Apple resets right away
	*next = nullptr;

	uint64_t now = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	// The timeouts left from the same hang follow a recovery, while the replayed work still runs
	if (engine >= 4 || (gucRecovery.lastTime && now - gucRecovery.lastTime < 5 * NSEC_PER_SEC))
		return;

	// RING_START of the engines in the order of IGHwCsType: render, video, blitter, video enhancement
	static constexpr uint32_t RingStart[] {0x2038, 0x12038, 0x22038, 0x1A038};
	auto accelerator = getMember<void *>(that, 0x10);
	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucRecovery.forceWake);
	forceWake(accelerator, true, 7);
	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
	uint32_t start = *reinterpret_cast<volatile uint32_t *>(mmio + RingStart[engine]);
	for (size_t i = 0; i < arrsize(GuCRingIMR); i++)
		gucRecovery.interruptMask[i] = *reinterpret_cast<volatile uint32_t *>(mmio + GuCRingIMR[i]);
	forceWake(accelerator, false, 7);

	// The hung context is the one with unfinished work whose ring the engine has loaded. After a reset by GuC an
	// engine which does not run again has none loaded, take its oldest work then for the reset of the whole GPU
	const bool again = gucRecovery.byGuCTime && now - gucRecovery.byGuCTime < 60 * NSEC_PER_SEC && engine == gucRecovery.byGuCEngine;
	auto bufferAddress = reinterpret_cast<uint64_t (*)(void *)>(gucRecovery.bufferAddress);
	const GuCSubmissions::Entry *oldest = nullptr;
	IOSimpleLockLock(gucRecovery.lock);
	for (uint32_t i = gucRecovery.submitted.oldest(); i < gucRecovery.submitted.count && !*context; i++) {
		auto &s = gucRecovery.submitted.at(i);
		if (!s.context || !gucUnfinished(accelerator, s) || getMember<uint8_t>(s.context, 0x62) != engine)
			continue;
		if (static_cast<uint32_t>(bufferAddress(getMember<void *>(getMember<void *>(s.context, 0x98), 0x78))) == start) {
			*context = s.context;
			gucRecovery.stamp = s.stamp;
		} else if (again && !oldest) {
			oldest = &s;
		}
	}
	if (!*context && oldest) {
		*context = oldest->context;
		gucRecovery.stamp = oldest->stamp;
	}
	gucRecovery.hung = *context;
	IOSimpleLockUnlock(gucRecovery.lock);

	gucRecovery.engine = engine;
	gucRecovery.ringStart = start;
	SYSLOG("igfx", "GPU hang on engine %u, ring start %08X, context %s", engine, start, *context ? "found" : "not found");
}

// Submit the unfinished work again, of one engine or of all
static void gucResubmit(void *scheduler, void *hung, uint32_t engine) {
	auto accelerator = getMember<void *>(scheduler, 0x10);
	IOSimpleLockLock(gucRecovery.lock);
	uint32_t i = gucRecovery.submitted.oldest();
	const uint32_t end = gucRecovery.submitted.count;
	IOSimpleLockUnlock(gucRecovery.lock);
	// Only what was there at the start: the other engines run on after a reset by GuC, and so do their submissions
	for (; i < end; i++) {
		GuCSubmissions::Entry s {};
		IOSimpleLockLock(gucRecovery.lock);
		const bool replay = gucRecovery.submitted.replay(i, end, hung, s);
		IOSimpleLockUnlock(gucRecovery.lock);
		if (!replay || (engine != UINT32_MAX && getMember<uint8_t>(s.context, 0x62) != engine) || !gucUnfinished(accelerator, s))
			continue;
		// The ring of the hung context is empty now, write only the stamp so that the waiters go on
		if (s.context == hung)
			reinterpret_cast<void (*)(void *, uint32_t, uint32_t *)>(gucRecovery.resubmitStamp)(getMember<void *>(s.context, 0x98), s.stamp, &s.tail);
		gucPush(scheduler, s.context, s.tail, 0, true, s.flag);
		gucRecovery.replayed++;
	}
}

// Called at the end of IGHardwareRingBuffer::resetGraphicsEngine, after Apple or GuC has reset the engine
static void wrapGuCProcessReset(void *that, uint32_t engine, void *context) {
	// The original does nothing
	if (!context || context != gucRecovery.hung)
		return;
	gucRecovery.hung = nullptr;

	auto accelerator = getMember<void *>(that, 0x10);
	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucRecovery.forceWake);
	forceWake(accelerator, true, 7);
	// i915 resets the whole GPU when it cannot reset one engine. It also stops what GuC put on the others
	if (!gucRecovery.byGuC)
		resetGPUDomain(getMember<uint8_t *>(accelerator, 0x11F8), 1U << 0);

	// Drop the hung batch: the steps of Apple's host scheduler
	reinterpret_cast<void (*)(void *)>(gucRecovery.beginReset)(context);
	reinterpret_cast<void (*)(void *)>(gucRecovery.resetRing)(getMember<void *>(context, 0x98));
	reinterpret_cast<void (*)(void *)>(gucRecovery.endReset)(context);

	// GuC reset this engine only and the others run on, nothing is started again
	if (gucRecovery.byGuC) {
		gucRecovery.replayed = 0;
		gucRestoreInterrupts(accelerator);
		gucResubmit(that, context, engine);
		forceWake(accelerator, false, 7);
		absolutetime_to_nanoseconds(mach_absolute_time(), &gucRecovery.lastTime);
		gucRecovery.byGuCTime = gucRecovery.lastTime;
		gucRecovery.byGuCEngine = engine;
		gucRecovery.byGuCCount++;
		SYSLOG("igfx", "GPU hang recovery: GuC reset engine %u, %u submissions replayed", engine, gucRecovery.replayed);
		return;
	}

	// Start over as on wake. The garbage collector counts how often it is enabled
	reinterpret_cast<void (*)(void *)>(gucRecovery.disableCollector)(getMember<void *>(accelerator, 0x1210));
	gucRecovery.replay = context;
	gucRecovery.replayed = 0;
	auto vtable = *reinterpret_cast<mach_vm_address_t **>(that);
	reinterpret_cast<void (*)(void *)>(vtable[0x120 / 8])(that); // systemDidWake, that is wrapSystemDidWake
	gucRecovery.started = reinterpret_cast<bool (*)(void *)>(gucRecovery.startEngine)(accelerator);
	gucRecovery.replay = nullptr;
	gucRestoreInterrupts(accelerator); // once more, after all that startGraphicsEngine writes
	forceWake(accelerator, false, 7);

	absolutetime_to_nanoseconds(mach_absolute_time(), &gucRecovery.lastTime);
	gucRecovery.count++;
	SYSLOG("igfx", "GPU hang recovery %u: started %d, %u submissions replayed", gucRecovery.count, gucRecovery.started, gucRecovery.replayed);
}

// Right after GuC has loaded again, before anything new is submitted, or the stamps would go backwards
static void gucReplay(void *scheduler) {
	auto hung = gucRecovery.replay;
	if (!hung)
		return;
	gucRecovery.replay = nullptr;

	gucRestoreInterrupts(getMember<void *>(scheduler, 0x10)); // before the replayed work can finish
	gucResubmit(scheduler, hung, UINT32_MAX);
}

// i915 4.19 gives GuC an Additional Data Struct and tells it about sleep, Apple does neither. One buffer holds
// what intel_guc_ads.c builds, a golden context and the page for ENTER and EXIT_S_STATE
static constexpr uint32_t GuCPolicies = 64;                          // struct guc_ads is 16 dwords
static constexpr uint32_t GuCRegState = GuCPolicies + 648;           // policy[4 priorities][5 engines] and 22 dwords
static constexpr uint32_t GuCSaveSpace = GuCRegState + 2128;         // 6 register sets and 5 white lists
static constexpr uint32_t GuCGolden = 11 * PAGE_SIZE;                // after 10 pages of save space
static constexpr uint32_t GuCShared = GuCGolden + 22 * PAGE_SIZE;    // a render context of Gen9
static constexpr uint32_t GuCAdsSize = GuCShared + PAGE_SIZE;

static struct {
	void *buffer;
	uint32_t ads; // GPU address, zero without it
	mach_vm_address_t finishAllStamps;
	bool slept;
} gucPower;

static void gucCreateAds(void *accelTask, mach_vm_address_t withOptions, mach_vm_address_t gpuAddress) {
	gucPower.buffer = reinterpret_cast<void *(*)(void *, unsigned long, unsigned int, unsigned int)>(withOptions)(accelTask, GuCAdsSize, 2, 0);
	if (!gucPower.buffer) {
		SYSLOG("igfx", "no memory for the GuC ADS");
		return;
	}
	auto data = static_cast<uint8_t **>(gucPower.buffer)[7];
	bzero(data, GuCAdsSize);
	auto base = static_cast<uint32_t>(reinterpret_cast<uint64_t (*)(void *)>(gpuAddress)(gucPower.buffer));

	auto ads = reinterpret_cast<uint32_t *>(data);
	ads[0] = base + GuCRegState;
	ads[1] = base + GuCSaveSpace;
	// Zeroes, as Apple has no context yet when GuC loads. Filled before GuC is asked to reset an engine
	ads[2] = base + GuCGolden;
	ads[3] = base + GuCPolicies;
	// Size of the engine state that follows the status page and the 80 dwords of the execlist context
	for (uint32_t engine = 0; engine < 4; engine++) // no second video engine on GT2
		ads[7 + engine] = (engine == 0 ? 22 : 2) * PAGE_SIZE - PAGE_SIZE - 80 * sizeof(uint32_t);

	auto policies = reinterpret_cast<uint32_t *>(data + GuCPolicies);
	for (uint32_t i = 0; i < 4 * 5; i++) {
		policies[i * 7 + 0] = 1000000; // execution quantum in us
		policies[i * 7 + 2] = 500000;  // preemption time
		policies[i * 7 + 3] = 250000;  // fault time
	}
	policies[140] = 500000; // DPC promote time
	policies[141] = 1;      // valid
	policies[142] = 15;     // work items per call

	// The white lists are empty, only say where the registers of each engine are
	static constexpr uint32_t RingBase[] {0x2000, 0x12000, 0x22000, 0x1A000};
	for (size_t engine = 0; engine < arrsize(RingBase); engine++)
		*reinterpret_cast<uint32_t *>(data + GuCRegState + 6 * 308 + engine * 56) = RingBase[engine] + 0x24D0;

	gucPower.ads = base;
}

// ENTER_S_STATE (0x501, D1) and EXIT_S_STATE (0x502, D0)
static void gucPowerState(void *guc, uint32_t action, uint32_t state) {
	auto accelerator = getMember<void *>(guc, 0x38);
	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucSafeForceWake);
	forceWake(accelerator, true, 7);
	// hostToGuCAction writes two dwords, the address of the shared page is the third
	*reinterpret_cast<volatile uint32_t *>(getMember<uint8_t *>(accelerator, 0x11F8) + 0xC188) = gucPower.ads + GuCShared;
	uint32_t status = 0;
	wrapHostToGuC(guc, action, state, 1500, &status);
	forceWake(accelerator, false, 7);
	if (status != 0xF0000000)
		SYSLOG("igfx", "GuC did not accept action %X, status %08X", action, status);
}

// i915 gives GuC the image of an idle render context to reload a reset engine from. Copy that of a context which
// has finished work and is not the hung one
static bool gucFillGolden(void *accelerator, void *hung) {
	bool filled = false;
	IOSimpleLockLock(gucRecovery.lock); // against the context being freed
	for (uint32_t i = gucRecovery.submitted.oldest(); i < gucRecovery.submitted.count && !filled; i++) {
		auto &s = gucRecovery.submitted.at(i);
		if (!s.context || s.context == hung || getMember<uint8_t>(s.context, 0x62) != 0 || gucUnfinished(accelerator, s))
			continue;
		// The image of a render context of Apple has 20 pages, the rest stays zero
		if (auto image = getMember<uint8_t **>(s.context, 0x88)) {
			lilu_os_memcpy(static_cast<uint8_t **>(gucPower.buffer)[7] + GuCGolden, image[7], 20 * PAGE_SIZE);
			filled = true;
		}
	}
	IOSimpleLockUnlock(gucRecovery.lock);
	return filled;
}

// Apple's engine reset saves a list of registers, writes GDRST and restores them. i915 with GuC asks GuC to
// reset the engine instead (intel_guc_reset_engine), so do that here and leave Apple's GDRST empty. When GuC
// cannot, or the engine hung again soon, Apple's reset runs as it is and wrapGuCProcessReset resets the whole GPU
static bool wrapGuCResetEngine(void *that, void *context) {
	auto original = reinterpret_cast<bool (*)(void *, void *)>(gucRecovery.resetEngine);
	auto engine = getMember<uint8_t>(that, 0x40);
	uint64_t now = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	if (!context || context != gucRecovery.hung || !gucPower.ads || engine >= 4 ||
		(gucRecovery.byGuCTime && now - gucRecovery.byGuCTime < 60 * NSEC_PER_SEC))
		return original(that, context);

	// With these flags Apple only clears a wait of the ring and does not reset
	auto accelerator = getMember<void *>(that, 0x10);
	auto guc = getMember<void *>(getMember<void *>(accelerator, 0x1208), 0x478);
	auto state = getMember<uint8_t *>(that, 0x8B8 + engine * 8);
	// Apple's list: the count, then at 0x10 entries of 0x24 bytes with the register first and whether it is masked at 8
	auto list = getMember<uint8_t *>(that, 0x70);
	static constexpr uint32_t Max = 128;
	if (!guc || (getMember<uint32_t>(state, 0xBC) & 0xC) || !list || getMember<uint64_t>(list, 0) > Max ||
		!gucFillGolden(accelerator, context)) {
		SYSLOG("igfx", "engine %u is not reset through GuC", engine);
		return original(that, context);
	}

	static constexpr uint32_t RingBase[] {0x2000, 0x12000, 0x22000, 0x1A000};
	// HWS_PGA, HWSTAM, MI_MODE and RING_MODE, the last two masked
	static constexpr uint32_t Own[] {0x80, 0x98, 0x9C, 0x29C};
	uint32_t regs[Max + arrsize(Own)], values[Max + arrsize(Own)];
	bool masked[Max + arrsize(Own)];
	auto count = static_cast<uint32_t>(getMember<uint64_t>(list, 0));
	auto entries = getMember<uint8_t *>(list, 0x10);
	for (uint32_t i = 0; i < count; i++) {
		regs[i] = getMember<uint32_t>(entries, i * 0x24);
		masked[i] = getMember<uint8_t>(entries, i * 0x24 + 8) != 0;
	}
	for (uint32_t i = 0; i < arrsize(Own); i++, count++) {
		regs[count] = RingBase[engine] + Own[i];
		masked[count] = i >= 2;
	}

	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucRecovery.forceWake);
	forceWake(accelerator, true, 7);
	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	for (uint32_t i = 0; i < count; i++)
		values[i] = *reg(regs[i]);

	// hostToGuCAction writes the action and the engine, the rest of intel_guc_reset_engine goes in here:
	// three zeroes, stage 0 and the shared page
	for (uint32_t i = 0; i < 4; i++)
		*reg(0xC188 + i * 4) = 0;
	*reg(0xC198) = gucPower.ads + GuCShared;
	uint32_t status = 0;
	wrapHostToGuC(guc, 3, engine, 1500, &status);
	for (uint32_t i = 0; i < count; i++)
		*reg(regs[i]) = masked[i] ? values[i] | 0xFFFF0000 : values[i];
	forceWake(accelerator, false, 7);

	if (status != 0xF0000000) {
		SYSLOG("igfx", "GuC did not reset engine %u, status %08X", engine, status);
		return original(that, context);
	}

	auto &domain = getMember<uint32_t>(that, 0x6C);
	auto saved = domain;
	domain = 0;
	gucRecovery.byGuC = true;
	bool r = original(that, context); // calls wrapGuCProcessReset
	gucRecovery.byGuC = false;
	domain = saved;
	return r;
}

#ifdef DEBUG
void IGFX::scheduleGuCProbe(uint32_t seconds) {
	uint64_t deadline = 0;
	clock_interval_to_deadline(seconds, kSecondScale, &deadline);
	thread_call_enter_delayed(static_cast<thread_call_t>(callbackIGFX->gucProbeCall), deadline);
}

// Every offset below is from AppleIntelKBLGraphics of 24H232. Only reads, but of a hung GPU and of
// objects that are not locked. Runs every 10 s and keeps the latest snapshots, to catch the hung state.
// shortcut: diagnostic for one experiment, remove it with the experiment
void IGFX::probeGuC(void *, void *) {
	static constexpr size_t Size = 128 * 1024;
	static char *out = nullptr;
	static size_t len = 0;
	static uint32_t shot = 0;

	auto guc = callbackIGFX->gucProbeObject;
	if (!out)
		out = Buffer::create<char>(Size);
	if (!out || !guc)
		return;
	// Start over before the next snapshot may not fit
	if (len > Size - 32 * 1024)
		len = 0;

	auto print = [](const char *format, auto... args) {
		if (len < Size - 1)
			len += snprintf(out + len, Size - len, format, args...);
		if (len > Size - 1)
			len = Size - 1;
	};
	auto save = []() {
		// The write does not truncate the file, so mark where this one ends
		size_t total = len + snprintf(out + len, Size - len, "== end\n");
		if (total > Size - 1)
			total = Size - 1;
		FileIO::writeBufferToFile("/var/log/weg-guc.txt", out, total, O_TRUNC | O_CREAT | FWRITE | O_NOFOLLOW, S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
	};
	auto address = [](void *buffer) {
		return buffer ? reinterpret_cast<uint8_t *(*)(void *)>(callbackIGFX->orgGetVirtualAddress)(buffer) : nullptr;
	};

	// Memory first: it is saved even if reading the registers of the hung GPU panics
	auto accelerator = getMember<void *>(guc, 0x38);
	auto count = getMember<uint32_t>(guc, 0x28);
	auto ids = getMember<uint32_t *>(guc, 0x30);
	auto entries = getMember<uint8_t *>(guc, 0x50);
	auto log = address(getMember<void *>(guc, 0x60));
	auto pool = address(getMember<void *>(guc, 0x68));
	uint32_t doorbells[8] {};
	uint32_t doorbellCount = 0;

	clock_sec_t seconds = 0;
	clock_usec_t microseconds = 0;
	clock_get_calendar_microtime(&seconds, &microseconds);
	print("== snapshot %u at %lu, %u contexts, forcewake status %08X\n", shot++, seconds, count, callbackIGFX->gucForceWakeStatus);
	for (uint32_t i = 0; ids && entries && pool && i < count && i < 64; i++) {
		uint32_t id = ids[i];
		if (id >= 0x400)
			continue;
		auto desc = pool + id * 0x112;
		auto queue = getMember<void *>(entries, id * 16);
		auto process = queue ? getMember<uint8_t *>(queue, 0x38) : nullptr;
		if (!process)
			continue;
		uint32_t head = getMember<uint32_t>(process, 0x0C), tail = getMember<uint32_t>(process, 0x10);
		if (i != 0 && head == 0 && tail == 0)
			continue;
		auto doorbell = getMember<uint32_t *>(desc, 0x0D);
		uint16_t doorbellId = getMember<uint16_t>(desc, 0x21);
		if (doorbellId < 0x100 && doorbellCount < arrsize(doorbells))
			doorbells[doorbellCount++] = doorbellId;
		print("ctx %u attr %02X priority %u doorbell %u status %u cookie %u | head %X tail %X wq_status %u error %X\n",
			id, getMember<uint8_t>(desc, 0xE1), getMember<uint32_t>(desc, 0xE2), doorbellId,
			doorbell ? doorbell[0] : 0, doorbell ? doorbell[1] : 0, head, tail,
			getMember<uint32_t>(process, 0x24), getMember<uint32_t>(process, 0x14));
		auto items = getMember<uint8_t *>(process, 0x18);
		if (items && tail < 0x2000) {
			auto item = reinterpret_cast<uint32_t *>(items + ((tail + 0x2000 - 16) & 0x1FF0));
			print("  last item %08X %08X %08X %08X\n", item[0], item[1], item[2], item[3]);
		}
		// Items GuC has not taken yet
		for (uint32_t offset = head, n = 0; items && offset < 0x2000 && offset != tail && n < 9; offset = (offset + 16) & 0x1FF0, n++) {
			auto item = reinterpret_cast<uint32_t *>(items + (offset & 0x1FF0));
			print("  pending %08X %08X %08X\n", item[0], item[1], item[2]);
		}
		for (uint32_t engine = 0; i == 0 && engine < 4; engine++) {
			auto lrc = desc + 0x23 + engine * 0x26;
			print("  engine %u desc %08X id %08X lrca %08X ring %08X\n", engine, getMember<uint32_t>(lrc, 0),
				getMember<uint32_t>(lrc, 4), getMember<uint32_t>(lrc, 0x0C), getMember<uint32_t>(lrc, 0x10));
		}
	}
	// Three 8-dword log buffer states: marker, marker, read, write, size, sampled write, flush flags, version
	for (uint32_t i = 0; log && i < 24; i += 8) {
		auto state = reinterpret_cast<uint32_t *>(log) + i;
		print("log %u: %08X %08X read %X write %X size %X %X %X %X\n", i / 8,
			state[0], state[1], state[2], state[3], state[4], state[5], state[6], state[7]);
	}
	print("%s", "params");
	for (uint32_t i = 0; i < 10; i++)
		print(" %08X", getMember<uint32_t>(guc, 0x8C + i * 4));
	print("%s", "\n");
	print("hang recoveries %u: engine %u, ring start %08X, stamp %u, started %d, replayed %u, by GuC %u\n", gucRecovery.count,
		gucRecovery.engine, gucRecovery.ringStart, gucRecovery.stamp, gucRecovery.started, gucRecovery.replayed, gucRecovery.byGuCCount);
	print("pm notifications %u, pushes %u, busy %u%%, type %u, request %08X\n", gucNotify.count, gucNotify.pushes,
		gucNotify.busy, gucNotify.type, gucNotify.request);
	auto commands = gucCommandCount;
	print("guc commands %u, flushes %u, free doorbells %08X\n", commands, gucFlushCount, getMember<uint32_t>(guc, 0xEC));
	for (uint32_t i = commands > arrsize(gucCommands) ? commands - arrsize(gucCommands) : 0; i < commands; i++) {
		auto &c = gucCommands[i % arrsize(gucCommands)];
		print("  %u ms: action %X data %X status %08X free %08X awake %X\n", c.ms, c.action, c.data, c.status, c.freeDoorbells, c.awake);
	}
	// What GuC itself logged right after a load. Its two 32 KB buffers follow the page with the states
	for (uint32_t b = 0; log && b < 2; b++) {
		auto state = reinterpret_cast<uint32_t *>(log) + b * 8;
		uint32_t read = state[2], written = state[3];
		if (read || written > 0x600)
			continue;
		auto data = reinterpret_cast<uint32_t *>(log + 0x1000 + b * 0x8000);
		for (uint32_t i = 0; i < written / 4; i++)
			print("%s %08X", i % 8 ? "" : (b ? "\nlog1:" : "\nlog0:"), data[i]);
		print("%s", "\n");
	}
	save();

	auto mmio = accelerator ? getMember<uint8_t *>(accelerator, 0x11F8) : nullptr;
	if (mmio) {
		auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(callbackIGFX->orgSafeForceWake);
		auto read = [mmio](uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(mmio + reg); };
		forceWake(accelerator, true, 7);
		static constexpr uint32_t Global[] {
			0xC000, 0xC050, 0xC064, 0xC340, 0xC3E4, 0xC4C8, 0xC550, 0xC554, 0xC558, 0x13816C, 0xA168, 0x4094, 0x40A0, 0x4B10, 0x4B14,
			0xA008, 0xA01C, 0x138108
		};
		for (auto reg : Global)
			print("reg %05X = %08X\n", reg, read(reg));
		for (uint32_t i = 0; i < 16; i++)
			print("scratch %2u = %08X\n", i, read(0xC180 + i * 4));
		for (uint32_t i = 0; i < doorbellCount; i++)
			print("doorbell %u = %08X %08X\n", doorbells[i], read(0x1000 + doorbells[i] * 8), read(0x1004 + doorbells[i] * 8));
		// Render, blitter, video, video enhancement
		static constexpr uint32_t Rings[] {0x2000, 0x22000, 0x12000, 0x1A000};
		for (auto base : Rings)
			print("ring %05X mode %08X ctl %08X start %08X head %08X tail %08X acthd %08X ipeir %08X ipehr %08X "
				"instdone %08X imr %08X execlist %08X %08X csb %08X\n", base,
				read(base + 0x29C), read(base + 0x3C), read(base + 0x38), read(base + 0x34), read(base + 0x30),
				read(base + 0x74), read(base + 0x64), read(base + 0x68), read(base + 0x6C), read(base + 0xA8),
				read(base + 0x234), read(base + 0x238), read(base + 0x3A0));
		struct { uint32_t base, ctl, start, head, tail; } stopped[] {{0x2000, 0, 0, 0, 0}, {0x22000, 0, 0, 0, 0}};
		for (auto &ring : stopped) {
			ring.ctl = read(ring.base + 0x3C);
			ring.start = read(ring.base + 0x38);
			ring.head = read(ring.base + 0x34);
			ring.tail = read(ring.base + 0x30);
		}
		forceWake(accelerator, false, 7);
		save();

		// Commands around where a ring stopped, found through the GGTT page table at 8 MB of BAR0.
		// Behind an IOMMU the table would hold no physical addresses. Only for a ring that has work
		// and has not moved since the last snapshot
		static IOMemoryMap *bar = nullptr;
		static uint32_t lastHead[arrsize(stopped)] {};
		auto device = OSDynamicCast(IOPCIDevice, static_cast<IOService *>(accelerator)->getProvider());
		for (size_t r = 0; r < arrsize(stopped); r++) {
			auto &ring = stopped[r];
			uint32_t size = (ring.ctl & 0x1FF000) + 0x1000, head = ring.head & 0x1FFFFC;
			bool stuck = (ring.ctl & 1) && head != (ring.tail & 0x1FFFFC) && ring.head == lastHead[r];
			lastHead[r] = ring.head;
			if (!stuck || head >= size)
				continue;
			if (!bar && device && !device->getProperty("iommu-parent"))
				bar = device->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
			if (!bar || bar->getLength() < 0x1000000)
				continue;
			auto gsm = reinterpret_cast<volatile uint64_t *>(bar->getVirtualAddress() + 0x800000);
			print("ring %05X commands around head %X", ring.base, head);
			uint32_t page = ~0U;
			uint64_t physical = 0;
			for (uint32_t i = 0; i < 128; i++) {
				uint32_t offset = (head + size - 0x100 + i * 4) % size;
				if (offset >> 12 != page) {
					page = offset >> 12;
					uint64_t entry = gsm[(ring.start >> 12) + page];
					physical = (entry & 1) ? entry & 0x7FFFFFF000ULL : 0;
					print("\npage %X entry %llX", page, entry);
				}
				if (!physical)
					break;
				if (i % 8 == 0)
					print("\n%05X:", offset);
				print(" %08X", IOMappedRead32(physical + (offset & 0xFFF)));
			}
			print("%s", "\n");
			save();
		}
	}

	scheduleGuCProbe(10);
}
#endif

bool IGFX::wrapLoadFirmware(IOService *that) {
	DBGLOG("igfx", "load firmware setting sleep overrides %d", BaseDeviceInfo::get().cpuGeneration);

	// We have to patch the virtual table, because the original methods are very short.
	// See __ZN12IGScheduler415systemWillSleepEv and __ZN12IGScheduler413systemDidWakeEv
	// Note, that other methods are also not really implemented, so we may have to implement them ourselves sooner or later.
	// Found by value: the slots are 52 and 53 up to Mojave, 35 and 36 on 24H232
	auto vtable = *reinterpret_cast<mach_vm_address_t **>(that);
	if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) == KERN_SUCCESS) {
		for (size_t i = 0; i < 64 && vtable[i]; i++) {
			if (vtable[i] == callbackIGFX->schedulerWillSleep)
				vtable[i] = reinterpret_cast<mach_vm_address_t>(wrapSystemWillSleep);
			else if (vtable[i] == callbackIGFX->schedulerDidWake)
				vtable[i] = reinterpret_cast<mach_vm_address_t>(wrapSystemDidWake);
			else if (vtable[i] == gucRecovery.push)
				vtable[i] = reinterpret_cast<mach_vm_address_t>(wrapGuCPush);
			else if (vtable[i] == gucRecovery.activeContexts)
				vtable[i] = reinterpret_cast<mach_vm_address_t>(wrapGuCActiveContexts);
			else if (vtable[i] == gucRecovery.processReset)
				vtable[i] = reinterpret_cast<mach_vm_address_t>(wrapGuCProcessReset);
			else if (gucIdle.original && vtable[i] == gucIdle.original)
				vtable[i] = reinterpret_cast<mach_vm_address_t>(wrapGuCIsGpuIdle);
		}
		MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
	}
	bool r = FunctionCast(wrapLoadFirmware, callbackIGFX->orgLoadFirmware)(that);
	if (r) {
		// As i915_gem_resume: load first, then tell GuC that the system is awake
		if (gucPower.slept) {
			gucPower.slept = false;
			gucPowerState(getMember<void *>(that, 0x478), 0x502, 1);
		}
		gucReplay(that);
		__atomic_store_n(&gucNotify.asleep, 0, __ATOMIC_RELEASE);
	}
	return r;
}

void IGFX::wrapSystemWillSleep(IOService *that) {
	DBGLOG("igfx", "systemWillSleep GuC callback");
	__atomic_store_n(&gucNotify.asleep, 1, __ATOMIC_RELEASE);
	if (gucNotify.call && thread_call_cancel(gucNotify.call)) {
		gucNotify.time = 0;
		__atomic_store_n(&gucNotify.pending, 0, __ATOMIC_RELEASE);
	}
	// The ADS is only there past Mojave
	if (!gucPower.ads || !gucPower.finishAllStamps)
		return;
	auto guc = getMember<void *>(that, 0x478);
	if (!guc)
		return;
	// i915 idles the GPU before ENTER_S_STATE, Apple waits for the stamps only after this call
	auto accelerator = getMember<void *>(that, 0x10);
	reinterpret_cast<void (*)(void *, uint32_t)>(gucPower.finishAllStamps)(getMember<void *>(accelerator, 0x380), 0x2B);
	gucPowerState(guc, 0x501, 2);
	gucPower.slept = true;
}

void IGFX::wrapSystemDidWake(IOService *that) {
	DBGLOG("igfx", "systemDidWake GuC callback");
#ifdef DEBUG
	callbackIGFX->gucProbeObject = nullptr; // released below
#endif

	// This is IGHardwareGuC class instance.
	// 0x478 from Ventura on, 0x260 up to Mojave
	const bool recent = getKernelVersion() >= KernelVersion::Ventura;
	auto &GuC = (reinterpret_cast<OSObject **>(that))[recent ? 143 : 76];
	DBGLOG("igfx", "reloading firmware on wake discovered IGHardwareGuC %d", GuC != nullptr);
	if (GuC) {
		GuC->release();
		GuC = nullptr;
	}

	if (recent) {
		// Too early to load: IntelAccelerator::setPowerState calls this before startGraphicsEngine, which sets
		// up ForceWake, ring mode and status pages and then calls IGScheduler::initFirmware, as on boot. Forget
		// that the firmware was loaded, so that it loads it there
		getMember<uint8_t>(that, 0x20) = 0;
		return;
	}

	FunctionCast(wrapLoadFirmware, callbackIGFX->orgLoadFirmware)(that);
}

bool IGFX::wrapInitSchedControl(void *that, void *ctrl) {
	// This function is caled within loadGuCBinary, and it also uses shared buffers.
	// To avoid any issues here we ensure that the filtering is off.
	DBGLOG("igfx", "attempting to init sched control with load %d", callbackIGFX->performingFirmwareLoad);
	bool perfLoad = callbackIGFX->performingFirmwareLoad;
	callbackIGFX->performingFirmwareLoad = false;
	bool r = FunctionCast(wrapInitSchedControl, callbackIGFX->orgInitSchedControl)(that, ctrl);

	// The firmware parameters are written to SOFT_SCRATCH after this call. Take two of i915 4.19
	if (r && callbackIGFX->orgSafeForceWake) {
		auto params = &getMember<uint32_t>(that, 0x8C);
		params[2] = 100000000; // ARAT_LOW: a quantum of 1 s in 10 ns units, Apple asks for 40 ms
		params[7] |= 1;        // GUC_CTL_VCS2_ENABLED, always set
		params[8] |= 1U << 6;  // GUC_LOG_DISABLED, the default of i915. Apple logs and answers a flush request each time

		// Allocated once, every later load uses the same
		if (!gucPower.ads)
			gucCreateAds(getMember<void *>(getMember<void *>(that, 0x38), 0x150), callbackIGFX->orgIgBufferWithOptions,
				callbackIGFX->orgIgBufferGetGpuVirtualAddress);
		if (gucPower.ads)
			params[8] |= (gucPower.ads >> 12) << 11 | 1U << 9; // GUC_CTL_DEBUG: ADS address and GUC_ADS_ENABLED
	}


#ifdef DEBUG
	if (callbackIGFX->fwLoadMode == FW_GENERIC) {
		struct ParamRegs {
			uint32_t bak[35];
			uint32_t params[10];
		};

		auto v = &static_cast<ParamRegs *>(that)->params[0];
		DBGLOG("igfx", "fw params1 %08X %08X %08X %08X %08X", v[0], v[1], v[2], v[3], v[4]);
		DBGLOG("igfx", "fw params2 %08X %08X %08X %08X %08X", v[5], v[6], v[7], v[8], v[9]);
	}
#endif

	callbackIGFX->performingFirmwareLoad = perfLoad;
	return r;
}

// i915 invalidates the TLB of GuC after every change of the global page table (guc_ggtt_invalidate), Apple
// only in a few places. These mappings are not all global, an extra invalidation does no harm
void IGFX::invalidateGuCTLB() {
	auto mmio = callbackIGFX->gucMMIO;
	if (!mmio)
		return;
	__asm__ volatile("sfence" ::: "memory");
	*reinterpret_cast<volatile uint32_t *>(mmio + 0x101008) = 1; // GFX_FLSH_CNTL
	*reinterpret_cast<volatile uint32_t *>(mmio + 0x4274) = 1;   // GEN8_GTCR
}

uint32_t IGFX::wrapCommitIntoGPUPageTable(void *that) {
	auto r = FunctionCast(wrapCommitIntoGPUPageTable, callbackIGFX->orgCommitIntoGPUPageTable)(that);
	invalidateGuCTLB();
	return r;
}

uint32_t IGFX::wrapReleaseFromGPUPageTable(void *that) {
	auto r = FunctionCast(wrapReleaseFromGPUPageTable, callbackIGFX->orgReleaseFromGPUPageTable)(that);
	invalidateGuCTLB();
	return r;
}

void IGFX::wrapGuCToHostInterrupt(void *that, void *source, int count) {
	auto mmio = getMember<uint8_t *>(getMember<void *>(that, 0x38), 0x11F8);
	auto message = reinterpret_cast<volatile uint32_t *>(mmio + 0xC1BC); // SOFT_SCRATCH(15)
	uint32_t value = *message;
	FunctionCast(wrapGuCToHostInterrupt, callbackIGFX->orgGuCToHostInterrupt)(that, source, count);
	// Apple answers a log flush request (bit 3) but never clears it, so it is answered on every interrupt
	// after the first. i915 clears what it handles
	if (value & 8)
		*message = *message & ~8U;
}

void *IGFX::wrapIgBufferWithOptions(void *accelTask, unsigned long size, unsigned int type, unsigned int flags) {
	auto cpuGeneration = BaseDeviceInfo::get().cpuGeneration;
	void *r = nullptr;

	bool context = type & GuCContextBuffer;
	type &= ~GuCContextBuffer;

	if (callbackIGFX->performingFirmwareLoad && !context) {
		// Select the latest firmware to upload
		DBGLOG("igfx", "preparing firmware for cpu gen %d with range 0x%lX", cpuGeneration, size);

		const void *fw = nullptr;
		const void *fwsig = nullptr;
		size_t fwsize = 0;
		size_t fwsigsize = 0;

		if (cpuGeneration == CPUInfo::CpuGeneration::Skylake) {
			fw = GuCFirmwareSKL;
			fwsig = GuCFirmwareSKLSignature;
			fwsize = GuCFirmwareSKLSize;
			fwsigsize = GuCFirmwareSignatureSize;
		} else {
			fw = GuCFirmwareKBL;
			fwsig = GuCFirmwareKBLSignature;
			fwsize = GuCFirmwareKBLSize;
			fwsigsize = GuCFirmwareSignatureSize;
		}

		// Allocate enough memory for the new firmware (should be 64K-aligned)
		unsigned long newsize = fwsize > size ? ((fwsize + 0xFFFF) & (~0xFFFF)) : size;
		r = FunctionCast(wrapIgBufferWithOptions, callbackIGFX->orgIgBufferWithOptions)(accelTask, newsize, type, flags);
		// Apple copies its own binary into the dummy buffer with the updated size, which is the larger one
		callbackIGFX->dummyFirmwareBuffer = Buffer::create<uint8_t>(newsize);
		// Replace the real buffer with a dummy buffer
		if (r && callbackIGFX->dummyFirmwareBuffer) {
			// Upload the firmware ourselves. Not with kernel writing enabled: interrupts are off then, and
			// a page of the buffer not mapped in yet panics, as seen on wake
			auto buffer = static_cast<uint8_t **>(r)[7];
			lilu_os_memcpy(buffer, fw, fwsize);
			// Update the sizes and signature
			auto status = MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock);
			if (status == KERN_SUCCESS) {
				callbackIGFX->realFirmwareBuffer = buffer;
				static_cast<uint8_t **>(r)[7] = callbackIGFX->dummyFirmwareBuffer;
				lilu_os_memcpy(callbackIGFX->signaturePointer, fwsig, fwsigsize);
				callbackIGFX->realBinarySize = static_cast<uint32_t>(fwsize);
				// Update the firmware size for IGScheduler4
				*callbackIGFX->firmwareSizePointer = static_cast<uint32_t>(fwsize);
				MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
			} else {
				SYSLOG("igfx", "ig buffer protection upgrade failure %d", status);
				Buffer::deleter(callbackIGFX->dummyFirmwareBuffer);
				callbackIGFX->dummyFirmwareBuffer = nullptr;
			}
		} else if (callbackIGFX->dummyFirmwareBuffer) {
			SYSLOG("igfx", "ig shared buffer allocation failure");
			Buffer::deleter(callbackIGFX->dummyFirmwareBuffer);
			callbackIGFX->dummyFirmwareBuffer = nullptr;
		} else {
			SYSLOG("igfx", "dummy buffer allocation failure");
		}
	} else {
		context = context && callbackIGFX->gucContextPage;
		if (context)
			size += PAGE_SIZE;
		r = FunctionCast(wrapIgBufferWithOptions, callbackIGFX->orgIgBufferWithOptions)(accelTask, size, type, flags);
		if (r && context) {
			// The CPU pointer of the buffer skips the shared page too, as the patched context address does
			auto &address = static_cast<uint8_t **>(r)[7];
			bzero(address, PAGE_SIZE);
			address += PAGE_SIZE;
		}
	}

	return r;
}

uint64_t IGFX::wrapIgBufferGetGpuVirtualAddress(void *that) {
	if (callbackIGFX->performingFirmwareLoad && callbackIGFX->realFirmwareBuffer) {
		// Restore the original firmware buffer
		static_cast<uint8_t **>(that)[7] = callbackIGFX->realFirmwareBuffer;
		callbackIGFX->realFirmwareBuffer = nullptr;
		// Free the dummy framebuffer which is no longer used
		Buffer::deleter(callbackIGFX->dummyFirmwareBuffer);
		callbackIGFX->dummyFirmwareBuffer = nullptr;
	}

	return FunctionCast(wrapIgBufferGetGpuVirtualAddress, callbackIGFX->orgIgBufferGetGpuVirtualAddress)(that);
}

bool IGFX::loadIGScheduler4Patches(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	// The offsets and patterns are those of 24H232. Past Mojave they were compared with the accelerator of these
	// builds only: 13.7.7 (22H722), 14.8.10 (23J643) and 26.7.5 (25G450). Sequoia is taken as it is
	if (getKernelVersion() > KernelVersion::Mojave && getKernelVersion() != KernelVersion::Sequoia) {
		static constexpr uint8_t builds[][16] {
			{0x6E, 0xD5, 0x0B, 0x59, 0x18, 0xE1, 0x3A, 0xF4, 0xB5, 0x85, 0x0D, 0xE7, 0x01, 0xFD, 0x9E, 0xED},
			{0x7B, 0xB0, 0x4F, 0x0E, 0x4A, 0xFA, 0x35, 0xC1, 0xA5, 0x4C, 0x82, 0xD9, 0x70, 0x8C, 0x4F, 0x67},
			{0xE7, 0x83, 0x35, 0xCA, 0xCF, 0xEA, 0x31, 0x46, 0xB7, 0x45, 0x9D, 0xDD, 0xAB, 0x17, 0x58, 0xF0}
		};
		bool known = false;
		for (auto &uuid : builds)
			known = known || matchesUUID(address, size, uuid);
		if (!known) {
			SYSLOG("igfx", "igfxfw=1 does not know this build of the accelerator driver");
			return false;
		}
	}

	gKmGen9GuCBinary = patcher.solveSymbol<uint8_t *>(index, "__ZL17__KmGen9GuCBinary", address, size);
	if (gKmGen9GuCBinary) {
		DBGLOG("igfx", "obtained __KmGen9GuCBinary");

		auto loadGuC = patcher.solveSymbol(index, "__ZN13IGHardwareGuC13loadGuCBinaryEv", address, size);
		if (loadGuC) {
			DBGLOG("igfx", "obtained IGHardwareGuC::loadGuCBinary");

			// Lookup the assignment to the size register.
			uint8_t sizeReg[] {0x10, 0xC3, 0x00, 0x00};
			auto pos    = reinterpret_cast<uint8_t *>(loadGuC);
			auto endPos = pos + PAGE_SIZE;
			while (memcmp(pos, sizeReg, sizeof(sizeReg)) != 0 && pos < endPos)
				pos++;

			// Verify and store the size pointer
			if (pos != endPos) {
				pos += sizeof(uint32_t);
				firmwareSizePointer = reinterpret_cast<uint32_t *>(pos);
				DBGLOG("igfx", "discovered firmware size: %u bytes", *firmwareSizePointer);
				// Firmware size must not be bigger than 1 MB
				if ((*firmwareSizePointer & 0xFFFFF) == *firmwareSizePointer)
					// Firmware follows the signature
					signaturePointer = gKmGen9GuCBinary + *firmwareSizePointer;
				else
					firmwareSizePointer = nullptr;
			}

			schedulerWillSleep = patcher.solveSymbol(index, "__ZN12IGScheduler415systemWillSleepEv", address, size);
			schedulerDidWake = patcher.solveSymbol(index, "__ZN12IGScheduler413systemDidWakeEv", address, size);
			patcher.clearError();

			if (firmwareSizePointer) {
				orgLoadGuCBinary = patcher.routeFunction(loadGuC, reinterpret_cast<mach_vm_address_t>(wrapLoadGuCBinary), true);
				if (patcher.getError() == KernelPatcher::Error::NoError) {
					DBGLOG("igfx", "routed IGHardwareGuC::loadGuCBinary");

					KernelPatcher::RouteRequest requests[] {
						{"__ZN12IGScheduler412loadFirmwareEv", wrapLoadFirmware, orgLoadFirmware},
						{"__ZN13IGHardwareGuC16initSchedControlEv", wrapInitSchedControl, orgInitSchedControl},
						{"__ZN20IGSharedMappedBuffer11withOptionsEP11IGAccelTaskmjj", wrapIgBufferWithOptions, orgIgBufferWithOptions},
						{"__ZNK14IGMappedBuffer20getGPUVirtualAddressEv", wrapIgBufferGetGpuVirtualAddress, orgIgBufferGetGpuVirtualAddress},
					};
					if (!patcher.routeMultiple(index, requests, address, size)) {
						SYSLOG("igfx", "failed to route the GuC functions %d", patcher.getError());
						patcher.clearError();
						return false;
					}

					if (getKernelVersion() <= KernelVersion::Mojave)
						return true;

#ifdef DEBUG
					// Without this there are no snapshots, GuC is used all the same. The probe reads many more
					// offsets of 24H232, so it runs on Sequoia only
					if (getKernelVersion() == KernelVersion::Sequoia) {
						orgGetVirtualAddress = patcher.solveSymbol(index, "__ZNK20IGSharedMappedBuffer17getVirtualAddressEv", address, size);
						patcher.clearError();
					}
#endif

					// Without it GuC does not survive sleep, and the i915 steps below cannot be done
					orgSafeForceWake = patcher.solveSymbol(index, "__ZN16IntelAccelerator13SafeForceWakeEbj", address, size);
					if (!orgSafeForceWake) {
						SYSLOG("igfx", "failed to resolve IntelAccelerator::SafeForceWake %d", patcher.getError());
						patcher.clearError();
						return false;
					}

					gucSafeForceWake = orgSafeForceWake;
					KernelPatcher::RouteRequest linuxRequests[] {
						{"__ZN13IGHardwareGuC15hostToGuCActionEjjiPj", wrapHostToGuC, orgRoutedHostToGuC},
						{"__ZN16IGAccelMemoryMap22commitIntoGPUPageTableEv", wrapCommitIntoGPUPageTable, orgCommitIntoGPUPageTable},
						{"__ZN16IGAccelMemoryMap23releaseFromGPUPageTableEv", wrapReleaseFromGPUPageTable, orgReleaseFromGPUPageTable},
						{"__ZN13IGHardwareGuC32handleSoftwareGuCToHostInterruptEP22IOInterruptEventSourcei", wrapGuCToHostInterrupt, orgGuCToHostInterrupt},
					};
					if (!patcher.routeMultiple(index, linuxRequests, address, size)) {
						SYSLOG("igfx", "failed to route the GuC maintenance functions %d", patcher.getError());
						patcher.clearError();
						return false;
					}

					orgHostToGuCAction = patcher.solveSymbol(index, "__ZN13IGHardwareGuC15hostToGuCActionEjjiPj", address, size);
					if (!orgHostToGuCAction) {
						SYSLOG("igfx", "failed to resolve IGHardwareGuC::hostToGuCAction %d", patcher.getError());
						patcher.clearError();
						return false;
					}

					// Recovery from a GPU hang. Without it GuC is used all the same, a hang then freezes the screen
					{
						auto solve = [&](const char *symbol) {
							auto value = patcher.solveSymbol(index, symbol, address, size);
							patcher.clearError();
							return value;
						};
						auto push = solve("__ZN12IGScheduler44pushEP17IGHardwareContextjjbb");
						auto activeContexts = solve("__ZN12IGScheduler417getActiveContextsE10IGHwCsTypePP17IGHardwareContextPyS3_");
						auto processReset = solve("__ZN12IGScheduler415processGPUResetE10IGHwCsTypeP17IGHardwareContext");
						auto &g = gucRecovery;
						g.beginReset = solve("__ZN17IGHardwareContext10beginResetEv");
						g.endReset = solve("__ZN17IGHardwareContext8endResetEv");
						g.resetRing = solve("__ZN20IGHardwareRingBuffer9resetRingEv");
						g.resubmitStamp = solve("__ZN20IGHardwareRingBuffer19resubmitStampToRingEjPj");
						g.startEngine = solve("__ZN16IntelAccelerator19startGraphicsEngineEv");
						g.disableCollector = solve("__ZN18IGGarbageCollector7disableEv");
						g.forceWake = orgSafeForceWake;
						g.bufferAddress = orgIgBufferGetGpuVirtualAddress;
						g.lock = IOSimpleLockAlloc();
						KernelPatcher::RouteRequest freeRequest {"__ZN17IGHardwareContext4freeEv", wrapGuCContextFree, g.contextFree};
						if (push && activeContexts && processReset && g.beginReset && g.endReset && g.resetRing && g.resubmitStamp &&
							g.startEngine && g.disableCollector && g.lock && patcher.routeMultiple(index, &freeRequest, 1, address, size)) {
							g.push = push;
							g.activeContexts = activeContexts;
							g.processReset = processReset;
							// Rides on the push hook, so on the same condition
							gucNotify.drivesGT = []() { return callbackIGFX->modRPSControlPatch.interruptRPS.drivesGT(); };
							gucNotify.call = thread_call_allocate(gucNotifyTick, nullptr);
							// So does the idle test: without it the screen off does not reach DC6
							auto gpuIdle = solve("__ZNK12IGScheduler49isGpuIdleEv");
							auto dpsmKick = solve("__ZN16IntelAccelerator13dpsmKickTimerEv");
							if (gpuIdle && dpsmKick) {
								gucIdle.original = gpuIdle;
								gucIdle.kick = dpsmKick;
							} else {
								SYSLOG("igfx", "no GPU idle test for GuC");
							}
							// Without it a hang resets the whole GPU
							KernelPatcher::RouteRequest resetRequest {"__ZN20IGHardwareRingBuffer19resetGraphicsEngineEP17IGHardwareContext", wrapGuCResetEngine, g.resetEngine};
							if (!patcher.routeMultiple(index, &resetRequest, 1, address, size)) {
								SYSLOG("igfx", "no engine reset through GuC %d", patcher.getError());
								patcher.clearError();
							}
						} else {
							SYSLOG("igfx", "no GPU hang recovery %d", patcher.getError());
							patcher.clearError();
						}
					}

					// Only for ENTER_S_STATE, GuC is used all the same without it
					gucPower.finishAllStamps = patcher.solveSymbol(index, "__ZN19IGAccelEventMachine15finishAllStampsEj", address, size);
					patcher.clearError();

					// The work queue item header lacks WQ_NO_WCFLUSH_WAIT, which i915 always sets for this firmware
					static const uint8_t wqFind[] {0x81, 0xC9, 0x03, 0x00, 0x03, 0x00};
					static const uint8_t wqRepl[] {0x81, 0xC9, 0x03, 0x00, 0x03, 0x08};
					// Ventura's compiler adds the header into edx instead of or'ing it into ecx, the item is cleared first
					static const uint8_t wqFindVentura[] {0x81, 0xC2, 0x03, 0x00, 0x03, 0x00};
					static const uint8_t wqReplVentura[] {0x81, 0xC2, 0x03, 0x00, 0x03, 0x08};
					const bool isVentura = getKernelVersion() == KernelVersion::Ventura;
					KernelPatcher::LookupPatch wqPatch {currentGraphics, isVentura ? wqFindVentura : wqFind,
						isVentura ? wqReplVentura : wqRepl, sizeof(wqFind), 1};
					patcher.applyLookupPatch(&wqPatch, reinterpret_cast<uint8_t *>(address), size);
					if (patcher.getError() != KernelPatcher::Error::NoError) {
						SYSLOG("igfx", "failed to patch the GuC work item header");
						patcher.clearError();
						return false;
					}

					// GuC 9.39 uses the page below a context address to share data with the driver. i915 4.19 starts
					// every context object with a spare page for it (LRC_GUCSHR_PN), do the same in two patches.
					// The first one marks the allocation of the image in IGHardwareContext::initWithOptions
					static const uint8_t markFind[] {0x8B, 0x74, 0x08, 0x41, 0xBA, 0x02, 0x00, 0x00, 0x00, 0x31, 0xC9, 0xE8};
					static const uint8_t markRepl[] {0x8B, 0x74, 0x08, 0x41, 0xBA, 0x02, 0x00, 0x00, 0x80, 0x31, 0xC9, 0xE8};
					KernelPatcher::LookupPatch markPatch {currentGraphics, markFind, markRepl, sizeof(markFind), 1};
					patcher.applyLookupPatch(&markPatch, reinterpret_cast<uint8_t *>(address), size);
					if (patcher.getError() != KernelPatcher::Error::NoError) {
						SYSLOG("igfx", "failed to mark the context image allocation");
						patcher.clearError();
						return false;
					}

					// The second one adds a page to the address in the context descriptor of the same function:
					// and ecx, 0xFFF (which does nothing there) -> add eax, 0x1000; nop
					static const uint8_t lrcaFind[] {0x25, 0x00, 0xF0, 0xFF, 0xFF, 0x81, 0xE1, 0xFF, 0x0F, 0x00, 0x00, 0x48, 0x09, 0xC1};
					static const uint8_t lrcaRepl[] {0x25, 0x00, 0xF0, 0xFF, 0xFF, 0x05, 0x00, 0x10, 0x00, 0x00, 0x90, 0x48, 0x09, 0xC1};
					KernelPatcher::LookupPatch lrcaPatch {currentGraphics, lrcaFind, lrcaRepl, sizeof(lrcaFind), 1};
					patcher.applyLookupPatch(&lrcaPatch, reinterpret_cast<uint8_t *>(address), size);
					if (patcher.getError() != KernelPatcher::Error::NoError) {
						SYSLOG("igfx", "failed to patch the context address");
						patcher.clearError();
						return false;
					}
					gucContextPage = true;

					// initModeRegisters enables the execution list only for the host scheduler. Run it for the
					// firmware one instead (type 1 -> 2), and steer interrupts to GuC (0xC0008000 -> 0xC000C000).
					// Keep this last: with it applied the host scheduler no longer works
					static const uint8_t modeFind[] {
						0x3C, 0x01, 0x75, 0x4F, 0x48, 0x8B, 0x83, 0xF8, 0x11, 0x00, 0x00, 0xB9, 0xFF, 0x3F, 0xFF, 0x3F,
						0x8B, 0x90, 0x9C, 0x22, 0x00, 0x00, 0x21, 0xCA, 0xBE, 0x00, 0x80, 0x00, 0xC0
					};
					uint8_t modeRepl[sizeof(modeFind)];
					lilu_os_memcpy(modeRepl, modeFind, sizeof(modeFind));
					modeRepl[1] = 0x02;
					modeRepl[26] = 0xC0;
					KernelPatcher::LookupPatch modePatch {currentGraphics, modeFind, modeRepl, sizeof(modeFind), 1};
					patcher.applyLookupPatch(&modePatch, reinterpret_cast<uint8_t *>(address), size);
					if (patcher.getError() != KernelPatcher::Error::NoError) {
						SYSLOG("igfx", "failed to patch initModeRegisters for GuC");
						patcher.clearError();
						return false;
					}
					return true;
				} else {
					SYSLOG("igfx", "failed to route IGHardwareGuC::loadGuCBinary %d", patcher.getError());
					patcher.clearError();
				}
			} else {
				SYSLOG("igfx", "failed to find GuC firmware size assignment");
			}
		} else {
			SYSLOG("igfx", "failed to resolve IGHardwareGuC::loadGuCBinary %d", patcher.getError());
			patcher.clearError();
		}
	} else {
		SYSLOG("igfx", "failed to resolve __KmGen9GuCBinary %d", patcher.getError());
		patcher.clearError();
	}

	return false;
}
