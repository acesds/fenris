/*
 * lzformat.h - The bootstrap LZ codec's wire format.
 *
 * LZSS-style: literals and matches, each range-coded bit by bit against adaptive dual-rate
 * probabilities (no tables ever get transmitted). A match token is 2 bytes, [offsetLow:8]
 * [offsetHigh:4|length:4], and always names a full offset.
 *
 * lzencoder.h/lzdecoder.h and the hand-mirrored lzdecoder.asm have to stay in lockstep, or you
 * get silent stream corruption. Fun to debug, zero stars.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstdint>
#include "rangecoder.h"

namespace lz {
    struct DualProb {
        uint16_t fast;
        uint16_t slow;
    };

    inline constexpr int kAdaptShiftFast = 2;
    inline constexpr int kAdaptShiftSlow = 5;

    inline constexpr uint16_t kProbInitValue = 1792;
    inline constexpr DualProb kDualProbInit  = {kProbInitValue, kProbInitValue};

    inline constexpr int kBlendFast  = 1;
    inline constexpr int kBlendSlow  = 1;
    inline constexpr int kBlendShift = 1;

    inline constexpr int kWindowBits = 12;
    inline constexpr int kWindowSize = 1 << kWindowBits;

    // kLengthBits is STRUCTURALLY LOCKED at 4: the token has no room to grow without a redesign.
    inline constexpr int kMinMatch   = 2;
    inline constexpr int kLengthBits = 4;
    inline constexpr int kMaxMatch   = kMinMatch + (1 << kLengthBits) - 1;

    inline constexpr int kLitContextBits  = 3;
    inline constexpr int kOffContextBits  = 0;
    inline constexpr int kFlagContextBits = 0;

    inline constexpr int kNumLitContexts  = 1 << kLitContextBits;
    inline constexpr int kNumOffContexts  = 1 << kOffContextBits;
    inline constexpr int kNumFlagContexts = 1 << kFlagContextBits;

    // Returns the blended probability of a 1 bit, in kProbScale units.
    __forceinline uint32_t probOf(const DualProb& p) {
        return (static_cast<uint32_t>(p.fast) * kBlendFast + static_cast<uint32_t>(p.slow) * kBlendSlow) >> kBlendShift;
    }

    // Moves one estimate towards the observed bit by 1 / 2^shift of the remaining distance.
    __forceinline void updateRate(uint16_t& p, int bit, int shift) {
        if (bit) {
            p = static_cast<uint16_t>(p + ((kProbOne - p) >> shift));
        } else {
            p = static_cast<uint16_t>(p - (p >> shift));
        }
    }

    // Adapts both estimates of a node to the observed bit.
    __forceinline void updateProb(DualProb& p, int bit) {
        updateRate(p.fast, bit, kAdaptShiftFast);
        updateRate(p.slow, bit, kAdaptShiftSlow);
    }

    // Tree selector for a field: shifts prevByte right by (8 - bits), keeping its top bits.
    inline constexpr uint32_t byteCtx(uint8_t prevByte, int bits) {
        return static_cast<uint32_t>(prevByte) >> (8 - bits);
    }
}
