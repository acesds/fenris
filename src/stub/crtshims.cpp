/*
 * crtshims.cpp - The tiny bit of libc the /nodefaultlib stub build has no CRT to cover.
 *
 * The compiler will still happily emit memset/memcpy calls (big zero-inits, struct copies), so
 * these loops go through volatile pointers to stop the optimizer from recognizing the pattern
 * and quietly turning it right back into a call to itself - which would recurse forever. They
 * live in ".s2" alongside the rest of Stage 2.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include <cstddef>

#pragma section(".s2", read, write, execute)
#pragma code_seg(".s2")

extern "C" void* memset(void* dst, int value, size_t count) {
    // volatile stops the optimizer from recognizing this loop as memset and recursing into itself
    volatile unsigned char* p = static_cast<unsigned char*>(dst);

    for (size_t i = 0; i < count; i++) {
        p[i] = static_cast<unsigned char>(value);
    }

    return dst;
}

extern "C" void* memcpy(void* dst, const void* src, size_t count) {
    // volatile stops the optimizer from recognizing this loop as memcpy and recursing into itself
    volatile unsigned char* d = static_cast<unsigned char*>(dst);
    const volatile unsigned char* s = static_cast<const unsigned char*>(src);

    for (size_t i = 0; i < count; i++) {
        d[i] = s[i];
    }

    return dst;
}
