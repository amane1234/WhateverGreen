// clang++ -std=c++17 -fsanitize=address,undefined Tests/Workarounds/wa_test.cpp && ./a.out
#include <initializer_list>
#include <stdio.h>
#include "../../WhateverGreen/kern_igfx_wa.hpp"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf(__VA_ARGS__); printf("\n"); } } while (0)

int main() {
	const I915Workaround masked {0x7004, 0x42, 0x42, true, false}, plain {0xB11C, 0x104, 0x4, false, false};
	CHECK(!masked.present(0x40) && masked.present(0xFF42), "masked presence");
	CHECK(masked.fixed(0x1000) == 0x00420042, "masked write %08X", masked.fixed(0x1000));
	CHECK(!plain.present(0x104) && plain.present(0x80000004), "plain presence");
	CHECK(plain.fixed(0x80000100) == 0x80000004, "plain write %08X", plain.fixed(0x80000100));

	for (const auto &wa : i915Workarounds) {
		CHECK(!(wa.value & ~wa.mask), "%X: value outside the mask", wa.reg);
		CHECK(!wa.masked || wa.mask <= 0xFFFF, "%X: masked registers have 16 bits", wa.reg);
		CHECK(!(wa.reg & 3), "%X: not a register", wa.reg);
		for (uint32_t read : {0x0U, 0xFFFFFFFFU, 0xA5A5A5A5U}) {
			// A masked register keeps the bits the write does not select
			const uint32_t written = wa.fixed(read), now = wa.masked ? (read & ~(written >> 16)) | (written & (written >> 16)) : written;
			CHECK(wa.present(now), "%X: still missing after the write", wa.reg);
			CHECK((now & ~wa.mask) == (read & ~wa.mask), "%X: other bits changed", wa.reg);
		}
	}
	const auto &last = i915Workarounds[sizeof(i915Workarounds) / sizeof(i915Workarounds[0]) - 1];
	CHECK(last.reg == 0xC2020, "the PCH entry must stay last");

	printf(failures ? "%d failure(s)\n" : "all tests passed\n", failures);
	return failures ? 1 : 0;
}
