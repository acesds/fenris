/*
 * packedheader.h - The FULL ArchiveHeader, baked right into the stub's own compiled image as
 * a const global, sentinel-initialized and patched to the real per-file values at pack time
 * (cmdPack) - instead of being read out of the appended .fdat container at all.
 *
 * Declared here (not defined), so stage2.cpp/stage2noreloc.cpp/decoder.h can reference it
 * without ever seeing its initializer. See packedheader.cpp for why that separation matters.
 *
 * Sentinel values, deliberately high-entropy and NOT round numbers, so the whole struct forms
 * an unambiguous pattern for cmdPack's whole-struct scan. magic must differ from the real
 * kArchiveMagic (its patched replacement is the same constant for every file, unlike the other
 * fields) so an unpatched template can never be mistaken for a patched one.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include "archive.h"

namespace packedHeaderDetail {
    // Pseudo-random, deterministic word derived from salt and index (xorshift-style mixing).
    // Forced odd so no entry can be zero: zero is a legal real stream length.
    constexpr uint32_t sentinelWord(uint32_t salt, int i) {
        uint32_t x = salt ^ (static_cast<uint32_t>(i) * 0x9E37'79B9u);

        x ^= x >> 15;
        x *= 0x85EB'CA6Bu;
        x ^= x >> 13;

        return x | 1u;
    }

    // Builds the sentinel ArchiveHeader cmdPack scans for and overwrites at pack time.
    constexpr ArchiveHeader makeSentinel() {
        ArchiveHeader h{};

        h.magic = 0xE1D4'B29Fu;
        h.originalSize = 0x8F3A'C176'52E9'0DB4ull;
        h.numHunks = 0x6A57'2CE1u;

        for (int i = 0; i < kNumStreams; i++) {
            h.compressedLen[i] = sentinelWord(0x1A2B'3C4Du, i);
            h.decompressedLen[i] = sentinelWord(0x9F1E'2D3Cu, i);
        }

        return h;
    }
}

// The sentinel ArchiveHeader, which cmdPack overwrites with the real header at pack time.
inline constexpr ArchiveHeader kPackedHeaderSentinel = packedHeaderDetail::makeSentinel();

// The real ArchiveHeader for this packed exe, patched in place by cmdPack at pack time.
extern const ArchiveHeader g_packedHeader;
