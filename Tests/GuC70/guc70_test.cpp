//
//  Host test of kern_igfx_guc70.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/GuC70/guc70_test.cpp -o guc70_test && ./guc70_test
//

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../../WhateverGreen/kern_igfx_guc70.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

using namespace GuC70;

// GuC 70.1.1 and HuC 4.0.0
static constexpr uint32_t GuCUpload = 0x32780, HuCUpload = 0x37200, PrivateData = 0x801000;

static void layout() {
	// The values i915 6.12 gets for this pair
	CHECK(wopcmBase(HuCUpload) == 0x3C000);
	CHECK(wopcmSize(HuCUpload) == 0xC4000);
	CHECK(wopcmFits(GuCUpload, HuCUpload));
	CHECK(!wopcmFits(0xC0000, HuCUpload));

	uint32_t p[ParamCount];
	params(p, 0x1234000, 0x2000000, 0x9B41, 2, true);
	CHECK(p[2] == 0);
	params(p, 0x1234000, 0x2000000, 0x9B41, 2, false);
	CHECK(p[0] == (0x1234000u | 7 | (1 << 4) | (15 << 6)));
	CHECK(p[1] == 0 && p[2] == 0x4000 && p[3] == 0x40);
	CHECK(p[4] == 0x4000 && p[5] == 0x9B410002);
}

static void css() {
	std::vector<uint8_t> file(128 + 64 + SignatureSize);
	auto set = [&](uint32_t index, uint32_t value) { std::memcpy(&file[index * 4], &value, 4); };
	set(1, 0xA1); set(6, 0xA1 + 16); set(7, 64); set(8, 64); set(9, 1); set(16, 0x460101); set(30, PrivateData);
	Image image {};
	CHECK(parse(file.data(), file.size(), image));
	CHECK(image.upload == 128 + 64 && image.version == 0x460101 && image.privateData == PrivateData);
	CHECK(!parse(file.data(), file.size() - 1, image)); // the signature is cut off
	CHECK(!parse(file.data(), 64, image));
	set(7, 63);
	CHECK(!parse(file.data(), file.size(), image));
}

static void ads() {
	const uint32_t base = 0x10000000;
	CHECK(GoldenOffset == 0x6000 && CaptureOffset == 0x22000 && RegListOffset == 0x23000 && PrivateOffset == 0x24000);
	CHECK(adsSize(PrivateData) == 0x825000);
	CHECK(goldenOffset(0) == 0x6000 && goldenOffset(1) == 0x1C000 && goldenOffset(3) == 0x20000);
	std::vector<uint32_t> memory(adsSize(PrivateData) / 4);
	fillAds(memory.data(), base, AllClasses);
	auto blob = reinterpret_cast<AdsBlob *>(memory.data());
	CHECK(blob->ads.policies == base + 4572 && blob->ads.systemInfo == base + 4668);
	CHECK(blob->ads.goldenContext[0] == base + 0x6000 && blob->ads.goldenContext[1] == base + 0x1C000);
	CHECK(blob->ads.goldenContext[3] + contextSize(3) == base + CaptureOffset);
	CHECK(blob->ads.engineStateSize[0] == 22 * 4096 - 4416);
	CHECK(blob->info.mapping[0][0] == 0 && blob->info.mapping[0][1] == 32 && blob->info.mapping[4][0] == 32);
	CHECK(blob->info.enabledMasks[3] == 1 && blob->info.enabledMasks[4] == 0);
	CHECK(blob->ads.captureClass[1][15] == base + CaptureOffset);
	CHECK(blob->ads.privateData == base + PrivateOffset);
	CHECK(blob->policies.globalFlags == 0);
	// The register lists for an engine reset, one per engine, sorted
	CHECK(blob->ads.regState[0][0].address == base + RegListOffset && blob->ads.regState[0][0].count == RegCount);
	CHECK(blob->ads.regState[3][0].address == base + RegListOffset + 3 * RegCount * 16 && !blob->ads.regState[0][1].count);
	auto regs = reinterpret_cast<const Reg *>(memory.data() + RegListOffset / 4);
	CHECK(regs[0].offset == 0x2080 && regs[1].offset == 0x20A8 && regs[2].offset == 0x229C && regs[2].flags == RegMasked);
	CHECK(regs[3 * RegCount].offset == 0x22080 && !regs[3 * RegCount].flags);

	// Video enhance alone
	std::memset(memory.data(), 0, memory.size() * 4);
	fillAds(memory.data(), base, 1U << VideoEnhanceClass);
	CHECK(blob->info.enabledMasks[0] == 0 && blob->info.enabledMasks[2] == 1 && blob->info.enabledMasks[3] == 0);
	CHECK(blob->info.mapping[0][0] == 32 && blob->info.mapping[2][0] == 0);
	CHECK(blob->ads.goldenContext[0] == 0 && blob->ads.goldenContext[2] == base + 0x1E000);
}

static void ring() {
	constexpr uint32_t Size = 8;
	uint32_t buffer[Size] {};
	CtDesc desc {};
	uint16_t fence = 0;
	uint32_t hxg = 0;
	const uint32_t action[] {ActionAuthHuC, 0xABC000};
	CHECK(ctRead(desc, buffer, Size, fence, hxg) == 0);
	// Messages of three dwords wrap around the eight
	for (uint16_t i = 1; i <= 10; i++) {
		CHECK(ctWrite(desc, buffer, Size, i, action, 2));
		CHECK(ctRead(desc, buffer, Size, fence, hxg) == 1);
		CHECK(fence == i && hxg == ActionAuthHuC && desc.head == desc.tail);
	}
	CHECK(ctWrite(desc, buffer, Size, 1, action, 2));
	CHECK(ctWrite(desc, buffer, Size, 2, action, 2));
	CHECK(!ctWrite(desc, buffer, Size, 3, action, 2)); // one slot stays free
	desc = {};
	buffer[0] = 5;
	desc.tail = 2; // the header says more than there is
	CHECK(ctRead(desc, buffer, Size, fence, hxg) == -1);
	desc.tail = Size;
	CHECK(ctRead(desc, buffer, Size, fence, hxg) == -1);
	// The dwords after the HXG header, across the end of the buffer
	desc = {};
	desc.head = desc.tail = 6;
	const uint32_t done[] {ActionModeDone, 42, 1};
	CHECK(ctWrite(desc, buffer, Size, 3, done, 3));
	uint32_t data[2] {};
	CHECK(ctRead(desc, buffer, Size, fence, hxg, &data) == 1);
	CHECK(hxg == ActionModeDone && data[0] == 42 && data[1] == 1);
	CHECK(ctWrite(desc, buffer, Size, 4, done, 2));
	CHECK(ctRead(desc, buffer, Size, fence, hxg, &data) == 1 && data[0] == 42 && data[1] == 0);
}

static void context() {
	std::vector<uint32_t> state(PageSize / 4);
	fillContext(state.data(), 0x1A000, 0x100000, PageSize, 16, 0x1234567000ULL);
	// The positions i915 names CTX_*, each one a register and then its value
	CHECK(state[0x01] == (0x11000000u | 0x1000 | 27) && state[0x02] == 0x1A244 && state[0x03] == 0x000F0009);
	CHECK(state[0x04] == 0x1A034 && state[0x06] == 0x1A030 && state[0x07] == 16);
	CHECK(state[0x08] == 0x1A038 && state[0x09] == 0x100000 && state[0x0A] == 0x1A03C && state[0x0B] == 1);
	CHECK(state[0x22] == 0x1A3A8 && state[0x30] == 0x1A274 && state[0x31] == 0x12 && state[0x32] == 0x1A270 && state[0x33] == 0x34567000);
	CHECK(state[0x42] == 0x1A200);
	CHECK(state[0x54] == 0x1A09C && state[0x55] == 0x01000000);
	CHECK(state[0xA8] == 0x1A068 && state[0xAA] == 0x05000000);
	CHECK(contextDescriptor(0x7F000000) == 0x7F00011D);

	uint32_t ring[4];
	CHECK(fillRing(ring, 0x200000, 0xC0DE) == 16);
	CHECK(ring[0] == 0x10400002 && ring[1] == 0x200000 && ring[2] == 0 && ring[3] == 0xC0DE);

	uint32_t request[12];
	registerContext(request, 1, VideoEnhanceClass, 0x7F00011D);
	CHECK(request[0] == 0x20004502 && request[1] == 1 && request[2] == 1 && request[3] == 2 && request[4] == 1);
	CHECK(request[5] == 0 && request[9] == 0 && request[10] == 0x7F00011D && request[11] == 0);

	registerContext(request, 1, 0, 0x1234000007F119ULL);
	CHECK(request[10] == 0x0007F119 && request[11] == 0x123400);

	uint32_t policy[8];
	contextPolicy(policy, 1);
	CHECK(policy[0] == 0x2000100B && policy[1] == 1 && policy[2] == 0x20030001 && policy[3] == 2 && policy[7] == 640000);
	contextPolicy(policy, 9, 0, 0);
	CHECK(policy[1] == 9 && policy[4] == 0x20010001 && policy[5] == 0 && policy[6] == 0x20020001 && policy[7] == 0);
}

static void messages() {
	uint32_t request[4];
	selfCfg(request, KeyH2GDesc, 0x123000, true);
	CHECK(request[0] == 0x0508 && request[1] == 0x09030002 && request[2] == 0x123000 && request[3] == 0);
	selfCfg(request, KeyG2HSize, CtG2HSize, false);
	CHECK(request[1] == 0x09070001);
	CHECK(hxgFromGuC(0xF0000000) && hxgType(0xF0000000) == HxgSuccess);
	CHECK(!hxgFromGuC(0x00004000));
}

static void contexts() {
	CHECK(engineClass(0) == 0 && engineClass(1) == 1 && engineClass(2) == 3 && engineClass(3) == 2);

	static ContextTable table;
	int a, b, c;
	CHECK(table.find(&a) == 0);
	CHECK(table.add(&a) == 1 && table.add(&b) == 2);
	CHECK(table.find(&a) == 1 && table.find(&b) == 2 && table.holds(2, &b) && !table.holds(2, &a));
	// Disabled is not free: the id stays taken until it is released
	table.disabled(1);
	CHECK(table.isDisabled(1) && table.holds(1, &a));
	CHECK(table.add(&c) == 3);
	table.release(1);
	CHECK(table.find(&a) == 0 && !table.isDisabled(1));
	CHECK(table.add(&a) == 1 && !table.isDisabled(1));
	// GuC answers with any id
	table.disabled(0); table.release(0); table.disabled(4); table.release(ContextTable::Size + 1);
	CHECK(!table.holds(0, nullptr) && !table.holds(4, nullptr));
	table.clear();
	CHECK(table.used == 0 && table.find(&b) == 0);
	for (uint32_t i = 0; i < ContextTable::Size; i++)
		CHECK(table.add(&a) == i + 1);
	CHECK(table.add(&b) == 0);
	table.release(7);
	CHECK(table.add(&b) == 7);
}

static void order() {
	static StampOrder stamps;
	int a, b;
	uint32_t stamp = 0;
	CHECK(!stamps.waits(0, &a, stamp));
	// The boot of the accelerator: A with stamp 1, B with 2, A again with 3
	stamps.record(0, &a, 1);
	CHECK(!stamps.waits(0, &a, stamp) && stamps.waits(0, &b, stamp) && stamp == 1);
	stamps.record(0, &b, 2);
	CHECK(stamps.waits(0, &a, stamp) && stamp == 2);
	CHECK(!stamps.waits(1, &a, stamp)); // another channel
	stamps.forget(&b);
	CHECK(!stamps.waits(0, &a, stamp));
	stamps.record(StampOrder::Channels, &a, 9);
	CHECK(!stamps.waits(StampOrder::Channels, &b, stamp));
	stamps.record(5, &a, 4);
	stamps.clear();
	CHECK(!stamps.waits(5, &b, stamp));
}

static void waitList() {
	static WaitList list;
	int a, b, c;
	auto any = [](const WaitList::Entry &) { return true; };
	CHECK(!list.has(0u) && list.next(any) == 0);
	// Channel 0: b stamp 2, then a stamp 3. Channel 4: c
	CHECK(list.add({&b, 0, 16, 2, true, false}) && list.add({&c, 4, 8, 7, true, false}) && list.add({&a, 0, 32, 3, true, false}));
	CHECK(list.has(0u) && list.has(4u) && !list.has(1u) && list.has(&a, 3) && !list.has(&a, 2));
	// Only the oldest of a channel goes: a stays behind b even when it alone is ready
	CHECK(list.next([&](const WaitList::Entry &e) { return e.context == &a; }) == list.count);
	CHECK(list.next([&](const WaitList::Entry &e) { return e.channel == 4; }) == 1);
	// After a hang of a: what GuC had of it goes in front, oldest first, when added from the newest
	CHECK(list.addFirst({&a, 0, 4, 1, true, true}) && list.addFirst({&a, 0, 2, 0, true, true}));
	CHECK(list.entries[0].stamp == 0 && list.entries[1].stamp == 1 && list.entries[2].context == &b);
	CHECK(list.add({&a, 0, 40, 0, false, false}));
	list.hung(&a);
	CHECK(list.count == 5 && list.entries[4].stamp == 3 && list.entries[4].stampOnly && !list.entries[2].stampOnly);
	list.forget(&a);
	CHECK(list.count == 2 && list.entries[0].context == &b && list.entries[1].context == &c);
	list.erase(0);
	CHECK(list.count == 1 && list.entries[0].context == &c);
	list.clear();
	while (list.add({&a, 0, 0, 0, true, false})) {}
	CHECK(list.count == WaitList::Size && !list.addFirst({&a, 0, 0, 0, true, false}));
}

int main() {
	waitList();
	layout();
	css();
	ads();
	ring();
	context();
	messages();
	contexts();
	order();
	std::puts("guc70 ok");
}
