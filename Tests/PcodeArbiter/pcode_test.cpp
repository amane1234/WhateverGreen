//
//  Host test of kern_igfx_pcode.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=thread Tests/PcodeArbiter/pcode_test.cpp -o pcode_test && ./pcode_test
//

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "../../WhateverGreen/kern_igfx_pcode.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
constexpr uint64_t Quiet = 20, Stale = 1000;

void rules() {
	PcodeArbiter p;
	uint64_t now = 5000;
	unsigned pauses = 0, writes = 0;
	auto clock = [&] { return now; };
	auto pause = [&] { return ++pauses < 10; };
	auto write = [&] { ++writes; };

	CHECK(p.begin(clock, Quiet, Stale));
	CHECK(!p.begin(clock, Quiet, Stale)); // one at a time
	p.end();
	// Data without its command keeps WhateverGreen out for longer than the quiet time
	p.apple(false, clock, pause, write);
	now += Quiet;
	CHECK(!p.begin(clock, Quiet, Stale));
	CHECK(!p.own);
	// The command ends that; the answer is left alone for the quiet time
	p.apple(true, clock, pause, write);
	now += Quiet - 1;
	CHECK(!p.begin(clock, Quiet, Stale));
	++now;
	CHECK(p.begin(clock, Quiet, Stale));
	CHECK(pauses == 0 && writes == 2);
	// A write of Apple's driver waits for the request, but not for ever
	p.apple(false, clock, pause, write);
	CHECK(pauses == 10 && writes == 3);
	p.end();
	// Abandoned data does not block for ever
	now += Stale;
	CHECK(p.begin(clock, Quiet, Stale));
	p.end();
}

// Two drivers on one mailbox: the pcode must see the data that belongs to each command
void race() {
	PcodeArbiter p;
	std::atomic<uint32_t> data {0};
	std::atomic<bool> done {false};
	std::atomic<unsigned> wrong {0};
	auto clock = [] { return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()); };
	auto pause = [] { std::this_thread::yield(); return true; };
	unsigned served = 0;
	std::thread apple([&] {
		for (unsigned i = 0; i < 20000; ++i) {
			p.apple(false, clock, pause, [&] { data = 1; });
			if (!(i % 64))
				std::this_thread::yield();
			p.apple(true, clock, pause, [&] { if (data != 1) ++wrong; });
			if (!(i % 4))
				std::this_thread::sleep_for(std::chrono::microseconds(5));
		}
		done = true;
	});
	while (!done) {
		if (!p.begin(clock, 1000, UINT64_MAX))
			continue;
		data = 2;
		if (data != 2) ++wrong;
		++served;
		p.end();
	}
	apple.join();
	CHECK(wrong == 0);
	CHECK(served > 0);
}
}

int main() {
	rules();
	race();
	std::puts("PcodeArbiter: passed");
	return 0;
}
