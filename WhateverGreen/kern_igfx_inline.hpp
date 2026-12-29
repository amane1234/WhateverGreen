//
//  kern_igfx_inline.hpp
//  WhateverGreen
//
//  The WriteRegister32 calls that the CFL framebuffer of macOS 14.8.10 inlined into its controller, the pure part.
//  See Tests/InlineWrites.
//

#ifndef kern_igfx_inline_hpp
#define kern_igfx_inline_hpp

#include <stddef.h>
#include <stdint.h>

/** One inlined write: the bytes of 14.8.10 that become a call into the write hook */
struct InlinedWrite {
	const char *symbol;
	uint16_t offset;    // into the function
	uint8_t length;
	uint8_t controller; // number of the register that holds the controller there
	bool panel;         // in a function whose backlight writes -igfxblt replaces
	uint8_t bytes[11];
};

/** What the replaced instructions did. Registers have their x86-64 numbers, -1 is none */
struct InlinedStore {
	int8_t base {-1};    // loaded with the MMIO base (movq 0x1a08(controller))
	int8_t address {-1}; // holds the register address, else addressConstant
	int8_t value {-1};   // holds the value, else valueConstant
	int8_t orFrom {-1};  // ORed into the value register before the store
	uint32_t addressConstant {0};
	uint32_t valueConstant {0};
	uint32_t orConstant {0};
};

static inline uint32_t inlinedImmediate(const uint8_t *bytes) {
	return bytes[0] | bytes[1] << 8 | bytes[2] << 16 | static_cast<uint32_t>(bytes[3]) << 24;
}

/**
 *  [movq 0x1a08(%controller), %base | orl imm32/%reg, %value] movl %value/imm32, disp32(%any) | (%base,%address)
 *  Anything else is refused.
 */
static inline bool decodeInlinedWrite(const uint8_t *bytes, size_t length, unsigned controller, InlinedStore &store) {
	store = {};
	size_t at = 0;
	int orTarget = -1;
	auto rex = [&]() -> unsigned { return at < length && (bytes[at] & 0xF0) == 0x40 ? bytes[at++] : 0; };

	unsigned prefix = rex();
	if (at + 2 > length)
		return false;
	if ((prefix & 8) && bytes[at] == 0x8B) {
		const unsigned modrm = bytes[at + 1];
		at += 2;
		// rsp and r12 as the base need a SIB byte
		if ((modrm & 7) == 4 && (at >= length || bytes[at++] != 0x24))
			return false;
		if ((modrm >> 6) != 2 || at + 4 > length || inlinedImmediate(bytes + at) != 0x1A08 ||
			((modrm & 7) | (prefix & 1) << 3) != controller)
			return false;
		at += 4;
		store.base = static_cast<int8_t>(((modrm >> 3) & 7) | (prefix & 4) << 1);
		prefix = rex();
	} else if (bytes[at] == 0x81 || bytes[at] == 0x09) {
		const unsigned opcode = bytes[at], modrm = bytes[at + 1];
		at += 2;
		if ((modrm >> 6) != 3)
			return false;
		orTarget = static_cast<int>((modrm & 7) | (prefix & 1) << 3);
		if (opcode == 0x09) {
			store.orFrom = static_cast<int8_t>(((modrm >> 3) & 7) | (prefix & 4) << 1);
		} else {
			if (((modrm >> 3) & 7) != 1 || at + 4 > length)
				return false;
			store.orConstant = inlinedImmediate(bytes + at);
			at += 4;
		}
		prefix = rex();
	}

	// The store itself, 32 bits wide
	if (at + 2 > length || (prefix & 8) || (bytes[at] != 0x89 && bytes[at] != 0xC7))
		return false;
	const bool immediate = bytes[at] == 0xC7;
	const unsigned modrm = bytes[at + 1], mod = modrm >> 6, rm = modrm & 7;
	at += 2;
	if (!immediate)
		store.value = static_cast<int8_t>(((modrm >> 3) & 7) | (prefix & 4) << 1);
	else if ((modrm >> 3) & 7)
		return false;
	if (mod == 2 && rm != 4) {
		if (at + 4 > length)
			return false;
		store.addressConstant = inlinedImmediate(bytes + at);
		at += 4;
	} else if (mod == 0 && rm == 4 && at < length) {
		const unsigned sib = bytes[at++];
		const unsigned index = ((sib >> 3) & 7) | (prefix & 2) << 2;
		// No scale, and both registers present
		if ((sib >> 6) || index == 4 || (sib & 7) == 5 ||
			(store.base >= 0 && ((sib & 7) | (prefix & 1) << 3) != static_cast<unsigned>(store.base)))
			return false;
		store.address = static_cast<int8_t>(index);
	} else {
		return false;
	}
	if (immediate) {
		if (at + 4 > length)
			return false;
		store.valueConstant = inlinedImmediate(bytes + at);
		at += 4;
	}
	// The OR has to feed the store, and no register may be the stack pointer
	return at == length && (orTarget < 0 || orTarget == store.value) && orTarget != 4 && store.base != 4 &&
		store.value != 4 && store.orFrom != 4;
}

/** Does to the registers what the replaced instructions did, and returns the write they made */
static inline void emulateInlinedWrite(const InlinedStore &store, uint64_t *registers, uint64_t mmio,
									   uint32_t &address, uint32_t &value) {
	if (store.base >= 0)
		registers[store.base] = mmio;
	if (store.orFrom >= 0 || store.orConstant)
		// A 32-bit operation clears the upper half
		registers[store.value] = static_cast<uint32_t>(registers[store.value] |
			(store.orFrom >= 0 ? registers[store.orFrom] : store.orConstant));
	address = store.address >= 0 ? static_cast<uint32_t>(registers[store.address]) : store.addressConstant;
	value = store.value >= 0 ? static_cast<uint32_t>(registers[store.value]) : store.valueConstant;
}

/** LC_UUID of the only build these bytes are from: 14.8.10 (23J643) */
static constexpr uint8_t InlinedWritesUUID[16] {
	0xD5, 0x54, 0xBC, 0x85, 0x44, 0x0D, 0x35, 0x44, 0xAB, 0x6A, 0xC1, 0x26, 0x94, 0x2E, 0x71, 0x09
};

namespace InlinedSymbol {
static constexpr const char *EnablePipe = "__ZN31AppleIntelFramebufferController10EnablePipeEP21AppleIntelFramebufferP21AppleIntelDisplayPathPK29IODetailedTimingInformationV2";
static constexpr const char *LightUpEDP = "__ZN31AppleIntelFramebufferController10LightUpEDPEP21AppleIntelFramebufferP21AppleIntelDisplayPathPK29IODetailedTimingInformationV2";
static constexpr const char *DisableDC6 = "__ZN31AppleIntelFramebufferController10disableDC6Ebb";
static constexpr const char *ClientNotify = "__ZN31AppleIntelFramebufferController12clientNotifyE15IntelClientID_tb";
static constexpr const char *SetColorMode = "__ZN31AppleIntelFramebufferController12setColorModeEP21AppleIntelFramebufferP21AppleIntelDisplayPathjjbPK29IODetailedTimingInformationV2";
static constexpr const char *ReadMailbox = "__ZN31AppleIntelFramebufferController13hwReadMailboxEj";
static constexpr const char *ReadMailboxData = "__ZN31AppleIntelFramebufferController13hwReadMailboxEjj";
static constexpr const char *DisableDisplay = "__ZN31AppleIntelFramebufferController14DisableDisplayEP21AppleIntelFramebufferP21AppleIntelDisplayPathbh";
static constexpr const char *SetBacklight = "__ZN31AppleIntelFramebufferController14hwSetBacklightEj";
static constexpr const char *WriteMailbox = "__ZN31AppleIntelFramebufferController14hwWriteMailboxEjj";
static constexpr const char *SetPanelPower = "__ZN31AppleIntelFramebufferController15hwSetPanelPowerEj";
static constexpr const char *GetEnhancement = "__ZN31AppleIntelFramebufferController27hwGetImageEnhancementFactorEjP21AppleIntelDisplayPath";
static constexpr const char *SetEnhancement = "__ZN31AppleIntelFramebufferController27hwSetImageEnhancementFactorEjP21AppleIntelDisplayPath";
static constexpr const char *RestoreFastDC6 = "__ZN31AppleIntelFramebufferController22restoreStateForFastDC6Eb";
}

static constexpr InlinedWrite inlinedWrites[] {
	{InlinedSymbol::EnablePipe, 0xf6, 10, 14, false, {0x49, 0x8B, 0xB6, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x14, 0x0E}},
	{InlinedSymbol::EnablePipe, 0x22e, 10, 14, false, {0x49, 0x8B, 0xB6, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x14, 0x0E}},
	{InlinedSymbol::EnablePipe, 0x256, 10, 14, false, {0x49, 0x8B, 0xB6, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x14, 0x0E}},
	{InlinedSymbol::EnablePipe, 0x27b, 10, 14, false, {0x49, 0x8B, 0xB6, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x14, 0x0E}},
	{InlinedSymbol::EnablePipe, 0x2a0, 10, 14, false, {0x49, 0x8B, 0xB6, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x14, 0x0E}},
	{InlinedSymbol::EnablePipe, 0x3c0, 10, 14, false, {0x49, 0x8B, 0x96, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x0C, 0x02}},
	{InlinedSymbol::LightUpEDP, 0x219, 6, 3, true, {0x89, 0x81, 0x54, 0x82, 0x0C, 0x00}},
	{InlinedSymbol::LightUpEDP, 0x24f, 6, 3, true, {0x89, 0x81, 0x58, 0x82, 0x0C, 0x00}},
	{InlinedSymbol::LightUpEDP, 0x26e, 10, 3, true, {0xC7, 0x80, 0x50, 0x82, 0x0C, 0x00, 0x00, 0x00, 0x00, 0xC0}},
	{InlinedSymbol::DisableDC6, 0xb6, 10, 14, false, {0xC7, 0x80, 0x04, 0x55, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00}},
	{InlinedSymbol::ClientNotify, 0x526, 10, 14, false, {0xC7, 0x80, 0x04, 0x55, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00}},
	{InlinedSymbol::ClientNotify, 0xd2a, 10, 14, false, {0xC7, 0x80, 0x04, 0x55, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00}},
	{InlinedSymbol::SetColorMode, 0x5bf, 11, 13, false, {0x49, 0x8B, 0x95, 0x08, 0x1A, 0x00, 0x00, 0x44, 0x89, 0x34, 0x0A}},
	{InlinedSymbol::ReadMailbox, 0xcf, 7, 3, false, {0x44, 0x89, 0xB0, 0x24, 0x81, 0x13, 0x00}},
	{InlinedSymbol::ReadMailboxData, 0xce, 7, 3, false, {0x44, 0x89, 0xB8, 0x28, 0x81, 0x13, 0x00}},
	{InlinedSymbol::ReadMailboxData, 0xf0, 10, 3, false, {0xC7, 0x80, 0x2C, 0x81, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00}},
	{InlinedSymbol::ReadMailboxData, 0x120, 7, 3, false, {0x44, 0x89, 0xB0, 0x24, 0x81, 0x13, 0x00}},
	{InlinedSymbol::DisableDisplay, 0x55, 10, 14, false, {0xC7, 0x80, 0x04, 0x55, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00}},
	{InlinedSymbol::DisableDisplay, 0x2e8, 10, 14, false, {0xC7, 0x80, 0x58, 0x82, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00}},
	{InlinedSymbol::DisableDisplay, 0x30c, 10, 14, false, {0xC7, 0x80, 0x50, 0x82, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00}},
	{InlinedSymbol::DisableDisplay, 0x3dc, 10, 14, false, {0x49, 0x8B, 0x8E, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x04, 0x19}},
	{InlinedSymbol::SetBacklight, 0x42, 6, 14, true, {0x89, 0x81, 0x54, 0x82, 0x0C, 0x00}},
	{InlinedSymbol::SetBacklight, 0x75, 6, 14, true, {0x89, 0x81, 0x58, 0x82, 0x0C, 0x00}},
	{InlinedSymbol::WriteMailbox, 0xce, 7, 3, false, {0x44, 0x89, 0xB8, 0x28, 0x81, 0x13, 0x00}},
	{InlinedSymbol::WriteMailbox, 0xf0, 10, 3, false, {0xC7, 0x80, 0x2C, 0x81, 0x13, 0x00, 0x00, 0x00, 0x00, 0x00}},
	{InlinedSymbol::WriteMailbox, 0x11a, 7, 3, false, {0x44, 0x89, 0xB0, 0x24, 0x81, 0x13, 0x00}},
	{InlinedSymbol::SetPanelPower, 0x5ae, 6, 3, true, {0x89, 0x81, 0x54, 0x82, 0x0C, 0x00}},
	{InlinedSymbol::SetPanelPower, 0x5dd, 6, 3, true, {0x89, 0x81, 0x58, 0x82, 0x0C, 0x00}},
	{InlinedSymbol::SetPanelPower, 0x64d, 10, 3, true, {0xC7, 0x80, 0x50, 0x82, 0x0C, 0x00, 0x00, 0x00, 0x00, 0xC0}},
	{InlinedSymbol::GetEnhancement, 0x34, 7, 7, false, {0x41, 0x09, 0xF0, 0x44, 0x89, 0x04, 0x02}},
	{InlinedSymbol::SetEnhancement, 0x3c, 11, 7, false, {0x41, 0x81, 0xC8, 0x00, 0x28, 0x00, 0x00, 0x44, 0x89, 0x04, 0x0A}},
	{InlinedSymbol::SetEnhancement, 0x5e, 10, 7, false, {0x48, 0x8B, 0x97, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x34, 0x02}},
	{InlinedSymbol::RestoreFastDC6, 0x7f, 10, 3, false, {0x48, 0x8B, 0x93, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x0C, 0x02}},
	{InlinedSymbol::RestoreFastDC6, 0xbf, 10, 3, false, {0x48, 0x8B, 0x93, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x0C, 0x02}},
	{InlinedSymbol::RestoreFastDC6, 0x138, 10, 3, false, {0x48, 0x8B, 0xB3, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x14, 0x0E}},
	{InlinedSymbol::RestoreFastDC6, 0x1f5, 11, 3, false, {0x4C, 0x8B, 0x83, 0x08, 0x1A, 0x00, 0x00, 0x41, 0x89, 0x3C, 0x30}},
};
#endif /* kern_igfx_inline_hpp */
