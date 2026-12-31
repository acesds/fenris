/*
 * decodeloop.h - Where the model lives in scratch memory, and the per-bit decode loop itself.
 *
 * The payload is one stream: the whole input file, with its code hunks x64-filtered in place
 * (exefilter.h), coded by ContextModel. The region map (the model's "is this byte code?" signal)
 * gets rebuilt from the hunk table on both sides, so it never touches the wire.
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
#include <cstring>
#include <type_traits>
#include "contextmodel.h"
#include "hunk.h"
#include "logdomain.h"
#include "rangecoder.h"

// Scratch layout: [pad to kModelAlign][model tables, kModelBytes][ContextModel object].
inline constexpr size_t kModelBytes   = ContextModel::requiredBytes();                     // bytes of model tables
inline constexpr size_t kModelAlign   = 64;                                                // alignment of the tables (cache line)
inline constexpr size_t kScratchBytes = kModelAlign + kModelBytes + sizeof(ContextModel);  // total scratch needed

// Extra buffer the caller provides next to the decoded file: the per-byte region map.
__forceinline size_t regionMapBytes(size_t fileSize) {
    return fileSize + 1;
}

// Default progress sink for decode(): ignores all reports.
struct NoProgress {
    void report(uint64_t /*done*/, uint64_t /*total*/) const {
    }
};

// Builds the region map from the hunk table.
// The provided map must hold regionMapBytes(size) zero (RegionKind::Other) bytes.
inline void buildRegionMap(const Hunk* hunks, size_t numHunks, size_t size, uint8_t* map) {
    for (size_t h = 0; h < numHunks; h++) {
        if (hunks[h].code) {
            const size_t start = hunks[h].offset;
            memset(map + start, static_cast<int>(RegionKind::Code), hunkEnd(hunks, numHunks, h, size) - start);
        }
    }
}

// No constructor runs: the model is laid over zeroed scratch, which is its initial state.
static_assert(std::is_trivially_default_constructible_v<ContextModel>);

// Lays the model out in scratch (kScratchBytes, any alignment, zero-filled).
// Initializes it over buffer, the file being coded. Also builds the global log tables.
__forceinline ContextModel* placeModel(uint8_t* scratch, const uint8_t* buffer, const uint8_t* regionMap) {
    buildLogTables();

    uint8_t* mem = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(scratch) + (kModelAlign - 1)) & ~static_cast<uintptr_t>(kModelAlign - 1));
    ContextModel* model = reinterpret_cast<ContextModel*>(mem + kModelBytes);
    model->init(mem, buffer, regionMap);

    return model;
}

// Decodes size bytes of the (still filtered) file into dst.
template <typename Progress = NoProgress, bool CheckBounds = true>
__declspec(noinline) void decode(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t size, const uint8_t* regionMap, uint8_t* scratch, const Progress& progress = Progress{}) {
    ContextModel* model = placeModel(scratch, dst, regionMap);
    RangeDecoder<CheckBounds> decoder(src, srcSize);

    for (size_t pos = 0; pos < size; pos++) {
        uint32_t c = 1;

        do {
            const int bit = decoder.decodeBit(model->predict());
            c = (c << 1) | static_cast<uint32_t>(bit);

            if (c >= 0x100) {
                dst[pos] = static_cast<uint8_t>(c);
            }

            model->update(bit);
        } while (c < 0x100);

        progress.report(pos + 1, size);
    }
}
