/*
 * exefilter.h - Reversible transform of x64 branch and RIP-relative targets in code hunks.
 *
 * Machine code compresses a lot better once equal call/jump destinations actually look alike.
 * A call/jmp/jcc rel32 or RIP-relative disp32 stores its target relative to its own address,
 * so the same destination ends up looking different at every single call site. This filter
 * catches operands whose top byte is 0 or FF (a plausible near target) and rewrites them into
 * the 24-bit offset of the target from the start of the code range, leaving the top byte alone.
 *
 * The transform is bijective as long as the code ranges match: X64Decoder only ever looks at
 * prefix, opcode, ModRM and SIB bytes to make its calls, never at the displacement/immediate
 * bytes we're rewriting - so it parses the original and the transformed stream identically.
 * Encoding and decoding share one code path, differing only in which way the offset goes.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstdint>
#include "hunk.h"
#include "x64decode.h"

namespace exeFilterDetail {
    // Reads the 32-bit little-endian value at p.
    // Since x86 operands are already stored this way this is a plain unaligned load, not a byte-order swap.
    __forceinline uint32_t loadLE32(const uint8_t* p) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    }

    // Writes the low 24 bits of v to p[0..2], little-endian. p[3] is left untouched.
    __forceinline void storeLE24(uint8_t* p, uint32_t v) {
        p[0] = static_cast<uint8_t>(v);
        p[1] = static_cast<uint8_t>(v >> 8);
        p[2] = static_cast<uint8_t>(v >> 16);
    }

    // Rewrites the 32-bit operand at p, which ends at offset next from the range start.
    // Leaves operands whose top byte is not 00h or FFh untouched; otherwise adds or subtracts next in the low 24 bits.
    __forceinline void transformOperand(uint8_t* p, uint32_t next, bool encode) {
        const uint8_t top = p[3];
        if (top != 0x00 && top != 0xFF) {
            return;
        }

        const uint32_t v = loadLE32(p);
        const uint32_t low = encode ? (v + next) & 0xFFFFFF : (v - next) & 0xFFFFFF;

        storeLE24(p, low);
    }
}

// Applies the transform to one code range [base, base + size) in place.
// Offsets in the transformed operands are relative to base.
__declspec(noinline) inline void exeFilterRange(uint8_t* base, uint32_t size, bool encode) {
    X64Decoder d;
    d.reset();

    for (uint32_t i = 0; i < size; i++) {
        // Is the byte about to be pushed the last byte of a rel32 / RIP-relative disp32?
        const bool lastRel = d.phase() == X64Phase::Imm && d.isRel32() && d.remaining() == 1;
        const bool lastDisp = d.phase() == X64Phase::Disp && d.ripRelative() && d.dispBytes() == 4 && d.remaining() == 1;

        d.push(base[i]);

        // A RIP-relative displacement may still have an immediate to come. A rel32 always ends the instruction.
        if (i >= 3 && (lastRel || lastDisp)) {
            const uint32_t end = i + 1 + (d.phase() == X64Phase::Imm ? d.remaining() : 0);
            exeFilterDetail::transformOperand(base + i - 3, end, encode);
        }
    }
}

// Runs exeFilterRange over every code hunk in place.
inline void filterCodeHunks(uint8_t* buf, const Hunk* hunks, size_t numHunks, size_t size, bool encode) {
    for (size_t h = 0; h < numHunks; h++) {
        if (hunks[h].code) {
            const size_t start = hunks[h].offset;
            exeFilterRange(buf + start, static_cast<uint32_t>(hunkEnd(hunks, numHunks, h, size) - start), encode);
        }
    }
}
