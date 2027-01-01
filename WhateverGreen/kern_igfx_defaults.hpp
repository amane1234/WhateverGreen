//
//  kern_igfx_defaults.hpp
//  WhateverGreen
//
//  What a build turns on by itself. This is the only source file in which the branches differ:
//  everything is false on master and experimental, and true on Personal-(UHD-620).
//

#ifndef kern_igfx_defaults_hpp
#define kern_igfx_defaults_hpp

struct BranchDefaults {
	// The power options Linux i915 has on (IGFX::LinuxPowerOptions). The -igfxno* switches turn them off one by one
	static constexpr bool LinuxPower = false;
	// The display off and on after hibernation on Skylake and newer, as with -igfxs4cycle. -igfxnos4fix turns it off
	static constexpr bool HibernateDisplayCycle = false;
	// Taking the display over from the firmware after hibernation, as with -igfxs4handoff. -igfxnos4handoff turns it off
	static constexpr bool HibernateDisplayHandoff = false;
	// -igfxdrrs without asking the VBT of the firmware
	static constexpr bool DRRSWithoutVBT = false;
};

#endif /* kern_igfx_defaults_hpp */
