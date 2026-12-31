/*
 * memops.h - Raw memory copy/zero that survives the stub's /nodefaultlib build.
 *
 * Don't confuse with stub/crtshims.cpp: at large constant sizes the compiler likes to turn
 * __movsb/__stosb right back into a memcpy/memset call, which is exactly what CrtShims is
 * there to catch. The two rely on each other; pulling either one breaks the other.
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
#include <intrin.h>

// Copies count bytes; the ranges must not overlap.
inline void memCopy(void* dst, const void* src, size_t count) {
    __movsb(static_cast<unsigned char*>(dst), static_cast<const unsigned char*>(src), count);
}

inline void memZero(void* dst, size_t count) {
    __stosb(static_cast<unsigned char*>(dst), 0, count);
}

// Stores value into count consecutive 32-bit words (count is in words, not bytes).
inline void memFill32(void* dst, uint32_t value, size_t count) {
    __stosd(static_cast<unsigned long*>(dst), value, count);
}
