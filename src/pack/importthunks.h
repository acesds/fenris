/*
 * importthunks.h - Pack-time IAT/ILT decorrelation trick for the import directory.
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
#include <vector>

struct ThunkRange {
    uint64_t iatOffset;  // FirstThunk (IAT)
    uint64_t iltOffset;  // OriginalFirstThunk (ILT)
    uint32_t count;      // number of 8-byte thunks in each
};

// Collects the file offsets of every IAT/ILT pair.
// Returns false only on structurally invalid (non-PE64) input.
bool findImportThunkRanges(const uint8_t* data, size_t size, std::vector<ThunkRange>& out);

// Self-inverse: Same call decorrelates at pack time and restores it at unpack time via XOR.
void xorThunkRanges(uint8_t* data, size_t size, const std::vector<ThunkRange>& ranges);
