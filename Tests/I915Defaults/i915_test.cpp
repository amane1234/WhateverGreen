//
//  Host test of kern_igfx_i915.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/I915Defaults/i915_test.cpp -o i915_test && ./i915_test
//

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include "../../WhateverGreen/kern_igfx_i915.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
constexpr uint64_t Retry = 5, Recheck = 100;

struct Registers {
	std::map<uint32_t, uint32_t> value, readOnly;
	unsigned writes {0};
	uint32_t read(uint32_t reg) { return value.count(reg) ? value[reg] : 0; }
	void write(uint32_t reg, uint32_t v) { ++writes; value[reg] = (v & ~readOnly[reg]) | (value[reg] & readOnly[reg]); }
	bool run(RegisterSet &s, uint64_t now, uint64_t key, bool ready = true) {
		return s.run(now, key, Retry, Recheck, ready, [&](uint32_t r) { return read(r); }, [&](uint32_t r, uint32_t v) { write(r, v); });
	}
	void withdraw(RegisterSet &s, unsigned i) {
		s.withdraw(i, [&](uint32_t r) { return read(r); }, [&](uint32_t r, uint32_t v) { write(r, v); });
	}
};

RegisterSet make(bool apply = true) {
	RegisterSet s {{{0x10, 100, UINT32_MAX}, {0x20, 7U << 23, 0xFF800000}, {0x30, 300, UINT32_MAX}}, 3};
	s.apply = apply;
	return s;
}

// i915 dram_channel_info of one MAD_DIMM_CHn value, written as in intel_dram.c
struct Dimm {
	unsigned size, width, ranks;
	explicit Dimm(uint32_t v) : size((v & 0x3F) * 8), width(size && ((v >> 8) & 3) != 3 ? 8U << ((v >> 8) & 3) : 0),
		ranks(size ? ((v >> 10) & 1) + 1 : 0) {}
	bool operator==(const Dimm &o) const { return size == o.size && width == o.width && ranks == o.ranks; }
};

bool reference(uint32_t c0, uint32_t c1) {
	const Dimm l0(c0 & 0xFFFF), s0(c0 >> 16), l1(c1 & 0xFFFF), s1(c1 >> 16);
	if (!l0.size && !s0.size && !l1.size && !s1.size)
		return false;
	return l0 == l1 && s0 == s1 && (!s0.size || l0 == s0);
}
}

int main() {
	{ // writes what differs, once
		auto s = make();
		Registers r;
		r.value = {{0x10, 1}, {0x20, (7U << 23) | 5}, {0x30, 300}};
		CHECK(s.due(0, 1) && r.run(s, 0, 1));
		CHECK(s.state == RegisterSet::Applied && r.writes == 1 && r.value[0x10] == 100 && r.value[0x20] == ((7U << 23) | 5));
		CHECK(s.entries[0].before == 1 && s.entries[0].after == 100 && s.entries[0].ours && !s.entries[1].ours);
		CHECK(!s.due(Recheck - 1, 1) && s.due(Recheck, 1) && s.due(1, 2));
		CHECK(!r.run(s, Recheck, 1) && r.writes == 1 && s.state == RegisterSet::Applied && s.entries[0].before == 1);
		// changed back without a wake
		r.value[0x30] = 9;
		CHECK(r.run(s, 2 * Recheck, 1) && r.value[0x30] == 300 && s.writes == 2 && s.entries[2].before == 9);
	}
	{ // everything as wanted: never written
		auto s = make();
		Registers r;
		r.value = {{0x10, 100}, {0x20, 7U << 23}, {0x30, 300}};
		CHECK(r.run(s, 0, 1) && s.state == RegisterSet::AlreadySet && !r.run(s, Recheck, 1) && !r.writes);
	}
	{ // report only
		auto s = make(false);
		Registers r;
		CHECK(r.run(s, 0, 1) && s.state == RegisterSet::Different && !r.writes && !r.run(s, Recheck, 1));
	}
	{ // one unreadable register: nothing is written, the new key stays due
		auto s = make();
		Registers r;
		r.value[0x30] = UINT32_MAX;
		CHECK(r.run(s, 0, 1) && s.state == RegisterSet::Waiting && !r.writes);
		CHECK(!s.due(Retry - 1, 1) && s.due(Retry, 1) && !r.run(s, Retry, 1));
		r.value[0x30] = 0;
		CHECK(r.run(s, 2 * Retry, 1) && s.state == RegisterSet::Applied && r.writes == 3);
		// not ready later: the state stays, the retry is short
		CHECK(!r.run(s, Recheck, 2, false) && s.state == RegisterSet::Applied && !s.due(Recheck + 1, 2) && s.due(Recheck + Retry, 2));
	}
	{ // a register that does not take the value: the others are written, no retry until the next wake
		auto s = make();
		Registers r;
		r.readOnly[0x10] = UINT32_MAX;
		CHECK(r.run(s, 0, 1) && s.state == RegisterSet::Refused && r.value[0x30] == 300 && !s.entries[0].ours && s.entries[2].ours);
		CHECK(!s.due(10 * Recheck, 1) && s.due(10 * Recheck, 2));
	}
	{ // taking a register out restores it, but only while it holds our value
		auto s = make();
		Registers r;
		r.value = {{0x30, 9}};
		r.run(s, 0, 1);
		r.withdraw(s, 2);
		CHECK(r.value[0x30] == 9 && !s.entries[2].use && !s.entries[2].ours);
		r.run(s, Recheck, 1);
		CHECK(r.value[0x30] == 9);
		s.entries[2].use = true;
		r.run(s, 2 * Recheck, 1);
		CHECK(r.value[0x30] == 300);
		r.value[0x30] = 11;
		r.withdraw(s, 2);
		CHECK(r.value[0x30] == 11);
	}
	{ // memory channels: against the code of i915 for every size, width and rank of one DIMM and random pairs
		CHECK(I915::symmetricMemory(0x0002, 0x0002) && !I915::symmetricMemory(0x0002, 0) && !I915::symmetricMemory(0, 0x0002));
		CHECK(!I915::symmetricMemory(0, 0) && I915::symmetricMemory(0x00020002, 0x00020002) && !I915::symmetricMemory(0x00010002, 0x00010002));
		uint32_t seed = 1;
		auto next = [&] { seed = seed * 1664525 + 1013904223; return seed >> 3; };
		for (unsigned i = 0; i < 2000000; ++i) {
			auto half = [&] { const uint32_t v = next(); return (v & 3) | (v & 0x700); };
			const uint32_t a = half() | half() << 16, b = next() & 1 ? a : half() | half() << 16;
			CHECK(I915::symmetricMemory(a, b) == reference(a, b));
		}
	}
	// latency levels
	CHECK(I915::raiseLatency(0x0A060502, true, false) == 0x0E0A0906);
	CHECK(I915::raiseLatency(0x0A060500, true, true) == 0x100C0B06);
	CHECK(I915::raiseLatency(0x00006360, false, false) == 0x00006764);
	CHECK(I915::raiseLatency(0x05000505, true, false) == 0x00000909); // no level after one that is off
	CHECK(I915::raiseLatency(0, false, false) == 0 && I915::raiseLatency(0xFFFDFCFB, false, false) == 0xFFFFFFFF);
	CHECK(I915::ringRequest(23) == 0x170017 && I915::gen9Frequency(6) == 18U << 23);
	// display clocks: skl_cdclk_decimal(), the select bits and a limit that is not above the clock
	for (uint32_t mhz = 0; mhz < 1000; ++mhz) {
		auto clock = I915::displayClock(mhz);
		CHECK((clock != nullptr) == (mhz == 337 || mhz == 450 || mhz == 540));
		if (!clock)
			continue;
		const uint32_t khz = mhz == 337 ? 337500 : mhz * 1000;
		CHECK((clock->control & 0x7FF) == (khz - 1000) / 500 && !(clock->control & ~0x0C0007FFU));
		CHECK(I915::reportedClock(clock->control) / 1000000 == mhz);
		CHECK(clock->limit <= khz * 1000 && clock->limit > khz * 1000 - 2000000);
	}
	CHECK(I915::reportedClock(201327940) == 675000000);
	std::puts("ok");
	return 0;
}
