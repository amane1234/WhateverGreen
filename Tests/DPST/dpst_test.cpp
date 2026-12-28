//
//  Host test of kern_igfx_dpst.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/DPST/dpst_test.cpp -o dpst_test && ./dpst_test
//

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../../WhateverGreen/kern_igfx_dpst.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
using namespace DPST;

uint32_t seed = 1;
uint32_t next() { seed = seed * 1664525 + 1013904223; return seed >> 8; }

// The registers as the engine and Apple's driver use them: the index moves on with every access of the bin register
struct Pipe {
	uint32_t control {0}, dutyValue {0}, entries[Entries] {}, histogram[Bins] {};
	bool panel {false}, checking {true};
	uint32_t wanted {0};
	double worst {0};

	uint32_t read(uint32_t reg) {
		if (reg == Control) return control;
		if (reg == Duty) return dutyValue;
		CHECK(reg == Bin);
		const uint32_t i = control & IndexMask;
		control = (control & ~IndexMask) | ((i + 1) & IndexMask);
		if (control & SelectTable) return i < Entries ? entries[i] : 0;
		return i < Bins ? histogram[i] : 0;
	}
	// The value the panel gets for a pixel value, both 0 to 1
	double shown(double value) const {
		if (!(control & TableEnable)) return value;
		const double at = value * 32;
		const unsigned i = at >= 32 ? 31 : static_cast<unsigned>(at);
		const double factor = entries[i] + (at - i) * (static_cast<double>(entries[i + 1]) - entries[i]);
		const uint32_t mode = control & ModeMask;
		const double out = mode == ModeMultiply ? value * factor / One : value + factor / 1024;
		return out < 0 ? 0 : out > 1 ? 1 : out;
	}
	double light(double value) const { return dutyValue * std::pow(shown(value), 2.2); }
	void write(uint32_t reg, uint32_t value) {
		if (reg == Control) {
			control = value;
		} else if (reg == Duty) {
			dutyValue = value;
		} else {
			CHECK(reg == Bin && (control & SelectTable));
			const uint32_t i = control & IndexMask;
			CHECK(i < Entries);
			entries[i] = value;
			control = (control & ~IndexMask) | ((i + 1) & IndexMask);
		}
		// Nobody may see any of the writes: at most the light of one step more or less
		if (panel && checking && wanted)
			for (double v = 0.05; v < 0.72; v += 0.05) {
				const double ratio = light(v) / (wanted * std::pow(v, 2.2));
				worst = std::fmax(worst, std::fabs(ratio - 1));
				CHECK(ratio > 0.95 && ratio < 1.05);
			}
	}
};

struct Machine {
	Pipe pipe;
	Engine engine;
	auto reader() { return [this](uint32_t reg) { return pipe.read(reg); }; }
	auto writer() { return [this](uint32_t reg, uint32_t value) { pipe.write(reg, value); }; }

	// AppleIntelPlane::enablePlane
	void plane() { engine.controlWritten((pipe.read(Control) & 0xF7FF97FF) + 0x2800 + (next() & 1 ? TableEnable : 0), reader(), writer()); }
	// hwSetImageEnhancementFactor
	void factor(uint32_t value) {
		engine.controlWritten((pipe.read(Control) & 0xFFFF9780) | 0x2800, reader(), writer());
		for (unsigned i = 0; i < 33; ++i)
			engine.binWritten(value, writer());
	}
	void backlight(uint32_t value) {
		pipe.wanted = value;
		// The light changes with this write
		pipe.checking = false;
		engine.dutyWritten(value, reader(), writer());
		pipe.checking = true;
	}
	void off(bool losePower) {
		backlight(0);
		pipe.panel = false;
		CHECK(!engine.active && pipe.dutyValue == 0);
		CHECK(!(pipe.control & TableEnable) || (pipe.control & ModeMask) == (1U << 13));
		if (losePower) {
			pipe.control = 0;
			std::memset(pipe.entries, 0, sizeof(pipe.entries));
		}
	}
	void on(uint32_t value) {
		factor(0);
		backlight(value);
		pipe.panel = true;
	}
	uint32_t look(uint32_t most) {
		uint32_t counts[Bins] {};
		const uint32_t before = pipe.control;
		if (!engine.histogram(counts, reader(), writer()))
			return 0;
		CHECK(pipe.control == before && !std::memcmp(counts, pipe.histogram, sizeof(counts)));
		const uint32_t cut = possibleCut(counts, most);
		engine.ramp.look(cut);
		return cut;
	}
	void settle(uint32_t most) {
		for (unsigned i = 0; i < 400; ++i) {
			look(most);
			if (engine.ramp.moving())
				engine.step(reader(), writer());
		}
	}
	void picture(double brightest, double whiteShare) {
		std::memset(pipe.histogram, 0, sizeof(pipe.histogram));
		const unsigned last = static_cast<unsigned>(brightest * 32);
		for (unsigned i = 0; i < last; ++i)
			pipe.histogram[i] = static_cast<uint32_t>(2073600 * (1 - whiteShare) / last);
		pipe.histogram[31] += static_cast<uint32_t>(2073600 * whiteShare);
	}
};
} // namespace

int main() {
	for (uint32_t cut = 0; cut <= MaxCut; ++cut) {
		// The light of a gray stays the same
		CHECK(std::fabs((1 - cut / 100.0) * std::pow(Gain[cut] / 512.0, 2.2) - 1) < 0.004);
		uint16_t entries[Entries];
		table(cut, entries);
		CHECK(entries[Entries - 1] == One);
		uint32_t last = 0;
		for (unsigned i = 0; i < Entries; ++i) {
			CHECK(entries[i] >= One && entries[i] <= FactorMask && (cut || entries[i] == One));
			const uint32_t shown = i * 256 * entries[i];
			CHECK(!i || (shown > last && shown <= 8192 * One)); // brighter stays brighter, and nothing is cut off
			last = shown;
		}
	}
	{ // which pictures allow how much
		uint32_t dark[Bins] {}, white[Bins] {}, none[Bins] {}, text[Bins] {};
		dark[3] = 2000000; white[31] = 2000000; text[2] = 1900000; text[31] = 100000;
		CHECK(possibleCut(dark, MaxCut) == MaxCut && possibleCut(dark, 10) == 10 && possibleCut(dark, 0) == 0 && possibleCut(dark, 99) == MaxCut);
		CHECK(possibleCut(white, MaxCut) == 0 && possibleCut(none, MaxCut) == 0);
		CHECK(possibleCut(text, MaxCut) == 0); // 5% of white text
		text[31] = 50000;
		CHECK(possibleCut(text, MaxCut) == MaxCut); // 2.6%
	}
	{ // a bright picture takes the cut back within a third of a second, a short dark one changes nothing
		Ramp r;
		for (unsigned i = 0; i < Ramp::Settle - 1; ++i) r.look(20);
		CHECK(!r.moving());
		r.look(0);
		for (unsigned i = 0; i < Ramp::Settle - 1; ++i) r.look(20);
		CHECK(!r.moving());
		r.look(20);
		CHECK(r.moving());
		while (r.moving()) r.step();
		CHECK(r.cut == 20);
		r.look(0);
		unsigned steps = 0;
		while (r.moving()) { r.step(); ++steps; }
		CHECK(r.cut == 0 && steps * 20 < 334);
	}
	{ // a day with the panel: nothing visible happens except what the user does
		Machine m;
		m.on(10000);
		m.look(20);
		m.picture(0.5, 0);
		m.settle(20);
		CHECK(m.engine.ramp.cut == 20 && m.pipe.dutyValue == 8000);
		// the smoother starts its fade from what was asked for, not from the reduced duty
		CHECK(m.engine.wanted(8000) == 10000 && m.engine.wanted(0) == 0 && m.engine.wanted(7000) == 7000);
		m.backlight(5000);
		CHECK(m.pipe.dutyValue == 4000);
		m.plane();
		m.factor(3);
		CHECK(m.engine.active && m.engine.ramp.cut == 20 && m.pipe.dutyValue == 4000);
		m.picture(1, 0.5);
		m.settle(20);
		CHECK(m.engine.ramp.cut == 0 && m.pipe.dutyValue == 5000);
		m.off(false);
		m.pipe.checking = false;
		CHECK(m.pipe.entries[0] == 3 && m.pipe.entries[32] == 3);
		m.pipe.checking = true;
		// The display power went away without the backlight being turned off first. Any of Apple's writes may be the first
		for (unsigned first = 0; first < 3; ++first) {
			m.on(9000);
			m.look(20);
			m.picture(0.5, 0);
			m.settle(20);
			CHECK(m.pipe.dutyValue == 7200);
			m.pipe.panel = false;
			m.pipe.control = 0;
			std::memset(m.pipe.entries, 0, sizeof(m.pipe.entries));
			if (first == 0) m.backlight(9000);
			else if (first == 1) m.plane();
			else m.factor(0);
			CHECK(!m.engine.active && !m.engine.ramp.cut && m.pipe.dutyValue == 9000);
			CHECK((m.pipe.control & ModeMask) != ModeMultiply);
			m.pipe.panel = true;
			m.off(false);
		}
		for (unsigned i = 0; i < 300000; ++i) {
			switch (next() % 9) {
				case 0: m.picture((next() % 32 + 1) / 32.0, (next() % 100) / 400.0); break;
				case 1: m.plane(); break;
				case 2: m.factor(0); break;
				case 3: if (m.pipe.panel) m.backlight(500 + next() % 20000); break;
				case 4: if (!(next() % 8)) { if (m.pipe.panel) m.off(next() & 1); else m.on(500 + next() % 20000); } break;
				default:
					if (m.pipe.panel) m.look(30);
					if (m.pipe.panel && m.engine.ramp.moving() && m.engine.requested) m.engine.step(m.reader(), m.writer());
			}
			CHECK(m.engine.ramp.cut <= MaxCut);
		}
		std::printf("largest error of a mid tone while changing: %.1f%%\n", m.pipe.worst * 100);
	}
	std::puts("ok");
	return 0;
}
