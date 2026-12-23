//
//  kern_igfx_vbt.hpp
//  WhateverGreen
//
//  Reads what the Video BIOS Table of the firmware says about refresh rate switching (DRRS) of the internal panel.
//  Layouts and rules are those of Linux i915 (intel_vbt_defs.h, intel_bios.c, intel_opregion.c). The table is
//  firmware data: every offset and size is checked. No kernel types, so that Tests/VBT can run it on the host. The
//  includer provides the fixed width integer types and size_t.
//

#ifndef kern_igfx_vbt_hpp
#define kern_igfx_vbt_hpp

static inline uint32_t vbtRead16(const uint8_t *data) {
	return data[0] | (data[1] << 8);
}

static inline uint32_t vbtRead32(const uint8_t *data) {
	return vbtRead16(data) | (vbtRead16(data + 2) << 16);
}

static inline bool vbtEqual(const uint8_t *data, const char *text, size_t length) {
	for (size_t i = 0; i < length; ++i)
		if (data[i] != static_cast<uint8_t>(text[i]))
			return false;
	return true;
}

/**
 *  Where the VBT is, from the first 8 KiB of the ACPI OpRegion
 */
struct VBTLocation {
	static constexpr size_t OpRegionSize = 0x2000;
	// Physical address and size of a VBT outside of the OpRegion (RVDA), size 0 when there is none
	uint64_t external;
	uint32_t externalSize;
	// The VBT inside of the OpRegion (mailbox 4): to be used when there is no valid external one
	uint32_t offset, size;
};

/**
 *  @param region  the OpRegion, VBTLocation::OpRegionSize bytes
 *  @param base    its physical address
 */
static inline bool vbtLocate(const uint8_t *region, uint64_t base, VBTLocation &location) {
	if (!vbtEqual(region, "IntelGraphicsMem", 16))
		return false;
	const uint8_t minor = region[22], major = region[23];
	const uint32_t mailboxes = vbtRead32(region + 88);
	location = {0, 0, 0x400, ((mailboxes & (1U << 4)) ? 0x1C00U : 0x2000U) - 0x400U};
	// Mailbox 3 (ASLE) at 0x300 holds RVDA and RVDS from version 2.0 on
	if (major >= 2 && (mailboxes & (1U << 2))) {
		uint64_t address = vbtRead32(region + 0x3BA) | (static_cast<uint64_t>(vbtRead32(region + 0x3BE)) << 32);
		const uint32_t size = vbtRead32(region + 0x3C2);
		// 2.0 has the physical address, later versions the offset from the OpRegion (never inside of it)
		const bool relative = major > 2 || minor >= 1;
		if (address && size && (!relative || address >= VBTLocation::OpRegionSize)) {
			if (relative)
				address += base;
			// x86 has at most 52 physical address bits; the size field of the VBT has 16 bits
			if (address < (1ULL << 52)) {
				location.external = address;
				location.externalSize = size < 0x10000 ? size : 0x10000;
			}
		}
	}
	return true;
}

/**
 *  Check the headers of a VBT as intel_bios_is_valid_vbt() does
 *
 *  @return the BIOS data blocks (BDB) and their size, or nullptr
 */
static inline const uint8_t *vbtDataBlocks(const uint8_t *vbt, size_t size, size_t &bdbSize) {
	constexpr size_t HeaderSize = 48, BDBHeaderSize = 22;
	if (!vbt || size < HeaderSize || !vbtEqual(vbt, "$VBT", 4))
		return nullptr;
	const size_t vbtSize = vbtRead16(vbt + 24), offset = vbtRead32(vbt + 28);
	if (vbtSize > size || vbtSize < BDBHeaderSize || offset > vbtSize - BDBHeaderSize)
		return nullptr;
	const uint8_t *bdb = vbt + offset;
	bdbSize = vbtRead16(bdb + 20);
	if (bdbSize < BDBHeaderSize || bdbSize > vbtSize - offset)
		return nullptr;
	return bdb;
}

/**
 *  Find a data block, as find_raw_section() does
 */
static inline const uint8_t *vbtFindBlock(const uint8_t *bdb, size_t bdbSize, uint8_t id, size_t &blockSize) {
	size_t index = vbtRead16(bdb + 18);
	while (index + 3 < bdbSize) {
		const uint8_t *block = bdb + index;
		size_t length = vbtRead16(block + 1);
		// The MIPI sequence block has a 32-bit size since its version 3
		if (block[0] == 53 && block[3] >= 3) {
			if (bdbSize - index < 8)
				return nullptr;
			length = vbtRead32(block + 4);
		}
		index += 3;
		if (length > bdbSize - index)
			return nullptr;
		if (block[0] == id) {
			blockSize = length;
			return block + 3;
		}
		index += length;
	}
	return nullptr;
}

/**
 *  Table of the LFP data block (42): the entries of the 16 panels, with the pointers of block 41 if there are any
 *
 *  @param pointer  offset of the pointer in block 41
 *  @param fallback offset in block 42 for a VBT without block 41 (38 bytes of timing, 18 of DTD and 10 of ID per panel)
 *  @param length   size of the wanted data
 */
static inline const uint8_t *vbtPanelData(const uint8_t *bdb, size_t bdbSize, size_t pointer, size_t fallback, size_t length) {
	size_t dataSize = 0, pointersSize = 0;
	const uint8_t *data = vbtFindBlock(bdb, bdbSize, 42, dataSize);
	if (!data)
		return nullptr;
	size_t offset = fallback;
	if (const uint8_t *pointers = vbtFindBlock(bdb, bdbSize, 41, pointersSize)) {
		// Each pointer is a 16-bit offset from the BDB and the size of the table
		if (pointer + 3 > pointersSize || !pointers[pointer + 2])
			return nullptr;
		offset = vbtRead16(pointers + pointer);
		const size_t start = static_cast<size_t>(data - bdb);
		if (offset < start)
			return nullptr;
		offset -= start;
	}
	return offset <= dataSize && length <= dataSize - offset ? data + offset : nullptr;
}

/**
 *  What the VBT says about DRRS
 */
struct VBTPanelDRRS {
	enum Support {
		Invalid,      // no usable VBT
		UnknownPanel, // the VBT does not say which of its panels is the internal one
		Off,          // DRRS is not supported or switched off
		Static,       // only with a modeset
		Seamless
	};
	uint32_t version, panel;
	// Lowest refresh rate for the seamless switch in Hz, 0 if there is no limit
	uint32_t minRefresh;
};

/**
 *  DRRS support of the internal panel (LFP1), as i915 parse_panel_options(), parse_panel_driver_features() and
 *  parse_power_conservation_features() decide it. Stricter than i915 where the VBT is incomplete: i915 takes panel 0
 *  when none matches, and trusts the DRRS type when the block with the enable bit is missing.
 *
 *  @param edid  EDID of the panel, to find it when the VBT leaves the choice to the panel ID (type 0xFF)
 */
static inline VBTPanelDRRS::Support vbtPanelDRRS(const uint8_t *vbt, size_t size, const uint8_t *edid, size_t edidSize, VBTPanelDRRS &result) {
	result = {};
	size_t bdbSize = 0, blockSize = 0;
	const uint8_t *bdb = vbtDataBlocks(vbt, size, bdbSize);
	if (!bdb)
		return VBTPanelDRRS::Invalid;
	result.version = vbtRead16(bdb + 16);

	const uint8_t *options = vbtFindBlock(bdb, bdbSize, 40, blockSize);
	if (!options || !blockSize)
		return VBTPanelDRRS::Invalid;
	uint32_t panel = options[0];
	if (panel == 0xFF && edid && edidSize >= 18) {
		// Bytes 8 to 17 of the EDID: manufacturer, product, serial, week and year. A VBT entry without a date matches
		// any date, but an exact match wins
		for (uint32_t i = 0; i < 16; ++i) {
			const uint8_t *id = vbtPanelData(bdb, bdbSize, 1 + i * 9 + 6, i * 66 + 56, 10);
			if (!id)
				continue;
			bool same = true;
			for (unsigned b = 0; same && b < 8; ++b)
				same = id[b] == edid[8 + b];
			if (!same)
				continue;
			if (id[8] == edid[16] && id[9] == edid[17]) {
				panel = i;
				break;
			}
			if (panel == 0xFF && !id[8] && !id[9])
				panel = i;
		}
	}
	if (panel > 15)
		return VBTPanelDRRS::UnknownPanel;
	result.panel = panel;

	// Shorter blocks of old VBTs have no DRRS type
	if (blockSize < 16 + 4)
		return VBTPanelDRRS::Off;
	const uint32_t type = (vbtRead32(options + 16) >> (panel * 2)) & 3;
	if (type != 0 && type != 2)
		return VBTPanelDRRS::Off;

	// The enable bit is common to all panels before version 228, and per panel since then
	bool on;
	if (result.version < 228) {
		const uint8_t *features = vbtFindBlock(bdb, bdbSize, 12, blockSize);
		on = features && blockSize >= 17 + 2 && (vbtRead16(features + 17) & (1U << 5));
	} else {
		const uint8_t *power = vbtFindBlock(bdb, bdbSize, 44, blockSize);
		on = power && blockSize >= 26 + 2 && (vbtRead16(power + 26) & (1U << panel));
	}
	if (!on)
		return VBTPanelDRRS::Off;
	if (type == 0)
		return VBTPanelDRRS::Static;

	if (result.version >= 188)
		// After the 16 panel names of 13 bytes and a 16-bit field
		if (const uint8_t *tail = vbtPanelData(bdb, bdbSize, 1 + 16 * 9, 16 * 66, 16 * 13 + 2 + 16))
			result.minRefresh = tail[16 * 13 + 2 + panel];
	return VBTPanelDRRS::Seamless;
}

#endif /* kern_igfx_vbt_hpp */
