/*
 * hashtable.h - N-way set-associative LRU table of context entries.
 *
 * Bucket index comes from the low bucketsLog2 bits of the 64-bit hash, the tag from the high
 * 32 bits - so bring a well-mixed hash. Every lookup gives you something back: on a miss, the
 * least recently used way gets evicted and handed to you zeroed out with the new tag. Whatever
 * you get is moved to the front of its bucket, which is the whole LRU trick.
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

struct HashEntry {
    uint32_t tag;   // high bits of the context hash, identifying which context owns this slot
    uint16_t n0;    // observed bit counts
    uint16_t n1;
    uint32_t hist;  // rolling bit-history, keyed into the indirect model's StateMap
    uint32_t run;   // packed last byte seen in this context and its repeat count
};

static_assert(sizeof(HashEntry) == 16, "HashEntry must stay 16 bytes");

// Chosen as good tradeoff between hit rate and cache locality.
constexpr int kHashWays = 4;

// one bucket = 4 entries = 64 bytes = one cache line
struct alignas(64) HashBucket {
    HashEntry entries[kHashWays];
};

static_assert(sizeof(HashBucket) == 64, "HashBucket must be one cache line");

class HashTable {
 public:
    // Bytes of scratch memory the table needs (see init()).
    static constexpr size_t requiredBytes(int bucketsLog2) {
        return static_cast<size_t>(1) << bucketsLog2 << 6;
    }

    // Initializes the table over mem (64-byte aligned, zero-filled, sized by requiredBytes(bucketsLog2)).
    void init(void* mem, int bucketsLog2) {
        m_buckets = static_cast<HashBucket*>(mem);
        m_mask = static_cast<uint32_t>((static_cast<uint64_t>(1) << bucketsLog2) - 1);
    }

    // Looks up hash and returns the matching entry, or a freshly evicted one on a miss.
    // The returned reference stays valid until the next call to find() on the same bucket.
    HashEntry& find(uint64_t hash) {
        const uint32_t tag = static_cast<uint32_t>(hash >> 32);
        HashEntry* e = m_buckets[static_cast<uint32_t>(hash) & m_mask].entries;

        // Fast path: most recently used way hits, nothing to reorder.
        if (e[0].tag == tag) {
            return e[0];
        }

        // Scan the remaining ways.
        int way = 1;

        while (way < kHashWays - 1 && e[way].tag != tag) {
            way++;
        }

        HashEntry found;

        if (e[way].tag == tag) {
            found = e[way];
        } else {
            found = HashEntry{tag, 0, 0, 0, 0};
        }

        // Move the hit/victim to the front of the bucket, sliding everything else down.
        for (int i = way; i > 0; i--) {
            e[i] = e[i - 1];
        }

        e[0] = found;

        return e[0];
    }

 private:
    HashBucket* m_buckets;  // the table's bucket array
    uint32_t    m_mask;     // mask for indexing m_buckets (bucket count - 1)
};
