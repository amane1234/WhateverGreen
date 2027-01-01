//
//  kern_igfx_psr.hpp
//  WhateverGreen
//
//  Register and DPCD values of Panel Self Refresh (PSR1 = SRD, and PSR2) on Gen9, and the checks before either may be
//  used, as Linux i915 v5.15 intel_psr.c does them. No kernel types, so that Tests/PSR can run it on the host. The
//  includer provides the fixed width integer types.
//

#ifndef kern_igfx_psr_hpp
#define kern_igfx_psr_hpp

#include "kern_igfx_dither.hpp"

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

// MARK: - PSR2

// PSR2 leaves self refresh only for what the hardware tracks itself, so writes to display registers are masked as in
// i915 (SRD_DEBUG, together with PSRDebugMask). Flips and cursor moves reach the hardware through the pipe
static constexpr uint32_t PSR2DebugMaskRegisterWrite = 1U << 16;
// Type 7, revision 4, 14 bytes of data
static constexpr uint32_t PSR2VscHeader = 0x0E040700;
static constexpr uint32_t PSR2ControlEnable = 1U << 31, PSR2StatusState = 0xFU << 28;
// CHICKEN_PAR1_1: display WA #828. CHICKEN_TRANS_EDP: add the vertical line count, programmable VSC header
static constexpr uint32_t PSR2ChickenRdWrap = 1U << 3, PSR2ChickenTranscoder = 1U << 15 | 1U << 12;
// DPCD 0x170: sink enable, PSR2, interrupt on CRC errors. DPCD 0x116: ALPM and an interrupt on its lock errors
static constexpr uint8_t PSR2SinkConfig = 0x61, PSR2SinkALPM = 0x03;
// Wake up times of the IO buffer and of fast wake in microseconds, with the AUX wake of skl
static constexpr uint32_t PSR2IOWakeUs = 50, PSR2FastWakeUs = 42;

/**
 *  @param support   DPCD 0x070
 *  @param caps      DPCD 0x071
 *  @param alpmCaps  DPCD 0x02E
 *
 *  @return why the panel cannot be used for PSR2, as published in weg-psr2-status, or nullptr
 */
static inline const char *psr2PanelProblem(uint8_t support, uint8_t caps, uint8_t alpmCaps) {
	if (support != 3)
		return "off: the panel has no PSR2 with Y coordinates";
	// A panel which does not require Y coordinates needs a time code from the source, which is not set up
	if (!(caps & 0x10))
		return "off: the panel does not ask for Y coordinates";
	if (!(alpmCaps & 1))
		return "off: the panel has no ALPM";
	return nullptr;
}

/**
 *  Size of the areas the panel can update on their own, as intel_dp_get_su_granularity()
 *
 *  @param caps  DPCD 0x071, bit 5 says that DPCD 0x072 and 0x074 count
 *  @param x     DPCD 0x072, 0 when it cannot be read
 *  @param y     DPCD 0x074, 4 when it cannot be read
 */
static inline void psr2Granularity(uint8_t caps, uint16_t x, uint8_t y, uint32_t &width, uint32_t &height) {
	width = height = 4;
	if (caps & 0x20) {
		width = x ? x : 4;
		height = y ? y : 1;
	}
}

/**
 *  What is on the screen, from the registers
 */
struct PSR2Mode {
	uint32_t hTotal, vTotal;  // HTOTAL_EDP and VTOTAL_EDP
	uint32_t transcoder;      // TRANS_DDI_FUNC_CTL_EDP
	uint32_t pixelKHz;
	uint32_t linkKHz;         // link symbol clock
	uint32_t pipeMisc;        // PIPE_MISC_A
	uint32_t chickenPipe;     // CHICKEN_PIPESL_1_A
};

/**
 *  Lines which pass in the given time
 */
static inline uint32_t psr2Lines(uint32_t us, uint32_t pixelKHz, uint32_t hTotal) {
	const uint64_t divisor = 1000 * (((hTotal >> 16) & 0x1FFF) + 1);
	return static_cast<uint32_t>((static_cast<uint64_t>(us) * pixelKHz + divisor - 1) / divisor);
}

/**
 *  Why the mode on the screen cannot be used for PSR2, or nullptr and the wake up lines of PSR2_CTL
 *
 *  @param suWidth   of psr2Granularity()
 *  @param suHeight  likewise
 */
static inline const char *psr2ModeProblem(const PSR2Mode &mode, uint32_t suWidth, uint32_t suHeight, uint32_t &ioLines, uint32_t &fastLines) {
	ioLines = fastLines = 0;
	if (!edpUsesPipeA(mode.transcoder))
		return "off: PSR2 needs pipe A";
	// TRANS_DDI_BPC: 0 = 8 bits per color, 2 = 6
	const uint32_t depth = (mode.transcoder >> 20) & 7;
	if (depth != 0 && depth != 2)
		return "off: PSR2 supports up to 8 bits per color";
	const uint32_t width = (mode.hTotal & 0x1FFF) + 1, height = (mode.vTotal & 0x1FFF) + 1;
	const uint32_t lineTotal = ((mode.hTotal >> 16) & 0x1FFF) + 1, total = ((mode.vTotal >> 16) & 0x1FFF) + 1;
	if (width > 3640 || height > 2304)
		return "off: the resolution is too large for PSR2";
	// Only a height of 4 lines can be selected by the hardware
	if (!suWidth || suHeight != 4 || width % suWidth || height % suHeight)
		return "off: the update areas of the panel do not fit the resolution";
	if (mode.pipeMisc == UINT32_MAX || mode.chickenPipe == UINT32_MAX || mode.linkKHz < 1000 || !mode.pixelKHz ||
		lineTotal <= width || total <= height)
		return "off: the timings are unreadable";
	// The VSC packet has to fit into the horizontal blank, with more than 100 ns to spare
	const uint32_t lanes = ((mode.transcoder >> 1) & 7) + 1;
	const uint64_t blank = 1000000ULL * (lineTotal - width) / mode.pixelKHz;
	const uint64_t packet = (72 / lanes) * 1000 / (mode.linkKHz / 1000);
	if (blank <= packet + 100)
		return "off: the horizontal blank is too short for PSR2";
	const uint32_t io = psr2Lines(PSR2IOWakeUs, mode.pixelKHz, mode.hTotal),
		fast = psr2Lines(PSR2FastWakeUs, mode.pixelKHz, mode.hTotal);
	if (io > 8 || fast > 8)
		return "off: the wake up of PSR2 takes too many lines";
	// The block count of 8 lines has to fit into the vertical blank
	if (total - height < 8)
		return "off: the vertical blank is too short for PSR2";
	// PIPE_MISC_PSR_MASK_VBLANK_VSYNC_INT and _PIPE_REG_WRITE, SKL_PSR_MASK_PLANE_FLIP: a masked change is not sent
	if ((mode.pipeMisc & (3U << 20)) || (mode.chickenPipe & (1U << 11)))
		return "off: changes of the screen are masked from PSR2";
	// The fields hold 5 to 8 lines, i915 does not go below 7
	ioLines = io > 7 ? io : 7;
	fastLines = fast > 7 ? fast : 7;
	return nullptr;
}

/**
 *  EDP_PSR2_CTL which starts PSR2
 *
 *  @param syncLatency  DPCD 0x2009
 *  @param tp23Us       TP2 training time of the wake up
 *  @param ioLines      of psr2ModeProblem(), 5 to 8
 *  @param fastLines    likewise
 */
static inline uint32_t psr2Control(uint32_t idleFrames, uint8_t syncLatency, uint32_t tp23Us, uint32_t ioLines, uint32_t fastLines) {
	uint32_t before = (syncLatency & 0xFU) + 1;
	if (before < 2)
		before = 2;
	else if (before > 15)
		before = 15;
	const uint32_t time = tp23Us <= 50 ? 3 : tp23Us <= 100 ? 1 : tp23Us <= 500 ? 0 : 2;
	uint32_t value = PSR2ControlEnable;
	value |= 1U << 30;                       // selective update tracking by the hardware
	value |= idleFrames & 0xF;
	value |= before << 4;                    // frames before a selective update
	value |= time << 8;
	value |= ((8 - ioLines) & 3) << 13;
	value |= ((8 - fastLines) & 3) << 11;
	return value;
}

/**
 *  The panel failed to lock to the link after a wake up, DPCD 0x200B
 */
static inline bool psr2AlpmError(uint8_t alpmStatus) {
	return alpmStatus & 1;
}

#endif /* kern_igfx_psr_hpp */
