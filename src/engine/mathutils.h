/*
 * mathutils.h - Just the clamp helpers everything else leans on.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstdint>

template <typename T>
__forceinline T clamp(T v, T limit) {
    static_assert(T(-1) < T(0), "T must be signed");
    return v > limit ? limit : (v < -limit ? -limit : v);
}

template <typename T>
__forceinline T clamp(T v, T low, T high) {
    return v < low ? low : (v > high ? high : v);
}
