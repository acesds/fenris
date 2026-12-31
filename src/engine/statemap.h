/*
 * statemap.h - One adaptive probability per slot, however you choose to key those slots.
 *
 * Each slot learns independently (either a raw bit history or a compressed state number,
 * caller's pick). predict() hands back the slot's current P(1); update() nudges it towards
 * the bit actually observed, taking smaller steps the more that slot has already seen.
 * Fast to learn, settles down as evidence piles up.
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
#include "mathutils.h"
#include "memops.h"
#include "rangecoder.h"

class StateMap {
 public:
    // Bytes of memory needed to hold that many slots.
    static constexpr size_t requiredBytes(size_t entries) {
        return entries * sizeof(uint32_t);
    }

    // Resets entries slots (a block sized by requiredBytes()) to the neutral P(1) = 1/2.
    static __forceinline void fill(uint32_t* mem, size_t entries) {
        memFill32(mem, kHalf << kCountBits, entries);
    }

    // Binds this StateMap to a memory block already sized by requiredBytes() and reset by fill().
    void init(uint32_t* mem) {
        m_table = mem;
    }

    // Returns the current P(1) for the slot at index (scaled by kProbScale).
    __declspec(noinline) uint32_t predict(uint32_t index) {
        m_index = index;
        return clamp<uint32_t>(m_table[index] >> (kCountBits + kProbFracBits - kProbBits), 1, kProbOne);
    }

    // Adapts the slot predict() last returned toward the observed bit.
    __declspec(noinline) void update(int bit) {
        uint32_t& slot = m_table[m_index];
        uint32_t n = slot & kMaxCount;
        int32_t p = static_cast<int32_t>(slot >> kCountBits);

        const int32_t target = bit << kProbFracBits;

        // learning rate 1/(n + 1.5), rescaled back by >> (kRateFracBits - 1)
        p += static_cast<int32_t>((static_cast<int64_t>(target - p) * ((1 << kRateFracBits) / (2 * n + 3))) >> (kRateFracBits - 1));

        if (n < kLimit) {
            n++;
        }

        slot = (static_cast<uint32_t>(p) << kCountBits) | n;
    }

 private:
    static constexpr int      kCountBits    = 10;                         // low bits of a slot: the hit count
    static constexpr uint32_t kMaxCount     = (1u << kCountBits) - 1;     // mask for extracting the hit count
    static constexpr int      kProbFracBits = 22;                         // fractional bits of the probability
    static constexpr uint32_t kHalf         = 1u << (kProbFracBits - 1);  // P(1) = 1/2
    static constexpr uint32_t kLimit        = 1023;                       // hit count beyond which the rate floors
    static constexpr int      kRateFracBits = 14;                         // fixed-point precision of the learning-rate fraction

    uint32_t* m_table;  // one uint32_t per slot: probability packed above the hit count
    uint32_t  m_index;  // slot predict() last returned, needed by update()
};
