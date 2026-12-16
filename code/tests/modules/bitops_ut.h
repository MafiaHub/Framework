/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/bitops.h"

#include <cstdint>

MODULE(bitops, {
    // Usable in constant expressions.
    static_assert(Framework::Utils::BitFlag(0) == 1ULL);
    static_assert(Framework::Utils::BitFlag(63) == (1ULL << 63));
    static_assert(Framework::Utils::BitHas(0b1010ULL, 0b0010ULL));
    static_assert(!Framework::Utils::BitHas(0b1010ULL, 0b0001ULL));
    static_assert(Framework::Utils::BitNot(0ULL) == ~0ULL);

    // Variable and mask types are deduced independently: these mixed pairs must
    // compile on every toolchain. A single shared template parameter rejected
    // them on LP64 GCC/Clang, where uint64_t (unsigned long) and unsigned long
    // long are distinct types despite sharing a width.
    static_assert(Framework::Utils::BitHas(uint64_t {0b1010}, 0b0010));     // uint64_t var, int mask
    static_assert(Framework::Utils::BitHas(uint32_t {0b1010}, 0b0010ULL));  // narrow var, ULL mask
    static_assert(!Framework::Utils::BitHas(uint16_t {0b1010}, 0b0001ULL));

    IT("BitFlag builds a single-bit mask at the given position", {
        UEQUALS(Framework::Utils::BitFlag(0), 1ULL);
        UEQUALS(Framework::Utils::BitFlag(3), 8ULL);
        UEQUALS(Framework::Utils::BitFlag(31), (1ULL << 31));
        UEQUALS(Framework::Utils::BitFlag(63), (1ULL << 63)); // would overflow a 32-bit shift
    });

    IT("BitSet turns on the requested bits and leaves others intact", {
        uint64_t v = 0;
        Framework::Utils::BitSet(v, Framework::Utils::BitFlag(2));
        UEQUALS(v, 0b0100ULL);
        Framework::Utils::BitSet(v, Framework::Utils::BitFlag(0));
        UEQUALS(v, 0b0101ULL);
        Framework::Utils::BitSet(v, Framework::Utils::BitFlag(0)); // idempotent
        UEQUALS(v, 0b0101ULL);
    });

    IT("BitClear turns off only the requested bits", {
        uint64_t v = 0b1111ULL;
        Framework::Utils::BitClear(v, Framework::Utils::BitFlag(1));
        UEQUALS(v, 0b1101ULL);
        Framework::Utils::BitClear(v, Framework::Utils::BitFlag(1)); // idempotent
        UEQUALS(v, 0b1101ULL);
    });

    IT("BitHas reports whether any of the masked bits are set", {
        const uint64_t v = 0b1010ULL;
        EQUALS(Framework::Utils::BitHas(v, Framework::Utils::BitFlag(1)), true);
        EQUALS(Framework::Utils::BitHas(v, Framework::Utils::BitFlag(0)), false);
        EQUALS(Framework::Utils::BitHas(v, 0b1111ULL), true); // any overlap counts
        EQUALS(Framework::Utils::BitHas(v, 0ULL), false);
    });

    IT("BitNot inverts every bit", {
        UEQUALS(Framework::Utils::BitNot(0ULL), ~0ULL);
        UEQUALS(Framework::Utils::BitNot(~0ULL), 0ULL);
        UEQUALS(Framework::Utils::BitNot(0b1010ULL), ~0b1010ULL);
    });

    IT("BitXor toggles the masked bits and is self-inverse", {
        uint64_t v = 0b1010ULL;
        Framework::Utils::BitXor(v, 0b0110ULL);
        UEQUALS(v, 0b1100ULL);
        Framework::Utils::BitXor(v, 0b0110ULL);
        UEQUALS(v, 0b1010ULL);
    });

    IT("BitAnd keeps only the masked bits", {
        uint64_t v = 0b1011ULL;
        Framework::Utils::BitAnd(v, 0b0110ULL);
        UEQUALS(v, 0b0010ULL);
        Framework::Utils::BitAnd(v, 0ULL);
        UEQUALS(v, 0ULL);
    });

    IT("operates on narrow integers and enum flag fields", {
        uint32_t flags = 0;
        Framework::Utils::BitSet(flags, 1u << 2);
        UEQUALS(flags, 0b0100u);
        Framework::Utils::BitClear(flags, 1u << 2);
        UEQUALS(flags, 0u);

        enum class Perm : uint32_t { Read = 1u << 0, Write = 1u << 1 };
        Perm p = Perm::Read;
        EQUALS(Framework::Utils::BitHas(p, Perm::Read), true);
        EQUALS(Framework::Utils::BitHas(p, Perm::Write), false);
        Framework::Utils::BitSet(p, Perm::Write);
        EQUALS(Framework::Utils::BitHas(p, Perm::Write), true);
    });

    IT("deduces variable and mask types independently across widths and literals", {
        // Exactly the shape that broke under a single shared template parameter:
        // a uint64_t variable combined with int and ULL literals.
        uint64_t wide = 0b1010ULL;
        Framework::Utils::BitSet(wide, 0b0100);    // int mask
        UEQUALS(wide, 0b1110ULL);
        Framework::Utils::BitClear(wide, 0b0010ULL); // ULL mask
        UEQUALS(wide, 0b1100ULL);
        EQUALS(Framework::Utils::BitHas(wide, 0b0100), true);
        Framework::Utils::BitXor(wide, 0b1100ULL);
        UEQUALS(wide, 0ULL);

        // A narrow variable driven by a wider mask keeps the variable's type.
        uint32_t narrow = 0;
        Framework::Utils::BitSet(narrow, 0b0101ULL);
        UEQUALS(narrow, 0b0101u);
        Framework::Utils::BitAnd(narrow, 0b0100ULL);
        UEQUALS(narrow, 0b0100u);

        // An enum variable accepts a plain integer mask (and the reverse).
        enum class Flag : uint32_t { A = 1u << 0, B = 1u << 1, C = 1u << 2 };
        Flag f = Flag::A;
        Framework::Utils::BitSet(f, 0b0100u); // integer mask onto an enum variable
        EQUALS(Framework::Utils::BitHas(f, Flag::C), true);
        EQUALS(Framework::Utils::BitHas(f, 0b0010u), false);
    });
});
