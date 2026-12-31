/*
 * decoder.h - the packed exe's actual decode entry point, at runtime.
 *
 * Wraps the engine's decode() (decodeloop.h) with what the stub needs around it: building the
 * region map from the hunk table, then unfiltering code hunks (exefilter.h) once the raw bytes
 * are back. Two entry points for the two packing modes: decompress() for the normal
 * VirtualAlloc'd-and-relocated path, decompressNoReloc() for --no-reloc's decode-straight-into-
 * the-final-image shortcut.
 *
 * Header-only so it folds right into its one real caller in the stub (realStubEntry, in
 * stage2.cpp/stage2noreloc.cpp).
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
#include "archive.h"
#include "decodeloop.h"
#include "exefilter.h"
#include "hunk.h"
#include "memops.h"
#include "peutil.h"

// Returns the number of bytes the caller must provide in extra: originalSize bytes (where
// the --no-reloc path decodes the file) followed by the region map.
__forceinline size_t computeExtraBytes(const ArchiveHeader& header) {
    const size_t size = static_cast<size_t>(header.originalSize);

    return size + regionMapBytes(size);
}

// Decodes the payload at src into dst (originalSize bytes), still x64-filtered.
// The regionMap sits at extra + originalSize.
__forceinline void decodeFiltered(const uint8_t* src, const ArchiveHeader& header, const Hunk* hunks, uint8_t* dst, uint8_t* extra, uint8_t* scratch) {
    const size_t size = static_cast<size_t>(header.originalSize);
    uint8_t* regionMap = extra + size;

    buildRegionMap(hunks, header.numHunks, size, regionMap);
    decode<NoProgress, false>(src, header.compressedLen[kStreamData], dst, size, regionMap, scratch);
}

// Decompresses the payload at src into dst (originalSize bytes, file layout).
// Note that extra is sized by computeExtraBytes(), scratch by kScratchBytes; both zero-filled.
// No allocation happens here, so the caller can put both on the stack if it wants.
__forceinline void decompress(const uint8_t* src, const ArchiveHeader& header, const Hunk* hunks, uint8_t* dst, uint8_t* extra, uint8_t* scratch) {
    decodeFiltered(src, header, hunks, dst, extra, scratch);
    filterCodeHunks(dst, hunks, header.numHunks, static_cast<size_t>(header.originalSize), false);
}

// The --no-reloc counterpart of decompress(). Decodes the file into extra, then unfilters each
// code hunk and copies it to its RVA in the already-committed, zero-filled .orig image region.
// Returns the image base, read from the just-decoded payload header.
__forceinline uint8_t* decompressNoReloc(const uint8_t* src, const ArchiveHeader& header, const Hunk* hunks, uint8_t* extra, uint8_t* scratch) {
    const size_t size = static_cast<size_t>(header.originalSize);
    const size_t numHunks = header.numHunks;
    uint8_t* file = extra;

    decodeFiltered(src, header, hunks, file, extra, scratch);

    const IMAGE_NT_HEADERS* payloadNt = getNtHeaders(file);
    uint8_t* image = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(payloadNt->OptionalHeader.ImageBase));
    const size_t sizeOfImage = payloadNt->OptionalHeader.SizeOfImage;

    // Byte count comes from file-offset deltas; the write is clamped so trailing file padding
    // can't spill past the next section or the image (a short write just leaves zeros).
    for (size_t h = 0; h < numHunks; h++) {
        const size_t start = static_cast<size_t>(hunks[h].offset);
        const size_t len = hunkEnd(hunks, numHunks, h, size) - start;

        if (hunks[h].code) {
            exeFilterRange(file + start, static_cast<uint32_t>(len), false);
        }

        const uint32_t rva = hunks[h].rva;
        if (rva >= sizeOfImage) {
            continue;
        }

        size_t cap = sizeOfImage - rva;
        if (h + 1 < numHunks && hunks[h + 1].rva > rva) {
            const size_t gap = hunks[h + 1].rva - rva;
            if (gap < cap) {
                cap = gap;
            }
        }

        if (len < cap) {
            cap = len;
        }

        memCopy(image + rva, file + start, cap);
    }

    return image;
}
