//
//  Host test of the check -igfxblt makes before it falls back to the hooks of -igfxblr.
//  clang++ -std=c++17 -fsanitize=address,undefined Tests/RegisterCalls/regcall_test.cpp && ./a.out
//

#include <stdio.h>
#include <string.h>
#include "../../WhateverGreen/kern_igfx_regcall.hpp"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf(__VA_ARGS__); printf("\n"); } } while (0)

int main() {
	const uint64_t address = 0xffffff8001000000ULL, target = address - 0x1000;
	uint8_t code[64];
	auto put = [&](size_t at, uint8_t opcode, uint32_t value) {
		code[at] = opcode;
		for (int i = 0; i < 4; i++)
			code[at + 1 + i] = static_cast<uint8_t>(value >> (8 * i));
	};
	auto call = [&](size_t at, uint64_t to) { put(at, 0xE8, static_cast<uint32_t>(to - (address + at + 5))); };
	auto clear = [&]() { memset(code, 0x90, sizeof(code)); };

	clear();
	put(8, 0xBE, 0xC8254); // movl $0xc8254, %esi
	call(16, target);
	CHECK(callsWithRegister(code, sizeof(code), address, target, 0xC8254), "a call with the register");
	CHECK(!callsWithRegister(code, sizeof(code), address, target, 0xC8258), "not with another register");
	CHECK(!callsWithRegister(code, sizeof(code), address, target + 1, 0xC8254), "not of another function");
	CHECK(!callsWithRegister(code, 20, address, target, 0xC8254), "the call ends outside of the code");
	CHECK(callsWithRegister(code, 21, address, target, 0xC8254), "the call ends with the code");

	clear();
	code[7] = 0x89; // movl %edi, 0xc8254(%rsi), an inlined write
	put(8, 0xBE, 0xC8254);
	CHECK(!callsWithRegister(code, sizeof(code), address, target, 0xC8254), "an inlined write");

	clear();
	put(0, 0xBE, 0xC8254);
	call(40, target);
	CHECK(!callsWithRegister(code, sizeof(code), address, target, 0xC8254), "a call too far away");

	clear();
	put(0, 0xBE, 0xC8254);
	call(8, target + 0x10); // another call in between
	call(16, target);
	CHECK(callsWithRegister(code, sizeof(code), address, target, 0xC8254), "the second call");
	CHECK(!callsWithRegister(code, 0, address, target, 0xC8254), "no code");

	printf(failures ? "%d failure(s)\n" : "all tests passed\n", failures);
	return failures ? 1 : 0;
}
