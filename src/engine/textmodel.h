/*
 * textmodel.h - Rolling source-text state feeding the text contexts. Tuned for shader code.
 *
 * Tracks everything contextmodel.h's text contexts hash from: syntactic class of each byte
 * (whitespace/identifier/digit/punctuation/...), brace nesting depth, column since the last
 * newline, hashes of the current and recent identifier/member-access tokens, and the bytes
 * sitting at the same column one and two lines up (source code loves to line up columns).
 * inText() is the gate that switches the text contexts off outside sustained runs of text.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstdint>

// per-byte classification helpers backing TextState's syntactic-class lookup table
namespace textDetail {
    constexpr bool isOperatorChar(int c) {
        return c == '+' || c == '-' || c == '*' || c == '/' || c == '%' ||  // arithmetic
               c == '=' || c == '<' || c == '>' || c == '!' ||              // assignment, comparison
               c == '&' || c == '|' || c == '^' || c == '~' ||              // bitwise, logical
               c == '?' || c == ':';                                        // ternary
    }

    // Syntactic class per byte, 4 bits, plus 0x10 when the byte ends an operand.
    constexpr uint8_t classOf(int c) {
        uint8_t k = 13;

        if (c == 0x20 || c == 0x09) {
            k = 0;
        } else if (c == 0x0A || c == 0x0D) {
            k = 1;
        } else if (((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || c == '_') {
            k = 2;
        } else if (c >= '0' && c <= '9') {
            k = 3;
        } else if (c == '.') {
            k = 4;
        } else if (c == ';') {
            k = 5;
        } else if (c == ',') {
            k = 6;
        } else if (c == '(' || c == ')') {
            k = 7;
        } else if (c == '{' || c == '}') {
            k = 8;
        } else if (c == '[' || c == ']') {
            k = 9;
        } else if (c == '"' || c == '\'') {
            k = 11;
        } else if (c == '#') {
            k = 12;
        } else if (isOperatorChar(c)) {
            k = 10;
        }

        // identifier, digit, or closing bracket
        const bool endsOperand = k == 2 || k == 3 || c == ')' || c == ']';

        return static_cast<uint8_t>(k | (endsOperand ? 0x10 : 0));
    }

    // Coarse class of a byte, for the model's mixer selector (not text-specific).
    constexpr uint8_t byteClassOf(int b) {
        if (b == 0x00) {
            return 0;
        }

        if (b == 0xFF) {
            return 1;
        }

        if (b >= 'a' && b <= 'z') {
            return 2;
        }

        if (b >= 'A' && b <= 'Z') {
            return 3;
        }

        if (b >= '0' && b <= '9') {
            return 4;
        }

        if (b >= 0x20 && b < 0x7F) {
            return 5;
        }

        if (b < 0x20 || b == 0x7F) {
            return 6;
        }

        return 7;
    }

    // Both classifications share one table: syntactic class in bits 0-4, byte class in 5-7.
    struct ClassTable {
        uint8_t t[256];

        constexpr ClassTable() : t() {
            for (int c = 0; c < 256; c++) {
                t[c] = static_cast<uint8_t>(classOf(c) | (byteClassOf(c) << 5));
            }
        }
    };

    // global instance of the class table, initialized at compile time
    inline constexpr ClassTable kClass;

    constexpr uint8_t kClassMask      = 0x0F;  // mask to extract the syntactic class (0-13) from the table
    constexpr uint8_t kEndsOperandBit = 0x10;  // bit indicating that the byte ends an operand
    constexpr int     kByteClassShift = 5;     // shift to extract the coarse byte class (0-7) from the table
}

constexpr uint64_t kTextMul         = 0x9E3779B97F4A7C15ull;  // hash multiplier for text tokens
constexpr uint64_t kMemberTokenSeed = 0x9E3779B97F4A7C15ull;  // non-zero seed marking member-access tokens, vs. identifiers

class TextState {
 public:
    // Updates token/depth/column/history state for one newly decided byte.
    void push(uint8_t byte, uint8_t prevByte, const uint8_t* buffer, uint64_t pos) {
        using namespace textDetail;

        // syntactic class of the byte, 0-13, plus 0x10 if it ends an operand
        const uint32_t cls = kClass.t[byte] & kClassMask;

        m_classHist = (m_classHist << 4) | cls;
        m_textRun = cls == 13 ? 0 : (m_textRun < 255 ? m_textRun + 1 : 255);

        if (cls == 7) {
            if (byte == '(') {
                if (m_parenDepth < 63) {
                    m_parenDepth++;
                }
            } else if (m_parenDepth) {
                m_parenDepth--;
            }
        } else if (cls == 8) {
            if (byte == '{') {
                if (m_braceDepth < 15) {
                    m_braceDepth++;
                }
            } else if (m_braceDepth) {
                m_braceDepth--;
            }
        }

        m_col = byte == '\n' ? 0 : (m_col < 31 ? m_col + 1 : 31);

        if (byte == '\n') {
            m_prevPrevLineStart = m_prevLineStart;
            m_prevLineStart = m_lineStart;
            m_lineStart = pos + 1;
        }

        if (cls > 1) {
            m_noSpaceWord = (m_noSpaceWord << 8) | byte;
        }

        // Digits continue an identifier.
        // A dot after an operand starts a member access whose token is kept out of the identifier chain.
        const bool prevEndsOperand = (kClass.t[prevByte] & kEndsOperandBit) != 0;
        const bool inWord = m_wordHash != 0;
        const bool isWordChar = cls == 2 || (cls == 3 && inWord);

        if (cls == 4) {
            m_memberDot = prevEndsOperand;
        } else if (!isWordChar) {
            m_memberDot = false;
        }

        if (isWordChar) {
            if (m_wordHash == 0 && m_memberDot) {
                m_wordHash = kMemberTokenSeed;
            }

            m_wordHash = (m_wordHash + (byte | 0x20) + 1) * kTextMul;
        } else {
            if (m_wordHash && !m_memberDot) {
                m_prevPrevWordHash = m_prevWordHash;
                m_prevWordHash = m_wordHash;
            }

            m_wordHash = 0;
        }

        // "above" bytes for the next position: same column one and two lines up
        uint64_t colNext = (pos + 1) - m_lineStart;

        if (colNext > 255) {
            colNext = 255;
        }

        m_colNext = static_cast<uint32_t>(colNext);
        m_above = aboveByte(buffer, m_lineStart, m_prevLineStart, colNext, pos);
        m_above2 = aboveByte(buffer, m_prevLineStart, m_prevPrevLineStart, colNext, pos);
    }

    // Returns whether we're inside a sustained run of source-text bytes.
    bool inText() const {
        return m_textRun >= 16;
    }

    // Gets a hash of the current in-progress identifier/member token.
    uint64_t word() const {
        return m_wordHash;
    }

    // Gets the current word combined with the previous completed word.
    uint64_t wordPrev() const {
        return m_wordHash ^ (m_prevWordHash * kTextMul);
    }

    // Gets the previous two completed words combined.
    uint64_t prevWords() const {
        return m_prevWordHash ^ (m_prevPrevWordHash * kTextMul);
    }

    // Gets the requested number (capped at 8) of recent non-whitespace bytes.
    // The most recent is returned in the low byte.
    uint64_t noSpace(int bytes) const {
        return bytes >= 8 ? m_noSpaceWord : m_noSpaceWord & ((1ull << (bytes * 8)) - 1);
    }

    // Gets the brace nesting depth, packed into high bits for XORing into a context hash.
    uint64_t depthBits() const {
        return static_cast<uint64_t>(m_parenDepth | (m_braceDepth << 6)) << 40;
    }

    // Gets the current column since the last newline, 0-31 (saturating).
    uint64_t column() const {
        return m_col;
    }

    // Gets the column the byte passed to the NEXT push() will be at, 0-255 (saturating).
    uint64_t colNext() const {
        return m_colNext;
    }

    // Gets the byte at the same column on the previous line, or 0 if there wasn't one.
    uint64_t above() const {
        return m_above;
    }

    // Gets the byte at the same column two lines up, or 0 if there wasn't one.
    uint64_t above2() const {
        return m_above2;
    }

    // Gets the last count syntactic classes (classOf) packed 4 bits each.
    // The most recent is returned in the low bits.
    uint64_t classHist(int count) const {
        return m_classHist & ((1ull << (count * 4)) - 1);
    }

 private:
    // Looks up the byte at the same column on the previous line.
    static uint8_t aboveByte(const uint8_t* buf, uint64_t lineStart, uint64_t prevStart, uint64_t colNext, uint64_t pos) {
        const uint64_t idx = prevStart + colNext;
        return (lineStart > prevStart && idx + 1 < lineStart && idx <= pos) ? buf[idx] : uint8_t{0};
    }

    uint64_t m_wordHash;           // hash of the in-progress identifier/member token, 0 if none
    uint64_t m_prevWordHash;       // hash of the last completed word
    uint64_t m_prevPrevWordHash;   // hash of the word before that
    uint64_t m_noSpaceWord;        // last 8 non-whitespace bytes seen, most recent in the low byte
    uint64_t m_classHist;          // syntactic classes of recent bytes, 4 bits each, most recent low
    uint32_t m_textRun;            // consecutive non-whitespace/newline bytes seen, capped at 255
    uint32_t m_parenDepth;         // paren nesting depth, capped at 63
    uint32_t m_braceDepth;         // brace nesting depth, capped at 15
    uint32_t m_col;                // column since the last newline, capped at 31
    uint32_t m_colNext;            // column the next push()'d byte will be at, capped at 255
    uint8_t  m_above;              // byte at the same column on the previous line, 0 if none
    uint8_t  m_above2;             // byte at the same column two lines up, 0 if none
    uint64_t m_lineStart;          // position of the first byte on the current line
    uint64_t m_prevLineStart;      // position of the first byte on the previous line
    uint64_t m_prevPrevLineStart;  // position of the first byte two lines up
    bool     m_memberDot;          // true right after a '.' that follows an operand-ending byte
};
