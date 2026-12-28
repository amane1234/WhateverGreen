//
//  kern_igfx_wa.hpp
//  WhateverGreen
//
//  The register bits Linux i915 6.6 programs on Coffee and Comet Lake around hardware defects.
//

#ifndef kern_igfx_wa_hpp
#define kern_igfx_wa_hpp

#include <stdint.h>

struct I915Workaround {
	uint32_t reg, mask, value;
	// A masked register takes the bits to change in the upper half of the write
	bool masked;
	// A policy of i915 rather than a defect, never written
	bool reportOnly;

	constexpr bool present(uint32_t read) const { return (read & mask) == value; }
	constexpr uint32_t fixed(uint32_t read) const { return masked ? mask << 16 | value : (read & ~mask) | value; }
};

static constexpr I915Workaround i915Workarounds[] {
	// cfl_ctx_workarounds_init(), saved with each context
	{0x7014, 0x2100, 0x2100, true, false},  // COMMON_SLICE_CHICKEN2: compressed PBE hash, no SBE replay buffer optimisation
	{0xE194, 0x0114, 0x0114, true, false},  // HALF_SLICE_CHICKEN7: compressed sampler hash, YV12, GPGPU preemption
	{0xE4F0, 0x8100, 0x8100, true, false},  // ROW_CHICKEN: flow control, no partial instruction shootdown
	{0x7004, 0x0042, 0x0042, true, false},  // CACHE_MODE_1: no 4x4 STC optimisation, no partial resolve in VC
	{0xE188, 0x0008, 0x0000, true, false},  // HALF_SLICE_CHICKEN5: no CCS TLB prefetch
	{0x7300, 0x8030, 0x8030, true, false},  // HDC_CHICKEN0: non-coherent
	{0xE184, 0x0002, 0x0002, true, false},  // HALF_SLICE_CHICKEN3: no sampler power bypass
	{0xE180, 0x2000, 0x2000, true, false},  // HALF_SLICE_CHICKEN2: ST_PO_DISABLE
	{0xE100, 0x0010, 0x0010, true, false},  // HALF_SLICE_CHICKEN1: no SBE cache dispatch port sharing
	{0x2580, 0x0007, 0x0004, true, true},   // CS_CHICKEN1: preemption levels
	// rcs_engine_wa_init()
	{0x20E0, 0x4000, 0x4000, true, false},  // FF_SLICE_CS_CHICKEN1: per context preemption control
	{0x20D4, 0x0004, 0x0004, true, false},  // CSFE_CHICKEN1: no GPGPU preemption sync switch
	{0xB004, 0x00000080, 0x00000080, false, false}, // GARBCNTL: no GAPS TSV credit
	{0xB11C, 0x00000104, 0x00000004, false, false}, // SCRATCH1: LBS SLA retry timer, no eviction perf fix
	{0xB118, 0x00600000, 0x00200000, false, false}, // L3SQCREG4: flush coherent lines, no non-IA coherent atomics
	{0xB008, 0x00000001, 0x00000000, false, false}, // SCRATCH_LNCF1: no non-IA coherent atomics
	// cfl_gt_workarounds_init()
	{0x4DDC, 0x88000000, 0x88000000, false, false}, // MMCD_MISC_CTRL
	{0x4090, 0x02000000, 0x02000000, false, false}, // GAM_ECOCHK: no HDC invalidation
	{0x940C, 0x00004000, 0x00004000, false, false}, // UCGCTL4: no GAFS unit clock gating
	{0x4AB0, 0x00040000, 0x00040000, false, false}, // GAMT_ECO: in place decompression
	// cfl_init_clock_gating(), display
	{0x42080, 0x00008008, 0x00008008, false, false}, // CHICKEN_PAR1_1: compressed hash, PSR RDWRAP
	{0x46430, 0x00002000, 0x00002000, false, false}, // CHICKEN_DCPR_1: WakeMem
	{0x45000, 0x80008000, 0x80008000, false, false}, // DISP_ARB_CTL: FBC memory wake, no FBC watermark
	{0x43224, 0x00800000, 0x00800000, false, false}, // ILK_DPFC_CHICKEN: nuke on any modification
	{0x9044, 0x40000000, 0x40000000, false, false},  // FBC_LLC_READ_CTRL: fully open
	// Keep last: Cannon Lake PCH and later only, which every Comet Lake has and not every Coffee Lake
	{0xC2020, 0x00002000, 0x00002000, false, false}, // SOUTH_DSPCLK_GATE_D: no PWM CGE gating
};

#endif /* kern_igfx_wa_hpp */
