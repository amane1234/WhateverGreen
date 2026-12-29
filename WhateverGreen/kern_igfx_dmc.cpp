//
//  kern_igfx_dmc.cpp
//  WhateverGreen
//
//  Loading of the DMC firmware (-igfxdmc).
//

/*
* Portions Copyright © 2013 Intel Corporation
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice (including the next
* paragraph) shall be included in all copies or substantial portions of the
* Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
* IN THE SOFTWARE.
*/

#include "kern_igfx_pm.hpp"

// i915 intel_dmc.c (parse_dmc_fw): the Kaby, Coffee and Comet Lake file is a 128 byte CSS header, a 256 byte package
// header (16 bytes and 20 entries of 12 bytes), the DMC header v1 (128 bytes) and the payload. This takes the entry
// for every stepping ('*' '*'), which is the only one of i915/kbl_dmc_ver1_04.bin. Returns an error text or nullptr.
const char *IGFX::DMCLoader::parseDMC(const uint8_t *data, size_t size) {
	constexpr size_t cssSize = 128, packageSize = 256, headerSize = 128, maxPayload = 0x3000;
	auto word = [&](size_t offset) { uint32_t value; memcpy(&value, data + offset, sizeof(value)); return value; };
	if (size < cssSize + packageSize + headerSize)
		return "the file is too small";
	if (word(0) != 9 || word(4) * 4ULL != cssSize)
		return "not a DMC firmware file (CSS header)";
	const uint8_t *package = data + cssSize;
	if (package[1] != 1 || package[0] * 4U != packageSize)
		return "unsupported package header";
	const uint32_t entries = word(cssSize + 12);
	if (!entries || entries > 20)
		return "wrong number of firmware entries";
	uint64_t offset = UINT64_MAX;
	for (uint32_t i = 0; i < entries; ++i) {
		const uint8_t *entry = package + 16 + i * 12;
		if (entry[2] == '*' && entry[3] == '*') {
			uint32_t dwords;
			memcpy(&dwords, entry + 4, sizeof(dwords));
			offset = cssSize + packageSize + dwords * 4ULL;
			break;
		}
	}
	if (offset == UINT64_MAX)
		return "no firmware entry for every stepping";
	if (offset > size || size - offset < headerSize)
		return "the file is truncated";
	const size_t header = static_cast<size_t>(offset);
	if (word(header) != 0x40403E3E || data[header + 4] != headerSize || data[header + 5] != 1)
		return "unsupported DMC header";
	const uint32_t dwords = word(header + 12), count = word(header + 20);
	if (!count || count > 8)
		return "wrong number of MMIO writes";
	if (!dwords || dwords > maxPayload / 4 || size - header - headerSize < dwords * 4ULL)
		return "wrong payload size";
	// intel_dmc.c dmc_mmio_addr_sanity_check: DMC_MMIO_START_RANGE to DMC_MMIO_END_RANGE
	for (uint32_t i = 0; i < count; ++i) {
		dmcMmioAddr[i] = word(header + 24 + i * 4);
		dmcMmioData[i] = word(header + 56 + i * 4);
		if (dmcMmioAddr[i] < 0x80000 || dmcMmioAddr[i] > 0x8FFFF)
			return "the MMIO writes of the file are outside the DMC range";
	}
	dmcMmioCount = count;
	dmcPayloadDwords = dwords;
	dmcPayload = reinterpret_cast<const uint32_t *>(data + header + headerSize);
	return nullptr;
}

void IGFX::DMCLoader::readDMC(void *param0, void *) {
	auto &self = *static_cast<DMCLoader *>(param0);
	size_t size = 0;
	auto image = FileIO::readFileToBuffer(self.dmcPath, size);
	const char *error = image ? self.parseDMC(image, size) : "the firmware file cannot be read";
	if (error) {
		// Only one reading at a time, so nothing else touches dmcReadLogged
		if (error != self.dmcReadLogged) {
			self.dmcReadLogged = error;
			SYSLOG(log, "DMC firmware: %s (%s)%s", error, self.dmcPath, image ? "" : ", trying again every 30 s");
		}
		if (image)
			Buffer::deleter(image);
		uint64_t period;
		// A missing file may only mean the volume is not mounted yet. A file that is wrong stays refused
		nanoseconds_to_absolutetime(30ULL * 1000 * 1000 * 1000, &period);
		__atomic_store_n(&self.dmcReadNext, mach_absolute_time() + period, __ATOMIC_RELAXED);
		__atomic_store_n(&self.dmcFile, image ? 3U : 0U, __ATOMIC_RELEASE);
		return;
	}
	self.dmcImage = image;
	SYSLOG(log, "DMC firmware: read %zu bytes, %u dwords of program and %u register writes", size, self.dmcPayloadDwords, self.dmcMmioCount);
	__atomic_store_n(&self.dmcFile, 2U, __ATOMIC_RELEASE);
}

// i915 dmc_load_program and gen9_set_dc_state_debugmask: the program goes to the DMC program storage, then the register
// writes of the file (event handler and base pointers), then DC_STATE_DEBUG gets MASK_CORES | MASK_MEMORY_UP. i915 reads
// the first program dword and every written register back (assert_dmc_loaded); the last dword is read here as well,
// because a power well that is off drops the writes.
const char *IGFX::DMCLoader::loadDMC(void *controller) {
	auto &s = *callbackIGFX;
	for (uint32_t i = 0; i < dmcPayloadDwords; ++i)
		s.writeRegister32(controller, DMCProgram + i * 4, dmcPayload[i]);
	for (uint32_t i = 0; i < dmcMmioCount; ++i)
		s.writeRegister32(controller, dmcMmioAddr[i], dmcMmioData[i]);
	const uint32_t debug = s.readRegister32(controller, DCStateDebug);
	if (debug != UINT32_MAX)
		s.writeRegister32(controller, DCStateDebug, debug | 3U);
	if (s.readRegister32(controller, DMCProgram) != dmcPayload[0] ||
		s.readRegister32(controller, DMCProgram + (dmcPayloadDwords - 1) * 4) != dmcPayload[dmcPayloadDwords - 1])
		return "the program was not accepted (the display power well may be off)";
	for (uint32_t i = 0; i < dmcMmioCount; ++i)
		if (s.readRegister32(controller, dmcMmioAddr[i]) != dmcMmioData[i])
			return "a register of the firmware did not read back";
	return nullptr;
}

// HSW_PWR_WELL_CTL1 and 2 (BIOS and driver): SKL_PW_CTL_IDX_PW_1 is 14, its state bit 1 << (14 * 2)
static bool displayWellOn(uint32_t bios, uint32_t driver) {
	return (bios != UINT32_MAX && (bios & (1U << 28))) || (driver != UINT32_MAX && (driver & (1U << 28)));
}

// Reads the DMC registers once a second from the notification. Loads only while DMC_SSP_BASE and DMC_HTP_SKL both read
// zero (a firmware that is present, from the EFI or from a previous load, is left alone) and DC_STATE_EN is 0, as
// i915 loads with the DC states off. Gives up after three loads in a row that did not last until the next look, until the
// next wake; a firmware that ran and was lost later (display sleep) is loaded again.
void IGFX::DMCLoader::manageDMC() {
	auto &rps = callbackIGFX->modRPSControlPatch;
	const uint64_t now = mach_absolute_time();
	if (now < __atomic_load_n(&dmcNext, __ATOMIC_RELAXED))
		return;
	uint32_t idle = 0;
	if (!__atomic_compare_exchange_n(&dmcBusy, &idle, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	uint64_t period;
	nanoseconds_to_absolutetime(1000ULL * 1000 * 1000, &period);
	__atomic_store_n(&dmcNext, now + period, __ATOMIC_RELAXED);
	const char *status = nullptr;
	const uint32_t file = __atomic_load_n(&dmcFile, __ATOMIC_ACQUIRE);
	if (file == 0) {
		uint32_t zero = 0;
		if (now >= __atomic_load_n(&dmcReadNext, __ATOMIC_RELAXED) && dmcCall &&
			__atomic_compare_exchange_n(&dmcFile, &zero, 1U, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			thread_call_enter(static_cast<thread_call_t>(dmcCall));
		status = "waiting for the firmware file";
	} else if (file == 1) {
		status = "waiting for the firmware file";
	} else if (file == 3) {
		status = "off: the firmware file is refused";
	} else {
		auto controller = callbackIGFX->defaultController();
		const auto epoch = callbackIGFX->token();
		if (!controller || !callbackIGFX->beginAccess(controller, epoch)) {
			status = "waiting: no access to the controller";
		} else {
			const uint64_t key = rps.powerKey(epoch);
			if (key != dmcKey) {
				dmcKey = key;
				dmcAttempts = 0;
				dmcOurs = false;
			}
			const uint32_t ssp = callbackIGFX->readRegister32(controller, DMCSspBase);
			const uint32_t htp = callbackIGFX->readRegister32(controller, DMCHtp);
			const uint32_t dc = callbackIGFX->readRegister32(controller, DisplayFilters::DCStateEnable);
			if (ssp == UINT32_MAX || htp == UINT32_MAX || dc == UINT32_MAX)
				status = "waiting: the DMC registers are unreadable";
			else if (ssp || htp) {
				status = dmcOurs ? "loaded by WhateverGreen" : "present";
				dmcAttempts = 0;
				// i915 sets DC_STATE_DEBUG (MASK_CORES | MASK_MEMORY_UP) after every load of the firmware; one that
				// the EFI loaded may have left it clear, which could keep the DMC out of DC5. Once per wake
				const uint32_t debug = callbackIGFX->readRegister32(controller, DCStateDebug);
				if (!dc && debug != UINT32_MAX && (debug & 3U) != 3U && dmcDebugKey != key) {
					dmcDebugKey = key;
					callbackIGFX->writeRegister32(controller, DCStateDebug, debug | 3U);
					SYSLOG(log, "DMC firmware: DC_STATE_DEBUG 0x%x -> 0x%x", debug, callbackIGFX->readRegister32(controller, DCStateDebug));
				}
			}
			else if (dc)
				status = "not loaded: DC states are enabled";
			else if (dmcAttempts >= 3)
				status = "gave up: three loads in a row failed";
			else if (!displayWellOn(callbackIGFX->readRegister32(controller, 0x45400), callbackIGFX->readRegister32(controller, 0x45404)))
				// The display sleeps: a write would be dropped and count as a failed attempt
				status = "waiting: the display power well is off";
			else {
				++dmcAttempts;
				const char *error = loadDMC(controller);
				dmcOurs = !error;
				// The display can lose the firmware every time it sleeps: do not fill the log
				if (dmcLoadsLogged < 16) {
					++dmcLoadsLogged;
					if (error)
						SYSLOG(log, "DMC firmware: attempt %u: %s", dmcAttempts, error);
					else
						SYSLOG(log, "DMC firmware: loaded (%u dwords)", dmcPayloadDwords);
				}
				status = error ? "load failed, retrying" : "loaded by WhateverGreen";
			}
			callbackIGFX->endAccess();
		}
	}
	if (status != dmcLogged) {
		dmcLogged = status;
		SYSLOG(log, "DMC firmware: %s", status);
		rps.publish("weg-dmc-status", status);
	}
	__atomic_fetch_and(&dmcBusy, ~1U, __ATOMIC_RELEASE);
}
