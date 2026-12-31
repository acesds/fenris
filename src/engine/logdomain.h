/*
 * logdomain.h - Stretch/squash tables: the bridge between plain probabilities and log-odds.
 *
 * stretch() turns a probability into its log-odds (base-2, fixed-point); squash() undoes that.
 * The mixer lives in this log domain because summing log-odds is how independent opinions
 * are supposed to combine. Summing raw probabilities just isn't the same thing.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cassert>
#include <cstdint>
#include "mathutils.h"
#include "rangecoder.h"

constexpr int      kLogFracBits  = 8;                              // fractional bits of a log-domain value
constexpr uint32_t kMantissaUnit = 65536u / (1u << kLogFracBits);  // 16.16 mantissa step per fractional unit
constexpr int32_t  kSquashClamp  = 256 * 20;                       // log-domain values are limited to +/- this

namespace detail {
    // Maps linear probabilities in [1, kProbOne] to log-domain values in [-kSquashClamp, kSquashClamp].
    inline int16_t g_stretchTable[kProbScale];

    // Maps log-domain values in [-kSquashClamp, kSquashClamp] to linear probabilities in [1, kProbOne].
    inline uint16_t g_squashTable[2 * kSquashClamp + 1];

    // Computes 2^s in 16.16 fixed-point, where s is a log-domain value.
    __forceinline uint64_t exp2Fixed256(int32_t s) {
        const int32_t msbIdx = s >> kLogFracBits;
        const int32_t frac = s - (msbIdx << kLogFracBits);
        const uint32_t mantissa = (1u << 16) + static_cast<uint32_t>(frac) * kMantissaUnit;

        return msbIdx >= 0 ? static_cast<uint64_t>(mantissa) << msbIdx : mantissa >> (-msbIdx);
    }
}

// Must be called once before any call to stretch() or squash().
inline void buildLogTables() {
    using namespace detail;

    for (int32_t s = -kSquashClamp; s <= kSquashClamp; s++) {
        const uint64_t odds = exp2Fixed256(s);
        const uint64_t num = odds * (1u << kProbBits);
        const uint64_t denom = odds + (1ull << 16);

        uint32_t p = static_cast<uint32_t>(num / denom);

        if (p == 0) {
            p = 1;
        }

        g_squashTable[s + kSquashClamp] = static_cast<uint16_t>(p);
    }

    int32_t prev = -1;

    for (int32_t s = -kSquashClamp; s <= kSquashClamp; s++) {
        const uint32_t p = g_squashTable[s + kSquashClamp];

        for (int32_t i = prev + 1; i <= static_cast<int32_t>(p); i++) {
            g_stretchTable[i] = static_cast<int16_t>(s);
        }

        prev = static_cast<int32_t>(p);
    }
}

// Maps a probability in [1, kProbOne] to a log-domain value in [-kSquashClamp, kSquashClamp].
__forceinline int32_t stretch(uint32_t p) {
    return detail::g_stretchTable[p];
}

// Maps a log-domain value in [-kSquashClamp, kSquashClamp] to a linear probability in [1, kProbOne].
__forceinline uint32_t squash(int32_t s) {
    s = clamp(s, kSquashClamp);
    return detail::g_squashTable[s + kSquashClamp];
}
