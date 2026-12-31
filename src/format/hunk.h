/*
 * hunk.h - wire-format hunk boundary/kind types, shared by the encoder and decoder.
 *
 * The input file is split into "hunks": contiguous byte ranges, each code or data. The table
 * only lists where each one starts - a hunk runs to the start of the next one, or EOF. Stored
 * in the archive (archive.h), so the decoder and the exe filter see the same boundaries.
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

// One hunk boundary, 8 bytes on the wire. rva and code share the second word: an RVA never
// approaches 2^31, so the top bit doubles as the code flag.
struct Hunk {
    uint32_t offset;    // file offset of the hunk boundary
    uint32_t rva : 31;  // same boundary's RVA, used only by --no-reloc decode-into-RVA
    uint32_t code : 1;  // executable section
};

static_assert(sizeof(Hunk) == 8, "Hunk is a wire format");

// End of hunk h (exclusive), given the table's hunks/numHunks and the file's total size.
__forceinline size_t hunkEnd(const Hunk* hunks, size_t numHunks, size_t h, size_t size) {
    return h + 1 < numHunks ? hunks[h + 1].offset : size;
}
