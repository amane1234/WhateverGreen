//
//  Host test of kern_igfx_dither.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/PanelDither/dither_test.cpp -o dither_test && ./dither_test
//

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "../../WhateverGreen/kern_igfx_dither.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
	uint8_t edid[128] {};
	edid[19] = 4;
	edid[20] = 0x95; // digital, 6 bpc, DisplayPort
	CHECK(edidIsSixBit(edid, sizeof(edid)));
	CHECK(!edidIsSixBit(edid, 127));
	CHECK(!edidIsSixBit(nullptr, 128));
	edid[20] = 0xA5; // 8 bpc
	CHECK(!edidIsSixBit(edid, sizeof(edid)));
	edid[20] = 0x80; // undefined depth
	CHECK(!edidIsSixBit(edid, sizeof(edid)));
	edid[19] = 3; // EDID 1.3 has no depth field
	edid[20] = 0x95;
	CHECK(!edidIsSixBit(edid, sizeof(edid)));

	CHECK(edpUsesPipeA(0x80000000U));
	CHECK(edpUsesPipeA(0x80204000U));
	CHECK(!edpUsesPipeA(0x80005000U)); // pipe B
	CHECK(!edpUsesPipeA(0x00000000U)); // off
	CHECK(!edpUsesPipeA(UINT32_MAX));

	CHECK(pipeMiscDitherSixBit(0) == 0x50);
	CHECK(pipeMiscDitherSixBit(0x10) == 0x50);  // Apple: 8 bpc, dither on
	CHECK(pipeMiscDitherSixBit(0xFC) == 0x50);  // other type and depth replaced
	CHECK(pipeMiscDitherSixBit(0x00800800U) == 0x00800850U); // other bits kept
	CHECK(pipeMiscDitherSixBit(pipeMiscDitherSixBit(0x10)) == 0x50);
	std::puts("OK");
}
