//
//  kern_igfx_regcall.hpp
//  WhateverGreen
//
//  Whether a function writes a register by calling WriteRegister32, where a hook sees it, or by itself. The pure part,
//  see Tests/RegisterCalls.
//

#ifndef kern_igfx_regcall_hpp
#define kern_igfx_regcall_hpp

#include <stddef.h>
#include <stdint.h>

/**
 *  Look for `movl $reg, %esi` followed within a few instructions by a call of the function at `target`
 *
 *  @param code    the instructions, which run at `address`
 *  @param length  how many bytes to look at
 *  @note An inlined write has the register as a displacement, `movl %edi, reg(%rsi)` even with the same five bytes, but
 *        no call of the target after it.
 */
static inline bool callsWithRegister(const uint8_t *code, size_t length, uint64_t address, uint64_t target, uint32_t reg) {
	constexpr size_t Distance = 24; // from the end of the movl to the call
	auto word = [code](size_t at) {
		return code[at] | code[at + 1] << 8 | code[at + 2] << 16 | static_cast<uint32_t>(code[at + 3]) << 24;
	};
	for (size_t i = 0; i + 5 <= length; i++) {
		if (code[i] != 0xBE || word(i + 1) != reg)
			continue;
		for (size_t j = i + 5; j <= i + 5 + Distance && j + 5 <= length; j++)
			if (code[j] == 0xE8 && address + j + 5 + static_cast<int64_t>(static_cast<int32_t>(word(j + 1))) == target)
				return true;
	}
	return false;
}

#endif /* kern_igfx_regcall_hpp */
