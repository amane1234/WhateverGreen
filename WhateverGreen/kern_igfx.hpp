//
//  kern_igfx.hpp
//  WhateverGreen
//
//  Copyright © 2018 vit9696. All rights reserved.
//

#ifndef kern_igfx_hpp
#define kern_igfx_hpp

#include "kern_fb.hpp"
#include "kern_igfx_lspcon.hpp"
#include "kern_igfx_backlight.hpp"
#include "kern_igfx_defaults.hpp"
#include "kern_igfx_rpsgov.hpp"
#include "kern_igfx_regbit.hpp"
#include "kern_igfx_i915.hpp"
#include "kern_igfx_guclog.hpp"
#include "kern_igfx_dpst.hpp"
#include "kern_igfx_pcode.hpp"
#include "kern_igfx_dither.hpp"

#include <Headers/kern_patcher.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_cpu.hpp>
#include <Headers/kern_disasm.hpp>
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOTimerEventSource.h>
#include <sys/sysctl.h>

/**
 *  Publish a diagnostic IORegistry property
 *
 *  @note The `weg-*` observation properties are published in DEBUG builds only; release builds publish nothing.
 *        The arguments are the ones of `IORegistryEntry::setProperty`, so each call keeps its original overload.
 */
template <typename... Args>
static inline void diagProperty([[maybe_unused]] IORegistryEntry *entry, [[maybe_unused]] const char *key, [[maybe_unused]] Args... args) {
#ifdef DEBUG
	if (entry)
		entry->setProperty(key, args...);
#endif
}

/**
 *  Read an on/off IGPU property: absent or zero is off, any non-zero value is on
 *
 *  @note Data of any length (any non-zero byte), a Number and a Boolean carry a value; an empty Data or any other
 *        type counts as on, as the presence-only properties did before.
 */
static inline bool propertyOn(const IORegistryEntry *entry, const char *name) {
	const OSObject *obj = entry ? entry->getProperty(name) : nullptr;
	if (!obj)
		return false;
	if (auto data = OSDynamicCast(OSData, obj)) {
		auto bytes = static_cast<const uint8_t *>(data->getBytesNoCopy());
		for (unsigned i = 0; i < data->getLength(); ++i)
			if (bytes[i])
				return true;
		return data->getLength() == 0;
	}
	if (auto number = OSDynamicCast(OSNumber, obj))
		return number->unsigned64BitValue() != 0;
	if (auto flag = OSDynamicCast(OSBoolean, obj))
		return flag->isTrue();
	return true;
}

class IOFramebuffer;
struct IOPixelInformation;

class IGFX {
public:
	void init();
	void deinit();

	/**
	 *  Property patching routine
	 *
	 *  @param patcher  KernelPatcher instance
	 *  @param info     device info
	 */
	void processKernel(KernelPatcher &patcher, DeviceInfo *info);
	bool needsFBCGeometry() const { return reserveFBCMemory; }
	void setFBCGeometry(uint32_t width, uint32_t height, uint32_t stride);

	/**
	 *  Patch kext if needed and prepare other patches
	 *
	 *  @param patcher KernelPatcher instance
	 *  @param index   kinfo handle
	 *  @param address kinfo load address
	 *  @param size    kinfo memory size
	 *
	 *  @return true if patched anything
	 */
	bool processKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);

private:

	/**
	 *  Framebuffer patch flags
	 */
	union FramebufferPatchFlags {
		// Sandy+ bits
		struct FramebufferPatchFlagBits {
			uint8_t FPFFramebufferId            :1;
			uint8_t FPFModelNameAddr            :1;
			uint8_t FPFMobile                   :1;
			uint8_t FPFPipeCount                :1;
			uint8_t FPFPortCount                :1;
			uint8_t FPFFBMemoryCount            :1;
			uint8_t FPFStolenMemorySize         :1;
			uint8_t FPFFramebufferMemorySize    :1;
			uint8_t FPFUnifiedMemorySize        :1;
			uint8_t FPFFramebufferCursorSize    :1; // Haswell only
			uint8_t FPFFlags                    :1;
			uint8_t FPFBTTableOffsetIndexSlice  :1;
			uint8_t FPFBTTableOffsetIndexNormal :1;
			uint8_t FPFBTTableOffsetIndexHDMI   :1;
			uint8_t FPFCamelliaVersion          :1;
			uint8_t FPFNumTransactionsThreshold :1;
			uint8_t FPFVideoTurboFreq           :1;
			uint8_t FPFBTTArraySliceAddr        :1;
			uint8_t FPFBTTArrayNormalAddr       :1;
			uint8_t FPFBTTArrayHDMIAddr         :1;
			uint8_t FPFSliceCount               :1;
			uint8_t FPFEuCount                  :1;
		} bits;
		
		// Westmere bits
		struct FramebufferWestmerePatchFlagBits {
			uint8_t LinkWidth                               : 1;
			uint8_t SingleLink                              : 1;
			uint8_t FBCControlCompression                   : 1;
			uint8_t FeatureControlFBC                       : 1;
			uint8_t FeatureControlGPUInterruptHandling      : 1;
			uint8_t FeatureControlGamma                     : 1;
			uint8_t FeatureControlMaximumSelfRefreshLevel   : 1;
			uint8_t FeatureControlPowerStates               : 1;
			uint8_t FeatureControlRSTimerTest               : 1;
			uint8_t FeatureControlRenderStandby             : 1;
			uint8_t FeatureControlWatermarks                : 1;
		} bitsWestmere;
		
		uint32_t value;
	};

	/**
	 *  Connector patch flags
	 */
	union ConnectorPatchFlags {
		struct ConnectorPatchFlagBits {
			uint8_t CPFIndex        :1;
			uint8_t CPFBusId        :1;
			uint8_t CPFPipe         :1;
			uint8_t CPFType         :1;
			uint8_t CPFFlags        :1;
		} bits;
		uint32_t value;
	};

	/**
	 *  Framebuffer find / replace patch struct
	 */
	struct FramebufferPatch {
		uint32_t framebufferId;
		OSData *find;
		OSData *replace;
		size_t count;
	};

	/**
	 *  Framebuffer patching flags
	 */
	FramebufferPatchFlags framebufferPatchFlags {};

	/**
	 *  Connector patching flags
	 */
	ConnectorPatchFlags connectorPatchFlags[MaxFramebufferConnectorCount] {};

	/**
	 *  Framebuffer hard-code patch
	 */
	FramebufferICLLP framebufferPatch {};

	/**
	 *  Patch value for fCursorMemorySize in Haswell framebuffer
	 *  This member is not present in FramebufferCFL, hence its addition here.
	 */
	uint32_t fPatchCursorMemorySize {};

	/**
	 *  Maximum find / replace patches
	 */
	static constexpr size_t MaxFramebufferPatchCount = 10;

	/**
	 *  Number of SNB frames in a framebuffer kext
	 */
	static constexpr size_t SandyPlatformNum = 9;

	/**
	 *  SNB frame ids in a framebuffer kext
	 */
	uint32_t sandyPlatformId[SandyPlatformNum] {
		0x00010000,
		0x00020000,
		0x00030010,
		0x00030030,
		0x00040000,
		0xFFFFFFFF,
		0xFFFFFFFF,
		0x00030020,
		0x00050000
	};

	/**
	 *  Framebuffer find / replace patches
	 */
	FramebufferPatch framebufferPatches[MaxFramebufferPatchCount] {};
	
	/**
	 *  Framebuffer patches for first generation (Westmere).
	 */
	struct FramebufferWestmerePatches {
		uint32_t LinkWidth {1};
		uint32_t SingleLink {0};
		
		uint32_t FBCControlCompression {0};
		uint32_t FeatureControlFBC {0};
		uint32_t FeatureControlGPUInterruptHandling {0};
		uint32_t FeatureControlGamma {0};
		uint32_t FeatureControlMaximumSelfRefreshLevel {0};
		uint32_t FeatureControlPowerStates {0};
		uint32_t FeatureControlRSTimerTest {0};
		uint32_t FeatureControlRenderStandby {0};
		uint32_t FeatureControlWatermarks {0};
	};
	
	/**
	 *  Framebuffer patches for first generation (Westmere).
	 */
	FramebufferWestmerePatches framebufferWestmerePatches;
	
	/**
	 *	First generation registers (Westmere).
	 */
	static constexpr uint32_t WESTMERE_TXA_CTL 					= 0x60100;
	static constexpr uint32_t WESTMERE_RXA_CTL 					= 0xF000C;
	static constexpr uint32_t WESTMERE_LINK_WIDTH_MASK	= 0xFFC7FFFF;
	static constexpr uint32_t WESTMERE_LINK_WIDTH_SHIFT = 19;

	/**
	 *  Framebuffer list, imported from the framebuffer kext
	 */
	void *gPlatformInformationList {nullptr};
	enum PowerOption : uint32_t {
		Diagnose = 1, RequestFBC = 2, RequestCDCLK = 4, RespectEPP = 8,
		DisablePSR = 16, LimitDC5 = 32, DisableDC = 64, NativeModeset = 128,
		RequestDynamicFBC = 256,
		ReportPSR = 512, PowerGating = 1024,
		ReportSAGV = 2048, ReportLink = 4096, ManageSAGV = 8192,
		// Manage SAGV even when the framebuffer writes the SAGV control itself (implies ManageSAGV)
		ForceSAGV = 16384,
		// i915 workaround bits: WaEnableChickenDCPR (GEN8_CHICKEN_DCPR_1) and WAC6entrylatency (FBC_LLC_READ_CTRL)
		SetChickenDCPR = 32768, SetRC6EntryLatency = 65536,
		// More i915 defaults: isochronous priority control, RC6 timers, the LLC ring frequency table of the pcode, the RP
		// registers of gen9_rps_enable(), the GPGPU TLB share and the efficient frequency of the pcode (igfxrpsc=6).
		// -igfxnoipc, -igfxnorc6cfg, -igfxnoring, -igfxnorpscfg, -igfxnotlb and -igfxnorpe turn them off
		EnableIPC = 131072, ConfigureRC6 = 262144, ProgramRing = 524288, ConfigureRPS = 1048576,
		RaiseTLB = 2097152, EfficientRatio = 4194304,
		AllPowerOptions = 8388607,
		// What Linux i915 has on (FBC is a Gen9+ default), on by itself with BranchDefaults::LinuxPower. -igfxnofbc, -igfxnopg,
		// -igfxnosagv, -igfxnodcprwa, -igfxnorc6wa, -igfxnocdclk and the switches above turn them off
		LinuxPowerOptions = RequestFBC | RequestCDCLK | PowerGating | ManageSAGV | SetChickenDCPR | SetRC6EntryLatency |
			EnableIPC | ConfigureRC6 | ProgramRing | ConfigureRPS | RaiseTLB | EfficientRatio
	};
	uint32_t powerRequested {0}; // PowerOption bits asked for by igfxpwr or a property, not only by default
	uint32_t powerDisabled {0}; // PowerOption bits switched off by the -igfxno* arguments
	/**
	 *  Observation and measurement exist only in DEBUG builds: igfxpwr bits 1 and 256, igfxrpsc=3,
	 *  and the lifecycle and FBC wake diagnostics. A Release
	 *  build ignores those options and keeps only the options that change behaviour.
	 *  Bit 1 is on by default in DEBUG builds, -igfxnodiag turns it off.
	 */
#ifdef DEBUG
	static constexpr bool ObservationBuild = true;
#else
	static constexpr bool ObservationBuild = false;
#endif
	uint32_t powerOptions {0};
	uint32_t powerFramebufferId {0};
	bool powerKblLayout {false};
	uint32_t powerFlagMask {0}, stolenMB {0};
	void applyPowerFlags(IOService *controller);

	/**
	 *  igfxfbc=1 forces FBC, igfxfbc=2 forces FBC and dynamic FBC (Kaby/Coffee/Comet Lake only).
	 *  Forcing sets FBFramebufferCompression (0x4) and FBDynamicFBCEnable (0x10) in the platform flags and
	 *  overrides the safety nets that would clear them or turn FBC off again: the DVMT/reservation budget,
	 *  the lifecycle, internal-port and counts checks for dynamic FBC, and the FBC supervision veto.
	 *  The checks still run and log what they would have done. A buffer is still reserved when it is empty.
	 *  Without enough stolen memory this can corrupt the display or panic: it is for experiments.
	 */
	bool forceFBC {false}, forceDynamicFBC {false};
	const char *fbcForceNoted[8] {}; // distinct reasons already reported
	void noteForcedFBC(const char *reason);

	/**
	 *  igfxpwr=2 also reserves the FBC compressed buffer. The framebuffer controller (24H232 CFL
	 *  FBMemMgr_Init) sizes it from fFramebufferMemorySize, which is 0 in the CFL/CML tables, and
	 *  only enables FBC while stolen + fbmem + 1 MiB stays below the stolen pool (DVMT - 4 KiB)
	 *  minus 8 MiB. With fbmem 0 the hardware compresses into memory the driver does not reserve,
	 *  which showed as display glitches. 9 MiB covers a 1920x1200 panel at 4 bytes per pixel.
	 */
	static constexpr uint32_t FBCBufferBytes = 9U << 20;
	bool reserveFBCMemory {false};
	uint64_t fbcSurfaceBytes {0};

	/**
	 *  -igfxfbctimerguard (CFL framebuffer builds of fbcLayouts only): UpdateFBC can arm the FBC transaction
	 *  timer through a controller that has no timer object. Skip those calls instead.
	 */
	bool guardFBCTimer {false};
	// Low bits hold the phase. Every transition gets a new token, so an
	// observation or a returning PM call cannot reopen a later generation.
	enum GPUPhase : uint64_t { Closed, Transition, Off, AwaitClock, Ready };
	bool lifecycle {false};
	// -igfxpmlifecycle was requested but could not be installed; lifecycle was turned off again
	bool lifecycleFailed {false};
	uint64_t powerToken {Closed}, surfaceToken {UINT64_MAX};
	void *powerController {nullptr};
	uint32_t surfaceReservation {0};
	uint64_t timerEpoch {UINT64_MAX};
	void *armedTimer {nullptr};
	const uint64_t *systemWake {nullptr};
	uint64_t readyWake {0};
	uint64_t token() const { return __atomic_load_n(&powerToken, __ATOMIC_ACQUIRE); }
	bool wakeCurrent() const {
		return systemWake && __atomic_load_n(systemWake, __ATOMIC_ACQUIRE) == __atomic_load_n(&readyWake, __ATOMIC_ACQUIRE);
	}
	bool admitted() const { return !lifecycle || ((token() & 7) == Ready && wakeCurrent()); }
	IOReturn (*orgControllerPower)(IOService *, unsigned long, IOService *) {nullptr};
	static IOReturn wrapControllerPower(IOService *, unsigned long, IOService *);
	IOReturn (*orgPixels)(IOFramebuffer *, int, int, int, IOPixelInformation *) {nullptr};
	static IOReturn wrapPixels(IOFramebuffer *, int, int, int, IOPixelInformation *);
	IOReturn (*orgMode)(IOFramebuffer *, int, int) {nullptr};
	static IOReturn wrapMode(IOFramebuffer *, int, int);
	uint64_t modeGeneration {0}, surfaceMode {UINT64_MAX};
	uint32_t activeAccesses {0};
	bool beginAccess(void *controller, uint64_t epoch) {
		if (!lifecycle)
			return true;
		if ((epoch & 7) != Ready || !wakeCurrent() || controller != __atomic_load_n(&powerController, __ATOMIC_ACQUIRE))
			return false;
		__atomic_fetch_add(&activeAccesses, 1U, __ATOMIC_SEQ_CST);
		if (__atomic_load_n(&powerToken, __ATOMIC_SEQ_CST) == epoch)
			return true;
		endAccess();
		return false;
	}
	void endAccess() {
		if (lifecycle)
			__atomic_fetch_sub(&activeAccesses, 1U, __ATOMIC_SEQ_CST);
	}
	bool fbcReady(void *controller) const;
	// Watchdog for a generation that waits for a register read with CDCLK running (see watchAwaitClock)
	uint64_t awaitEpoch {UINT64_MAX}, awaitSince {0};
	bool awaitReported {false};
	void watchAwaitClock(uint64_t epoch);
	bool installLifecycle(KernelPatcher &, size_t, mach_vm_address_t, size_t);
	/**
	 *  Wake diagnostics (-igfxpmlifecycle with igfxpwr bit 1): 3 s and 30 s after the GPU is ready again,
	 *  read the FBC control, status, workaround and buffer registers once each. Reads only, no writes.
	 */
	void *fbcWakeCall {nullptr};
	void *fbcWakeController {nullptr};
	uint64_t fbcWakeEpoch {UINT64_MAX};
	uint32_t fbcWakeStep {0};
	bool fbcWakeBoot {false}, fbcWakeScheduled {false}, fbcWakeHibernate {false};
	const uint32_t *hibernateState {nullptr};
	void scheduleFBCWakeSample(void *controller, uint64_t epoch);
	static void sampleFBCWake(void *, void *);
	/**
	 *  After every wake (S3 and S4), FBC can keep
	 *  compressing against stale data. 3 s and 30 s after the GPU is ready, if Apple's driver has FBC
	 *  enabled, turn it off and on again through Apple's own WriteFBCControl on the controller's work
	 *  loop, so the hardware recompresses from the current frame and Apple's FBC state stays consistent.
	 */
	void (*fbcWriteControl)(void *, uint32_t) {nullptr};
	void *fbcRefreshCall {nullptr};
	void *fbcRefreshController {nullptr};
	uint64_t fbcRefreshEpoch {UINT64_MAX}, fbcRefreshes {0};
	uint32_t fbcRefreshStep {0}, fbcRefreshSerial {0};
	// The power generation whose checks also restart compression; a modeset does not cancel it
	uint64_t fbcRestartEpoch {UINT64_MAX};
	// fbcRestarted: a wake was seen, so the current GTT is no longer the one the driver built at boot
	bool fbcRefreshSeen {false}, fbcRestarted {false};
	void enterFBCRefresh(uint32_t seconds);
	void scheduleFBCRefresh(void *controller, uint64_t epoch, bool restart);
	static void refreshFBC(void *, void *);

	/**
	 *  i915-style FBC supervision (-igfxpmlifecycle, CFL framebuffer builds of fbcLayouts). After every ready generation and modeset,
	 *  check what Apple's driver programmed against the Gen9 rules of Linux intel_fbc.c: plane format,
	 *  tiling, rotation, stride and size; the compressed buffer size for the current plane and compression
	 *  limit; the buffer base against Apple's own reservation; overlap with the framebuffer memory and the
	 *  hardware reserved region, and the 8 MiB the Gen9 FBC hardware assumes reserved at the top of stolen
	 *  memory; the scanout GTT mapping; and the Gen9 FBC workaround bits. A failed check turns FBC off through
	 *  Apple's WriteFBCControl and keeps it off (fbcVeto) until a later check passes.
	 */
	struct FBCCheck {
		uint32_t planeCtl {UINT32_MAX}, planeStride {UINT32_MAX}, planeSize {UINT32_MAX}, planeSurf {UINT32_MAX};
		uint32_t control {UINT32_MAX}, cbBase {UINT32_MAX}, chicken {UINT32_MAX}, arbCtl {UINT32_MAX}, misc4 {UINT32_MAX};
		uint32_t reserved {UINT32_MAX}, width {0}, height {0}, strideBytes {0}, limit {1};
		uint64_t stolenBase {0}, stolenSize {0}, cfbBytes {0};
		uint64_t signature {0};
		bool workaroundsMissing {false};
	};
	const char *readFBCState(IOService *controller, FBCCheck &check, bool native = false);
	static uint64_t fbcSignature(const FBCCheck &check);
	// The power generation and surface signature of the last passing check, reused by Apple's FBC enables
	uint64_t fbcValidEpoch {UINT64_MAX}, fbcValidSignature {0};
	// Surface signature of the last failed check; a different surface is checked again on Apple's next enable
	uint64_t fbcVetoSignature {0};
	const char *validateFBC(IOService *controller, FBCCheck &check);
	const char *validateGTT(IOService *controller, const FBCCheck &check);
	bool waitFBCDisabled(IOService *controller);
	// A veto records the signature of the surface that failed (fbcVetoSignature); nullptr lifts it
	void setFBCVeto(const char *reason, uint64_t signature = 0);
	void (*orgWriteFBCControl)(void *, uint32_t) {nullptr};
	static void wrapWriteFBCControl(void *controller, uint32_t value);
	bool fbcVeto {false};
	const char *fbcVerdict {nullptr};
	// Compressed buffer the current plane needs and the one reserved, published with a size verdict
	uint64_t fbcNeededBytes {0}, fbcReservedBytes {0};
	uint32_t fbcNeededWidth {0}, fbcNeededHeight {0};
	// The FBC control Apple last asked to enable while the veto held it off, restored when a check passes
	uint32_t fbcBlockedControl {0};
	// The stolen framebuffer memory's GTT mapping as found by the first check: 0 unknown, 1 linear, 2 other
	uint32_t fbcGTTBaseline {0};
	void restoreAppleFBC(IOService *controller);
	IORegistryEntry *fbcGuardDevice {nullptr};
	void (*orgUpdateFBC)(void *, uint32_t) {nullptr};
	static void wrapUpdateFBC(void *framebuffer, uint32_t event);
	void (*orgFBCTimerFired)(IOService *) {nullptr};
	static void wrapFBCTimerFired(IOService *controller);

	/**
	 *  Framebuffer list is in Sandy Bridge format
	 */
	bool gPlatformListIsSNB {false};

	/**
	 *  IGPU support
	 */
	bool gPlatformGraphicsSupported {true};

	/**
	 *  Private self instance for callbacks
	 */
	static IGFX *callbackIGFX;

	/**
	 *  Current graphics kext used for modification
	 */
	KernelPatcher::KextInfo *currentGraphics {nullptr};

	/**
	 *  Current framebuffer kext used for modification
	 */
	KernelPatcher::KextInfo *currentFramebuffer {nullptr};

	/**
	 *  Current framebuffer optional kext used for modification
	 */
	KernelPatcher::KextInfo *currentFramebufferOpt {nullptr};

	/**
	 *  Original IOService::copyExistingServices function from the kernel
	 */
	mach_vm_address_t orgCopyExistingServices {};

	/**
	 *  Original IntelAccelerator::start function
	 */
	mach_vm_address_t orgAcceleratorStart {};

	/**
	 *  Original AppleIntelFramebufferController::getOSInformation function
	 */
	mach_vm_address_t orgGetOSInformation {};

	/**
	 *  Original IGHardwareGuC::loadGuCBinary function
	 */
	mach_vm_address_t orgLoadGuCBinary {};

	/**
	 *  Original IGScheduler4::loadFirmware function
	 */
	mach_vm_address_t orgLoadFirmware {};

	/**
	 *  IGScheduler4::systemWillSleep and systemDidWake, to find their vtable slots
	 */
	mach_vm_address_t schedulerWillSleep {}, schedulerDidWake {};

	/**
	 *  Original IGHardwareGuC::initSchedControl function
	 */
	mach_vm_address_t orgInitSchedControl {};

	/**
	 *  IGHardwareGuC::hostToGuCAction, not routed
	 */
	mach_vm_address_t orgHostToGuCAction {};

	/**
	 *  -igfxhuc: load the HuC firmware before GuC
	 */
	bool loadHuC {false};

	/**
	 *  igfxfw=3: submit through GuC 70. -igfxguc70 with igfxfw=0: load it and HuC 4 next to the host scheduler
	 */
	bool guc70 {false};
	/**
	 *  -igfxguc70run: then submit one context of the video enhance engine through it
	 */
	bool guc70Run {false};
	void setupGuC70(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
	void loadGuC70(IOService *accelerator, IOService *provider);

	/**
	 *  IntelAccelerator::SafeForceWake, not routed
	 */
	mach_vm_address_t orgSafeForceWake {};

	/**
	 *  What i915 4.19 does around GuC and Apple does not. gucMMIO is the register window of the accelerator,
	 *  set once the firmware runs.
	 */
	uint8_t *gucMMIO {nullptr};
	mach_vm_address_t orgCommitIntoGPUPageTable {}, orgReleaseFromGPUPageTable {}, orgGuCToHostInterrupt {};
	static uint32_t wrapCommitIntoGPUPageTable(void *that);
	static uint32_t wrapReleaseFromGPUPageTable(void *that);
	static void wrapGuCToHostInterrupt(void *that, void *source, int count);
	static void invalidateGuCTLB();

	/**
	 *  Buffer type bit patched into the allocation of a context image, to tell it from the other buffers.
	 *  The page GuC shares with the driver is put in front of it once both context patches are applied.
	 */
	static constexpr uint32_t GuCContextBuffer = 0x80000000;
	bool gucContextPage {false};
public:
	static bool gucClockSubmitted();
private:

	/**
	 *  Original IGSharedMappedBuffer::withOptions function
	 */
	mach_vm_address_t orgIgBufferWithOptions {};

	/**
	 *  Original IGMappedBuffer::getGPUVirtualAddress function
	 */
	mach_vm_address_t orgIgBufferGetGpuVirtualAddress {};
	
	/**
	 *  Original AppleIntelHDGraphicsFB::TrainFDI function
	 */
	mach_vm_address_t orgTrainFDI {};

	/**
	 *  Haswell panel fitter comparison wrapper
	 */
	static bool wrapParamsPFCompare(void *that, void *framebuffer, void *params, void *oldParams);

	/**
	 *  Set to true to disable Metal support
	 */
	bool forceOpenGL {false};

	/**
	 *  Set to true to enable Metal support for offline rendering
	 */
	bool forceMetal {false};

	/**
	 *  Set to true to disable telemetry loading for IGTelemetryManager.
	 */
	bool disableIGTelemetry {false};

	/**
	 *  EUs per subslice that new render contexts request (igfxeu=4 or 6), 0: Apple's 8
	 */
	uint32_t euLimit {0};

	/**
	 *  Set to true if Sandy Bridge Gen6Accelerator should be renamed
	 */
	bool moderniseAccelerator {false};

	/**
	 *  Set to true to force Kaby Lake graphics kext to be used on Skylake
	 */
	bool forceSKLAsKBL {false};

	/**
	 *  GuC firmware loading scheme
	 */
	enum FirmwareLoad {
		FW_AUTO    = -1 /* Use as is for Apple, disable for others */,
		FW_DISABLE = 0, /* Use host scheduler without GuC */
		FW_GENERIC = 1, /* Use reference scheduler with GuC */
		FW_APPLE   = 2, /* Use Apple GuC scheduler */
		FW_GENERIC_70 = 3, /* As FW_GENERIC, submitting through GuC 70. Turned into it with guc70 set once read */
	};

	/**
	 *  Set to true to avoid incompatible GPU firmware loading
	 */
	FirmwareLoad fwLoadMode {FW_AUTO};

	/**
	 *  Requires framebuffer modifications
	 */
	bool applyFramebufferPatch {false};

	/**
	 *  Perform framebuffer dump to /AppleIntelFramebufferNUM
	 */
	bool dumpFramebufferToDisk {false};

	// The opaque framebuffer controller type on BDW+
	class AppleIntelFramebufferController;
	
	// Available on ICL+
	// Apple has refactored quite a large amount of code into a new class `AppleIntelPort` in the ICL graphics driver,
	// and the framebuffer controller now maintains an array of `ports`.
	class AppleIntelPort;
	
	/**
	 *  Get the real framebuffer in use from the given bundle index
	 */
	KernelPatcher::KextInfo *getRealFramebuffer(size_t index) {
		return (currentFramebuffer && currentFramebuffer->loadIndex == index) ? currentFramebuffer : currentFramebufferOpt;
	}
	
	//
	// MARK: - Patch Submodule & Injection Kits
	//
	
	/**
	 *  Describes how to inject code into a shared submodule
	 *
	 *  @tparam T Specify the type of the trigger
	 *  @tparam I Specify the type of the function to inject code
	 *  @example The trigger type can be an integer type to inject code based on a register address.
	 */
	template <typename T, typename I>
	struct InjectionDescriptor {
		/**
		 *  The trigger value to be monitored by the coordinator
		 */
		T trigger {};

		/**
		 *  A function to invoke when the trigger value is observed
		 *
		 *  @example One may monitor a specific register address and modify its value in the injector function.
		 */
		I injector {};

		/**
		 *  A pointer to the next descriptor in a linked list
		 */
		InjectionDescriptor *next {nullptr};

		/**
		 *  Create an injection descriptor conveniently
		 */
		InjectionDescriptor(T t, I i) :
			trigger(t), injector(i), next(nullptr) { }
		
		/**
		 *  Member type `Trigger` is required by the coordinator
		 */
		using Trigger = T;
		
		/**
		 *  Member type `Injector` is required by the coordinator
		 */
		using Injector = I;
	};
	
	/**
	 *  Represents a list of injection descriptors
	 *
	 *  @tparam D Specify the concrete type of the descriptor
	 */
	template <typename D>
	struct InjectionDescriptorList {
	private:
		/**
		 *  Head of the list
		 */
		D *head {nullptr};
		
		/**
		 *  Tail of the list
		 */
		D *tail {nullptr};
		
	public:
		/**
		 *  Get the injector function associated with the given trigger
		 *
		 *  @param trigger The trigger value
		 *  @return The injector function on success, `nullptr` if the given trigger is not in the list.
		 */
		typename D::Injector getInjector(typename D::Trigger trigger) {
			for (auto current = head; current != nullptr; current = current->next)
				if (current->trigger == trigger)
					return current->injector;
			
			return nullptr;
		}
		
		/**
		 *  Add an injection descriptor to the list
		 *
		 *  @param descriptor A non-null descriptor that specifies the trigger and the injector function
		 *  @warning Patch developers must ensure that triggers are unique.
		 *           The coordinator registers injections on a first come, first served basis.
		 *           i.e. The latter descriptor will NOT overwrite the injection function of the existing one.
		 *  @note This function assumes that the trigger value of the given descriptor has not been registered yet.
		 */
		void add(D *descriptor NONNULL) {
			// Sanitize garbage value
			descriptor->next = nullptr;
			
			// Append the new descriptor
			if (head == nullptr)
				// Empty list
				head = descriptor;
			else
				// Non-empty list
				tail->next = descriptor;
			
			// Update the tail
			tail = descriptor;
		}
	};
	
	/**
	 *  An injection coordinator is capable of coordinating multiple requests of injection to a shared function
	 *
	 *  @tparam P Specify the type of the prologue injection descriptor that defines how the coordinator injects code before it calls the original function
	 *  @tparam R Specify the type of the replacer injection descriptor that defines how the coordinator replaces the original function implementation
	 *  @tparam E Specify the type of the epilogue injection descriptor that defines how the coordinator injects code after it calls the original function
	 *  @note Patch submodules inherited from this class get coordination support automatically.
	 *  @note Patch submodules invoke the `add()` method of a list to register injections.
	 */
	template <typename P, typename R, typename E>
	class InjectionCoordinator {
	public:
		/**
		 *  Virtual destructor
		 */
		virtual ~InjectionCoordinator() = default;
		
		/**
		 *  A list of prologue injection descriptors
		 */
		InjectionDescriptorList<P> prologueList {};
		
		/**
		 *  A list of replacer injection descriptors
		 */
		InjectionDescriptorList<R> replacerList {};
		
		/**
		 *  A list of epilogue injection descriptors
		 */
		InjectionDescriptorList<E> epilogueList {};
	};
	
	/**
	 *  Interface of a submodule to fix Intel graphics drivers
	 */
	class PatchSubmodule {
	public:
		/**
		 *  Virtual destructor
		 */
		virtual ~PatchSubmodule() = default;
		
		/**
		 *  Set to `true` if this submodule should be enabled
		 */
		bool enabled {false};
		
		/**
		 *  Set to `true` if this submodule requires patching the framebuffer driver
		 */
		bool requiresPatchingFramebuffer {false};
		
		/**
		 *  Set to `true` if this submodule requires patching the graphics acceleration driver
		 */
		bool requiresPatchingGraphics {false};
		
		/**
		 *  Set to `true` if this submodule requires accessing global framebuffer controllers
		 */
		bool requiresGlobalFramebufferControllersAccess {false};
		
		/**
		 *  Set to `true` if this submodules requires read access to MMIO registers
		 */
		bool requiresMMIORegistersReadAccess {false};
		
		/**
		 *  Set to `true` if this submodules requires write access to MMIO registers
		 */
		bool requiresMMIORegistersWriteAccess {false};
		
		/**
		 *  Initialize any data structure required by this submodule if necessary
		 */
		virtual void init() {}
		
		/**
		 *  Release any resources obtained by this submodule if necessary
		 */
		virtual void deinit() {}
		
		/**
		 *  Setup the fix and retrieve the device information if necessary
		 *
		 *  @param patcher  KernelPatcher instance
		 *  @param info     Information about the graphics device
		 *  @note This function is called when the main IGFX module processes the kernel.
		 */
		virtual void processKernel(KernelPatcher &patcher, DeviceInfo *info) {}

		/**
		 *  Process the framebuffer kext, retrieve and/or route functions if necessary
		 *
		 *  @param patcher KernelPatcher instance
		 *  @param index   kinfo handle
		 *  @param address kinfo load address
		 *  @param size    kinfo memory size
		 *  @note This function is called when the main IGFX module processes the kext.
		 */
		virtual void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {}
		
		/**
		 *  Process the graphics accelerator kext, retrieve and/or route functions if necessary
		 *
		 *  @param patcher KernelPatcher instance
		 *  @param index   kinfo handle
		 *  @param address kinfo load address
		 *  @param size    kinfo memory size
		 *  @note This function is called when the main IGFX module processes the kext.
		 */
		virtual void processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {}
		
		/**
		 *  Disable submodules that depend on this submodules
		 */
		virtual void disableDependentSubmodules() {}
	};
	
	//
	// MARK: - Shared Submodules
	//
	
	/**
	 *  A submodule to provide shared access to global framebuffer controllers
	 */
	class FramebufferControllerAccessSupport: public PatchSubmodule {
		/**
		 *  An array of framebuffer controllers populated by `AppleIntelFramebufferController::start()`
		 */
		AppleIntelFramebufferController **controllers {};
		
	public:
		/**
		 *  Get the framebuffer controller at the given index
		 */
		AppleIntelFramebufferController *getController(size_t index) { return controllers ? controllers[index] : nullptr; }
		
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
		void disableDependentSubmodules() override;
	} modFramebufferControllerAccessSupport;
	
	/**
	 *  Defines the prologue injection descriptor for `AppleIntelFramebufferController::ReadRegister32()`
	 *
	 *  @note The trigger is the register address.
	 *  @note The injector function takes the controller along with the register address and returns void.
	 *  @note The injection is performed before the original function is invoked.
	 */
	using MMIOReadPrologue = InjectionDescriptor<uint32_t, void (*)(void *, uint32_t)>;
	
	/**
	 *  Defines the replacer injection descriptor for `AppleIntelFramebufferController::ReadRegister32()`
	 *
	 *  @note The trigger is the register address.
	 *  @note The injector function takes the controller along with the register address and returns the register value.
	 *  @note The injection replaced the original function call.
	 */
	using MMIOReadReplacer = InjectionDescriptor<uint32_t, uint32_t (*)(void *, uint32_t)>;
	
	/**
	 *  Defines the epilogue injection descriptor for `AppleIntelFramebufferController::ReadRegister32()`
	 *
	 *  @note The trigger is the register address.
	 *  @note The injector function takes the controller along with the register address and its value, and returns the new value.
	 *  @note The injection is performed after the original function is invoked.
	 */
	using MMIOReadEpilogue = InjectionDescriptor<uint32_t, uint32_t (*)(void *, uint32_t, uint32_t)>;
	
	/**
	 *  A submodule that provides read access to MMIO registers and coordinates injections to the read function
	 */
	class MMIORegistersReadSupport: public PatchSubmodule, public InjectionCoordinator<MMIOReadPrologue, MMIOReadReplacer, MMIOReadEpilogue> {
		/**
		 *  Set to `true` to print detailed register access information
		 */
		bool verbose {false};
		
	public:
		/**
		 *  Original AppleIntelFramebufferController::ReadRegister32 function
		 *
		 *  @note Other submodules may use this function pointer to skip injected code.
		 */
		uint32_t (*orgReadRegister32)(void *, uint32_t) {nullptr};
		
		/**
		 *  Wrapper for the AppleIntelFramebufferController::ReadRegister32 function
		 *
		 *  @param controller The implicit controller instance
		 *  @param address The register address
		 *  @return The register value.
		 *  @note This wrapper function monitors the register address and invokes registered injectors.
		 */
		static uint32_t wrapReadRegister32(void *controller, uint32_t address);
		
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
		void disableDependentSubmodules() override;
	} modMMIORegistersReadSupport;
	
	/**
	 *  Defines the injection descriptor for `AppleIntelFramebufferController::WriteRegister32()`
	 *
	 *  @note The trigger is the register address.
	 *  @note The injector function takes the controller along with the register address and its new value, and returns void.
	 *  @note This type is shared by all three kinds of injection descriptors.
	 */
	using MMIOWriteInjectionDescriptor = InjectionDescriptor<uint32_t, void (*)(void *, uint32_t, uint32_t)>;
	
	/**
	 *  A submodule that provides write access to MMIO registers and coordinates injections to the write function
	 */
	class MMIORegistersWriteSupport: public PatchSubmodule, public InjectionCoordinator<MMIOWriteInjectionDescriptor, MMIOWriteInjectionDescriptor, MMIOWriteInjectionDescriptor> {
		/**
		 *  Set to `true` to print detailed register access information
		 */
		bool verbose {false};
		
	public:
		/**
		 *  Original AppleIntelFramebufferController::WriteRegister32 function
		 *
		 *  @note Other submodules may use this function pointer to skip injected code.
		 */
		void (*orgWriteRegister32)(void *, uint32_t, uint32_t) {nullptr};
		
		/**
		 *  Wrapper for the AppleIntelFramebufferController::WriteRegister32 function
		 *
		 *  @param controller The implicit controller instance
		 *  @param address The register address
		 *  @param value The new register value
		 *  @note This wrapper function monitors the register address and invokes registered injectors.
		 */
		static void wrapWriteRegister32(void *controller, uint32_t address, uint32_t value);

		// macOS 14.8.10 inlined the calls of the controller, see kern_igfx_inline.hpp
		void installInlinedWrites(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
		static void inlinedWrite(uint64_t *registers) __asm__("_wegInlinedWrite") __attribute__((used));
		
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
		void disableDependentSubmodules() override;
	} modMMIORegistersWriteSupport;
	
	/**
	 *  [Convenient] Get the default framebuffer controller
	 */
	AppleIntelFramebufferController *defaultController() {
		return modFramebufferControllerAccessSupport.getController(0);
	}
	
	/**
	 *  [Convenient] Invoke the original AppleIntelFramebufferController::ReadRegister32 function
	 *
	 *  @param controller The framebuffer controller instance
	 *  @param address The register address
	 *  @return The register value.
	 */
	uint32_t readRegister32(void *controller, uint32_t address) {
		if (!lifecycle)
			return modMMIORegistersReadSupport.orgReadRegister32(controller, address);
		const auto epoch = __atomic_load_n(&powerToken, __ATOMIC_SEQ_CST);
		if (!beginAccess(controller, epoch))
			return UINT32_MAX;
		const auto result = modMMIORegistersReadSupport.orgReadRegister32(controller, address);
		endAccess();
		return result;
	}
	
	/**
	 *  [Convenient] Invoke the original AppleIntelFramebufferController::WriteRegister32 function
	 *
	 *  @param controller The framebuffer controller instance
	 *  @param address The register address
	 *  @param value The new register value
	 */
	void writeRegister32(void *controller, uint32_t address, uint32_t value) {
		modMMIORegistersWriteSupport.orgWriteRegister32(controller, address, value);
	}

	/**
	 *  Read a register from code that runs synchronously inside Apple's own register access, such as an
	 *  MMIO write injector. Apple's driver is touching the hardware at that moment, so the lifecycle
	 *  power gate of readRegister32 does not apply. Never call this from WhateverGreen's own timers,
	 *  workers or callbacks; those use readRegister32.
	 */
	uint32_t nativeReadRegister32(void *controller, uint32_t address) {
		return modMMIORegistersReadSupport.orgReadRegister32(controller, address);
	}
	
	//
	// MARK: - Individual Fixes
	//
	
	/**
	 *  A submodule to fix the calculation of DVMT preallocated memory on ICL+ platforms
	 */
	class DVMTCalcFix: public PatchSubmodule {
		/**
		 *  The amount of DVMT preallocated memory in bytes set in the BIOS
		 */
		uint32_t dvmt {0};
		
	public:
		/**
		 *  True if this fix is available for the current Intel platform
		 */
		bool available {false};
		
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modDVMTCalcFix;
	
	/**
	 *  A submodule to fix the maximum link rate reported by DPCD
	 */
	class DPCDMaxLinkRateFix: public PatchSubmodule {
		/**
		 *  The arguments of one `ReadAUX()` call that platform-independent code hands back to the driver
		 *
		 *  @note They stay on the stack of the call: the driver can read from the AUX channels of two ports at the same time.
		 */
		struct AUXContext {
			AppleIntelFramebufferController *controller {nullptr};	///< [CFL-] The framebuffer controller
			IORegistryEntry *framebuffer {nullptr};					///< [CFL-] The framebuffer
			void *displayPath {nullptr};							///< [CFL-] The display path
			AppleIntelPort *port {nullptr};							///< [ICL+] The port, nullptr on CFL-
		};
		
		/**
		 *  User-specified maximum link rate value in the DPCD buffer
		 *
		 *  Auto: Default value is 0x00 to detect the maximum link rate automatically;
		 *  User: Specify a custom link rate via the `dpcd-max-link-rate` property.
		 */
		uint32_t maxLinkRate {0x00};
		/**
		 *  Maximum number of lanes the builtin display may use (1, 2 or 4), from the IGPU property
		 *  dpcd-max-lane-count. 0 keeps the panel's value. It only lowers the value, as i915 prefers the fewest lanes.
		 */
		uint32_t maxLaneCount {0};
		/**
		 *  Whether -igfxmlr (or enable-dpcd-max-link-rate-fix) asks for the link rate fix. The ReadAUX hook is also
		 *  installed for the PSR report alone (igfxpwr=512), which must not modify anything.
		 */
		bool patchLinkRate {false};
		bool reportPSR {false};
		// -igfxpsr needs the AUX channel of the panel
		bool servePSR {false};
		uint32_t panelReported {0};
		/**
		 *  Read and publish the PSR support of the builtin panel (DPCD 0x070) and its eDP revision (DPCD 0x700)
		 */
		void reportPanelPSR(const AUXContext &context);
		
		/**
		 *  [CFL-] Original AppleIntelFramebufferController::ReadAUX function
		 *
		 *  @seealso Refer to the document of `wrapReadAUX()` below.
		 */
		IOReturn (*orgCFLReadAUX)(AppleIntelFramebufferController *, IORegistryEntry *, uint32_t, uint16_t, void *, void *) {nullptr};
		
		/**
		 *  [ICL+] Original AppleIntelPort::readAUX function
		 *
		 *  @seealso Refer to the document of `wrapICLReadAUX()` below.
		 */
		IOReturn (*orgICLReadAUX)(AppleIntelPort *, uint32_t, void *, uint32_t) {nullptr};
		
		/**
		 *  [ICL+] Original AppleIntelPort::getFBFromPort function
		 *
		 *  @param that The hidden implicity framebuffer controller instance
		 *  @param port Specify the port instance to retrieve the corresponding framebuffer instance
		 *  @return The framebuffer instance associated with the given port on success, `NULL` otherwise.
		 *  @note This function is required to retrieve the framebuffer index via a port.
		 */
		IORegistryEntry *(*orgICLGetFBFromPort)(AppleIntelFramebufferController *, AppleIntelPort *) {nullptr};
		
		/**
		 *  [CFL-] ReadAUX wrapper to modify the maximum link rate value in the DPCD buffer
		 *
		 *  @param that The hidden implicit framebuffer controller instance
		 *  @param framebuffer The framebuffer instance
		 *  @param address DPCD register address
		 *  @param length Specify the number of bytes read from the register at `address`
		 *  @param buffer A non-null buffer to store bytes read from DPCD
		 *  @param displayPath The display path instance
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note The actual work is delegated to the platform-independent function `wrapReadAUX()`.
		 */
		static IOReturn wrapCFLReadAUX(AppleIntelFramebufferController *that, IORegistryEntry *framebuffer, uint32_t address, uint16_t length, void *buffer, void *displayPath);
		
		/**
		 *  [ICL+] ReadAUX wrapper to modify the maximum link rate value in the DPCD buffer
		 *
		 *  @param that The hidden implicit port instance
		 *  @param address DPCD register address
		 *  @param buffer A non-null buffer to store bytes read from DPCD
		 *  @param length Specify the number of bytes read from the register at `address`
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note The actual work is delegated to the platform-independent function `wrapReadAUX()`.
		 */
		static IOReturn wrapICLReadAUX(AppleIntelPort *that, uint32_t address, void *buffer, uint32_t length);
		
		/**
		 *  [Common] ReadAUX wrapper to modify the maximum link rate value in the DPCD buffer
		 *
		 *  @param context The platform-dependent arguments of the call
		 *  @param address DPCD register address
		 *  @param buffer A non-null buffer to store bytes read from DPCD
		 *  @param length Specify the number of bytes read from the register at `address`
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note This function is independent of the platform.
		 */
		static IOReturn wrapReadAUX(const AUXContext &context, uint32_t address, void *buffer, uint32_t length);
		
		/**
		 *  [Common] Read from DPCD via DisplayPort AUX channel
		 *
		 *  @param address DPCD register address
		 *  @param buffer A non-null buffer to store bytes read from DPCD
		 *  @param length Specify the number of bytes read from the register at `address`
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note This function is independent of the platform.
		 */
		IOReturn orgReadAUX(const AUXContext &context, uint32_t address, void* buffer, uint32_t length);
		
		/**
		 *  [Common] Retrieve the framebuffer index
		 *
		 *  @param index The framebuffer index on return
		 *  @return `true` on success, `false` otherwise.
		 *  @note This function is independent of the platform.
		 */
		bool getFramebufferIndex(const AUXContext &context, uint32_t &index);
		
		/**
		 *  [Helper] Verify the given link rate value
		 *
		 *  @param rate The decimal link rate value
		 *  @return The given rate value if it is supported by the driver, `0` otherwise.
		 */
		static inline uint32_t verifyLinkRateValue(uint32_t rate) {
			switch (rate) {
				case 0x1E: // HBR3 8.1  Gbps
				case 0x14: // HBR2 5.4  Gbps
				case 0x0C: // 3_24 3.24 Gbps Used by Apple internally
				case 0x0A: // HBR  2.7  Gbps
				case 0x06: // RBR  1.62 Gbps
					return rate;

				default:
					return 0;
			}
		}
		
		/**
		 *  [Helper] Probe the maximum link rate from DPCD
		 *
		 *  @return The maximum link rate value on success, `0` otherwise.
		 *  @note This function is independent of the platform.
		 *  @note This function also returns `0` if no link rate found in the table is supported by Apple's driver.
		 *  @note The driver only supports `0x06` (RBR), `0x0A` (HBR), `0x0C` (Apple's Internal), `0x14` (HBR2), `0x1E` (HBR3).
		 */
		uint32_t probeMaxLinkRate(const AUXContext &context);
		
		/**
		 *  [CFL-] Process the framebuffer kext for CFL- platforms
		 */
		void processFramebufferKextForCFL(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
		
		/**
		 *  [ICL+] Process the framebuffer kext for ICL+ platforms
		 */
		void processFramebufferKextForICL(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
		
		// MARK: Patch Submodule IMP
	public:
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modDPCDMaxLinkRateFix;
	
	/**
	 *  A submodule to support all valid Core Display Clock frequencies on ICL+ platforms
	 */
	class CoreDisplayClockFix: public PatchSubmodule {
		/**
		 *  [ICL+] Original AppleIntelFramebufferController::probeCDClockFrequency function
		 *
		 *  @seealso Refer to the document of `wrapProbeCDClockFrequency()` below.
		 */
		uint32_t (*orgProbeCDClockFrequency)(AppleIntelFramebufferController *) {nullptr};
		
		/**
		 *  [ICL+] Original AppleIntelFramebufferController::disableCDClock function
		 *
		 *  @param that The implicit hidden framebuffer controller instance
		 *  @note This function is required to reprogram the Core Display Clock.
		 */
		void (*orgDisableCDClock)(AppleIntelFramebufferController *) {nullptr};
		
		/**
		 *  [ICL+] Original AppleIntelFramebufferController::setCDClockFrequency function
		 *
		 *  @param that The implicit hidden framebuffer controller instance
		 *  @param frequency The Core Display Clock PLL frequency in Hz
		 *  @note This function changes the frequency of the Core Display Clock and reenables it.
		 */
		void (*orgSetCDClockFrequency)(AppleIntelFramebufferController *, unsigned long long) {nullptr};
		
		/**
		 *  [Helper] A helper to change the Core Display Clock frequency to a supported value
		 */
		static void sanitizeCDClockFrequency(AppleIntelFramebufferController *that);
		
		/**
		 *  [Wrapper] Probe and adjust the Core Display Clock frequency if necessary
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @return The PLL VCO frequency in Hz derived from the current Core Display Clock frequency.
		 *  @note This is a wrapper for Apple's original `AppleIntelFramebufferController::probeCDClockFrequency()` method.
		 *        Used to inject code to reprogram the clock so that its frequency is natively supported by the driver.
		 */
		static uint32_t wrapProbeCDClockFrequency(AppleIntelFramebufferController *that);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modCoreDisplayClockFix;
	
	/**
	 *  igfxcdclk=337/450/540 or `cdclk-freq`: a fixed core display clock below 675 MHz on KBL, CFL and CML.
	 *  igfxpwr=4: the slowest clock that can feed the displays, chosen at every modeset as in i915.
	 *
	 *  Apple's initDisplayEngine() programs 675 MHz every time it brings the display engine up. Its dynamic clock works
	 *  with Apple's own panel controllers (Camellia, Banksia) only. This replaces the constant, so that the driver's own
	 *  sequence, with the voltage request to the pcode, sets the lower clock, and limits the modes to what it can feed.
	 */
	class CoreDisplayClockLimit: public PatchSubmodule {
		/**
		 *  What initDisplayEngine() programs: the requested clock, or the slowest one with igfxpwr=4
		 */
		const I915::DisplayClock *clock {nullptr};
		
		/**
		 *  igfxpwr=4. The hooks do nothing before `installed`. Everything below runs in the driver's modesets, one at a time
		 */
		bool automatic {false}, installed {false};
		I915::DisplayClockPolicy policy;
		uint32_t logged {0};
		
		/**
		 *  Functions of AppleIntelFramebufferController that are only called
		 */
		uint64_t (*pixelRate)(void *, void *, void *, void *) {nullptr};
		uint32_t (*externalPorts)(void *) {nullptr};
		void (*writeMailbox)(void *, uint32_t, uint32_t) {nullptr};
		
		uintptr_t (*orgEnableClocks)(void *, void *, void *) {nullptr};
		bool (*orgHwRegsNeedUpdate)(void *, IORegistryEntry *, void *, void *, void *) {nullptr};
		static uintptr_t wrapEnableClocks(void *controller, void *framebuffer, void *displayPath);
		static bool wrapHwRegsNeedUpdate(void *controller, IORegistryEntry *framebuffer, void *displayPath, void *crtParams, void *detailedInfo);
		
		bool installAutomatic(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
		/**
		 *  PIPECONF of the pipes A, B and C and, unless `others`, of the eDP transcoder, or-ed: bit 31 is set if one is
		 *  enabled and bit 30 if one still runs
		 */
		static uint32_t pipes(void *controller, bool others);
		bool program(void *controller, const I915::DisplayClock &wanted);
		
		/**
		 *  Replaces AppleIntelFramebufferController::GetCurrentCDClk, which only the checks of a pixel clock and of a
		 *  scaled mode use. Modes are checked at boot already, while the clock of the firmware may still be higher.
		 *
		 *  @note There is no original to call: Lilu copies the first instructions of a function for that, and here they
		 *        address memory relative to where they are.
		 */
		static void wrapGetCurrentCDClk(void *controller, uint64_t *frequency);
		
	public:
		/**
		 *  Called when the driver decides whether a mode needs a complete modeset
		 *
		 *  @return true if it does because the display clock has to change
		 */
		bool needsModeset(void *controller, void *framebuffer, void *displayPath, void *crtParams);
		
		/**
		 *  @return true if the displays may have to be turned off and on for the clock (igfxpwr=4)
		 */
		bool needsDisplayCycle() const { return enabled && automatic; }
		
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modCoreDisplayClockLimit;
	
	/**
	 *  A submodule to fix the calculation of HDMI dividers to avoid the infinite loop
	 */
	class HDMIDividersCalcFix: public PatchSubmodule {
		/**
		 *  Represents the current context of probing dividers for HDMI connections
		 */
		struct ProbeContext {
			/// The current minimum deviation
			uint64_t minDeviation {0};

			/// The current chosen central frequency
			uint64_t central {0};

			/// The current DCO frequency
			uint64_t frequency {0};

			/// The current selected divider
			uint32_t divider {0};

			/// The corresponding pdiv value [P0]
			uint32_t pdiv {0};

			/// The corresponding qdiv value [P1]
			uint32_t qdiv {0};

			/// The corresponding kqiv value [P2]
			uint32_t kdiv {0};
		};
		
		/**
		 *  [Helper] Compute the final P0, P1, P2 values based on the current frequency divider
		 *
		 *  @param context The current context for probing P0, P1 and P2.
		 *  @note Implementation adopted from the Intel Graphics Programmer Reference Manual;
		 *        Volume 12 Display, Page 135, Algorithm to Find HDMI and DVI DPLL Programming.
		 *        Volume 12 Display, Page 135, Pseudo-code for HDMI and DVI DPLL Programming.
		 *  @ref static void skl_wrpll_get_multipliers(p:p0:p1:p2:)
		 *  @seealso Intel Linux Graphics Driver
		 *  https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/tree/drivers/gpu/drm/i915/intel_dpll_mgr.c?h=v5.1.13#n1112
		 */
		static void populateP0P1P2(struct ProbeContext *context);

		/**
		 *  Compute dividers for a HDMI connection with the given pixel clock
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @param pixelClock The pixel clock value (in Hz) used for the HDMI connection
		 *  @param displayPath The corresponding display path
		 *  @param parameters CRTC parameters populated on return
		 *  @return Never used by its caller, so this method might return void.
		 *  @note Method Signature: `AppleIntelFramebufferController::ComputeHdmiP0P1P2(pixelClock:displayPath:parameters:)`
		 */
		static void wrapComputeHdmiP0P1P2(AppleIntelFramebufferController *that, uint32_t pixelClock, void *displayPath, void *parameters);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modHDMIDividersCalcFix;

	/**
	 *  A submodule to support advanced I2C-over-AUX transactions on SKL, KBL and CFL platforms
	 *
	 *  @note LSPCON driver enables this module automatically. This module must be placed after the LSPCON module.
	 *  @note ICL platform does not require this module as it provides native HDMI 2.0 output.
	 */
	class AdvancedI2COverAUXSupport: public PatchSubmodule {
		/**
		 *  Set to true to enable verbose output in I2C-over-AUX transactions
		 */
		bool verbose {false};
		
		/**
		 *  Original AppleIntelFramebufferController::ReadI2COverAUX function
		 *
		 *  @seealso Refer to the document of `wrapReadI2COverAUX()` below.
		 */
		IOReturn (*orgReadI2COverAUX)(void *, IORegistryEntry *, void *, uint32_t, uint16_t, uint8_t *, bool, uint8_t) {nullptr};

		/**
		 *  Original AppleIntelFramebufferController::WriteI2COverAUX function
		 *
		 *  @seealso Refer to the document of `wrapWriteI2COverAUX()` below.
		 */
		IOReturn (*orgWriteI2COverAUX)(void *, IORegistryEntry *, void *, uint32_t, uint16_t, uint8_t *, bool) {nullptr};
		
	public:
		/// MARK: I2C-over-AUX Transaction APIs

		/**
		 *  [Basic] Read from an I2C slave via the AUX channel
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @param framebuffer A framebuffer instance
		 *  @param displayPath A display path instance
		 *  @param address The 7-bit address of an I2C slave
		 *  @param length The number of bytes requested to read and must be <= 16 (See below)
		 *  @param buffer A buffer to store the read bytes (See below)
		 *  @param intermediate Set `true` if this is an intermediate read (See below)
		 *  @param flags A flag reserved by Apple; currently always 0.
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note The number of bytes requested to read cannot be greater than 16, because the burst data size in
		 *        a single AUX transaction is 20 bytes, in which the first 4 bytes are used for the message header.
		 *  @note Passing a `0` buffer length and a `NULL` buffer will start or stop an I2C transaction.
		 *  @note When `intermediate` is `true`, the Middle-of-Transaction (MOT, bit 30 in the header) bit will be set to 1.
		 *        (See Section 2.7.5.1 I2C-over-AUX Request Transaction Command in VESA DisplayPort Specification 1.2)
		 *  @note Similar logic could be found at `intel_dp.c` (Intel Linux Graphics Driver; Linux Kernel)
		 *        static ssize_t intel_dp_aux_transfer(struct drm_dp_aux* aux, struct drm_dp_aux_msg* msg)
		 *  @note Method Signature: `AppleIntelFramebufferController::ReadI2COverAUX(framebuffer:displayPath:address:length:buffer:intermediate:flags:)`
		 *  @note This is a wrapper for Apple's original `AppleIntelFramebufferController::ReadI2COverAUX()` method.
		 *  @seealso See the actual implementation extracted from my reverse engineering research for detailed information.
		 */
		static IOReturn wrapReadI2COverAUX(void *that, IORegistryEntry *framebuffer, void *displayPath, uint32_t address, uint16_t length, uint8_t *buffer, bool intermediate, uint8_t flags);

		/**
		 *  [Basic] Write to an I2C adapter via the AUX channel
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @param framebuffer A framebuffer instance
		 *  @param displayPath A display path instance
		 *  @param address The 7-bit address of an I2C slave
		 *  @param length The number of bytes requested to write and must be <= 16 (See below)
		 *  @param buffer A buffer that stores the bytes to write (See below)
		 *  @param intermediate Set `true` if this is an intermediate write (See below)
		 *  @param flags A flag reserved by Apple; currently always 0.
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note The number of bytes requested to read cannot be greater than 16, because the burst data size in
		 *        a single AUX transaction is 20 bytes, in which the first 4 bytes are used for the message header.
		 *  @note Passing a `0` buffer length and a `NULL` buffer will start or stop an I2C transaction.
		 *  @note When `intermediate` is `true`, the Middle-of-Transaction (MOT, bit 30 in the header) bit will be set to 1.
		 *        (See Section 2.7.5.1 I2C-over-AUX Request Transaction Command in VESA DisplayPort Specification 1.2)
		 *  @note Similar logic could be found at `intel_dp.c` (Intel Linux Graphics Driver; Linux Kernel)
		 *        static ssize_t intel_dp_aux_transfer(struct drm_dp_aux* aux, struct drm_dp_aux_msg* msg)
		 *  @note Method Signature: `AppleIntelFramebufferController::WriteI2COverAUX(framebuffer:displayPath:address:length:buffer:intermediate:)`
		 *  @note This is a wrapper for Apple's original `AppleIntelFramebufferController::WriteI2COverAUX()` method.
		 *  @seealso See the actual implementation extracted from my reverse engineering research for detailed information.
		 */
		static IOReturn wrapWriteI2COverAUX(void *that, IORegistryEntry *framebuffer, void *displayPath, uint32_t address, uint16_t length, uint8_t *buffer, bool intermediate);
	
		/**
		 *  [Advanced] Reposition the offset for an I2C-over-AUX access
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @param framebuffer A framebuffer instance
		 *  @param displayPath A display path instance
		 *  @param address The 7-bit address of an I2C slave
		 *  @param offset The address of the next register to access
		 *  @param flags A flag reserved by Apple. Currently always 0.
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note Method Signature: `AppleIntelFramebufferController::advSeekI2COverAUX(framebuffer:displayPath:address:offset:flags:)`
		 *  @note Built upon Apple's original `ReadI2COverAUX()` and `WriteI2COverAUX()` APIs.
		 */
		static IOReturn advSeekI2COverAUX(void *that, IORegistryEntry *framebuffer, void *displayPath, uint32_t address, uint32_t offset, uint8_t flags);

		/**
		 *  [Advanced] Read from an I2C slave via the AUX channel
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @param framebuffer A framebuffer instance
		 *  @param displayPath A display path instance
		 *  @param address The 7-bit address of an I2C slave
		 *  @param offset Address of the first register to read from
		 *  @param length The number of bytes requested to read starting from `offset`
		 *  @param buffer A non-null buffer to store the bytes
		 *  @param flags A flag reserved by Apple. Currently always 0.
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note Method Signature: `AppleIntelFramebufferController::advReadI2COverAUX(framebuffer:displayPath:address:offset:length:buffer:flags:)`
		 *  @note Built upon Apple's original `ReadI2COverAUX()` and `WriteI2COverAUX()` APIs.
		 */
		static IOReturn advReadI2COverAUX(void *that, IORegistryEntry *framebuffer, void *displayPath, uint32_t address, uint32_t offset, uint16_t length, uint8_t *buffer, uint8_t flags);

		/**
		 *  [Advanced] Write to an I2C slave via the AUX channel
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @param framebuffer A framebuffer instance
		 *  @param displayPath A display path instance
		 *  @param address The 7-bit address of an I2C slave
		 *  @param offset Address of the first register to write to
		 *  @param length The number of bytes requested to write starting from `offset`
		 *  @param buffer A non-null buffer containing the bytes to write
		 *  @param flags A flag reserved by Apple. Currently always 0.
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note Method Signature: `AppleIntelFramebufferController::advWriteI2COverAUX(framebuffer:displayPath:address:offset:length:buffer:flags:)`
		 *  @note Built upon Apple's original `ReadI2COverAUX()` and `WriteI2COverAUX()` APIs.
		 */
		static IOReturn advWriteI2COverAUX(void *that, IORegistryEntry *framebuffer, void *displayPath, uint32_t address, uint32_t offset, uint16_t length, uint8_t *buffer, uint8_t flags);
		
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modAdvancedI2COverAUXSupport;
	
	/**
	 *  A submodule that adds driver support for the onboard LSPCON chip to enable HDMI 2.0 output on SKL, KBL and CFL platforms
	 */
	class LSPCONDriverSupport: public PatchSubmodule {
	public:
		/**
		 *  Original AppleIntelFramebufferController::ReadAUX function
		 */
		IOReturn (*orgReadAUX)(void *, IORegistryEntry *, uint32_t, uint16_t, void *, void *) {nullptr};
		
	private:
		/**
		 *  Original AppleIntelFramebufferController::GetDPCDInfo function
		 *
		 *  @seealso Refer to the document of `wrapGetDPCDInfo()` below.
		 */
		IOReturn (*orgGetDPCDInfo)(void *, IORegistryEntry *, void *) {nullptr};
		
		/**
		 *  User-defined LSPCON chip info for all possible framebuffers
		 */
		FramebufferLSPCON lspcons[MaxFramebufferConnectorCount] {};
		
		/// MARK: Manage user-defined LSPCON chip info for all framebuffers

		/**
		 *  Setup the LSPCON driver for the given framebuffer
		 *
		 *  @param that The opaque framebuffer controller instance
		 *  @param framebuffer The framebuffer that owns this LSPCON chip
		 *  @param displayPath The corresponding opaque display path instance
		 *  @note This method will update fields in `lspcons` accordingly on success.
		 */
		void setupLSPCON(void *that, IORegistryEntry *framebuffer, void *displayPath);

		/**
		 *  [Convenient] Check whether the given framebuffer has an onboard LSPCON chip
		 *
		 *  @param index A **valid** framebuffer index; Must be less than `MaxFramebufferConnectorCount`
		 *  @return `true` if the framebuffer has an onboard LSPCON chip, `false` otherwise.
		 */
		bool hasLSPCON(uint32_t index) {
			return lspcons[index].hasLSPCON;
		}

		/**
		 *  [Convenient] Check whether the given framebuffer already has LSPCON driver initialized
		 *
		 *  @param index A **valid** framebuffer index; Must be less than `MaxFramebufferConnectorCount`
		 *  @return `true` if the LSPCON driver has already been initialized for this framebuffer, `false` otherwise.
		 */
		bool hasLSPCONInitialized(uint32_t index) {
			return lspcons[index].lspcon != nullptr;
		}

		/**
		 *  [Convenient] Get the non-null LSPCON driver associated with the given framebuffer
		 *
		 *  @param index A **valid** framebuffer index; Must be less than `MaxFramebufferConnectorCount`
		 *  @return The LSPCON driver instance.
		 */
		LSPCON *getLSPCON(uint32_t index) {
			return lspcons[index].lspcon;
		}

		/**
		 *  [Convenient] Set the non-null LSPCON driver for the given framebuffer
		 *
		 *  @param index A **valid** framebuffer index; Must be less than `MaxFramebufferConnectorCount`
		 *  @param lspcon A non-null LSPCON driver instance associated with the given framebuffer
		 */
		void setLSPCON(uint32_t index, LSPCON *lspcon) {
			lspcons[index].lspcon = lspcon;
		}

		/**
		 *  [Convenient] Get the preferred LSPCON mode for the given framebuffer
		 *
		 *  @param index A **valid** framebuffer index; Must be less than `MaxFramebufferConnectorCount`
		 *  @return The preferred adapter mode.
		 */
		LSPCON::Mode getLSPCONPreferredMode(uint32_t index) {
			return lspcons[index].preferredMode;
		}
		
		/**
		 *  [Wrapper] Retrieve the DPCD info for a given framebuffer port
		 *
		 *  @param that The hidden implicit `this` pointer
		 *  @param framebuffer A framebuffer instance
		 *  @param displayPath A display path instance
		 *  @return `kIOReturnSuccess` on success, other values otherwise.
		 *  @note This is a wrapper for Apple's original `AppleIntelFramebufferController::GetDPCDInfo()` method.
		 *        Used to inject code to initialize the driver for the onboard LSPCON chip.
		 */
		static IOReturn wrapGetDPCDInfo(void *that, IORegistryEntry *framebuffer, void *displayPath);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void deinit() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modLSPCONDriverSupport;
	
	/**
	 *  The LSPCON driver requires access to I2C-over-AUX transaction APIs
	 */
	friend class LSPCON;
	
	class RPSControlPatch;
	class InterruptRPS;
	class DisplayFilters;
	class PcodeClient;
	class DMCLoader;
	class GTPower;

	/**
	 *  igfxrpsc=7: the RPS of Linux i915 4.19 on the PM interrupts of the GT. The policy, the page flips and the limits
	 *  of the user come from RPSControlPatch, which also drives the GT until this does
	 */
	class InterruptRPS {
		friend class RPSControlPatch;
		// rps-control=7: i915 4.19 RPS, driven by the PM interrupts of the GT. It is mode 6 for everything else,
		// and the sampled policy of mode 6 drives the GT until the first submission and if no interrupt arrives
		bool linuxIrq {false}, irqDead {false}, irqParked {true};
		RPSGovernor irqGovernor;
		// The zone whose thresholds the registers hold
		uint8_t irqZone {RPSGovernor::LowPower};
		IOLock *irqLock {nullptr};
		thread_call_t irqCall {nullptr}, irqTick {nullptr};
		void *irqAccelerator {nullptr};
		void (*irqInterruptLock)(void *) {nullptr};
		void (*irqInterruptUnlock)(void *) {nullptr};
		// *lastWake as of the last sleep and as of the last irqStep
		uint64_t irqSleepStamp {UINT64_MAX}, irqWakeSeen {0};
		// For the DEBUG report: how far the interrupt path got
		[[maybe_unused]] const char *irqRoute {"graphics kext not reached"};
		uint32_t irqFilterCalls {0}, irqSteps {0}, irqSleeps {0}, irqIMR {0}, irqIER {0};
		void (*irqForceWake)(void *, bool, uint32_t) {nullptr};
		mach_vm_address_t orgProcessInterrupt {0}, orgInitBridge {0}, orgBridgeSleep {0}, orgUpdateThresholds {0}, orgPMHandler {0};
		// Set in the interrupt filter and by submissions, taken by irqWork
		uint32_t irqEvents {0}, irqSubmitted {0};
		// The request in 16.67 MHz units, 0 while this mode does not drive the GT, and the one a parked GT resumes with
		uint32_t irqRatio {0}, irqResume {0};
		// Requests of others found in RPNSWREQ and replaced
		uint32_t irqReplaced {0};
		// The range of the last request, minimum in the upper half
		uint32_t irqRange {0};
		uint32_t actualMHz();
		// Down, up and down timeout interrupts seen
		uint32_t irqCounts[3] {}, irqDeadTicks {0}, irqRc6 {0};
		// Boosts: waits for work the GPU has not started, and until when a flip waiting for the GPU is late
		uint32_t irqWaiters {0}, irqWaitBoosts {0}, irqLateBoosts {0};
		uint64_t irqLateUntil {0};
		// The head of each display pipe's flip queue and since when it waits
		uint32_t irqHead[4] {};
		uint64_t irqHeadSince[4] {};
		mach_vm_address_t orgWaitForStamp {0}, orgEventInterrupt {0};
		static IOReturn waitForStamp(void *that, int32_t index, uint32_t stamp, uint32_t *result);
		static void eventInterrupt(void *that);
		uint64_t irqRc6At {0}, irqPublishAt {0};
		static bool processInterrupt(void *that);
		static bool initBridge(void *that, void *accelerator, void *service);
		static void pmHandler(void *that, uint32_t index);
		static void bridgeSleep(void *that);
		static void updateThresholds(void *that, uint32_t index);
		static void irqWork(thread_call_param_t param, thread_call_param_t);
		void irqStep();
	public:
		// Whether igfxrpsc=7 writes the GT frequency request itself
		bool drivesGT() const { return __atomic_load_n(&irqRatio, __ATOMIC_ACQUIRE) != 0; }
		// igfxfw=1: a submission to GuC, true while the interrupts of igfxrpsc=7 drive the clock
		bool gucSubmitted();
		/**
		 *  IOAcceleratorFamily2 is loaded: the boosts of igfxrpsc=7
		 */
		void processAccelKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
	};

	/**
	 *  What the framebuffer writes for PSR, DC states and the eDP link: filtered for igfxpwr=16, 32 and 64, else reported
	 */
	class DisplayFilters {
		friend class RPSControlPatch;
		// igfxpwr=16/32/64: filters on the Apple framebuffer's PSR and DC state writes
		static constexpr uint32_t PSR1Control = 0x6F800;   // EDP_PSR_CTL, bit 31 enables PSR1
		static constexpr uint32_t PSR2Control = 0x6F900;   // EDP_PSR2_CTL, bit 31 enables PSR2
		bool displayPolicy {false};
		bool displayPolicyRegistered {false};
		// igfxpwr=4096: the eDP link the framebuffer trains (DDI_BUF_CTL_A port width, DPLL_CTRL1 link rate of DPLL0,
		// the eDP transcoder's DATA_M1/N1 = share of the link the mode uses) and the lowest link that would carry it
		static constexpr uint32_t DDIBufferA = 0x64000, DPLLControl1 = 0x6C058;
		static constexpr uint32_t EDPDataM1 = 0x6F030, EDPDataN1 = 0x6F034;
		uint32_t linkSignature {0};
		static void observeLink(void *controller, uint32_t address, uint32_t value);
		MMIOWriteInjectionDescriptor dDDIBuffer {DDIBufferA, observeLink};
		// igfxpwr=512: which PSR enables the Apple framebuffer wrote (bit 0 PSR1, bit 1 PSR2)
		uint32_t psrSeen {0};
		static void filterPSR(void *controller, uint32_t address, uint32_t value);
		// Debug observation (igfxpwr=1): how often the framebuffer wrote each DC_STATE_EN request (bits 1:0) and the last full value
		uint32_t dcApple[4] {}, dcAppleLast {UINT32_MAX};
		static void filterDCState(void *controller, uint32_t address, uint32_t value);
		MMIOWriteInjectionDescriptor dPSR1 {PSR1Control, filterPSR};
		MMIOWriteInjectionDescriptor dPSR2 {PSR2Control, filterPSR};
		MMIOWriteInjectionDescriptor dDCState {DCStateEnable, filterDCState};
	public:
		static constexpr uint32_t DCStateEnable = 0x45504; // DC_STATE_EN, bits 1:0 = 1 up to DC5, 2 up to DC6
	};

	/**
	 *  What WhateverGreen asks the pcode for, next to Apple's driver: SAGV, the ring frequency table and the efficient
	 *  frequency, and IPC, which depends on the memory latency the pcode reports
	 */
	class PcodeClient {
		friend class RPSControlPatch;
		friend class InterruptRPS; // takes the efficient frequency
		// igfxpwr=2048: what the framebuffer writes to the SAGV control of the pcode mailbox (read-only).
		// i915 skl_watermark.c: GEN6_PCODE_MAILBOX 0x138124 (bit 31 ready, bits 7:0 command), GEN6_PCODE_DATA 0x138128,
		// GEN9_PCODE_SAGV_CONTROL 0x21 with GEN9_SAGV_ENABLE 3 / GEN9_SAGV_DISABLE 0
		static constexpr uint32_t PcodeMailbox = 0x138124, PcodeData = 0x138128;
		PcodeArbiter pcode;
		uint32_t pcodeData {UINT32_MAX}, sagvSeen {0};
		// Debug observation (igfxpwr=1): the pcode mailbox commands the framebuffer used (bit n = command n < 64) and the
		// writes of command 0x22 by data (0, 1, other): Apple's DC6 control with dc6config 2 and 3 goes through it
		uint64_t pcodeSeen {0};
		uint32_t dc6Mailbox[3] {};
		static void observePcode(void *controller, uint32_t address, uint32_t value);
		// igfxpwr=8192: SAGV as in i915 skl_sagv_enable/skl_sagv_disable. Enabled while at most one pipe
		// is active and not interlaced, disabled otherwise. The framebuffer's own SAGV control writes make WhateverGreen
		// leave SAGV alone. GEN6_PCODE_DATA1 0x13812C; the mailbox error code is in bits 7:0 after the pcode answers.
		static constexpr uint32_t PcodeData1 = 0x13812C;
		bool sagv {false};
		uint32_t sagvStandDown {0}, sagvBusy {0}, sagvState {0}; // state: 0 unknown, 1 enabled, 2 disabled
		// hold: not enabled before this time, because the framebuffer is turning a pipe on
		uint64_t sagvKey {UINT64_MAX}, sagvNext {0}, sagvHold {0};
		const char *sagvLogged {nullptr}, *sagvPublished {nullptr};
		void setSAGVStatus(const char *status);
		void manageSAGV();
		void checkSAGVKey(uint64_t key);
		// native: called inside Apple's own register write, see nativeReadRegister32
		const char *pcodeRequest(void *controller, uint32_t command, uint32_t &data, bool native = false);
		const char *pcodeSAGV(void *controller, bool enable, bool native = false);
		// i915 turns SAGV off before it enables a pipe; the poll in manageSAGV() would only follow up to a second later
		static constexpr uint32_t PipeConfA = 0x70008, PipeConfB = 0x71008, PipeConfC = 0x72008, PipeConfEDP = 0x7F008;
		static void filterPipeConf(void *controller, uint32_t address, uint32_t value);
		void prepareSAGV(void *controller);
		// i915 skl_crtc_can_enable_sagv(): the watermark levels the framebuffer enabled must tolerate the SAGV block time
		static constexpr uint32_t PcodeReadMemLatency = 0x6, SagvBlockTimeUs = 30; // Gen9 except Geminilake
		uint8_t wmLatency[8] {}; // memory latency of the watermark levels in microseconds (pcode)
		bool wmLatencyValid {false};
		uint32_t wmLast {UINT32_MAX};
		enum WmCheck { WmAllow, WmDeny, WmUnknown };
		WmCheck sagvWatermarks(void *controller, unsigned pipe, unsigned &level, unsigned &latency);
		MMIOWriteInjectionDescriptor dPcodeMailbox {PcodeMailbox, observePcode};
		MMIOWriteInjectionDescriptor dPcodeData {PcodeData, observePcode};
		MMIOWriteInjectionDescriptor dPcodeData1 {PcodeData1, observePcode};
		MMIOWriteInjectionDescriptor dPipeConfA {PipeConfA, filterPipeConf};
		MMIOWriteInjectionDescriptor dPipeConfB {PipeConfB, filterPipeConf};
		MMIOWriteInjectionDescriptor dPipeConfC {PipeConfC, filterPipeConf};
		MMIOWriteInjectionDescriptor dPipeConfEDP {PipeConfEDP, filterPipeConf};
		// igfxpwr=524288: i915 gen6_update_ring_freq(), once per wake and GT reset
		static constexpr uint32_t PcodeWriteRingTable = 0x8, PcodeReadRingTable = 0x9;
		bool ringTable {false}, ringFailed {false};
		uint32_t ringBusy {0}, ringDone {0}, ringRatio {0}, ringBefore {UINT32_MAX}, ringRejected {0}, ringTimeouts {0}, ringLogged {0};
		uint64_t ringKey {UINT64_MAX}, ringNext {0};
		void programRingTable();
		// igfxpwr=4194304: i915 gen6_rps_init() asks the pcode for the efficient frequency. 0 not known yet, otherwise
		// RatioKnown and the ratio, or RatioFailed (i915 uses the fused RP1 then)
		static constexpr uint32_t PcodeEfficientRatio = 0x1A, RatioKnown = 1U << 16, RatioFailed = 1U << 17;
		bool efficient {false};
		uint32_t efficientRatio {0}, efficientBusy {0}, efficientTimeouts {0};
		uint64_t efficientNext {0};
		void readEfficientRatio();
		// igfxpwr=131072: isochronous priority control, i915 skl_watermark_ipc_init(). Only with equal memory channels, and
		// only with watermarks for 4 us more memory latency (Display WA #1141). Apple's driver gets the higher latency
		// when it reads it from the pcode; IPC stays off until it did and wrote watermarks with it.
		static constexpr uint32_t DisplayArbiter2 = 0x45004, DisplayArbiter2IPC = 1U << 3; // DISP_ARB_CTL2, DISP_IPC_ENABLE
		static constexpr uint32_t MemoryChannel0 = 0x14500C, MemoryChannel1 = 0x145010; // MAD_DIMM_CH0, MAD_DIMM_CH1
		static constexpr uint32_t PlaneWatermarkA = 0x70240, PlaneWatermarkB = 0x71240, PlaneWatermarkC = 0x72240; // plane 1, level 0
		bool ipc {false}, ipcRegistered {false}, ipcOurs {false}, ipcFailed {false};
		uint32_t ipcBusy {0}, ipcMemory {0}, ipcWant {0}; // memory: 0 not known, 1 symmetric, 2 not. want: 0 leave, 1 set, 2 clear
		uint32_t latencyRequest {0};	// what the last pcode command of Apple's driver was: 1 and 2 the memory latency sets
		uint32_t latencyRaised {0};		// bits 0 and 1: the sets Apple's driver received with the higher latency
		uint32_t latencyZeroStart {0};	// level 0 reads 0
		uint32_t ipcPipes {0};			// pipes with a watermark written after that
		uint64_t ipcKey {UINT64_MAX}, ipcNext {0};
		const char *ipcLogged {nullptr};
		uint32_t memoryChannels(void *controller);
		void manageIPC();
		static void keepIPC(void *controller, uint32_t address, uint32_t value);
		static void observeWatermark(void *controller, uint32_t address, uint32_t value);
		MMIOWriteInjectionDescriptor dDisplayArbiter2 {DisplayArbiter2, keepIPC};
		MMIOWriteInjectionDescriptor dPlaneWatermarkA {PlaneWatermarkA, observeWatermark};
		MMIOWriteInjectionDescriptor dPlaneWatermarkB {PlaneWatermarkB, observeWatermark};
		MMIOWriteInjectionDescriptor dPlaneWatermarkC {PlaneWatermarkC, observeWatermark};
	public:
		// Apple's read of the pcode data register: the memory latency with 4 us more while IPC is to be used
		uint32_t filterPcodeData(void *controller, uint32_t value);
		static constexpr uint32_t PcodeDataRegister = PcodeData;
	};

	/**
	 *  -igfxdmc: load the DMC firmware when the display engine lost it
	 */
	class DMCLoader {
		friend class RPSControlPatch;
		// -igfxdmc / enable-dmc-load: i915 intel_dmc.c for the display engine that lost its DMC firmware (DC5/DC6 need it).
		// Kaby, Coffee and Comet Lake use i915/kbl_dmc_ver1_04.bin (CSS header, package header, DMC header v1, payload),
		// read from a file once the root volume is up. The load happens only while the DMC shows no sign of life
		// (DMC_SSP_BASE and DMC_HTP_SKL both read zero) and DC_STATE_EN is 0
		bool dmc {false};
		uint32_t dmcFile {0}, dmcBusy {0}, dmcAttempts {0}; // file: 0 not read, 1 reading, 2 ready, 3 refused
		// attempts: loads in a row after which the firmware was not seen running. ours: WhateverGreen loaded what runs now
		bool dmcOurs {false};
		uint32_t dmcLoadsLogged {0};
		uint64_t dmcKey {UINT64_MAX}, dmcNext {0}, dmcReadNext {0};
		void *dmcCall {nullptr};
		uint8_t *dmcImage {nullptr};
		const uint32_t *dmcPayload {nullptr};
		uint32_t dmcPayloadDwords {0}, dmcMmioCount {0}, dmcMmioAddr[8] {}, dmcMmioData[8] {};
		// Last reading error in the log: a missing file is looked for again every 30 s
		const char *dmcReadLogged {nullptr};
		char dmcPath[256] {};
		const char *dmcLogged {nullptr};
		uint64_t dmcDebugKey {UINT64_MAX}; // powerKey() under which DC_STATE_DEBUG was last set
		static constexpr uint32_t DMCProgram = 0x80000, DMCSspBase = 0x8F074, DMCHtp = 0x8F004, DCStateDebug = 0x45520;
		static void readDMC(thread_call_param_t param0, thread_call_param_t);
		const char *parseDMC(const uint8_t *data, size_t size);
		const char *loadDMC(void *controller);
		void manageDMC();
	};

	/**
	 *  Registers of the GT that Linux i915 programs and Apple's driver leaves: power gating, two workarounds, RC6, RPS, TLB
	 */
	class GTPower {
		friend class RPSControlPatch;
		// igfxpwr=1024: coarse render/media power gating (GEN9_PG_ENABLE) on top of Apple's RC6, KBL/CFL/CML
		bool gating {false};
		uint32_t gatingBusy {0};
		uint64_t gatingKey {UINT64_MAX}, gatingNext {0};
		const char *gatingStatus {nullptr}, *gatingLogged {nullptr};
		bool gatingOurs {false};
		const char *programPowerGating(void *controller);
		void tryPowerGating();
		void reportPowerGating();
		// igfxpwr=32768 and 65536: two bits i915 sets on every Kaby, Coffee and Comet Lake. The first is a display
		// register, checked from the PM notification; the second is in the blitter ForceWake range, checked while the
		// driver holds that domain. When switched off, igfxpwr=1 (Debug) still reads and reports them.
		struct Workaround {
			const char *name, *property;
			RegisterBit value;
			bool active {false};
			uint32_t busy {0}, reports {0}, reported {0}, logged {0};
			constexpr Workaround(const char *name, const char *property, uint32_t reg, uint32_t bit) :
				name(name), property(property), value(reg, bit) {}
		};
		static constexpr uint32_t ChickenDCPR1 = 0x46430, FBCLLCReadControl = 0x9044;
		Workaround chickenDCPR {"WaEnableChickenDCPR", "weg-wa-chicken-dcpr", ChickenDCPR1, 1U << 13}; // MASK_WAKEMEM
		Workaround rc6Latency {"WAC6entrylatency", "weg-wa-rc6-entry-latency", FBCLLCReadControl, 1U << 30}; // FBC_LLC_FULLY_OPEN
		bool chickenDCPRRegistered {false};
		uint64_t workaroundRetry {0}, workaroundRecheck {0};
		void checkWorkaround(Workaround &wa);
		void reportWorkaround(Workaround &wa);
		static void keepChickenDCPR(void *controller, uint32_t address, uint32_t value);
		MMIOWriteInjectionDescriptor dChickenDCPR {ChickenDCPR1, keepChickenDCPR};
		// igfxpwr=262144, 1048576 and 2097152: registers i915 programs in gen9_rc6_enable(), gen9_rps_enable() and
		// gtt_write_workarounds(). All of them are in the blitter (GT) ForceWake range and are checked while
		// the driver holds that domain. When switched off, igfxpwr=1 (Debug) still reads and reports them.
		struct GTDefaults {
			const char *name, *property;
			RegisterSet set;
			bool active {false};
			uint32_t reports {0}, reported {0}, logged {0};
		};
		static constexpr unsigned RC6ThresholdEntry = 3;
		GTDefaults rc6Defaults {"RC6 timers", "weg-rc6-timers", {{
			{0xA09C, 54U << 16, UINT32_MAX}, // GEN6_RC6_WAKE_RATE_LIMIT
			{0xA0A8, 125000, UINT32_MAX},    // GEN6_RC_EVALUATION_INTERVAL, 160 ms
			{0xA0AC, 25, UINT32_MAX},        // GEN6_RC_IDLE_HYSTERSIS, 32 us
			{0xA0B8, 37500, UINT32_MAX}      // GEN6_RC6_THRESHOLD, 48 ms of an evaluation interval
		}, 4}};
		GTDefaults rpsDefaults {"RPS defaults", "weg-rps-defaults", {{
			{0xA00C, 0, 0xFF800000},         // GEN6_RC_VIDEO_FREQ, bits 31:23 (the fused RP1)
			{0xA070, 10, UINT32_MAX}         // GEN6_RP_IDLE_HYSTERSIS
		}, 2}};
		GTDefaults tlbDefaults {"GPGPU TLB share", "weg-gpgpu-tlb", {{
			{0x4DD4, 0x67F1427F, UINT32_MAX} // GEN8_L3_LRA_1_GPGPU, WaIncreaseDefaultTLBEntries
		}, 1}};
		uint32_t gtDefaultsBusy {0};
		// How RC_CONTROL counts idle time: 0 not known, 1 evaluation intervals (as i915), 2 a timeout
		uint32_t rc6CountMode {0};
		bool gtDefaults() const { return rc6Defaults.active || rpsDefaults.active || tlbDefaults.active; }
		void checkGTDefaults();
		void reportGTDefaults(GTDefaults &group);
	};

	/**
	 *  A submodule that patches RPS control for all command streamers
	 */
	class RPSControlPatch: public PatchSubmodule {
		friend class InterruptRPS;
		friend class DisplayFilters;
		friend class PcodeClient;
		friend class DMCLoader;
		friend class GTPower;
		// The fused RP limits belong to the built-in GPU and survive power transitions.
		uint64_t rpCaps {0};
		uint32_t readCaps(void *controller);
		bool sustainedSubmissions(uint64_t now);
		bool samplingLoad {false};
		uint64_t burstStart {0};

		/**
		 *  rps-control mode: 1 boosts to RP0 only while command submissions arrive back to back (busy GPU),
		 *  2 always requests RP0 (legacy behaviour)
		 */
		uint32_t mode {0};

		/**
		 *  Time of the previous submission notification and the maximum gap that still counts as busy
		 */
		uint64_t lastNotify {0};
		uint64_t busyInterval {0};

		struct Event;
		uint32_t counterGeneration {0}, counterTicks {0};
		uint64_t counterTime {0};
		void trackCounter(uint32_t ticks, uint64_t now);
		unsigned hardwareBusy(uint64_t now, uint32_t heldMask = 0);
		bool measurementStarted {false};
		uint64_t submissionEpoch {0};
		uint64_t lastHeldSample {0};
		void (*orgObservedWake)(void *, bool, uint32_t, uint32_t) {nullptr};
		static void observeWake(void *, bool, uint32_t, uint32_t);

		void refreshPolicy();
		int externalPower(uint64_t now);
		// igfxrpsc=5: cached AC state (-1 unknown, 0 battery, 1 AC), only touched by the reporting worker
		uint32_t resetGeneration {0}, busyGeneration {0};
		uint32_t lastDownWindow {0}, lastIdle {0};
		bool packageSensor {false};
		uint32_t acGeneration {0}, acConsumed {0}, policyGeneration {0};
		// Set by a battery notification, consumed by the reporting worker
		uint32_t acDirty {0};
		IONotifier *acNotifier {nullptr};
		IOService *acProvider {nullptr};
		static IOReturn powerChanged(void *, void *, UInt32, IOService *, void *, vm_size_t);
		int acState {-1};
		uint64_t acCheckedAt {0}, acCheckInterval {0}, acEpoch {0};
		// 0 native, 1 middle tier, 2 maximum. Updated by the reporting worker.
		static constexpr unsigned BatteryPolicy = 1U << 8;
		uint32_t policyLimit {0}, measuredTier {0};
		// igfxrpsc=6: i915 frequency policy, touched only by the busy sampler; its last ratio and when it was set
		RPSGovernor governor;
		// The up evaluation intervals of its zones, in absolute time
		uint64_t governorIntervals[3] {};
		// The start of the last page flip of any display, and how long a flip counts as under way. i915 marks a flip from
		// its preparation, before the frame is rendered, until the vblank after it. Here only the flip itself is seen, so it
		// counts for two frames of 60 Hz: its own way to the screen and the rendering of the next frame
		bool flips {false};
		uint64_t lastFlip {0}, flipTime {0};
		IOReturn (*orgPerformFlip)(void *, void *, unsigned long long, void *) {nullptr};
		static IOReturn wrapPerformFlip(void *framebuffer, void *transaction, unsigned long long id, void *params);
		uint32_t governorRatio {0};
		uint64_t governorAt {0};
		// The ratio may go below Apple's request only when a measured load or an idle GT backs it
		static constexpr unsigned GovernorStrict = 1U << 8;
		bool governorStrict {false};
		// -igfxflipboost: the policy's top ratio while the next frame of an animation is late and the GPU was busy
		static constexpr uint32_t FlipBoostLoad = 750;
		bool flipBoost {false}, governorBusy {false};
		uint32_t governorTop {0}, flipBoosts {0};
		uint64_t boostedFlip {0};
		FlipTracker animation;
		// Apple's last requested ratio, for the DEBUG report
		[[maybe_unused]] uint32_t appleRatio {0};
		// debug.weg_gt_min_mhz and weg_gt_max_mhz, 0: no limit
		uint32_t userMinMHz {0}, userMaxMHz {0};
	public:
		// Whether requests go to the pcode besides those of SAGV: Apple's own have to be seen then
		bool usesPcode() const { return pcodeClient.ringTable || pcodeClient.efficient; }
	private:
		void registerSysctls();
		void limitRequest(uint32_t &freq);
		static int pmNotify(unsigned int a0, unsigned int a1, unsigned long long *a2, unsigned int *freq);

		// arg2: 0 the floor, 1 the cap, 2 the actual clock
		static int sysctlClock(struct sysctl_oid *oid, void *arg1, int arg2, struct sysctl_req *req);
		uint64_t policyAt {0}, previousBusySample {0};
		int (*thermalMsr)(uint32_t, uint32_t *, uint32_t *) {nullptr};
		uint64_t busySamplePeriod {0}, busyNext {0}, busyPublish {0}, busyUntil {0};
		// busyStreak: samples in a row at the RP0 threshold (up to 3); holdStreak: at the middle threshold (up to 2)
		unsigned busyStreak {0}, holdStreak {0};
		uint32_t lastWindow {0}, lastBusy {0};
		// RC6 residency (uncore, readable without ForceWake) at the previous load sample
		uint32_t busyRc6 {0};
		uint64_t busyRc6At {0};
		// diagnostics: the 5 s telemetry tick runs (igfxpwr=1, 8 or 256). observe: RC6 residency and display
		// register observations are published (igfxpwr=1 or 256). Bits 2 and 4 alone publish nothing at runtime.
		bool diagnostics {false}, observe {false};
		uint64_t sampleTime {0}, sampleWall {0}, telemetryInterval {0}, nextTelemetry {0};
		[[maybe_unused]] uint32_t sampleTicks {0};
		uint64_t deferBoostUntil {0};
		int (*readMsr)(uint32_t, uint32_t *, uint32_t *) {nullptr};
		void sampleTelemetry(void *controller);
		void publishTelemetry(const Event &event);
		void sampleEPP();
		enum { DisplayRegisterCount = 8 };
		[[maybe_unused]] uint64_t displayValues[DisplayRegisterCount] {};
		uint32_t seenDisplay {0};
		// DC_STATE_EN, the DMC DC3->DC5 / DC5->DC6 counters, DMC_HTP_SKL and DMC_SSP_BASE, read by WhateverGreen itself (Apple's driver does not read them)
		[[maybe_unused]] uint32_t dcSample[6] {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
		// CDCLK_CTL, read by WhateverGreen itself with the registers above
		[[maybe_unused]] uint32_t cdclkSample {UINT32_MAX};
		// HSW_PWR_WELL_CTL1..4 (BIOS, driver, KVMR, debug) now and the last time DC_STATE_EN allowed DC5/DC6
		[[maybe_unused]] uint32_t pwSample[4] {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
		[[maybe_unused]] uint32_t pwAllowed[4] {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
		// PIPECONF_A, PIPECONF_EDP, TRANS_DDI_FUNC_CTL_EDP, DDI_BUF_CTL_A and PLANE_CTL_1_A (bit 31 = enabled) the last time DC_STATE_EN allowed DC5/DC6
		[[maybe_unused]] uint32_t enginesAllowed[6] {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
		// samples still to hide after a wake: the DMC firmware is reloading and these registers return junk
		[[maybe_unused]] uint32_t dcHide {0};
		const uint64_t *lastWake {nullptr};
		uint64_t telemetryEpoch {0}, eppEpoch {0};
		[[maybe_unused]] uint64_t publishedEpoch {0};
		bool currentEPP() const {
			return callbackIGFX->lifecycle ? callbackIGFX->token() == __atomic_load_n(&eppEpoch, __ATOMIC_ACQUIRE) :
				!lastWake || __atomic_load_n(lastWake, __ATOMIC_RELAXED) == __atomic_load_n(&eppEpoch, __ATOMIC_ACQUIRE);
		}
		[[maybe_unused]] uint32_t lastClock {UINT32_MAX};
		// igfxpwr=8: while the CPU's HWP EPP prefers performance, boost after one busy interval
		uint64_t fastBoostUntil {0};
		// Any of the options above that needs the pcode mailbox or a notification
		// igfxdpst looks at the picture after the GPU worked, which the PM notification tells
		bool dpst {false};
		// Everything else that needs the PM notification and the register access of this submodule
		bool linuxDefaults() const { return gtPower.gtDefaults() || usesPcode() || pcodeClient.ipc || dpst; }
		void snapshotDisplay(void *controller);
		uint64_t rc6CheckInterval {0};
		uint64_t rc6NextCheck {0};
		void *rc6LogCall {nullptr};
		// Only the sampler may access the snapshot. Bit 1 permanently closes admission.
		uint32_t rc6Sampler {0};
		struct Event { uint32_t kind, v0, v1, v2; uint64_t epoch; uint32_t generation; };
		Event logQueue[8] {};
		unsigned logHead {0}, logCount {0};
		bool logScheduled {false};
		IOSimpleLock *logLock {nullptr};
		void sampleRC6(uint64_t now);
		void reportEvent(const Event &event);
		void checkRC6();

		/**
		 *  igfxgtfloor: cap for the GPU minimum frequency (in 50 MHz units) that AGPM requests in GuC mode
		 *  through doPMWork (kIOAGPMGT2Floor / kIOAGPMGT3Floor), 0 when disabled
		 */
		uint32_t gtFloorCap {0};
		uint32_t gtFloorLogged {0};

		/**
		 *  IGPU device: the RPS, RC6 and GT floor state is published there as weg-* properties, because early
		 *  boot kernel log messages are often missing from the unified log
		 */
		IORegistryEntry *igpu {nullptr};

		friend class DPCDMaxLinkRateFix; // reportPanelPSR() publishes its result through this submodule
		void publish(const char *key, uint32_t value);
		void publish(const char *key, const char *value);
		void unpublish(const char *key);
		IOReturn (*orgDoPMWork)(void *, uint32_t, void *, void *, void *) {nullptr};
		static IOReturn wrapDoPMWork(void *controller, uint32_t cmd, void *arg1, void *arg2, void *arg3);

		bool postRC6Event(uint32_t event, uint32_t v0, uint32_t v1 = 0, uint32_t v2 = 0);
		static void logRC6(void *param0, void *param1);

		bool patchRCSCheck(mach_vm_address_t& start);
		int (*orgPmNotifyWrapper)(unsigned int, unsigned int, unsigned long long *, unsigned int *) {nullptr};
		static int wrapPmNotifyWrapper(unsigned int, unsigned int, unsigned long long *, unsigned int *);
		
	public:
		InterruptRPS interruptRPS;
		DisplayFilters displayFilters;
		PcodeClient pcodeClient;
		DMCLoader dmcLoader;
		GTPower gtPower;

		/**
		 *  True if this fix is available for the current Intel platform
		 */
		bool available {false};
		void observeDisplayRead(uint32_t address, uint32_t value, uint64_t epoch);
		uint32_t currentGeneration() const { return __atomic_load_n(&resetGeneration, __ATOMIC_ACQUIRE); }
		/**
		 *  Changes whenever the GPU may have lost what WhateverGreen programmed: with the power generation, at a GT
		 *  reset and with the kernel's wake time. Without -igfxpmlifecycle the first two need not change over a sleep.
		 */
		uint64_t powerKey(uint64_t epoch) const {
			const uint64_t wake = lastWake ? __atomic_load_n(lastWake, __ATOMIC_RELAXED) : 0;
			return (epoch << 16) ^ currentGeneration() ^ (wake * 0x9E3779B97F4A7C15ULL);
		}
		void invalidatePower();
		void observedReset() {
			__atomic_fetch_add(&resetGeneration, 1U, __ATOMIC_ACQ_REL);
		}
		bool wantsWakeHook() const { return observe || mode >= 3 || gtPower.gating || gtPower.rc6Latency.active || gtPower.gtDefaults(); }
		void wakeRequest(bool set, uint32_t domains, uint32_t context);
		uint32_t lastGTReleaseAck {UINT32_MAX};
		// Most EUs seen powered since boot, Debug builds only
		uint32_t euAwakeMax {0};

		~RPSControlPatch() override { deinit(); }
		
		/**
		 *  A page flip starts. PanelDRRS hooks the same function and calls this from there when it is on.
		 */
		void flipped(const void *framebuffer) {
			if (!flips)
				return;
			const uint64_t now = mach_absolute_time();
			animation.flip(now, framebuffer);
			__atomic_store_n(&lastFlip, now, __ATOMIC_RELEASE);
		}
		
		// MARK: Patch Submodule IMP
		void init() override;
		void deinit() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
		void processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modRPSControlPatch;
	
	/**
	 *  A submodule that fixes the kernel panic due to a rare force wake timeout on KBL and CFL platforms.
	 */
	class ForceWakeWorkaround: public PatchSubmodule {
		void (*orgForceWake)(void *, bool, uint32_t, uint32_t) {nullptr};
		uint32_t fallbackDomains {0};
		static bool pollRegister(void *controller, uint32_t reg, uint32_t val, uint32_t mask, uint64_t deadline);
		static bool forceWakeWaitAckFallback(void *controller, uint32_t domain, uint32_t val, uint32_t mask, uint64_t deadline);
		static void forceWake(void *, bool set, uint32_t dom, uint32_t);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modForceWakeWorkaround;
	
	/**
	 *  A submodule that applies patches based on the framebuffer index
	 */
	class FramebufferModifer: public PatchSubmodule {
	protected:
		/**
		 *  Indices of framebuffers to be patched
		 */
		uint8_t fbs[sizeof(uint64_t)] {};

		/**
		 *  Check whether the given framebuffer is in the list
		 */
		bool inList(IORegistryEntry* fb) {
			uint32_t idx;
			if (AppleIntelFramebufferExplorer::getIndex(fb, idx))
				for (auto i : fbs)
					if (i == idx)
						return true;
			return false;
		}
		
	public:
		/**
		 *  `True` if this patch is supported on the current platform
		 */
		bool supported {false};
		
		/**
		 *  `True` if the current platform is Skylake
		 */
		bool legacy {false};
		
		/**
		 *  `True` if patch behavior should be overridden
		 */
		bool customised {false};
	};
	
	/**
	 *  A submodule to ensure that each modeset operation is a complete one
	 */
	class ForceCompleteModeset: public FramebufferModifer {
		/**
		 *  Original AppleIntelFramebufferController::hwRegsNeedUpdate function
		 */
		bool (*orgHwRegsNeedUpdate)(void *, IORegistryEntry *, void *, void *, void *) {nullptr};
		
		/**
		 *  Wrapper to force a complete modeset
		 */
		static bool wrapHwRegsNeedUpdate(void *controller, IORegistryEntry *framebuffer, void *displayPath, void *crtParams, void *detailedInfo);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modForceCompleteModeset;
	
	/**
	 *  A submodule to ensure that each display is online
	 */
	class ForceOnlineDisplay: public FramebufferModifer {
		/**
		 *  Original AppleIntelFramebuffer::getDisplayStatus function
		 */
		uint32_t (*orgGetDisplayStatus)(IORegistryEntry *, void *) {nullptr};
		
		/**
		 *  Wrapper to report that a display is online
		 */
		static uint32_t wrapGetDisplayStatus(IORegistryEntry *framebuffer, void *displayPath);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modForceOnlineDisplay;
	
	/**
	 *  A submodule that disables Apple's Graphics Device Control (AGDC)
	 */
	class AGDCDisabler: public PatchSubmodule {
		/**
		 *  Original IntelFBClientControl::doAttribute function
		 */
		IOReturn (*orgFBClientDoAttribute)(void *, uint32_t, unsigned long *, unsigned long, unsigned long *, unsigned long *, void *) {nullptr};
		
		/**
		 *  A wrapper to ignore AGDC registration request
		 */
		static IOReturn wrapFBClientDoAttribute(void *fbclient, uint32_t attribute, unsigned long *unk1, unsigned long unk2, unsigned long *unk3, unsigned long *unk4, void *externalMethodArguments);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modAGDCDisabler;
	
	/**
	 *  A submodule that disables the check of Type-C platforms
	 */
	class TypeCCheckDisabler: public PatchSubmodule {
		/**
		 *  A wrapper to always report that this is not a Type-C platform
		 *
		 *  @note Apparently, platforms with (ig-platform-id & 0xf != 0) have only Type C connectivity.
		 *        Framebuffer kext uses this fact to sanitise connector type, forcing it to DP.
		 *        This breaks many systems, so we undo this check.
		 *        Affected drivers: KBL and newer?
		 */
		static bool wrapIsTypeCOnlySystem(void *controller);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modTypeCCheckDisabler;
	
	/**
	 *  A submodule to fix the black screen on external HDMI/DVI displays on SKL/KBL/CFL platforms
	 */
	class BlackScreenFix: public PatchSubmodule {
		/**
		 *  [Legacy] Original AppleIntelFramebufferController::ComputeLaneCount function
		 *
		 *  @note This function is used for DP lane count calculation.
		 */
		bool (*orgComputeLaneCount)(void *, void *, uint32_t, int, int *) {nullptr};
		
		/**
		 *  [Nouveau] Original AppleIntelFramebufferController::ComputeLaneCount function
		 *
		 *  @note This function is used for DP lane count calculation.
		 *  @note Available on KBL+ and as of macOS 10.14.1.
		 */
		bool (*orgComputeLaneCountNouveau)(void *, void *, int, int *) {nullptr};
		
		/**
		 *  [Legacy] A wrapper to report a working lane count for HDMI/DVI connections
		 */
		static bool wrapComputeLaneCount(void *controller, void *detailedTiming, uint32_t bpp, int availableLanes, int *laneCount);
		
		/**
		 *  [Nouveau] A wrapper to report a working lane count for HDMI/DVI connections
		 *
		 *  @note Available on KBL+ and as of macOS 10.14.1.
		 */
		static bool wrapComputeLaneCountNouveau(void *controller, void *detailedTiming, int availableLanes, int *laneCount);
		
	public:
		/**
		 *  True if the current platform is supported
		 */
		bool available {false};
		
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modBlackScreenFix;
	
	/**
	 *  A submodule to disable PAVP code and thus prevent freezes
	 */
	class PAVPDisabler: public PatchSubmodule {
		/**
		 *  Original PAVP session callback function used for PAVP command handling
		 */
		IOReturn (*orgPavpSessionCallback)(void *, int32_t, uint32_t, uint32_t *, bool) {nullptr};
		
		/**
		 *  PAVP session callback wrapper used to prevent freezes on incompatible PAVP certificates
		 */
		static IOReturn wrapPavpSessionCallback(void *intelAccelerator, int32_t sessionCommand, uint32_t sessionAppId, uint32_t *a4, bool flag);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modPAVPDisabler;
	
	/**
	 *  A submodule to patch read descriptors and thus avoid random kernel panics on SKL+
	 */
	class ReadDescriptorPatch: public PatchSubmodule {
		/**
		 *  Global page table read wrapper for Kaby Lake.
		 */
		static bool globalPageTableRead(void *hardwareGlobalPageTable, uint64_t a1, uint64_t &a2, uint64_t &a3);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processGraphicsKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modReadDescriptorPatch;

	/**
	 *  A submodule to patch backlight register values and thus avoid 3-minute black screen on KBL+
	 *
	 *  @note Supported Platforms: KBL, CFL, ICL.
	 */
	class BacklightRegistersFix: public PatchSubmodule {		
		/**
		 *  Fallback user-requested backlight frequency in case 0 was initially written to the register.
		 */
		static constexpr uint32_t kFallbackTargetBacklightFrequency = 120000;
		
		/**
		 *  [COMM] User-requested backlight frequency obtained from BXT_BLC_PWM_FREQ1 at system start.
		 *
		 *  @note Its value can be specified via max-backlight-freq property.
		 */
		uint32_t targetBacklightFrequency {};
		
		/**
		 *  Get the PWM frequency to program: the one the system firmware had set, the fallback one if there was none
		 *
		 *  @note A register that does not answer (all ones) is no result: the fallback value is used for now and the
		 *        register is read again next time.
		 */
		uint32_t getTargetBacklightFrequency(void *controller);
		
		/**
		 *  [KBL ] User-requested pwm control value obtained from BXT_BLC_PWM_CTL1.
		 */
		uint32_t targetPwmControl {};
		
		/**
		 *  [CFL+] Driver-requested backlight frequency obtained from BXT_BLC_PWM_FREQ1 write attempt at system start.
		 */
		uint32_t driverBacklightFrequency {};
		
		/**
		 *  [KBL ] Wrapper to fix the value of BXT_BLC_PWM_FREQ1
		 *
		 *  @note When this function is called, `reg` is guaranteed to be `BXT_BLC_PWM_FREQ1`.
		 */
		static void wrapKBLWriteRegisterPWMFreq1(void *controller, uint32_t reg, uint32_t value);
		
		/**
		 *  [KBL ] Wrapper to fix the value of BXT_BLC_PWM_CTL1
		 *
		 *  @note When this function is called, `reg` is guaranteed to be `BXT_BLC_PWM_CTL1`.
		 */
		static void wrapKBLWriteRegisterPWMCtrl1(void *controller, uint32_t reg, uint32_t value);
		
		/**
		 *  [CFL+] Wrapper to fix the value of BXT_BLC_PWM_FREQ1
		 *
		 *  @note When this function is called, `reg` is guaranteed to be `BXT_BLC_PWM_FREQ1`.
		 */
		static void wrapCFLWriteRegisterPWMFreq1(void *controller, uint32_t reg, uint32_t value);
		
		/**
		 *  [CFL+] Wrapper to fix the value of BXT_BLC_PWM_DUTY1
		 *
		 *  @note When this function is called, `reg` is guaranteed to be `BXT_BLC_PWM_DUTY1`.
		 */
		static void wrapCFLWriteRegisterPWMDuty1(void *controller, uint32_t reg, uint32_t value);
		
		/**
		 *  [KBL ] A replacer descriptor that injects code when the register of interest is BXT_BLC_PWM_FREQ1
		 */
		MMIOWriteInjectionDescriptor dKBLPWMFreq1 {BXT_BLC_PWM_FREQ1, wrapKBLWriteRegisterPWMFreq1};
		
		/**
		 *  [KBL ] A replacer descriptor that injects code when the register of interest is BXT_BLC_PWM_CTL1
		 */
		MMIOWriteInjectionDescriptor dKBLPWMCtrl1 {BXT_BLC_PWM_CTL1 , wrapKBLWriteRegisterPWMCtrl1};
		
		/**
		 *  [CFL+] A replacer descriptor that injects code when the register of interest is BXT_BLC_PWM_FREQ1
		 */
		MMIOWriteInjectionDescriptor dCFLPWMFreq1 {BXT_BLC_PWM_FREQ1, wrapCFLWriteRegisterPWMFreq1};
		
		/**
		 *  [CFL+] A replacer descriptor that injects code when the register of interest is BXT_BLC_PWM_DUTY1
		 */
		MMIOWriteInjectionDescriptor dCFLPWMDuty1 {BXT_BLC_PWM_DUTY1, wrapCFLWriteRegisterPWMDuty1};
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modBacklightRegistersFix;
	
	/**
	 *  A submodule to revert invocations of backlight-related functions and patch backlight register values on macOS 13.4 and later.
	 *
	 *  @note This submodule supports both KBL and CFL platforms.
	 *  @note This class defines the interface for concrete BLT submodules, each of which fixes a particular platform.
	 */
	class BacklightRegistersAltFix: public PatchSubmodule {
	protected:
		/**
		 *  Fallback PWM frequency if the system was initialized with a frequency of 0
		 */
		static constexpr uint32_t kFallbackBacklightFrequency = 120000;
		
		/**
		 *  The maximum number of instructions to be analyzed when probing the offset of each member field and position of each inlined invocation
		 */
		static constexpr size_t kMaxNumInstructions = 512;
		
		/**
		 *  Record the offset of each required member field in the framebuffer controller
		 */
		struct ProbeContext {
			/**
			 *  Record the offset of the member field in the framebuffer controller that stores the PWM frequency divider
			 */
			size_t offsetFrequencyDivider {0};

			/**
			 *  Record the offset of the member field in the framebuffer controller that stores the current brightness level
			 */
			size_t offsetBrightnessLevel {0};

			/**
			 *  Validate this invocation context
			 */
			bool isValid() const {
				return this->offsetFrequencyDivider != 0 && this->offsetBrightnessLevel != 0;
			}
		};
		
		/**
		 *  Record the location of an inlined invocation of `hwSetBacklight()` and the register that stores the controller instance
		 *  so that this patch submodule can revert the inlined invocation in the function of interest
		 */
		struct InvocationContext {
			/**
			 *  The start address, relative to the address of the function, of the inlined invocation of `hwSetBacklight()`
			 */
			size_t start {0};
			
			/**
			 *  The end address, relative to the address of the function, of the inlined invocation of `hwSetBacklight()`
			 *
			 *  @note This is the address of the first instruction after `call hwSetBacklight` returns.
			 */
			size_t end {0};
			
			/**
			 *  Record which register stores the implicit framebuffer controller instance
			 */
			uint32_t registerController {0};
			
			/**
			 *  Validate this invocation context
			 */
			bool isValid() const {
				return this->start != 0 && this->end != 0 && this->registerController != 0;
			}
			
			/**
			 *  The least number of bytes needed to revert the inlined invocation, see `revertInlinedInvocation()`
			 */
			static constexpr size_t kMinPatchSize = 44;
			
			/**
			 *  Calculate the number of bytes that can be safely replaced
			 */
			size_t freeSpace() const {
				return this->end - this->start;
			}
		};
		
		/**
		 *  Describe a function that contains an inlined invocation of `hwSetBacklight()` and thus will be analyzed and patched
		 */
		struct FunctionDescriptor {
			/**
			 *  Type of prober that finds the location of an inlined invocation of `hwSetBacklight()` in this function
			 *
			 *  @param descriptor A descriptor that describes the function to be analyzed
			 *  @param probeContext A context object that stores the offset of each required member field in the framebuffer controller
			 *  @return A context object that stores a pair of `<Start, End>` offsets, relative to the given address,
			 *          which indicates the location of an inlined invocation of `hwSetBacklight()` in this function,
			 *          and the register that stores the implicit framebuffer controller instance.
			 */
			using InlinedInvocationProber = InvocationContext (*)(const FunctionDescriptor&, const ProbeContext&);

			/**
			 *  Type of reverter that reverts the inlined invocation of `hwSetBacklight()` in this function
			 *
			 *  @param descriptor A descriptor that describes the function to be patched
			 *  @param probeContext A probe context specifying the offset of each required member field in the framebuffer controller
			 *  @param invocationContext An invocation context indicating where to patch this function and which register stores the controller instance
			 *  @param patcher The kernel patcher
			 *  @param orgHwSetBacklight The address of the original `hwSetBacklight()` function
			 *  @return `true` if the function at the given address has been patched to invoke `hwSetBacklight()` explicitly, `false` otherwise.
			 */
			using InlinedInvocationReverter = bool (*)(const FunctionDescriptor&, const ProbeContext&, const InvocationContext&, KernelPatcher&, mach_vm_address_t);

			/**
			 *  User-friendly name of this function
			 */
			const char *name {nullptr};

			/**
			 *  Symbol of this function
			 */
			const char *symbol {nullptr};

			/**
			 *  Address of this function
			 */
			mach_vm_address_t address {0};

			/**
			 *  A prober that finds the location of an inlined invocations of `hwSetBacklight()` in this function
			 */
			InlinedInvocationProber prober {nullptr};

			/**
			 *  A reverter that reverts the inlined invocation of `hwSetBacklight()` in this function
			 */
			InlinedInvocationReverter reverter {nullptr};
			
			/**
			 *  Set `true` if this function, after patched, will invoke `hwSetBacklight()` with the brightness level stored in the framebuffer controller instead of 0
			 */
			bool useCurrentBrightnessLevel {true};
			
			/**
			 *  [Convenient] Find the location of an inlined invocations of `hwSetBacklight()` in this function
			 *
			 *  @param context A context object that stores the offset of each required member field in the framebuffer controller
			 *  @return A context object that stores a pair of `<Start, End>` offsets, relative to the given address,
			 *          which indicates the location of an inlined invocation of `hwSetBacklight()` in this function,
			 *          and the register that stores the implicit framebuffer controller instance.
			 */
			InvocationContext probe(const ProbeContext &context) const {
				return this->prober(*this, context);
			}
			
			/**
			 *  [Convenient] Revert the inlined invocation of `hwSetBacklight()` in this function
			 *
			 *  @param probeContext A probe context specifying the offset of each required member field in the framebuffer controller
			 *  @param invocationContext An invocation context indicating where to patch this function and which register stores the controller instance
			 *  @param patcher The kernel patcher
			 *  @param orgHwSetBacklight The address of the original `hwSetBacklight()` function
			 *  @return `true` if the function at the given address has been patched to invoke `hwSetBacklight()` explicitly, `false` otherwise.
			 */
			bool revert(const ProbeContext &probeContext, const InvocationContext &invocationContext, KernelPatcher &patcher, mach_vm_address_t orgHwSetBacklight) const {
				return this->reverter(*this, probeContext, invocationContext, patcher, orgHwSetBacklight);
			}
		};
		
		/**
		 *  A namespace in which common assembly patterns are defined
		 */
		struct Patterns {
			// Pattern: movq %rdi, %r??
			// Checks: MOV, 64-bit, Direct Mode, Source Register is %rdi
			static bool movqArg0(const Disassembler::hde_t &handle) {
				return handle.opcode == 0x89 && handle.rex_w == 1 && handle.modrm_mod == 3 && (handle.rex_r << 3 | handle.modrm_reg) == 7;
			}
			
			// Pattern: movl %esi, %r??
			// Checks: MOV, 32-bit, Direct Mode, Source Register is %esi
			static bool movlArg1(const Disassembler::hde_t &handle) {
				return handle.opcode == 0x89 && handle.rex_w == 0 && handle.modrm_mod == 3 && (handle.rex_r << 3 | handle.modrm_reg) == 6;
			}
			
			// Pattern: movl <offset?>(%r<source>), %r??
			// Checks: MOV, 32-bit, Memory Mode, Source register is identical to the given one
			static bool movlFromMemory(const Disassembler::hde_t &handle, uint32_t source) {
				return handle.opcode == 0x8B && handle.rex_w == 0 && handle.modrm_mod == 2 && (handle.rex_b << 3 | handle.modrm_rm) == source;
			}

			// Pattern: movl <offset>(%r??), %r??
			// Checks: MOV, 32-bit, Memory Mode, The offset is identical to the given one
			static bool movlFromMemoryWithOffset(const Disassembler::hde_t &handle, size_t offset) {
				return handle.opcode == 0x8B && handle.rex_w == 0 && handle.modrm_mod == 2 && handle.disp.disp32 == offset;
			}
			
			// Pattern: movl %r<source>, <offset?>(%r<destination>)
			// Checks: MOV, 32-bit, Memory Mode,
			//         Source register is identical to the given `source`,
			//         Destination register is identical to the given `destination`
			static bool movlToMemory(const Disassembler::hde_t &handle, uint32_t source, uint32_t destination) {
				return handle.opcode == 0x89 && handle.rex_w == 0 && handle.modrm_mod == 2 &&
				       (handle.rex_r << 3 | handle.modrm_reg) == source &&
				       (handle.rex_b << 3 | handle.modrm_rm) == destination;
			}

			// Pattern: movl $??????????, <offset>(%r??)
			// Checks: MOV, 32-bit, Memory Mode, The offset is identical to the given one
			static bool movlImm32ToMemoryWithOffset(const Disassembler::hde_t &handle, size_t offset) {
				return handle.opcode == 0xC7 && handle.rex_w == 0 && handle.modrm_mod == 2 && handle.disp.disp32 == offset;
			}

			// Pattern: leal <offset>(%r??), %r??
			// Checks: LEA, 32-bit, Memory Mode, The offset is identical to the given one
			static bool lealWithOffset(const Disassembler::hde_t &handle, size_t offset) {
				return handle.opcode == 0x8D && handle.rex_w == 0 && handle.modrm_mod == 2 && handle.disp.disp32 == offset;
			}

			// Pattern: addl $<imm32>, %r??
			// Checks: ADD, 32-bit, Direct Mode, The immediate operand is identical to the given one
			static bool addlWithImm32(const Disassembler::hde_t &handle, uint32_t imm32) {
				return (handle.opcode == 0x05 || handle.opcode == 0x81) && handle.rex_w == 0 && handle.imm.imm32 == imm32;
			}

			// Pattern: imull %r??, %r??
			// Checks: IMUL, 32-bit, Direct Mode
			static bool imull(const Disassembler::hde_t &handle) {
				return handle.opcode == 0x0F && handle.opcode2 == 0xAF && handle.rex_w == 0 && handle.modrm_mod == 3;
			}

			// Pattern: divl <offset?>(%r<source>)
			// Checks: DIV, 32-bit, Memory Mode, The source register is identical to the given one
			static bool divlByMemory(const Disassembler::hde_t &handle, uint32_t source) {
				return handle.opcode == 0xF7 && handle.rex_w == 0 && handle.modrm_mod == 2 && (handle.rex_b << 3 | handle.modrm_rm) == source;
			}

			// Pattern: divl <offset>(%r??)
			// Checks: DIV, 32-bit, Memory Mode, The offset is identical to the given one
			static bool divlByMemoryWithOffset(const Disassembler::hde_t &handle, size_t offset) {
				return handle.opcode == 0xF7 && handle.rex_w == 0 && handle.modrm_mod == 2 && handle.disp.disp32 == offset;
			}
		};
		
		/**
		 *  Record the PWM frequency initialized by the system firmware
		 *
		 *  @note This is needed on both KBL and CFL platforms.
		 */
		uint32_t firmwareBacklightFrequency {0};
		
		/**
		 *  Record the offset of each required member field in the framebuffer controller
		 */
		ProbeContext probeContext {};
		
		/**
		 *  Fetch and preserve the PWM frequency set by the system firmware
		 *
		 *  @param controller The framebuffer controller instance
		 */
		bool fetchFirmwareBacklightFrequencyIfNecessary(void *controller) {
			if (this->firmwareBacklightFrequency == 0) {
				// Guard: The system should be initialized with a non-zero PWM frequency
				// Called from Apple's hwSetBacklight, which owns the hardware at that moment: the lifecycle gate of
				// readRegister32 would fail it before the first ready generation (boot and every wake)
				auto bootValue = callbackIGFX->nativeReadRegister32(controller, BXT_BLC_PWM_FREQ1);
				if (bootValue == UINT32_MAX)
					return false;
				if (bootValue) {
					DBGLOG("igfx", "BLT: [COMM] System initialized with a PWM frequency of 0x%x.", bootValue);
					this->firmwareBacklightFrequency = bootValue;
				} else {
					SYSLOG("igfx", "BLT: [COMM] System initialized with a PWM frequency of 0. Will use the fallback frequency.");
					this->firmwareBacklightFrequency = kFallbackBacklightFrequency;
				}
			}
			return true;
		}
		
		/**
		 *  Get the PWM frequency divider from the given framebuffer controller instance
		 *
		 *  @param controller The framebuffer controller instance
		 *  @return The PWM frequency divider used by Apple.
		 */
		uint32_t getFrequencyDivider(void *controller) const {
			return getMember<uint32_t>(controller, this->probeContext.offsetFrequencyDivider);
		}
		
		/**
		 *  Save the given new brightness level to the given framebuffer controller instance
		 *
		 *  @param controller The framebuffer controller instance
		 *  @param brightness The new brightness level
		 */
		void setBrightnessLevel(void *controller, uint32_t brightness) const {
			getMember<uint32_t>(controller, this->probeContext.offsetBrightnessLevel) = brightness;
		}
		
		/**
		 *  Calculate the duty cycle for the given brightness level
		 *
		 *  @param brightness The requested level. Zero always turns the panel off.
		 *  @param divider The sampled framebuffer divider
		 *  @param duty Receives the scaled PWM duty on success
		 */
		bool calcDutyCycle(uint32_t brightness, uint32_t divider, uint32_t &duty) const {
			duty = 0;
			if (!brightness)
				return true;
			if (!divider || divider == UINT32_MAX)
				return false;
			uint32_t level = brightness < divider ? brightness : divider;
			duty = static_cast<uint32_t>(static_cast<uint64_t>(firmwareBacklightFrequency) * level / divider);
			return true;
		}
		
		/**
		 *  Write the given frequency value to the register `BXT_BLC_PWM_FREQ1`
		 *
		 *  @param controller The framebuffer controller instance
		 *  @param frequency The new frequency value
		 */
		void writeFrequency(void *controller, uint32_t frequency) const {
			callbackIGFX->writeRegister32(controller, BXT_BLC_PWM_FREQ1, frequency);
		}
		
		/**
		 *  Write the given duty cycle to the register `BXT_BLC_PWM_DUTY1`
		 *
		 *  @param controller The framebuffer controller instance
		 *  @param dutyCycle The new duty cycle value
		 *  @note This function will pass the given value to the smoother if the user has enabled the BLS submodule.
		 */
		void writeDutyCycle(void *controller, uint32_t dutyCycle) const {
			if (callbackIGFX->modBacklightSmoother.enabled) {
				// Need to pass the scaled value to the smoother
				DBGLOG("igfx", "BLS: [COMM] Will pass the new duty cycle value 0x%08x to the smoother version.", dutyCycle);
				IGFX::BacklightSmoother::smoothCFLWriteRegisterPWMDuty1(controller, BXT_BLC_PWM_DUTY1, dutyCycle);
			} else {
				// Otherwise invoke the original function
				DBGLOG("igfx", "BLT: [COMM] Will pass the new duty cycle value 0x%08x to the original version.", dutyCycle);
				callbackIGFX->writeRegister32(controller, BXT_BLC_PWM_DUTY1, dutyCycle);
			}
		}
		
		/**
		 *  Analyze `hwSetBacklight()` to find the offset of each required member field in the framebuffer controller
		 *
		 *  @param address The address of `hwSetBacklight()` to be analyzed
		 *  @param instructions The maximum number of instructions to be analyzed
		 *  @return A context object that stores the offset of each required member field in the framebuffer controller
		 */
		virtual ProbeContext probeMemberOffsets(mach_vm_address_t address, size_t instructions) const {
			return {};
		}
		
		/**
		 *  Get all functions that contain an inlined invocation of `hwSetBacklight()` and thus will be analyzed and patched
		 *
		 *  @return A null-terminated array of descriptor, each of which describes a function to be analyzed and patched.
		 */
		virtual FunctionDescriptor* getFunctionDescriptors() const {
			return nullptr;
		}
		
		/**
		 *  Get the address of the wrapper function that sets the backlight compatible with the current machine
		 *
		 *  @return The address of the wrapper function.
		 */
		virtual mach_vm_address_t getHwSetBacklightWrapper() const {
			return 0;
		}
		
		/**
		 *  Revert the inlined invocation of `hwSetBacklight()` in the given function
		 *
		 *  @param descriptor A descriptor that describes the function to be patched
		 *  @param probeContext A probe context specifying the offset of each required member field in the framebuffer controller
		 *  @param invocationContext An invocation context indicating where to patch this function and which register stores the controller instance
		 *  @param patcher The kernel patcher
		 *  @param orgHwSetBacklight The address of the original `hwSetBacklight()` function
		 *  @return `true` if the function at the given address has been patched to invoke `hwSetBacklight()` explicitly, `false` otherwise.
		 */
		static bool revertInlinedInvocation(const FunctionDescriptor &descriptor, const ProbeContext &probeContext, const InvocationContext &invocationContext, KernelPatcher &patcher, mach_vm_address_t orgHwSetBacklight);
		
		/**
		 *  Get the name of the register at the given index
		 *
		 *  @param index The register index
		 *  @return The register name, `INVALID` if the given index is invalid.
		 */
		static inline const char* registerName(size_t index) {
			static constexpr const char* kNames[] = {
				"%rax", "%rcx", "%rdx", "%rbx", "%rsp", "%rbp", "%rsi", "%rdi",
				"%r8" , "%r9" , "%r10", "%r11", "%r12", "%r13", "%r14", "%r15",
			};
			return index < arrsize(kNames) ? kNames[index] : "INVALID";
		}
		
		/**
		 *  Whether `hwSetBacklight()`, `LightUpEDP()` and `hwSetPanelPower()` write the backlight registers with calls of
		 *  `WriteRegister32()`, so that the hooks of BLR work and there is nothing to revert
		 */
		static bool writesAreCalls(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
		
	public:
		// MARK: Patch Submodule IMP
		void init() final;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) final;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) final;
	} modBacklightRegistersAltFix;
	
	/**
	 *  A concrete submodule to revert invocations of backlight-related functions and patch backlight register values on KBL platforms running macOS 13.4 and later.
	 */
	class BacklightRegistersAltFixKBL: public BacklightRegistersAltFix {
		/**
		 *  Record the PWM control value initialized by the system firmware
		 *
		 *  @note This is needed on KBL platform only.
		 */
		uint32_t firmwareBacklightControl {0};
		
		/**
		 *  The value Apple's driver writes to `BXT_BLC_PWM_CTL1`, used if the system firmware left the PWM off
		 */
		static constexpr uint32_t kDefaultBacklightControl = 0xC0000000;
		
		/**
		 *  Fetch and preserve the PWM control value set by the system firmware
		 *
		 *  @param controller The framebuffer controller instance
		 */
		bool fetchFirmwareBacklightControlIfNecessary(void *controller) {
			if (this->firmwareBacklightControl == 0) {
				// Called from Apple's hwSetBacklight: see fetchFirmwareBacklightFrequencyIfNecessary
				auto value = callbackIGFX->nativeReadRegister32(controller, BXT_BLC_PWM_CTL1);
				if (value == UINT32_MAX)
					return false;
				this->firmwareBacklightControl = value;
				DBGLOG("igfx", "BLT: [KBL ] System initialized with a PWM control value of 0x%x.", this->firmwareBacklightControl);
			}
			return true;
		}
		
		/**
		 *  Write the given PWM control value to the register `BXT_BLC_PWM_CTL1`
		 *
		 *  @param controller The framebuffer controller instance
		 *  @param value The new control value
		 */
		void writePWMControl(void *controller, uint32_t value) const {
			callbackIGFX->writeRegister32(controller, BXT_BLC_PWM_CTL1, value);
		}
		
		/**
		 *  Analyze `hwSetBacklight()` to find the offset of each required member field in the framebuffer controller
		 *
		 *  @param address The address of `hwSetBacklight()` to be analyzed
		 *  @param instructions The maximum number of instructions to be analyzed
		 *  @return A context object that stores the offset of each required member field in the framebuffer controller
		 */
		ProbeContext probeMemberOffsets(mach_vm_address_t address, size_t instructions) const override;
		
		/**
		 *  Get all functions that contain an inlined invocation of `hwSetBacklight()` and thus will be analyzed and patched
		 *
		 *  @return A null-terminated array of descriptor, each of describes a function to be analyzed and patched.
		 */
		FunctionDescriptor* getFunctionDescriptors() const override;
		
		/**
		 *  Get the address of the wrapper function that sets the backlight compatible with the current machine
		 *
		 *  @return The address of the wrapper function.
		 */
		mach_vm_address_t getHwSetBacklightWrapper() const override;
		
		/**
		 *  Find the location of an inlined invocation of `hwSetBacklight()` in the given function
		 *
		 *  @param descriptor A descriptor that describes the function to be analyzed
		 *  @param probeContext A context object that stores the offset of each required member field in the framebuffer controller
		 *  @return A context object that stores a pair of `<Start, End>` offsets, relative to the given address,
		 *          which indicates the location of an inlined invocation of `hwSetBacklight()` in this function,
		 *          and the register that stores the implicit framebuffer controller instance.
		 *  @note This function is specialized for `LightUpEDP()`.
		 */
		static InvocationContext probeInlinedInvocation_LightUpEDP(const FunctionDescriptor &descriptor, const ProbeContext &probeContext);

		/**
		 *  Find the location of an inlined invocation of `hwSetBacklight()` in the given function
		 *
		 *  @param descriptor A descriptor that describes the function to be analyzed
		 *  @param probeContext A context object that stores the offset of each required member field in the framebuffer controller
		 *  @return A context object that stores a pair of `<Start, End>` offsets, relative to the given address,
		 *          which indicates the location of an inlined invocation of `hwSetBacklight()` in this function,
		 *          and the register that stores the implicit framebuffer controller instance.
		 *  @note This function is specialized for `DisableDisplay()`.
		 */
		static InvocationContext probeInlinedInvocation_DisableDisplay(const FunctionDescriptor &descriptor, const ProbeContext &probeContext);
		
		/**
		 *  Find the location of an inlined invocation of `hwSetBacklight()` in the given function
		 *
		 *  @param descriptor A descriptor that describes the function to be analyzed
		 *  @param probeContext A context object that stores the offset of each required member field in the framebuffer controller
		 *  @return A context object that stores a pair of `<Start, End>` offsets, relative to the given address,
		 *          which indicates the location of an inlined invocation of `hwSetBacklight()` in this function,
		 *          and the register that stores the implicit framebuffer controller instance.
		 *  @note This function is specialized for `hwSetPanelPower()`.
		 */
		static InvocationContext probeInlinedInvocation_HwSetPanelPower(const FunctionDescriptor &descriptor, const ProbeContext &probeContext);

		/**
		 *  Wrapper to set the backlight compatible with the current machine
		 *
		 *  @param controller The implicit framebuffer controller
		 *  @param brightness The new brightness level
		 *  @return `kIOReturnSuccess`.
		 *  @note When this function returns, the given brightness level should be stored into the given framebuffer controller.
		 *  @note Unlike the original fix implemented in BLR, BLT computes the value of the frequency register and the duty register
		 *        compatible with the current machine and commit those values using the original version of `WriteRegister32()`.
		 *        Additionally, this function updates the PWM control register at 0xC8250.
		 *        Apple's implementation will not be used by this submodule.
		 */
		static IOReturn wrapHwSetBacklight(void *controller, uint32_t brightness);
	} modBacklightRegistersAltFixKBL;
	
	/**
	 *  A concrete submodule to revert invocations of backlight-related functions and patch backlight register values on CFL platforms running macOS 13.4 and later.
	 */
	class BacklightRegistersAltFixCFL: public BacklightRegistersAltFix {
		/**
		 *  Analyze `hwSetBacklight()` to find the offset of each required member field in the framebuffer controller
		 *
		 *  @param address The address of `hwSetBacklight()` to be analyzed
		 *  @param instructions The maximum number of instructions to be analyzed
		 *  @return A context object that stores the offset of each required member field in the framebuffer controller
		 */
		ProbeContext probeMemberOffsets(mach_vm_address_t address, size_t instructions) const override;
		
		/**
		 *  Get all functions that contain an inlined invocation of `hwSetBacklight()` and thus will be analyzed and patched
		 *
		 *  @return A null-terminated array of descriptor, each of describes a function to be analyzed and patched.
		 */
		FunctionDescriptor* getFunctionDescriptors() const override;
		
		/**
		 *  Get the address of the wrapper function that sets the backlight compatible with the current machine
		 *
		 *  @return The address of the wrapper function.
		 */
		mach_vm_address_t getHwSetBacklightWrapper() const override;
		
		/**
		 *  Find the location of an inlined invocation of `hwSetBacklight()` in the given function
		 *
		 *  @param descriptor A descriptor that describes the function to be analyzed
		 *  @param probeContext A context object that stores the offset of each required member field in the framebuffer controller
		 *  @return A context object that stores a pair of `<Start, End>` offsets, relative to the given address,
		 *          which indicates the location of an inlined invocation of `hwSetBacklight()` in this function,
		 *          and the register that stores the implicit framebuffer controller instance.
		 *  @note This function is specialized for `LightUpEDP()` and `hwSetPanelPower()`.
		 */
		static InvocationContext probeInlinedInvocation(const FunctionDescriptor &descriptor, const ProbeContext &probeContext);

		/**
		 *  Wrapper to set the backlight compatible with the current machine
		 *
		 *  @param controller The implicit framebuffer controller
		 *  @param brightness The new brightness level
		 *  @return `kIOReturnSuccess`.
		 *  @note When this function returns, the given brightness level should be stored into the given framebuffer controller.
		 *  @note Unlike the original fix implemented in BLR, BLT computes the value of the frequency register and the duty register
		 *        compatible with the current machine and commit those values using the original version of `WriteRegister32()`.
		 *        Apple's implementation will not be used by this submodule.
		 */
		static IOReturn wrapHwSetBacklight(void *controller, uint32_t brightness);
	} modBacklightRegistersAltFixCFL;
	
	/**
	 *  Brightness request event source needs access to the original WriteRegister32 function
	 */
	friend class BrightnessRequestEventSource;

	/**
	 *  A submodule to make brightness transitions smoother
	 *
	 *  @note This submodule must be placed AFTER the backlight registers fix (BLR) module.
	 *        If BLR is enabled, it rescales the value to be written to `BXT_BLC_PWM_DUTY1`
	 *        and then passes the rescaled value to `smoothCFLWriteRegisterPWMDuty1`.
	 */
	class BacklightSmoother: public PatchSubmodule {
		/**
		 *  Backlight registers fix submodule needs access to the smoother version of `WriteRegister32()`
		 */
		friend class BacklightRegistersFix;
		
		/**
		 *  Backlight registers alternative fix submodule needs access to the smoother version of `WriteRegister32()`
		 */
		friend class BacklightRegistersAltFix;

		/**
		 *  Brightness request event source needs access to the queue and config parameters
		 */
		friend class BrightnessRequestEventSource;
		friend class IGFX;
		void cancelPowerRequests();

		/**
		 *  Default number of steps to reach the target duty value
		 */
		static constexpr uint32_t kDefaultSteps = 35;

		/**
		 *  Default interval in milliseconds between each step
		 */
		static constexpr uint32_t kDefaultInterval = 7;

		/**
		 *  Default threshold value of skipping the smoother
		 */
		static constexpr uint32_t kDefaultThreshold = 0;

		/**
		 *  Default length of the brightness request queue
		 */
		static constexpr uint32_t kDefaultQueueSize = 64;
		
		/**
		 *  Minimum length of the brightness request queue
		 */
		static constexpr uint32_t kMinimumQueueSize = 32;
		
		/**
		 *  The total number of steps to reach the target duty value
		 */
		uint32_t steps {kDefaultSteps};

		/**
		 *  Interval in milliseconds between each step
		 */
		uint32_t interval {kDefaultInterval};

		/**
		 *  Skip the smoother if the distance to the target duty value falls below the threshold
		 */
		uint32_t threshold {kDefaultThreshold};
		
		/**
		 *  The size of the brightness request queue
		 */
		uint32_t queueSize {kDefaultQueueSize};
		
		/**
		 *  The range of the brightness level (represented as register values)
		 */
		ppair<uint32_t, uint32_t> brightnessRange {0, UINT32_MAX};
		
		/**
		 *  Owner of the event source
		 */
		OSObject *owner {nullptr};

		/**
		 *  A list of pending brightness adjustment requests
		 */
		BrightnessRequest request;
		uint32_t initialPWM {0};
		bool readingPWM {false};
		IOSimpleLock *requestLock {nullptr};
		bool writeIfCurrent(const BrightnessRequest &active, uint32_t value, bool final);

		/**
		 *  A workloop that provides a kernel thread to adjust the brightness
		 */
		IOWorkLoop *workloop {nullptr};

		/**
		 *  A custom event source that adjusts the brightness smoothly
		 */
		BrightnessRequestEventSource *eventSource {nullptr};
		IOTimerEventSource *fadeTimer {nullptr};
		uint64_t fadeId {0}, fadeDeadline {0};
		uint32_t fadeStart {0}, fadeStep {0};
		static void timerFired(OSObject *, IOTimerEventSource *);

		/**
		 *  [IVB ] Wrapper to write to BLC_PWM_CPU_CTL smoothly
		 *
		 *  @note When this function is called, `address` is guaranteed to be `BLC_PWM_CPU_CTL`.
		 */
		/**
		 *  Queue a brightness request for the workloop; a request turning the backlight off is also written right away
		 */
		static void submitRequest(void *controller, uint32_t address, uint32_t value, uint32_t mask);

		static void smoothIVBWriteRegisterPWMCCTRL(void *controller, uint32_t address, uint32_t value);

		/**
		 *  [HSW+] Wrapper to write to BXT_BLC_PWM_FREQ1 smoothly
		 *
		 *  @note When this function is called, `address` is guaranteed to be `BXT_BLC_PWM_FREQ1`.
		 */
		static void smoothHSWWriteRegisterPWMFreq1(void *controller, uint32_t address, uint32_t value);

		/**
		 *  [CFL+] Wrapper to write to BXT_BLC_PWM_DUTY1 smoothly
		 *
		 *  @note When this function is called, `address` is guaranteed to be `BXT_BLC_PWM_DUTY1`.
		 */
		static void smoothCFLWriteRegisterPWMDuty1(void *controller, uint32_t address, uint32_t value);

		/**
		 *  [IVB ] A replacer descriptor that injects code when the register of interest is BLC_PWM_CPU_CTL
		 */
		static void cancelOnPowerOff(void *controller, uint32_t address, uint32_t value);
		MMIOWriteInjectionDescriptor dPanelControl {BXT_BLC_PWM_CTL1, cancelOnPowerOff};
		MMIOWriteInjectionDescriptor dPanelFrequency {BXT_BLC_PWM_FREQ1, cancelOnPowerOff};
		MMIOWriteInjectionDescriptor dIVBPWMCCTRL {BLC_PWM_CPU_CTL,   smoothIVBWriteRegisterPWMCCTRL};

		/**
		 *  [HSW+] A replacer descriptor that injects code when the register of interest is BXT_BLC_PWM_FREQ1
		 */
		MMIOWriteInjectionDescriptor dHSWPWMFreq1 {BXT_BLC_PWM_FREQ1, smoothHSWWriteRegisterPWMFreq1};

		/**
		 *  [CFL+] A replacer descriptor that injects code when the register of interest is BXT_BLC_PWM_DUTY1
		 */
		MMIOWriteInjectionDescriptor dCFLPWMDuty1 {BXT_BLC_PWM_DUTY1, smoothCFLWriteRegisterPWMDuty1};

	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void deinit() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modBacklightSmoother;
	
	/**
	 *  igfxdpst / `dpst-level` (off by default, Kaby, Coffee and Comet Lake): content adaptive backlight, as Intel's
	 *  Display Power Saving Technology. The histogram of pipe A tells how bright the picture is. A picture without many
	 *  bright pixels keeps its look with a dimmer backlight and brighter pixels, which the enhancement table of the pipe
	 *  makes. Level 1 only measures and changes nothing that can be seen, 2 and more reduce the backlight.
	 */
	class DisplayPowerSaving: public PatchSubmodule {
		uint32_t level {0};
		bool installed {false};
		IORegistryEntry *device {nullptr};
		void *call {nullptr};
		uint32_t pending {0};
		uint64_t lastActivity {0};
		
		// lock guards everything below and the registers of the engine
		IOSimpleLock *lock {nullptr};
		DPST::Engine engine;
		uint64_t appleWrote {0};
		uint32_t appleWrites {0};
		
		// Only used by the worker
		uint64_t lastLook {0}, lastPublish {0}, lastReport {0}, weighted {0}, weight {0};
		uint32_t possible {0};
		const char *status {nullptr}, *logged {nullptr};
		
		bool reduces(uint32_t address) const { return __atomic_load_n(&installed, __ATOMIC_ACQUIRE) && level > 1 && address == DPST::Duty; }
		uint32_t most() const { return level < 2 ? 0 : (level - 1) * 10; }
		const char *look(void *controller, bool &seen);
		void report(uint64_t now);
		
		// Register access of the engine, without coming back through the injectors
		struct Access {
			void *controller;
			uint32_t operator()(uint32_t reg) const { return callbackIGFX->nativeReadRegister32(controller, reg); }
			void operator()(uint32_t reg, uint32_t value) const { callbackIGFX->writeRegister32(controller, reg, value); }
		};
		static void work(void *param0, void *param1);
		
		static void controlWritten(void *controller, uint32_t address, uint32_t value);
		static void binWritten(void *controller, uint32_t address, uint32_t value);
		static void dutyWritten(void *controller, uint32_t address, uint32_t value);
		MMIOWriteInjectionDescriptor dControl {DPST::Control, controlWritten};
		MMIOWriteInjectionDescriptor dBin {DPST::Bin, binWritten};
		MMIOWriteInjectionDescriptor dDuty {DPST::Duty, dutyWritten};
		
	public:
		/**
		 *  @return the requested level, 0 if it is off or does not apply. Does not depend on processKernel()
		 */
		static uint32_t requestedLevel(DeviceInfo *info);
		
		/**
		 *  The GPU did something, so the picture may have changed. Can be called from any context.
		 */
		void activity();
		
		/**
		 *  The last step of a backlight write of -igfxblr and -igfxbls, which own the writes of the driver
		 */
		void writeBacklight(void *controller, uint32_t address, uint32_t value);
		
		/**
		 *  Read back what was last passed to writeBacklight(), without the reduction
		 */
		uint32_t readBacklight(void *controller, uint32_t address);
		
		// MARK: Patch Submodule IMP
		void init() override;
		void deinit() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modDisplayPowerSaving;
	
	/**
	 *  A submodule to provide support for debugging the framebuffer driver
	 */
	class FramebufferDebugSupport: public PatchSubmodule {
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modFramebufferDebugSupport;
	
	/**
	 *  A submodule to override the max pixel clock limit in the framebuffer driver.
	 */
	class MaxPixelClockOverride: public PatchSubmodule {
		/**
		 * Override for max pixel clock frequency (Hz).
		 */
		uint64_t maxPixelClockFrequency = 675000000;

		/**
		 *  Original AppleIntelFramebuffer::connectionProbe function
		 */
		IOReturn (*orgConnectionProbe)(IOService *, unsigned int, unsigned int) {nullptr};

		/**
		 *  AppleIntelFramebuffer::connectionProbe wrapper to override max pixel clock
		 */
		static IOReturn wrapConnectionProbe(IOService *that, unsigned int unk1, unsigned int unk2);

	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modMaxPixelClockOverride;
	
	/**
	 *  A submodule to optimize the display data buffer position earlier to solve the 10-second flicker issue on ICL+
	 */
	class DisplayDataBufferEarlyOptimizer: public PatchSubmodule {
		/**
		 *  The feature control key
		 */
		static constexpr const char* kFeatureControl = "FeatureControl";
		
		/**
		 *  The display data buffer optimizer delay key
		 */
		static constexpr const char* kOptimizerTime = "DBUFOptimizeTime";
		
		/**
		 *  The default optimizer delay is 1 second
		 *
		 *  @note The community reports that the previous default delay (0 second) used v1.5.4
		 *        may result in both internal and external displays flickering on some laptops.
		 *        Their experiment suggests that a delay of 1 to 3 seconds seems to be safe and solves
		 *        the underrun issue on the builtin display without having impacts on the external ones.
		 *  @note Thanks @m0d16l14n1 for the suggestion and collecting results from other testers.
		 */
		static constexpr uint32_t kDefaultOptimizerTime = 1;
		
		/**
		 *  Specify the amount of time in seconds to delay the execution of optimizing the display data buffer allocation
		 */
		uint32_t optimizerTime {kDefaultOptimizerTime};
		
		/**
		 *  Original AppleIntelFramebufferController::getFeatureControl function
		 */
		void (*orgGetFeatureControl)(IOService *controller) {nullptr};
		
		/**
		 *  Fetch and load the featuer control information
		 *
		 *  @param controller The hidden implicit `this` pointer
		 */
		static void wrapGetFeatureControl(IOService *controller);
		
	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modDisplayDataBufferEarlyOptimizer;
	
	/**
	 *  A submodule that turns the display off and on once after a wake from hibernation (S4)
	 *
	 *  After an S4 image restore the firmware and the bootloader have already lit the internal panel, so the
	 *  framebuffer driver resumes on top of a live display rather than the powered down one it left behind
	 *  (as after S3). On some laptops the first panel light-up after such a restore stays black, while the
	 *  rest of the system works, until the display is turned off and on again.
	 *
	 *  This submodule performs that display sleep and wake through the display wrangler, the same path as
	 *  `pmset displaysleepnow` followed by user activity, once per hibernate wake and only when the display
	 *  first reaches full power. Nothing in the framebuffer driver is patched and no register is touched.
	 *
	 *  -igfxs4handoff goes for the cause instead. The image was saved with the panel off, so the restored driver has
	 *  the state "off" for a display that the firmware has lit, and DisableDisplay() of its first modeset returns at
	 *  once. At boot the driver sets that state to "on" and disables the display of the firmware. The same is done here
	 *  before the first modeset, and the panel is powered off. If that works the display is not cycled.
	 */
	class HibernateDisplayCycle: public PatchSubmodule {
		// kIOHibernateStateWakingFromHibernate: set by the restore, kept until the next sleep
		static constexpr uint32_t kWakingFromHibernate = 2;
		// IODisplayWrangler power state of a display that is on
		static constexpr unsigned long kWranglerPowerStateMax = 4;
		// Default time in ms between the display reaching full power and turning it off
		static constexpr uint32_t kDefaultDelay = 1000;
		// Time in ms the display stays off; the wrangler ignores activity for this long
		static constexpr uint32_t kOffTime = 1000;
		// Extra time in ms before the display is turned back on
		static constexpr uint32_t kOnMargin = 500;
		static constexpr uint32_t kMaxDelay = 30000;

		const uint32_t *hibernateState {nullptr};
		IONotifier *systemNotifier {nullptr};
		IONotifier *publishNotifier {nullptr};
		IONotifier *wranglerNotifier {nullptr};
		IOService *wrangler {nullptr};
		void *cycleCall {nullptr};
		uint32_t delay {kDefaultDelay};

		// Incremented on every system sleep; scheduled work from an earlier wake is ignored
		uint64_t wakeGeneration {0};
		// Wake generation that was last armed, so that each wake arms at most once
		uint64_t armedGeneration {UINT64_MAX};
		// An S4 wake happened and the display has not been cycled yet in this wake
		bool armed {false};

		// PhaseOffWake is the start of the cycle after an S4 wake, PhaseOff the one cycleSoon() asks for
		enum CyclePhase : uintptr_t { PhaseOff = 1, PhaseOn = 2, PhaseOffWake = 3 };

		// Whether an S4 wake cycles the display. False with -igfxs4handoff -igfxnos4fix
		bool cycles {false};

		// -igfxs4handoff. In effect if orgHwSetMode is set, the framebuffer driver has to be a known one
		bool handoff {false};
		// Asked for by the user rather than on by default
		bool handoffRequested {false};
		// Where the handoff of this wake is. Pending until the first modeset of the internal panel
		enum HandoffState : uint32_t { HandoffPending, HandoffRunning, HandoffDone, HandoffFailed };
		uint32_t handoffState {HandoffPending};
		// The cycle waits for the handoff this often, kHandoffWait ms each
		static constexpr uint32_t kHandoffWait = 500, kHandoffWaits = 10;
		uint32_t handoffWaits {0};

		int (*orgHwSetMode)(void *, void *, void *, const void *) {nullptr};
		int (*orgDisableDisplay)(void *, void *, void *, bool, uint8_t) {nullptr};
		void (*orgHwSetPanelPower)(void *, uint32_t) {nullptr};
		static int wrapHwSetMode(void *controller, void *framebuffer, void *path, const void *timing);

		/**
		 *  Turn off the internal panel if the firmware has lit it and the driver does not know
		 *
		 *  @return true if it was turned off
		 */
		bool turnOffFirmwareDisplay(void *controller, void *framebuffer, void *path);

		void enter(CyclePhase phase, uint64_t generation, uint32_t milliseconds);
		bool wakingFromHibernate() const;
		void schedule(const char *reason);
		bool request(OSObject *idle);
		static IOReturn systemPowerChanged(void *target, void *refCon, UInt32 messageType, IOService *provider, void *messageArgument, vm_size_t argSize);
		static bool wranglerPublished(void *target, void *refCon, IOService *newService, IONotifier *notifier);
		static IOReturn wranglerPowerChanged(void *target, void *refCon, UInt32 messageType, IOService *provider, void *messageArgument, vm_size_t argSize);
		static void cycle(void *param0, void *param1);

	public:
		/**
		 *  Turn the displays off and on once, for a display clock that is too slow (igfxpwr=4)
		 *
		 *  @return false if this submodule is off or the display wrangler is not there yet
		 */
		bool cycleSoon();
		
		// MARK: Patch Submodule IMP
		void deinit() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modHibernateDisplayCycle;
	
	/**
	 *  -igfxdrrs / enable-drrs (off by default, Kaby, Coffee and Comet Lake): i915 seamless DRRS for the internal
	 *  panel. After a second without a flip or cursor update of the panel the eDP M/N values are set to the lower pixel clock
	 *  the panel lists in its EDID (e.g. 48 Hz instead of 60 Hz); any activity sets Apple's values again. Gen9 has
	 *  no M2/N2 registers, so as i915 intel_drrs.c does there, M1/N1 are rewritten (LINK_N1 last arms them).
	 *  As in i915 the VBT of the firmware must declare seamless DRRS for the panel; -igfxdrrsforce / force-drrs
	 *  goes on without it, BranchDefaults::DRRSWithoutVBT does not ask. -igfxdrrsbat / drrs-battery-only switches on battery power only.
	 *
	 *  -igfxpsr / enable-psr (off by default, never run on a panel with PSR): i915 PSR1 for the internal panel, with
	 *  the same idle and activity tracking (kern_igfx_psr.hpp). Apple's framebuffer switches PSR on for the panels of
	 *  Macs only, so after 200 ms without activity the VSC packet, the panel (DPCD 0x170) and SRD_CTL are set up
	 *  here, and any activity clears SRD_CTL again. PSR and DRRS are never used together: DRRS takes over only when
	 *  PSR is given up. disable-psr (igfxpwr=16) wins over it. The result is in weg-psr-status.
	 *
	 *  -igfxpsr2 / enable-psr2 (off by default, never run on a panel with PSR2): PSR2 where the panel and the mode
	 *  allow it, else PSR1. PSR2 stays on across flips and cursor moves, the hardware then sends the changed lines.
	 *  It is left for what waits for the vertical blank, for gamma, backlight, clock, mode and power changes, for
	 *  DC5 and DC6, and every minute to ask the panel for errors. Why it is not used is in weg-psr2-status.
	 */
	class PanelDRRS: public PatchSubmodule {
	public:
		// AppleIntelFramebufferController::ReadAUX and WriteAUX
		using AUXFunction = IOReturn (*)(AppleIntelFramebufferController *, IORegistryEntry *, uint32_t, uint16_t, void *, void *);

	private:
		static constexpr uint32_t PipeConfEDP = 0x7F008, DataM1 = 0x6F030, DataN1 = 0x6F034,
			LinkM1 = 0x6F040, LinkN1 = 0x6F044, DPLLControl1 = 0x6C058, FrameCount = 0x70040;
		static constexpr uint32_t HTotalEDP = 0x6F000, VTotalEDP = 0x6F00C, VideoDipCtlEDP = 0x6F200,
			VideoDipVscEDP = 0x6F320, SrdCtlEDP = 0x6F800, SrdStatusEDP = 0x6F840, SrdPerfCountEDP = 0x6F844,
			SrdDebugEDP = 0x6F860, DCStateEnable = 0x45504;
		static constexpr uint32_t PSR2CtlEDP = 0x6F900, PSR2StatusEDP = 0x6F940, PSR2SuStatusEDP = 0x6F914,
			PSREventEDP = 0x6F848, TransDdiEDP = 0x6F400, PipeMiscA = 0x70030, ChickenPipeslA = 0x420B0,
			ChickenPar1 = 0x42080, ChickenTransEDP = 0x420CC;
		static constexpr uint32_t DPCDPSRErrorStatus = 0x2006, DPCDPSRSinkStatus = 0x2008, DPCDSyncLatency = 0x2009,
			DPCDALPMStatus = 0x200B;

		bool routed {false};
		// The IGPU, for the DEBUG weg-drrs-* properties
		IORegistryEntry *device {nullptr};
		// lock guards everything below and the register switches
		IOSimpleLock *lock {nullptr};
		void *idleCall {nullptr};
		uint64_t lastActivity {0};
		bool armed {false}, low {false}, unsupported {false};
		uint32_t powerChanges {0}, switches {0};
		// Pixel clocks of the panel in kHz from its EDID, and Apple's values while the panel runs at the low one
		uint32_t highClock {0}, lowClock {0};
		// Framebuffer of the panel, only compared. Until it is known, and if it stays unknown, updates of every framebuffer count
		void *panelFramebuffer {nullptr};
		uint32_t dataHigh {0}, linkHigh {0}, linkLow {0};
		const char *status {nullptr};
		// Physical address of the ACPI OpRegion (PCI config ASLS), which leads to the VBT
		static constexpr uint32_t PCIConfigASLS = 0xFC;
		uint32_t opRegion {0};
		bool ignoreVBT {false}, batteryOnly {false};
		// Power source of batteryOnly: used by the idle call only, but for the last two
		IOService *powerSource {nullptr};
		IONotifier *powerNotifier {nullptr};
		uint32_t externalPower {1}, powerSourceGone {0};

		void arm(uint64_t deadline);
		// hardwareTracked: a change which PSR2 sends to the panel by itself
		void activity(bool hardwareTracked = false);
		void screenUpdate(void *framebuffer, bool hardwareTracked = false);
		// Both require the lock
		void restore(void *controller);
		const char *downclock(void *controller);
		bool readEDID();
		const char *checkVBT(const uint8_t *edid, size_t size, uint32_t &minRefresh);
		void releasePowerSource();
		bool onBattery();
		static IOReturn powerSourceChanged(void *target, void *refCon, UInt32 type, IOService *provider, void *argument, vm_size_t size);
		void publish();
		void measure(void *controller);
		static void idle(thread_call_param_t param0, thread_call_param_t);
		static void registerWritten(void *controller, uint32_t address, uint32_t value);
		static void dcStateWritten(void *controller, uint32_t address, uint32_t value);

		// Which of the two is asked for and not given up. PSR takes the place of DRRS while psr is true
		bool drrs {false}, psr {false};
		// PSR, guarded by lock: SRD_CTL is on, the panel has been set up since the last change of the display, it
		// has PSR enabled in DPCD 0x170, and the idle call is talking to it (a power state change waits for that)
		bool inPSR {false}, sinkPrepared {false}, sinkEnabled {false}, preparing {false}, panelOn {true};
		bool panelChecked {false}, linkStandby {false}, sinkTPS3 {false};
		// Counts the changes of the display, which undo a preparation in flight
		uint32_t generation {0}, auxFailures {0};
		uint32_t idleFrames {0}, tp1Us {0}, tp23Us {0}, setupUs {0};
		// Published: times switched on, SRD_STATUS and SRD_PERF_CNT at the last exit
		uint32_t psrEntries {0}, srdStatus {0}, srdPerfCount {0};
		const char *psrStatus {nullptr};
		// AUX channel of the panel, from Apple's own reads of its receiver capabilities
		AppleIntelFramebufferController *auxController {nullptr};
		IORegistryEntry *auxFramebuffer {nullptr};
		void *auxPath {nullptr};
		AUXFunction orgReadAUX {nullptr}, orgWriteAUX {nullptr};
		uint32_t auxReady {0};
		// PSR2: asked for, the panel can do it, the current or last self refresh is one, and the panel is set up for it
		bool psr2Requested {false}, psr2Panel {false}, inPSR2 {false}, sinkPSR2 {false};
		uint8_t syncLatency {0};
		uint32_t suWidth {0}, suHeight {0}, psr2Tp23Us {0}, ioWakeLines {0}, fastWakeLines {0};
		uint64_t psr2Entered {0};
		// Published: why PSR2 is not used, and PSR2_STATUS, PSR2_SU_STATUS and PSR_EVENT of the last exits
		const char *psr2Reason {nullptr};
		uint32_t psr2Status {0}, psr2SuStatus {0}, psr2Event {0};

		uint64_t idleTime() const;
		bool readDPCD(uint32_t address, void *buffer, uint16_t length);
		bool writeDPCD(uint32_t address, uint8_t value);
		OSData *copyPanelEDID();
		// All run on the idle call, without the lock
		const char *checkPanel();
		const char *checkSink(void *controller);
		const char *prepareSink(bool psr2);
		void disableSink();
		void idlePSR();
		// These require the lock
		bool modeAllowsPSR2(void *controller);
		const char *enterPSR(void *controller, bool psr2);
		void leavePSR(void *controller);
		// Off until the next boot
		void abandonPSR(const char *reason);
		const char *auxFailed();
		bool waitPSRIdle(void *controller, bool canSleep);
		void publishPSR();

		uintptr_t (*orgConfigureVBL)(void *, void *, void *, bool, bool) {nullptr};
		static uintptr_t wrapConfigureVBL(void *controller, void *framebuffer, void *displayPath, bool enable, bool locked);
		uintptr_t (*orgWaitForVBlank)(void *, void *, uint32_t) {nullptr};
		static uintptr_t wrapWaitForVBlank(void *controller, void *framebuffer, uint32_t count);
		uintptr_t (*orgGammaTransaction)(void *, void *, void *) {nullptr};
		static uintptr_t wrapGammaTransaction(void *framebuffer, void *pipe, void *arguments);
		uintptr_t (*orgPlaneGammaTransaction)(void *, void *, bool) {nullptr};
		static uintptr_t wrapPlaneGammaTransaction(void *framebuffer, void *pipe, bool flag);
		uintptr_t (*orgUpdateCDClk)(void *) {nullptr};
		static uintptr_t wrapUpdateCDClk(void *controller);

		IOReturn (*orgPerformFlip)(void *, void *, unsigned long long, void *) {nullptr};
		static IOReturn wrapPerformFlip(void *framebuffer, void *transaction, unsigned long long id, void *params);
		uintptr_t (*orgSetCursorState)(void *, void *, int, int, bool, bool) {nullptr};
		static uintptr_t wrapSetCursorState(void *controller, void *framebuffer, int x, int y, bool visible, bool force);
		IOReturn (*orgSetPowerState)(void *, uint32_t) {nullptr};
		static IOReturn wrapSetPowerState(void *framebuffer, uint32_t state);

		MMIOWriteInjectionDescriptor dPipeConf {PipeConfEDP, registerWritten};
		MMIOWriteInjectionDescriptor dDataM {DataM1, registerWritten};
		MMIOWriteInjectionDescriptor dDataN {DataN1, registerWritten};
		MMIOWriteInjectionDescriptor dLinkM {LinkM1, registerWritten};
		MMIOWriteInjectionDescriptor dLinkN {LinkN1, registerWritten};
		MMIOWriteInjectionDescriptor dDCState {DCStateEnable, dcStateWritten};

	public:
		/**
		 *  Why PSR cannot be used here, nullptr if it can or was not asked for
		 */
		static const char *psrRefusal(DeviceInfo *info);
		/**
		 *  -igfxpsr / enable-psr or -igfxpsr2 / enable-psr2 was given and can be used
		 */
		static bool psrRequested(DeviceInfo *info);
		/**
		 *  Take the AUX channel of the internal panel, from a read of its receiver capabilities
		 */
		void setAUX(AppleIntelFramebufferController *controller, IORegistryEntry *framebuffer, void *displayPath, AUXFunction read);
		/**
		 *  Leave self refresh before a change of the screen, without touching DRRS
		 */
		void exitPSR();
		/**
		 *  Before an AUX transfer of the framebuffer: self refresh uses the AUX channel of the panel by itself
		 */
		void beforeAUX(IORegistryEntry *framebuffer);

		// MARK: Patch Submodule IMP
		void init() override;
		void deinit() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modPanelDRRS;

	/**
	 *  Dithers the internal panel to its 6 bits per color (-igfxdither6 / enable-dither-6bpc)
	 */
	class PanelDithering: public PatchSubmodule {
		static constexpr uint32_t PipeMiscA = 0x70030, TransDdiEDP = 0x6F400;
		// The IGPU, for the DEBUG weg-dither-* properties
		IORegistryEntry *device {nullptr};
		thread_call_t edidCall {nullptr};
		// 0: EDID not read yet, 1: 6 bpc, -1: anything else
		int panel {0};

		static void readPanel(thread_call_param_t param0, thread_call_param_t);
		static void wrapPipeMisc(void *controller, uint32_t address, uint32_t value);

		MMIOWriteInjectionDescriptor dPipeMisc {PipeMiscA, wrapPipeMisc};

	public:
		// MARK: Patch Submodule IMP
		void init() override;
		void deinit() override;
		void processKernel(KernelPatcher &patcher, DeviceInfo *info) override;
		void processFramebufferKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) override;
	} modPanelDithering;
	
	/**
	 *  A collection of shared submodules
	 */
	PatchSubmodule *sharedSubmodules[3] = {
		&modFramebufferControllerAccessSupport,
		&modMMIORegistersReadSupport,
		&modMMIORegistersWriteSupport
	};
	
	/**
	 *  A collection of submodules
	 */
	PatchSubmodule *submodules[26] = {
		&modDVMTCalcFix,
		&modDPCDMaxLinkRateFix,
		&modCoreDisplayClockFix,
		&modCoreDisplayClockLimit,
		&modHDMIDividersCalcFix,
		&modLSPCONDriverSupport,
		&modAdvancedI2COverAUXSupport,
		&modRPSControlPatch,
		&modForceWakeWorkaround,
		&modForceCompleteModeset,
		&modForceOnlineDisplay,
		&modAGDCDisabler,
		&modTypeCCheckDisabler,
		&modBlackScreenFix,
		&modPAVPDisabler,
		&modReadDescriptorPatch,
		&modBacklightRegistersFix,
		&modBacklightRegistersAltFix,
		&modBacklightSmoother,
		&modDisplayPowerSaving,
		&modFramebufferDebugSupport,
		&modMaxPixelClockOverride,
		&modDisplayDataBufferEarlyOptimizer,
		&modHibernateDisplayCycle,
		&modPanelDRRS,
		&modPanelDithering,
	};
	
	/**
	 * Prevent IntelAccelerator from starting.
	 */
	bool disableAccel {false};
	
	/**
	 *  Perform platform table dump to ioreg
	 */
	bool dumpPlatformTable {false};

	/**
	 *  Perform automatic DP -> HDMI replacement
	 */
	bool hdmiAutopatch {false};

	/**
	 *  Supports GuC firmware
	 */
	bool supportsGuCFirmware {false};

	/**
	 *  Currently loading GuC firmware
	 */
	bool performingFirmwareLoad {false};

	/**
	 *  Framebuffer address space start
	 */
	uint8_t *framebufferStart {nullptr};

	/**
	 *  Framebuffer address space size
	 */
	size_t framebufferSize {0};

	/**
	 *  Pointer to the original GuC firmware
	 */
	uint8_t *gKmGen9GuCBinary {nullptr};

	/**
	 *  Pointer to the original GuC firmware signature
	 */
	uint8_t *signaturePointer {nullptr};

	/**
	 *  Pointer to GuC firmware upload size assignment
	 */
	uint32_t *firmwareSizePointer {nullptr};

	/**
	 *  Dummy firmware buffer to store unused old firmware in
	 */
	uint8_t *dummyFirmwareBuffer {nullptr};

	/**
	 *  Actual firmware buffer we store our new firmware in
	 */
	uint8_t *realFirmwareBuffer {nullptr};

	/**
	 *  Actual intercepted binary sizes
	 */
	uint32_t realBinarySize {};

	/**
	 *  Explore the framebuffer structure in Apple's Intel graphics driver
	 */
	struct AppleIntelFramebufferExplorer {
		/**
		 *  [Convenient] Retrieve the framebuffer index
		 *
		 *  @param framebuffer An `AppleIntelFramebuffer` instance
		 *  @param index The framebuffer index on return
		 *  @return `true` on success, `false` if the framebuffer is NULL or the index does not exist.
		 */
		static bool getIndex(IORegistryEntry *framebuffer, uint32_t &index) {
			if (framebuffer == nullptr)
				return false;
			
			auto idxnum = OSDynamicCast(OSNumber, framebuffer->getProperty("IOFBDependentIndex"));
			if (idxnum != nullptr) {
				index = idxnum->unsigned32BitValue();
				return true;
			}
			return false;
		}
	};

	/**
	 *  copyExistingServices wrapper used to rename Gen6Accelerator from userspace calls
	 */
	static OSObject *wrapCopyExistingServices(OSDictionary *matching, IOOptionBits inState, IOOptionBits options);

	/**
	 *  The Intel framebuffer reads dc6config (0 to 3, default 3) with PE_parse_boot_argn. The "dc6config" IGPU property
	 *  (4 bytes of Data) answers that call when no boot-arg of that name exists, so the boot-arg wins.
	 */
	mach_vm_address_t orgParseBootArgn {};
	uint32_t dc6config {0};
	static int wrapParseBootArgn(const char *arg, void *value, int length);

	/**
	 * Apply patches under dict Development
	 */
	static bool applyDevelopmentPatches(IOService *that);

	/**
	 *  Apply patches for Skylake when spoofing Kaby Lake
	 */
	static bool applySklAsKblPatches(IOService *that);

	/**
	 *  IntelAccelerator::start wrapper to support vesa mode, force OpenGL, prevent fw loading, etc.
	 */
	static bool wrapAcceleratorStart(IOService *that, IOService *provider);

	/**
	 *  AppleIntelFramebufferController::getOSInformation wrapper to patch framebuffer data
	 */
	static bool wrapGetOSInformation(IOService *that);

	/**
	 *  IGHardwareGuC::loadGuCBinary wrapper to feed updated (compatible GuC)
	 */
	static bool wrapLoadGuCBinary(void *that, bool flag);
	
	/**
	 *	AppleIntelHDGraphicsFB::TrainFDI wrapper to set correct link width settings on device
	 */
	static void wrapTrainFDI(IOService *that, int32_t value, void *params);

	/**
	 *  Actual firmware loader
	 *
	 *  @param that  IGScheduler4 instance
	 *
	 *  @return true on success
	 */
	static bool wrapLoadFirmware(IOService *that);

	/**
	 *  Handle sleep event
	 *
	 *  @param that  IGScheduler4 instance
	 */
	static void wrapSystemWillSleep(IOService *that);

	/**
	 *  Handle wake event
	 *
	 *  @param that  IGScheduler4 instance
	 */
	static void wrapSystemDidWake(IOService *that);

	/**
	 *  IGHardwareGuC::initSchedControl wrapper to avoid incompatibilities during GuC load
	 */
	static bool wrapInitSchedControl(void *that, void *ctrl);

	/**
	 *  IGSharedMappedBuffer::withOptions wrapper to prepare for GuC firmware loading
	 */
	static void *wrapIgBufferWithOptions(void *accelTask, unsigned long size, unsigned int type, unsigned int flags);

	/**
	 *  IGMappedBuffer::getGPUVirtualAddress wrapper to trick GuC firmware virtual addresses
	 */
	static uint64_t wrapIgBufferGetGpuVirtualAddress(void *that);

	/**
	 *  Load GuC-specific patches and hooks
	 *
	 *  @param patcher KernelPatcher instance
	 *  @param index   kinfo handle for graphics driver
	 *  @param address kinfo load address
	 *  @param size    kinfo memory size
	 */
	bool loadIGScheduler4Patches(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);

	/**
	 *  Load user-specified arguments from IGPU device
	 *
	 *  @param igpu                IGPU device handle
	 *  @param currentFramebuffer  current framebuffer id number
	 *
	 *  @return true if there is anything to do
	 */
	bool loadPatchesFromDevice(IORegistryEntry *igpu, uint32_t currentFramebuffer);

	/**
	 *  Find the framebuffer id in data
	 *
	 *  @param framebufferId    Framebuffer id to search
	 *  @param startingAddress  Start address of data to search
	 *  @param maxSize          Maximum size of data to search
	 *
	 *  @return pointer to address in data or nullptr
	 */
	uint8_t *findFramebufferId(uint32_t framebufferId, uint8_t *startingAddress, size_t maxSize);

#ifdef DEBUG
	/**
	 * Calculate total size of platform table list, including termination entry (FFFFFFFF 00000000)
	 *
	 * @param maxSize			Maximum size of data to search
	 *
	 * @return size of data
	 */
	size_t calculatePlatformListSize(size_t maxSize);

	/**
	 * Write platform table data to ioreg
	 *
	 * @param subKeyName		ioreg subkey (under IOService://IOResources/WhateverGreen)
	 */
	void writePlatformListData(const char *subKeyName);
#endif

	/**
	 *  Patch data without changing kernel protection
	 *
	 *  @param patch            KernelPatcher instance
	 *  @param startingAddress  Start address of data to search
	 *  @param maxSize          Maximum size of data to search
	 *
	 *  @return true if patched anything
	 */
	bool applyPatch(const KernelPatcher::LookupPatch &patch, uint8_t *startingAddress, size_t maxSize);
	
	/**
	 *  Add int to dictionary.
	 *
	 *  @param dict		OSDictionary instance.
	 *  @param key		Key to add.
	 *  @param value 	Value to add.
	 *
	 *  @return true if added
	 */
	bool setDictUInt32(OSDictionary *dict, const char *key, UInt32 value);

	/**
	 *  Patch platformInformationList
	 *
	 *  @param framebufferId               Framebuffer id
	 *  @param platformInformationList     PlatformInformationList pointer
	 *
	 *  @return true if patched anything
	 */
	template <typename T>
	bool applyPlatformInformationListPatch(uint32_t framebufferId, T *platformInformationList);

	/**
	 *  Extended patching called from applyPlatformInformationListPatch
	 *
	 *  @param frame               pointer to Framebuffer data
	 *
	 */
	template <typename T>
	void applyPlatformInformationPatchEx(T* frame);

	/**
	 *  Apply framebuffer patches
	 */
	void applyFramebufferPatches();

	/**
	 *  Patch platformInformationList with DP to HDMI connector type replacements
	 *
	 *  @param framebufferId               Framebuffer id
	 *  @param platformInformationList     PlatformInformationList pointer
	 *
	 *  @return true if patched anything
	 */
	template <typename T>
	bool applyDPtoHDMIPatch(uint32_t framebufferId, T *platformInformationList);

	/**
	 *  Apply DP to HDMI automatic connector type changes
	 */
	void applyHdmiAutopatch();
	
	/**
	 *	Apply patches for first generation framebuffer.
	 */
	void applyWestmerePatches(KernelPatcher &patcher);
	
	/**
	 *	Apply I/O registry FeatureControl and FBCControl patches for first generation framebuffer.
	 */
	void applyWestmereFeaturePatches(IOService *framebuffer);
};

#endif /* kern_igfx_hpp */
