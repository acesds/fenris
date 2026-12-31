/*
 * codec.cpp - Implementation of compress()/decompress().
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include "codec.h"

#include <cstring>
#include <vector>
#include "decodeloop.h"
#include "exefilter.h"

namespace {
    // Adapts a ProgressFn plus its context to decode()'s progress interface.
    struct CallbackProgress {
        void report(uint64_t done, uint64_t total) const {
            if (fn) {
                fn(ctx, done, total);
            }
        }

        ProgressFn fn;
        void*      ctx;
    };
}

size_t compress(std::span<const uint8_t> src, std::span<const Hunk> hunks, std::span<uint8_t> dst, uint32_t (&outCompressedLen)[kNumStreams], uint32_t (&outDecompressedLen)[kNumStreams], ProgressFn onProgress, void* progressCtx) {
    for (int i = 0; i < kNumStreams; i++) {
        outCompressedLen[i] = 0;
        outDecompressedLen[i] = 0;
    }

    if (src.empty()) {
        return 0;
    }

    std::vector<uint8_t> buf(src.begin(), src.end());
    std::vector<uint8_t> regionMap(regionMapBytes(buf.size()));

    buildRegionMap(hunks.data(), hunks.size(), buf.size(), regionMap.data());
    filterCodeHunks(buf.data(), hunks.data(), hunks.size(), buf.size(), true);

    std::vector<uint8_t> scratch(kScratchBytes);
    ContextModel* model = placeModel(scratch.data(), buf.data(), regionMap.data());
    RangeEncoder rc(dst.data(), dst.size());

    for (size_t pos = 0; pos < buf.size(); pos++) {
        const uint32_t byte = buf[pos];

        for (int k = 7; k >= 0; k--) {
            const int bit = (byte >> k) & 1;

            rc.encodeBit(model->predict(), bit);
            model->update(bit);
        }

        if (onProgress) {
            onProgress(progressCtx, pos + 1, buf.size());
        }
    }

    rc.flush();

    if (rc.overflowed()) {
        return 0;
    }

    outCompressedLen[kStreamData] = static_cast<uint32_t>(rc.bytesWritten());
    outDecompressedLen[kStreamData] = static_cast<uint32_t>(buf.size());

    return rc.bytesWritten();
}

int decompress(std::span<const uint8_t> src, const uint32_t (&compressedLen)[kNumStreams], const uint32_t (&decompressedLen)[kNumStreams], std::span<const Hunk> hunks, std::span<uint8_t> dst, ProgressFn onProgress, void* progressCtx) {
    const size_t size = decompressedLen[kStreamData];
    if (size == 0) {
        return 0;
    }

    if (size > dst.size() || compressedLen[kStreamData] > src.size()) {
        return 1;
    }

    std::vector<uint8_t> regionMap(regionMapBytes(size));
    buildRegionMap(hunks.data(), hunks.size(), size, regionMap.data());

    std::vector<uint8_t> scratch(kScratchBytes);
    decode<CallbackProgress, true>(
        src.data(),
        compressedLen[kStreamData],
        dst.data(),
        size,
        regionMap.data(),
        scratch.data(),
        CallbackProgress{onProgress, progressCtx});
    filterCodeHunks(dst.data(), hunks.data(), hunks.size(), size, false);

    return 0;
}

size_t scratchBytes() {
    return kScratchBytes;
}
