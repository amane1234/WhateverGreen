//
//  kern_igfx_handoff.hpp
//  WhateverGreen
//
//  Taking over the display that the firmware lit before an S4 image was restored (-igfxs4handoff). The pure part,
//  see Tests/Handoff.
//

#ifndef kern_igfx_handoff_hpp
#define kern_igfx_handoff_hpp

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace Handoff {

static constexpr uint32_t PipeConfEDP = 0x7F008, TransDdiEDP = 0x6F400, PanelStatus = 0xC7200;

// Fields of AppleIntelDisplayPath. checkLayout() compares them with the code of the driver that is loaded
static constexpr size_t PathType = 0x28, PathPort = 0x450, PathPipe = 0x458, PathState = 0x490;
static constexpr uint32_t TypeEDP = 3, StateOff = 0, StateOn = 2;

static inline bool contains(const uint8_t *code, size_t length, const uint8_t *bytes, size_t count) {
	for (size_t i = 0; i + count <= length; i++)
		if (!memcmp(code + i, bytes, count))
			return true;
	return false;
}

/**
 *  Whether DisableDisplay() and hwSetMode() of the loaded driver use the fields above
 *
 *  DisableDisplay() does nothing if the pipe is 0xffff or the state is 0, and clears the state at its end. hwSetMode()
 *  sets it to 2 when the display is on.
 */
static inline bool checkLayout(const uint8_t *disableDisplay, size_t disableLength, const uint8_t *setMode, size_t setLength) {
	static constexpr uint8_t noPipe[] {0x41, 0x81, 0xBF, 0x58, 0x04, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00}; // cmpl $0xffff, 0x458(%r15)
	static constexpr uint8_t isOff[]  {0x41, 0x83, 0xBF, 0x90, 0x04, 0x00, 0x00, 0x00, 0x0F, 0x84};       // cmpl $0, 0x490(%r15); je
	static constexpr uint8_t isEDP[]  {0x41, 0x83, 0x7F, 0x28, 0x03};                                     // cmpl $3, 0x28(%r15)
	static constexpr uint8_t setOff[] {0x41, 0x89, 0x9F, 0x90, 0x04, 0x00, 0x00};                         // movl %ebx, 0x490(%r15)
	static constexpr uint8_t setOn[]  {0x41, 0xC7, 0x87, 0x90, 0x04, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00}; // movl $2, 0x490(%r15)
	const size_t start = disableLength < 0x120 ? disableLength : 0x120;
	return contains(disableDisplay, start, noPipe, sizeof(noPipe)) && contains(disableDisplay, start, isOff, sizeof(isOff)) &&
		contains(disableDisplay, disableLength, isEDP, sizeof(isEDP)) && contains(disableDisplay, disableLength, setOff, sizeof(setOff)) &&
		contains(setMode, setLength, setOn, sizeof(setOn));
}

// Whether the eDP transcoder shows pipe A, from TRANS_CONF_EDP and TRANS_DDI_FUNC_CTL_EDP
static inline bool showsPipeA(uint32_t conf, uint32_t func) {
	const uint32_t input = func >> 12 & 7; // 0 and 4 are pipe A, always on or not
	return conf != UINT32_MAX && func != UINT32_MAX && (conf >> 30) == 3 && (func >> 31) && (input == 0 || input == 4);
}

// Whether the transcoder and the panel power are both off, from TRANS_CONF_EDP and PP_STATUS
static inline bool isOff(uint32_t conf, uint32_t panel) {
	return !(conf >> 30) && !(panel >> 31);
}

// Whether both are on
static inline bool isOn(uint32_t conf, uint32_t panel) {
	return conf != UINT32_MAX && panel != UINT32_MAX && (conf >> 30) == 3 && (panel >> 31);
}

}

#endif /* kern_igfx_handoff_hpp */
