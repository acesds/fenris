/*
 * rangecoder.h - LZMA-style binary range coder (carry propagation and all), plus the
 * fixed-point probability format everyone else here has to speak.
 *
 * Both the stage-2 CM decoder (decodeloop.h) and the stage-1 LZ decoder (lzdecoder.h, and its
 * hand-written twin lzdecoder.asm - keep that one in step) talk this same format.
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

inline constexpr int      kProbBits  = 12;               // fractional bits of the probability scale
inline constexpr uint32_t kProbScale = 1u << kProbBits;  // 1.0 in this fixed-point probability format
inline constexpr uint32_t kProbOne   = kProbScale - 1u;  // largest representable probability (< 1.0)
inline constexpr uint32_t kRangeTop  = 0x0100'0000u;     // renormalization threshold for m_range

class RangeEncoder {
 public:
    // Encodes into out, which holds capacity bytes; check overflowed() once done.
    RangeEncoder(uint8_t* out, size_t capacity)
        : m_out(out)
        , m_capacity(capacity) {
    }

    // Encodes a bit with the given probability of being 1 (scaled by kProbScale).
    void encodeBit(uint32_t p1, int bit) {
        const uint32_t bound = (m_range >> kProbBits) * (kProbScale - p1);

        if (bit) {
            m_low += bound;
            m_range -= bound;
        } else {
            m_range = bound;
        }

        while (m_range < kRangeTop) {
            m_range <<= 8;
            shiftLow();
        }
    }

    // Must be called when there's no more data to encode.
    void flush() {
        for (int i = 0; i < 5; i++) {
            shiftLow();
        }
    }

    // Returns the number of bytes written to the output buffer so far.
    // If overflowed() is true, this is the number of bytes written before the overflow occurred.
    size_t bytesWritten() const { return m_pos; }

    // Returns true if the output buffer was too small to hold the encoded data.
    bool overflowed() const { return m_overflow; }

    RangeEncoder(const RangeEncoder&) = delete;
    RangeEncoder& operator=(const RangeEncoder&) = delete;

 private:
    // Shifts the top byte out of m_low, propagating any pending carry into the cached bytes.
    void shiftLow() {
        if (static_cast<uint32_t>(m_low) < 0xFF00'0000u || (m_low >> 32) != 0) {
            const uint8_t carry = static_cast<uint8_t>(m_low >> 32);
            uint8_t byte = m_cache;

            do {
                emit(static_cast<uint8_t>(byte + carry));
                byte = 0xFF;
            } while (--m_cacheSize != 0);

            m_cache = static_cast<uint8_t>(m_low >> 24);
        }

        m_cacheSize++;
        m_low = (m_low & 0x00FF'FFFFu) << 8;
    }

    // Writes one output byte, dropping the very first one (see m_skipFirst) and flagging overflow
    // instead of writing past m_capacity.
    void emit(uint8_t byte) {
        if (m_skipFirst) {
            m_skipFirst = false;
            return;
        }

        if (m_pos >= m_capacity) {
            m_overflow = true;
            return;
        }

        m_out[m_pos++] = byte;
    }

    uint64_t m_low = 0;               // low end of the coding interval (33 bits used, for carry)
    uint32_t m_range = 0xFFFF'FFFFu;  // width of the coding interval
    uint8_t  m_cache = 0;             // byte pending output, held back until its carry is resolved
    uint64_t m_cacheSize = 1;         // number of 0xFF bytes queued behind m_cache awaiting the carry
    bool     m_skipFirst = true;      // shiftLow() emits one extra leading byte that must be dropped
    uint8_t* m_out;                   // output buffer
    size_t   m_pos = 0;               // bytes written to m_out so far
    size_t   m_capacity;              // size of m_out
    bool     m_overflow = false;      // true once m_out filled up before all data was encoded
};

template <bool CheckBounds = true>
class RangeDecoder {
 public:
    // Decodes from in, which holds size bytes. With CheckBounds, reads past the end yield zeros.
    RangeDecoder(const uint8_t* in, size_t size)
        : m_range(0xFFFF'FFFFu)
        , m_code(0)
        , m_in(in)
        , m_end(in + size) {
        for (int i = 0; i < 4; i++) {
            m_code = (m_code << 8) | nextByte();
        }
    }

    // Decodes one bit given the probability of it being 1 (scaled by kProbScale).
    __forceinline int decodeBit(uint32_t p1) {
        const uint32_t bound = (m_range >> kProbBits) * (kProbScale - p1);
        int bit;

        if (m_code < bound) {
            m_range = bound;
            bit = 0;
        } else {
            m_code -= bound;
            m_range -= bound;
            bit = 1;
        }

        while (m_range < kRangeTop) {
            m_range <<= 8;
            m_code = (m_code << 8) | nextByte();
        }

        return bit;
    }

    RangeDecoder(const RangeDecoder&) = delete;
    RangeDecoder& operator=(const RangeDecoder&) = delete;

 private:
    // Reads the next input byte, or 0 past the end when CheckBounds is set.
    uint8_t nextByte() {
        if constexpr (CheckBounds) {
            return (m_in < m_end) ? *m_in++ : 0u;
        } else {
            return *m_in++;
        }
    }

    uint32_t m_range;  // width of the coding interval, mirrors the encoder's m_range
    uint32_t m_code;   // the coded value within [0, m_range), read from the input

    const uint8_t* m_in;   // next input byte to read
    const uint8_t* m_end;  // one past the last valid input byte
};
