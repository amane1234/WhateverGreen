//
//  Host test of kern_igfx_drrs.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/DRRS/drrs_test.cpp -o drrs_test && ./drrs_test
//

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../../WhateverGreen/kern_igfx_drrs.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
	// 1920x1080 panel: 138.65 MHz (60 Hz) and 110.92 MHz (48 Hz) detailed timings
	uint8_t edid[128] {};
	const uint8_t timings[] {
		0x29, 0x36, 0x80, 0xa0, 0x70, 0x38, 0x1f, 0x40, 0x30, 0x20, 0x35, 0x00, 0x35, 0xae, 0x10, 0x00, 0x00, 0x1a,
		0x54, 0x2b, 0x80, 0xa0, 0x70, 0x38, 0x1f, 0x40, 0x30, 0x20, 0x35, 0x00, 0x35, 0xae, 0x10, 0x00, 0x00, 0x1a
	};
	std::memcpy(edid + 54, timings, sizeof(timings));
	uint32_t high = 0, low = 0;
	CHECK(drrsFindModes(edid, sizeof(edid), 0, high, low));
	CHECK(high == 138650 && low == 110920);
	CHECK(!drrsFindModes(edid, 127, 0, high, low));
	// The lowest rate the firmware allows, compared with the rounded rate of the mode
	CHECK(drrsFindModes(edid, sizeof(edid), 48, high, low));
	CHECK(!drrsFindModes(edid, sizeof(edid), 49, high, low));
	// Another timing than the preferred mode is no downclock mode
	edid[54 + 18 + 5] ^= 1;
	CHECK(!drrsFindModes(edid, sizeof(edid), 0, high, low));
	edid[54 + 18 + 5] ^= 1;
	// Below 40 Hz (69.32 MHz = 30 Hz)
	edid[54 + 18] = 0x14;
	edid[54 + 19] = 0x1b;
	CHECK(!drrsFindModes(edid, sizeof(edid), 0, high, low));

	// TU size stays, M scales by 4/5
	CHECK(drrsScaleM(0x7E000000U | 500000, 110920, 138650) == (0x7E000000U | 400000));
	// 138.65 MHz on a 270 MHz link
	CHECK(drrsClockMatches(269085, 524288, 270000, 138650));
	CHECK(!drrsClockMatches(drrsScaleM(269085, 110920, 138650), 524288, 270000, 138650));
	CHECK(!drrsClockMatches(269085, 0, 270000, 138650));
	std::puts("DRRS: passed");
}
