//
//  Host test of kern_igfx_vbt.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/VBT/vbt_test.cpp -o vbt_test && ./vbt_test
//

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../../WhateverGreen/kern_igfx_vbt.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

using Bytes = std::vector<uint8_t>;

static void put(Bytes &data, size_t offset, uint64_t value, unsigned size) {
	for (unsigned i = 0; i < size; ++i)
		data.at(offset + i) = static_cast<uint8_t>(value >> (8 * i));
}

struct Panel {
	uint32_t version {221};
	uint8_t type {0};            // of LFP1, 0xFF: by panel ID
	uint32_t types {2};          // two bits per panel
	bool enabled {true};         // before version 228
	uint32_t enabledPanels {0};  // since version 228
	size_t optionsSize {24};
	bool pointers {true};
	uint8_t minRefresh[16] {};
	uint8_t ids[16][10] {};
	bool psrEnabled {false};
	uint32_t psrEnabledPanels {0};
	size_t psrSize {16 * 6 + 4};  // 0: no PSR block
	uint8_t psr[16 * 6 + 4] {};

	Bytes build() const {
		Bytes data(22);
		std::memcpy(data.data(), "BIOS_DATA_BLOCK ", 16);
		put(data, 16, version, 2);
		put(data, 18, 22, 2);
		auto add = [&](uint8_t id, const Bytes &block) {
			data.push_back(id);
			data.push_back(static_cast<uint8_t>(block.size()));
			data.push_back(static_cast<uint8_t>(block.size() >> 8));
			data.insert(data.end(), block.begin(), block.end());
		};
		// A MIPI sequence block with the 32-bit size: the 16-bit one is meaningless
		Bytes mipi(5 + 300);
		mipi[0] = 3;
		put(mipi, 1, mipi.size(), 4);
		add(53, mipi);
		put(data, 22 + 1, 0, 2);
		Bytes options(24);
		options[0] = type;
		put(options, 16, types, 4);
		options.resize(optionsSize);
		add(40, options);
		if (version < 228) {
			Bytes features(19);
			uint32_t bits = enabled ? 1U << 5 : 0xFFFFU & ~(1U << 5);
			bits = psrEnabled ? bits | 1U << 9 : bits & ~(1U << 9);
			put(features, 17, bits, 2);
			add(12, features);
		} else {
			Bytes power(60);
			put(power, 24, psrEnabledPanels, 2);
			put(power, 26, enabledPanels, 2);
			add(44, power);
		}
		if (psrSize) {
			Bytes block(psr, psr + psrSize);
			add(9, block);
		}
		if (pointers) {
			Bytes table(148);
			const size_t start = data.size() + 3 + table.size() + 3;
			table[0] = 3;
			for (unsigned i = 0; i < 16; ++i) {
				put(table, 1 + i * 9 + 6, start + i * 66 + 56, 2);
				table[1 + i * 9 + 8] = 10;
			}
			put(table, 145, start + 16 * 66, 2);
			table[147] = 13;
			add(41, table);
		}
		Bytes lfp(16 * 66 + 16 * 13 + 2 + 16);
		for (unsigned i = 0; i < 16; ++i) {
			std::memcpy(&lfp[i * 66 + 56], ids[i], 10);
			lfp[16 * 66 + 16 * 13 + 2 + i] = minRefresh[i];
		}
		add(42, lfp);
		put(data, 20, data.size(), 2);

		Bytes vbt(48);
		std::memcpy(vbt.data(), "$VBT COMETLAKE", 14);
		put(vbt, 24, 48 + data.size(), 2);
		put(vbt, 28, 48, 4);
		vbt.insert(vbt.end(), data.begin(), data.end());
		return vbt;
	}
};

static VBTPanelDRRS result;
static VBTPanelDRRS::Support check(const Bytes &vbt, const uint8_t *edid = nullptr) {
	return vbtPanelDRRS(vbt.data(), vbt.size(), edid, edid ? 128 : 0, result);
}

int main() {
	// Common enable bit before version 228
	Panel p;
	p.minRefresh[0] = 48;
	CHECK(check(p.build()) == VBTPanelDRRS::Seamless);
	CHECK(result.version == 221 && result.panel == 0 && result.minRefresh == 48);
	p.enabled = false;
	CHECK(check(p.build()) == VBTPanelDRRS::Off);
	p.enabled = true;
	p.types = 0;
	CHECK(check(p.build()) == VBTPanelDRRS::Static);
	p.types = 1;
	CHECK(check(p.build()) == VBTPanelDRRS::Off);
	p.types = 2;
	p.optionsSize = 14;
	CHECK(check(p.build()) == VBTPanelDRRS::Off);
	p.optionsSize = 24;

	// The bits of the panel in use, not those of another one
	p.type = 5;
	CHECK(check(p.build()) == VBTPanelDRRS::Static);
	p.types = 2U << 10;
	p.minRefresh[5] = 40;
	CHECK(check(p.build()) == VBTPanelDRRS::Seamless && result.panel == 5 && result.minRefresh == 40);
	// Without the pointer block
	p.pointers = false;
	CHECK(check(p.build()) == VBTPanelDRRS::Seamless && result.minRefresh == 40);
	p.pointers = true;
	p.type = 16;
	CHECK(check(p.build()) == VBTPanelDRRS::UnknownPanel);

	// Enable bit per panel since version 228
	Panel n;
	n.version = 228;
	n.type = 3;
	n.types = 2U << 6;
	CHECK(check(n.build()) == VBTPanelDRRS::Off);
	n.enabledPanels = 1U << 3;
	CHECK(check(n.build()) == VBTPanelDRRS::Seamless && result.panel == 3 && result.minRefresh == 0);
	n.enabledPanels = 0xFFFF & ~(1U << 3);
	CHECK(check(n.build()) == VBTPanelDRRS::Off);

	// Panel found by its ID: an exact match wins over an entry without a date
	uint8_t edid[128] {};
	const uint8_t id[10] {0x0D, 0xAE, 0x4C, 0x14, 1, 2, 3, 4, 20, 29};
	std::memcpy(edid + 8, id, 10);
	for (bool pointers : {true, false}) {
		Panel e;
		e.type = 0xFF;
		e.pointers = pointers;
		e.types = 2U << 4 | 2U << 14;
		CHECK(check(e.build(), edid) == VBTPanelDRRS::UnknownPanel);
		CHECK(check(e.build()) == VBTPanelDRRS::UnknownPanel);
		std::memcpy(e.ids[2], id, 8);
		CHECK(check(e.build(), edid) == VBTPanelDRRS::Seamless && result.panel == 2);
		std::memcpy(e.ids[7], id, 10);
		CHECK(check(e.build(), edid) == VBTPanelDRRS::Seamless && result.panel == 7);
		e.ids[2][8] = 1;
		e.ids[7][0] = 0;
		CHECK(check(e.build(), edid) == VBTPanelDRRS::UnknownPanel);
	}

	// A cut or damaged table is never read out of bounds (checked by the sanitizers)
	const Bytes whole = p.build();
	for (size_t size = 0; size < whole.size(); ++size)
		CHECK(check(Bytes(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(size))) == VBTPanelDRRS::Invalid);
	std::srand(1);
	for (unsigned round = 0; round < 100000; ++round) {
		Bytes broken = whole;
		broken[4] = static_cast<uint8_t>(round);
		for (unsigned i = 0; i < 1 + round % 8; ++i)
			broken[24 + static_cast<size_t>(std::rand()) % (broken.size() - 24)] = static_cast<uint8_t>(std::rand());
		if (round % 2)
			broken[48 + 22 + 305 + 3 + 3] = 0xFF;
		check(broken, edid);
	}

	// PSR: the entry of the panel in use
	VBTPanelPSR psr {};
	auto checkPSR = [&](const Bytes &vbt) { return vbtPanelPSR(vbt.data(), vbt.size(), nullptr, 0, psr); };
	Panel s;
	s.type = 2;
	uint8_t *entry = s.psr + 2 * 6;
	entry[0] = 1;
	entry[1] = 0x70 | 9;   // lines to wait and 9 idle frames
	entry[2] = 1;          // TP1: 100 us
	entry[4] = 3;          // TP2/TP3: 0 us
	CHECK(checkPSR(s.build()) == VBTPanelPSR::Found);
	CHECK(psr.version == 221 && psr.panel == 2 && psr.fullLink && psr.idleFrames == 9);
	CHECK(psr.tp1Us == 100 && psr.tp23Us == 0 && !psr.enabled);
	s.psrEnabled = true;
	entry[0] = 2;          // only "AUX wake up required"
	entry[2] = 0;
	entry[4] = 7;          // an unknown code is the slowest one
	CHECK(checkPSR(s.build()) == VBTPanelPSR::Found && psr.enabled && !psr.fullLink);
	CHECK(psr.tp1Us == 500 && psr.tp23Us == 2500);
	// PSR2 has its own time since version 226, two bits per panel after the 16 entries; before that the PSR1 one
	CHECK(psr.psr2Tp23Us == 2500);
	s.psr[16 * 6] = 1U << 4;   // panel 2: 100 us
	CHECK(checkPSR(s.build()) == VBTPanelPSR::Found && psr.psr2Tp23Us == 2500);
	s.version = 226;
	CHECK(checkPSR(s.build()) == VBTPanelPSR::Found && psr.psr2Tp23Us == 100 && psr.tp23Us == 2500);
	const unsigned psr2Times[4] {500, 100, 2500, 50};
	for (unsigned code = 0; code < 4; ++code) {
		s.psr[16 * 6] = static_cast<uint8_t>(code << 4 | 0x0F);
		CHECK(checkPSR(s.build()) == VBTPanelPSR::Found && psr.psr2Tp23Us == psr2Times[code]);
	}
	// A block without the field
	s.psrSize = 16 * 6 + 3;
	CHECK(checkPSR(s.build()) == VBTPanelPSR::Found && psr.psr2Tp23Us == 2500);
	s.psrSize = 16 * 6 + 4;
	s.version = 225;
	CHECK(checkPSR(s.build()) == VBTPanelPSR::Found && psr.psr2Tp23Us == 2500);
	// Before version 205 the fields are times in units of 100 us
	s.version = 204;
	entry[2] = 5;
	CHECK(checkPSR(s.build()) == VBTPanelPSR::Found && psr.tp1Us == 500 && psr.tp23Us == 700);
	// A table which ends before the panel, and none at all
	s.psrSize = 3 * 6 - 1;
	CHECK(checkPSR(s.build()) == VBTPanelPSR::NoTable && psr.enabled);
	s.psrSize = 0;
	CHECK(checkPSR(s.build()) == VBTPanelPSR::NoTable);
	// Enable bit per panel since version 228
	Panel m;
	m.version = 228;
	m.type = 4;
	CHECK(checkPSR(m.build()) == VBTPanelPSR::Found && !psr.enabled);
	m.psrEnabledPanels = 1U << 4;
	CHECK(checkPSR(m.build()) == VBTPanelPSR::Found && psr.enabled);
	m.type = 0xFF;
	CHECK(checkPSR(m.build()) == VBTPanelPSR::UnknownPanel);

	// A damaged PSR table is not read out of bounds either
	const Bytes full = s.build(), fullNew = m.build();
	for (size_t size = 0; size < full.size(); ++size)
		CHECK(checkPSR(Bytes(full.begin(), full.begin() + static_cast<ptrdiff_t>(size))) == VBTPanelPSR::Invalid);
	s.psrSize = 100;
	const Bytes tabled = s.build();
	for (unsigned round = 0; round < 100000; ++round) {
		Bytes broken = round % 2 ? tabled : fullNew;
		for (unsigned i = 0; i < 1 + round % 8; ++i)
			broken[24 + static_cast<size_t>(std::rand()) % (broken.size() - 24)] = static_cast<uint8_t>(std::rand());
		checkPSR(broken);
	}

	// OpRegion
	Bytes region(VBTLocation::OpRegionSize);
	VBTLocation at {};
	CHECK(!vbtLocate(region.data(), 0x80000000, at));
	std::memcpy(region.data(), "IntelGraphicsMem", 16);
	put(region, 88, 1U << 2, 4);
	region[23] = 1;
	put(region, 0x3BA, 0x9000, 8);
	put(region, 0x3C2, 0x1800, 4);
	CHECK(vbtLocate(region.data(), 0x80000000, at));
	CHECK(!at.externalSize && at.offset == 0x400 && at.size == 0x1C00);
	put(region, 88, 1U << 2 | 1U << 4, 4);
	CHECK(vbtLocate(region.data(), 0x80000000, at) && at.size == 0x1800);
	// 2.0: physical address, 2.1: relative to the OpRegion
	region[23] = 2;
	CHECK(vbtLocate(region.data(), 0x80000000, at) && at.external == 0x9000 && at.externalSize == 0x1800);
	region[22] = 1;
	CHECK(vbtLocate(region.data(), 0x80000000, at) && at.external == 0x80009000);
	put(region, 0x3BA, 0x1000, 8);
	CHECK(vbtLocate(region.data(), 0x80000000, at) && !at.externalSize);
	put(region, 0x3BA, UINT64_MAX, 8);
	put(region, 0x3C2, UINT32_MAX, 4);
	CHECK(vbtLocate(region.data(), 1, at) && at.externalSize <= 0x10000);
	std::puts("VBT: passed");
}
