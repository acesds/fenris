/*
 * lzencoder.h - Pack-time compressor matching lzdecoder.h's wire format (see lzformat.h).
 *
 * Runs once per build/pack on the developer's machine, so no size budget here.
 * Tokens come from an "optimal" parser (DP over source positions), priced with the real
 * adaptive probabilities.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "lzformat.h"
#include "rangecoder.h"

namespace lz {
    struct EncodedResult {
        std::vector<uint8_t> bytes;
    };

    namespace lzDetail {
        struct Token {
            bool     isMatch;
            uint8_t  literal;  // valid iff !isMatch
            uint32_t offset;   // valid iff isMatch
            uint32_t length;   // valid iff isMatch
        };

        // per-position price slice
        struct AllProbs {
            uint16_t pFlagLiteral = kProbScale / 2;
            uint16_t literalProb[256];
            uint16_t lengthProb[16];
            uint16_t offsetProb[kWindowSize];

            AllProbs() {
                for (auto& p : literalProb) {
                    p = kProbScale / 2;
                }

                for (auto& p : lengthProb) {
                    p = kProbScale / 2;
                }

                for (auto& p : offsetProb) {
                    p = kProbScale / 2;
                }
            }
        };

        // probability state held once per simulation round or real encode
        struct FullProbs {
            DualProb lengthProb[16];
            std::vector<DualProb> flagProb;     // [ctx(prevByte)]
            std::vector<DualProb> literalProb;  // [ctx(prevByte) * 256 + litCtx]
            std::vector<DualProb> offsetProb;   // [ctx(prevByte) * kWindowSize + offCtx]

            FullProbs()
                : flagProb(static_cast<size_t>(kNumFlagContexts), kDualProbInit)
                , literalProb(static_cast<size_t>(kNumLitContexts) * 256, kDualProbInit)
                , offsetProb(static_cast<size_t>(kNumOffContexts) * static_cast<size_t>(kWindowSize), kDualProbInit) {
                for (auto& p : lengthProb) {
                    p = kDualProbInit;
                }
            }

            // The literal/match flag node in prevByte's context.
            DualProb& flag(uint8_t prevByte) {
                return flagProb[byteCtx(prevByte, kFlagContextBits)];
            }

            // The node for the literal tree position litCtx in prevByte's context.
            DualProb& literal(uint8_t prevByte, uint32_t litCtx) {
                return literalProb[static_cast<size_t>(byteCtx(prevByte, kLitContextBits)) * 256 + litCtx];
            }

            // The node for the offset tree position offCtx in prevByte's context.
            DualProb& offset(uint8_t prevByte, uint32_t offCtx) {
                return offsetProb[static_cast<size_t>(byteCtx(prevByte, kOffContextBits)) * static_cast<size_t>(kWindowSize) + offCtx];
            }
        };

        // Returns the Shannon cost in bits of coding bit given adaptive probability p1 = P(bit=1).
        inline double priceBit(uint16_t p1, int bit) {
            const double p = bit ? (static_cast<double>(p1) / kProbScale) : (1.0 - static_cast<double>(p1) / kProbScale);

            return -std::log2(p);
        }

        // Returns the cost in bits of the 8-bit literal tree path for value.
        inline double priceLiteral(const AllProbs& pr, uint8_t value) {
            double cost = 0.0;
            uint32_t litCtx = 1;

            for (int b = 7; b >= 0; b--) {
                const int bit = (value >> b) & 1;

                cost += priceBit(pr.literalProb[litCtx], bit);
                litCtx = (litCtx << 1) | static_cast<uint32_t>(bit);
            }

            return cost;
        }

        // Returns the cost in bits of the length tree path for a match of length.
        inline double priceLength(const AllProbs& pr, uint32_t length) {
            double cost = 0.0;
            uint32_t lenCtx = 1;
            const uint32_t lenValue = length - kMinMatch;

            for (int b = kLengthBits - 1; b >= 0; b--) {
                const int bit = (lenValue >> b) & 1;

                cost += priceBit(pr.lengthProb[lenCtx], bit);
                lenCtx = (lenCtx << 1) | static_cast<uint32_t>(bit);
            }

            return cost;
        }

        // Returns the cost in bits of the offset tree path for a match at offset.
        inline double priceOffset(const AllProbs& pr, uint32_t offset) {
            double cost = 0.0;
            uint32_t offCtx = 1;

            for (int b = kWindowBits - 1; b >= 0; b--) {
                const int bit = (offset >> b) & 1;

                cost += priceBit(pr.offsetProb[offCtx], bit);
                offCtx = (offCtx << 1) | static_cast<uint32_t>(bit);
            }

            return cost;
        }

        // Caps how many times the parse can converge.
        inline constexpr int kPriceRounds = 16;

        // cheapest known way to reach a source position, for the parse DP
        struct DpState {
            double cost = 1e300;
            size_t prevPos = 0;
            Token  tokenFromPrev{};
        };

        // Finds the cheapest token sequence that encodes src, under prices.
        // Uses AllProbs's neutral defaults when prices is null in the very first round.
        inline std::vector<Token> parseLz(const uint8_t* src, size_t size, const std::vector<AllProbs>* prices) {
            if (size == 0) {
                return {};
            }

            const AllProbs neutralProbs;
            std::vector<DpState> dp(size + 1);

            dp[0].cost = 0.0;

            for (size_t i = 0; i < size; i++) {
                if (dp[i].cost >= 1e300) {
                    continue;
                }

                const AllProbs& pr = prices ? (*prices)[i] : neutralProbs;
                const double baseCost = dp[i].cost;

                // edge: code src[i] as a literal
                {
                    const double cand = baseCost + priceBit(pr.pFlagLiteral, 1) + priceLiteral(pr, src[i]);
                    if (cand < dp[i + 1].cost) {
                        dp[i + 1] = DpState{cand, i, Token{false, src[i], 0, 0}};
                    }
                }

                // Find the longest match from i, and the nearest offset reaching each length.
                const size_t searchStart = i >= static_cast<size_t>(kWindowSize) ? i - kWindowSize : 0;
                const size_t maxLen = size - i < static_cast<size_t>(kMaxMatch) ? size - i : static_cast<size_t>(kMaxMatch);

                uint32_t offsetForLen[kMaxMatch + 1];
                size_t bestLen = 0;

                for (size_t j = i; j-- > searchStart;) {
                    size_t len = 0;

                    while (len < maxLen && src[j + len] == src[i + len]) {
                        len++;
                    }

                    for (size_t L = bestLen + 1; L <= len; L++) {
                        offsetForLen[L] = static_cast<uint32_t>(i - j - 1);
                    }

                    if (len > bestLen) {
                        bestLen = len;
                    }

                    if (bestLen == maxLen) {
                        break;
                    }
                }

                // edge per achievable match length
                const double matchFlagCost = baseCost + priceBit(pr.pFlagLiteral, 0);

                for (size_t len = static_cast<size_t>(kMinMatch); len <= bestLen; len++) {
                    const uint32_t offset = offsetForLen[len];
                    const double cand = matchFlagCost + priceOffset(pr, offset) + priceLength(pr, static_cast<uint32_t>(len));

                    if (cand < dp[i + len].cost) {
                        dp[i + len] = DpState{cand, i, Token{true, 0, offset, static_cast<uint32_t>(len)}};
                    }
                }
            }

            // Backtrack from the end via prevPos.
            std::vector<Token> tokens;
            size_t pos = size;

            while (pos > 0) {
                const DpState& state = dp[pos];

                tokens.push_back(state.tokenFromPrev);
                pos = state.prevPos;
            }

            // Tokens come out last-to-first so reverse to get them in source order.
            std::reverse(tokens.begin(), tokens.end());

            return tokens;
        }

        // Encodes token t and updates pr accordingly; rc may be null to update pr without encoding.
        inline void processToken(const Token& t, uint8_t prevByte, FullProbs& pr, RangeEncoder* rc) {
            if (t.isMatch) {
                if (rc) {
                    rc->encodeBit(probOf(pr.flag(prevByte)), 0);
                }

                updateProb(pr.flag(prevByte), 0);

                uint32_t lenCtx = 1;
                const uint32_t lenValue = t.length - kMinMatch;

                for (int b = kLengthBits - 1; b >= 0; b--) {
                    const int bit = (lenValue >> b) & 1;

                    if (rc) {
                        rc->encodeBit(probOf(pr.lengthProb[lenCtx]), bit);
                    }

                    updateProb(pr.lengthProb[lenCtx], bit);
                    lenCtx = (lenCtx << 1) | static_cast<uint32_t>(bit);
                }

                uint32_t offCtx = 1;

                for (int b = kWindowBits - 1; b >= 0; b--) {
                    const int bit = (t.offset >> b) & 1;
                    DualProb& p = pr.offset(prevByte, offCtx);

                    if (rc) {
                        rc->encodeBit(probOf(p), bit);
                    }

                    updateProb(p, bit);
                    offCtx = (offCtx << 1) | static_cast<uint32_t>(bit);
                }
            } else {
                if (rc) {
                    rc->encodeBit(probOf(pr.flag(prevByte)), 1);
                }

                updateProb(pr.flag(prevByte), 1);

                uint32_t litCtx = 1;

                for (int b = 7; b >= 0; b--) {
                    const int bit = (t.literal >> b) & 1;
                    DualProb& p = pr.literal(prevByte, litCtx);

                    if (rc) {
                        rc->encodeBit(probOf(p), bit);
                    }

                    updateProb(p, bit);
                    litCtx = (litCtx << 1) | static_cast<uint32_t>(bit);
                }
            }
        }

        // Dry-runs tokens through the real adaptive update rule and records.
        inline std::vector<AllProbs> simulateProbSnapshots(const uint8_t* src, const std::vector<Token>& tokens, size_t size) {
            std::vector<AllProbs> snapshots(size);
            FullProbs pr;
            size_t i = 0;

            for (const Token& t : tokens) {
                const size_t len = t.isMatch ? static_cast<size_t>(t.length) : 1;

                for (size_t k = 0; k < len && i + k < size; k++) {
                    const size_t pos = i + k;
                    const uint8_t prevByte = pos > 0 ? src[pos - 1] : 0;
                    AllProbs& snap = snapshots[pos];

                    snap.pFlagLiteral = static_cast<uint16_t>(probOf(pr.flag(prevByte)));

                    for (int b = 0; b < 16; b++) {
                        snap.lengthProb[b] = static_cast<uint16_t>(probOf(pr.lengthProb[b]));
                    }

                    for (int b = 0; b < 256; b++) {
                        snap.literalProb[b] = static_cast<uint16_t>(probOf(pr.literal(prevByte, static_cast<uint32_t>(b))));
                    }

                    for (int b = 0; b < kWindowSize; b++) {
                        snap.offsetProb[b] = static_cast<uint16_t>(probOf(pr.offset(prevByte, static_cast<uint32_t>(b))));
                    }
                }

                const uint8_t tokenPrevByte = i > 0 ? src[i - 1] : 0;
                processToken(t, tokenPrevByte, pr, nullptr);
                i += len;
            }

            return snapshots;
        }
    }

    // Compresses src[0, size) into one range-coded stream decodable by lz::decompress.
    inline EncodedResult compress(const uint8_t* src, size_t size) {
        using namespace lzDetail;

        // Parse once under neutral prices, then refine against real adaptive prices.
        std::vector<Token> tokens = parseLz(src, size, nullptr);

        for (int round = 0; round < kPriceRounds; round++) {
            const std::vector<AllProbs> snapshots = simulateProbSnapshots(src, tokens, size);
            tokens = parseLz(src, size, &snapshots);
        }

        // Re-run the final tokens for real, this time writing bits.
        FullProbs pr;
        std::vector<uint8_t> buf(size + size / 2 + 64);
        RangeEncoder rc(buf.data(), buf.size());
        size_t i = 0;

        for (const Token& t : tokens) {
            const uint8_t prevByte = i > 0 ? src[i - 1] : 0;
            processToken(t, prevByte, pr, &rc);
            i += t.isMatch ? t.length : 1;
        }

        rc.flush();
        buf.resize(rc.bytesWritten());

        EncodedResult result;
        result.bytes = std::move(buf);

        return result;
    }
}
