//
//  kern_igfx_guclog.hpp
//  WhateverGreen
//
//  The last submissions to GuC (igfxfw=1), to submit unfinished work again after a GPU hang.
//  Free of kernel headers for Tests/GuCSubmissions. The caller holds the lock.
//

#ifndef kern_igfx_guclog_hpp
#define kern_igfx_guclog_hpp

#include <stdint.h>

struct GuCSubmissions {
	static constexpr uint32_t Size = 512;
	struct Entry {
		void *context;
		uint32_t tail, stamp, index; // index of the stamp, to tell without the context whether it is finished
		bool flag;
	};
	Entry log[Size];
	// All submissions ever, the number of the next one
	uint32_t count;

	uint32_t oldest() const { return count > Size ? count - Size : 0; }
	Entry &at(uint32_t number) { return log[number % Size]; }
	void add(const Entry &entry) { log[count++ % Size] = entry; }

	void forget(void *context) {
		for (auto &entry : log)
			if (entry.context == context)
				entry.context = nullptr;
	}

	// Whether to submit this one again, for a replay of the submissions before `end`. Work that came in since the
	// replay began has a later tail of the same ring, so an older one after it would take the tail back
	bool replay(uint32_t number, uint32_t end, const void *hung, Entry &entry) {
		if (number < oldest())
			return false;
		entry = at(number);
		if (!entry.context)
			return false;
		// The ring of the hung context starts over, all of its stamps are written again
		if (entry.context == hung)
			return true;
		for (uint32_t i = end > oldest() ? end : oldest(); i < count; i++)
			if (at(i).context == entry.context)
				return false;
		return true;
	}
};

#endif /* kern_igfx_guclog_hpp */
