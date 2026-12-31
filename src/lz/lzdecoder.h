/*
 * lzdecoder.h - Reference C++ decompressor for the stage-2 blob (the real one's in asm).
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include "lzformat.h"
#include "rangecoder.h"

namespace lz {
    __forceinline void decompress(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t dstSize) {
        RangeDecoder<false> rc(src, srcSize);
        size_t di = 0;

        // static, not stack cause offsetProb is too big for a thread's default stack
        static DualProb flagProb[kNumFlagContexts];
        static DualProb literalProb[kNumLitContexts][256];
        static DualProb offsetProb[kNumOffContexts][kWindowSize];

        DualProb lengthProb[16];

        for (auto& p : flagProb) {
            p = kDualProbInit;
        }

        for (auto& p : lengthProb) {
            p = kDualProbInit;
        }

        for (auto& row : literalProb) {
            for (auto& p : row) {
                p = kDualProbInit;
            }
        }

        for (auto& row : offsetProb) {
            for (auto& p : row) {
                p = kDualProbInit;
            }
        }

        while (di < dstSize) {
            const uint8_t prevByte = di > 0 ? dst[di - 1] : uint8_t{0};
            const uint32_t litCtx0 = byteCtx(prevByte, kLitContextBits);
            const uint32_t offCtx0 = byteCtx(prevByte, kOffContextBits);
            const uint32_t flagCtx = byteCtx(prevByte, kFlagContextBits);

            const int isLiteral = rc.decodeBit(probOf(flagProb[flagCtx]));
            updateProb(flagProb[flagCtx], isLiteral);

            if (isLiteral) {
                uint32_t litCtx = 1;

                for (int b = 0; b < 8; b++) {
                    DualProb& p = literalProb[litCtx0][litCtx];
                    const int bit = rc.decodeBit(probOf(p));

                    updateProb(p, bit);
                    litCtx = (litCtx << 1) | static_cast<uint32_t>(bit);
                }

                dst[di++] = static_cast<uint8_t>(litCtx & 0xFFu);
            } else {
                uint32_t lenCtx = 1;

                for (int b = 0; b < kLengthBits; b++) {
                    const int bit = rc.decodeBit(probOf(lengthProb[lenCtx]));

                    updateProb(lengthProb[lenCtx], bit);
                    lenCtx = (lenCtx << 1) | static_cast<uint32_t>(bit);
                }

                const uint32_t length = (lenCtx & ((1u << kLengthBits) - 1u)) + kMinMatch;
                uint32_t offCtx = 1;

                for (int b = 0; b < kWindowBits; b++) {
                    DualProb& p = offsetProb[offCtx0][offCtx];
                    const int bit = rc.decodeBit(probOf(p));

                    updateProb(p, bit);
                    offCtx = (offCtx << 1) | static_cast<uint32_t>(bit);
                }

                const uint32_t offset = offCtx & (kWindowSize - 1u);
                size_t matchPos = di - offset - 1;

                // no memcpy here because src and dst ranges can overlap (e.g. a run)
                for (uint32_t k = 0; k < length; k++) {
                    dst[di++] = dst[matchPos++];
                }
            }
        }
    }
}
