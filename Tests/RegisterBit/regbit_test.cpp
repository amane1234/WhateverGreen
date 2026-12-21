//
//  Host test of kern_igfx_regbit.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/RegisterBit/regbit_test.cpp -o regbit_test && ./regbit_test
//

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "../../WhateverGreen/kern_igfx_regbit.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
constexpr uint64_t Retry = 5, Recheck = 100;

struct Register {
	uint32_t value;
	uint32_t writable {UINT32_MAX};
	unsigned reads {0}, writes {0};

	bool run(RegisterBit &b, uint64_t now, uint64_t key) {
		return b.run(now, key, Retry, Recheck,
			[&](uint32_t reg) { CHECK(reg == b.reg); ++reads; return value; },
			[&](uint32_t reg, uint32_t v) { CHECK(reg == b.reg); ++writes; value = (value & ~writable) | (v & writable); });
	}
};

RegisterBit make(bool apply) {
	RegisterBit b {0x46430, 1U << 13};
	b.apply = apply;
	return b;
}
}

int main() {
	{ // sets only its own bit, once
		auto b = make(true);
		Register r {0x40000080};
		CHECK(b.due(0, 1));
		CHECK(r.run(b, 0, 1));
		CHECK(b.state == RegisterBit::Applied && r.value == 0x40002080 && b.before == 0x40000080 && b.after == 0x40002080);
		CHECK(!b.due(Recheck - 1, 1) && b.due(Recheck, 1));
		CHECK(!r.run(b, Recheck, 1) && r.writes == 1 && b.state == RegisterBit::Applied);
		// lost without a wake (display sleep): found by the recheck
		r.value = 0;
		CHECK(b.due(2 * Recheck, 1) && r.run(b, 2 * Recheck, 1));
		CHECK(r.value == 0x2000 && r.writes == 2 && b.writes == 2);
		// a wake makes it due at once
		CHECK(!b.due(2 * Recheck + 1, 1) && b.due(2 * Recheck + 1, 2));
	}
	{ // already set: never written
		auto b = make(true);
		Register r {0x2000};
		CHECK(r.run(b, 0, 1) && b.state == RegisterBit::AlreadySet && !r.writes);
		CHECK(!r.run(b, Recheck, 1));
	}
	{ // report only
		auto b = make(false);
		Register r {0x80};
		CHECK(r.run(b, 0, 1) && b.state == RegisterBit::NotSet && !r.writes && r.value == 0x80 && b.after == 0x80);
		CHECK(!r.run(b, Recheck, 1));
		r.value = 0x2080;
		CHECK(r.run(b, 2 * Recheck, 1) && b.state == RegisterBit::AlreadySet && !r.writes);
	}
	{ // powered down: never written, retried soon, and the wake is not forgotten
		auto b = make(true);
		Register r {UINT32_MAX};
		CHECK(r.run(b, 0, 1) && b.state == RegisterBit::Unreadable && !r.writes);
		CHECK(!b.due(Retry - 1, 1) && b.due(Retry, 1));
		CHECK(!r.run(b, Retry, 1) && !r.writes);
		r.value = 0;
		CHECK(r.run(b, 2 * Retry, 1) && b.state == RegisterBit::Applied);
	}
	{ // a write that does not stick is not repeated before the next wake
		auto b = make(true);
		Register r {0x80, 0};
		CHECK(r.run(b, 0, 1) && b.state == RegisterBit::Refused && r.writes == 1);
		CHECK(!b.due(1000 * Recheck, 1) && b.due(1, 2));
	}
	std::printf("RegisterBit: passed\n");
}
