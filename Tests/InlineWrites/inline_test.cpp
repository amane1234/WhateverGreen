//
//  Host test of kern_igfx_inline.hpp:
//  clang++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined Tests/InlineWrites/inline_test.cpp -o inline_test && ./inline_test
//

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "../../WhateverGreen/kern_igfx_inline.hpp"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static constexpr uint64_t MMIO = 0xffffff8100000000;

// Decodes one sequence and runs it on registers that hold 0x1000 * number
static bool run(const uint8_t *bytes, size_t length, unsigned controller, uint64_t (&regs)[16], uint32_t &address, uint32_t &value) {
	for (unsigned i = 0; i < 16; ++i)
		regs[i] = 0x1000 * i;
	InlinedStore store;
	if (!decodeInlinedWrite(bytes, length, controller, store))
		return false;
	emulateInlinedWrite(store, regs, MMIO, address, value);
	return true;
}

int main() {
	uint64_t r[16];
	uint32_t a = 0, v = 0;

	// movq 0x1a08(%r14), %rsi; movl %edx, (%rsi,%rcx)
	const uint8_t computed[] {0x49, 0x8B, 0xB6, 0x08, 0x1A, 0x00, 0x00, 0x89, 0x14, 0x0E};
	CHECK(run(computed, sizeof(computed), 14, r, a, v));
	CHECK(r[6] == MMIO && a == 0x1000 && v == 0x2000);
	// another controller register, a cut sequence, another offset of the load
	CHECK(!run(computed, sizeof(computed), 3, r, a, v));
	CHECK(!run(computed, sizeof(computed) - 1, 14, r, a, v));
	uint8_t other[sizeof(computed)];
	for (size_t i = 0; i < sizeof(computed); ++i)
		other[i] = computed[i];
	other[3] = 0x10;
	CHECK(!run(other, sizeof(other), 14, r, a, v));
	// the base of the store is not the loaded register
	other[3] = 0x08;
	other[9] = 0x0A;
	CHECK(!run(other, sizeof(other), 14, r, a, v));

	// movq 0x1a08(%rbx), %r8; movl %edi, (%r8,%rsi)
	const uint8_t extended[] {0x4C, 0x8B, 0x83, 0x08, 0x1A, 0x00, 0x00, 0x41, 0x89, 0x3C, 0x30};
	CHECK(run(extended, sizeof(extended), 3, r, a, v));
	CHECK(r[8] == MMIO && a == 0x6000 && v == 0x7000);

	// movl %r14d, 0x138124(%rax)
	const uint8_t fixed[] {0x44, 0x89, 0xB0, 0x24, 0x81, 0x13, 0x00};
	CHECK(run(fixed, sizeof(fixed), 3, r, a, v));
	CHECK(a == 0x138124 && v == 0xE000 && r[0] == 0);

	// movl $0xc0000000, 0xc8250(%rax)
	const uint8_t immediate[] {0xC7, 0x80, 0x50, 0x82, 0x0C, 0x00, 0x00, 0x00, 0x00, 0xC0};
	CHECK(run(immediate, sizeof(immediate), 3, r, a, v));
	CHECK(a == 0xC8250 && v == 0xC0000000);

	// orl %esi, %r8d; movl %r8d, (%rdx,%rax)
	const uint8_t orRegister[] {0x41, 0x09, 0xF0, 0x44, 0x89, 0x04, 0x02};
	CHECK(run(orRegister, sizeof(orRegister), 7, r, a, v));
	CHECK(a == 0 && v == 0xE000 && r[8] == 0xE000 && r[2] == 0x2000);

	// orl $0x2800, %r8d; movl %r8d, (%rdx,%rcx)
	const uint8_t orImmediate[] {0x41, 0x81, 0xC8, 0x00, 0x28, 0x00, 0x00, 0x44, 0x89, 0x04, 0x0A};
	CHECK(run(orImmediate, sizeof(orImmediate), 7, r, a, v));
	CHECK(a == 0x1000 && v == (0x8000 | 0x2800) && r[8] == v);

	// andl keeps bits, it is not a write of a value; a 64-bit store is not a register write
	const uint8_t andl[] {0x81, 0xA0, 0x30, 0x00, 0x07, 0x00, 0xFF, 0xFF, 0xDF, 0xFF};
	const uint8_t wide[] {0x48, 0x89, 0x81, 0x54, 0x82, 0x0C, 0x00};
	CHECK(!run(andl, sizeof(andl), 3, r, a, v));
	CHECK(!run(wide, sizeof(wide), 3, r, a, v));

	// Every site of the table decodes, is long enough for a call and ends before the next one of its function
	const size_t count = sizeof(inlinedWrites) / sizeof(inlinedWrites[0]);
	for (size_t i = 0; i < count; ++i) {
		auto &site = inlinedWrites[i];
		InlinedStore store;
		CHECK(site.length >= 5 && site.length <= sizeof(site.bytes));
		CHECK(decodeInlinedWrite(site.bytes, site.length, site.controller, store));
		CHECK(i + 1 == count || inlinedWrites[i + 1].symbol != site.symbol || site.offset + site.length <= inlinedWrites[i + 1].offset);
	}
	std::printf("%zu sites\n", count);
	return 0;
}
