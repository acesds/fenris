/*
 * codec.h - pack-time-only payload compressor/decompressor.
 *
 * Compresses a whole file as one context-mixed stream. Code hunks are x64-filtered first
 * (exefilter.h); the hunk table doubles as the model's code/data region map for free.
 * decompress() undoes both steps, so a round trip reproduces the exact original bytes.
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
#include <span>
#include <vector>
#include "archive.h"
#include "hunk.h"

// Progress callback: userData is the caller's progressCtx, done/total count bytes.
using ProgressFn = void (*)(void* userData, uint64_t done, uint64_t total);

// Compresses src into dst, filling in each stream's compressed and decompressed length.
// Returns either the compressed size, or 0 if src is empty or dst was too small.
size_t compress(
    std::span<const uint8_t> src,
    std::span<const Hunk> hunks,
    std::span<uint8_t> dst,
    uint32_t (&outCompressedLen)[kNumStreams],
    uint32_t (&outDecompressedLen)[kNumStreams],
    ProgressFn onProgress = nullptr,
    void* progressCtx = nullptr);

// Decompresses src into dst and reverses the x64 filter.
// Returns either 0 on success or 1 if the lengths don't fit the buffers.
int decompress(
    std::span<const uint8_t> src,
    const uint32_t (&compressedLen)[kNumStreams],
    const uint32_t (&decompressedLen)[kNumStreams],
    std::span<const Hunk> hunks,
    std::span<uint8_t> dst,
    ProgressFn onProgress = nullptr,
    void* progressCtx = nullptr);

// Returns the model scratch size (decodeloop.h's kScratchBytes), for callers that don't include the model.
size_t scratchBytes();
