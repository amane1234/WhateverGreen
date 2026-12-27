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

// The driver around DisplayClockPolicy: hwSetMode asks whether the display has to go off, turns it off and enables its
// clocks. The panel is display 0. A clock change with a pipe on fails the test.
struct Displays {
	I915::DisplayClockPolicy policy;
	uint32_t control {I915::displayClock(675)->control};
	uint64_t rate[2] {};
	bool on[2] {}, present {false}, counted {false};
	unsigned blinks {0}, cycles {0};

	uint32_t mhz() const { return I915::selectedDisplayClock(control)->mhz; }
	bool fed() const {
		const uint64_t limit = I915::selectedDisplayClock(control)->limit;
		return (!on[0] || rate[0] <= limit) && (!on[1] || rate[1] <= limit);
	}
	void light(unsigned i) {
		const I915::DisplayClock *wanted = nullptr;
		const auto action = policy.enable(rate[i], counted, control, on[0] || on[1], wanted);
		CHECK(action != I915::DisplayClockPolicy::Change || (!on[0] && !on[1]));
		if (action == I915::DisplayClockPolicy::Change)
			control = wanted->control;
		on[i] = true;
		if (action == I915::DisplayClockPolicy::Cycle) {
			++cycles;
			sleep();
			wake();
		}
	}
	void mode(unsigned i, uint64_t pixels) {
		const bool same = on[i] && rate[i] == pixels;
		if (policy.modeset(pixels, counted, control, on[0], on[1]) || !same) {
			blinks += on[i];
			on[i] = false;
			rate[i] = pixels;
			light(i);
		}
	}
	void sleep() { on[0] = on[1] = false; }
	// initDisplayEngine sets the slowest clock. The external display may be counted only after the panel is lit
	void wake(bool late = false) {
		CHECK(!on[0] && !on[1]);
		control = I915::displayClock(337)->control;
		counted = present && !late;
		mode(0, rate[0]);
		counted = present;
		if (present && !on[1])
			mode(1, rate[1]);
	}
	void plug(uint64_t pixels, bool panelFirst = true) {
		present = counted = true;
		if (panelFirst)
			mode(0, rate[0]);
		mode(1, pixels);
		mode(0, rate[0]);
	}
	void unplug() {
		present = counted = on[1] = false;
		mode(0, rate[0]);
	}
};

void displayClockScenarios() {
	constexpr uint64_t Panel = 148500000, HiDPI720 = Panel * 16 / 9, HiDPI945 = Panel * 49 / 16, UHD60 = 594000000;
	for (uint64_t external : {uint64_t(148500000), uint64_t(297000000), UHD60})
		for (bool panelFirst : {true, false}) {
			Displays d;
			d.on[0] = true; // lit up by the firmware
			d.rate[0] = HiDPI720;
			d.mode(0, HiDPI720);
			CHECK(d.mhz() == 675 && !d.blinks); // the boot screen is left alone
			d.sleep();
			d.wake();
			CHECK(d.mhz() == 337 && d.fed());
			d.mode(0, HiDPI945);
			CHECK(d.mhz() == 540 && d.fed());
			d.mode(0, HiDPI720);
			CHECK(d.mhz() == 337 && d.fed() && !d.cycles);
			d.plug(external, panelFirst);
			CHECK(d.mhz() == 675 && d.fed() && d.cycles == !panelFirst);
			for (bool late : {false, true}) {
				d.sleep();
				d.wake(late);
				CHECK(d.mhz() == 675 && d.fed() && d.cycles == !panelFirst);
			}
			const unsigned before = d.blinks;
			d.mode(0, HiDPI720);
			d.mode(1, external);
			CHECK(d.blinks == before); // nothing to change
			d.unplug();
			CHECK(d.mhz() == 337 && d.fed() && d.blinks == before + 1);
			d.plug(external, panelFirst);
			d.sleep();
			d.present = false; // unplugged while asleep
			d.wake();
			CHECK(d.mhz() == 675 && d.fed());
			d.mode(0, HiDPI720);
			CHECK(d.mhz() == 337 && d.fed());
		}
	{ // a slow clock of the firmware is raised for a mode that needs more, also at boot
		Displays d;
		d.control = I915::displayClock(337)->control;
		d.on[0] = true;
		d.rate[0] = Panel;
		d.mode(0, HiDPI945);
		CHECK(d.mhz() == 540 && d.fed());
	}
	{ // three cycles in a row, also when the count of external displays reads 0 in between
		I915::DisplayClockPolicy p;
		constexpr uint64_t Start = 3600000000000ULL, Step = 3000000000ULL, Quiet = I915::DisplayClockPolicy::QuietTime;
		uint64_t now = Start;
		for (unsigned i = 0; i < 3; ++i, now += Step) {
			CHECK(p.mayCycle(now));
			p.cycled(now);
			p.modeset(HiDPI720, 0, I915::displayClock(337)->control, true, false);
		}
		const uint64_t last = now - Step;
		CHECK(!p.mayCycle(now) && !p.mayCycle(last + Quiet - 1) && p.mayCycle(last + Quiet));
	}
	{ // any order of events ends with a clock that is fast enough
		uint32_t seed = 7;
		auto next = [&] { seed = seed * 1664525 + 1013904223; return seed >> 8; };
		const uint64_t panel[] {Panel, HiDPI720, HiDPI945}, other[] {148500000, 241500000, 297000000, UHD60};
		Displays d;
		d.on[0] = true;
		d.rate[0] = Panel;
		unsigned cycles = 0;
		for (unsigned i = 0; i < 500000; ++i) {
			switch (next() % 5) {
				case 0: d.mode(0, panel[next() % 3]); break;
				case 1: if (d.present) d.unplug(); else d.plug(other[next() % 4], next() & 1); break;
				case 2: if (d.present) d.mode(1, other[next() % 4]); break;
				case 3: d.sleep(); d.wake(next() & 1); break;
				case 4: d.sleep(); d.present = next() & 1; if (d.present) d.rate[1] = other[next() % 4]; d.wake(next() & 1); break;
			}
			CHECK(d.fed());
			CHECK(d.cycles - cycles <= 1); // one is always enough
			cycles = d.cycles;
		}
	}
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
	// display clocks: skl_cdclk_decimal(), the select bits, a limit that is not above the clock and the voltage level
	for (uint32_t mhz = 0; mhz < 1000; ++mhz) {
		auto clock = I915::displayClock(mhz);
		CHECK((clock != nullptr) == (mhz == 337 || mhz == 450 || mhz == 540 || mhz == 675));
		if (!clock)
			continue;
		const uint32_t khz = mhz == 337 ? 337500 : mhz * 1000;
		CHECK((clock->control & 0x7FF) == (khz - 1000) / 500 && !(clock->control & ~I915::DisplayClock::Mask));
		CHECK(I915::reportedClock(clock->control) / 1000000 == mhz && I915::selectedDisplayClock(clock->control) == clock);
		CHECK(clock->limit <= khz * 1000 && clock->limit > khz * 1000 - 2000000);
		CHECK(clock->voltage == (khz > 540000 ? 3U : khz > 450000 ? 2U : khz > 337500 ? 1U : 0U));
	}
	for (uint64_t rate = 0; rate < 700000000; rate += 999999) {
		auto clock = I915::displayClockForRate(rate);
		CHECK(rate <= clock->limit || clock->mhz == 675);
		CHECK(clock == I915::DisplayClocks || rate > clock[-1].limit);
	}
	displayClockScenarios();
	CHECK(I915::reportedClock(201327940) == 675000000);
	std::puts("ok");
	return 0;
}
