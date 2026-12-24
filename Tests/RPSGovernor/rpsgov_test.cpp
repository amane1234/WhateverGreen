//
//  rpsgov_test.cpp
//  Host test of the igfxrpsc=6 policy (WhateverGreen/kern_igfx_rpsgov.hpp), built with the Clang of Xcode:
//    clang++ -std=c++17 -fsanitize=address,undefined Tests/RPSGovernor/rpsgov_test.cpp -o rpsgov_test && ./rpsgov_test
//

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

int main() {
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
