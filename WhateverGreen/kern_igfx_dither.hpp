//
//  kern_igfx_dither.hpp
//  WhateverGreen
//
//  6 bits per color dithering of the internal panel, the pure part. See Tests/PanelDither.
//

#ifndef kern_igfx_dither_hpp
#define kern_igfx_dither_hpp

#include <stddef.h>
#include <stdint.h>

/** EDID 1.4 byte 20: digital input with 6 bits per color */
static inline bool edidIsSixBit(const uint8_t *edid, size_t length) {
	return edid && length >= 128 && edid[19] >= 4 && (edid[20] & 0xF0) == 0x90;
}

/** TRANS_DDI_FUNC_CTL_EDP: the eDP transcoder runs and is fed by pipe A (input 0 or 4) */
static inline bool edpUsesPipeA(uint32_t ddi) {
	const uint32_t input = (ddi >> 12) & 7;
	return ddi != UINT32_MAX && (ddi & (1U << 31)) && (input == 0 || input == 4);
}

/** PIPEMISC as i915 sets it for a 6 bpc panel: dither bpc (bits 7:5) 6, spatial type (bits 3:2), enable (bit 4) */
static inline uint32_t pipeMiscDitherSixBit(uint32_t value) {
	return (value & ~((7U << 5) | (3U << 2))) | (2U << 5) | (1U << 4);
}

#endif /* kern_igfx_dither_hpp */
