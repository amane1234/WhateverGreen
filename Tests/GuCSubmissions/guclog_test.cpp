//
//  Host test of the submission log GuC recovery replays from (igfxfw=1).
//  clang++ -std=c++17 -fsanitize=address,undefined Tests/GuCSubmissions/guclog_test.cpp && ./a.out
//

#include <stdio.h>
#include "../../WhateverGreen/kern_igfx_guclog.hpp"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf(__VA_ARGS__); printf("\n"); } } while (0)

int main() {
	static GuCSubmissions s {};
	GuCSubmissions::Entry e {};
	int a, b, hung;

	s.add({&a, 100, 1, 0, false});
	s.add({&b, 40, 1, 1, true});
	s.add({&hung, 8, 1, 2, false});
	const uint32_t end = s.count;
	CHECK(s.replay(0, end, &hung, e) && e.context == &a && e.tail == 100, "unfinished work is replayed");
	CHECK(s.replay(1, end, &hung, e) && e.flag && e.index == 1, "with everything that was logged");

	// Submitted while the replay runs
	s.add({&a, 200, 2, 0, false});
	s.add({&hung, 16, 2, 2, false});
	CHECK(!s.replay(0, end, &hung, e), "an older tail must not follow a newer one");
	CHECK(s.replay(1, end, &hung, e), "other contexts are not held back");
	CHECK(s.replay(2, end, &hung, e) && e.stamp == 1, "every stamp of the hung context is written again");

	s.forget(&b);
	CHECK(!s.replay(1, end, &hung, e), "a freed context is left alone");

	for (uint32_t i = 0; i < GuCSubmissions::Size; i++)
		s.add({&b, i, i, 1, false});
	CHECK(s.oldest() == 5 && !s.replay(2, end, &hung, e), "overwritten entries are not replayed");
	CHECK(s.replay(s.oldest(), s.count, &hung, e) && e.tail == 0, "the oldest one kept");

	// The slot of number 0 now holds a later submission of the hung context, which is not number 0
	static GuCSubmissions w {};
	w.add({&a, 1, 1, 0, false});
	for (uint32_t i = 0; i < GuCSubmissions::Size; i++)
		w.add({&hung, i, i, 2, false});
	CHECK(!w.replay(0, 1, &hung, e), "an overwritten number does not stand for its successor");

	printf(failures ? "%d failure(s)\n" : "all tests passed\n", failures);
	return failures ? 1 : 0;
}
