/*
 * progress.h - The text progress bar the CLI prints during compress/decompress.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstdint>

struct ProgressState {
    const char* label;
    bool        quiet;             // suppresses all output
    int         lastPercent = -1;  // last percentage drawn (bar redraws only when it changes)
};

// Redraws the progress bar in place.
// This matches ProgressFn (codec.h): pass &state as progressCtx.
void printProgress(void* ctx, uint64_t done, uint64_t total);

// Ends the bar's line (if a bar was drawn).
void finishProgress(const ProgressState& state);
