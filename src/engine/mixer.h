/*
 * mixer.h - A logistic mixer, one weight row per selector value.
 *
 * Just a single logistic-regression layer. predict() takes a bunch of stretched (log-domain)
 * probabilities, weights and sums them against whichever row the caller picked, and squashes
 * the result back into a probability. update() then nudges that row's weights towards the bit
 * we actually saw - plain online gradient descent on prediction error. ContextModel chains a
 * bunch of these into a two-layer network, each layer picking rows by a different key.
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
#include "logdomain.h"
#include "mathutils.h"
#include "memops.h"

constexpr int     kWeightFracBits      = 16;     // fractional bits of a weight (1.0 = 1 << 16)
constexpr int32_t kWeightClamp         = 32767;  // weights are limited to +/- this value
constexpr int32_t kInitWeightNumerator = 94208;  // each initial weight is this / inputCount (1.4375 total)

class Mixer {
 public:
    // Bytes of weight memory needed for rowCount rows of inputCount weights each.
    static constexpr size_t requiredBytes(int rowCount, int inputCount) {
        return static_cast<size_t>(rowCount) * static_cast<size_t>(inputCount) * sizeof(int32_t);
    }

    // Sets count weights to their initial value for mixers with inputCount inputs.
    static __forceinline void fill(int32_t* weightMem, size_t count, int inputCount) {
        memFill32(weightMem, static_cast<uint32_t>(kInitWeightNumerator / inputCount), count);
    }

    // Binds the mixer to weightMem, a block sized by requiredBytes() and already fill()ed.
    __forceinline void reset(int inputCount, int32_t* weightMem, int learnShift) {
        m_weights = weightMem;
        m_inputCount = inputCount;
        m_learnShift = learnShift;
    }

    // Computes a weighted sum of stretch[] against rowIndex's row, squashed back to a probability.
    __declspec(noinline) uint32_t predict(const int32_t stretch[], int rowIndex) {
        const int32_t* row = weightRow(rowIndex);
        int64_t sum = 0;
        const int inputCount = m_inputCount;

        for (int i = 0; i < inputCount; i++) {
            sum += static_cast<int64_t>(row[i]) * stretch[i];
        }

        const int32_t mixed = static_cast<int32_t>(sum >> kWeightFracBits);

        m_lastRow = rowIndex;
        m_lastPrediction = squash(mixed);

        return m_lastPrediction;
    }

    // Adapts the last predicted row's weights towards the observed bit.
    __declspec(noinline) void update(int bit, const int32_t stretch[]) {
        const int32_t err = (bit ? static_cast<int32_t>(kProbScale) : 0) - static_cast<int32_t>(m_lastPrediction);
        int32_t* row = weightRow(m_lastRow);
        const int inputCount = m_inputCount;

        for (int i = 0; i < inputCount; i++) {
            const int32_t updatedWeight = row[i] + ((err * stretch[i]) >> m_learnShift);
            row[i] = clamp(updatedWeight, kWeightClamp);
        }
    }

 private:
    int32_t* weightRow(int rowIndex) const {
        return m_weights + static_cast<size_t>(rowIndex) * m_inputCount;
    }

    int32_t* m_weights;         // rowCount x m_inputCount weight matrix, row-major
    uint32_t m_lastPrediction;  // predict()'s last return value, needed by update() for the error
    int      m_inputCount;      // number of inputs per row
    int      m_lastRow;         // row index predict() last used, needed by update()
    int      m_learnShift;      // learning-rate shift: bigger shift, slower adaptation
};
