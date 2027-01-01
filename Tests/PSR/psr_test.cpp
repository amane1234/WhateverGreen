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

	// PSR2: the panel
	CHECK(!psr2PanelProblem(3, 0x10, 1) && !psr2PanelProblem(3, 0x31, 0xFF));
	CHECK(!std::strcmp(psr2PanelProblem(2, 0x10, 1), "off: the panel has no PSR2 with Y coordinates"));
	CHECK(!std::strcmp(psr2PanelProblem(1, 0x10, 1), "off: the panel has no PSR2 with Y coordinates"));
	CHECK(!std::strcmp(psr2PanelProblem(3, 0x2F, 1), "off: the panel does not ask for Y coordinates"));
	CHECK(!std::strcmp(psr2PanelProblem(3, 0x10, 0xFE), "off: the panel has no ALPM"));

	uint32_t suWidth = 0, suHeight = 0;
	psr2Granularity(0x10, 8, 8, suWidth, suHeight);
	CHECK(suWidth == 4 && suHeight == 4);
	psr2Granularity(0x30, 8, 2, suWidth, suHeight);
	CHECK(suWidth == 8 && suHeight == 2);
	psr2Granularity(0x30, 0, 0, suWidth, suHeight);
	CHECK(suWidth == 4 && suHeight == 1);

	// 1920x1080 at 148.5 MHz, 2 lanes at HBR, 8 bpc on pipe A
	const PSR2Mode fhd {2199U << 16 | 1919, 1124U << 16 | 1079, 1U << 31 | 1U << 1, 148500, 270000, 0, 0};
	uint32_t io = 0, fast = 0;
	auto problem = [&](const PSR2Mode &mode) { return psr2ModeProblem(mode, 4, 4, io, fast); };
	auto is = [&](const PSR2Mode &mode, const char *text) { auto p = problem(mode); return p && !std::strcmp(p, text) && !io && !fast; };
	CHECK(!problem(fhd) && io == 7 && fast == 7);
	// A line takes 14.8 us: 50 us are 4 lines
	CHECK(psr2Lines(50, 148500, fhd.hTotal) == 4 && psr2Lines(0, 148500, fhd.hTotal) == 0);
	PSR2Mode mode = fhd;
	mode.transcoder |= 2U << 20;
	CHECK(!problem(mode));
	mode.transcoder = fhd.transcoder | 1U << 20;
	CHECK(is(mode, "off: PSR2 supports up to 8 bits per color"));
	mode.transcoder = fhd.transcoder | 5U << 12;
	CHECK(is(mode, "off: PSR2 needs pipe A"));
	mode.transcoder = 1U << 1;
	CHECK(is(mode, "off: PSR2 needs pipe A"));
	mode = fhd;
	mode.hTotal = 3799U << 16 | 3639;
	mode.pixelKHz = 256500;
	CHECK(!problem(mode));
	mode.hTotal = 3799U << 16 | 3643;
	CHECK(is(mode, "off: the resolution is too large for PSR2"));
	mode = fhd;
	mode.vTotal = 2399U << 16 | 2307;
	CHECK(is(mode, "off: the resolution is too large for PSR2"));
	mode = fhd;
	mode.vTotal = 1124U << 16 | 1081;
	CHECK(is(mode, "off: the update areas of the panel do not fit the resolution"));
	CHECK(psr2ModeProblem(fhd, 7, 4, io, fast) && psr2ModeProblem(fhd, 4, 2, io, fast) && psr2ModeProblem(fhd, 0, 4, io, fast));
	CHECK(!psr2ModeProblem(fhd, 8, 4, io, fast));
	// 2 lanes need 36 symbols of 270 MHz = 133 ns, so the blank has to be longer than 233 ns: 34 pixels are 228 ns, 35 are 235
	mode = fhd;
	mode.hTotal = (1919U + 34) << 16 | 1919;
	CHECK(is(mode, "off: the horizontal blank is too short for PSR2"));
	mode.hTotal = (1919U + 35) << 16 | 1919;
	CHECK(!problem(mode));
	// 1 lane needs 266 ns: 55 pixels are 370 ns, 54 are 363
	mode.transcoder = 1U << 31;
	mode.hTotal = (1919U + 54) << 16 | 1919;
	CHECK(is(mode, "off: the horizontal blank is too short for PSR2"));
	mode.hTotal = (1919U + 55) << 16 | 1919;
	CHECK(!problem(mode));
	// Lines of 6.25 us: 50 us are 8, a little shorter ones are 9
	mode = fhd;
	mode.pixelKHz = 352000;
	CHECK(!problem(mode) && io == 8 && fast == 7);
	mode.pixelKHz = 352001;
	CHECK(is(mode, "off: the wake up of PSR2 takes too many lines"));
	mode = fhd;
	mode.vTotal = 1087U << 16 | 1079;
	CHECK(!problem(mode));
	mode.vTotal = 1086U << 16 | 1079;
	CHECK(is(mode, "off: the vertical blank is too short for PSR2"));
	for (uint32_t bit = 20; bit <= 21; ++bit) {
		mode = fhd;
		mode.pipeMisc = 1U << bit;
		CHECK(is(mode, "off: changes of the screen are masked from PSR2"));
	}
	mode = fhd;
	mode.chickenPipe = 1U << 11;
	CHECK(is(mode, "off: changes of the screen are masked from PSR2"));
	mode.chickenPipe = ~(1U << 11);
	mode.pipeMisc = ~(3U << 20);
	CHECK(!problem(mode));
	mode = fhd;
	mode.pipeMisc = UINT32_MAX;
	CHECK(is(mode, "off: the timings are unreadable"));
	mode = fhd;
	mode.linkKHz = 0;
	CHECK(is(mode, "off: the timings are unreadable"));
	mode = fhd;
	mode.pixelKHz = 0;
	CHECK(is(mode, "off: the timings are unreadable"));

	// EDP_PSR2_CTL as hsw_activate_psr2() builds it for Gen9: enable, tracking, 6 idle frames, 2 frames before the
	// update, TP2 500 us, 7 lines for both wake ups
	CHECK(psr2Control(6, 0, 500, 7, 7) == 0xC0002826);
	CHECK(psr2Control(9, 8, 100, 8, 7) == 0xC0000999);
	CHECK(psr2Control(6, 1, 50, 7, 8) == 0xC0002326);
	CHECK(psr2Control(15, 15, 2500, 8, 8) == 0xC00002FF);
	// Only bits 3:0 of DPCD 0x2009 are the latency
	CHECK(psr2Control(6, 0xF0, 500, 7, 7) == 0xC0002826);

	CHECK(psr2AlpmError(1) && psr2AlpmError(0xFF) && !psr2AlpmError(0xFE));
	std::puts("PSR: passed");
}
