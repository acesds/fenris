/*
 * contextmodel.h - The actual brain of the compressor: a PAQ-style context-mixing model.
 *
 * A bunch of "contexts" carry adaptive state - hashes of recent byte history, plus source-text
 * and x64 instruction structure where that applies. Each one chips in three predictions per
 * bit: a short-term "run" (does this context expect the same byte again?), a direct one from
 * raw 0/1 counts, and an indirect one from a StateMap keyed by bit-history. A separate match
 * model (LZP-style, longest recent match) throws in one more. All of it feeds a two-layer
 * logistic mixer that spits out the final P(1), with rows picked by the partial byte, previous
 * byte, syntactic class, x64 phase and the like.
 *
 * Contexts fall into three groups, all built in updateBaseHashes(): fixed-length history masks
 * (order-0 through order-8, plus a few sparse bit patterns - see kHashedMasks), text contexts
 * (only awake during sustained source text), and x64 contexts (only awake in code regions).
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
#include <cstring>
#include "hashtable.h"
#include "logdomain.h"
#include "matchmodel.h"
#include "mixer.h"
#include "statemap.h"
#include "textmodel.h"
#include "x64decode.h"

// kind of a byte range of the input
enum class RegionKind : uint8_t {
    Other = 0,  // everything that is not code
    Header,     // file headers; the model treats it like Other
    Code,       // executable code; enables the x64 contexts
    Data,       // data; the model treats it like Other
};

// Returns a mask over the history word, selecting the last order bytes.
constexpr uint64_t orderMask(int order) {
    return order >= 8 ? ~0ull : (1ull << (order * 8)) - 1;
}

// hashed contexts: masks over the history word, served by the shared hash table
constexpr uint64_t kHashedMasks[] = {
    orderMask(0),
    orderMask(1),
    orderMask(2),
    orderMask(3),
    orderMask(4),
    orderMask(6),
    orderMask(8),
    0x000000000000FF00ull,  // byte -2
    0x0000000000FF0000ull,  // byte -3
    0x0000000000FFFF00ull,  // bytes -3..-2 (skip -1)
    0x00000000FFFF0000ull,  // bytes -4..-3
    0x00000000FF00FF00ull,  // bytes -4, -2
    0xFF000000FF000000ull,  // bytes -8, -4
    0xFFFFFFFF00000000ull,  // bytes -8..-5
    0x000000000000F0F0ull,  // high nibbles of -2..-1
    0x00000000F0F0F0F0ull,  // high nibbles of -4..-1
    0x000000000000C0FFull,  // top 2 bits of -2, byte -1
    0x00000000000000E0ull,  // top 3 bits of -1
};

constexpr int kNumMaskContexts = static_cast<int>(sizeof(kHashedMasks) / sizeof(kHashedMasks[0]));

// text and x64 contexts (after the masks)
// switched off outside sustained source text/code regions
constexpr int kNumTextContexts    = 11;
constexpr int kNumX64Contexts     = 6;
constexpr int kNumSpecialContexts = kNumTextContexts + kNumX64Contexts;

constexpr int kNumContexts = kNumMaskContexts + kNumSpecialContexts;

// match model: expected bit from the last occurrence of the last kMatchMinLen bytes
constexpr int    kMatchMinLen     = 4;                               // bytes hashed to find a candidate
constexpr int    kMatchTableLog2  = 20;                              // log2 of the candidate table's entries
constexpr int    kMatchStates     = 1 + (kMatchLenBuckets - 1) * 2;  // no match, or (length bucket, expected bit)
constexpr size_t kMatchMapEntries = kMatchLenBuckets * 8 * 2;        // StateMap rows: bucket x bit position x expected bit

// three inputs per context (run, direct counts, history), one for the match model, plus a bias input
constexpr int kInputsPerContext = 3;
constexpr int kNumInputs        = kInputsPerContext * kNumContexts + 2;

// run model: each context's byte-level entry (c0 == 1) keeps the last byte seen and a repeat count
constexpr uint32_t kRunCountMax   = 0xFFFFFF;                // saturation of the stored repeat count
constexpr uint32_t kRunClip       = 127;                     // largest repeat count the run StateMap distinguishes
constexpr size_t   kRunMapEntries = (kRunClip + 1) * 8 * 2;  // StateMap rows: count x bit position x expected bit

// size of the hash table, balanced between memory usage and collision rate
constexpr int kHashBucketsLog2 = 20;  // 64 MiB; larger tables measured no better

// indirect model: adaptive P(1) from recent bit-history (StateMap)
constexpr int    kRawHistoryBits  = 20;                                               // bits of history kept per entry
constexpr size_t kStateMapEntries = static_cast<size_t>(1) << (kRawHistoryBits + 1);  // one slot per possible history

// non-stationary counter parameters
constexpr uint32_t kCountLimit  = 255;  // either count reaching this halves both
constexpr uint32_t kNsThreshold = 16;   // the opposite count above this is decayed on every update

// constant input to the mixer layers
constexpr int32_t kBiasInput = 256;

// selector state: match state x coarse byte class x x64 phase
constexpr int kClassStates  = 8;
constexpr int kSelectorRows = kMatchStates * kClassStates * kX64Phases;

// mixing layer 1: kLayer1Sets row sets, each with its own selector and row count (see rows[] in predict())
constexpr int kLayer1Sets = 7;
constexpr int kLayer1Rows[kLayer1Sets] = {
    256,
    256,
    kSelectorRows,
    256 * 256,
    256 * kX64Phases,
    256 * 256,
    256 * 256
};

// mixing layer 2: one row per possible c0 value, taking the kLayer1Sets layer 1 outputs plus a bias input.
// The match model has no separate input here as it's folded into every layer 1 output.
constexpr int kLayer2Rows = 256;

// learning rates for the two mixer layers
constexpr int kLearnShift1 = 12;
constexpr int kLearnShift2 = 13;

class ContextModel {
 public:
    // Bytes of scratch memory the model needs (see init()).
    static constexpr size_t requiredBytes() {
        const size_t hashTableBytes = HashTable::requiredBytes(kHashBucketsLog2);
        const size_t matchModelBytes = MatchModel::requiredBytes(kMatchTableLog2);
        const size_t perContextMapBytes = StateMap::requiredBytes(kStateMapEntries) + StateMap::requiredBytes(kRunMapEntries);
        const size_t matchMapBytes = StateMap::requiredBytes(kMatchMapEntries);
        const size_t layer2Bytes = Mixer::requiredBytes(kLayer2Rows, kLayer1Sets + 1);

        size_t layer1Bytes = 0;

        for (int s = 0; s < kLayer1Sets; s++) {
            layer1Bytes += Mixer::requiredBytes(kLayer1Rows[s], kNumInputs);
        }

        return hashTableBytes + matchModelBytes + perContextMapBytes * kNumContexts + matchMapBytes + layer1Bytes + layer2Bytes;
    }

    // mem must hold requiredBytes() bytes, be 64-byte aligned and zero-filled.
    // The ContextModel object itself must also start out zeroed (no constructor runs; see decodeloop.h's placeModel).
    void init(void* mem, const uint8_t* buffer, const uint8_t* regionMap) {
        uint8_t* p = static_cast<uint8_t*>(mem);

        m_hashTable.init(p, kHashBucketsLog2);
        p += HashTable::requiredBytes(kHashBucketsLog2);

        m_match.init(reinterpret_cast<uint32_t*>(p), kMatchTableLog2, kMatchMinLen, buffer);
        p += MatchModel::requiredBytes(kMatchTableLog2);

        // Per-context indirect (StateMap) and run maps, then the match model's own StateMap.
        uint32_t* maps = reinterpret_cast<uint32_t*>(p);

        for (int i = 0; i < kNumContexts; i++) {
            m_stateMaps[i].init(maps);
            maps += kStateMapEntries;

            m_runMaps[i].init(maps);
            maps += kRunMapEntries;
        }

        m_matchMap.init(maps);
        maps += kMatchMapEntries;
        StateMap::fill(reinterpret_cast<uint32_t*>(p), static_cast<size_t>(maps - reinterpret_cast<uint32_t*>(p)));
        p = reinterpret_cast<uint8_t*>(maps);

        // Mixer layer 1: one set of rows per selector, then layer 2 on top of all of them.
        int32_t* weights = reinterpret_cast<int32_t*>(p);

        for (int s = 0; s < kLayer1Sets; s++) {
            m_layer1[s].reset(kNumInputs, weights, kLearnShift1);
            weights += static_cast<size_t>(kLayer1Rows[s]) * kNumInputs;
        }

        Mixer::fill(reinterpret_cast<int32_t*>(p), static_cast<size_t>(weights - reinterpret_cast<int32_t*>(p)), kNumInputs);
        m_layer2.reset(kLayer1Sets + 1, weights, kLearnShift2);
        Mixer::fill(weights, static_cast<size_t>(kLayer2Rows) * (kLayer1Sets + 1), kLayer1Sets + 1);

        m_buffer = buffer;
        m_regionMap = regionMap;
        m_region = regionMap[0];
        m_c0 = 1;

        updateBaseHashes();
    }

    // Predicts the probability (scaled by kProbScale) of the next bit being 1.
    uint32_t predict() {
        for (int i = 0; i < kNumContexts; i++) {
            m_entries[i] = m_active[i] ? &m_hashTable.find(bitHash(m_baseHash[i], m_c0)) : &m_inactiveEntry;
        }

        // The byte-level entries carry the run information for the whole byte.
        if (m_c0 == 1) {
            for (int i = 0; i < kNumContexts; i++) {
                m_runEntry[i] = m_entries[i];
                m_run[i] = m_entries[i]->run;
            }
        }

        // Which contexts' last byte still agrees with c0, and what bit it predicts.
        for (int i = 0; i < kNumContexts; i++) {
            const uint32_t count = m_run[i] >> 8;
            const uint32_t byte = m_run[i] & 0xFF;

            m_runExpected[i] = -1;

            if (count > 0 && ((byte | 0x100) >> (8 - m_bitPos)) == m_c0) {
                m_runExpected[i] = (byte >> (7 - m_bitPos)) & 1;
            }
        }

        // match input and state (length bucket and expected bit), after the context inputs
        constexpr int kMatchInput = kInputsPerContext * kNumContexts;

        m_matchExpected = m_match.expectedBit(m_c0, m_bitPos);
        m_matchState = 0;
        m_stretch[kMatchInput] = 0;

        if (m_matchExpected >= 0) {
            const uint32_t bucket = static_cast<uint32_t>(matchLenBucket(m_match.length()));
            m_matchState = 1 + (static_cast<int>(bucket) - 1) * 2 + m_matchExpected;

            const uint32_t index = ((bucket * 8 + static_cast<uint32_t>(m_bitPos)) << 1) | static_cast<uint32_t>(m_matchExpected);
            m_stretch[kMatchInput] = stretch(m_matchMap.predict(index));
        }

        m_stretch[kMatchInput + 1] = kBiasInput;

        // per-context inputs: run, direct counts, and indirect (bit-history) predictions
        int n = 0;

        for (int i = 0; i < kNumContexts; i++) {
            const HashEntry& e = *m_entries[i];

            if (!m_active[i]) {
                for (int j = 0; j < kInputsPerContext; j++) {
                    m_stretch[n++] = 0;
                }

                continue;
            }

            if (m_runExpected[i] < 0) {
                m_stretch[n++] = 0;
            } else {
                uint32_t count = m_run[i] >> 8;
                if (count > kRunClip) {
                    count = kRunClip;
                }

                const uint32_t index = ((count * 8 + static_cast<uint32_t>(m_bitPos)) << 1) | static_cast<uint32_t>(m_runExpected[i]);
                m_stretch[n++] = stretch(m_runMaps[i].predict(index));
            }

            m_stretch[n++] = stretch(countsToP1(e));
            m_stretch[n++] = stretch(m_stateMaps[i].predict(e.hist));
        }

        const int set3 = (m_matchState * kClassStates + (textDetail::kClass.t[m_hist & 0xFF] >> textDetail::kByteClassShift)) * kX64Phases + static_cast<int>(m_x64.phase());
        const int set4 = static_cast<int>(((m_text.classHist(2) & 0xFF) << 8) | m_c0);
        const int set5 = static_cast<int>((m_x64.opcode() & 0xFF) * kX64Phases) + static_cast<int>(m_x64.phase());

        // Selectors were hand-picked to read different signals from the raw history,
        // match confidence (plus class and code phase), code structure and text structure.
        const int rows[kLayer1Sets] = {
            static_cast<int>(m_c0),                             // partial byte
            static_cast<int>(m_hist & 0xFF),                    // previous byte
            set3,                                               // match state x class x x64 phase
            set4,                                               // last 2 syntactic classes plus partial byte
            set5,                                               // x64 opcode + phase
            static_cast<int>(m_text.classHist(4) & 0xFFFF),     // last 4 syntactic classes
            static_cast<int>(((m_hist & 0xFF) << 8) | m_c0),    // previous byte + c0
        };

        // Feed the layer 1 outputs into layer 2, along with a bias input.
        for (int s = 0; s < kLayer1Sets; s++) {
            m_stretch2[s] = stretch(m_layer1[s].predict(m_stretch, rows[s]));
        }

        // Add the bias input and return the final mix.
        m_stretch2[kLayer1Sets] = kBiasInput;

        return m_layer2.predict(m_stretch2, static_cast<int>(m_c0));
    }

    // Trains the model on the observed bit.
    // This must be called after every predict() and before the next one.
    void update(int bit) {
        // Update the mixer layers.
        for (int s = 0; s < kLayer1Sets; s++) {
            m_layer1[s].update(bit, m_stretch);
        }

        m_layer2.update(bit, m_stretch2);

        // Update each active context's run map, direct counts, and indirect (bit-history) state.
        for (int i = 0; i < kNumContexts; i++) {
            if (!m_active[i]) {
                continue;
            }

            HashEntry& e = *m_entries[i];

            if (m_runExpected[i] >= 0) {
                m_runMaps[i].update(bit);
            }

            updateCounts(e, bit);
            m_stateMaps[i].update(bit);
            updateHistory(e, bit);
        }

        // Update the match model's own StateMap.
        if (m_matchExpected >= 0) {
            m_matchMap.update(bit);
        }

        m_c0 = (m_c0 << 1) | static_cast<uint32_t>(bit);
        m_bitPos++;

        if (m_c0 >= 256) {
            const uint8_t byte = static_cast<uint8_t>(m_c0 & 0xFF);
            // Update the run slots of the byte-level entries of the contexts that were current for this byte.
            updateRuns(byte);

            m_hist = (m_hist << 8) | byte;
            m_text.push(byte, static_cast<uint8_t>((m_hist >> 8) & 0xFF), m_buffer, m_pos);

            // Feeds the x64 decoder in code regions; resets it elsewhere.
            if (m_region == static_cast<uint32_t>(RegionKind::Code)) {
                m_x64.push(byte);
            } else {
                m_x64.reset();
            }

            m_c0 = 1;
            m_bitPos = 0;
            m_pos++;
            m_match.update(m_pos);
            m_region = m_regionMap[m_pos];

            updateBaseHashes();
        }
    }

 private:
    // Updates the run counts for the contexts that were active for the last byte, based on the observed byte.
    __forceinline void updateRuns(uint32_t byte) {
        for (int i = 0; i < kNumContexts; i++) {
            if (!m_active[i]) {
                continue;
            }

            HashEntry* e = m_runEntry[i];
            uint32_t count = e->run >> 8;

            if (count > 0 && (e->run & 0xFF) == byte) {
                if (count < kRunCountMax) {
                    count++;
                }
            } else {
                count = 1;
            }

            e->run = (count << 8) | byte;
        }
    }

    // Computes the probability of the next bit being 1 based on the observed counts of 0s and 1s in the context.
    __declspec(noinline) static uint32_t countsToP1(const HashEntry& e) {
        const uint32_t n0 = e.n0;
        const uint32_t n1 = e.n1;
        const uint32_t p = ((2 * n1 + 1) << (kProbBits - 1)) / (n0 + n1 + 1);

        return clamp<uint32_t>(p, 1, kProbOne);
    }

    // Increments the observed bit's count; rescales both counts once either saturates.
    __declspec(noinline) void updateCounts(HashEntry& e, int bit) const {
        uint16_t& hit = bit ? e.n1 : e.n0;
        uint16_t& other = bit ? e.n0 : e.n1;

        hit++;

        if (other > kNsThreshold) {
            other = static_cast<uint16_t>((other >> 1) + 1);
        }

        if (e.n0 >= kCountLimit || e.n1 >= kCountLimit) {
            e.n0 = static_cast<uint16_t>((e.n0 + 1) >> 1);
            e.n1 = static_cast<uint16_t>((e.n1 + 1) >> 1);
        }
    }

    // Shifts the given bit into the entry's rolling bit-history (capped at kRawHistoryBits).
    // A zeroed (fresh) entry means the empty history, which is 1.
    void updateHistory(HashEntry& e, int bit) const {
        const int bits = kRawHistoryBits;
        uint32_t h = e.hist ? e.hist : 1;

        h = (h << 1) | static_cast<uint32_t>(bit);

        if (h >= (2u << bits)) {
            h = (h & ((1u << bits) - 1)) | (1u << bits);
        }

        e.hist = h;
    }

    // 64-bit golden-ratio multiplier
    static constexpr uint64_t kHashMul = 0x9E3779B97F4A7C15ull;

    // splitmix64's finalizer constant, used by byteHash()'s one avalanche round
    static constexpr uint64_t kAvalancheMul1 = 0xBF58476D1CE4E5B9ull;

    // avalanche constant bitHash() applies twice, for a stronger two-round mix
    static constexpr uint64_t kAvalancheMul2 = 0xD6E8FEB86659FD93ull;

    // per-byte context hash based on the masked history and the context index.
    // This ensures that identical masked values of different contexts do not collide.
    static uint64_t byteHash(uint64_t ctx, int context) {
        uint64_t h = (ctx + static_cast<uint64_t>(context)) * kHashMul;

        h ^= h >> 29;
        h *= kAvalancheMul1;
        h ^= h >> 32;

        return h;
    }

    // Folds the partial byte in and avalanches all 64 bits.
    static uint64_t bitHash(uint64_t base, uint32_t c0) {
        uint64_t h = base + c0 * kHashMul;

        h ^= h >> 32;
        h *= kAvalancheMul2;
        h ^= h >> 32;
        h *= kAvalancheMul2;
        h ^= h >> 32;

        return h;
    }

    // Recomputes every context's pre-hash value from the current history/text/x64 state, and which contexts are active.
    // This must be called once per byte.
    void updateBaseHashes() {
        uint64_t ctxValue[kNumContexts];

        for (int i = 0; i < kNumMaskContexts; i++) {
            ctxValue[i] = m_hist & kHashedMasks[i];
        }

        // Compute the text contexts based on the current text state, including the current word,
        // previous words, depth, column, syntactic class history, last non-whitespace bytes, and
        // the bytes at the same column one/two lines up.
        const TextState& textState = m_text;
        const uint64_t depth = textState.depthBits();
        uint64_t* textCtx = ctxValue + kNumMaskContexts;

        textCtx[0] = textState.word();
        textCtx[1] = textState.wordPrev();
        textCtx[2] = textState.prevWords();
        textCtx[3] = textState.noSpace(8);
        textCtx[4] = (m_hist & 0xFFull) | depth;
        textCtx[5] = (m_hist & 0xFFFFull) | depth;
        textCtx[6] = textState.word() ^ depth ^ (textState.column() << 20);
        textCtx[7] = (m_hist & 0xFF) | (textState.above() << 8);
        textCtx[8] = textState.colNext() | (textState.above() << 8) | (textState.above2() << 16);
        textCtx[9] = textState.classHist(5);
        textCtx[10] = textState.classHist(10);

        // Use the x64 decoder's phase, field position, opcode, ModRM byte, previous opcode,
        // opcode before that, previous byte, and RIP-relative flag to compute the x64 contexts.
        const X64Decoder& x = m_x64;
        const uint64_t phase = static_cast<uint64_t>(x.phase());
        const uint64_t base = phase | (static_cast<uint64_t>(x.fieldPos() & 7) << 3) | (static_cast<uint64_t>(x.opcode()) << 8);
        uint64_t* x64Ctx = textCtx + kNumTextContexts;

        x64Ctx[0] = base;
        x64Ctx[1] = base | (static_cast<uint64_t>(x.modrm()) << 20);
        x64Ctx[2] = base | (static_cast<uint64_t>(x.prevOpcode()) << 20);
        x64Ctx[3] = base | ((m_hist & 0xFF) << 32);
        x64Ctx[4] = (base & 0xFF) | ((x.modrm() & 0xC7) << 8) | (static_cast<uint64_t>(x.ripRelative()) << 16);
        x64Ctx[5] = phase | (static_cast<uint64_t>(x.opcode()) << 8) | (static_cast<uint64_t>(x.prevOpcode()) << 20) | (static_cast<uint64_t>(x.prevPrevOpcode()) << 32);

        // Hashes of inactive contexts are computed too but never read.
        const bool text = textState.inText();
        const bool code = m_region == static_cast<uint32_t>(RegionKind::Code);

        for (int i = 0; i < kNumContexts; i++) {
            m_baseHash[i] = byteHash(ctxValue[i], i + 1);
            m_active[i] = i < kNumMaskContexts || (i < kNumMaskContexts + kNumTextContexts ? text : code);
        }
    }

    // sub-models
    HashTable  m_hashTable;                // shared hash table backing every context's entries
    Mixer      m_layer1[kLayer1Sets];      // layer 1 mixers, one per selector set
    Mixer      m_layer2;                   // layer 2 mixer, combining the layer 1 outputs
    StateMap   m_stateMaps[kNumContexts];  // indirect (bit-history) model, one per context
    StateMap   m_runMaps[kNumContexts];    // run-length model, one per context
    MatchModel m_match;                    // LZP-style longest recent match
    StateMap   m_matchMap;                 // adaptive P(1) for the match model's prediction
    TextState  m_text;                     // source-text state feeding the text contexts
    X64Decoder m_x64;                      // x64 decode state feeding the x64 contexts

    const uint8_t* m_buffer;     // the file being coded: input for the encoder, output so far for the decoder
    const uint8_t* m_regionMap;  // RegionKind of each input byte, indexed by m_pos

    // coding position and history
    uint64_t m_hist;    // last 8 bytes, most recent in the low byte
    uint32_t m_c0;      // partial byte with leading 1
    int      m_bitPos;  // bits of the current byte already coded
    size_t   m_pos;     // bytes coded so far
    uint32_t m_region;  // RegionKind of the current byte

    // hashed-context scratch
    uint64_t  m_baseHash[kNumContexts];  // each context's pre-bitHash() value for the current byte
    bool      m_active[kNumContexts];    // whether each context is active for the current byte
    HashEntry m_inactiveEntry;           // dummy entry substituted for inactive contexts

    // predict/update scratch
    HashEntry* m_entries[kNumContexts];      // each active context's current entry
    int32_t    m_stretch[kNumInputs];        // layer 1 inputs
    int32_t    m_stretch2[kLayer1Sets + 1];  // layer 2 inputs

    // run model scratch
    uint32_t   m_run[kNumContexts];          // run slots of the current byte's contexts
    HashEntry* m_runEntry[kNumContexts];     // byte-level entries of the current byte
    int        m_runExpected[kNumContexts];  // expected bit from the run byte, -1 if none

    // match model scratch
    int m_matchState;     // match confidence state (bucket/expected-bit index), 0 if no live match
    int m_matchExpected;  // expected bit from match model (-1 if none)
};
