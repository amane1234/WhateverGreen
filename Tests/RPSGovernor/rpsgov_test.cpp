//
//  rpsgov_test.cpp
//  Host test of the igfxrpsc=6 policy (WhateverGreen/kern_igfx_rpsgov.hpp), built with the Clang of Xcode:
//    clang++ -std=c++17 -fsanitize=address,undefined Tests/RPSGovernor/rpsgov_test.cpp -o rpsgov_test && ./rpsgov_test
//

#include <initializer_list>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "../../WhateverGreen/kern_igfx_rpsgov.hpp"

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Ratios in 50 MHz units, time in ms: RPn 350 MHz, base 300 MHz (below RPn), RP0 1150 MHz
static constexpr uint32_t RPN = 7, BASE = 6, RP0 = 23, NONE = UINT32_MAX;

static RPSGovernor make() {
	RPSGovernor g;
	g.downInterval = 32;
	g.downTimeout = 1000;
	return g;
}

static void testSteadyHighLoadReachesRP0() {
	auto g = make();
	uint64_t now = 1000;
	uint32_t f = 0;
	int samples = 0;
	for (; samples < 50 && f != RP0; ++samples)
		f = g.update(now += 20, 1000, NONE, RPN, BASE, RP0, RP0);
	CHECK(f == RP0 && samples <= 10, "100%% load must reach RP0 quickly, got %u after %d samples", f, samples);
}

static void testSteadyMiddleLoadHolds() {
	auto g = make();
	uint64_t now = 1000;
	uint32_t f = 0;
	for (int i = 0; i < 60; ++i)
		f = g.update(now += 20, 1000, NONE, RPN, BASE, RP0, RP0);
	for (int i = 0; i < 500; ++i)
		f = g.update(now += 20, 700, NONE, RPN, BASE, RP0, RP0);
	CHECK(f == RP0, "70%% load in the high power zone must hold RP0, got %u", f);
}

static void testIdleFallsToMinimum() {
	auto g = make();
	uint64_t now = 1000;
	uint32_t f = 0;
	for (int i = 0; i < 60; ++i)
		f = g.update(now += 20, 1000, NONE, RPN, BASE, RP0, RP0);
	for (int i = 0; i < 500; ++i)
		f = g.update(now += 20, 0, NONE, RPN, BASE, RP0, RP0);
	CHECK(f == RPN, "an idle GT must fall to RPn, got %u", f);
}

static void testParkAndResume() {
	auto g = make();
	uint64_t now = 1000;
	for (int i = 0; i < 60; ++i)
		g.update(now += 20, 1000, NONE, RPN, BASE, RP0, RP0);
	auto f = g.update(now += 20, NONE, 10, RPN, BASE, RP0, RP0);
	CHECK(g.parked && f == RPN, "an RC6 bound below the park bound must park at RPn, got %u", f);
	f = g.update(now += 20, 900, NONE, RPN, BASE, RP0, RP0);
	CHECK(!g.parked && f >= RPN + 1, "work after a park must resume above RPn, got %u", f);
}

static void testResumeAtMinimumLeavesHighPowerZone() {
	auto g = make();
	uint64_t now = 1000;
	for (int i = 0; i < 60; ++i)
		g.update(now += 20, 1000, NONE, RPN, BASE, RP0, RP0);
	CHECK(g.power == RPSGovernor::HighPower, "RP0 must be in the high power zone, got %u", g.power);
	// Every park lowers the frequency to resume from; between the end bins i915 keeps the zone
	g.update(now += 20, NONE, 10, RPN, BASE, RP0, RP0);
	g.update(now += 20, 700, NONE, RPN, BASE, RP0, RP0);
	CHECK(g.freq == RP0 - 1 && g.power == RPSGovernor::HighPower, "a resume at %u must keep the zone, got %u", g.freq, g.power);
	for (int i = 0; i < 20 && g.freq != RPN; ++i) {
		g.update(now += 20, NONE, 10, RPN, BASE, RP0, RP0);
		g.update(now += 20, 700, NONE, RPN, BASE, RP0, RP0);
	}
	CHECK(g.freq == RPN && g.power == RPSGovernor::LowPower, "a resume at RPn must be in the low power zone, got %u at %u", g.power, g.freq);
	// 90% is below the 95% this zone wants for a step up
	const auto f = g.update(now += 20, 900, NONE, RPN, BASE, RP0, RP0);
	CHECK(f == RPN, "90%% load in the low power zone must not raise RPn, got %u", f);
}

static void testCeilingDrop() {
	auto g = make();
	uint64_t now = 1000;
	for (int i = 0; i < 60; ++i)
		g.update(now += 20, 1000, NONE, RPN, BASE, RP0, RP0);
	auto f = g.update(now += 20, 1000, NONE, RPN, BASE, RP0, 13);
	CHECK(f == 13, "a lower ceiling must cap the request, got %u", f);
}

static void testNoSampleKeepsFrequency() {
	auto g = make();
	uint64_t now = 1000;
	auto f = g.update(now += 20, 900, NONE, RPN, BASE, RP0, RP0);
	auto h = g.update(now += 20, NONE, NONE, RPN, BASE, RP0, RP0);
	CHECK(h == g.freq && h >= f - 1, "a sample without data must not move the frequency");
}

static void testFuzzStaysInRange() {
	srand(1);
	for (int run = 0; run < 500; ++run) {
		auto g = make();
		uint64_t now = 1000000;
		const int pattern = rand() % 4;
		for (int i = 0; i < 2000; ++i) {
			now += 20 + (rand() % 5 == 0 ? rand() % 2000 : 0);
			uint32_t load = NONE, bound = NONE;
			const int r = rand() % 100;
			const uint32_t base = pattern == 0 ? 950 : pattern == 1 ? 500 : pattern == 2 ? ((i / 300) % 2 ? 950 : 50) : rand() % 1001;
			if (r < 70) load = base; else if (r < 85) bound = rand() % 1001;
			const uint32_t ceiling = rand() % 50 == 0 ? 13 + rand() % 3 : RP0;
			const uint32_t maxF = ceiling < RPN ? RPN : ceiling > RP0 ? RP0 : ceiling;
			const auto f = g.update(now, load, bound, RPN, BASE, RP0, ceiling);
			if (f < RPN || f > maxF) {
				CHECK(false, "request %u outside [%u, %u]", f, RPN, maxF);
				return;
			}
		}
	}
}

// The pcode's efficient ratio is the base for the start and the down timeout; without one RP1 is, as in i915
static void testEfficientRatio() {
	static const uint32_t ratios[] {0, 9};
	for (uint32_t efficient : ratios) {
		auto g = make();
		const uint32_t base = efficient ? efficient : 12U;
		uint64_t now = 1000;
		uint32_t f = g.update(now, 700, NONE, RPN, 12, RP0, RP0, efficient);
		CHECK(f == base, "started at %u instead of %u", f, base);
		while (f != RP0 && now < 10000)
			f = g.update(now += 20, 1000, NONE, RPN, 12, RP0, RP0, efficient);
		for (int i = 0; i < 20; ++i)
			g.update(now += 20, NONE, 0, RPN, 12, RP0, RP0, efficient);
		for (int i = 0; i < 400 && g.freq > base; ++i)
			g.update(now += 20, NONE, i & 1 ? 0 : 100, RPN, 12, RP0, RP0, efficient);
		CHECK(g.freq == base, "idle fell to %u instead of %u", g.freq, base);
	}
}

// gen6_rps_set_thresholds() and intel_rps_mark_interactive() of Linux 6.x, in ratios of the test
struct LinuxZone {
	int mode {0}, cur {0};
	bool interactive {false};
	void set(int val, int eff, int rp1, int rp0, int min, int max) {
		int next = mode;
		if (mode == 0) { if (val > eff + 1 && val > cur) next = 1; }
		else if (mode == 1) { if (val <= eff && val < cur) next = 0; else if (val >= rp0 && val > cur) next = 2; }
		else if (val < (rp1 + rp0) >> 1 && val < cur) next = 1;
		if (val <= min) next = 0;
		if (val >= max) next = 2;
		if (interactive) next = 2;
		mode = next;
		cur = val;
	}
	void mark(bool on, bool active) {
		if (on && !interactive && active) mode = 2;
		interactive = on;
	}
};

static void testInteractive() {
	// 88% busy: not enough in the low power zone, enough while pages flip
	for (bool flips : {false, true}) {
		auto g = make();
		uint64_t now = 1000;
		for (int i = 0; i < 100; ++i) g.update(now += 20, 0, NONE, RPN, BASE, RP0, RP0);
		CHECK(g.freq == RPN && g.power == RPSGovernor::LowPower, "idle must end in the low power zone");
		int samples = 0;
		for (; samples < 100 && g.freq != RP0; ++samples) {
			g.markInteractive(flips);
			g.update(now += 10, 880, NONE, RPN, BASE, RP0, RP0);
		}
		CHECK(flips ? samples <= 6 : g.freq == RPN, "flips %d: %u after %d samples", flips, g.freq, samples);
	}
	{ // 65% busy: falls from the zone between, holds while pages flip, and falls again when they stop
		auto g = make();
		uint64_t now = 1000;
		g.freq = 12;
		g.power = RPSGovernor::Between;
		g.markInteractive(true);
		CHECK(g.power == RPSGovernor::HighPower, "the first flip must change the zone at once");
		for (int i = 0; i < 300; ++i) g.update(now += 10, 650, NONE, RPN, BASE, RP0, RP0);
		CHECK(g.freq == 12, "a load of 65%% must hold while pages flip, got %u", g.freq);
		g.markInteractive(false);
		CHECK(g.power == RPSGovernor::HighPower, "the end of the flips must not change the zone by itself");
		for (int i = 0; i < 300; ++i) g.update(now += 10, 550, NONE, RPN, BASE, RP0, RP0);
		CHECK(g.freq == RPN && g.power == RPSGovernor::LowPower, "got %u in zone %u", g.freq, g.power);
	}
	{ // a flip of a parked GT waits for the resume
		auto g = make();
		uint64_t now = 1000;
		for (int i = 0; i < 100; ++i) g.update(now += 20, 0, NONE, RPN, BASE, RP0, RP0);
		g.update(now += 20, NONE, 0, RPN, BASE, RP0, RP0);
		g.markInteractive(true);
		CHECK(g.parked && g.power == RPSGovernor::LowPower, "a parked GT must keep its zone");
		g.update(now += 10, 700, NONE, RPN, BASE, RP0, RP0);
		CHECK(!g.parked && g.power == RPSGovernor::HighPower, "the resume must apply the flip");
	}
	// The zones follow the code of Linux through random loads and flips
	auto g = make();
	LinuxZone l;
	uint64_t now = 1000;
	unsigned seed = 3;
	auto next = [&] { seed = seed * 1664525 + 1013904223; return seed >> 8; };
	g.update(now += 20, 500, NONE, RPN, BASE, RP0, RP0);
	l.mode = g.power;
	l.cur = g.freq;
	unsigned load = 500;
	for (int i = 0; i < 300000; ++i) {
		if (!(next() % 20)) load = next() % 1001;
		if (!(next() % 15)) {
			const bool on = next() & 1;
			g.markInteractive(on);
			l.mark(on, true);
		}
		g.update(now += 10, load, NONE, RPN, BASE, RP0, RP0);
		// rps_set() leaves the thresholds alone if the frequency stays
		if (static_cast<int>(g.freq) != l.cur) l.set(g.freq, RPN, BASE, RP0, RPN, RP0);
		CHECK(g.power == l.mode, "step %d: zone %u instead of %d at %u", i, g.power, l.mode, g.freq);
		if (g.power != l.mode) break;
	}
}

static void testStepsDouble() {
	// 100% from RPn: +1, +2, +4, +8, +1 to the limit, also in the low power zone
	auto g = make();
	uint64_t now = 1000;
	for (int i = 0; i < 100; ++i) g.update(now += 20, 0, NONE, RPN, BASE, RP0, RP0);
	const uint32_t up[] {8, 10, 14, 22, RP0};
	for (auto expected : up) {
		const auto f = g.update(now += 16, 1000, NONE, RPN, BASE, RP0, RP0);
		CHECK(f == expected, "got %u instead of %u", f, expected);
	}
}

static FlipTracker tracker() {
	FlipTracker t;
	t.minPeriod = 8000;
	t.maxPeriod = 22000;
	return t;
}

// Times in us: flips every `gap`, returns the time of the last one
static uint64_t animate(FlipTracker &t, uint64_t now, uint64_t gap, int flips, const void *fb) {
	for (int i = 0; i < flips; ++i)
		t.flip(now += gap, fb);
	return now;
}

static void testFlipTracker() {
	const int a = 0, b = 0;
	{
		auto t = tracker();
		auto now = animate(t, 1000, 16667, FlipTracker::Steady, &a);
		CHECK(!t.late(now + 33333), "one interval short of an animation");
		now = animate(t, now, 16667, 1, &a);
		CHECK(!t.late(now + 16667), "a frame on time is not late");
		CHECK(t.late(now + 25001) && t.late(now + 60000), "a missing frame is late");
		CHECK(!t.late(now + 70000), "after 4 periods the animation has ended");
		t.flip(now += 33333, &a);
		CHECK(t.lateFrames == 1 && !t.late(now + 33333), "a late flip counts and restarts the animation");
	}
	{
		auto t = tracker();
		auto now = animate(t, 1000, 8333, 20, &a);
		t.flip(now += 16667, &a);
		CHECK(t.lateFrames == 1, "a missed frame at 120 Hz is late, not a new period");
	}
	for (uint64_t gap : {33333ULL, 41667ULL, 4000ULL}) {
		auto t = tracker();
		const auto now = animate(t, 1000, gap, 40, &a);
		CHECK(!t.late(now + gap * 2) && !t.lateFrames, "gap %llu must not be an animation", static_cast<unsigned long long>(gap));
	}
	{
		// 24 fps on 60 Hz
		auto t = tracker();
		uint64_t now = 1000;
		for (int i = 0; i < 40; ++i) {
			t.flip(now += i & 1 ? 33333 : 50000, &a);
			CHECK(!t.late(now + 30000), "3:2 pulldown is never steady");
		}
	}
	{
		auto t = tracker();
		uint64_t now = 1000;
		for (int i = 0; i < 40; ++i) {
			t.flip(now += 16667, &a);
			t.flip(now + 8000, &b);
		}
		CHECK(!t.late(now + 40000) && !t.lateFrames, "two displays are not one animation");
	}
}

static void testInterrupts() {
	// 16.67 MHz units: RPn 300 MHz, RPe 450, RP1 1000, RP0 1150
	const uint32_t lo = 18, eff = 27, rp1 = 60, rp0 = 69;
	auto g = make();
	uint32_t f = g.unpark(lo, rp0, eff, rp1, rp0);
	CHECK(f == eff, "the first start is at RPe, got %u", f);
	uint32_t expected[] {28, 30, 34, 42, 58, 69, 69};
	for (auto want : expected) {
		f = g.interrupt(RPSGovernor::UpThreshold, lo, rp0, eff, rp1, rp0);
		CHECK(f == want, "up steps double up to RP0, got %u for %u", f, want);
	}
	f = g.interrupt(RPSGovernor::DownThreshold, lo, rp0, eff, rp1, rp0);
	CHECK(f == 68, "the first down step is one bin, got %u", f);
	f = g.interrupt(RPSGovernor::DownTimeout, lo, rp0, eff, rp1, rp0);
	CHECK(f == eff, "a down timeout falls to RPe, got %u", f);
	f = g.interrupt(RPSGovernor::DownTimeout, lo, rp0, eff, rp1, rp0);
	CHECK(f == lo, "and then to the minimum, got %u", f);
	g.park(lo, eff);
	CHECK(g.resume(lo, rp0, eff) == eff, "the resume frequency is known while parked");
	f = g.unpark(lo, rp0, eff, rp1, rp0);
	CHECK(f == eff, "a resume is at least at RPe, got %u", f);
	auto h = make();
	h.freq = 50;
	h.park(lo, eff);
	const uint32_t announced = h.resume(lo, 40, eff);
	CHECK(announced == h.unpark(lo, 40, eff, rp1, rp0) && announced == 40, "and within the ceiling, got %u", announced);
	CHECK(RPSGovernor::thermalCeiling(true, 60) == 2 && RPSGovernor::thermalCeiling(true, 25) == 2, "RP0 while cool");
	CHECK(RPSGovernor::thermalCeiling(true, 24) == 1 && RPSGovernor::thermalCeiling(true, 0) == 1, "the middle however hot");
	CHECK(RPSGovernor::thermalCeiling(false, 60) == 0, "Apple without a sensor");
	// i915 client_boost: straight to the ceiling, which the down events then leave alone
	f = g.interrupt(0, lo, rp0, eff, rp1, rp0, true);
	CHECK(f == rp0, "a boost goes to the ceiling, got %u", f);
	f = g.interrupt(RPSGovernor::DownThreshold, lo, rp0, eff, rp1, rp0, true);
	CHECK(f == rp0, "no step down during a boost, got %u", f);
	f = g.interrupt(RPSGovernor::DownTimeout, lo, rp0, eff, rp1, rp0, true);
	CHECK(f == rp0, "no down timeout during a boost, got %u", f);
	f = g.interrupt(RPSGovernor::DownThreshold, lo, rp0, eff, rp1, rp0);
	CHECK(f == rp0 - 1, "a step down after the boost, got %u", f);
	// i915 gen6_rps_pm_mask and intel_rps_limits
	CHECK(RPSGovernor::pmMask(lo, lo, rp0, true) == 0xFFFFFDDF, "only up at the minimum, got %08X", RPSGovernor::pmMask(lo, lo, rp0, true));
	CHECK(RPSGovernor::pmMask(rp0, lo, rp0, false) == 0x7FFFFFAF, "only down at the maximum, got %08X", RPSGovernor::pmMask(rp0, lo, rp0, false));
	CHECK(RPSGovernor::interruptLimits(eff, lo, rp0) == 69U << 23, "no down limit above the minimum");
	CHECK(RPSGovernor::interruptLimits(lo, lo, rp0) == (69U << 23 | 18U << 14), "down limit at the minimum");
	CHECK(RPSGovernor::interval(16000) == 12000 && RPSGovernor::interval(1000000) == 750000, "Gen9 interval units");
}

static void testUserRange() {
	uint32_t lo = 18, hi = 69; // 300 to 1150 MHz
	RPSGovernor::userRange(0, 0, lo, hi);
	CHECK(lo == 18 && hi == 69, "no limits, got %u %u", lo, hi);
	RPSGovernor::userRange(0, 700, lo, hi);
	CHECK(lo == 18 && hi == 42, "cap 700 MHz, got %u %u", lo, hi);
	lo = 18, hi = 69;
	RPSGovernor::userRange(900, 700, lo, hi);
	CHECK(lo == 42 && hi == 42, "the floor never passes the cap, got %u %u", lo, hi);
	lo = 18, hi = 43;
	RPSGovernor::userRange(1000, 0, lo, hi);
	CHECK(lo == 43 && hi == 43, "the floor stays under the policy ceiling, got %u %u", lo, hi);
	lo = 18, hi = 69;
	RPSGovernor::userRange(50, 5000, lo, hi);
	CHECK(lo == 18 && hi == 69, "limits outside the fused range, got %u %u", lo, hi);
}

int main() {
	testUserRange();
	testInterrupts();
	testFlipTracker();
	testInteractive();
	testStepsDouble();
	testEfficientRatio();
	testSteadyHighLoadReachesRP0();
	testSteadyMiddleLoadHolds();
	testIdleFallsToMinimum();
	testParkAndResume();
	testResumeAtMinimumLeavesHighPowerZone();
	testCeilingDrop();
	testNoSampleKeepsFrequency();
	testFuzzStaysInRange();
	printf(failures ? "%d failure(s)\n" : "all tests passed\n", failures);
	return failures ? 1 : 0;
}
