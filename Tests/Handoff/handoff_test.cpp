//
//  Host test of the checks -igfxs4handoff makes before it touches the display.
//  clang++ -std=c++17 -fsanitize=address,undefined Tests/Handoff/handoff_test.cpp && ./a.out
//

#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include "../../WhateverGreen/kern_igfx_handoff.hpp"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf(__VA_ARGS__); printf("\n"); } } while (0)

int main() {
	// The instructions as macOS 15.8.2 has them, at the same distances
	uint8_t disable[0xC32], mode[0xCC8];
	auto fill = [&]() {
		memset(disable, 0x90, sizeof(disable));
		memset(mode, 0x90, sizeof(mode));
		memcpy(disable + 0x90, "\x41\x81\xBF\x58\x04\x00\x00\xFF\xFF\x00\x00", 11);
		memcpy(disable + 0xBE, "\x41\x83\xBF\x90\x04\x00\x00\x00\x0F\x84", 10);
		memcpy(disable + 0x314, "\x41\x83\x7F\x28\x03", 5);
		memcpy(disable + 0xBD8, "\x41\x89\x9F\x90\x04\x00\x00", 7);
		memcpy(mode + 0xAE2, "\x41\xC7\x87\x90\x04\x00\x00\x02\x00\x00\x00", 11);
	};
	auto known = [&]() { return Handoff::checkLayout(disable, sizeof(disable), mode, sizeof(mode)); };
	fill();
	CHECK(known(), "the known layout");
	for (int at : {0x93, 0xC1, 0x317, 0xBDB}) {
		fill();
		disable[at] ^= 8; // another offset of the field
		CHECK(!known(), "DisableDisplay differs at 0x%x", at);
	}
	fill();
	mode[0xAE5] ^= 8;
	CHECK(!known(), "hwSetMode differs");
	fill();
	CHECK(!Handoff::checkLayout(disable, 0xBDE, mode, sizeof(mode)), "a pattern that ends outside of DisableDisplay");
	CHECK(!Handoff::checkLayout(disable, 0, mode, 0), "no code");

	const uint32_t on = 0xC0000000, func = 0x80000000;
	CHECK(Handoff::showsPipeA(on, func) && Handoff::showsPipeA(on | 0x40, func | 0x4000 | 6), "pipe A");
	CHECK(!Handoff::showsPipeA(on, func | 0x5000) && !Handoff::showsPipeA(on, func | 0x6000), "pipes B and C");
	CHECK(!Handoff::showsPipeA(0, func) && !Handoff::showsPipeA(0x80000000, func) && !Handoff::showsPipeA(0x40000000, func), "the transcoder is not running");
	CHECK(!Handoff::showsPipeA(on, 0), "the function is off");
	CHECK(!Handoff::showsPipeA(UINT32_MAX, func) && !Handoff::showsPipeA(on, UINT32_MAX), "all ones is a failed read");

	CHECK(Handoff::isOff(0, 0) && Handoff::isOff(0x40, 0x08000000), "off, the panel in its power cycle delay");
	CHECK(!Handoff::isOff(0x40000000, 0) && !Handoff::isOff(0, 0x80000000) && !Handoff::isOff(UINT32_MAX, UINT32_MAX), "not off");
	CHECK(Handoff::isOn(on, 0x80000008) && !Handoff::isOn(on, 0) && !Handoff::isOn(0, 0x80000008) && !Handoff::isOn(UINT32_MAX, UINT32_MAX), "on");

	printf(failures ? "%d failure(s)\n" : "all tests passed\n", failures);
	return failures ? 1 : 0;
}
