//
//  kern_igfx_guc70.hpp
//  WhateverGreen
//
//  The layouts of GuC 70 as i915 6.12 uses them on Kaby Lake: GuC 70.1.1 with HuC 4.0.0, and one context submitted
//  through it to try the submission i915 has not on Gen9.
//  Nothing here touches hardware, Tests/GuC70 checks it on the host.
//

#ifndef kern_igfx_guc70_hpp
#define kern_igfx_guc70_hpp

#include <stddef.h>
#include <stdint.h>

namespace GuC70 {

static constexpr uint32_t PageSize = 4096;
static constexpr uint32_t alignUp(uint32_t value, uint32_t to) { return (value + to - 1) & ~(to - 1); }

// intel_wopcm_init(): HuC goes below GuC with 16 KB reserved, Gen9 has 1 MB and no context area at the top
static constexpr uint32_t WOPCMTotal = 0x100000;
static constexpr uint32_t wopcmBase(uint32_t huc) { return alignUp(huc + 0x4000, 0x4000); }
static constexpr uint32_t wopcmSize(uint32_t huc) { return WOPCMTotal - wopcmBase(huc); }
// __check_layout(): GuC fits with its reserved area and stack, the Gen9 dword gap, and HuC fits
static constexpr bool wopcmFits(uint32_t guc, uint32_t huc) {
	return wopcmSize(huc) >= guc + 0x6000 && wopcmBase(huc) + 0x24000 + 4 <= wopcmSize(huc) && huc <= wopcmSize(huc) - 0x4000;
}
// GuC reads GGTT from WOPCMTotal - wopcmBase() (guc_init_ggtt_pin_bias) up to here
static constexpr uint32_t GGTTTop = 0xFEE00000;

// The upload of a firmware file and, for GuC, the memory it wants for itself. The signature follows the upload
struct Image {
	uint32_t upload, privateData, version;
};

static constexpr uint32_t SignatureSize = 256;

static inline uint32_t word(const uint8_t *file, uint32_t index) {
	const uint8_t *p = file + index * 4;
	return p[0] | (p[1] << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// struct uc_css_header
static inline bool parse(const uint8_t *file, size_t length, Image &image) {
	if (length < 128)
		return false;
	const uint32_t header = word(file, 1), size = word(file, 6), key = word(file, 7), modulus = word(file, 8), exponent = word(file, 9);
	if (key != SignatureSize / 4 || header - modulus - key - exponent != 32 || size < header || size - header > 0x100000)
		return false;
	image.upload = 128 + (size - header) * 4;
	image.privateData = word(file, 30);
	image.version = word(file, 16);
	return image.upload + SignatureSize <= length;
}

// The log buffer of a release build of i915: 8 KB of crash dump, 64 KB of debug log, 1 MB of captures
static constexpr uint32_t LogCrash = 0x2000, LogDebug = 0x10000, LogCapture = 0x100000;
static constexpr uint32_t LogSize = PageSize + LogCrash + LogDebug + LogCapture;

static constexpr uint32_t ParamCount = 14;

// guc_init_params(), written to SOFT_SCRATCH(1) and up
static inline void params(uint32_t (&out)[ParamCount], uint32_t log, uint32_t ads, uint16_t device, uint8_t revision, bool schedule) {
	for (auto &p : out)
		p = 0;
	// valid, notify on half full, captures in MB, the three sizes, the address
	out[0] = 1 | 2 | 4 | ((LogCrash / PageSize - 1) << 4) | ((LogDebug / PageSize - 1) << 6) |
		((LogCapture / 0x100000 - 1) << 10) | (log & ~(PageSize - 1));
	out[2] = schedule ? 0 : 1U << 14; // GUC_CTL_DISABLE_SCHEDULER
	out[3] = 1U << 6;  // no log
	out[4] = (ads / PageSize) << 1;
	out[5] = (static_cast<uint32_t>(device) << 16) | revision;
}

// intel_guc_fwif.h
struct Policies {
	uint32_t queueDepth[16], dpcPromoteTime, isValid, maxWorkItems, globalFlags, reserved[4];
};
struct SystemInfo {
	uint8_t mapping[16][32];
	uint32_t enabledMasks[16], generic[16];
};
struct RegSet {
	uint32_t address;
	uint16_t count, reserved;
};
struct Ads {
	RegSet regState[16][32];
	uint32_t reserved0, policies, systemInfo, reserved1, controlData;
	uint32_t goldenContext[16], engineStateSize[16];
	uint32_t privateData, reserved2;
	uint32_t captureInstance[2][16], captureClass[2][16], captureGlobal[2];
	uint32_t waklvLow, waklvHigh, waklvSize, reserved[11];
};
struct AdsBlob {
	Ads ads;
	Policies policies;
	SystemInfo info;
	uint32_t engineUsage[16][32][8];
};
static_assert(sizeof(Ads) == 4572, "guc_ads");
static_assert(sizeof(Policies) == 96, "guc_policies");
static_assert(sizeof(SystemInfo) == 640, "guc_gt_system_info");
static_assert(sizeof(AdsBlob) == 21692, "__guc_ads_blob");

// The engines of GT2 by GuC class: render, video, video enhance, blitter, and the size of a context image of each
static constexpr uint32_t Classes = 4, VideoEnhanceClass = 2;
static constexpr uint32_t AllClasses = (1U << Classes) - 1;
static constexpr uint32_t contextSize(uint32_t engine) { return (engine == 0 ? 22 : 2) * PageSize; }

// After the blob, with no workaround KLVs: golden contexts, the capture null list, the register lists, private data
static constexpr uint32_t GoldenOffset = alignUp(sizeof(AdsBlob), PageSize);
static constexpr uint32_t CaptureOffset = GoldenOffset + 28 * PageSize;
static constexpr uint32_t RegListOffset = CaptureOffset + PageSize;
static constexpr uint32_t PrivateOffset = RegListOffset + PageSize;
// Where the golden context of a GuC class is
static constexpr uint32_t goldenOffset(uint32_t engineClass) {
	return engineClass ? goldenOffset(engineClass - 1) + contextSize(engineClass - 1) : GoldenOffset;
}

// struct guc_mmio_reg: what GuC saves before it resets an engine and writes back after. A masked register takes its
// upper half as the mask of what is written
struct Reg { uint32_t offset, value, flags, mask; };
static constexpr uint32_t RegMasked = 1;
static_assert(sizeof(Reg) == 16, "guc_mmio_reg");
// Where the registers of an engine start, by GuC class
static constexpr uint32_t classBase(uint32_t engineClass) {
	return engineClass == 0 ? 0x2000 : engineClass == 1 ? 0x12000 : engineClass == 2 ? 0x1A000 : 0x22000;
}
// guc_mmio_regset_init() without the workarounds, the host keeps those over a reset itself: RING_HWS_PGA, RING_IMR and
// RING_MODE, in the order of their offsets
static constexpr uint32_t RegCount = 3;
static constexpr uint32_t adsSize(uint32_t privateData) { return PrivateOffset + alignUp(privateData, PageSize); }

// __guc_ads_init(). The memory is zeroed, adsSize() bytes long and at `base` in GGTT. GuC gets the engines in the mask
static inline void fillAds(void *memory, uint32_t base, uint32_t classes) {
	auto blob = static_cast<AdsBlob *>(memory);
	auto &ads = blob->ads;
	blob->policies.dpcPromoteTime = 500000;
	blob->policies.isValid = 1;
	blob->policies.maxWorkItems = 15;
	for (auto &engine : blob->info.mapping)
		for (auto &instance : engine)
			instance = 32; // none
	auto regs = reinterpret_cast<Reg *>(static_cast<uint8_t *>(memory) + RegListOffset);
	for (uint32_t i = 0; i < Classes; i++) {
		if (classes & (1U << i)) {
			blob->info.mapping[i][0] = 0;
			blob->info.enabledMasks[i] = 1;
			ads.goldenContext[i] = base + goldenOffset(i);
			ads.engineStateSize[i] = contextSize(i) - (PageSize + 320); // less PPHWSP and the execlists context
			auto list = regs + i * RegCount;
			list[0] = {classBase(i) + 0x80, 0, 0, 0};
			list[1] = {classBase(i) + 0xA8, 0, 0, 0};
			list[2] = {classBase(i) + 0x29C, 0, RegMasked, 0};
			ads.regState[i][0] = {base + RegListOffset + i * RegCount * static_cast<uint32_t>(sizeof(Reg)), RegCount, 0};
		}
	}
	blob->info.generic[0] = 1; // one slice
	ads.policies = base + offsetof(AdsBlob, policies);
	ads.systemInfo = base + offsetof(AdsBlob, info);
	for (uint32_t i = 0; i < 2; i++) {
		for (uint32_t j = 0; j < 16; j++)
			ads.captureInstance[i][j] = ads.captureClass[i][j] = base + CaptureOffset;
		ads.captureGlobal[i] = base + CaptureOffset;
	}
	ads.privateData = base + PrivateOffset;
}

// The two command transport buffers: descriptors at 0 and 2 KB, host to GuC at 4 KB, GuC to host at 8 KB
static constexpr uint32_t CtDescSize = 2048, CtH2GSize = 4096, CtG2HSize = 16384;
static constexpr uint32_t CtSize = 2 * CtDescSize + CtH2GSize + CtG2HSize;

struct CtDesc {
	uint32_t head, tail, status, reserved[13];
};

// ct_write() of a request, `size` and `length` in dwords. False if there is no room or the buffer is broken
static inline bool ctWrite(volatile CtDesc &desc, uint32_t *ring, uint32_t size, uint16_t fence, const uint32_t *action, uint32_t length) {
	const uint32_t head = desc.head;
	uint32_t tail = desc.tail;
	if (desc.status || head >= size || tail >= size || (tail + size - head) % size + length + 1 >= size)
		return false;
	ring[tail] = (static_cast<uint32_t>(fence) << 16) | length;
	for (uint32_t i = 0; i < length; i++) {
		tail = (tail + 1) % size;
		ring[tail] = action[i]; // the origin and type bits of a request from the host are 0
	}
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	desc.tail = (tail + 1) % size;
	return true;
}

// ct_read(): 1 with the fence, the HXG header and the first two dwords after it of one message, 0 if there is none,
// -1 if the buffer is broken
static inline int ctRead(volatile CtDesc &desc, const uint32_t *ring, uint32_t size, uint16_t &fence, uint32_t &hxg,
		uint32_t (*data)[2] = nullptr) {
	const uint32_t head = desc.head, tail = desc.tail;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	if (desc.status || head >= size || tail >= size)
		return -1;
	if (head == tail)
		return 0;
	const uint32_t header = ring[head], length = (header & 0xFF) + 1;
	if (length > (tail + size - head) % size)
		return -1;
	fence = header >> 16;
	hxg = length > 1 ? ring[(head + 1) % size] : 0;
	for (uint32_t i = 0; data && i < 2; i++)
		(*data)[i] = length > 2 + i ? ring[(head + 2 + i) % size] : 0;
	desc.head = (head + length) % size;
	return 1;
}

// HXG headers from GuC
static constexpr bool hxgFromGuC(uint32_t header) { return header >> 31; }
static constexpr uint32_t hxgType(uint32_t header) { return (header >> 28) & 7; }
static constexpr uint32_t HxgEvent = 1, HxgBusy = 3, HxgFailure = 6, HxgSuccess = 7;
static constexpr uint32_t hxgAction(uint32_t header) { return header & 0xFFFF; }
// A request GuC answers only when it fails (GUC_HXG_TYPE_FAST_REQUEST), as i915 submits
static constexpr uint32_t fastRequest(uint32_t action) { return (2U << 28) | action; }

static constexpr uint32_t ActionSchedule = 0x1000, ActionModeSet = 0x1001, ActionModeDone = 0x1002, ActionContextReset = 0x1008,
	ActionEngineFailure = 0x1009, ActionRegister = 0x4502, ActionDeregister = 0x4503, ActionDeregisterDone = 0x4600;

// The GuC class of the engines as Apple numbers them: render, video, blitter, video enhance
static constexpr uint32_t engineClass(uint32_t engine) { return engine == 2 ? 3 : engine == 3 ? 2 : engine; }

// Apple's stamps are per channel, not per context, and a waiter takes a later value for all earlier work. GuC runs a
// context as far as its tail says, ahead of what another context got in between, whose stamp then lands last. So a
// context is submitted only once the last stamp another one got on the channel is written. This keeps who got it.
// The caller locks
struct StampOrder {
	// shortcut: channels from here on are not ordered, Apple's driver stays below
	static constexpr uint32_t Channels = 64;
	struct Entry { const void *owner; uint32_t stamp; } entries[Channels];

	// Whether `owner` has to wait, then for `stamp`
	bool waits(uint32_t channel, const void *owner, uint32_t &stamp) const {
		if (channel >= Channels || !entries[channel].owner || entries[channel].owner == owner)
			return false;
		stamp = entries[channel].stamp;
		return true;
	}
	void record(uint32_t channel, const void *owner, uint32_t stamp) {
		if (channel < Channels)
			entries[channel] = {owner, stamp};
	}
	// Another context can come at the address of a freed one
	void forget(const void *owner) {
		for (auto &entry : entries)
			if (entry.owner == owner)
				entry = {};
	}
	void clear() {
		for (auto &entry : entries)
			entry = {};
	}
};

// The submissions held back because another context of their channel is not done, see guc70Submit. In the order they
// were made, one list for all channels. The caller locks
struct WaitList {
	// shortcut: a submission which finds it full is refused after 4 s, grow it if that is ever logged
	static constexpr uint32_t Size = 1024;
	// `stampOnly`: the batch went with a hang, only its stamp is left to write
	struct Entry { void *context; uint32_t channel, tail, stamp; bool stamped, stampOnly; } entries[Size];
	uint32_t count;

	bool has(uint32_t channel) const {
		for (uint32_t i = 0; i < count; i++)
			if (entries[i].channel == channel)
				return true;
		return false;
	}
	bool has(const void *context, uint32_t stamp) const {
		for (uint32_t i = 0; i < count; i++)
			if (entries[i].context == context && entries[i].stamped && entries[i].stamp == stamp)
				return true;
		return false;
	}
	bool insert(uint32_t at, const Entry &entry) {
		if (count == Size)
			return false;
		for (uint32_t i = count++; i > at; i--)
			entries[i] = entries[i - 1];
		entries[at] = entry;
		return true;
	}
	bool add(const Entry &entry) { return insert(count, entry); }
	// Before all of its channel: what GuC had already is older
	bool addFirst(const Entry &entry) {
		uint32_t i = 0;
		while (i < count && entries[i].channel != entry.channel)
			i++;
		return insert(i, entry);
	}
	// The oldest of a channel which ready() takes, count if there is none. Only the oldest of each may go
	template <typename T>
	uint32_t next(T ready) const {
		uint64_t seen = 0;
		for (uint32_t i = 0; i < count; i++) {
			const uint64_t bit = 1ULL << (entries[i].channel & 63);
			if (!(seen & bit) && ready(entries[i]))
				return i;
			seen |= bit;
		}
		return count;
	}
	void erase(uint32_t at) {
		for (count--; at < count; at++)
			entries[at] = entries[at + 1];
	}
	// The ring of the context starts over after a hang
	void hung(const void *context) {
		for (uint32_t i = 0; i < count;) {
			if (entries[i].context == context && !entries[i].stamped) {
				erase(i);
				continue;
			}
			entries[i].stampOnly |= entries[i].context == context;
			i++;
		}
	}
	void forget(const void *context) {
		for (uint32_t i = 0; i < count;) {
			if (entries[i].context == context)
				erase(i);
			else
				i++;
		}
	}
	void clear() { count = 0; }
};

// The ids GuC knows the contexts by. An id is free again only after GuC has deregistered it, until then the memory
// of its owner stays. The caller locks
struct ContextTable {
	// shortcut: a fixed number of contexts alive at once, grow it if "no free id" is ever logged
	static constexpr uint32_t Size = 4096;
	struct Entry { const void *owner; bool disabled; } entries[Size];
	uint32_t used; // ids above this were never given out

	uint32_t find(const void *owner) const {
		for (uint32_t i = 0; i < used; i++)
			if (entries[i].owner == owner)
				return i + 1;
		return 0;
	}
	// 0 when all are taken
	uint32_t add(const void *owner) {
		uint32_t i = 0;
		while (i < used && entries[i].owner)
			i++;
		if (i == Size)
			return 0;
		if (i == used)
			used++;
		entries[i] = {owner, false};
		return i + 1;
	}
	// Whether this id is still of this owner
	bool holds(uint32_t id, const void *owner) const { return id - 1 < used && entries[id - 1].owner == owner; }
	bool isDisabled(uint32_t id) const { return id - 1 < used && entries[id - 1].disabled; }
	void disabled(uint32_t id) {
		if (id - 1 < used)
			entries[id - 1].disabled = true;
	}
	void release(uint32_t id) {
		if (id - 1 < used)
			entries[id - 1] = {};
	}
	void clear() {
		for (uint32_t i = 0; i < used; i++)
			entries[i] = {};
		used = 0;
	}
};

// The host is about to go to sleep (i915 intel_guc_suspend), through SOFT_SCRATCH
static constexpr uint32_t ActionClientSoftReset = 0x5507;

// The image of a context: the status page of the context, then the registers it is restored from
static constexpr uint32_t ContextPages = 2;

// The registers of a Gen9 engine but render in its context image, by runs of MI_LOAD_REGISTER_IMM (gen9_xcs_offsets)
static constexpr uint16_t XcsRun0[] {0x244, 0x34, 0x30, 0x38, 0x3C, 0x168, 0x140, 0x110, 0x11C, 0x114, 0x118, 0x1C0, 0x1C4, 0x1C8};
static constexpr uint16_t XcsRun1[] {0x3A8, 0x28C, 0x288, 0x284, 0x280, 0x27C, 0x278, 0x274, 0x270};
static constexpr uint16_t XcsRun2[] {0x200};
static constexpr uint16_t XcsRun3[] {0x28, 0x9C, 0xC0, 0x178, 0x17C, 0x358, 0x170, 0x150, 0x154, 0x158, 0x41C,
	0x600, 0x604, 0x608, 0x60C, 0x610, 0x614, 0x618, 0x61C, 0x620, 0x624, 0x628, 0x62C, 0x630, 0x634, 0x638, 0x63C,
	0x640, 0x644, 0x648, 0x64C, 0x650, 0x654, 0x658, 0x65C, 0x660, 0x664, 0x668, 0x66C, 0x670, 0x674, 0x678, 0x67C, 0x68};

template <size_t N>
static inline void loadRun(uint32_t *state, uint32_t at, uint32_t engine, const uint16_t (&run)[N]) {
	state[at] = (0x22U << 23) | (1U << 12) | (2 * N - 1); // MI_LOAD_REGISTER_IMM, posted
	for (size_t i = 0; i < N; i++)
		state[at + 1 + i * 2] = engine + run[i];
}

// __lrc_init_regs() of a context without a saved state. `state` is the zeroed second page of the image, `engine` the
// register base, `pml4` the address the GPU would walk, which commands through GGTT never make it do
static inline void fillContext(uint32_t *state, uint32_t engine, uint32_t ring, uint32_t ringSize, uint32_t tail, uint64_t pml4) {
	loadRun(state, 0x01, engine, XcsRun0);
	loadRun(state, 0x21, engine, XcsRun1);
	loadRun(state, 0x41, engine, XcsRun2);
	loadRun(state, 0x51, engine, XcsRun3);
	state[0xAA] = 0x0AU << 23; // MI_BATCH_BUFFER_END
	// Do not restore what is not there, do not switch out on a semaphore
	state[0x03] = 0x000F0009; // CTX_CONTEXT_CONTROL
	state[0x05] = 0;          // CTX_RING_HEAD
	state[0x07] = tail;       // CTX_RING_TAIL
	state[0x09] = ring;       // CTX_RING_START
	state[0x0B] = (ringSize - PageSize) | 1; // CTX_RING_CTL, valid
	state[0x31] = static_cast<uint32_t>(pml4 >> 32); // CTX_PDP0_UDW
	state[0x33] = static_cast<uint32_t>(pml4);       // CTX_PDP0_LDW
	state[0x55] = 1U << 24;   // MI_MODE: STOP_RING off
}

// lrc_descriptor() with 4 level page tables and CTX_DESC_FORCE_RESTORE, the hwlrca of the registration
static constexpr uint32_t contextDescriptor(uint32_t image) { return image | (3U << 3) | (1U << 8) | 4 | 1; }

// The registration of one context (struct guc_ctxt_registration_info), no work queue
// The upper half of the descriptor is the context ID of the hardware: two contexts with the same one are one context
// to it, and it only reloads the tail instead of switching
static inline void registerContext(uint32_t (&request)[12], uint32_t id, uint32_t engineClass, uint64_t descriptor) {
	for (auto &word : request)
		word = 0;
	request[0] = fastRequest(ActionRegister);
	request[1] = 1; // CONTEXT_REGISTRATION_FLAG_KMD
	request[2] = id;
	request[3] = engineClass;
	request[4] = 1; // the first engine of the class
	request[10] = static_cast<uint32_t>(descriptor);
	request[11] = static_cast<uint32_t>(descriptor >> 32);
}

// guc_context_policy_init_v70() of a kernel context: priority, quantum and time to preempt in us, 0 is without limit,
// sent before the context is enabled. i915 has 1 ms and 640 ms
static inline void contextPolicy(uint32_t (&request)[8], uint32_t id, uint32_t quantum = 1000, uint32_t preempt = 640000) {
	const uint32_t words[] {fastRequest(0x100B), id, (0x2003U << 16) | 1, 2, (0x2001U << 16) | 1, quantum, (0x2002U << 16) | 1, preempt};
	for (uint32_t i = 0; i < 8; i++)
		request[i] = words[i];
}

// MI_STORE_DWORD_IMM through GGTT, four dwords as the tail takes whole qwords
static inline uint32_t fillRing(uint32_t *ring, uint32_t target, uint32_t value) {
	ring[0] = (0x20U << 23) | (1U << 22) | 2;
	ring[1] = target;
	ring[2] = 0;
	ring[3] = value;
	return 4 * sizeof(uint32_t); // the new tail
}

// The requests that go through SOFT_SCRATCH before the buffers exist
static constexpr uint32_t ActionSelfCfg = 0x0508, ActionControlCtb = 0x4509, ActionAuthHuC = 0x4000;
static constexpr uint32_t KeyH2GAddress = 0x0902, KeyH2GDesc = 0x0903, KeyH2GSize = 0x0904;
static constexpr uint32_t KeyG2HAddress = 0x0905, KeyG2HDesc = 0x0906, KeyG2HSize = 0x0907;

static inline void selfCfg(uint32_t (&request)[4], uint32_t key, uint32_t value, bool address) {
	request[0] = ActionSelfCfg;
	request[1] = (key << 16) | (address ? 2 : 1); // the length of the value in dwords
	request[2] = value;
	request[3] = 0;
}

}

#endif /* kern_igfx_guc70_hpp */
