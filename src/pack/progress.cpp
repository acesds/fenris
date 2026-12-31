/*
 * progress.cpp - Progress bar implementation.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include "progress.h"

#include <cstdio>

namespace {
    constexpr int kBarWidth = 30;

    // Formats a byte count with a unit suffix, e.g. "1.5 MB".
    void formatBytes(uint64_t bytes, char* out, size_t outSize) {
        static constexpr const char* kUnits[] = {"B", "KB", "MB", "GB"};
        static constexpr int kNumUnits = 4;

        double value = static_cast<double>(bytes);
        int unit = 0;

        while (value >= 1024.0 && unit < kNumUnits - 1) {
            value /= 1024.0;
            unit++;
        }

        if (unit == 0) {
            snprintf(out, outSize, "%llu %s", static_cast<unsigned long long>(bytes), kUnits[unit]);
        } else {
            snprintf(out, outSize, "%.1f %s", value, kUnits[unit]);
        }
    }
}

void printProgress(void* ctx, uint64_t done, uint64_t total) {
    auto* state = static_cast<ProgressState*>(ctx);
    if (state->quiet || total == 0) {
        return;
    }

    const int percent = static_cast<int>((done * 100) / total);
    if (percent == state->lastPercent) {
        return;
    }

    state->lastPercent = percent;

    const int filled = (percent * kBarWidth) / 100;
    char doneStr[16];
    char totalStr[16];

    formatBytes(done, doneStr, sizeof(doneStr));
    formatBytes(total, totalStr, sizeof(totalStr));

    printf("\r%s [", state->label);

    for (int i = 0; i < filled; i++) {
        fputs("█", stdout);
    }

    for (int i = filled; i < kBarWidth; i++) {
        fputs("░", stdout);
    }

    printf("] %3d%%  %s / %s", percent, doneStr, totalStr);
    fflush(stdout);
}

void finishProgress(const ProgressState& state) {
    if (!state.quiet && state.lastPercent >= 0) {
        printf("\n");
    }
}
