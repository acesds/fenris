/*
 * pesections.h - pack-time PE64 section-table helpers.
 *
 * Reads the section table to find hunk boundaries (hunk.h), writes new or compacted headers for
 * the packed image, and digs out the pieces the packer patches into the stub (S2cBlob, the
 * archive header). All offsets are file offsets unless noted otherwise.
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
#include "archive.h"
#include "hunk.h"

// True if data holds the headers of a well-formed x64 PE image.
bool isPe64(const uint8_t* data, size_t size);

// True if the resource data directory points at a real, non-empty entry.
bool hasResourceSection(const uint8_t* data, size_t size);

// Builds the hunk table: one hunk at offset 0 for the headers, then one per section with
// raw data, sorted and unique. Code if the section is executable.
bool findHunkOffsets(const uint8_t* data, size_t size, std::vector<Hunk>& out);

// Writes to out a copy of the image with payload appended as a new section. False if the
// header has no room for another section entry.
bool appendPeSection(
    const uint8_t* peData,
    size_t peSize,
    const char secName[8],
    uint32_t characteristics,
    const uint8_t* payload,
    size_t payloadSize,
    std::vector<uint8_t>& out);

// BSS-only section (SizeOfRawData == 0), zero-filled by the OS loader at load time.
// virtualAddress must be SectionAlignment-aligned, abutting the prior section's end.
bool appendBssSection(
    const uint8_t* peData,
    size_t peSize,
    const char secName[8],
    uint32_t characteristics,
    uint32_t virtualAddress,
    uint32_t virtualSize,
    std::vector<uint8_t>& out);

// The no-reloc loader resolves only its own bootstrap imports plus the payload's normal
// import directory, so the payload can't itself be an import source or need TLS.
enum class NoRelocRejectReason {
    kNone = 0,    // eligible
    kNotPe64,     // not an x64 PE image
    kHasExports,  // has an export directory
    kHasTls,      // has a TLS directory
};

// Returns why data can't use the no-reloc stub, or kNone if it can.
NoRelocRejectReason checkNoRelocEligible(const uint8_t* data, size_t size);

// Writes to out a copy of the image with smaller headers: DOS stub and rich header dropped,
// trailing empty data directories trimmed (never below minDataDirs - pass one past the highest
// directory slot a later patch will still need; default 2 keeps at least the import directory,
// IMAGE_DIRECTORY_ENTRY_IMPORT + 1), room kept for extraSections more section headers.
// File offsets shift to match. Returns false if that would not shrink them.
bool compactPeHeaders(
    const uint8_t* pe,
    size_t peSize,
    uint32_t extraSections,
    std::vector<uint8_t>& out,
    uint32_t minDataDirs = 2);

// Returns the named section's raw data within the file and sets sizeOut to its size,
// or returns nullptr if there is no such section or it extends past the file.
const uint8_t* findPeSection(const uint8_t* data, size_t fileSize, const char name[8], size_t& sizeOut);

enum class PatchResult {
    kOk,
    kSectionNotFound,
    kPatternNotFound,
    kPatternNotUnique,
};

// Replaces the one occurrence of pattern within the named section with replacement.
// Requires an exact single match; fails loudly rather than risk a wrong-location overwrite.
PatchResult patchSectionBytes(
    std::vector<uint8_t>& peImage,
    const char sectionName[8],
    const uint8_t* pattern,
    const uint8_t* replacement,
    size_t patternLen);

// Decompresses Stage 2 from the S2cBlob at the end of .text into out, sized to .s2's virtual size.
// Returns false if either section or the blob is missing or malformed.
bool decompressStage2(const uint8_t* peData, size_t peSize, std::vector<uint8_t>& out);

// Locates Stage 1's S2cBlob (archive.h): the last sizeof(S2cBlob) bytes of .text's virtual range.
// Returns .text's section index and the blob's file offset; false if there is no such .text.
bool findS2cBlob(const uint8_t* pe, size_t peSize, int& textIndex, size_t& blobFileOffset);

// Finds the patched ArchiveHeader in searchBytes by scanning for kArchiveMagic.
// The caller must decompress the ".s2" blob first; the header lives there compressed on disk.
bool recoverPatchedHeader(
    const uint8_t* peData,
    size_t peSize,
    const uint8_t* searchBytes,
    size_t searchSize,
    const char payloadSectionName[8],
    ArchiveHeader& out,
    bool* outLoaderImports = nullptr);
