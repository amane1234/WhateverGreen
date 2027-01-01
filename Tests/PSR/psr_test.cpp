//
//  Host test of kern_igfx_psr.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/PSR/psr_test.cpp -o psr_test && ./psr_test
//

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../../WhateverGreen/kern_igfx_psr.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main() {
	// SRD_CTL as hsw_activate_psr1() builds it: enable, maximum sleep time 31, CRC, then idle frames and wake times
	CHECK(psrControl(0, 6, false, 500, 2500, false) == 0x81F00606);
	CHECK(psrControl(0, 6, false, 2500, 2500, false) == 0x81F00626);
	// Link standby, TP3, 0 us and 100 us; of the old value only the context bit of the hardware stays
	CHECK(psrControl(0xFFFFFFFF, 15, true, 0, 100, true) == 0xA9F00D3F);
	CHECK(!(psrControl(0xDFFFFFFF, 6, false, 500, 500, false) & PSRControlRestoreContext));

	CHECK(psrWakeCode(0) == 3 && psrWakeCode(1) == 1 && psrWakeCode(100) == 1 && psrWakeCode(101) == 0);
	CHECK(psrWakeCode(500) == 0 && psrWakeCode(501) == 2 && psrWakeCode(25500) == 2);

	CHECK(psrIdleFrames(0, 0) == 6 && psrIdleFrames(9, 0) == 9 && psrIdleFrames(2, 8) == 9);
	CHECK(psrIdleFrames(15, 8) == 15 && psrIdleFrames(0, 15) == 15);
	// Only bits 3:0 of DPCD 0x2009 are the latency
	CHECK(psrIdleFrames(0, 0xF2) == 6);

	CHECK(psrSetupTimeUs(0) == 330 && psrSetupTimeUs(1 << 1) == 275 && psrSetupTimeUs(6 << 1) == 0);
	CHECK(psrSetupTimeUs(0xF0 | 5 << 1 | 1) == 55);

	// 2200 x 1125 at 148.5 MHz: a line takes 14.8 us, the blank has 44 lines for the setup time
	const uint32_t hTotal = 2199U << 16 | 1919;
	CHECK(psrSetupTimeFits(330, 148500, hTotal, 1124U << 16 | 1079));
	// 19 lines: 330 us are 23 lines, 275 us are 19
	CHECK(!psrSetupTimeFits(330, 148500, hTotal, 1099U << 16 | 1079));
	CHECK(psrSetupTimeFits(275, 148500, hTotal, 1099U << 16 | 1079));
	CHECK(!psrSetupTimeFits(275, 148500, hTotal, 1098U << 16 | 1079));
	// Nothing to calculate with
	CHECK(!psrSetupTimeFits(0, 0, hTotal, 1124U << 16 | 1079));
	CHECK(!psrSetupTimeFits(0, 148500, 0, 1124U << 16 | 1079));
	CHECK(!psrSetupTimeFits(0, 148500, hTotal, 0));

	// The transfer unit size in the upper bits of M is not part of it
	CHECK(psrPixelClock(0x7E000000 | 550, 1000, 270000) == 148500);
	CHECK(psrPixelClock(0xFFFFFF, 0xFFFFFF, 540000) == 540000);
	CHECK(psrPixelClock(550, 0, 270000) == 0);

	PSRPanel panel {1, 0, 0, 0x80, 8, {0x00, 0x22, 0xB9}};
	CHECK(!psrPanelProblem(panel));
	panel.support = 0;
	CHECK(!std::strcmp(psrPanelProblem(panel), "off: the panel has no PSR"));
	panel.support = 2;
	panel.edpCaps = 0x7F;
	CHECK(!std::strcmp(psrPanelProblem(panel), "off: the panel has no power control"));
	panel.edpCaps = 0xFF;
	panel.caps = 7 << 1;
	CHECK(!std::strcmp(psrPanelProblem(panel), "off: the panel has an invalid setup time"));
	panel.caps = 6 << 1;
	panel.oui[1] = 0x10;
	panel.oui[2] = 0xFA;
	CHECK(!std::strcmp(psrPanelProblem(panel), "off: the panel is known to break with PSR"));
	panel.oui[2] = 0xFB;
	CHECK(!psrPanelProblem(panel));

	CHECK(psrSinkConfig(false) == 0x05 && psrSinkConfig(true) == 0x07);
	CHECK(!psrSinkError(0, 0) && !psrSinkError(0xF8, 2));
	CHECK(psrSinkError(1, 0) && psrSinkError(2, 0) && psrSinkError(4, 0) && psrSinkError(0, 7) && psrSinkError(0, 0x0F));
	std::puts("PSR: passed");
}
