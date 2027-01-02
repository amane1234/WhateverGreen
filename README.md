WhateverGreen
=============

[![Build Status](https://github.com/amane1234/WhateverGreen/actions/workflows/main.yml/badge.svg?branch=master)](https://github.com/amane1234/WhateverGreen/actions)

[Lilu](https://github.com/acidanthera/Lilu) plugin providing patches to select GPUs on macOS. Requires Lilu 1.5.6 or newer.

This is a fork of [acidanthera/WhateverGreen](https://github.com/acidanthera/WhateverGreen) with experimental power management options for Intel Kaby Lake, Coffee Lake and Comet Lake graphics. **Every option the fork adds is off by default.**

> **Experimental.** The added options can corrupt the display, leave the screen black or panic the kernel. Keep a bootable copy of your EFI and add one option per boot.

#### Features

- Fixes boot to black screen on AMD and NVIDIA
- Fixes sleep wake to black screen on AMD
- Fixes boot screen distortion in certain cases
- Fixes transmitter/encoder in autodetected connectors for multimonitor support (`-raddvi`)
- Fixes HD 7730/7750/7770/R7 250/R7 250X initialisation (`radpg=15`)
- Allows tuning of aty_config, aty_properties, cail_properties via ACPI
- Allows enforcing 24-bit mode on unsupported displays (`-rad24`)
- Allows booting without video acceleration (`-radvesa`)
- Allows automatically setting GPU model name or providing it manually for RadeonFramebuffer
- Allows specifying custom connectors via device properties for RadeonFramebuffer
- Allows tuning autodetected connector priority via device properties (HD 7xxx or newer)
- Fixes an issue in AppleGraphicsDevicePolicy.kext so that we could use a MacPro6,1 board-id/model combination,  without the usual hang with a black screen. [Patching AppleGraphicsDevicePolicy.kext](https://pikeralpha.wordpress.com/2015/11/23/patching-applegraphicsdevicepolicy-kext)
- Modifies macOS to recognize NVIDIA's web drivers as platform binaries. This resolves the issue with transparent windows without content, which appear for applications that use Metal and have Library Validation enabled. Common affected applications are iBooks and Little Snitch Network Monitor, though this patch is universal and fixes them all. [NVWebDriverLibValFix](https://github.com/mologie/NVWebDriverLibValFix)
- Injects IOVARendererID into GPU properties (required for Shiki-based solution for non-freezing Intel and/or any discrete GPU)
- For Intel HD digital audio HDMI, DP, Digital DVI (Patches connector-type DP -> HDMI)
- Fixes NVIDIA GPU interface stuttering on 10.13 (official and web drivers)
- Fixes the kernel panic caused by an invalid link rate reported by DPCD on some laptops with Intel IGPU.
- Fixes the infinite loop on establishing Intel HDMI connections with a higher pixel clock rate on Skylake, Kaby Lake and Coffee Lake platforms.
- Implements the driver support for onboard LSPCON chips to enable DisplayPort to HDMI 2.0 output on some platforms with Intel IGPU.
- Enforces complete modeset on non-built-in displays on Kaby Lake and newer to fix booting to black screen.
- Allows non-supported cards to use HW video encoder (`-radcodec`)
- Fixes choppy video playback on Intel Kaby Lake and newer.
- Fixes black screen on Intel HD since 10.15.5.
- Adds workaround for rare force wake timeout panics on Intel KBL, CFL and CML.
- Supports all valid Core Display Clock (CDCLK) freqencies on Intel ICL platforms.
- Fixes the kernel panic caused by an incorrectly calculated amount of DVMT pre-allocated memory on Intel ICL platforms.
- Makes brightness transitions smoother on Intel IVB+ platforms.
- Fixes the short period garbled screen issue after the system boots on Intel ICL platforms.
- Fixes the PWM backlight control of the built-in display that is directly wired to AMD Radeon RX 5000 series graphic cards.
- Fixes the freeze during iGPU initialization that may occur on certain laptops such as Chromebooks on macOS 10.15 and later.

Optional features of this fork, all off by default:

- Frame buffer compression (FBC), dynamic FBC and FBC supervision on Intel KBL, CFL and CML.
- Coarse render/media power gating, SAGV and two Linux i915 workaround bits.
- Lower refresh rate of the internal panel while the screen is still (DRRS).
- DMC firmware loading for DC5/DC6.
- Additional RPS control modes, a lower GT frequency floor and dynamic CDCLK.
- Display sleep and wake after a wake from hibernation to fix a black screen.

#### Tested hardware

- Debug and Release builds compile.
- Coarse power gating, and a framebuffer that controls SAGV by itself, were observed on Kaby/Comet Lake laptops (Debug build).
- PSR/eDP reporting was checked on a laptop with an eDP 1.2 panel without PSR.
- DC5/DC6 entry counters were checked on a Comet Lake-U MacBookPro16,3.
- DRRS was checked on a MacBookPro16,3 with a 60/48 Hz panel (Debug build): 48 Hz when idle, 60 Hz while the screen updates, and it resumes after S3. Mode changes and long use are not checked. The VBT check and the battery-only option were tested on the host only, not on this machine.
- Forced FBC (`igfxfbc`), the two workaround bits and the later SAGV and wake fixes have not been checked on hardware. Power savings have not been measured.

#### Documentation

Read [FAQs](./Manual/) and avoid asking any questions. No support is provided for the time being.

The options of this fork are described in detail in [IntelPowerExperiments](./Manual/IntelPowerExperiments.md). To measure their effect on power draw, see [MeasuringPower](./Manual/MeasuringPower.md) (Korean).

#### Sources of the Intel power options

`kern_igfx_pm.cpp` holds the hooks and their order. The features are in `kern_igfx_rps.cpp` (load and policy), `kern_igfx_rpsirq.cpp` (`igfxrpsc=7`), `kern_igfx_gtpower.cpp`, `kern_igfx_pcode.cpp` (SAGV, IPC, ring table), `kern_igfx_dmc.cpp`, `kern_igfx_displaypolicy.cpp`, `kern_igfx_panel.cpp` (DRRS, dithering), `kern_igfx_hibernate.cpp`, `kern_igfx_guc.cpp` (`igfxfw=1`), `kern_igfx_forcewake.cpp` and `kern_igfx_telemetry.cpp`. What a branch turns on by itself is in `kern_igfx_defaults.hpp`, the only source file in which `experimental` and `Personal-(UHD-620)` differ.

#### Boot arguments

`Tools/weg-options.sh` works out the values for the Intel power options of this fork. It asks which features you want and prints the boot-args and the DeviceProperties for them. It only prints and changes nothing.

Without downloading anything first:

```bash
bash -c "$(curl -fsSL https://raw.githubusercontent.com/amane1234/WhateverGreen/master/Tools/weg-options.sh)"
```

Explain the boot-args in use:

```bash
bash -c "$(curl -fsSL https://raw.githubusercontent.com/amane1234/WhateverGreen/master/Tools/weg-options.sh)" weg-options -e
```

From a checkout:

```bash
./Tools/weg-options.sh       # ask step by step
./Tools/weg-options.sh -e    # explain the boot-args in use
./Tools/weg-options.sh -h    # all options
```

##### Global

| Boot argument 	| DeviceProperties 	| Description 	|
|---	|---	|---	|
| `-cdfon` 			  | `enable-hdmi20`  | Enable HDMI 2.0 patches on iGPU and dGPU (Not implemented for macOS 11+)  |
| `-wegbeta` 		  | N/A 	| Enable WhateverGreen on unsupported macOS versions (26 and below are enabled by default) 	|
| `-wegdbg` 		  | N/A 	| Enable debug printing (available in DEBUG binaries) 	|
| `-wegoff` 		  | N/A 	| Disable WhateverGreen 	|

##### Switch GPU

| Boot argument 	| DeviceProperties 	| Description 	|
|---	|---	|---	|
| `-wegnoegpu` 		| `disable-gpu` property to each GFX0 	| Disable all external GPUs 	|
| `-wegnoigpu` 		| `disable-gpu` property to IGPU 	| Disable internal GPU 	|
| `-wegswitchgpu` | `switch-to-external-gpu` property to IGPU 	| Disable internal GPU when external GPU is installed 	|

##### AMD Radeon

| Boot argument 	| DeviceProperties 	| Description 	|
|---	|---	|---	|
| `-rad24` 			  | N/A 	| Enforce 24-bit display mode 	|
| `-radcodec` 		| N/A 	| Force the spoofed PID to be used in AMDRadeonVADriver 	|
| `-raddvi` 		  | N/A 	| Enable DVI transmitter correction (required for 290X, 370, etc.) 	|
| `-radvesa` 		  | N/A 	| Disable ATI/AMD video acceleration completely 	|
| `radpg=15` 		  | N/A 	| Disable several power-gating modes (see [FAQ Radeon](./Manual/FAQ.Radeon.en.md), required for Cape Verde GPUs: Radeon HD 7730/7750/7770/R7 250/R7 250X) 	|

##### Board-id

| Boot argument 	  | DeviceProperties 	| Description 	|
|---	|---	|---	  |
| `agdpmod=ignore` 	| `agdpmod` property to external GPU 	| Disables AGDP patches (`vit9696,pikera` value is implicit default for external GPUs) 	|
| `agdpmod=pikera` 	| `agdpmod` property to external GPU 	| Replaces `board-id` with `board-ix` 	|
| `agdpmod=vit9696` | `agdpmod` property to external GPU 	| Disable check for `board-id` 	|

##### Nvidia

| Boot argument 	  | DeviceProperties 	| Description 	|
|---	|---	|---	  |
| `-ngfxdbg` 		    | N/A 	| Enable NVIDIA driver error logging 	|
| `ngfxcompat=1` 	  | `force-compat` 	| Ignore compatibility check in NVDAStartupWeb 	|
| `ngfxgl=1` 		    | `disable-metal` 	| Disable Metal support on NVIDIA 	|
| `ngfxsubmit=0` 	  | `disable-gfx-submit` 	| Disable interface stuttering fix on 10.13 	|

##### Intel HD Graphics

| Boot argument 	  | DeviceProperties 	| Description 	|
|---	|---	|---	  |
| `-igfxblr` 		    | `enable-backlight-registers-fix` property on IGPU 	| Fix backlight registers on KBL, CFL and ICL platforms. The right one on macOS 15.8.2 with the CFL framebuffer 	|
| `-igfxbls` 		    | `enable-backlight-smoother` property on IGPU 	| Make brightness transitions smoother on IVB+ platforms. [Read the manual](./Manual/FAQ.IntelHD.en.md#customize-the-behavior-of-the-backlight-smoother-to-improve-your-experience) 	|
| `-igfxblt` | `enable-backlight-registers-alternative-fix` property on IGPU  | An alternative to the Backlight Registers Fix and make Backlight Smoother work on KBL/CFL platforms running macOS 13.4 or later. [Read the manual](./Manual/FAQ.IntelHD.en.md#fix-the-3-minute-black-screen-issue-on-cfl-platforms-running-macos-134-or-later). Uses the hooks of `-igfxblr` where the framebuffer calls `WriteRegister32`, as on macOS 15.8.2 |
| `-igfxcdc` 		    | `enable-cdclk-frequency-fix` property on IGPU 	| Support all valid Core Display Clock (CDCLK) frequencies on ICL platforms. [Read the manual](./Manual/FAQ.IntelHD.en.md#support-all-possible-core-display-clock-cdclk-frequencies-on-icl-platforms) 	 |
| `-igfxdbeo` 		  | `enable-dbuf-early-optimizer` property on IGPU 	| Fix the Display Data Buffer (DBUF) issues on ICL+ platforms. [Read the manual](./Manual/FAQ.IntelHD.en.md#fix-the-issue-that-the-builtin-display-remains-garbled-after-the-system-boots-on-icl-platforms) 	|
| `-igfxdump` 		  | N/A 	| Dump IGPU framebuffer kext to `/var/log/AppleIntelFramebuffer_X_Y` (available in DEBUG binaries) 	|
| `-igfxdvmt` 		  | `enable-dvmt-calc-fix` property on IGPU 	| Fix the kernel panic caused by an incorrectly calculated amount of DVMT pre-allocated memory on Intel ICL platforms 	|
| `-igfxfbdump` 		| N/A 	| Dump native and patched framebuffer table to ioreg at `IOService:/IOResources/WhateverGreen` 	|
| `-igfxhdmidivs` 	| `enable-hdmi-dividers-fix` property on IGPU 	| Fix the infinite loop on establishing Intel HDMI connections with a higher pixel clock rate on SKL, KBL and CFL platforms 	|
| `-igfxi2cdbg` 	  | N/A 	| Enable verbose output in I2C-over-AUX transactions (only for debugging purposes) 	|
| `-igfxlspcon` 	  | `enable-lspcon-support` property on IGPU 	| Enable the driver support for onboard LSPCON chips.<br> [Read the manual](./Manual/FAQ.IntelHD.en.md#lspcon-driver-support-to-enable-displayport-to-hdmi-20-output-on-igpu) 	|
| `-igfxmlr` 		    | `enable-dpcd-max-link-rate-fix` property on IGPU 	| Apply the maximum link rate fix 	|
| `-igfxmpc` 		    | `enable-max-pixel-clock-override` and `max-pixel-clock-frequency` properties on IGPU 	| Increase max pixel clock (as an alternative to patching `CoreDisplay.framework` 	|
| `-igfxnohdmi` 	  | `disable-hdmi-patches` 	| Disable DP to HDMI conversion patches for digital sound 	|
| `-igfxnotelemetryload` | `disable-telemetry-load` property on IGPU  | Disables iGPU telemetry loading that may cause a freeze during startup on certain laptops such as Chromebooks
| `-igfxsklaskbl` 	| N/A 	| Enforce Kaby Lake (KBL) graphics kext being loaded and used on Skylake models (KBL `device-id` and `ig-platform-id` are required. Not required on macOS 13 and above) 	|
| `-igfxtypec` 		 	| N/A 	| Force DP connectivity for Type-C platforms 	|
| `-igfxvesa` 		  | N/A 	| Disable Intel Graphics acceleration 	|
| `igfxagdc=0` 		  | `disable-agdc` property on IGPU 	| Disable AGDC 	|
| `igfxfcms=1` 		  | `complete-modeset` property on IGPU 	| Force complete modeset on Skylake or Apple firmwares 	|
| `igfxhswpf=1` 	  | N/A 	| Force panel fitter modeset on Haswell when the display is garbled on startup 	|
| `igfxfcmsfbs=` 	  | `complete-modeset-framebuffers` property on IGPU 	| Specify indices of connectors for which complete modeset must be enforced. Each index is a byte in a 64-bit word; for example, value `0x010203` specifies connectors 1, 2, 3. If a connector is not in the list, the driver's logic is used to determine whether complete modeset is needed. Pass `-1` to disable.  	|
| `igfxframe=frame` | `AAPL,ig-platform-id` or `AAPL,snb-platform-id` property on IGPU 	| Inject a dedicated framebuffer identifier into IGPU (only for TESTING purposes) 	|
| `igfxfw=1` | `igfxfw` property on IGPU | Let the GuC firmware of Intel schedule the GPU (macOS 15.8.2). An experiment, tested on one Comet Lake laptop, without a measured gain. Also on with macOS 13.7.7, 14.8.10 and 26.7.5, whose drivers were only compared with 15.8.2: **never booted there**, a hang or panic is possible. |
| `igfxfw=2` 		    | `igfxfw` property on IGPU 	| Force loading of Apple GuC firmware 	|
| `igfxgl=1` 		    | `disable-metal` 	| Disable Metal support on Intel 	|
| `igfxmetal=1` 	  | `enable-metal` 	| Force enable Metal support on Intel for offline rendering 	|
| `igfxonln=1` 		  | `force-online` property on IGPU 	| Force online status on all displays 	|
| `igfxonlnfbs=MASK`| `force-online-framebuffers` property on IGPU 	| Specify indices of connectors for which online status is enforced. Format is similar to `igfxfcmsfbs` 	|
| `igfxpavp=1` 		  | `igfxpavp` property on IGPU 	| Force enable PAVP output 	|
| `igfxrpsc=1` 		 	| `rps-control` property on IGPU 	| Enable RPS control patch (improves IGPU performance) 	|
| `igfxsnb=0` 		  | N/A 	| Disable IntelAccelerator name fix for Sandy Bridge CPUs 	|
| `-igfxdrrs` | `enable-drrs` property on IGPU | Lower the refresh rate of the internal panel after one second without screen updates, using the low rate listed in its EDID. Needs firmware (VBT) that declares seamless DRRS for the panel. On macOS 14.8.10 the inlined writes of the framebuffer are hooked for it, **never booted** |
| `-igfxdrrsbat` | `drrs-battery-only` property on IGPU | With `-igfxdrrs`: lower the refresh rate on battery power only |
| `-igfxdrrsforce` | `force-drrs` property on IGPU | With `-igfxdrrs`: switch even if the VBT is missing or does not declare seamless DRRS. The panel may flicker or go black |
| `-igfxdither6` | `enable-dither-6bpc` property on IGPU | Dither an internal panel with 6 bits per color to 6 bpc as Linux i915 does, instead of the 8 bpc of Apple's framebuffer. Not tested on hardware. On macOS 14.8.10 the inlined writes of the framebuffer are hooked for it, **never booted** |
| `-igfxdmc` | `enable-dmc-load` and `dmc-firmware-path` properties on IGPU | Load the DMC firmware from a file when the display engine has none |
| `-igfxs4cycle` | `enable-hibernate-display-cycle` property on IGPU | Put the display to sleep and wake it after a wake from hibernation, to fix a black screen (Skylake+ is where this was seen) |
| `-igfxs4handoff` | `enable-hibernate-display-handoff` property on IGPU | Turn off the display the firmware has lit before the first modeset after a wake from hibernation, instead of the off and on afterwards, which stays as the fallback. CFL framebuffer, or KBL when the option is given (not tested on hardware). Works on a Comet Lake laptop with macOS 15.8.2 |
| `igfxs4cycledelay=1000` | `hibernate-display-cycle-delay` property on IGPU | Delay of the above in milliseconds, at most 30000 |
| `igfxpwr=MASK` | `igfxpwr` property on IGPU, or the named properties below | Power options of KBL, CFL and CML, see the table below |
| `igfxfbc=1` | `igfxfbc` property on IGPU | Force FBC. Safety and memory checks only log and no longer turn it off |
| `igfxfbc=2` | `igfxfbc` property on IGPU | Force FBC and dynamic FBC. Dynamic FBC has panicked in earlier testing |
| `-igfxdynfbc` | `enable-dynamic-fbc` property on IGPU | With `igfxpwr=2`, also request dynamic FBC. Works on one Comet Lake laptop with a DVMT of 96 MB; it has panicked in earlier testing |
| `-igfxfbctimerguard` | `enable-fbc-timer-guard` property on IGPU | Guard the native FBC timer (CFL framebuffer of macOS 15.8.2, 24H232; also of 13.7.7, 14.8.10 and 26.7.5, compared statically and **never booted**) |
| `-igfxpmlifecycle` | `enable-pm-lifecycle` property on IGPU | Track controller power states and supervise FBC (same framebuffer builds; 13.7.7, 14.8.10 and 26.7.5 **never booted**) |
| `igfxrpsc=2`-`7` | `rps-control` property on IGPU | Additional RPS control modes. `2` always boosts to the maximum, `3` only measures (DEBUG binaries), `5` and `6` follow AC/battery and temperature limits. `7` is the policy of `6` on GPU interrupts, as Linux i915 4.19, with boosts for late frames and while the CPU waits for the GPU, and with the full clock on battery, too. Tested on one Comet Lake laptop |
| `-igfxnointeractive` | `disable-rps-interactive` property on IGPU | With `igfxrpsc=6`: do not favour a higher GPU frequency while pages flip (on by default with it, as in Linux) |
| `-igfxflipboost` | `enable-flip-boost` property on IGPU | With `igfxrpsc=6`: request the top GPU frequency of the AC/thermal ceiling while the next frame of a steady animation is late and the GPU is busy (off by default, not tested on hardware) |
| `sysctl debug.weg_gt_min_mhz`, `weg_gt_max_mhz`, `weg_gt_act_mhz` | none (with `igfxrpsc=6` or `7`) | Set a GPU clock floor and cap in MHz at run time (`sudo`, `0` for none) and read the actual clock (`7` only). The AC/thermal ceiling stays above them. Not tested on hardware |
| `igfxeu=4` or `6` | `eu-limit` property on IGPU | Render contexts request 4 or 6 EUs per subslice instead of 8 (Kaby, Coffee and Comet Lake, KBL accelerator). A power experiment, large Metal compute work may hang the GPU (off by default, not tested on hardware) |
| `igfxgtfloor=MHz` | `gt-floor-freq` property on IGPU | Lower the minimum GPU frequency requested with Apple GuC |
| `igfxcdclk=337`, `450`, `540` | `cdclk-freq` property on IGPU (MHz) | Fixed display clock (CDCLK) instead of 675 MHz on Kaby, Coffee and Comet Lake, from the first display sleep and wake on. Modes the clock cannot feed are rejected. Only `337` was tested, on the panel of one Comet Lake laptop. See "Display clock" in `Manual/IntelPowerExperiments.md` |
| `igfxdpst=1` to `4` | `dpst-level` property on IGPU | Content adaptive backlight (Intel DPST) for the internal LCD panel on Kaby, Coffee and Comet Lake. `1` only measures, `2` to `4` reduce the backlight by up to 10, 20 or 30% and brighten the pixels instead. Off by default. **Not tested on hardware.** See "Content adaptive backlight" in `Manual/IntelPowerExperiments.md`. On macOS 14.8.10 the inlined writes of the framebuffer are hooked for it, **never booted** |
| `dc6config=0`-`3` | `dc6config` property on IGPU | DC6 setting read by the Apple framebuffer (Apple boot argument, default 3) |
| `-igfxnodiag` | `disable-power-diagnose` property on IGPU | Turn the observation of DEBUG binaries off, e.g. to measure power |
| `-igfxnofwwa` | `disable-force-wake-workaround` property on IGPU | Turn the workaround for force wake timeout panics off and leave the wake to Apple's driver (it is on by default, as upstream) |
| `-igfxnofbc` | `disable-fbc` property on IGPU | Turn FBC off, even if `igfxpwr` or `igfxfbc` asks for it |
| `-igfxnopg` | `disable-power-gating` property on IGPU | Turn power gating off, even if `igfxpwr` asks for it |
| `-igfxnosagv` | `disable-sagv` property on IGPU | Turn SAGV management off, even if `igfxpwr` asks for it |
| `-igfxnodcprwa` | `disable-chicken-dcpr-workaround` property on IGPU | Turn the DCPR workaround off, even if `igfxpwr` asks for it |
| `-igfxnorc6wa` | `disable-rc6-entry-latency-workaround` property on IGPU | Turn the RC6 latency workaround off, even if `igfxpwr` asks for it |
| `-igfxnoipc` | `disable-ipc` property on IGPU | Turn IPC off, even if `igfxpwr` asks for it |
| `-igfxnorc6cfg` | `disable-rc6-timers` property on IGPU | Turn the RC6 timers off, even if `igfxpwr` asks for it |
| `-igfxnoring` | `disable-ring-frequency-table` property on IGPU | Turn the ring frequency table off, even if `igfxpwr` asks for it |
| `-igfxnorpscfg` | `disable-rps-defaults` property on IGPU | Turn the RPS defaults off, even if `igfxpwr` asks for it |
| `-igfxnotlb` | `disable-gpgpu-tlb-workaround` property on IGPU | Turn the GPGPU TLB share off, even if `igfxpwr` asks for it |
| `-igfxnorpe` | `disable-efficient-frequency` property on IGPU | Turn the efficient frequency of the pcode off, even if `igfxpwr` asks for it |

##### Intel power options (`igfxpwr`)

Add the values to combine them: `igfxpwr=107522` (`2+1024+8192+32768+65536`) turns on FBC, power gating, SAGV and both workaround bits. `igfxpwr=8365058` adds the last six values, which is every i915 default in the table. The last six were not tested on hardware. Each value also has its own IGPU property.

| Value | DeviceProperties | Description |
|---	|---	|---	|
| `1` | `enable-power-diagnose` | Observe power states, change nothing. On by default in DEBUG binaries, ignored by RELEASE ones |
| `2` | `enable-fbc` | Frame buffer compression. Stays off when the DVMT set in the BIOS is too small, see below |
| `4` | `enable-dynamic-cdclk` | Dynamic CDCLK as in Linux: the slowest display clock that can feed the mode, 675 MHz with an external display. **Not tested on hardware.** See "Display clock" in `Manual/IntelPowerExperiments.md`. `-igfxnocdclk` or `disable-dynamic-cdclk` turns it off |
| `8` | `enable-epp-boost` | Let the CPU HWP EPP steer the RPS boost |
| `16` | `disable-psr` | Turn PSR off |
| `32` | `limit-dc5` | Limit DC states to DC5 |
| `64` | `disable-dc-states` | Turn DC5/DC6 off |
| `128` | `disable-forced-complete-modeset` | Turn the forced complete modeset off |
| `256` | `enable-dynamic-fbc-observation` | Observe dynamic FBC (DEBUG binaries) |
| `512` | `report-psr` | Report whether PSR is ever enabled |
| `1024` | `enable-power-gating` | Coarse render/media power gating (needs RC6 and no Apple GuC) |
| `2048` | `report-sagv` | Log SAGV control writes |
| `4096` | `report-edp-link` | Log the eDP link setup |
| `8192` | `enable-sagv` | Manage SAGV as Linux i915 does |
| `16384` | `force-sagv-management` | Keep managing SAGV when the framebuffer writes its control |
| `32768` | `enable-chicken-dcpr-workaround` | i915 WaEnableChickenDCPR |
| `65536` | `enable-rc6-entry-latency-workaround` | i915 WAC6entrylatency |
| `131072` | `enable-ipc` | Isochronous priority control of the display. Only with equal memory channels |
| `262144` | `enable-rc6-timers` | i915 RC6 timers (needs RC6 and no Apple GuC) |
| `524288` | `enable-ring-frequency-table` | Ring at twice the GPU frequency, as i915 tells the pcode. Can cost power under load |
| `1048576` | `enable-rps-defaults` | i915 video frequency and RP idle hysteresis (needs no Apple GuC) |
| `2097152` | `enable-gpgpu-tlb-workaround` | i915 WaIncreaseDefaultTLBEntries, for compute performance |
| `4194304` | `enable-efficient-frequency` | With `igfxrpsc=6`: base frequency from the pcode instead of 300 MHz |

DVMT that FBC and dynamic FBC need with a framebuffer of 57 MB stolen memory such as `0x3E9B0000`, from the check of Apple's driver. The values change with `framebuffer-stolenmem` and `framebuffer-fbmem`.

| HiDPI mode | Rendered | Compressed buffer | Needed | DVMT |
|---	|---	|---	|---	|---	|
| 960x540 | 1920x1080 | 9 MB | 75 MB | 96 MB |
| 960x600 | 1920x1200 | 9 MB | 75 MB | 96 MB |
| 1280x720 | 2560x1440 | 15 MB | 81 MB | 96 MB |
| 1280x800 | 2560x1600 | 16 MB | 82 MB | 96 MB |
| 1440x900 | 2880x1800 | 21 MB | 87 MB | 96 MB |
| 1600x900 | 3200x1800 | 22 MB | 88 MB | 96 MB |
| 1680x1050 | 3360x2100 | 28 MB | 94 MB | 96 MB |
| 1920x1080 | 3840x2160 | 32 MB | 98 MB | 128 MB |
| 1920x1200 | 3840x2400 | 36 MB | 102 MB | 128 MB |
| 2048x1280 | 4096x2560 | 40 MB | 106 MB | 128 MB |

Needed is `stolen + compressed buffer + 9 MB + 4 KB` and must be below the DVMT. The compressed buffer is `width * 4 bytes (512-byte aligned) * height (at most 2560 lines)`, rounded up to whole MB and at least 9 MB. Without HiDPI, go by the rendered size. Dynamic FBC uses the buffer of FBC and needs no more DVMT. A screen wider or taller than 4096 pixels cannot use FBC, whatever the DVMT.

The memory check at boot only knows the size of the boot console. A buffer too small for a HiDPI mode is only found, and FBC turned off, with `-igfxpmlifecycle`. An explicit `framebuffer-fbmem` keeps its size, so it must be at least the compressed buffer in the table. `weg-fbc-buffer-mb` in IORegistry shows the size that was reserved.

The `enable-*`, `disable-*`, `limit-*`, `report-*` and `force-*` properties are on for any non-zero value. Numeric properties (`igfxpwr`, `igfxfbc`, `rps-control`, `gt-floor-freq`, `cdclk-freq`, `dpst-level`, `dc6config`, `hibernate-display-cycle-delay`) need 4 bytes of little-endian Data. A boot argument wins over the property of the same setting.

###### When the BIOS cannot change the DVMT

The BIOS reserves the DVMT early at boot, so OpenCore and WhateverGreen cannot raise it. `-igfxdvmt` does not either, it fixes a calculation on Ice Lake. A smaller `framebuffer-stolenmem` lowers what the driver takes for framebuffers, and with it the DVMT that FBC needs. Laptops without the BIOS setting often have 32 MB or 64 MB.

DVMT needed per stolenmem (`framebuffer-fbmem` 0, by rendered size):

| stolenmem | 1920x1080 | 2560x1440 | 3200x1800 | 3840x2160 |
|---	|---	|---	|---	|---	|
| 57 MB (default of `0x3E9B0000`, `0x3EA50009`) | 96 MB | 96 MB | 96 MB | 128 MB |
| 38 MB | 64 MB | 64 MB | 96 MB | 96 MB |
| 34 MB (default of `0x59160000`, `0x87C00000`) | 64 MB | 64 MB | 96 MB | 96 MB |

Example for a laptop with a DVMT of 64 MB and 1920x1080 without HiDPI, which needs 56 MB instead of 75 MB. Data properties on IGPU (`PciRoot(0x0)/Pci(0x2,0x0)`):

```
framebuffer-patch-enable = 01000000
framebuffer-stolenmem    = 00006002   (38 MB)
```

Boot arguments: `igfxpwr=2 -igfxdynfbc -igfxfbctimerguard`.

- Leave `framebuffer-fbmem` out, so that the buffer grows by itself (to 16 MB in this example).
- `0x591B0000` has 21 MB of fbmem by default and does not fit in 64 MB. `framebuffer-fbmem` = `00009000` (9 MB) instead of the stolenmem patch brings it to 56 MB.
- 1920x1080 HiDPI renders 3840x2160 and needs a DVMT of 96 MB even with 38 MB of stolenmem. 19 MB would fit in 64 MB by calculation, but it is smaller than one frame of that size (about 32 MB) and not recommended.
- With a DVMT of 32 MB, FBC does not fit: even 19 MB of stolenmem needs 37 MB.
- These values are calculated. A reduced stolenmem was **not tested on hardware**. Keep an OpenCore USB drive for recovery, and check external displays and wake too.
- Then check in IORegistry: `weg-fbc-dvmt-mb` (the real DVMT), `weg-fbc-platform-budget-ok` (`1` when the check passes) and `weg-dynamic-fbc-result` (`requested` means asked for, not that it works).

##### Backlight

| Boot argument 	| DeviceProperties 	| Description 	|
|---	|---	|---	|
| `applbkl=3` 		| `applbkl` property 	| Enable PWM backlight control of AMD Radeon RX 5000 series graphic cards [read here.](./Manual/FAQ.Radeon.en.md) 	|
| `applbkl=0` 		| `applbkl` property on IGPU 	| Disable AppleBacklight.kext patches for IGPU. <br>In case of custom AppleBacklight profile [read here](./Manual/FAQ.OldPlugins.en.md) 	|

##### 2nd Boot stage

| Boot argument 	| DeviceProperties 	| Description 	|
|---	|---	|---	|
| `gfxrst=1` 		  | N/A 	| Prefer drawing Apple logo at 2nd boot stage instead of framebuffer copying 	|
| `gfxrst=4` 		  | N/A 	| Disable framebuffer init interaction during 2nd boot stage 	|

##### Misc

| Boot argument 	| DeviceProperties 	| Description 	|
|---	|---	|---	|
| `wegtree=1` 		| `rebuild-device-tree` property 	| Force device renaming on Apple FW 	|

#### Credits

- [Apple](https://www.apple.com) for macOS
- [AMD](https://www.amd.com) for ATOM VBIOS parsing code
- [The PCI ID Repository](http://pci-ids.ucw.cz) for multiple GPU model names
- [Andrey1970AppleLife](https://github.com/Andrey1970AppleLife) for [FAQs](./Manual/)
- [FireWolf](https://github.com/0xFireWolf/) for the DPCD maximum link rate fix, infinite loop fix for Intel HDMI connections, LSPCON driver support, Core Display Clock frequency fix for ICL platforms, DVMT pre-allocated memory calculation fix for ICL platforms, Backlight Smoother for IVB+ platforms, Display Data Buffer fix for ICL platforms, and Backlight Registers Alternative Fix.
- [Floris497](https://github.com/Floris497) for the CoreDisplay [patches](https://github.com/Floris497/mac-pixel-clock-patch-v2)
- [Fraxul](https://github.com/Fraxul) for original CFL backlight patch
- [headkaze](https://github.com/headkaze) for Intel framebuffer patching code and CFL backlight patch improvements
- [hieplpvip](https://github.com/hieplpvip) for initial AppleBacklight patching plugin
- [igork](https://applelife.ru/members/igork.564/) for power-gating patch discovery and various FP research
- [lvs1974](https://applelife.ru/members/lvs1974.53809) for continuous implementation of Intel and NVIDIA fixing code
- [mologie](https://github.com/mologie/NVWebDriverLibValFix) for creating NVWebDriverLibValFix.kext which forces macOS to recognize NVIDIA's web drivers as platform binaries
- [PMheart](https://github.com/PMheart) for CoreDisplay patching code and Intel fix backporting
- [RehabMan](https://github.com/RehabMan) for various enhancements
- [RemB](https://applelife.ru/members/remb.8064/) for continuing sleep-wake research and finding the right register for AMD issues
- [Vandroiy](https://applelife.ru/members/vandroiy.83653/) for maintaining the GPU model detection database
- [YungRaj](https://github.com/YungRaj) and [syscl](https://github.com/syscl) for Intel fix backporting
- [vit9696](https://github.com/vit9696) for writing the software and maintaining it