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
#include "kern_igfx_guc70.hpp"

#include <Headers/kern_api.hpp>
#include <Headers/kern_cpu.hpp>
#include <Headers/kern_iokit.hpp>

#include <kern/thread_call.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOInterruptEventSource.h>

// GDRST, the bits of i915: 0 is the whole GPU, 5 is GuC
static void resetGPUDomain(uint8_t *mmio, uint32_t domain) {
	auto gdrst = reinterpret_cast<volatile uint32_t *>(mmio + 0x941C);
	*gdrst = domain;
	for (size_t i = 0; i < 500 && (*gdrst & domain); i++)
		IODelay(10);
	if (*gdrst & domain)
		SYSLOG("igfx", "reset %X did not finish", domain);
}

// Where GuC starts in WOPCM and the size of its part, the values of Apple's own loader of HuC. HuC goes below.
// The GuC only values that Apple writes otherwise (0x80000 both) leave no room for it on Gen9
static constexpr uint32_t HuCWOPCMBase = 0x64000, HuCWOPCMSize = 0x8C000;
// i915 4.19: intel_wopcm_init() and gen9_check_dword_gap()
static_assert(HuCFirmwareKBLSize + 0x4000 <= HuCWOPCMBase, "HuC does not fit below GuC");
static_assert(HuCWOPCMBase + 0x24000 + sizeof(uint32_t) <= HuCWOPCMSize, "Gen9 WOPCM gap");
static_assert(HuCWOPCMBase + HuCWOPCMSize <= 0x100000, "WOPCM is 1 MB");
// GuC does not read GGTT addresses below this (guc_init_ggtt_pin_bias)
static constexpr uint64_t HuCGGTTBias = 0x100000 - HuCWOPCMBase;
static constexpr size_t HuCBufferSize = 0x40000;
static_assert(HuCFirmwareKBLSize + GuCFirmwareSignatureSize <= HuCBufferSize, "HuC buffer");

// The DMA engine of GuC, which copies HuC too: from GGTT to WOPCM (uc_fw_xfer)
static bool uosDMA(uint8_t *mmio, uint64_t source, uint32_t destination, uint32_t size, uint32_t flags) {
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	*reg(0xC300) = static_cast<uint32_t>(source);
	*reg(0xC304) = static_cast<uint32_t>(source >> 32) & 0xFFFF;
	*reg(0xC308) = destination;
	*reg(0xC30C) = 7U << 16; // WOPCM
	*reg(0xC310) = size;
	*reg(0xC314) = ((flags | 1) << 16) | flags | 1; // set the flags and START_DMA
	for (size_t i = 0; i < 1000 && (*reg(0xC314) & 1); i++)
		IODelay(100);
	const bool done = !(*reg(0xC314) & 1);
	*reg(0xC314) = flags << 16; // clear the flags
	return done;
}

// i915 4.19 intel_wopcm_init_hw() and huc_fw_xfer(). The WOPCM registers take one write until the GPU is reset
// and Apple writes them without the HuC bit, so they are written first
static bool hucUpload(uint8_t *mmio, uint64_t image) {
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	*reg(0xC050) = HuCWOPCMSize | 1; // GUC_WOPCM_SIZE and its lock
	*reg(0xC340) = HuCWOPCMBase | 3; // DMA_GUC_WOPCM_OFFSET, valid, and GuC loads the HuC
	const uint32_t size = *reg(0xC050), base = *reg(0xC340);
	if ((size & 0xFFFFF001) != (HuCWOPCMSize | 1) || (base & 0xFFFFC003) != (HuCWOPCMBase | 3)) {
		SYSLOG("igfx", "HuC: WOPCM is already locked, size %08X offset %08X", size, base);
		return false;
	}
	const bool done = uosDMA(mmio, image, 0, HuCFirmwareKBLSize, 1U << 9); // HUC_UKERNEL
	SYSLOG_COND(!done, "igfx", "HuC: the DMA did not finish");
	return done;
}

// -igfxguc70: GuC 70.1.1 and HuC 4.0.0 as i915 6.12 loads them on Kaby Lake. With igfxfw=0 without GuC submission,
// the host scheduler of Apple keeps the GPU and nothing else talks to this GuC. With igfxfw=1 IGScheduler4 of Apple
// submits through it instead of the GuC 9.39, which i915 itself never does before Gen11
static mach_vm_address_t guc70BufferWithOptions, guc70BufferAddress, guc70ForceWake;
static mach_vm_address_t guc70ResetOnWake, guc70CurrentContext; // of IGHardwareCommandStreamer5, for -igfxguc70run

void IGFX::setupGuC70(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	// The accel task and the register window were read at their offsets in 24H232 only
	static constexpr uint8_t build[] {0xBE, 0x1C, 0xE6, 0x80, 0x99, 0x5C, 0x34, 0xCA, 0x97, 0x59, 0xC7, 0x87, 0x84, 0x20, 0xCF, 0x73};
	if (BaseDeviceInfo::get().cpuGeneration == CPUInfo::CpuGeneration::Skylake || !matchesUUID(address, size, build)) {
		SYSLOG("igfx", "GuC70: only the KBL accelerator of macOS 15.8.2 is supported, off");
		guc70 = false;
		return;
	}
	guc70BufferWithOptions = patcher.solveSymbol(index, "__ZN20IGSharedMappedBuffer11withOptionsEP11IGAccelTaskmjj", address, size);
	guc70BufferAddress = patcher.solveSymbol(index, "__ZNK14IGMappedBuffer20getGPUVirtualAddressEv", address, size);
	guc70ForceWake = patcher.solveSymbol(index, "__ZN16IntelAccelerator13SafeForceWakeEbj", address, size);
	patcher.clearError();
	if (!guc70BufferWithOptions || !guc70BufferAddress || !guc70ForceWake) {
		SYSLOG("igfx", "GuC70: symbols of the accelerator not found, off");
		guc70 = false;
	}
	if (guc70Run) {
		guc70ResetOnWake = patcher.solveSymbol(index, "__ZN26IGHardwareCommandStreamer511resetOnWakeEv", address, size);
		guc70CurrentContext = patcher.solveSymbol(index, "__ZNK26IGHardwareCommandStreamer517getCurrentContextEv", address, size);
		patcher.clearError();
		if (!guc70ResetOnWake || !guc70CurrentContext) {
			SYSLOG("igfx", "GuC70: symbols of the command streamer not found, no run");
			guc70Run = false;
		}
	}
}

// One request through SOFT_SCRATCH, the only way before the buffers exist (intel_guc_send_mmio)
static bool guc70Send(uint8_t *mmio, const uint32_t (&request)[4]) {
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	for (uint32_t i = 0; i < 4; i++)
		*reg(0xC180 + i * 4) = request[i];
	(void) *reg(0xC18C);
	*reg(0xC4C8) = 1; // GUC_SEND_INTERRUPT
	for (size_t i = 0; i < 1000; i++) {
		const uint32_t answer = *reg(0xC180);
		if (GuC70::hxgFromGuC(answer) && GuC70::hxgType(answer) != GuC70::HxgBusy)
			return GuC70::hxgType(answer) == GuC70::HxgSuccess;
		IODelay(100);
	}
	return false;
}

// The buffers after CONTROL_CTB, polled. What GuC sent is kept for the report
struct GuC70Link {
	uint8_t *mmio, *ct;
	uint16_t fence {0};
	struct { uint16_t fence; uint32_t header; } seen[8] {};
	uint32_t count {0};

	template <size_t N>
	bool send(const uint32_t (&action)[N]) {
		auto &desc = *reinterpret_cast<GuC70::CtDesc *>(ct);
		auto ring = reinterpret_cast<uint32_t *>(ct + 2 * GuC70::CtDescSize);
		if (!GuC70::ctWrite(desc, ring, GuC70::CtH2GSize / 4, ++fence, action, N))
			return false;
		__asm__ volatile("sfence" ::: "memory");
		*reinterpret_cast<volatile uint32_t *>(mmio + 0xC4C8) = 1; // GUC_SEND_INTERRUPT
		return true;
	}

	// The HXG header of the next message, 0 if there is none
	uint32_t receive(uint16_t &from, uint32_t (*data)[2] = nullptr) {
		auto &desc = *reinterpret_cast<GuC70::CtDesc *>(ct + GuC70::CtDescSize);
		auto ring = reinterpret_cast<const uint32_t *>(ct + 2 * GuC70::CtDescSize + GuC70::CtH2GSize);
		uint32_t header = 0;
		if (GuC70::ctRead(desc, ring, GuC70::CtG2HSize / 4, from, header, data) != 1)
			return 0;
		if (count < arrsize(seen))
			seen[count++] = {from, header};
		return header;
	}

	// Reads until wanted(fence, header) is true and returns that header, 0 after ms
	template <typename T>
	uint32_t wait(uint32_t ms, T wanted) {
		for (uint32_t i = 0; i < ms;) {
			uint16_t from = 0;
			const uint32_t header = receive(from);
			if (!header) {
				IOSleep(1);
				i++;
			} else if (wanted(from, header)) {
				return header;
			}
		}
		return 0;
	}
};

// Apple's streamer of the video enhance engine if the host scheduler has it and it is idle, else nullptr. Apple uses
// the engine for video processing only, so nothing has at the start of the accelerator
static void *guc70VideoEnhance(void *accelerator, uint8_t *mmio) {
	auto is = [](void *object, const char *name) {
		return object && !strcmp(static_cast<OSObject *>(object)->getMetaClass()->getClassName(), name);
	};
	auto scheduler = getMember<void *>(accelerator, 0x1208);
	if (!is(scheduler, "IGScheduler5"))
		return nullptr;
	auto streamer = getMember<void *>(scheduler, 0xCB8);
	// The status buffer register resetOnWake writes says which engine the streamer is of
	if (!is(streamer, "IGHardwareCommandStreamer5") ||
		getMember<uint32_t>(getMember<void *>(streamer, 0x50), 0x1D) != 0x1A3A0 ||
		reinterpret_cast<void *(*)(void *)>(guc70CurrentContext)(streamer) ||
		!(*reinterpret_cast<volatile uint32_t *>(mmio + 0x1A09C) & (1U << 9))) // MODE_IDLE
		return nullptr;
	return streamer;
}

// The registers of the video enhance engine a run changes, as Apple left them
struct GuC70Engine {
	static constexpr uint32_t Base = 0x1A000;
	// HWS_PGA, HWSTAM, MI_MODE, IMR and MODE, MI_MODE and MODE are masked
	static constexpr uint32_t Registers[5] {0x80, 0x98, 0x9C, 0xA8, 0x29C};
	uint32_t saved[5], status;

	void save(uint8_t *mmio) {
		for (size_t i = 0; i < arrsize(Registers); i++)
			saved[i] = *reinterpret_cast<volatile uint32_t *>(mmio + Base + Registers[i]);
		status = *reinterpret_cast<volatile uint32_t *>(mmio + Base + 0x3A0); // context status buffer pointers
	}

	// Takes the engine away from GuC and resets both, the streamer of Apple has to be resynced after it
	void giveBack(uint8_t *mmio) const {
		auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
		*reg(Base + 0x29C) = 0x40000000; // GFX_INTERRUPT_STEERING off
		*reg(0xC558) = 0;
		resetGPUDomain(mmio, 1U << 5); // GEN9_GRDOM_GUC, nothing writes the ports of the engine from here
		// gen8_engine_reset_prepare(), then GEN6_GRDOM_VECS, which puts the context status buffer back too
		*reg(Base + 0xD0) = 0x00010001;
		for (size_t i = 0; i < 100 && !(*reg(Base + 0xD0) & 2); i++)
			IODelay(10);
		resetGPUDomain(mmio, 1U << 4);
		*reg(Base + 0xD0) = 0x00010000;
		for (size_t i = 0; i < arrsize(Registers); i++)
			*reg(Base + Registers[i]) = Registers[i] == 0x9C || Registers[i] == 0x29C ? saved[i] | 0xFFFF0000 : saved[i];
	}
};
constexpr uint32_t GuC70Engine::Registers[5];

// The try of submission: GuC has the video enhance engine alone and one context that stores a dword. i915 6.12 has no
// such path before Gen11, the interrupt wiring is that of i915 4.19 (guc_interrupts_capture). The caller gives the
// engine back. `image` is four zeroed pages at `ggtt`: the context, its ring and the target
static void guc70Submit(GuC70Link &link, uint8_t *image, uint32_t ggtt, uint64_t pml4, uint32_t statusBefore, char *text, size_t room) {
	using namespace GuC70;
	static constexpr uint32_t Engine = GuC70Engine::Base, Value = 0x70C0FFEE, Context = 1;
	auto mmio = link.mmio;
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	auto target = reinterpret_cast<volatile uint32_t *>(image + 3 * PageSize);
	const uint32_t tail = fillRing(reinterpret_cast<uint32_t *>(image + 2 * PageSize), ggtt + 3 * PageSize, Value);
	fillContext(reinterpret_cast<uint32_t *>(image + PageSize), Engine, ggtt + 2 * PageSize, PageSize, tail, pml4);

	SYSLOG("igfx", "GuC70: run, engine to GuC");
	*reg(Engine + 0x29C) = 0x40004000;       // GFX_INTERRUPT_STEERING on
	*reg(0xC558) = 0xFFFEFFFE;               // GUC_WD_VECS_IER: all but the user interrupts
	*reg(Engine + 0xA8) = ~((1U << 8) | 1U); // IMR: context switch and user interrupt
	*reg(Engine + 0x9C) = 1U << 24;          // STOP_RING off

	SYSLOG("igfx", "GuC70: run, submitting");
	uint32_t registration[12];
	registerContext(registration, Context, VideoEnhanceClass, contextDescriptor(ggtt));
	uint32_t policy[8];
	contextPolicy(policy, Context);
	const uint32_t enable[] {fastRequest(ActionModeSet), Context, 1};
	const bool sent = link.send(registration) && link.send(policy) && link.send(enable);
	for (uint32_t ms = 0; ms < 1000 && *target != Value; ms++) {
		uint16_t from = 0;
		while (link.receive(from)) {}
		IOSleep(1);
	}
	const bool executed = *target == Value;
	const uint32_t execlist = *reg(Engine + 0x234), element = *reg(Engine + 0x238), status = *reg(Engine + 0x3A0),
		head = *reg(Engine + 0x34), mode = *reg(Engine + 0x9C), guc = *reg(0xC000);

	SYSLOG("igfx", "GuC70: run %sexecuted", executed ? "" : "not ");
	const uint32_t disable[] {fastRequest(ActionModeSet), Context, 0};
	if (link.send(disable))
		link.wait(200, [](uint16_t, uint32_t header) { return hxgAction(header) == ActionModeDone; });
	const uint32_t deregister[] {fastRequest(ActionDeregister), Context};
	if (link.send(deregister))
		link.wait(200, [](uint16_t, uint32_t header) { return hxgAction(header) == ActionDeregisterDone; });

	size_t used = strlen(text);
	used += snprintf(text + used, room - used, "; run: %sexecuted, %ssent, execlist %08X %08X, CSB %08X was %08X, head %08X, MI_MODE %08X, GUC_STATUS %08X, GuC said",
		executed ? "" : "not ", sent ? "" : "not ", execlist, element, status, statusBefore, head, mode, guc);
	for (uint32_t i = 0; i < link.count && used < room; i++)
		used += snprintf(text + used, room - used, " %u:%08X", link.seen[i].fence, link.seen[i].header);
}

// Waits for a field of a register to reach a value
static bool guc70Wait(uint8_t *mmio, uint32_t offset, uint32_t shift, uint32_t mask, uint32_t value, uint32_t ms) {
	auto reg = reinterpret_cast<volatile uint32_t *>(mmio + offset);
	for (uint32_t i = 0; i < ms; i++) {
		if (((*reg >> shift) & mask) == value)
			return true;
		IOSleep(1);
	}
	return false;
}

// The firmware and what GuC reads, allocated at the first load and filled again at each one
struct GuC70Buffer {
	uint8_t *cpu;
	uint32_t ggtt;
};
static struct {
	GuC70::Image guc, huc;
	uint32_t hucSignature;
	GuC70Buffer gucFile, hucFile, log, ads, ct;
	bool ready;
} guc70Memory;

// GuC does not read below its pin bias, the accelerator allocates above it
static GuC70Buffer guc70Allocate(void *accelerator, uint32_t size) {
	using namespace GuC70;
	const uint32_t bias = WOPCMTotal - wopcmBase(guc70Memory.huc.upload);
	auto task = getMember<void *>(accelerator, 0x150);
	auto object = reinterpret_cast<void *(*)(void *, unsigned long, unsigned int, unsigned int)>(guc70BufferWithOptions)(task, size, 2, 0);
	GuC70Buffer buffer {};
	if (!object)
		return buffer;
	auto address = reinterpret_cast<uint64_t (*)(void *)>(guc70BufferAddress)(object);
	if (address < bias || address + size > GGTTTop)
		return buffer;
	buffer = {static_cast<uint8_t **>(object)[7], static_cast<uint32_t>(address)};
	bzero(buffer.cpu, size);
	return buffer;
}

// nullptr, or why GuC 70 cannot be loaded
static const char *guc70Prepare(void *accelerator) {
	using namespace GuC70;
	auto &m = guc70Memory;
	if (m.ready)
		return nullptr;
	if (!getMember<void *>(accelerator, 0x150))
		return "no accel task";
	if (!parse(GuC70FirmwareKBL, GuC70FirmwareKBLSize, m.guc) || !parse(HuC4FirmwareKBL, HuC4FirmwareKBLSize, m.huc) ||
		!wopcmFits(m.guc.upload, m.huc.upload))
		return "the firmware headers do not fit";
	// shortcut: the buffers stay allocated after a failure, it happens once per boot and GuC may still hold them
	m.gucFile = guc70Allocate(accelerator, alignUp(GuC70FirmwareKBLSize, PageSize));
	// i915 gives GuC a copy of the HuC signature at a page boundary (uc_fw_rsa_data_create)
	m.hucSignature = alignUp(HuC4FirmwareKBLSize, PageSize);
	m.hucFile = guc70Allocate(accelerator, m.hucSignature + PageSize);
	m.log = guc70Allocate(accelerator, LogSize);
	m.ads = guc70Allocate(accelerator, adsSize(m.guc.privateData));
	m.ct = guc70Allocate(accelerator, CtSize);
	if (!m.gucFile.cpu || !m.hucFile.cpu || !m.log.cpu || !m.ads.cpu || !m.ct.cpu)
		return "no usable buffers";
	lilu_os_memcpy(m.gucFile.cpu, GuC70FirmwareKBL, GuC70FirmwareKBLSize);
	lilu_os_memcpy(m.hucFile.cpu, HuC4FirmwareKBL, HuC4FirmwareKBLSize);
	lilu_os_memcpy(m.hucFile.cpu + m.hucSignature, HuC4FirmwareKBL + m.huc.upload, SignatureSize);
	m.ready = true;
	return nullptr;
}

// WOPCM, both firmwares, the command transport buffers and the check of HuC, with ForceWake held. False if GuC does
// not take submissions, the caller resets it then. `text` says what happened
static bool guc70Start(IOService *provider, GuC70Link &link, uint32_t classes, bool schedule,
		bool &verified, char *text, size_t room) {
	using namespace GuC70;
	auto &m = guc70Memory;
	auto mmio = link.mmio;
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	verified = false;

	// Byte reads, as WEG fakes the device id in the wider ones (wrapConfigRead16)
	const uint16_t device = WIOKit::readPCIConfigValue(provider, WIOKit::kIOPCIConfigDeviceID, 0, 8) |
		(WIOKit::readPCIConfigValue(provider, WIOKit::kIOPCIConfigDeviceID + 1, 0, 8) << 8);
	uint32_t param[ParamCount];
	params(param, m.log.ggtt, m.ads.ggtt, device, WIOKit::readPCIConfigValue(provider, WIOKit::kIOPCIConfigRevisionID, 0, 8), schedule);

	const uint32_t size = wopcmSize(m.huc.upload), base = wopcmBase(m.huc.upload);
	*reg(0xC050) = size | 1; // GUC_WOPCM_SIZE and its lock
	*reg(0xC340) = base | 3; // DMA_GUC_WOPCM_OFFSET, valid, and GuC loads the HuC
	if ((*reg(0xC050) & 0xFFFFF001) != (size | 1) || (*reg(0xC340) & 0xFFFFC003) != (base | 3)) {
		snprintf(text, room, "WOPCM is already locked, size %08X offset %08X", *reg(0xC050), *reg(0xC340));
		return false;
	}

	// The new pages of GGTT for GuC (guc_ggtt_invalidate)
	__asm__ volatile("sfence" ::: "memory");
	*reg(0x101008) = 1; // GFX_FLSH_CNTL
	*reg(0x4274) = 1;   // GEN8_GTCR

	// i915 tries three times on Gen9, with a reset before each one (__uc_init_hw)
	bool ready = false;
	for (uint32_t attempt = 0; attempt < 3 && !ready; attempt++) {
		resetGPUDomain(mmio, 1U << 5);
		bzero(m.log.cpu, LogSize);
		bzero(m.ct.cpu, CtSize);
		bzero(m.ads.cpu, adsSize(m.guc.privateData));
		fillAds(m.ads.cpu, m.ads.ggtt, classes);
		if (!uosDMA(mmio, m.hucFile.ggtt, 0, m.huc.upload, 1U << 9)) // HUC_UKERNEL
			continue;
		*reg(0xC180) = 0;
		for (uint32_t i = 0; i < ParamCount; i++)
			*reg(0xC184 + i * 4) = param[i];
		// guc_prepare_xfer()
		*reg(0xC064) = 0x8607;       // GUC_SHIM_CONTROL
		*reg(0x13816C) = 1;          // GEN9_GT_PM_CONFIG: doorbells
		*reg(0x9424) |= 1U << 4;     // GEN7_MISCCPCTL: DOP clock gating of the GuC clocks
		*reg(0xA178) = 0x1FF;        // GUC_ARAT_C6DIS
		for (uint32_t i = 0; i < SignatureSize / 4; i++)
			*reg(0xC200 + i * 4) = word(m.gucFile.cpu + m.guc.upload, i);
		if (!uosDMA(mmio, m.gucFile.ggtt, 0x2000, m.guc.upload, 1U << 4)) // UOS_MOVE
			continue;
		ready = guc70Wait(mmio, 0xC000, 8, 0xFF, 0xF0, 1000); // GUC_STATUS, the firmware is ready
	}
	if (!ready) {
		snprintf(text, room, "GuC did not start, GUC_STATUS %08X", *reg(0xC000));
		return false;
	}

	// intel_guc_ct_enable(): the buffer from GuC first, then the one to it
	const struct { uint32_t key, value; bool address; } config[] {
		{KeyG2HDesc, m.ct.ggtt + CtDescSize, true}, {KeyG2HAddress, m.ct.ggtt + 2 * CtDescSize + CtH2GSize, true}, {KeyG2HSize, CtG2HSize, false},
		{KeyH2GDesc, m.ct.ggtt, true}, {KeyH2GAddress, m.ct.ggtt + 2 * CtDescSize, true}, {KeyH2GSize, CtH2GSize, false}
	};
	uint32_t request[4];
	for (auto &entry : config) {
		selfCfg(request, entry.key, entry.value, entry.address);
		if (!guc70Send(mmio, request)) {
			snprintf(text, room, "GuC runs, buffer setting %X refused with %08X", entry.key, *reg(0xC180));
			return false;
		}
	}
	const uint32_t enable[4] {ActionControlCtb, 1, 0, 0};
	if (!guc70Send(mmio, enable)) {
		snprintf(text, room, "GuC runs, the buffers were not enabled, answer %08X", *reg(0xC180));
		return false;
	}

	// intel_huc_auth() by GuC. The answer is polled
	const uint32_t action[] {ActionAuthHuC, m.hucFile.ggtt + m.hucSignature};
	uint32_t answer = 0;
	if (link.send(action))
		answer = link.wait(1000, [&link](uint16_t from, uint32_t header) {
			return from == link.fence && hxgFromGuC(header) && hxgType(header) != HxgBusy;
		});
	verified = guc70Wait(mmio, 0xD3B0, 7, 1, 1, 500); // HUC_STATUS2, HUC_FW_VERIFIED
	snprintf(text, room, "GuC %u.%u.%u running, HuC %sauthenticated, answer %08X, HUC_STATUS2 %08X, device %04X",
			 m.guc.version >> 16, (m.guc.version >> 8) & 0xFF, m.guc.version & 0xFF, verified ? "" : "not ", answer, *reg(0xD3B0), device);
	return true;
}

void IGFX::loadGuC70(IOService *accelerator, IOService *provider) {
	using namespace GuC70;
	auto report = [accelerator](const char *text) {
		SYSLOG("igfx", "GuC70: %s", text);
		accelerator->setProperty("weg-guc70", text);
	};

	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);
	if (!mmio || !provider)
		return report("no registers or PCI device");
	auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	if (auto error = guc70Prepare(accelerator))
		return report(error);

	// The context, its ring and the target of the run, and its page table, empty: commands through GGTT never walk it
	// shortcut: stays allocated, once per boot
	GuC70Buffer context {};
	uint64_t pml4 = 0;
	if (guc70Run) {
		context = guc70Allocate(accelerator, 4 * PageSize);
		auto page = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
			PageSize, 0x7FFFFFF000ULL);
		if (!context.cpu || !page)
			return report("no memory for the run");
		bzero(page->getBytesNoCopy(), PageSize);
		pml4 = page->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
	}

	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(guc70ForceWake);
	forceWake(accelerator, true, 7);
	// Decided before the load, GuC gets the scheduler and the one engine only for the run
	void *streamer = guc70Run ? guc70VideoEnhance(accelerator, mmio) : nullptr;
	GuC70Engine engine {};
	if (streamer)
		engine.save(mmio); // before GuC sees the engine

	char text[512];
	bool verified = false;
	GuC70Link link {mmio, guc70Memory.ct.cpu};
	const bool running = guc70Start(provider, link, streamer ? 1U << VideoEnhanceClass : AllClasses, streamer != nullptr,
		verified, text, sizeof(text));
	if (running && streamer) {
		link.count = 0;
		guc70Submit(link, context.cpu, context.ggtt, pml4, engine.status, text, sizeof(text));
	} else if (running && guc70Run) {
		const size_t used = strlen(text);
		snprintf(text + used, sizeof(text) - used, "; run: skipped, not IGScheduler5 or the video enhance engine is busy, MI_MODE %08X", *reg(0x1A09C));
	}

	if (streamer)
		engine.giveBack(mmio);
	else if (!verified)
		resetGPUDomain(mmio, 1U << 5); // GEN9_GRDOM_GUC
	forceWake(accelerator, false, 7);
	// Apple's own resync of the context status buffer, after our ForceWake as it takes its own
	if (streamer)
		reinterpret_cast<void (*)(void *)>(guc70ResetOnWake)(streamer);
	report(text);
}

// -igfxguc70 with igfxfw=1: IGScheduler4 submits through GuC 70. The lock covers the buffers, the table and the counts
static struct {
	IOLock *lock;
	mach_vm_address_t updateRingTail;
	bool active; // chosen at boot, the GuC 9.39 of Apple is never loaded
	bool up;     // GuC runs and takes submissions
	uint32_t generation; // of the loads and stops, each one forgets every context
	IOService *accelerator;
	GuC70Link link;
	GuC70::ContextTable table;
	uint32_t registered, submitted, refused, errors, lowContexts, interrupts;
	uint32_t lastError[3]; // of GuC: header, first dword after it and fence
	// The first submissions since the load, for the dump at a hang
	struct { uint8_t id, engine; uint32_t tail, descriptor; } first[4];
	uint32_t firstCount;
	void *last; // the context submitted last, for the dump
	GuC70::StampOrder order;
	// What cannot go to GuC yet, sent by guc70Flush. flushLock is held over each of its sends, taken before lock
	IOLock *flushLock;
	thread_call_t flush;
	GuC70::WaitList waiting;
	bool flushing, paused; // paused over a GPU reset
	uint32_t waits, queued; // of that order
	// What GuC reported reset, and what of it was asked for at a hang
	uint32_t resets, resetContext, engineResets;
	uint32_t sleeps; // GuC told of
} guc70Scheduler;

static void guc70ForceWakeScheduler(bool on) {
	reinterpret_cast<void (*)(void *, bool, uint32_t)>(guc70ForceWake)(guc70Scheduler.accelerator, on, 7);
}

// Where the registers of the engines start, in Apple's order
static constexpr uint32_t GuC70RingBase[] {0x2000, 0x12000, 0x22000, 0x1A000};

// What GuC sent since the last look. With the lock held
static void guc70Drain() {
	using namespace GuC70;
	auto &s = guc70Scheduler;
	uint16_t from = 0;
	uint32_t data[2] {};
	while (uint32_t header = s.link.receive(from, &data)) {
		const uint32_t type = hxgType(header), action = hxgAction(header);
		if (type == HxgEvent && action == ActionModeDone && !data[1]) {
			s.table.disabled(data[0]);
		} else if (type == HxgEvent && action == ActionDeregisterDone) {
			s.table.release(data[0]);
		} else if (type == HxgEvent && action == ActionContextReset) {
			s.resets++;
			s.resetContext = data[0];
		} else if (type == HxgFailure || (type == HxgEvent && action == ActionEngineFailure)) {
			s.errors++;
			s.lastError[0] = header;
			s.lastError[1] = data[0];
			s.lastError[2] = from;
		}
	}
}

// Not from a submission: it writes to the registry
static void guc70Report() {
	auto &s = guc70Scheduler;
	char text[384];
	IOLockLock(s.lock);
	snprintf(text, sizeof(text), "submission %s: %u contexts registered, %u more submissions, %u refused, %u below the bias, "
		"%u interrupts, %u errors, last %08X %08X fence %u, %u contexts reset by GuC, %u engine resets, %u waits, "
		"%u queued on the CPU, %u there now", s.up ? "on" : "off", s.registered, s.submitted, s.refused, s.lowContexts,
		s.interrupts, s.errors, s.lastError[0], s.lastError[1], s.lastError[2], s.resets, s.engineResets, s.waits, s.queued,
		s.waiting.count);
	IOLockUnlock(s.lock);
	s.accelerator->setProperty("weg-guc70-run", text);
}

// With the lock held. The buffer to GuC can be full, wait for it then
template <size_t N>
static bool guc70SendWait(const uint32_t (&action)[N]) {
	for (uint32_t i = 0; i < 100; i++) {
		if (guc70Scheduler.link.send(action))
			return true;
		guc70Drain();
		IOSleep(1);
	}
	return false;
}

// Instead of IGScheduler4::push. GuC 9.39 gets the tail of the ring in its work item and puts it into the context,
// GuC 70 reads it from the context. The first submission of a context registers it
static bool guc70Push(void *context, uint32_t tail) {
	using namespace GuC70;
	auto &s = guc70Scheduler;
	const uint32_t engine = getMember<uint8_t>(context, 0x62);
	const uint64_t descriptor = getMember<uint64_t>(context, 0x79);
	const uint32_t lrca = static_cast<uint32_t>(descriptor);
	if (engine >= Classes)
		return false;
	reinterpret_cast<void (*)(void *, uint32_t)>(s.updateRingTail)(context, tail);

	bool sent = false;
	const uint32_t errors = s.errors;
	guc70ForceWakeScheduler(true);
	IOLockLock(s.lock);
	if (s.up) {
		guc70Drain();
		uint32_t id = s.table.find(context);
		if (id) {
			const uint32_t submit[] {fastRequest(ActionSchedule), id};
			sent = guc70SendWait(submit);
			s.submitted += sent;
		} else if ((id = s.table.add(context))) {
			uint32_t registration[12], policy[8];
			// CTX_DESC_FORCE_RESTORE as i915 registers a context, the other bits are those Apple gave it
			registerContext(registration, id, engineClass(engine), descriptor | 4);
			// No time slices and no time limit for a preemption: the one hang seen with i915's values was in compute work, and
			// its report showed preempted contexts
			contextPolicy(policy, id, 0, 0);
			const uint32_t enable[] {fastRequest(ActionModeSet), id, 1};
			if (!guc70SendWait(registration))
				s.table.release(id);
			else
				sent = guc70SendWait(policy) && guc70SendWait(enable);
			s.registered += sent;
			s.lowContexts += (lrca & ~0xFFFU) < WOPCMTotal - wopcmBase(guc70Memory.huc.upload);
		}
		s.refused += !sent;
		if (s.firstCount < arrsize(s.first))
			s.first[s.firstCount++] = {static_cast<uint8_t>(id), static_cast<uint8_t>(engine), tail, lrca};
		s.last = context;
	}
	IOLockUnlock(s.lock);
	guc70ForceWakeScheduler(false);
	if (s.errors != errors)
		SYSLOG("igfx", "GuC70: error %08X %08X, fence %u", s.lastError[0], s.lastError[1], s.lastError[2]);
	SYSLOG_COND(!sent, "igfx", "GuC70: submission of engine %u refused", engine);
	return sent;
}

// Before Apple frees a context GuC has to be done with it: disabled, then deregistered. False if GuC did not answer,
// its memory must stay then
static bool guc70Release(void *context) {
	using namespace GuC70;
	auto &s = guc70Scheduler;
	IOLockLock(s.lock);
	const uint32_t id = s.table.find(context), generation = s.generation;
	if (s.last == context)
		s.last = nullptr;
	IOLockUnlock(s.lock);
	// Never submitted, or forgotten by a load since
	if (!id)
		return true;

	// Sends one request and reads until done() or a new load, which makes GuC forget the context
	auto request = [&s, generation](const auto &action, auto done) {
		IOLockLock(s.lock);
		bool finished = s.generation != generation;
		const bool sent = !finished && guc70SendWait(action);
		IOLockUnlock(s.lock);
		for (uint32_t ms = 0; sent && !finished && ms < 500; ms++) {
			IOSleep(1);
			IOLockLock(s.lock);
			guc70Drain();
			finished = s.generation != generation || done();
			IOLockUnlock(s.lock);
		}
		return finished;
	};
	guc70ForceWakeScheduler(true);
	const uint32_t disable[] {fastRequest(ActionModeSet), id, 0};
	const uint32_t deregister[] {fastRequest(ActionDeregister), id};
	const bool done = request(disable, [&s, id]() { return s.table.isDisabled(id); }) &&
		request(deregister, [&s, id, context]() { return !s.table.holds(id, context); });
	guc70ForceWakeScheduler(false);
	SYSLOG_COND(!done, "igfx", "GuC70: context %u was not deregistered, its memory stays", id);
	return done;
}

// GuC stops or starts again, it knows no context after that
static void guc70Down() {
	auto &s = guc70Scheduler;
	IOLockLock(s.lock);
	s.up = false;
	s.generation++;
	s.table.clear();
	s.order.clear();
	s.waiting.clear();
	s.firstCount = 0;
	s.last = nullptr;
	IOLockUnlock(s.lock);
}

// Instead of Apple's load of GuC 9.39, on boot, on wake and after a hang. `accelerator` is the IntelAccelerator
static bool guc70LoadScheduler(IOService *accelerator) {
	using namespace GuC70;
	auto &s = guc70Scheduler;
	guc70Down();
	s.accelerator = accelerator;
	auto mmio = getMember<uint8_t *>(accelerator, 0x11F8);

	char text[256];
	bool running = false, verified = false;
	auto error = guc70Prepare(accelerator);
	GuC70Link link {mmio, guc70Memory.ct.cpu};
	if (error) {
		snprintf(text, sizeof(text), "%s", error);
	} else {
		auto reg = [mmio](uint32_t offset) { return reinterpret_cast<volatile uint32_t *>(mmio + offset); };
		guc70ForceWakeScheduler(true);
		running = guc70Start(accelerator->getProvider(), link, AllClasses, true, verified, text, sizeof(text));
		if (running) {
			// The reset drops what IGHardwareGuC::initInterrupts wrote, the same values as for GuC 9.39
			*reg(0xC550) = 0xFFEEFFEE; // GUC_BCS_RCS_IER
			*reg(0xC554) = 0xFFFFFFEE; // GUC_VCS2_VCS1_IER
			*reg(0xC558) = 0xFFFFFFEE; // GUC_WD_VECS_IER
			*reg(0xC3E4) = 0xA;        // GUC_MAX_IDLE_COUNT
			// GuC has to get the context switch events, unmask them as the run of -igfxguc70run did
			for (size_t i = 0; i < arrsize(GuC70RingBase); i++)
				*reg(GuC70RingBase[i] + 0xA8) &= ~(1U << 8);
		} else {
			resetGPUDomain(mmio, 1U << 5); // GEN9_GRDOM_GUC
		}
		guc70ForceWakeScheduler(false);
	}
	if (running) {
		IOLockLock(s.lock);
		s.link = link;
		s.up = true;
		IOLockUnlock(s.lock);
	}
	SYSLOG("igfx", "GuC70: %s", text);
	accelerator->setProperty("weg-guc70", text);
	guc70Report();
	return running;
}

// At a GPU hang, on the screen of a boot with -v: whether GuC read the requests, got the context switch events
// (the read pointer of the context status buffer follows the write pointer then) and what was submitted first
static void guc70Dump(uint32_t engine) {
	auto &s = guc70Scheduler;
	if (!s.up || engine >= arrsize(GuC70RingBase))
		return;
	auto mmio = s.link.mmio;
	const uint32_t base = GuC70RingBase[engine];
	auto reg = [mmio](uint32_t offset) { return *reinterpret_cast<volatile uint32_t *>(mmio + offset); };
	SYSLOG("igfx", "GuC70 dump: CSB %08X exec %08X %08X IMR %08X MODE %08X IER %08X head %08X tail %08X MI %08X GUC %08X",
		reg(base + 0x3A0), reg(base + 0x234), reg(base + 0x238), reg(base + 0xA8), reg(base + 0x29C), reg(0xC550),
		reg(base + 0x34), reg(base + 0x30), reg(base + 0x9C), reg(0xC000));
	IOLockLock(s.lock);
	guc70Drain();
	auto h2g = reinterpret_cast<volatile GuC70::CtDesc *>(s.link.ct);
	auto g2h = reinterpret_cast<volatile GuC70::CtDesc *>(s.link.ct + GuC70::CtDescSize);
	SYSLOG("igfx", "GuC70 dump: h2g %u/%u/%u g2h %u/%u/%u reg %u again %u refused %u waits %u queued %u irq %u errors %u %08X %08X %u",
		h2g->head, h2g->tail, h2g->status, g2h->head, g2h->tail, g2h->status, s.registered, s.submitted, s.refused,
		s.waits, s.queued, s.interrupts, s.errors, s.lastError[0], s.lastError[1], s.lastError[2]);
	auto &f = s.first;
	SYSLOG("igfx", "GuC70 dump: first id/engine/tail/lrc %u/%u/%X/%08X %u/%u/%X/%08X %u/%u/%X/%08X %u/%u/%X/%08X",
		f[0].id, f[0].engine, f[0].tail, f[0].descriptor, f[1].id, f[1].engine, f[1].tail, f[1].descriptor,
		f[2].id, f[2].engine, f[2].tail, f[2].descriptor, f[3].id, f[3].engine, f[3].tail, f[3].descriptor);
	// The entries of the context status buffer, and head and tail in the image of the context submitted last
	uint32_t csb[12];
	for (uint32_t i = 0; i < arrsize(csb); i++)
		csb[i] = reg(base + 0x370 + i * 4);
	const uint32_t *state = nullptr;
	if (s.last) {
		// Apple's buffer of the image, its CPU address. The registers are in the second page
		auto image = static_cast<uint8_t **>(getMember<void *>(s.last, 0x88))[7];
		state = reinterpret_cast<const uint32_t *>(image + PAGE_SIZE);
	}
	SYSLOG("igfx", "GuC70 dump: csb %X:%X %X:%X %X:%X %X:%X %X:%X %X:%X last head %X tail %X", csb[0], csb[1], csb[2],
		csb[3], csb[4], csb[5], csb[6], csb[7], csb[8], csb[9], csb[10], csb[11], state ? state[5] : 0, state ? state[7] : 0);
	IOLockUnlock(s.lock);
}

// The GuC to host interrupt, on the work loop of the accelerator
static void guc70Interrupt() {
	auto &s = guc70Scheduler;
	IOLockLock(s.lock);
	const bool up = s.up;
	if (up) {
		s.interrupts++;
		guc70Drain();
	}
	IOLockUnlock(s.lock);
	// The interrupt can come before the first load has set the accelerator
	if (up)
		guc70Report();
}

// The IGHardwareGuC that runs, null between sleep or a GPU reset and the next load
static void *gucObject;

bool IGFX::wrapLoadGuCBinary(void *that, bool flag) {
	if (guc70Scheduler.active) {
		// Apple's shared data and context pool, createUkContext uses them right after. Not through WEG's route,
		// which adds what GuC 9.39 takes
		auto accelerator = getMember<IOService *>(that, 0x38);
		const bool loaded = FunctionCast(wrapInitSchedControl, callbackIGFX->orgInitSchedControl)(that, nullptr) &&
			guc70LoadScheduler(accelerator);
		if (loaded) {
			callbackIGFX->gucMMIO = getMember<uint8_t *>(accelerator, 0x11F8);
			__atomic_store_n(&gucObject, that, __ATOMIC_RELEASE);
		}
		return loaded;
	}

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

	// Allocated once and kept for the loads after sleep and a GPU reset
	static uint64_t huc;
	if (!huc && mmio && callbackIGFX->loadHuC) {
		auto buffer = FunctionCast(wrapIgBufferWithOptions, callbackIGFX->orgIgBufferWithOptions)(
			getMember<void *>(accelerator, 0x150), HuCBufferSize, 2, 0);
		if (buffer) {
			// The image and its signature, laid out as in the file
			lilu_os_memcpy(static_cast<uint8_t **>(buffer)[7], HuCFirmwareKBL, HuCFirmwareKBLSize + GuCFirmwareSignatureSize);
			huc = FunctionCast(wrapIgBufferGetGpuVirtualAddress, callbackIGFX->orgIgBufferGetGpuVirtualAddress)(buffer);
		}
		if (huc < HuCGGTTBias) {
			SYSLOG("igfx", "HuC: no usable buffer for the firmware, address %llX", huc);
			huc = 0;
			callbackIGFX->loadHuC = false; // not on every wake
		}
	}
	bool hucSent = false;

	// i915 tries the load up to three times on Gen9, with a reset before each one
	for (uint32_t attempt = 1; ; attempt++) {
		if (mmio)
			resetGPUDomain(mmio, 1U << 5); // GEN9_GRDOM_GUC

		if (huc) // HuC goes in before GuC
			hucSent = hucUpload(mmio, huc);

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

	// intel_huc_auth(): GuC checks the signature (action 0x4000), HUC_STATUS2 tells the result
	if (r && hucSent && callbackIGFX->orgHostToGuCAction) {
		uint32_t status = 0;
		reinterpret_cast<bool (*)(void *, uint32_t, uint32_t, int, uint32_t *)>(callbackIGFX->orgHostToGuCAction)(
			that, 0x4000, static_cast<uint32_t>(huc + HuCFirmwareKBLSize), 1500, &status);
		auto verified = reinterpret_cast<volatile uint32_t *>(mmio + 0xD3B0);
		for (size_t i = 0; i < 500 && !(*verified & 0x80); i++)
			IODelay(100);
		SYSLOG("igfx", "HuC: %sauthenticated, answer %08X, HUC_STATUS2 %08X, WOPCM %08X, address %llX",
			   (*verified & 0x80) ? "" : "not ", status, *verified, *reinterpret_cast<volatile uint32_t *>(mmio + 0xC340), huc);
	}

	// i915 4.19 sends SAMPLE_FORCEWAKE (action 6, render and media) before it enables GuC submission,
	// Apple never does. Sent after every firmware load
	if (r && callbackIGFX->orgHostToGuCAction) {
		uint32_t status = 0;
		reinterpret_cast<bool (*)(void *, uint32_t, uint32_t, int, uint32_t *)>(callbackIGFX->orgHostToGuCAction)(that, 6, 3, 1500, &status);
		if (status != 0xF0000000)
			SYSLOG("igfx", "GuC did not accept SAMPLE_FORCEWAKE, status %08X", status);
	}

	if (accelerator)
		forceWake(accelerator, false, 7);

	if (r)
		__atomic_store_n(&gucObject, that, __ATOMIC_RELEASE);

	return r;
}

static mach_vm_address_t orgRoutedHostToGuC, gucSafeForceWake;

// i915 takes ForceWake around every command to GuC (intel_guc_send_mmio), Apple around none. After sleep nothing
// else keeps the GT awake: the command is lost, the answer reads 0 and no doorbell is allocated
static bool wrapHostToGuC(void *that, uint32_t action, uint32_t data, int timeout, uint32_t *status) {
	// What Apple asks GuC 9.39 for, doorbells and log flushes, GuC 70 does not know
	if (guc70Scheduler.active) {
		if (status)
			*status = 0xF0000000;
		return true;
	}
	auto call = reinterpret_cast<bool (*)(void *, uint32_t, uint32_t, int, uint32_t *)>(orgRoutedHostToGuC);
	auto forceWake = reinterpret_cast<void (*)(void *, bool, uint32_t)>(gucSafeForceWake);
	auto accelerator = getMember<void *>(that, 0x38);
	uint32_t response = 0;
	forceWake(accelerator, true, 7);
	bool r = call(that, action, data, timeout, &response);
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
	uint32_t byGuCEngine;
	IOSimpleLock *lock;
	void *hung, *replay;
	uint64_t lastTime;
	// shortcut: only submissions with a stamp, the last 512 of them. The tail of the next one of the same
	// context covers those without
	GuCSubmissions submitted;
	// The ring interrupt masks at the hang
	uint32_t interruptMask[4];
	// For the log
	uint32_t count, replayed;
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
	}
	forceWake(accelerator, false, 7);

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

// Whether a submission of `context` has to wait for another of its channel. With the lock held
static bool guc70Blocked(const void *context, uint32_t channel) {
	uint32_t previous = 0;
	return guc70Scheduler.order.waits(channel, context, previous) &&
		gucUnfinished(guc70Scheduler.accelerator, {nullptr, 0, previous, channel, false});
}

// With the lock held. The thread call runs only while something waits
static void guc70StartFlush() {
	auto &s = guc70Scheduler;
	if (!s.flushing && s.waiting.count) {
		s.flushing = true;
		thread_call_enter(s.flush);
	}
}

// Sends what guc70Submit held back, the oldest of each channel once the stamps before it have arrived
static void guc70Flush(thread_call_param_t, thread_call_param_t) {
	auto &s = guc70Scheduler;
	for (bool done = false; !done;) {
		IOLockLock(s.flushLock);
		IOLockLock(s.lock);
		const uint32_t generation = s.generation;
		const uint32_t i = s.paused ? s.waiting.count : s.waiting.next([](const GuC70::WaitList::Entry &entry) {
			return !guc70Blocked(entry.context, entry.channel);
		});
		const bool found = i < s.waiting.count;
		GuC70::WaitList::Entry entry {};
		if (found)
			entry = s.waiting.entries[i];
		done = !s.waiting.count;
		if (done)
			s.flushing = false;
		IOLockUnlock(s.lock);
		if (found) {
			// The ring of the context of a hang is empty, write only the stamp so that the waiters go on
			if (entry.stampOnly)
				reinterpret_cast<void (*)(void *, uint32_t, uint32_t *)>(gucRecovery.resubmitStamp)(
					getMember<void *>(entry.context, 0x98), entry.stamp, &entry.tail);
			const bool sent = guc70Push(entry.context, entry.tail);
			__atomic_store_n(&gucIdle.lastPush, mach_absolute_time(), __ATOMIC_RELEASE);
			IOLockLock(s.lock);
			// A load since has dropped the list
			if (s.generation == generation) {
				if (sent && entry.stamped)
					s.order.record(entry.channel, entry.context, entry.stamp);
				s.waiting.erase(i);
			}
			IOLockUnlock(s.lock);
		}
		IOLockUnlock(s.flushLock);
		if (!done && !found)
			IOSleep(1);
	}
}

// GuC 70 keeps no order between contexts, while the stamps of a channel have to be written in the order of the
// submissions (see GuC70::StampOrder). So a context goes to GuC only once another before it on the channel is done:
// for 2 s the submission waits here, after that in the list of guc70Flush. Never out of order
// shortcut: one context per channel at a time, as a port of Apple's host scheduler without its second element
static bool guc70Submit(void *context, uint32_t tail, bool stamped, uint32_t stamp) {
	auto &s = guc70Scheduler;
	const uint32_t channel = getMember<uint32_t>(getMember<void *>(context, 0xA0), 0x20);
	for (uint32_t polls = 0;; polls++) {
		IOLockLock(s.lock);
		// Behind what waits already, and nothing goes to GuC during a reset
		const bool behind = s.paused || s.waiting.has(channel);
		if (!behind && !guc70Blocked(context, channel)) {
			s.waits += polls != 0;
			const uint32_t generation = s.generation;
			GuC70::StampOrder::Entry before {};
			if (stamped && channel < GuC70::StampOrder::Channels) {
				before = s.order.entries[channel];
				s.order.record(channel, context, stamp);
			}
			IOLockUnlock(s.lock);
			const bool sent = guc70Push(context, tail);
			if (!sent && stamped && channel < GuC70::StampOrder::Channels) {
				// Its stamp never comes, nobody may wait for it
				IOLockLock(s.lock);
				if (s.generation == generation)
					s.order.entries[channel] = before;
				IOLockUnlock(s.lock);
			}
			return sent;
		}
		const bool queued = (behind || polls >= 2000) && s.waiting.add({context, channel, tail, stamp, stamped, false});
		if (queued) {
			s.queued++;
			guc70StartFlush();
		}
		IOLockUnlock(s.lock);
		if (queued)
			return true;
		if (polls >= 4000) {
			SYSLOG("igfx", "GuC70: no room for a submission of channel %u", channel);
			return false;
		}
		if (polls < 100)
			IODelay(10);
		else
			IOSleep(1);
	}
}

// Around a reset of the GPU: returns once guc70Flush sends nothing
static void guc70Pause(bool on) {
	auto &s = guc70Scheduler;
	IOLockLock(s.flushLock);
	IOLockLock(s.lock);
	s.paused = on;
	IOLockUnlock(s.lock);
	IOLockUnlock(s.flushLock);
}

// After GuC has reset the engine of `hung`: what it had of it goes to the front of the list, to have its stamps written
static uint32_t guc70Requeue(void *accelerator, void *hung) {
	auto &s = guc70Scheduler;
	uint32_t requeued = 0;
	IOLockLock(s.lock);
	s.waiting.hung(hung);
	IOSimpleLockLock(gucRecovery.lock);
	for (uint32_t i = gucRecovery.submitted.count; i > gucRecovery.submitted.oldest(); i--) {
		auto &e = gucRecovery.submitted.at(i - 1);
		if (e.context == hung && gucUnfinished(accelerator, e) && !s.waiting.has(hung, e.stamp))
			requeued += s.waiting.addFirst({hung, e.index, e.tail, e.stamp, true, true});
	}
	IOSimpleLockUnlock(gucRecovery.lock);
	guc70StartFlush();
	IOLockUnlock(s.lock);
	return requeued;
}

static bool gucPush(void *that, void *context, uint32_t tail, uint32_t unused, bool stamped, bool flag, uint32_t stamp) {
	auto push = [&]() {
		if (guc70Scheduler.active)
			return guc70Submit(context, tail, stamped, stamp);
		return reinterpret_cast<bool (*)(void *, void *, uint32_t, uint32_t, bool, bool)>(gucRecovery.push)(that, context,
			tail, unused, stamped, flag);
	};
	if (!gucIdle.kick)
		return push();
	__atomic_fetch_add(&gucIdle.pushing, 1, __ATOMIC_ACQ_REL);
	// Before the GPU can finish the work, so that its interrupt is on by then
	reinterpret_cast<void (*)(void *)>(gucIdle.kick)(getMember<void *>(that, 0x10));
	bool r = push();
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
	bool idle = !__atomic_load_n(&gucIdle.pushing, __ATOMIC_ACQUIRE) &&
		!__atomic_load_n(&guc70Scheduler.waiting.count, __ATOMIC_ACQUIRE);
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
	const auto stamp = getMember<uint32_t>(getMember<void *>(context, 0x98), 0x44);
	if (stamped) {
		auto index = getMember<uint32_t>(getMember<void *>(context, 0xA0), 0x20);
		IOSimpleLockLock(gucRecovery.lock);
		gucRecovery.submitted.add({context, tail, stamp, index, flag});
		IOSimpleLockUnlock(gucRecovery.lock);
	}
	bool r = gucPush(that, context, tail, unused, stamped, flag, stamp);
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
	if (guc70Scheduler.active) {
		IOLockLock(guc70Scheduler.flushLock); // not while guc70Flush sends it
		IOLockLock(guc70Scheduler.lock);
		guc70Scheduler.order.forget(that);
		guc70Scheduler.waiting.forget(that);
		IOLockUnlock(guc70Scheduler.lock);
		IOLockUnlock(guc70Scheduler.flushLock);
		// Kept, not freed, while GuC may still use it
		if (!guc70Release(that))
			return;
	}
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
	if (guc70Scheduler.active)
		guc70Dump(engine);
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
		} else if (again && !oldest) {
			oldest = &s;
		}
	}
	if (!*context && oldest)
		*context = oldest->context;
	gucRecovery.hung = *context;
	IOSimpleLockUnlock(gucRecovery.lock);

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
		gucPush(scheduler, s.context, s.tail, 0, true, s.flag, s.stamp);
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
	if (!gucRecovery.byGuC) {
		if (guc70Scheduler.active)
			guc70Pause(true);
		resetGPUDomain(getMember<uint8_t *>(accelerator, 0x11F8), 1U << 0);
		if (guc70Scheduler.active) {
			guc70Down(); // it went with the GPU, what waited is replayed with the rest
			guc70Pause(false);
		}
	}

	// Drop the hung batch: the steps of Apple's host scheduler
	reinterpret_cast<void (*)(void *)>(gucRecovery.beginReset)(context);
	reinterpret_cast<void (*)(void *)>(gucRecovery.resetRing)(getMember<void *>(context, 0x98));
	reinterpret_cast<void (*)(void *)>(gucRecovery.endReset)(context);

	// GuC reset this engine only and the others run on, nothing is started again
	if (gucRecovery.byGuC) {
		gucRecovery.replayed = 0;
		gucRestoreInterrupts(accelerator);
		if (guc70Scheduler.active)
			gucRecovery.replayed = guc70Requeue(accelerator, context);
		else
			gucResubmit(that, context, engine);
		forceWake(accelerator, false, 7);
		absolutetime_to_nanoseconds(mach_absolute_time(), &gucRecovery.lastTime);
		gucRecovery.byGuCTime = gucRecovery.lastTime;
		gucRecovery.byGuCEngine = engine;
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

// i915 gives GuC the image of an idle context to reload a reset engine from. Copy that of a context of this engine
// which has finished work and is not the hung one
static bool gucFillGolden(void *accelerator, void *hung, uint32_t engine, uint8_t *to, size_t size) {
	bool filled = false;
	IOSimpleLockLock(gucRecovery.lock); // against the context being freed
	for (uint32_t i = gucRecovery.submitted.oldest(); i < gucRecovery.submitted.count && !filled; i++) {
		auto &s = gucRecovery.submitted.at(i);
		if (!s.context || s.context == hung || getMember<uint8_t>(s.context, 0x62) != engine || gucUnfinished(accelerator, s))
			continue;
		if (auto image = getMember<uint8_t **>(s.context, 0x88)) {
			lilu_os_memcpy(to, image[7], size);
			filled = true;
		}
	}
	IOSimpleLockUnlock(gucRecovery.lock);
	return filled;
}

// i915 guc_context_revoke(): a context which GuC cannot preempt in 1 us when it is disabled is reset off its engine,
// which GuC reports. `engine` as Apple numbers them
static bool guc70ResetEngine(void *accelerator, void *context, uint32_t engine) {
	using namespace GuC70;
	auto &s = guc70Scheduler;
	const uint32_t engineClassOfGuC = engineClass(engine);
	// The image of a render context of Apple has 20 pages, the rest of the golden area stays zero
	if (!gucFillGolden(accelerator, context, engine, guc70Memory.ads.cpu + goldenOffset(engineClassOfGuC),
			engine ? contextSize(engineClassOfGuC) : 20 * PageSize))
		return false;

	uint32_t policy[8];
	IOLockLock(s.lock);
	guc70Drain();
	const uint32_t id = s.up ? s.table.find(context) : 0, resets = s.resets;
	contextPolicy(policy, id, 0, 1);
	const bool sent = id && guc70SendWait(policy);
	IOLockUnlock(s.lock);
	// Disabled and deregistered, the next submission registers it anew
	if (!sent || !guc70Release(context))
		return false;

	IOLockLock(s.lock);
	guc70Drain();
	// Not if it yielded all the same: then nothing is known of the engine
	const bool reset = s.resets != resets && s.resetContext == id;
	s.engineResets += reset;
	IOLockUnlock(s.lock);
	guc70Report();
	return reset;
}

// Apple's engine reset saves a list of registers, writes GDRST and restores them. i915 with GuC asks GuC to
// reset the engine instead (intel_guc_reset_engine), so do that here and leave Apple's GDRST empty. When GuC
// cannot, or the engine hung again soon, Apple's reset runs as it is and wrapGuCProcessReset resets the whole GPU
static bool wrapGuCResetEngine(void *that, void *context) {
	auto original = reinterpret_cast<bool (*)(void *, void *)>(gucRecovery.resetEngine);
	auto engine = getMember<uint8_t>(that, 0x40);
	uint64_t now = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	const bool guc70 = guc70Scheduler.active;
	if (!context || context != gucRecovery.hung || (!guc70 && !gucPower.ads) || engine >= 4 ||
		(gucRecovery.byGuCTime && now - gucRecovery.byGuCTime < 60 * NSEC_PER_SEC))
		return original(that, context);

	// With these flags Apple only clears a wait of the ring and does not reset
	auto accelerator = getMember<void *>(that, 0x10);
	auto guc = getMember<void *>(getMember<void *>(accelerator, 0x1208), 0x478);
	auto state = getMember<uint8_t *>(that, 0x8B8 + engine * 8);
	// Apple's list: the count, then at 0x10 entries of 0x24 bytes with the register first and whether it is masked at 8
	auto list = getMember<uint8_t *>(that, 0x70);
	static constexpr uint32_t Max = 128;
	if ((!guc70 && !guc) || (getMember<uint32_t>(state, 0xBC) & 0xC) || !list || getMember<uint64_t>(list, 0) > Max ||
		(!guc70 && !gucFillGolden(accelerator, context, 0, static_cast<uint8_t **>(gucPower.buffer)[7] + GuCGolden, 20 * PAGE_SIZE))) {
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

	bool reset;
	uint32_t status = 0;
	if (guc70) {
		guc70Pause(true);
		reset = guc70ResetEngine(accelerator, context, engine);
	} else {
		// hostToGuCAction writes the action and the engine, the rest of intel_guc_reset_engine goes in here:
		// three zeroes, stage 0 and the shared page
		for (uint32_t i = 0; i < 4; i++)
			*reg(0xC188 + i * 4) = 0;
		*reg(0xC198) = gucPower.ads + GuCShared;
		wrapHostToGuC(guc, 3, engine, 1500, &status);
		reset = status == 0xF0000000;
	}
	for (uint32_t i = 0; i < count; i++)
		*reg(regs[i]) = masked[i] ? values[i] | 0xFFFF0000 : values[i];
	forceWake(accelerator, false, 7);

	if (!reset) {
		if (guc70)
			guc70Pause(false); // the reset of the whole GPU starts the engines, which submits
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
	if (guc70)
		guc70Pause(false);
	return r;
}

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

// GuC 70 has no S-state messages, i915 resets its client before the system sleeps and loads it again on wake
// (intel_guc_suspend)
static void guc70Sleep() {
	auto &s = guc70Scheduler;
	IOLockLock(s.lock);
	const bool up = s.up;
	IOLockUnlock(s.lock);
	if (!up)
		return;

	guc70ForceWakeScheduler(true);
	IOLockLock(s.lock);
	const uint32_t request[4] {GuC70::ActionClientSoftReset};
	const bool accepted = guc70Send(s.link.mmio, request);
	const uint32_t answer = *reinterpret_cast<volatile uint32_t *>(s.link.mmio + 0xC180);
	const uint32_t sleeps = ++s.sleeps;
	IOLockUnlock(s.lock);
	guc70Down();
	guc70ForceWakeScheduler(false);

	char text[96];
	snprintf(text, sizeof(text), "client soft reset %s, answer %08X, sleep %u", accepted ? "accepted" : "refused", answer, sleeps);
	s.accelerator->setProperty("weg-guc70-sleep", text);
	SYSLOG("igfx", "GuC70: %s", text);
}

void IGFX::wrapSystemWillSleep(IOService *that) {
	DBGLOG("igfx", "systemWillSleep GuC callback");
	__atomic_store_n(&gucNotify.asleep, 1, __ATOMIC_RELEASE);
	if (gucNotify.call && thread_call_cancel(gucNotify.call)) {
		gucNotify.time = 0;
		__atomic_store_n(&gucNotify.pending, 0, __ATOMIC_RELEASE);
	}
	// GuC 70 gets no ENTER_S_STATE, it is loaded again on wake. Let the GPU finish before it is told, it takes no
	// submission after that
	if (guc70Scheduler.active) {
		auto accelerator = getMember<void *>(that, 0x10);
		if (gucPower.finishAllStamps)
			reinterpret_cast<void (*)(void *, uint32_t)>(gucPower.finishAllStamps)(getMember<void *>(accelerator, 0x380), 0x2B);
		guc70Sleep();
		return;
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

	// This is IGHardwareGuC class instance.
	// 0x478 from Ventura on, 0x260 up to Mojave
	const bool recent = getKernelVersion() >= KernelVersion::Ventura;
	auto &GuC = (reinterpret_cast<OSObject **>(that))[recent ? 143 : 76];
	DBGLOG("igfx", "reloading firmware on wake discovered IGHardwareGuC %d", GuC != nullptr);
	if (GuC) {
		__atomic_store_n(&gucObject, nullptr, __ATOMIC_RELEASE);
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

// Apple registers this with IGInterruptBridge for the IGHardwareGuC of the boot only: a later one asks too late,
// and nothing unregisters the freed one, a panic at its next interrupt. Pass it on to the one that runs
static void wrapGuCHardwareInterrupt(OSObject *, void *) {
	auto guc = __atomic_load_n(&gucObject, __ATOMIC_ACQUIRE);
	auto source = guc ? getMember<IOInterruptEventSource *>(guc, 0x948) : nullptr;
	if (source)
		source->interruptOccurred(nullptr, nullptr, 0);
}

void IGFX::wrapGuCToHostInterrupt(void *that, void *source, int count) {
	// Apple's handler reads the log of GuC 9.39 and answers it, the messages of GuC 70 are in its buffer
	if (guc70Scheduler.active)
		return guc70Interrupt();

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

	// The accel task that the HuC buffer is allocated with was read at its offset in 24H232 only
	if (loadHuC) {
		static constexpr uint8_t build[] {0xBE, 0x1C, 0xE6, 0x80, 0x99, 0x5C, 0x34, 0xCA, 0x97, 0x59, 0xC7, 0x87, 0x84, 0x20, 0xCF, 0x73};
		loadHuC = BaseDeviceInfo::get().cpuGeneration != CPUInfo::CpuGeneration::Skylake && matchesUUID(address, size, build);
		SYSLOG_COND(!loadHuC, "igfx", "HuC: only the KBL accelerator of macOS 15.8.2 is supported, off");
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
						{"__ZN13IGHardwareGuC32handleHardwareGuCToHostInterruptEP8OSObjectPv", wrapGuCHardwareInterrupt},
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

					// -igfxguc70: submit through GuC 70. Without one of these GuC 9.39 is used as without the option
					if (guc70) {
						auto updateRingTail = patcher.solveSymbol(index, "__ZN17IGHardwareContext14updateRingTailEj", address, size);
						patcher.clearError();
						auto &s = guc70Scheduler;
						s.lock = IOLockAlloc();
						s.flushLock = IOLockAlloc();
						s.flush = thread_call_allocate(guc70Flush, nullptr);
						// The push hook and the one of the context free come with the recovery
						if (gucRecovery.push && updateRingTail && s.lock && s.flushLock && s.flush) {
							s.updateRingTail = updateRingTail;
							s.active = true;
						} else {
							SYSLOG("igfx", "GuC70: not for submission, GuC 9.39 instead");
							guc70 = false;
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

					// GuC 70 takes the context as the host scheduler lays it out
					if (!guc70Scheduler.active) {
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
					}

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
