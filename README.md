# WhateverGreen Experimental

[![Build Status](https://github.com/acidanthera/WhateverGreen/actions/workflows/main.yml/badge.svg?branch=master)](https://github.com/acidanthera/WhateverGreen/actions) [![Scan Status](https://scan.coverity.com/projects/16177/badge.svg?flat=1)](https://scan.coverity.com/projects/16177)

WhateverGreen is a [Lilu](https://github.com/acidanthera/Lilu) plugin that patches selected GPUs on macOS. **Requires Lilu 1.5.6 or newer.**


## Features

### AMD Radeon
- Fixes boot black screens on AMD/NVIDIA, AMD sleep/wake black screens, and some boot-screen distortion.
- Corrects autodetected DVI transmitters/encoders for multi-display setups (`-raddvi`).
- Fixes initialization of HD 7730/7750/7770 and R7 250/250X (`radpg=15`).
- Supports ACPI tuning of `aty_config`, `aty_properties`, and `cail_properties`.
- Supports 24-bit display mode on otherwise unsupported displays (`-rad24`) and booting without video acceleration (`-radvesa`).
- Supports automatic or manual GPU naming, custom RadeonFramebuffer connectors, and connector-priority tuning (HD 7xxx or newer).
- Fixes the AppleGraphicsDevicePolicy black-screen hang with the MacPro6,1 board-id/model combination ([details](https://pikeralpha.wordpress.com/2015/11/23/patching-applegraphicsdevicepolicy-kext)).
- Fixes PWM backlight control on built-in displays wired directly to AMD Radeon RX 5000 GPUs.

### NVIDIA
- Makes NVIDIA web drivers appear as platform binaries, fixing blank transparent windows in Metal apps with Library Validation (e.g. iBooks and Little Snitch; based on [NVWebDriverLibValFix](https://github.com/mologie/NVWebDriverLibValFix)).
- Fixes GPU-interface stuttering on macOS 10.13 with official and web drivers.

### Intel integrated graphics
- Injects `IOVARendererID` into GPU properties (used by Shiki-based solutions for non-freezing Intel or discrete GPUs).
- Corrects digital-audio connector types for HDMI, DisplayPort, and Digital DVI (DP → HDMI).
- Fixes kernel panics from invalid DPCD link rates and high-pixel-clock HDMI connection loops on Skylake, Kaby Lake, and Coffee Lake.
- Adds onboard LSPCON support for DisplayPort-to-HDMI 2.0 output.
- Forces complete modesets on external displays on Kaby Lake and newer to prevent boot black screens.
- Allows unsupported GPUs to use the hardware video encoder (`-radcodec`).
- Fixes choppy video playback on Kaby Lake and newer, and Intel HD black screens since macOS 10.15.5.
- Works around rare ForceWake timeout panics on Kaby Lake/Coffee Lake.
- Supports all valid CDCLK frequencies and fixes DVMT pre-allocation calculation panics on Ice Lake.
- Smooths brightness transitions on Ivy Bridge and newer; fixes brief post-boot display corruption on Ice Lake.
- Prevents iGPU-initialization freezes on some laptops (including Chromebooks) on macOS 10.15 and newer.

## Documentation and support

See the [FAQs and manuals](./Manual/). Support is currently unavailable.

## Boot arguments

`DeviceProperties` entries shown below are alternatives to the corresponding boot arguments unless otherwise noted. `N/A` means there is no listed property equivalent.

### Global

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `-cdfon` | `enable-hdmi20` | Enable HDMI 2.0 patches on iGPU/dGPU. Not implemented on macOS 11+. |
| `-wegbeta` | — | Enable WhateverGreen on unsupported macOS versions. macOS 26 and older are enabled by default. |
| `-wegdbg` | — | Enable debug logging (DEBUG binaries only). |
| `-wegoff` | — | Disable WhateverGreen. |

### GPU switching

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `-wegnoegpu` | `disable-gpu` on each `GFX0` | Disable all external GPUs. |
| `-wegnoigpu` | `disable-gpu` on `IGPU` | Disable the internal GPU. |
| `-wegswitchgpu` | `switch-to-external-gpu` on `IGPU` | Disable the internal GPU when an external GPU is installed. |

### AMD Radeon

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `-rad24` | — | Force 24-bit display mode. |
| `-radcodec` | — | Force the spoofed PID in `AMDRadeonVADriver`. |
| `-raddvi` | — | Enable DVI transmitter correction (e.g. 290X, 370). |
| `-radvesa` | — | Disable ATI/AMD video acceleration. |
| `radpg=15` | — | Disable several power-gating modes. Required by Cape Verde GPUs (HD 7730/7750/7770, R7 250/250X); see [Radeon FAQ](./Manual/FAQ.Radeon.en.md). |

### Board ID / AGDP

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `agdpmod=ignore` | `agdpmod` on external GPU | Disable AGDP patches. `vit9696,pikera` is the implicit default for external GPUs. |
| `agdpmod=pikera` | `agdpmod` on external GPU | Replace `board-id` with `board-ix`. |
| `agdpmod=vit9696` | `agdpmod` on external GPU | Disable the `board-id` check. |

### NVIDIA

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `-ngfxdbg` | — | Enable NVIDIA driver error logging. |
| `ngfxcompat=1` | `force-compat` | Bypass the compatibility check in `NVDAStartupWeb`. |
| `ngfxgl=1` | `disable-metal` | Disable NVIDIA Metal support. |
| `ngfxsubmit=0` | `disable-gfx-submit` | Disable the macOS 10.13 interface-stuttering fix. |

### Intel HD Graphics

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `-igfxblr` | `enable-backlight-registers-fix` on `IGPU` | Fix backlight registers on Kaby Lake, Coffee Lake, and Ice Lake. |
| `-igfxbls` | `enable-backlight-smoother` on `IGPU` | Smooth brightness transitions on Ivy Bridge and newer. [Manual](./Manual/FAQ.IntelHD.en.md#customize-the-behavior-of-the-backlight-smoother-to-improve-your-experience). |
| `-igfxs4cycle` | `enable-hibernate-display-cycle` on `IGPU` | On by default on Skylake and newer; add `-igfxnos4fix` to turn it off. After S4 restore, cycle the display off/on through the display wrangler (like `pmset displaysleepnow`) to recover a panel that stays black while macOS remains running. Set `igfxs4cycledelay=MS` (property: `hibernate-display-cycle-delay`) for the post-power-on delay: default 1000 ms, maximum 30000 ms. No effect after S3 or normal boot. |
| `-igfxnos4fix` | - | Turn off the hibernate display cycle (`-igfxs4cycle`), which is on by default on Skylake and newer. |
| `-igfxblt` | `enable-backlight-registers-alternative-fix` on `IGPU` | Alternative Backlight Registers Fix; also enables Backlight Smoother on Kaby Lake/Coffee Lake with macOS 13.4+. [Manual](./Manual/FAQ.IntelHD.en.md#fix-the-3-minute-black-screen-issue-on-cfl-platforms-running-macos-134-or-later). |
| `-igfxcdc` | `enable-cdclk-frequency-fix` on `IGPU` | Support all valid CDCLK frequencies on Ice Lake. [Manual](./Manual/FAQ.IntelHD.en.md#support-all-possible-core-display-clock-cdclk-frequencies-on-icl-platforms). |
| `-igfxdbeo` | `enable-dbuf-early-optimizer` on `IGPU` | Fix DBUF issues on Ice Lake and newer. [Manual](./Manual/FAQ.IntelHD.en.md#fix-the-issue-that-the-builtin-display-remains-garbled-after-the-system-boots-on-icl-platforms). |
| `-igfxdump` | — | Dump the iGPU framebuffer kext to `/var/log/AppleIntelFramebuffer_X_Y` (DEBUG binaries only). |
| `-igfxdvmt` | `enable-dvmt-calc-fix` on `IGPU` | Fix DVMT pre-allocation calculation panics on Ice Lake. |
| `-igfxfbdump` | — | Dump native and patched framebuffer tables to `IOService:/IOResources/WhateverGreen` in IORegistry. |
| `-igfxhdmidivs` | `enable-hdmi-dividers-fix` on `IGPU` | Fix high-pixel-clock HDMI connection loops on Skylake, Kaby Lake, and Coffee Lake. |
| `-igfxi2cdbg` | — | Verbose I2C-over-AUX logging (debugging only). |
| `-igfxlspcon` | `enable-lspcon-support` on `IGPU` | Enable onboard LSPCON support. [Manual](./Manual/FAQ.IntelHD.en.md#lspcon-driver-support-to-enable-displayport-to-hdmi-20-output-on-igpu). |
| `-igfxmlr` | `enable-dpcd-max-link-rate-fix` on `IGPU` | Apply the maximum DPCD link-rate fix. |
| `-igfxmpc` | `enable-max-pixel-clock-override` and `max-pixel-clock-frequency` on `IGPU` | Increase the maximum pixel clock instead of patching `CoreDisplay.framework`. |
| `-igfxnohdmi` | `disable-hdmi-patches` | Disable DP-to-HDMI connector patches for digital audio. |
| `-igfxnotelemetryload` | `disable-telemetry-load` on `IGPU` | Disable iGPU telemetry loading, which can freeze startup on some laptops (e.g. Chromebooks). |
| `-igfxsklaskbl` | — | Use the Kaby Lake graphics kext on Skylake. Requires Kaby Lake `device-id` and `ig-platform-id`; unnecessary on macOS 13+. |
| `-igfxtypec` | — | Force DisplayPort connectivity on Type-C platforms. |
| `-igfxvesa` | — | Disable Intel graphics acceleration. |
| `igfxagdc=0` | `disable-agdc` on `IGPU` | Disable AGDC. |
| `igfxfcms=1` | `complete-modeset` on `IGPU` | Force complete modesets on Skylake or Apple firmware. |
| `igfxfcmsfbs=MASK` | `complete-modeset-framebuffers` on `IGPU` | Select connectors requiring complete modesets. Each byte in the 64-bit value is a connector index (`0x010203` = connectors 1, 2, and 3). Unlisted connectors use driver logic; `-1` disables the patch. |
| `igfxframe=frame` | `AAPL,ig-platform-id` or `AAPL,snb-platform-id` on `IGPU` | Inject a framebuffer ID for testing only. |
| `igfxfw=2` | `igfxfw` on `IGPU` | Force Apple GuC firmware loading. |
| `igfxgl=1` | `disable-metal` | Disable Intel Metal support. |
| `igfxmetal=1` | `enable-metal` | Force Intel Metal support for offline rendering. |
| `igfxonln=1` | `force-online` on `IGPU` | Force all displays online. |
| `igfxonlnfbs=MASK` | `force-online-framebuffers` on `IGPU` | Select connectors to force online; uses the same mask format as `igfxfcmsfbs`. |
| `igfxpavp=1` | `igfxpavp` on `IGPU` | Force-enable PAVP output. |
| `igfxrpsc=1` | `rps-control` on `IGPU` | Enable RPS control: `1` boosts to maximum under sustained load; `2` always requests maximum (legacy behavior; may leave the GPU at max clock after S3/S4). Experimental branch modes `3`–`6` are described below. Kaby Lake/Coffee Lake/Comet Lake only. |
| `igfxgtfloor=MHz` | `gt-floor-freq` on `IGPU` | With Apple GuC (`igfxfw=2`), cap the minimum frequency requested by AGPM. Example: `igfxgtfloor=500`; values at/below the hardware minimum use that minimum (e.g. `igfxgtfloor=300`). Kaby Lake/Coffee Lake framebuffers only. |
| `-igfxrc6fix` | `enable-rc6-fix` on `IGPU` | `master`: restore lost RC6 idle-state configuration (e.g. after S3/S4) and log issues as `igfx_pm`. Experimental branch: **Debug builds only**, it only reports Apple's RC_CONTROL readback (`weg-rc6-control`, `weg-rc6-status`) and never writes RC6 registers; a Release build ignores it. Skylake/Kaby Lake/Coffee Lake/Comet Lake only. |
| `igfxpwr=MASK` | — | Experimental power diagnostics and display-power policies. Off by default; see [Experimental branch](#experimental-branch) and [manual](./Manual/IntelPowerExperiments.md). |
| `igfxsnb=0` | — | Disable the IntelAccelerator name fix for Sandy Bridge CPUs. |

### Backlight

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `applbkl=3` | `applbkl` | Enable PWM backlight control for AMD Radeon RX 5000 GPUs. [Radeon FAQ](./Manual/FAQ.Radeon.en.md). |
| `applbkl=0` | `applbkl` on `IGPU` | Disable WhateverGreen's `AppleBacklight.kext` patches for the iGPU. For custom profiles, see [manual](./Manual/FAQ.OldPlugins.en.md). |

### Second boot stage

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `gfxrst=1` | — | Prefer drawing the Apple logo over framebuffer copying. |
| `gfxrst=4` | — | Disable framebuffer-init interaction during the second boot stage. |

### Miscellaneous

| Boot argument | DeviceProperties | Description |
|---|---|---|
| `wegtree=1` | `rebuild-device-tree` | Force device renaming on Apple firmware. |

## Experimental branch

This branch adds experimental Intel GPU power options on top of `master`. **The experimental options are off by default.** Without `igfxpwr`, experimental `igfxrpsc` values (`3`–`6`), `-igfxpmlifecycle` or `-igfxfbctimerguard` in `boot-args`, the framebuffer and power behaviour is that of `master`, with these differences that also affect existing options: the hibernate display cycle (`-igfxs4cycle`) is on by default on Skylake and newer (`-igfxnos4fix` turns it off); `-igfxbls` fades with a timer instead of sleeping on the workloop and coalesces identical pending requests; `-igfxrc6fix` no longer writes RC6 registers (see its row); the ForceWake workaround uses one deadline for all domains of a request; Release builds publish no `weg-*` IORegistry properties and log fewer informational messages. `igfxpwr` has no DeviceProperties equivalent, so it cannot be enabled accidentally. Keep a bootable backup of your current EFI before testing.

### Compatibility

Applies to a display-connected Kaby Lake, Coffee Lake, or Comet Lake iGPU using Apple's KBL/CFL framebuffer. RPS modes `3`–`6` are limited to these platforms; otherwise RPS control remains off.

### `igfxpwr=MASK` options

Combine options by adding their values (bitmask):

| Option | Value | Behavior |
|---|---:|---|
| Observe | `1` | Test-only. Publishes GT RC6 residency and the latest PSR, DC-state, FBC, and CDCLK registers already read by Apple's framebuffer as `weg-power-*` IGPU properties. Samples are taken on GPU notifications, at most every 5 seconds; no timer is added. No policy changes. |
| Native FBC | `2` | Requests native FBC by adding `FBFramebufferCompression` (`0x4`) to the selected platform entry, after checking DVMT against its stolen-memory budget (`weg-fbc-platform-budget-ok`). |
| Dynamic CDCLK | `4` | Requests native dynamic CDCLK. Apple's `SupportDynamicCDClk=1` and `dc6config=3` are also required. |
| HWP-EPP boost | `8` | With `igfxrpsc=1`, `4`, or `5`, uses CPU HWP EPP. Power-saving EPP (`128`–`255`) delays WEG's extra RP0 boost; performance EPP (`0`–`63`) lets mode `1` boost after one busy interval instead of two. Reads MSRs; never writes them. |
| Disable PSR | `16` | Clears the enable bit in PSR1/PSR2 control writes, preventing PSR entry. |
| Limit DC to DC5 | `32` | Converts a DC6 request to DC5. |
| Disable DC5/DC6 | `64` | Clears DC5/DC6 from state writes; overrides bit `32`. |
| Native modeset | `128` | Disables WEG's forced complete modeset and lets Apple decide, like `igfxfcms=0`. Explicit `igfxfcms` or `complete-modeset` settings take precedence. |
| Observe dynamic FBC | `256` | Test-only observation with dynamic FBC left under native policy. Forced dynamic-FBC operation is suspended pending panic diagnosis. |

### `igfxrpsc` modes

These modes sample the GT's hardware RP busy counters only during Apple's power-management notifications. They add no timer or ForceWake request.

| Value | Behavior |
|---:|---|
| `3` | Measurement only. Publishes GT busy share (`weg-rps-busy-permille`; `1000` = 100%), `weg-rps-high-load`, and `weg-rps-busy-status`. Never changes frequency. |
| `4` | Requests RP0 after three consecutive 20 ms samples at ≥85% busy; maintains the boost while load remains above 60%. |
| `5` | Three-tier boost: Apple's request below 65%; midpoint between minimum and maximum after two samples ≥65%; RP0 after three samples ≥90%. Boost ends 40 ms after the last qualifying sample. Battery state or a narrow CPU thermal margin caps boost at the midpoint; this mode only raises Apple's request. Add `-igfxvblboost` to promote the middle tier to RP0 near the next VBL. |
| `6` | Uses the Linux `i915` (`intel_rps.c`) policy instead of Apple's: busy up/down thresholds are 95/85%, 90/75%, and 85/60%; frequency steps double; base efficient frequency is 300 MHz; downscaling waits 1 second before the base and then the minimum; idle uses minimum frequency. It can request above or below Apple's frequency. Mode `5`'s battery/thermal limits still cap it. If the driver is left in control or no recent sample exists, Apple's request is retained. |

### Important behavior and precedence

- An enabled explicit `framebuffer-flags` patch overrides `igfxpwr` bits `2` (FBC) and `4` (CDCLK).
- Bits `16`, `32`, and `64` only restrict states requested by Apple; they cannot enable PSR or a deeper DC state that Apple did not request.
- Disabling PSR or DC states normally increases power consumption. Use these settings as A/B baselines or to isolate flicker, wake, and black-screen issues—not as assumed power-saving options.
- Full technical details: [Intel Power Experiments manual](./Manual/IntelPowerExperiments.md).

### Daily use

Behavior-changing options publish only a few properties at boot, not continuous runtime telemetry. Omit observation bits for normal use. Example: `igfxpwr=2 igfxrpsc=5` (native FBC + three-tier boost), rather than `igfxpwr=3 igfxrpsc=5` (also enables observation).

Verify the configuration once:

```sh
ioreg -lw0 -p IOService | grep -E '"weg-(power-framebuffer|fbc|rps-control-mode)'
```

Expected values for FBC:
- `weg-power-framebuffer-matched = 1`
- `weg-power-framebuffer-flags` contains `0x4`
- `weg-fbc-platform-budget-ok = 1`

### Testing procedure

1. **Build and install.** Build with `bash build-whatevergreen.sh Release experimental`, or download the artifact from this branch's GitHub Actions run. Replace `EFI/OC/Kexts/WhateverGreen.kext`.
2. **Establish a baseline.** Add `igfxpwr=1` to `boot-args`, reboot, use the desktop for a few seconds, then run:
   ```sh
   ioreg -lw0 -p IOService | grep '"weg-power-'
   ```
   `weg-power-rc6-permille` is the percentage of the last window spent in GT RC6 (`900` = 90%); `weg-power-window-ms` is the window length; `weg-power-status` indicates whether the sample is valid. A fully idle GPU may leave an older sample visible.
3. **Change one policy per boot** and compare against the observation-only baseline:

   | Boot arguments | Test / values to inspect |
   |---|---|
   | `igfxpwr=3` | Native FBC; check `weg-power-framebuffer-matched = 1` and the framebuffer flags include `0x4`. |
   | `igfxpwr=5` | Dynamic CDCLK. |
   | `igfxpwr=9 igfxrpsc=1` | EPP-aware boost: `weg-power-hwp-epp`, `weg-power-defer-rp0`, `weg-power-boost-bias`. |
   | `igfxrpsc=3` | GT load measurement only; inspect with `ioreg -lw0 -p IOService | grep '"weg-rps-'`. Then try `igfxrpsc=4` or `5` and compare with RPS disabled. |
   | `igfxpwr=17` | PSR disabled. |
   | `igfxpwr=33` / `igfxpwr=65` | DC limited to DC5 / DC5 and DC6 disabled. When Apple reads them, inspect `weg-power-dc3-dc5-count` and `weg-power-dc5-dc6-count`. |
   | `igfxpwr=129` | Native modeset; `weg-power-native-modeset` should be `1`. |
4. **Keep comparisons controlled.** For every setting, keep brightness, panel mode, AC/battery state, and workload constant; compare several equal-length idle and video intervals. After display-flag changes, test S3/S4 wake, lid open/close, and external-display reconnect. Use an independent measurement (e.g. `powermetrics` or battery drain) to assess watts or battery life.
5. **Revert.** Remove `igfxpwr` and any additional `igfxrpsc` argument from `boot-args`, then reboot.

## Credits

- [Apple](https://www.apple.com): macOS.
- [AMD](https://www.amd.com): ATOM VBIOS parsing code.
- [PCI ID Repository](http://pci-ids.ucw.cz): GPU model names.
- [Andrey1970AppleLife](https://github.com/Andrey1970AppleLife): [FAQs](./Manual/).
- [FireWolf](https://github.com/0xFireWolf/): DPCD maximum link-rate and Intel HDMI infinite-loop fixes; LSPCON support; Ice Lake CDCLK, DVMT, and DBUF fixes; Ivy Bridge+ Backlight Smoother; Backlight Registers Alternative Fix.
- [Floris497](https://github.com/Floris497): [CoreDisplay patches](https://github.com/Floris497/mac-pixel-clock-patch-v2).
- [Fraxul](https://github.com/Fraxul): original Coffee Lake backlight patch.
- [headkaze](https://github.com/headkaze): Intel framebuffer patching and Coffee Lake backlight improvements.
- [hieplpvip](https://github.com/hieplpvip): initial AppleBacklight patching plugin.
- [igork](https://applelife.ru/members/igork.564/): power-gating patch discovery and FP research.
- [lvs1974](https://applelife.ru/members/lvs1974.53809): ongoing Intel and NVIDIA fixes.
- [mologie](https://github.com/mologie/NVWebDriverLibValFix): `NVWebDriverLibValFix.kext` and NVIDIA web-driver platform-binary handling.
- [PMheart](https://github.com/PMheart): CoreDisplay patching and Intel fix backports.
- [RehabMan](https://github.com/RehabMan): various enhancements.
- [RemB](https://applelife.ru/members/remb.8064/): sleep/wake research and AMD register discovery.
- [Vandroiy](https://applelife.ru/members/vandroiy.83653/): GPU model detection database.
- [YungRaj](https://github.com/YungRaj/) and [syscl](https://github.com/syscl): Intel fix backports.
- [vit9696](https://github.com/vit9696): software author and maintainer.
