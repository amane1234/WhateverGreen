//
//  kern_igfx_drrs.hpp
//  WhateverGreen
//
//  Arithmetic of the panel refresh rate switching (-igfxdrrs). No kernel types, so that Tests/DRRS can run it
//  on the host. The includer provides the fixed width integer types and size_t.
//

#ifndef kern_igfx_drrs_hpp
#define kern_igfx_drrs_hpp

/**
 *  Find the downclock mode of the panel: a detailed timing of the EDID base block that differs from the preferred
 *  (first) one only in a lower pixel clock, and still refreshes at 40 Hz or more.
 *
 *  @param minRefresh  lowest rate the firmware allows in whole Hz, 0 if unknown
 *  @param high  pixel clock of the preferred mode in kHz
 *  @param low   the lowest pixel clock found in kHz
 */
static inline bool drrsFindModes(const uint8_t *edid, size_t size, uint32_t minRefresh, uint32_t &high, uint32_t &low) {
	if (!edid || size < 128)
		return false;
	const uint8_t *first = edid + 54;
	high = (first[0] | (first[1] << 8)) * 10U;
	const uint32_t htotal = (first[2] | ((first[4] & 0xF0) << 4)) + (first[3] | ((first[4] & 0x0F) << 8));
	const uint32_t vtotal = (first[5] | ((first[7] & 0xF0) << 4)) + (first[6] | ((first[7] & 0x0F) << 8));
	if (!high || !htotal || !vtotal)
		return false;
	low = high;
	for (unsigned d = 1; d < 4; ++d) {
		const uint8_t *mode = first + d * 18;
		const uint32_t clock = (mode[0] | (mode[1] << 8)) * 10U;
		const uint64_t total = static_cast<uint64_t>(htotal) * vtotal;
		// The limit of the firmware is compared with the rounded rate (47.99 Hz is 48 Hz), as i915 does
		bool same = clock && clock < low && clock * 1000ULL >= 40 * total && (clock * 1000ULL + total / 2) / total >= minRefresh;
		for (unsigned i = 2; same && i < 18; ++i)
			same = mode[i] == first[i];
		if (same)
			low = clock;
	}
	return low < high;
}

/**
 *  M value of DATA_M1 or LINK_M1 for the lower pixel clock with the same N. Bits above 23 (TU size) are kept.
 */
static inline uint32_t drrsScaleM(uint32_t value, uint32_t low, uint32_t high) {
	const uint64_t m = value & 0xFFFFFF;
	return (value & ~0xFFFFFFU) | static_cast<uint32_t>((m * low + high / 2) / high);
}

/**
 *  True when LINK_M1 / LINK_N1 of a link with the given symbol clock carry this pixel clock (within 0.1%)
 */
static inline bool drrsClockMatches(uint32_t linkM, uint32_t linkN, uint32_t linkClock, uint32_t pixelClock) {
	const uint64_t n = linkN & 0xFFFFFF;
	if (!n)
		return false;
	const uint64_t clock = (linkM & 0xFFFFFF) * static_cast<uint64_t>(linkClock) / n;
	const uint64_t diff = clock > pixelClock ? clock - pixelClock : pixelClock - clock;
	return diff * 1000 <= pixelClock;
}

#endif /* kern_igfx_drrs_hpp */
