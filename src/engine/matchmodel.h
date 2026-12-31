/*
 * matchmodel.h - Predicts the next bit from wherever we've seen these same bytes before.
 *
 * A simple pointer table maps a hash of the last minLen bytes to wherever that run showed up
 * last; we verify the candidate by comparing backwards, then ride the match byte by byte until
 * it breaks. The buffer is just the data itself - the input on the encoder side, the output so
 * far on the decoder side - and we only ever read bytes before the current position.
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

// number of buckets matchLenBucket() sorts a match length into
constexpr int kMatchLenBuckets = 16;

// Computes a bucket index for the given match length.
// Values 0-3 are exact, then 4-15 are increasingly coarse ranges up to 256+.
inline int matchLenBucket(uint32_t len) {
    if (len == 0) {
        return 0;
    }

    if (len < 4) {
        return static_cast<int>(len);
    }

    if (len < 8) {
        return 4 + static_cast<int>(len >= 6);
    }

    if (len < 16) {
        return 6 + static_cast<int>(len >= 12);
    }

    if (len < 32) {
        return 8 + static_cast<int>(len >= 24);
    }

    if (len < 64) {
        return 10 + static_cast<int>(len >= 48);
    }

    if (len < 128) {
        return 12 + static_cast<int>(len >= 96);
    }

    if (len < 256) {
        return 14;
    }

    return 15;
}

class MatchModel {
 public:
    // Bytes of table memory needed for a table of 2^tableLog2 entries.
    static constexpr size_t requiredBytes(int tableLog2) {
        return (static_cast<size_t>(1) << tableLog2) * sizeof(uint32_t);
    }

    // Initializes the model to use the given table and buffer, with the given minimum match length.
    // The table must hold requiredBytes(tableLog2) bytes and be zero-filled.
    void init(uint32_t* table, int tableLog2, int minLen, const uint8_t* buffer) {
        m_table = table;
        m_mask = (1u << tableLog2) - 1;
        m_minLen = minLen;
        m_buffer = buffer;
    }

    // Called once per byte, after the byte at pos-1 is known.
    void update(size_t pos) {
        // Extend the current match if the next byte matches, otherwise reset it.
        if (m_len > 0 && m_buffer[m_ptr] == m_buffer[pos - 1]) {
            m_ptr++;

            if (m_len < kMaxLen) {
                m_len++;
            }
        } else {
            m_len = 0;
        }

        if (pos < static_cast<size_t>(m_minLen)) {
            return;
        }

        // Hash the last minLen bytes to find a candidate for the next byte.
        uint32_t h = 0;

        for (int i = 1; i <= m_minLen; i++) {
            h = (h + m_buffer[pos - i] + 1) * 0x2F0B4C6Du;
        }

        h = (h ^ (h >> 15)) & m_mask;

        // If there is no live match, check the candidate at the hash table.
        if (m_len == 0) {
            const uint32_t cand = m_table[h];

            // Find the length of the match by comparing backwards.
            if (cand > 0) {
                uint32_t len = 0;

                while (len < kMaxLen && len < cand && m_buffer[cand - 1 - len] == m_buffer[pos - 1 - len]) {
                    len++;
                }

                if (len >= static_cast<uint32_t>(m_minLen)) {
                    m_ptr = cand;
                    m_len = len;
                }
            }
        }

        m_table[h] = static_cast<uint32_t>(pos);
    }

    // Expected next bit given the partial byte, or -1 when there is no live match.
    // A mismatch inside the byte ends the match.
    int expectedBit(uint32_t c0, int bitPos) {
        if (m_len == 0) {
            return -1;
        }

        const uint32_t expected = m_buffer[m_ptr];

        if (((expected | 0x100u) >> (8 - bitPos)) != c0) {
            m_len = 0;
            return -1;
        }

        return static_cast<int>((expected >> (7 - bitPos)) & 1);
    }

    // Gets the length of the current match, or 0 if there is none.
    uint32_t length() const {
        return m_len;
    }

    // Gets the full byte expected next from the matched earlier occurrence.
    uint32_t expectedByte() const {
        return m_buffer[m_ptr];
    }

 private:
    // Matches longer than this can't be represented; also caps update()'s per-byte scan cost.
    static constexpr uint32_t kMaxLen = 65535;

    uint32_t*      m_table;   // hash -> most recent position seen with that hash
    uint32_t       m_mask;    // mask for indexing m_table (table size - 1)
    int            m_minLen;  // minimum length a candidate must verify to start a match
    const uint8_t* m_buffer;  // the data itself; only bytes before the current position are read
    uint32_t       m_ptr;     // position of the next expected byte in the matched occurrence
    uint32_t       m_len;     // length matched so far in the current run, capped at kMaxLen
};
