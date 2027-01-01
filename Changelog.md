 WhateverGreen Changelog
=======================
#### v1.7.1
- Added `-igfxpsr2` / `enable-psr2` (off by default, never run on a panel with PSR2): PSR2 where the panel has Y coordinates and ALPM and the mode allows it, else PSR1. It stays on across page flips and cursor moves, is left for vertical blank waits, gamma, backlight, clock, mode and power changes and DC5/DC6, and every minute to read the errors of the panel. PSR1 and PSR2 are now also left before an AUX read of Apple's driver. The reason for not using PSR2 is published as `weg-psr2-status`
- Added `-igfxpsr` / `enable-psr` (off by default, not tested on hardware: no PSR panel was available): PSR1 on the internal eDP panel of Kaby, Coffee and Comet Lake laptops with the KBL or CFL framebuffer, entered after 200 ms without a change of the screen, with the panel timing from the VBT. It is not used together with DRRS, DRRS is used if the panel has no PSR, and it stays off until the next boot after an error. The state is published as `weg-psr-status` on the IGPU
- `igfxfw=1` and `3`: fixed a kernel panic when the GPU idle timer fired while GuC was not loaded, after a wake or a reset of the whole GPU (not tested on hardware)
- `igfxrpsc=7`: when the temperature cannot be read while the GPU is parked, the clock goes back to Apple's driver (not tested on hardware)
- Added `-igfxhuc` / `enable-huc` (off by default; authentication seen after sleep on one Comet Lake laptop, the H.264 encode bitrates did not change): with `igfxfw=1` the Intel HuC firmware 2.00.1810 (linux-firmware, `Manual/LICENSE.i915`) is loaded before GuC and authenticated through it, on the KBL accelerator of macOS 15.8.2
- Added `-igfxs4handoff` (`enable-hibernate-display-handoff`, CFL and KBL framebuffer, on by default with the CFL one and only when given with the KBL one, which is not tested on hardware; `-igfxnos4handoff` or `disable-hibernate-display-handoff` turns it off) to turn off the display the firmware has lit before the first modeset after a wake from hibernation, as Apple's driver does at boot, so that the panel does not have to be turned off and on afterwards. The cycle of `-igfxs4cycle` still runs if the registers do not show success. Works on a Comet Lake laptop with macOS 15.8.2
- `-igfxblt` uses the hooks of `-igfxblr` when the Coffee Lake framebuffer calls `WriteRegister32` for the backlight, as that of macOS 15.8.2 does. It changed nothing there before, and the panel stayed dark on a laptop that needs the fix (the fallback is not tested on hardware)
- The workaround for rare force wake timeout panics is on for Comet Lake (CPU models 165 and 166) too, as proposed by magnaprog in upstream pull request 131. `-igfxnofwwa` / `disable-force-wake-workaround` turns it off on every generation and leaves the wake to Apple's driver (not tested on hardware)
- Removed `-igfxvblboost`, `-igfxfreqprofile`, `-igfxrc6fix` / `enable-rc6-fix` (it only reported) and the GuC snapshots that Debug builds with `igfxfw=1` wrote to `/var/log/weg-guc.txt` every 10 s, waking the GPU. The log says so when one of the boot-args is still given
- The power management sources are split by feature, and `kern_igfx_defaults.hpp` is the only source file in which the experimental and the Personal branch differ. No change in behaviour intended (not booted). This branch gains `-igfxdrrsbat` / `drrs-battery-only`, `igfxhswpf=1` and the `enable-*` properties of what is on by default; `-igfxdrrs` still does not ask the VBT
- Fixed the dynamic display clock (`igfxpwr=4`) staying too low with `-igfxnos4fix` for an external display that is connected while the panel is on: that option turns off the display cycle after hibernation only now (not tested on hardware)
- macOS 14.8.10: `igfxpwr=524288` and `4194304` see the pcode requests of Apple's driver, so that theirs no longer mix with them (not booted)
- `igfxrpsc=7`: page flips program the thresholds of the high power zone into the GPU at the next step or within 100 ms, as in i915, instead of only changing the zone in WhateverGreen (not tested on hardware)
- `igfxrpsc=7` with `igfxfw=1`: when GuC cannot be used, the interrupt mask is the one of the host scheduler (not tested on hardware)
- macOS 14.8.10: `igfxdpst`, `-igfxdither6`, `-igfxdrrs`, the DC state and SAGV options and `-igfxblr` see the register writes again that the CFL framebuffer inlined into its controller. Compared statically with that build only, not booted.
- Fixed `igfxfw=1` hanging the GPU on macOS 10.15 to 14 and 26: Apple's reference scheduler was selected there without the GuC patches. 10.15 to 12 use the host scheduler now (not tested on those versions)
- `igfxfw=1` on macOS 13.7.7, 14.8.10 and 26.7.5 too. Their accelerator drivers were compared with 15.8.2, any other build keeps the host scheduler. Not booted on those versions, a hang or panic is possible
- `-igfxfbctimerguard` on macOS 13.7.7, 14.8.10 and 26.7.5 too (the controller of 14.8.10 has other offsets). Compared with 15.8.2 in the CFL framebuffer drivers, not booted on those versions.
- Fixed `-igfxpmlifecycle` waiting for a CDCLK read that Apple's driver never makes through the hooked function, so that WhateverGreen never got back to the registers and its other register patches stopped (not tested on hardware)
- `-igfxpmlifecycle` and its FBC supervision on macOS 13.7.7, 14.8.10 and 26.7.5 too, and the display clock patch of `igfxpwr=4` / `igfxcdclk` on 14.8.10 too. Compared with 15.8.2 in the CFL framebuffer drivers, not booted on those versions
- Added `-igfxdither6` / `enable-dither-6bpc` (off by default, not tested on hardware): an internal panel with 6 bits per color is dithered to 6 bpc as Linux i915 does, instead of the 8 bpc of Apple's framebuffer
- `igfxrpsc=7`: work that arrives while the GPU is being parked no longer waits for the next submission, the first request after a pause is no longer the minimum, a request of Apple's driver that overwrites a newer one is replaced, and a CPU near its temperature limit keeps the middle ceiling instead of returning the clock to Apple (not tested on hardware)
- `igfxfw=1`: the replay after a GPU hang no longer submits an older ring tail after a newer one (not tested on hardware)
- The two boosts of `igfxrpsc=7` on macOS 13, 14 and 26 too. The structure offsets and the accelerator register pointer were compared with 15.8.2 in the drivers of 13.7.7, 14.8.10 and 26.7.5. Not booted on those versions. A wrong offset panics
- With `igfxfw=1` and `igfxrpsc=7` GuC is now notified every 100 ms instead of 40 while the interrupts drive the clock, and a submission starts the clock at once. The power saving is not measured
- Added `sysctl debug.weg_gt_min_mhz`, `weg_gt_max_mhz` and `weg_gt_act_mhz` with `igfxrpsc=6` or `7`, as Linux's `gt_min/max/act_freq_mhz`: a clock floor and cap changed at run time, and the actual clock (`7` only). Not tested on hardware
- `igfxfw=1` now also works on macOS 15.8.2 (24H232), as an experiment tested on one Comet Lake laptop only: the reference scheduler with GuC 9.39 instead of the host scheduler, with sleep and wake, recovery from a GPU hang (GuC resets the hung engine, the whole GPU if it cannot), and the scheduling policies, sleep messages, idle count and disabled GuC log of Linux i915. The power notification of Apple's driver, on which the GPU clock requests and several power features ride, is sent on the submissions to GuC too. No speed or battery gain has been measured. The GPU is reported idle and busy as under the host scheduler, so that the screen off can reach DC6
- Added `igfxrpsc=7` / `rps-control` 7 (tested on one Comet Lake laptop only): the RPS of Linux i915 4.19, driven by the up, down and down timeout interrupts of the GPU instead of busy samples, with the same maximum frequency on battery as on external power. The thermal ceiling of `6` stays, and `6` takes over if no interrupt arrives. With the two boosts of i915: the ceiling while the CPU waits for work the GPU has not started, and while a page flip waits for the GPU past a vblank (macOS 13, 14, 15 and 26, only 15 booted)
- Added `igfxeu=4` or `6` / `eu-limit` (off by default, experimental, not tested on hardware): render contexts request fewer EUs per subslice than 8
- Added `-igfxflipboost` / `enable-flip-boost` (off by default, needs `igfxrpsc=6`, not tested on hardware): a GPU boost while the next frame of a steady animation is late and the GPU is busy
- Debug builds observe without `igfxpwr=1`; `-igfxnodiag` / `disable-power-diagnose` turns it off, e.g. to measure power. Release builds are unchanged
- Added `Tools/weg-options.sh`, which asks for the wanted features and prints the boot-args or DeviceProperties for them, and explains existing boot-args; it changes nothing
- `igfxrpsc=6` favours page flips as Linux i915 does (`-igfxnointeractive` / `disable-rps-interactive` turns it off), samples every 10 to 16 ms instead of 20, doubles its steps in every zone as Linux 5.10 and later, and leaves the zone alone while the frequency stays (not tested on hardware)
- Added `igfxdpst=1` to `4` / `dpst-level` (off by default, Kaby, Coffee and Comet Lake, not tested on hardware): a content adaptive backlight as Intel DPST. `1` only measures how much the backlight could be reduced, `2` to `4` reduce it by up to 10, 20 or 30%, also together with `-igfxblr` and `-igfxbls` (not with `-igfxblt`)
- `igfxpwr=4` / `enable-dynamic-cdclk` is now a dynamic display clock of WhateverGreen's own, because Apple's works with the panel controllers of Macs only; `-igfxnocdclk` / `disable-dynamic-cdclk` turns it off (on by default except with Apple firmware, Kaby, Coffee and Comet Lake, not tested on hardware): the slowest display clock that can feed the displays, chosen at every modeset as in Linux i915, 675 MHz with an external display
- Added `igfxcdclk=337`, `450` or `540` / `cdclk-freq` (off by default, Kaby, Coffee and Comet Lake, `337` tested on the panel of one laptop): a fixed display clock below the 675 MHz of Apple's driver, with the modes limited to what it can feed
- Added six more defaults of Linux i915, on by default for Kaby, Coffee and Comet Lake (not tested on hardware): isochronous priority control with equal memory channels (`igfxpwr=131072`, `-igfxnoipc`), the RC6 timers (`262144`, `-igfxnorc6cfg`), the ring frequency table of the pcode (`524288`, `-igfxnoring`), the video frequency and RP idle hysteresis (`1048576`, `-igfxnorpscfg`), the GPGPU TLB share (`2097152`, `-igfxnotlb`), and for `igfxrpsc=6` the efficient frequency of the pcode instead of 300 MHz (`4194304`, `-igfxnorpe`)
- Fixed `-igfxblt` crashing or looping when an inlined `hwSetBacklight()` is longer than 127 bytes after the patch, misaligning the stack for the call, and patching only some of the functions when one of them is not recognised (dark panel on Kaby Lake)
- Fixed `-igfxblr` and `-igfxblt` turning the backlight PWM on with a frequency or control value of 0; an unreadable PWM frequency no longer fixes the fallback value until the next boot
- Fixed `-igfxdvmt` patching the driver with a DVMT of 0 bytes on platforms other than Ice Lake, and `-igfxcdc` programming the Ice Lake display clock on them; both are ignored there now
- Fixed `-igfxhdmidivs` preferring an odd divider although an even one fits, unlike i915
- `-igfxmlr` uses the highest link rate that panel and driver both support when the driver does not know the panel's maximum, no longer mixes up two displays whose DPCD is read at the same time, and does not crash when a function is missing on Ice Lake
- Fixed crashes of `-igfxlspcon` when the framebuffer functions it needs are missing, and its use of the display path of an earlier connection
- Fixed connector patches on Comet Lake with a Kaby Lake framebuffer writing to the wrong offsets
- `framebuffer-patchN-count` accepts 4 bytes like the other properties (it was ignored unless it had 8); patches for another framebuffer id apply even if the current id is not in the table
- `framebuffer-conN-alldata` accepts the 24 byte connectors of Ice Lake the manual describes
- Fixed a possible deadlock of `-igfxdrrs` when the cursor moves from an interrupt
- NVIDIA: fixed the hooks of the Apple and the Web driver overwriting each other when both are loaded, and a FIFO channel being prepared again instead of closed after a failed submission
- AMD: fixed an endless loop with a damaged VBIOS record or a `connector-priority` of 250 bytes or more, an invalid `connectors` override changing the number of connectors, and display paths with an external encoder being read at the wrong offset
- `igfxrpsc=6` treats a resume at the lowest frequency as low power again, as i915 does; it kept the high power zone and raised the frequency too early
- `-igfxdrrs` counts screen and cursor updates of the internal panel only, so an active external display no longer keeps the panel at the full rate
- `igfxrpsc` values above 6 are ignored with a message; they silently worked as `2` (always the maximum frequency)
- `-igfxdmc` logs a missing firmware file once instead of every 30 seconds
- `build-experimental.sh` clones this branch when it runs outside a checkout; the `experimental` branch no longer exists
- Fixed coarse power gating and SAGV not being set again after a sleep without `-igfxpmlifecycle`
- SAGV is turned off before the framebuffer enables a pipe instead of up to a second later; a pcode error other than an unknown command is retried instead of giving SAGV up until the next boot
- Fixed requests of WhateverGreen and of Apple's driver mixing in the pcode mailbox
- Fixed `-igfxdmc` giving up after three successful loads; it also waits while the display power well is off
- Fixed a modeset soon after a wake cancelling the FBC restart of `-igfxpmlifecycle` or delaying the check of the new mode
- `igfxrpsc=5` and `6` work on desktops, which have no battery to report the power source
- Added `-igfxdrrs` / `enable-drrs` (off by default, Kaby, Coffee and Comet Lake): lower the internal panel's refresh rate while the screen is still, as i915 seamless DRRS does (tested on one MacBookPro16,3)
- FBC supervision no longer requires ILK_DPFC_CHICKEN bit 8 (i915 sets it on Skylake and Broxton only), so it does not restart FBC when Apple's driver leaves it clear
- `build-experimental.sh` builds the branch that is checked out (`--branch` selects another one), and `--lilu` replaces an SDK of another version
- Added `igfxpwr=32768` and `igfxpwr=65536`, on by default for Kaby, Coffee and Comet Lake: set the two bits i915 sets as WaEnableChickenDCPR (0x46430 bit 13) and WAC6entrylatency (0x9044 bit 30) when they are clear, again after a wake or GT reset. `-igfxnodcprwa` (`disable-chicken-dcpr-workaround`) and `-igfxnorc6wa` (`disable-rc6-entry-latency-workaround`) turn them off. Debug builds publish `weg-wa-chicken-dcpr` and `weg-wa-rc6-entry-latency`
- Documented that DC6 needs a deep package C-state: an unused PCIe device (Realtek RTS525A card reader on a MacBookPro16,3) kept the package in C3 and DC5 never became DC6
- Debug builds with `igfxpwr=1` publish the display power well registers (`weg-pwr-well`, `weg-pwr-well-raw`, `weg-pwr-well-dc-allowed`)
- `-igfxdmc` also sets DC_STATE_DEBUG (MASK_CORES | MASK_MEMORY_UP) once per wake when the DMC firmware is already there; Debug builds publish it as `weg-dc-state-debug`
- Debug builds with `igfxpwr=1` publish `weg-dc6-mailbox-writes` and `weg-pcode-commands`: the pcode mailbox commands the framebuffer writes (nothing is changed)
- Debug builds with `igfxpwr=1` publish `weg-dc-apple-writes`: how often the framebuffer wrote each DC_STATE_EN request (nothing is changed)
- Added `-igfxdmc` / `enable-dmc-load` (off by default, Kaby, Coffee and Comet Lake): load the DMC firmware (`kbl_dmc_ver1_04.bin`, from a file, `dmc-firmware-path` to change it) when the display engine shows none, as i915 intel_dmc.c does
- Debug builds with `igfxpwr=1` read DC_STATE_EN, the DMC DC3->DC5 / DC5->DC6 counters, DMC_HTP_SKL and DMC_SSP_BASE themselves and publish `weg-dc-state-en`, `weg-dc3-dc5-count`, `weg-dc5-dc6-count`, `weg-dmc-htp` and `weg-dmc-ssp-base`; the first three samples after a wake are hidden
- Added `igfxpwr=16384` to keep managing SAGV even when the framebuffer writes the SAGV control itself (off by default)
- Added `igfxpwr=8192`, on by default for Kaby, Coffee and Comet Lake: SAGV as in i915 (enabled while at most one non-interlaced pipe is active and the watermark levels Apple's driver programmed tolerate the 30 us SAGV block time, through the pcode mailbox); `-igfxnosagv` turns it off
- Added `igfxpwr=2048` (log what the framebuffer writes to the SAGV control of the pcode mailbox; changes nothing) and `igfxpwr=4096` (log the eDP lanes, link rate, the share of the link the mode uses and the lowest link i915 would pick; changes nothing)
- Added the `dpcd-max-lane-count` IGPU property (1, 2 or 4) to `-igfxmlr`: it lowers the lane count the panel reports, never raises it
- Added the `dc6config` IGPU property (4 bytes of Data) for the `dc6config` boot-arg that Apple's Intel framebuffer reads (default 3); the boot-arg wins
- On/off IGPU properties of igfx (`enable-*`, `disable-*` and the new named ones) are now read as a value: 0 is off and any non-zero value is on (an empty Data still counts as on). Numeric ones (`igfxpwr`, `igfxfbc`) need Data of exactly 4 bytes
- `-igfxdynfbc`, `-igfxfbctimerguard` and `-igfxpmlifecycle` have the IGPU properties `enable-dynamic-fbc`, `enable-fbc-timer-guard` and `enable-pm-lifecycle`
- Every `igfxpwr` bit that is off by default has a named IGPU property (`enable-dynamic-cdclk`, `enable-epp-boost`, `disable-psr`, `limit-dc5`, `disable-dc-states`, `disable-forced-complete-modeset`, `report-psr`, `report-sagv`, `report-edp-link`, `force-sagv-management`, and the Debug-only `enable-power-diagnose` and `enable-dynamic-fbc-observation`)
- `igfxpwr` and `igfxfbc` can also be set with IGPU device properties of the same name (the boot-arg wins); `disable-fbc`, `disable-power-gating` and `disable-sagv` are the property forms of `-igfxnofbc`, `-igfxnopg` and `-igfxnosagv`
- FBC (`igfxpwr=2`), coarse power gating (`igfxpwr=1024`) and SAGV (`igfxpwr=8192`) are always on for Kaby, Coffee and Comet Lake, as in Linux i915, independent of `igfxpwr`; `-igfxnofbc`, `-igfxnopg` and `-igfxnosagv` turn them off (they win over `igfxpwr` and `igfxfbc`). PSR, DC states and RC6 stay untouched
- Fixed `igfxpwr=1024` writing `GEN9_PG_ENABLE` at 0xA218 instead of 0xA210 and using an idle hysteresis of 25 instead of the 250 i915 uses on Gen9; it no longer skips GT3/GT4 (i915 skips only Skylake GT3/GT4)
- Added `igfxfbc=1` (force FBC) and `igfxfbc=2` (force FBC and dynamic FBC): the platform flags are set and the compressed buffer is reserved, and the DVMT budget, the dynamic FBC prerequisite checks and the FBC supervision veto no longer switch FBC off (they only log). Experimental; see `Manual/IntelPowerExperiments.md`
- Added `igfxpwr=512` (report whether the framebuffer ever enables PSR; changes nothing) and `igfxpwr=1024` (coarse render/media power gating on top of Apple's RC6, GT1/GT2 host-driver only). Experimental; see `Manual/IntelPowerExperiments.md`
- Release builds no longer publish any `weg-*` IORegistry property (including the boot-time confirmation properties) or print informational igfx messages (hibernate display cycle, GT floor requests, FBC turned off, FBC timer guard installed); these are Debug-only, and failures are still logged
- Fixed the backlight smoother fading the backlight off asynchronously during display/system sleep and raising it to `backlight-smoother-lowerbound` instead of turning it off
- Fixed `-igfxmlr` overwriting a valid maximum link rate with 0 on panels older than eDP 1.4 (division by zero it is meant to prevent)
- Fixed `-igfxmlr` modifying the DPCD buffer after a failed AUX read
- Fixed `-igfxdvmt` patching a DVMT of 0 MB for reserved GMS values, matching shr/or instructions, and patching with mismatching registers or lengths
- Fixed `-igfxcdc` calling unresolved functions when only the probe function could be routed
- Fixed RPS control requesting the lowest GPU frequency while RP0 could not be read
- Fixed `igfxrpsc=1` pinning the GPU at its maximum frequency after S3/S4 sleep: the patch now boosts only under sustained load and otherwise keeps the driver's frequency (`igfxrpsc=2` restores the old always-maximum behaviour)
- Added `igfxgtfloor=MHz` (`gt-floor-freq`) to lower the minimum GPU frequency AGPM sets with Apple GuC (`igfxfw=2`), e.g. back from 500 MHz to the hardware minimum
- Added `-igfxrc6fix` (`enable-rc6-fix`) to restore the RC6 configuration when it is lost after S3/S4 sleep and to report a stuck RC6 residency (e.g. a leaked forcewake reference)
- Fixed framebuffer patches reading and writing past the framebuffer region and leaking skipped patch data
- Fixed the backlight smoother racing the framebuffer: requests are now taken and finished under a lock, a fade stops as soon as the panel PWM is switched off, and stale steps are never written over a newer request
- Fixed the backlight smoother dropping a request or fading from full brightness when the PWM register reads back as all ones (display engine still powered down); the target is now written directly
- Fixed the alternative backlight fixes and register fixes accepting all-ones register reads as the firmware PWM frequency/control, and duty cycles above the frequency
- RPS control reads the fused RP limits once and caches them; `igfxrpsc=1` now boosts only when submissions stay close together for a full sampling window
- RC6 events are queued instead of overwriting each other, RC6 restores re-check the live configuration and the force-wake ACK before every write, and the monitor shuts down cleanly
- Force wake no longer panics after an ACK timeout: the request falls back to Apple's routine; the fallback bit is shared safely between contexts and polling backs off without sleeping
- Added experimental `igfxpwr=MASK` for KBL/CFL/CML: `1` publishes RC6 residency and the display registers (PSR, DC states, FBC, CDCLK) the framebuffer reads as `weg-power-*` IGPU properties, `2` requests native FBC and reserves its compressed buffer (9 MiB where the table has none) after the DVMT check Apple's driver makes, `4` requests native dynamic CDCLK, `8` follows the CPU's HWP EPP for the boost, `16` keeps PSR off, `32` limits DC states to DC5, `64` turns DC5/DC6 off, `128` turns off the forced complete modeset, `256` observes with dynamic FBC left to the native policy (forcing it panicked in testing)
- The hibernate display cycle (`-igfxs4cycle`) is now on by default on Skylake and newer and fixes the black screen after a wake from S4 that also occurs with `hibernatemode 3` (S3 first, S4 after the standby delay); `-igfxnos4fix` turns it off
- Added `-igfxs4cycle` (`enable-hibernate-display-cycle`) to turn the display off and on once after a wake from hibernation (S4) through the display wrangler, for panels that stay black after an S4 restore until the display is cycled; on by default on Skylake and newer (`-igfxnos4fix` turns it off); `igfxs4cycledelay=MS` (`hibernate-display-cycle-delay`) sets the wait after the display powers on (default 1000 ms)
- Added experimental `igfxrpsc=6`: the Linux i915 GT frequency policy (power zones, doubling steps, down timeout, idle park) driven by the same busy samples, capped by the AC/battery and thermal limits of `igfxrpsc=5`; unlike the other modes it can also lower Apple's request
- Added experimental `igfxrpsc=3` (measure GT load from the hardware RP busy counters, using RC6 residency when no ForceWake is held), `igfxrpsc=4` (boost only on measured load) and `igfxrpsc=5` (three-tier boost limited by AC/battery and the core/package thermal margin, optional `-igfxvblboost`). Behaviour-changing options publish only boot-time confirmation properties; runtime properties come only from `igfxpwr=1`/`256` and `igfxrpsc=3`
- `-igfxrc6fix` on the experimental branch only reports the RC_CONTROL value read by Apple's driver, tagged with a reset generation, and no longer writes RC6 registers; the option exists in Debug builds only and Release builds ignore it
- `igfxrpsc=3/4/5` sample the GT counters right before a native ForceWake release while that hold is acknowledged, and only such a recent sample can raise the frequency; `-igfxfreqprofile` (with observation) builds a 50 MHz histogram from Apple's own RPSTAT1 reads
- `-igfxdynfbc` (with `igfxpwr=2`) also requests native dynamic FBC when the FBC memory check passes; `-igfxfbctimerguard` skips FBC timer arming without a timer object on the 24H232 CFL framebuffer and guards the native timer callback
- `-igfxpmlifecycle` (24H232 CFL) tracks controller power transitions (MMIO injectors such as `-igfxblr` and the PSR/DC policies stay active during them), holds WhateverGreen's register access until a native CDCLK read after power-up (a message is logged if none arrives within 10 s) and arms dynamic FBC only for a validated internal-panel surface
- An empty FBC reservation takes the largest whole MiB the memory check allows (at most 40 MiB, at least 9 MiB and the boot console), so scaled desktops fit
- With `-igfxpmlifecycle` Apple's FBC is checked after every ready generation and modeset against the Gen9 rules of Linux `intel_fbc.c` (surface format, tiling, rotation, stride and size, compressed buffer size and base, stolen memory end and overlap, scanout GTT mapping, workaround bits); a failed check turns FBC off and logs the reason until a check passes, and every wake (S3 and S4) re-initialises the compression state with a verified disable
- Release builds compile out the observation and measurement options (`igfxpwr` bits 1 and 256, `igfxrpsc=3`, `-igfxfreqprofile`, the `-igfxrc6fix` report, lifecycle and FBC wake diagnostics), which stay in Debug builds; with observation the FBC registers are read 3 s and 30 s after each wake (`weg-fbc-wake-*`, read only)
- `-igfxbls` schedules fade steps with a timer instead of sleeping on the workloop and coalesces identical pending requests. See `Manual/IntelPowerExperiments.md`
- Unknown `igfxpwr` bits and `igfxrpsc=3..6` on unsupported CPUs are now reported in the log instead of being ignored silently
- AC/battery notifications invalidate the `igfxrpsc=5/6` policy only when the AC state really changes
- Added support for routing IOReg getProperty in other kexts

#### v1.7.0
- Added constants for macOS 26 support

#### v1.6.9
- Added Alder Lake/Raptor Lake/Arrow Lake CPU detection

#### v1.6.8
- Fixed loading on macOS 10.10 and older due to a MacKernelSDK regression

#### v1.6.7
- Added constants for macOS 15 support
- Fixed short-circuit evaluation from brightness bound overrides, thanks @damiponce and Gwy

#### v1.6.6
- Extended the Backlight Registers Alternative Fix (BLT) submodule to support both KBL and CFL platforms. (by @0xFireWolf)
- Revised the Backlight Registers Fix (BLR) submodule to make it compatible with the Backlight Smoother (BLS) on KBL platforms. (by @0xFireWolf)

#### v1.6.5
- Added constants for macOS 14 support
- Added a new boot argument `-igfxblt` to revert the optimizations done by the compiler in backlight related functions, fixing the 3-minute dark screen issue and making Backlight Smoother (BLS) work on mobile Coffee Lake platforms running macOS 13.4 or later. (by @0xFireWolf)

#### v1.6.4
- Fixed Radeon RX 5500 XT identification regression

#### v1.6.3
- Added various GPU identifiers from different Macs
- Added `disable-telemetry-load` to disable iGPU telemetry loading that may cause a freeze during startup on certain laptops such as Chromebooks.

#### v1.6.2
- Added W7170M/S7100X ID

#### v1.6.1 
- Improved Skylake graphics spoofing support by removing profile 2 from VTSupportedProfileArray on macOS 13+, thanks @abenraj and @dhinakg

#### v1.6.0
- Added constants required for macOS 13 update
- Added Skylake graphics spoofing support on macOS 13+ by @dhinakg
- Modified brightness change requests to replace previous requests instead of queuing

#### v1.5.9
- Add AMD prefix for all Radeon cards to follow latest Apple naming scheme

#### v1.5.8
- Inverted logic for GVA support, which is now disabled by default and can be enabled by `enable-gva-support`.

#### v1.5.7
- Fixed maximum backlight level on Ice Lake IGPUs

#### v1.5.6
- Fixed deprecated code in unfairgva

#### v1.5.5
- Changed the default delay of optimizing display data buffer allocations from 0 to 1 second to fix the issue that both internal and external displays flicker on some Ice Lake-based laptops. (Thanks @m0d16l14n1)
- Disabled the black screen fix on Ice Lake platforms as it is only applicable to SKL/KBL/CFL/CML platforms.
- Disabled the force complete modeset submodule on Ice Lake platforms as HDMI/DVI connections are not supported by the driver.
- Added AMD Radeon RX 5000 series PWM backlight control support. (Thanks to @kingo132)

#### v1.5.4
- Added the fix for the short period garbled screen after the system boots on Ice Lake platforms. (by @0xFireWolf, also thanks @m0d16l14n1 and @kingo132)

#### v1.5.3
- Added `no-gfx-spoof` to avoid forcing `device-id` values from PCI I/O.
- Added the backlight smoother submodule that makes brightness transitions smoother on Intel IVB+ platforms. (by @0xFireWolf)
- MMIO Register Access submodules are now available on Intel IVB+ platforms. (by @0xFireWolf)
- Improved ASUS-made AMD R9 380 GPU identification
- Fixed `applbkl` property with `<00 00 00 00>` value failing to disable backlight patches
- *Note:* This release requires Lilu v1.5.6 or later.

#### v1.5.2
- Added `device-id` spoofing support for AMD graphics

#### v1.5.1
- Added constants required for macOS 12 update
- Added Intel Arrandale graphics support on 10.6 and 10.7 64-bit

#### v1.5.0
- Fixed AMD WX-4170 name for 67E0 device id
- Added NVIDIA driver error logging with `-ngfxdbg`

#### v1.4.9
- Added per-GPU disabling API: inject `disable-gpu` to disable
- Added per-GPU disabling kernel version specification: inject `disable-gpu-min` / `disable-gpu-max` to select kernel version to disable (inclusive range)
- Added IGPU disabling API: inject `disable-gpu` to disable or use `-wegnoigpu` boot argument
- Optimised Rocket Lake startup as IGPU is unsupported

#### v1.4.8
- Fixed debug messages from cursor manipulation with NVIDIA GPUs on macOS 11

#### v1.4.7
- Implemented `unfairgva` device property (use `<01 00 00 00>` value for MP5,1 to enable streaming DRM)

#### v1.4.6
- Backlight registers fix replaces the previous Coffee Lake backlight fix and is now available on Intel Ice Lake platforms.
- Boot argument `igfxcflbklt=1` as well as device property `enable-cfl-backlight-fix` are deprecated and replaced by `-igfxblr` and `enable-backlight-registers-fix`.
- Add max pixel clock override through `-igfxmpc` boot argument or `enable-max-pixel-clock-override` and `max-pixel-clock-frequency` device properties
- Moved PNLF samples to OpenCore

#### v1.4.5
- Enabled loading in safe mode (mainly for AGDP fixes)
- Resolved an issue that the maximum link rate fix is not working properly on Intel Comet Lake platforms. (Thanks @CoronaHack)
- Allowed enabling `igfxrpsc` on Comet Lake
- Fixed failed to route IsTypeCOnlySystem warning from Skylake to Ice Lake

#### v1.4.4
- Extended the maximum link rate fix: Now probe the rate from DPCD automatically and support Intel ICL platforms. (by @0xFireWolf)
- Fixed an issue that LSPCON driver causes a page fault if the maximum link rate fix is not enabled. (by @0xFireWolf)

#### v1.4.3
- Added CFL and CML P630
- Added MacKernelSDK with Xcode 12 compatibility
- Fixed loading on macOS 10.11 and earlier

#### v1.4.2
- Fixed `disable-external-gpu` (`-wegnoegpu`) on some systems
- Disabled RPS control patch by default due to a bug in 10.15.6 IGPU drivers
- Replaced `igfxnorpsc=1` with `igfxrpsc=1` to opt-in RPS control patch
- Support all valid Core Display Clock (CDCLK) frequencies to avoid the kernel panic of "Unsupported CD clock decimal frequency" on Intel ICL platforms. (by @0xFireWolf)
- Fix the kernel panic caused by an incorrectly calculated amount of DVMT pre-allocated memory on Intel ICL platforms. (by @0xFireWolf)

#### v1.4.1
- Added `igfxmetal=1` boot argument (and `enable-metal` property) to enable Metal on offline IGPU
- Fixed applying patches on CometLake IGPUs, thx @apocolipse
- Added constants required for 11.0 update
- Added the use of RPS control for all the command streamers on IGPU (disabled via `igfxnorpsc=1`)
- Add `-igfxvesa` to disable Intel Graphics acceleration.
- Fix black screen on igfx since 10.15.5
- Add workaround for rare force wake timeout panics on Intel KBL and CFL.
- Add Intel Westmere graphics support.

#### v1.4.0
- Added 0x3EA6, 0x8A53, 0x9BC4, 0x9BC5, 0x9BC8 IGPU device-id
- Fixed `framebuffer-conX-alldata` patching regression
- Added `disable-hdmi-patches` device property alias to `-igfxnohdmi`

#### v1.3.9
- Added `igfxdumpdelay` boot argument to delay `-igfxdump` in ms
- Partially fix ICL framebuffer patching
- Add support to injecting `Force_Load_FalconSMUFW` from OpenCore
- Disabled automatic enabling of GVA for Polaris on 10.13 and lower
- Replaced -radnogva argument with radgva=0/1 to force GVA for Polaris
- Added `wegtree=1` boot argument (`rebuild-device-tree` property) to force device renaming on Apple FW

#### v1.3.8
- Added `igfxfw=2` boot argument and `igfxfw` IGPU property to load Apple GuC firmware
- Added `igfxpavp=1` boot argument (and `igfxpavp` property) to force enable PAVP output
- Added `igfxfcms=1` boot argument (and `complete-modeset` property) on Skylake and Apple
- Improved performance with Lilu 1.4.3 APIs
- Added `-igfxfbdbg` boot argument to debug IGPU framebuffer (debug builds only)
- Added `igfxagdc=0` boot argument and `disable-agdc` IGPU property to disable AGDC
- Added `igfxonln=1` boot argument and `force-online` IGPU property force online status for all displays
- Added `igfxonlnfbs=MASK` boot argument and `force-online-framebuffers` IGPU property to override display status

#### v1.3.7
- Improved the maximum link rate fix: Now correct the value read from extended DPCD as well. (by @0xFireWolf)
- Improved firmware loading handling on 10.15.4 (may fix booting issues on KBL+)
- Improved support for Comet Lake IGPUs (thx @stormbirds)

#### v1.3.6
- Enabled CoreLSKD streaming patches by default for AMD hardware DRM on Ivy Bridge
- Repurposed 64 bit for FP 2.x streaming hardware accelerated streaming patches (can be used as `shikigva=80`)
- Fixed accelerator name update logic for X4xxx kexts
- Fixed Verde IOGVACodec injection to make hardware video decoder work
- Enable software TV+ decoding on all CPUs without IGPU (`shikigva=256`)
- Added HEVC capabilities to AMD6 decoders for all GPUs (disabled by `-radnogva` or `disable-gva-support`)
- Added HW decoder device-id spoofing via `-radcodec` boot-arg, by @osy86

#### v1.3.5
- Added Lilu 1.4.0 support, which is now the minimum supported version
- Dropped legacy boot arguments (`-shikigva`, `-shikifps`)
- Fixed handling `agdpmod` GPU property (in IGPUs and in conjunction with boot-arg)
- Added `-wegtree` boot argument to force device renaming
- Fixed FairPlay DRM playback patches on 10.15
- Added `shikigva` and `shiki-id` aliases in IORegistry
- Added `applbkl` aliases to IORegistry (data, 32-bit)
- Added `applbkl-name` and `applbkl-data` IORegistry data keys to provide custom backlight data
- Fixed applying CoreFP patches on Apple firmware, when they are not needed
- Added `shikigva=16` (repurposed) property to use AMD hardware DRM decoder in select apps
- Added `shikigva=128` (repurposed) property to use hardware decoder for FairPlay 1.0 (can be used as `shikigva=144`)
- Do not disable DRM patches when `shikigva` is used even on Apple hardware for MacPro5,1 support

#### v1.3.4
- Added support for disabled AppleGraphicsDevicePolicy in AMD drivers on 10.15.1
- Added basic support for `-radcfg` and `-radgl` on AMD Navi GPUs

#### v1.3.3
- Rework backlight panel info injection to fix Mac issues

#### v1.3.2
- Added more GPUs for detection
- Enable IGPU graphics kernel panic workaround on 10.14.4+ on SKL

#### v1.3.1
- Fixed an issue that LSPCON driver fails to set the mode after the adapter power is off, i.e. sleep/wake up cycle.
- Unified release archive names
- Enforce complete IGPU modeset on Kaby Lake and newer (overridable by igfxfcmsfbs bootarg or
complete-modeset-framebuffers device property)
- Disable VRAM testing on AMD GPUs on 10.14.4+ (based on vladie's patch)

#### v1.3.0
- Fixed custom connector support for Radeon GPUs, thx @lwfitzgerald
- Added `disable-gfx-submit` property to back `ngfxsubmit=0` boot argument
- Added GuC firmware loading patch for latest SKL+ drivers
- Allow loading on 10.15 without `-lilubetaall`
- Disabled NVIDIA performance fix on 10.15, as it now is built-in
- Enable HDMI 2.0 patches on 10.14+ (Use at own risk in case of undiscovered change)
- Added CFL graphics kernel panic workaround on 10.14.4+
- Added infinite loop fix when calculating dividers for Intel HDMI connections on SKL, KBL and CFL platforms.
- Added driver support for onboard LSPCON chips to enable DisplayPort to HDMI 2.0 output on Intel IGPUs (by @0xFireWolf)

#### v1.2.9
- Added AMD Radeon VII to detected list
- Disabled automatic framebuffer usage on Polaris GPUs
- Added `preserve-names` device property to preserve current GPU names
- Added `AppleVPA` patching support, replaces NoVPAJpeg.kext (thx CMMChris and uglyJoe)

#### v.1.2.8
- Added KBL graphics kernel panic workaround on 10.14.4+
- Added IGPU DPCD link incompatible rate patch (thanks @0xFireWolf)

#### v1.2.7
- Added more IGPU device-ids to detected list

#### v1.2.6
- Added `applbkl=0` boot argument to termporarily disable `AppleBacklight` patching code
- Fixed AMD Verde CAIL injection logic
- Fixed breaking backlight on Apple hardware, on laptops with AMD GPUs, and on 10.11 or earlier
- Changed CFL backlight patches to enable by default on CFL drivers only (avoids issues with faux "KBL" 8xxx CPUs)

#### v1.2.5
- Added support for specifying `agpmod` in external GPU properties
- Added fatal error on `agpmod=cfgmap` on 10.14 and newer, which had no effect since 10.13.4
- Added `igfxcflbklt` boot argument and `enable-cfl-backlight-fix` property to fix CFL backlight
- Added max backlight frequency override via  `max-backlight-freq` IGPU property on CFL
- Added `framebuffer-camellia` and `framebuffer-flags` patching
- Added `AppleBacklight` patching code (based on `AppleBacklightFixup` by `hieplpvip`)
- Added NVIDIA HDMI enabling code for firmwares that disable it by default (thanks @Fraxul)
- Enabled CFL backlight patches by default on laptops with CFL graphics
- Fixed SNB IGPU HDMI automatic patching
- Fix multiple AMD GPU support improperly handling configuration properties

#### v1.2.4
- Added platform list dumping to ioreg (at IOService:/IOResources/WhateverGreen), debug build only with -igfxfbdump
- Fixed 10.14.1 IGPU KBL/CFL support without external GPU
- Fixed warning about legacy processors (e.g. Xeon)
- Fixed the support for providing custom names on `Radeon RX` models

#### v1.2.3
- Added `framebuffer-cursormem` IGPU patch support (Haswell specific)
- Added `framebuffer-conX-XXXXXXXX-alldata` IGPU patch support (platform-id specific conX-alldata)
- Changed AGDP patch defaults to vit+pikera patch
- Fixed semantic patches for Coffee Lake when it pretends to be Kaby

#### v1.2.2
- Added `framebuffer-conX-alldata` IGPU patch support
- Fixed automatic frame selection with `-wegnoegpu` boot-arg or `disable-external-gpu` IGPU property (Lilu 1.2.7 or newer)

#### v1.2.1
- Added `-wegnoegpu` boot-arg and `disable-external-gpu` IGPU property to kill external GPU
- Fixed IGPU framebuffer patches (requires Lilu 1.2.6)
- Fixed `-shikioff` not working (note, `-liluuseroff` may be more handy)
- Fixed loading on 10.8 and 10.9
- Fixed device property reading for AMD CAIL overrides
- Recovered GuC loading for internal usage (do NOT use, causes freezes and crashes)
- Disabled HDMI 2.0 by default, use `-cdfon` boot-arg or `enable-hdmi20` IGPU/GFX0 property to enable

#### v1.2.0
- Merged GPU kexts into one (AMD, Intel, NVIDIA) including H/W acceleration (Shiki)
- Added binary and structural Intel framebuffer patches (thx to headkaze)
- Added Intel CFL support
- Fixed certain AMD multimonitor issues
- Enabled 10.14 support by default

#### v1.1.8
- Added more GPU models to automatic detection
- Hardened solved symbol verification to avoid panics with broken kext cache
- Fixed compiling with older Xcode

#### v1.1.7
- Added `-radgl` boot argument to disable Metal support
- Disabled a few more unnecessary patches for 10.13.4

In order to boot with `-radgl` you may need to set the defaults:
```
sudo defaults write /Library/Preferences/com.apple.CoreDisplay useMetal -boolean no
sudo defaults write /Library/Preferences/com.apple.CoreDisplay useIOP -boolean no
```

#### v1.1.6
- Ensure proper GFX0 and HDAU renaming

#### v1.1.5
- Added more GPU models to automatic detection (including new names from 10.13.4)
- Added automatic `CFG_USE_AGDC` disabling to avoid constant issues with 4K display sleep and broken HDMI/DP ports

#### v1.1.4
- Added automatic screen boot artifact correction (`-radlogo` is no longer necessary and is removed)
- Added automatic `CFG_FB_LIMIT` correction to avoid issues on several Polaris GPUs on 10.13

#### v1.1.3
- Added more GPU models to automatic detection
- Added `-rad4200` option to fix freezes and possibly improve the performance of Radeon Pro 560 on 10.13

#### v1.1.2
- Enabled the kext in installer and recovery by default
- Improved controller start debugging

#### v1.1.1
- Added more GPU models to automatic detection
- Rename GPU name to GFX0 only if it does not start with GFX prefix
- Added `-radnoaudio` boot argument to avoid DP/HDMI audio autoenabling
- Added `no-audio-autofix` gpu controller property to avoid DP/HDMI audio autoenabling

#### v1.1.0
- Requires Lilu 1.2.0 or newer
- Added more GPU models to automatic detection
- Fixed GPU controller name to GFX0 if not already changed
- Fixed HDMI audio initialising even when the kext is disabled

#### v1.0.4
- Added more GPU models to automatic detection
- Initial Vega series support
- Fixed minor issues in HDMI audio enabling code

#### v1.0.3
- Fixed `radpg` bit mask working incorrectly
- Added manual tuning of `aty_config`, `aty_properties`, and `cail_properties` via ACPI
- Changed HDMI audio layout-id to match HDEF layout-id if available

#### v1.0.2
- Added more GPU models to automatic detection
- Added basic automatic HDMI audio correction
- Fixed WhateverName os version requirements
- Disabled connector ordering by default (use `connector-priority` if needed)
- Changed `connector-priority` default type importance
- Added version info for easier debugging

#### v1.0.1
- Added more GPU models to automatic detection
- Disabled DVI transmitter changes by default (use `-raddvi` boot-arg)
- Added IOAccelDeviceGetName correction
- Added libWhateverName.dylib with an app for GPU GL/Compute/Metal engine name correction

#### v1.0.0
- Initial release
