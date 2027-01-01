//
//  kern_igfx_psr.hpp
//  WhateverGreen
//
//  Register and DPCD values of Panel Self Refresh version 1 (PSR1, SRD) on Gen9, and the checks before it may be used,
//  as Linux i915 v5.15 intel_psr.c does them. No kernel types, so that Tests/PSR can run it on the host. The includer
//  provides the fixed width integer types.
//

#ifndef kern_igfx_psr_hpp
#define kern_igfx_psr_hpp

static constexpr uint32_t PSRControlEnable = 1U << 31;
// Owned by the hardware, writes keep what is there
static constexpr uint32_t PSRControlRestoreContext = 1U << 29;
// Memory up, hot plug, LPSP and the maximum sleep timer do not end self refresh. Unlike i915 a write to a display
// register still does (bit 16 stays 0): the hardware then leaves self refresh for a change that no hook has seen
static constexpr uint32_t PSRDebugMask = 1U << 28 | 1U << 27 | 1U << 26 | 1U << 25;
static constexpr uint32_t PSRStatusState = 7U << 29;
// VDIP_ENABLE_VSC_HSW and the header of the VSC packet of PSR1: type 7, revision 2, 8 bytes of data
static constexpr uint32_t PSRDipEnableVSC = 1U << 20, PSRVscHeader = 0x08020700;

/**
 *  What the panel says about itself
 */
struct PSRPanel {
	uint8_t support;     // DPCD 0x070
	uint8_t caps;        // DPCD 0x071
	uint8_t lanes;       // DPCD 0x002
	uint8_t edpCaps;     // DPCD 0x701
	uint8_t syncLatency; // DPCD 0x2009, 8 when it cannot be read
	uint8_t oui[3];      // DPCD 0x400
};

/**
 *  @return why the panel cannot be used for PSR, as published in weg-psr-status, or nullptr
 */
static inline const char *psrPanelProblem(const PSRPanel &panel) {
	if (!panel.support)
		return "off: the panel has no PSR";
	// Without a power state in DPCD 0x600 the panel cannot be woken up (DP_EDP_SET_POWER_CAP)
	if (!(panel.edpCaps & 0x80))
		return "off: the panel has no power control";
	// Panels of this sink vendor break with PSR (DP_DPCD_QUIRK_NO_PSR)
	if (panel.oui[0] == 0x00 && panel.oui[1] == 0x10 && panel.oui[2] == 0xFA)
		return "off: the panel is known to break with PSR";
	if (((panel.caps >> 1) & 7) == 7)
		return "off: the panel has an invalid setup time";
	return nullptr;
}

/**
 *  Time the panel needs to be told of a wake up before the frame, DPCD 0x071 bits 3:1, in microseconds
 */
static inline uint32_t psrSetupTimeUs(uint8_t caps) {
	const uint32_t index = (caps >> 1) & 7;
	return index < 7 ? (6 - index) * 55 : 330;
}

/**
 *  The setup time has to fit into the vertical blank
 *
 *  @param hTotal  HTOTAL_EDP, active size - 1 in the low half and total size - 1 in the high half
 *  @param vTotal  VTOTAL_EDP, likewise
 */
static inline bool psrSetupTimeFits(uint32_t setupUs, uint32_t pixelKHz, uint32_t hTotal, uint32_t vTotal) {
	const uint64_t width = ((hTotal >> 16) & 0x1FFF) + 1;
	const uint32_t total = ((vTotal >> 16) & 0x1FFF) + 1, active = (vTotal & 0x1FFF) + 1;
	if (!pixelKHz || width == 1 || total <= active)
		return false;
	const uint64_t divisor = 1000 * width;
	const uint64_t lines = (static_cast<uint64_t>(setupUs) * pixelKHz + divisor - 1) / divisor;
	return lines <= total - active - 1;
}

/**
 *  Pixel clock of the transcoder from its link M and N and the link clock
 */
static inline uint32_t psrPixelClock(uint32_t linkM, uint32_t linkN, uint32_t linkClockKHz) {
	linkM &= 0xFFFFFF;
	linkN &= 0xFFFFFF;
	return linkN ? static_cast<uint32_t>(static_cast<uint64_t>(linkM) * linkClockKHz / linkN) : 0;
}

/**
 *  Unchanged frames before the hardware enters self refresh: at least 6, one more than the panel needs to follow,
 *  and what the 4 bit field holds
 */
static inline uint32_t psrIdleFrames(uint32_t vbtFrames, uint8_t syncLatency) {
	uint32_t frames = vbtFrames > 6 ? vbtFrames : 6;
	const uint32_t latency = (syncLatency & 0xFU) + 1;
	if (latency > frames)
		frames = latency;
	return frames < 15 ? frames : 15;
}

/**
 *  TP1 and TP2/TP3 training time of SRD_CTL: the shortest that is not shorter than asked
 */
static inline uint32_t psrWakeCode(uint32_t us) {
	if (!us)
		return 3;
	if (us <= 100)
		return 1;
	return us <= 500 ? 0 : 2;
}

/**
 *  SRD_CTL which starts self refresh
 *
 *  @param current      SRD_CTL as it is
 *  @param linkStandby  the main link stays on
 *  @param tps3         the link runs at HBR2 and the panel knows training pattern 3
 */
static inline uint32_t psrControl(uint32_t current, uint32_t idleFrames, bool linkStandby, uint32_t tp1Us, uint32_t tp23Us, bool tps3) {
	uint32_t value = PSRControlEnable | (current & PSRControlRestoreContext);
	value |= idleFrames & 0xF;
	value |= 0x1FU << 20;                    // maximum sleep time
	value |= linkStandby ? 1U << 27 : 0;
	value |= tps3 ? 1U << 11 : 0;            // TP1 and TP3 instead of TP1 and TP2
	value |= 1U << 10;                       // CRC
	value |= psrWakeCode(tp1Us) << 4 | psrWakeCode(tp23Us) << 8;
	return value;
}

/**
 *  DPCD 0x170: sink enable and CRC check, main link active when the link stays on
 */
static inline uint8_t psrSinkConfig(bool linkStandby) {
	return linkStandby ? 0x07 : 0x05;
}

/**
 *  Errors which the panel has reported: link CRC, frame buffer storage or VSC packet in DPCD 0x2006, or the internal
 *  error state in DPCD 0x2008
 */
static inline bool psrSinkError(uint8_t errorStatus, uint8_t sinkStatus) {
	return (errorStatus & 7) || (sinkStatus & 7) == 7;
}

#endif /* kern_igfx_psr_hpp */
