//
//  kern_igfx_uuid.hpp
//  WhateverGreen
//
//  Tell the builds of a kext apart, for code that depends on offsets of one build.
//

#ifndef kern_igfx_uuid_hpp
#define kern_igfx_uuid_hpp

#include <mach-o/loader.h>
#include <stdint.h>
#include <string.h>

// Whether the kext loaded at address is the build with this LC_UUID
static inline bool matchesUUID(mach_vm_address_t address, size_t size, const uint8_t (&uuid)[16]) {
	if (!address || size < sizeof(mach_header_64))
		return false;
	auto *header = reinterpret_cast<const mach_header_64 *>(address);
	if (header->magic != MH_MAGIC_64 || header->sizeofcmds > size - sizeof(*header))
		return false;
	auto cursor = reinterpret_cast<const uint8_t *>(header + 1);
	size_t remaining = header->sizeofcmds;
	for (uint32_t i = 0; i < header->ncmds && remaining >= sizeof(load_command); ++i) {
		auto cmd = reinterpret_cast<const load_command *>(cursor);
		if (cmd->cmdsize < sizeof(*cmd) || cmd->cmdsize > remaining)
			return false;
		if (cmd->cmd == LC_UUID)
			return cmd->cmdsize == sizeof(uuid_command) &&
				memcmp(reinterpret_cast<const uuid_command *>(cmd)->uuid, uuid, sizeof(uuid)) == 0;
		cursor += cmd->cmdsize;
		remaining -= cmd->cmdsize;
	}
	return false;
}

#endif /* kern_igfx_uuid_hpp */
