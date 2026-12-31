/*
 * main.cpp - Fenris CLI: compress/decompress/test/dump/pack/unpack commands.
 *
 * The compress/decompress/test/dump commands work on raw files with the CM codec.
 * The pack command turns an x64 exe into a self-extracting one, in three moves:
 *   1. Compress the exe as a single stream and patch its ArchiveHeader into the stub template.
 *   2. stripAndCaptureS2() squeezes the stub's Stage 2 (".s2") through the bootstrap LZ codec
 *      into Stage 1's S2cBlob, so the stub itself stays tiny.
 *   3. The hunk table and compressed stream get appended as the ".fdat" section.
 * Eligible inputs get the address-preserving "no-reloc" stub (costs ASLR), which also carries
 * a synthesised import table (writeLoaderImportTable) and a ".orig" placeholder section;
 * everyone else gets the general stub. The unpack command just runs all of that backwards.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <Windows.h>
#include "archive.h"
#include "codec.h"
#include "fileio.h"
#include "importthunks.h"
#include "lzdecoder.h"
#include "lzencoder.h"
#include "packedheader.h"
#include "pesections.h"
#include "progress.h"

namespace {
    // spare output bytes beyond 1.5x the input, for incompressible data
    constexpr size_t kSafetyMargin = 4096;

    constexpr int kExitOk = 0;
    constexpr int kExitError = 1;

    int cmdCompress(const char* inPath, const char* outPath, bool quiet) {
        std::vector<uint8_t> input;
        if (!readWholeFile(inPath, input)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        const size_t capacity = input.size() + input.size() / 2 + kSafetyMargin;
        std::vector<uint8_t> compressed(capacity);
        uint32_t compressedLen[kNumStreams];
        uint32_t decompressedLen[kNumStreams];
        ProgressState encodeState{"compressing", quiet};
        const size_t compressedSize = compress(
            input, {}, compressed, compressedLen, decompressedLen, &printProgress, &encodeState);

        finishProgress(encodeState);

        if (compressedSize == 0 && !input.empty()) {
            printf("fenris: compression overflowed output buffer\n");
            return kExitError;
        }

        ArchiveHeader header{kArchiveMagic, static_cast<uint64_t>(input.size()), 0, {}, {}};

        memcpy(header.compressedLen, compressedLen, sizeof(compressedLen));
        memcpy(header.decompressedLen, decompressedLen, sizeof(decompressedLen));

        std::vector<uint8_t> outBuf(sizeof(header) + compressedSize);
        uint8_t* writePtr = outBuf.data();

        memcpy(writePtr, &header, sizeof(header));
        writePtr += sizeof(header);
        memcpy(writePtr, compressed.data(), compressedSize);

        if (!writeWholeFile(outPath, outBuf.data(), outBuf.size())) {
            printf("fenris: cannot write '%s'\n", outPath);
            return kExitError;
        }

        const double ratio = input.empty() ? 0.0 : 100.0 * static_cast<double>(outBuf.size()) / static_cast<double>(input.size());

        printf("%s -> %s: %zu -> %zu bytes (%.1f%%)\n", inPath, outPath, input.size(), outBuf.size(), ratio);

        return kExitOk;
    }

    int cmdDecompress(const char* inPath, const char* outPath, bool quiet) {
        std::vector<uint8_t> input;
        if (!readWholeFile(inPath, input)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        if (input.size() < sizeof(ArchiveHeader)) {
            printf("fenris: '%s' is not a valid fenris archive\n", inPath);
            return kExitError;
        }

        ArchiveHeader header;
        memcpy(&header, input.data(), sizeof(header));

        if (header.magic != kArchiveMagic) {
            printf("fenris: '%s' is not a valid fenris archive\n", inPath);
            return kExitError;
        }

        std::vector<uint8_t> output(static_cast<size_t>(header.originalSize));
        const uint8_t* payload = input.data() + sizeof(header);
        const size_t payloadSize = input.size() - sizeof(header);
        ProgressState decodeState{"decompressing", quiet};

        decompress(
            std::span(payload, payloadSize), header.compressedLen, header.decompressedLen, {}, output,
            &printProgress, &decodeState);
        finishProgress(decodeState);

        if (!writeWholeFile(outPath, output.data(), output.size())) {
            printf("fenris: cannot write '%s'\n", outPath);
            return kExitError;
        }

        printf("%s -> %s: %zu bytes\n", inPath, outPath, output.size());

        return kExitOk;
    }

    int cmdTest(const char* inPath, bool quiet) {
        std::vector<uint8_t> input;
        if (!readWholeFile(inPath, input)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        // Real hunk boundaries for PE inputs, matching cmdPack/cmdDump.
        std::vector<Hunk> hunks;

        if (isPe64(input.data(), input.size())) {
            if (!findHunkOffsets(input.data(), input.size(), hunks)) {
                hunks = {{0, 0, 0}};
            }
        }

        const size_t capacity = input.size() + input.size() / 2 + kSafetyMargin;
        std::vector<uint8_t> compressed(capacity);
        uint32_t compressedLen[kNumStreams];
        uint32_t decompressedLen[kNumStreams];
        ProgressState encodeState{"compressing", quiet};
        const size_t compressedSize = compress(
            input, hunks, compressed, compressedLen, decompressedLen, &printProgress, &encodeState);

        finishProgress(encodeState);

        if (compressedSize == 0 && !input.empty()) {
            printf("fenris: compression overflowed output buffer\n");
            return kExitError;
        }

        std::vector<uint8_t> roundtrip(input.size());
        ProgressState decodeState{"decompressing", quiet};

        decompress(
            std::span(compressed.data(), compressedSize), compressedLen, decompressedLen, hunks, roundtrip,
            &printProgress, &decodeState);
        finishProgress(decodeState);

        const bool match = roundtrip == input;
        const double ratio = input.empty() ? 0.0 : 100.0 * static_cast<double>(compressedSize) / static_cast<double>(input.size());

        printf("%s: %zu -> %zu bytes (%.1f%%), round-trip %s\n", inPath, input.size(), compressedSize, ratio, match ? "OK" : "MISMATCH");

        return match ? kExitOk : kExitError;
    }

    // The out buffer must hold at least 12 chars.
    void streamLabel(int i, char out[12]) {
        snprintf(out, 12, "%s", i == kStreamData ? "data" : "code");
    }

    int cmdDump(const char* inPath, bool quiet) {
        std::vector<uint8_t> input;
        if (!readWholeFile(inPath, input)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        // Real hunk boundaries, same as cmdPack.
        std::vector<Hunk> hunks;

        if (isPe64(input.data(), input.size())) {
            if (!findHunkOffsets(input.data(), input.size(), hunks)) {
                hunks = {{0, 0, 0}};
            }
        }

        const size_t capacity = input.size() + input.size() / 2 + kSafetyMargin;
        std::vector<uint8_t> compressed(capacity);
        uint32_t compressedLen[kNumStreams];
        uint32_t decompressedLen[kNumStreams];
        ProgressState encodeState{"compressing", quiet};
        const size_t compressedSize = compress(
            input, hunks, compressed, compressedLen, decompressedLen, &printProgress, &encodeState);

        finishProgress(encodeState);

        if (compressedSize == 0 && !input.empty()) {
            printf("fenris: compression overflowed output buffer\n");
            return kExitError;
        }

        const size_t headerBytes = sizeof(ArchiveHeader);
        const size_t totalArchiveBytes = headerBytes + compressedSize;
        const double ratio = input.empty() ? 0.0 : 100.0 * static_cast<double>(totalArchiveBytes) / static_cast<double>(input.size());

        printf("file:            %s\n", inPath);
        printf("original size:   %zu bytes\n\n", input.size());
        printf("header size:     %zu bytes\n", headerBytes);
        printf("compressed data: %zu bytes\n", compressedSize);
        printf("total archive:   %zu bytes\n", totalArchiveBytes);
        printf("ratio:           %.1f%%\n\n", ratio);

        printf("per-stream breakdown:\n");
        printf("  %-10s %10s %10s %8s\n", "stream", "raw", "compressed", "ratio");

        for (int i = 0; i < kNumStreams; i++) {
            if (decompressedLen[i] == 0) {
                continue;
            }

            const double streamRatio = 100.0 * static_cast<double>(compressedLen[i]) / static_cast<double>(decompressedLen[i]);
            char label[12];

            streamLabel(i, label);
            printf("  %-10s %10u %10u %7.1f%%\n", label, decompressedLen[i], compressedLen[i], streamRatio);
        }

        return kExitOk;
    }

    constexpr char kPayloadSectionName[8] = {'.', 'f', 'd', 'a', 't', '\0', '\0', '\0'};
    constexpr char kS2SectionName[8] = {'.', 's', '2', '\0', '\0', '\0', '\0', '\0'};
    constexpr char kResourceSectionName[8] = {'.', 'f', 'r', 's', 'r', 'c', '\0', '\0'};

    // The resource section backing the input's IMAGE_DIRECTORY_ENTRY_RESOURCE, carried
    // uncompressed (see cmdPack/cmdPackNoReloc): rva/rawOffset locate it in that file.
    // byteCount is its real (VirtualSize) length, what gets carried and rebased; rawSizeOnDisk
    // is the FileAlignment-padded on-disk span, what gets zeroed out of the compressed stream.
    struct ResourceSectionInfo {
        uint32_t rva;
        uint32_t rawOffset;
        uint32_t byteCount;
        uint32_t rawSizeOnDisk;
    };

    // Locates the section backing pe's resource data directory (normally named ".rsrc").
    // False if there is no resource directory, or its section can't be matched by RVA
    // (an unsupported, non-standard layout).
    bool findResourceSection(const std::vector<uint8_t>& pe, ResourceSectionInfo& out) {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(pe.data());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(pe.data() + dos->e_lfanew);

        if (nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_RESOURCE) {
            return false;
        }

        const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE];

        if (dir.Size == 0) {
            return false;
        }

        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            if (sec[i].VirtualAddress == dir.VirtualAddress) {
                out = {sec[i].VirtualAddress, sec[i].PointerToRawData, sec[i].Misc.VirtualSize, sec[i].SizeOfRawData};
                return true;
            }
        }

        return false;
    }

    // Recursively walks a resource directory tree (IMAGE_RESOURCE_DIRECTORY at dirOffset within
    // rsrc, rsrcSize bytes total), adding delta to every leaf IMAGE_RESOURCE_DATA_ENTRY's
    // OffsetToData - an RVA into the whole image, so it needs rebasing whenever the section's
    // own RVA changes. Used both directions: old RVA -> new at pack time, new -> old at unpack.
    void rebaseResourceDirectory(uint8_t* rsrc, size_t rsrcSize, size_t dirOffset, int64_t delta, int depth = 0) {
        if (depth > 8 || dirOffset + sizeof(IMAGE_RESOURCE_DIRECTORY) > rsrcSize) {
            return;
        }

        const auto* dir = reinterpret_cast<const IMAGE_RESOURCE_DIRECTORY*>(rsrc + dirOffset);
        const int count = dir->NumberOfNamedEntries + dir->NumberOfIdEntries;
        const size_t entriesOffset = dirOffset + sizeof(IMAGE_RESOURCE_DIRECTORY);

        if (entriesOffset + static_cast<size_t>(count) * sizeof(IMAGE_RESOURCE_DIRECTORY_ENTRY) > rsrcSize) {
            return;
        }

        const auto* entries = reinterpret_cast<const IMAGE_RESOURCE_DIRECTORY_ENTRY*>(rsrc + entriesOffset);

        for (int i = 0; i < count; i++) {
            const uint32_t offset = entries[i].OffsetToData;

            if (offset & 0x80000000u) {
                rebaseResourceDirectory(rsrc, rsrcSize, offset & 0x7FFFFFFFu, delta, depth + 1);
            } else if (static_cast<size_t>(offset) + sizeof(IMAGE_RESOURCE_DATA_ENTRY) <= rsrcSize) {
                auto* entry = reinterpret_cast<IMAGE_RESOURCE_DATA_ENTRY*>(rsrc + offset);
                entry->OffsetToData = static_cast<DWORD>(static_cast<int64_t>(entry->OffsetToData) + delta);
            }
        }
    }

    // Appends resourceBytes (captured uncompressed from the input, at resourceRva there) as a
    // new ".frsrc" section on pe, rebases its directory entries to wherever it actually landed,
    // and points pe's own resource data directory at it. Must run on a pe whose headers already
    // have room for one more section and data directory (see stripAndCaptureS2's minDataDirs).
    // Must also run AFTER any step that truncates pe's file size to its last real section
    // (stripAndCaptureS2's .text truncation), never before - appending earlier would just get
    // cut off by that truncation.
    bool appendResourceSection(const std::vector<uint8_t>& pe, const std::vector<uint8_t>& resourceBytes, uint32_t resourceRva, std::vector<uint8_t>& out) {
        if (!appendPeSection(
                pe.data(), pe.size(), kResourceSectionName, IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ,
                resourceBytes.data(), resourceBytes.size(), out)) {
            printf("fenris: internal error: no room in stub template for the resource section\n");
            return false;
        }

        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(out.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(out.data())->e_lfanew);
        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        uint32_t newRva = 0;
        uint32_t newRawOffset = 0;

        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            if (memcmp(sec[i].Name, kResourceSectionName, 8) == 0) {
                newRva = sec[i].VirtualAddress;
                newRawOffset = sec[i].PointerToRawData;
                break;
            }
        }

        if (newRva == 0) {
            printf("fenris: internal error: resource section vanished after appending\n");
            return false;
        }

        rebaseResourceDirectory(
            out.data() + newRawOffset, resourceBytes.size(), 0, static_cast<int64_t>(newRva) - static_cast<int64_t>(resourceRva));

        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE].VirtualAddress = newRva;
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE].Size = static_cast<DWORD>(resourceBytes.size());

        return true;
    }

    // The loader import metadata: two import descriptors (the second is the all-zero terminator)
    // and the hint/name entries + DLL name.
    // The two parts may live in different places.
    constexpr uint32_t kImportDescBytes = 2 * sizeof(IMAGE_IMPORT_DESCRIPTOR);
    constexpr uint32_t kImportNameBytes = kLoaderImportMetaBytes - kImportDescBytes;

    struct ImportMetaPlacement {
        size_t descOffset;   // file offset of the import descriptors
        size_t namesOffset;  // file offset of the hint/name entries and DLL name
    };

    // Finds free room for the import metadata in .text's dead space after Stage 1's filled
    // S2cBlob: [hint/name entries][descriptor], with the terminating all-zero descriptor
    // allowed to run past the on-disk bytes into .text's zero-filled virtual tail (the blob's
    // unused reservation).
    // Returns false if it doesn't fit; it then goes at the end of .fdat.
    bool findFreeImportMeta(const std::vector<uint8_t>& pe, ImportMetaPlacement& out) {
        int textIndex;
        size_t blob;

        if (!findS2cBlob(pe.data(), pe.size(), textIndex, blob)) {
            return false;
        }

        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(pe.data());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(pe.data() + dos->e_lfanew);
        const IMAGE_SECTION_HEADER& text = IMAGE_FIRST_SECTION(nt)[textIndex];
        uint32_t s2cSize;

        memcpy(&s2cSize, pe.data() + blob, sizeof(s2cSize));

        const size_t names = (blob + offsetof(S2cBlob, data) + s2cSize + 1) & ~size_t{1};  // 2-byte aligned hint words
        const size_t desc = (names + kImportNameBytes + 3) & ~size_t{3};
        const size_t rawEnd = static_cast<size_t>(text.PointerToRawData) + text.SizeOfRawData;
        const size_t virtualEnd = static_cast<size_t>(text.PointerToRawData) + text.Misc.VirtualSize;

        if (desc + sizeof(IMAGE_IMPORT_DESCRIPTOR) > rawEnd || desc + kImportDescBytes > virtualEnd) {
            return false;
        }

        out = {desc, names};

        return true;
    }

    // File offset -> RVA; the header block maps 1:1.
    uint32_t fileOffsetToRva(const std::vector<uint8_t>& pe, size_t offset) {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(pe.data());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(pe.data() + dos->e_lfanew);
        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            if (offset >= sec[i].PointerToRawData && offset < static_cast<size_t>(sec[i].PointerToRawData) + sec[i].SizeOfRawData) {
                return static_cast<uint32_t>(sec[i].VirtualAddress + (offset - sec[i].PointerToRawData));
            }
        }

        return static_cast<uint32_t>(offset);
    }

    // Must run LAST, on the finished buffer: every field here is an RVA, and section layout is
    // only settled after compactPeHeaders.
    bool writeLoaderImportTable(std::vector<uint8_t>& packed, bool metaInContainer) {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(packed.data());
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(packed.data() + dos->e_lfanew);
        IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        IMAGE_SECTION_HEADER* fdat = nullptr;

        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            if (memcmp(sec[i].Name, kPayloadSectionName, 8) == 0) {
                fdat = &sec[i];
            }
        }

        if (!fdat || nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) {
            return false;
        }

        // The container was sized for one of the two outcomes; the final layout must agree.
        ImportMetaPlacement at;
        if (findFreeImportMeta(packed, at) == metaInContainer) {
            return false;
        }

        if (metaInContainer) {
            at.descOffset = static_cast<size_t>(fdat->PointerToRawData) + fdat->Misc.VirtualSize - kLoaderImportMetaBytes;
            at.namesOffset = at.descOffset + kImportDescBytes;
        }

        // The descriptors must start zero (the terminator, the descriptor's unset fields) as far
        // as they lie in their section's on-disk bytes; past that the loader zero-fills.
        size_t hostRawEnd = 0;

        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            const size_t start = sec[i].PointerToRawData;

            if (at.descOffset >= start && at.descOffset < start + sec[i].SizeOfRawData) {
                hostRawEnd = start + sec[i].SizeOfRawData;
            }
        }

        for (size_t i = at.descOffset; i < at.descOffset + kImportDescBytes && i < hostRawEnd; i++) {
            if (packed[i] != 0) {
                return false;
            }
        }

        uint8_t* names = packed.data() + at.namesOffset;
        const uint32_t namesRva = fileOffsetToRva(packed, at.namesOffset);
        uint32_t nameCursor = 0;
        uint32_t nameRva[kNumLoaderImports];

        for (int i = 0; i < kNumLoaderImports; i++) {
            const size_t len = strlen(kLoaderImportNames[i]);

            nameRva[i] = namesRva + nameCursor;
            *reinterpret_cast<uint16_t*>(names + nameCursor) = 0;  // hint
            memcpy(names + nameCursor + 2, kLoaderImportNames[i], len + 1);
            nameCursor += static_cast<uint32_t>((2 + len + 1 + 1) & ~size_t{1});  // 2-byte aligned
        }

        static const char kDllName[] = "kernel32.dll";
        const uint32_t dllNameOffset = nameCursor;

        memcpy(names + dllNameOffset, kDllName, sizeof(kDllName));
        nameCursor += static_cast<uint32_t>((sizeof(kDllName) + 1) & ~size_t{1});

        if (nameCursor != kImportNameBytes) {
            return false;  // kLoaderImportMetaBytes is out of date with kLoaderImportNames
        }

        // null OriginalFirstThunk: the IAT holds name RVAs, overwritten in place by the loader
        for (int i = 0; i < kNumLoaderImports; i++) {
            *reinterpret_cast<uint64_t*>(packed.data() + fdat->PointerToRawData + i * 8) = nameRva[i];
        }

        IMAGE_IMPORT_DESCRIPTOR desc{};

        desc.Name = namesRva + dllNameOffset;
        desc.FirstThunk = fdat->VirtualAddress;
        memcpy(packed.data() + at.descOffset, &desc, sizeof(desc));  // [1] stays zeroed: the terminator

        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = fileOffsetToRva(packed, at.descOffset);
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size = kImportDescBytes;

        fdat->Characteristics |= IMAGE_SCN_MEM_WRITE;  // loader writes resolved addresses into the IAT here

        return true;
    }

    // Writes into out the path of a stub template, which lives next to this executable.
    bool findStubTemplatePath(char (&out)[MAX_PATH], const char* stubName = "fenris-stub.exe") {
        const DWORD len = GetModuleFileNameA(nullptr, out, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            return false;
        }

        char* lastSlash = nullptr;

        for (const char* p = out; *p; p++) {
            if (*p == '\\' || *p == '/') {
                lastSlash = const_cast<char*>(p);
            }
        }

        if (!lastSlash) {
            return false;
        }

        const size_t nameBytes = strlen(stubName) + 1;
        if (static_cast<size_t>(lastSlash + 1 - out) + nameBytes > MAX_PATH) {
            return false;
        }

        memcpy(lastSlash + 1, stubName, nameBytes);

        return true;
    }

    // what the last stripAndCaptureS2() call compressed, for cmdStubOverhead's report
    size_t g_lastS2RawSize = 0;
    size_t g_lastS2CompressedSize = 0;

    // Strips ".s2"'s on-disk bytes and stores them compressed in Stage 1's S2cBlob. This is the
    // real mechanism cmdPack uses, factored out so cmdStubOverhead can run the same step.
    // extraSections is how many sections compactPeHeaders should reserve room for: cmdPack
    // passes 1 (for .fdat, appended right after), cmdStubOverhead passes 0. minDataDirs is
    // forwarded to that same compactPeHeaders call - callers appending a resource section
    // afterward (appendResourceSection) must reserve its extra header room and data-directory
    // slot here too, since this is the only place headers get resized.
    // Returns false (having already printed an error) on failure.
    bool stripAndCaptureS2(
        const std::vector<uint8_t>& stub,
        int extraSections,
        std::vector<uint8_t>& outWithCapture,
        uint32_t minDataDirs = 2) {
        std::vector<uint8_t> compactStub;
        const bool stubCompacted = compactPeHeaders(stub.data(), stub.size(), extraSections, compactStub, minDataDirs);
        const std::vector<uint8_t>& stubForCapture = stubCompacted ? compactStub : stub;

        // Capture only .s2's true VirtualSize bytes, not findPeSection's SizeOfRawData
        // (file-alignment-padded).
        // stage1.cpp's decompress call is sized to VirtualSize.
        size_t s2RawSize = 0;
        const uint8_t* s2Bytes = findPeSection(stubForCapture.data(), stubForCapture.size(), kS2SectionName, s2RawSize);

        if (!s2Bytes) {
            printf("fenris: internal error: .s2 section not found in stub template\n");
            return false;
        }

        uint32_t s2VirtualSize = 0;
        uint32_t s2VirtualAddress = 0;

        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(stubForCapture.data());
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(stubForCapture.data() + dos->e_lfanew);
            const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

            for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
                if (memcmp(sec[i].Name, kS2SectionName, 8) == 0) {
                    s2VirtualSize = sec[i].Misc.VirtualSize;
                    s2VirtualAddress = sec[i].VirtualAddress;
                    break;
                }
            }
        }

        std::vector<uint8_t> s2Captured(s2Bytes, s2Bytes + s2VirtualSize);

        // The linker's .pdata lives inside .s2 (/MERGE:.pdata=.s2), and it is dense, high-entropy
        // RVA triples: the worst thing the Stage-1 LZ can be handed. Nothing ever reads it: no
        // unwind tables are registered (the stub's own frames or the payload's), and stub frames
        // are never unwound (any fault in stub code terminates the process either way). Zeroing it
        // here turns those bytes into a run the LZ codes for almost nothing; an all-zero
        // RUNTIME_FUNCTION table matches no address, so a lookup that does reach it finds nothing
        // and treats the frame as a leaf.
        //
        // The Exception DIRECTORY entry is deliberately left pointing at the zeroed range: clearing
        // it too would leave every data directory empty, compactPeHeaders would then trim
        // NumberOfRvaAndSizes to 0, and the resulting image faults on load.
        // Measured: exit 0xC0000005 on all three test payloads.
        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(stubForCapture.data());
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(stubForCapture.data() + dos->e_lfanew);
            const IMAGE_DATA_DIRECTORY& exc = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];

            if (exc.VirtualAddress >= s2VirtualAddress && exc.VirtualAddress + exc.Size <= s2VirtualAddress + s2VirtualSize) {
                memset(s2Captured.data() + (exc.VirtualAddress - s2VirtualAddress), 0, exc.Size);
            }
        }

        lz::EncodedResult s2Encoded = lz::compress(s2Captured.data(), s2Captured.size());

        g_lastS2RawSize = s2Captured.size();
        g_lastS2CompressedSize = s2Encoded.bytes.size();

        // Self-check: round-trip the compression right here, so a codec bug is caught at
        // pack time (loudly) instead of surfacing as a broken packed exe.
        std::vector<uint8_t> s2RoundTrip(s2Captured.size());

        lz::decompress(s2Encoded.bytes.data(), s2Encoded.bytes.size(), s2RoundTrip.data(), s2RoundTrip.size());

        if (s2RoundTrip != s2Captured) {
            printf("fenris: internal error: .s2 compression self-check mismatch\n");
            return false;
        }

        // Zero .s2's on-disk footprint: its compressed copy goes into Stage 1's S2cBlob below.
        // VirtualSize/characteristics stay, so the OS loader still reserves and zero-fills its range.
        std::vector<uint8_t> stubZeroed = stubForCapture;

        {
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(stubZeroed.data());
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(stubZeroed.data() + dos->e_lfanew);
            IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
            IMAGE_SECTION_HEADER* s2 = nullptr;

            for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
                if (memcmp(sec[i].Name, kS2SectionName, 8) == 0) {
                    s2 = &sec[i];
                    break;
                }
            }

            if (!s2) {
                printf("fenris: internal error: .s2 section vanished\n");
                return false;
            }

            s2->SizeOfRawData = 0;
            s2->PointerToRawData = 0;
        }

        // Fill Stage 1's S2cBlob and trim .text's on-disk size to what's used, so Stage 1 and the
        // compressed Stage 2 share one file block. Every other section has no on-disk bytes by
        // now (.s2 was just stripped), so the file ends with .text.
        int textIndex;
        size_t blob;

        if (!findS2cBlob(stubZeroed.data(), stubZeroed.size(), textIndex, blob)) {
            printf("fenris: internal error: Stage 1's S2cBlob not found in stub template\n");
            return false;
        }

        uint32_t sentinel;
        memcpy(&sentinel, stubZeroed.data() + blob, sizeof(sentinel));

        if (sentinel != kS2cSentinel || s2Encoded.bytes.size() > kS2cReserveBytes) {
            printf("fenris: internal error: S2cBlob missing its sentinel or too small (%zu bytes)\n", s2Encoded.bytes.size());
            return false;
        }

        const uint32_t s2cSize = static_cast<uint32_t>(s2Encoded.bytes.size());
        const uint32_t blobHeader[3] = {s2cSize, s2VirtualAddress, s2VirtualSize};  // S2cBlob size, dstRva, dstSize

        memcpy(stubZeroed.data() + blob, blobHeader, sizeof(blobHeader));
        memcpy(stubZeroed.data() + blob + offsetof(S2cBlob, data), s2Encoded.bytes.data(), s2cSize);

        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(stubZeroed.data());
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(stubZeroed.data() + dos->e_lfanew);
        IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        IMAGE_SECTION_HEADER& text = sec[textIndex];

        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            if (i != textIndex && sec[i].SizeOfRawData != 0) {
                printf("fenris: internal error: stub section %.8s has on-disk data after .text\n", reinterpret_cast<const char*>(sec[i].Name));
                return false;
            }
        }

        const uint32_t fileAlign = nt->OptionalHeader.FileAlignment;
        const size_t used = blob + offsetof(S2cBlob, data) + s2cSize - text.PointerToRawData;

        text.SizeOfRawData = static_cast<uint32_t>((used + fileAlign - 1) & ~static_cast<size_t>(fileAlign - 1));
        stubZeroed.resize(static_cast<size_t>(text.PointerToRawData) + text.SizeOfRawData);

        outWithCapture = std::move(stubZeroed);

        return true;
    }

    // Runs the SAME .s2 strip/compress step cmdPack does, not just the template's raw on-disk size.
    int cmdStubOverhead(const char* stubName = "fenris-stub.exe") {
        char stubPath[MAX_PATH];
        if (!findStubTemplatePath(stubPath, stubName)) {
            printf("fenris: cannot locate %s next to this executable\n", stubName);
            return kExitError;
        }

        std::vector<uint8_t> stub;
        if (!readWholeFile(stubPath, stub) || !isPe64(stub.data(), stub.size())) {
            printf("fenris: cannot read stub template '%s'\n", stubPath);
            return kExitError;
        }

        // extraSections=1, exactly as cmdPack passes it.
        std::vector<uint8_t> shipped;
        if (!stripAndCaptureS2(stub, 1, shipped)) {
            return kExitError;
        }

        printf("  .s2 raw -> compressed (in .text):  %zu -> %zu bytes (%.1f%%)\n", g_lastS2RawSize, g_lastS2CompressedSize,
               100.0 * static_cast<double>(g_lastS2CompressedSize) / static_cast<double>(g_lastS2RawSize));
        printf("stub template (on disk):       %zu bytes\n", stub.size());
        printf("stub as shipped (pre-payload): %zu bytes\n", shipped.size());
        printf("reclaimed by .s2 strip/compress + pack-time compaction: %zu bytes\n", stub.size() - shipped.size());
        printf("\n");

        constexpr size_t kBudget = 4096;

        if (shipped.size() <= kBudget) {
            printf(
                "M4 budget (4096 bytes): %zu bytes free before a payload's own archive "
                "header/hunk table is added\n",
                kBudget - shipped.size());
        } else {
            printf(
                "M4 budget (4096 bytes): %zu bytes OVER, before any payload overhead "
                "is even added\n",
                shipped.size() - kBudget);
        }

        return kExitOk;
    }

    // If outPacked is non-null, captures the packed bytes there instead of writing/printing; outPath is then unused.
    int cmdPack(const char* inPath, const char* outPath, bool quiet, std::vector<uint8_t>* outPacked = nullptr) {
        char stubPath[MAX_PATH];
        const char* stubName = "fenris-stub.exe";

        if (!findStubTemplatePath(stubPath, stubName)) {
            printf("fenris: cannot locate %s next to this executable\n", stubName);
            return kExitError;
        }

        std::vector<uint8_t> stub;
        if (!readWholeFile(stubPath, stub) || !isPe64(stub.data(), stub.size())) {
            printf("fenris: cannot read stub template '%s'\n", stubPath);
            return kExitError;
        }

        std::vector<uint8_t> input;
        if (!readWholeFile(inPath, input)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        if (!isPe64(input.data(), input.size())) {
            printf("fenris: '%s' is not a valid PE64 (x64) executable\n", inPath);
            return kExitError;
        }

        // Resources (icons/version info/manifest/...) are carried uncompressed as a separate
        // section on the packed exe itself - see stripAndCaptureS2 - since GetModuleHandle(NULL)
        // and the OS loader's own manifest processing always resolve against that file, never
        // against the payload this stub reconstructs in memory. Zeroing the range here (instead
        // of just leaving it) means the main stream isn't also paying to compress dead bytes.
        ResourceSectionInfo rsrc{};
        const bool hasRsrc = findResourceSection(input, rsrc);
        std::vector<uint8_t> rsrcBytes;

        if (hasResourceSection(input.data(), input.size()) && !hasRsrc) {
            printf("fenris: '%s' has a resource section fenris can't locate by RVA -- refusing to pack\n", inPath);
            return kExitError;
        }

        if (hasRsrc) {
            printf(
                "fenris: '%s' has %u bytes of resources (icons/version info/manifest/...) -- carried uncompressed, not compressed\n",
                inPath, rsrc.byteCount);
            rsrcBytes.assign(input.begin() + rsrc.rawOffset, input.begin() + rsrc.rawOffset + rsrc.byteCount);
            memset(input.data() + rsrc.rawOffset, 0, rsrc.rawSizeOnDisk);
        }

        std::vector<Hunk> hunks;
        if (!findHunkOffsets(input.data(), input.size(), hunks)) {
            hunks = {{0, 0, 0}};
        }

        // Pre-resolution, a normal import's IAT is a byte-for-byte copy of its ILT; XOR collapses
        // that duplication to all zero before compression. cmdUnpack XORs it back afterward.
        std::vector<ThunkRange> thunkRanges;

        findImportThunkRanges(input.data(), input.size(), thunkRanges);
        xorThunkRanges(input.data(), input.size(), thunkRanges);

        const size_t capacity = input.size() + input.size() / 2 + 4096;
        std::vector<uint8_t> compressed(capacity);
        uint32_t compressedLen[kNumStreams];
        uint32_t decompressedLen[kNumStreams];
        ProgressState encodeState{"compressing", quiet};
        const size_t compressedSize = compress(
            input, hunks, compressed, compressedLen, decompressedLen, &printProgress, &encodeState);

        finishProgress(encodeState);

        if (compressedSize == 0 && !input.empty()) {
            printf("fenris: compression overflowed output buffer\n");
            return kExitError;
        }

        ArchiveHeader header{kArchiveMagic, static_cast<uint64_t>(input.size()), static_cast<uint32_t>(hunks.size()), {}, {}};

        memcpy(header.compressedLen, compressedLen, sizeof(compressedLen));
        memcpy(header.decompressedLen, decompressedLen, sizeof(decompressedLen));

        // The whole ArchiveHeader is patched directly into the stub template (where
        // kPackedHeaderSentinel's pattern lives) instead of being stored in the appended
        // container.
        // stage2.cpp/stage2noreloc.cpp read g_packedHeader, not a container prefix.
        {
            const ArchiveHeader sentinel = kPackedHeaderSentinel;

            // Lives in ".s2", not ".text". This patch must run BEFORE stripAndCaptureS2, so
            // the patched bytes are what gets compressed into Stage 1's S2cBlob.
            const PatchResult patchResult = patchSectionBytes(
                stub,
                kS2SectionName,
                reinterpret_cast<const uint8_t*>(&sentinel),
                reinterpret_cast<const uint8_t*>(&header),
                sizeof(header));

            if (patchResult != PatchResult::kOk) {
                const char* reason = patchResult == PatchResult::kPatternNotUnique ? "sentinel not unique in .s2"
                    : patchResult == PatchResult::kPatternNotFound                 ? "sentinel not found in .s2"
                                                                                   : ".s2 section not found in stub template";

                printf("fenris: internal error patching stub template (%s)\n", reason);
                return kExitError;
            }
        }

        // no header prefix; just the hunk table then the compressed streams.
        // cmdUnpack recovers the header from the patched stub image (recoverPatchedHeader).
        const size_t hunkTableBytes = hunks.size() * sizeof(Hunk);
        std::vector<uint8_t> container(hunkTableBytes + compressedSize);
        uint8_t* writePtr = container.data();

        memcpy(writePtr, hunks.data(), hunkTableBytes);
        writePtr += hunkTableBytes;
        memcpy(writePtr, compressed.data(), compressedSize);

        // Must happen BEFORE .fdat is appended below, so .fdat stays the file's LAST section.
        // realStubEntry's "read my own last section" logic expects that.
        std::vector<uint8_t> withCapture;
        if (!stripAndCaptureS2(stub, 1 + (hasRsrc ? 1 : 0), withCapture, hasRsrc ? IMAGE_DIRECTORY_ENTRY_RESOURCE + 1 : 2)) {
            return kExitError;
        }

        // Appended AFTER stripAndCaptureS2's own .text truncation (never before - see its
        // comment), but still ahead of .fdat, so .fdat stays the last section as required above.
        std::vector<uint8_t> withResource;
        if (hasRsrc) {
            if (!appendResourceSection(withCapture, rsrcBytes, rsrc.rva, withResource)) {
                return kExitError;
            }

            withCapture = std::move(withResource);
        }

        std::vector<uint8_t> packed;
        if (!appendPeSection(
                withCapture.data(),
                withCapture.size(),
                kPayloadSectionName,
                IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ,
                container.data(),
                container.size(),
                packed)) {
            printf("fenris: no room in stub template for the payload section\n");
            return kExitError;
        }

        // final opportunistic reclaim; no more sections will ever be appended
        std::vector<uint8_t> finalPacked;

        if (compactPeHeaders(packed.data(), packed.size(), 0, finalPacked)) {
            packed = std::move(finalPacked);
        }

        if (outPacked) {
            *outPacked = std::move(packed);
            return kExitOk;
        }

        if (!writeWholeFile(outPath, packed.data(), packed.size())) {
            printf("fenris: cannot write '%s'\n", outPath);
            return kExitError;
        }

        const double ratio = input.empty() ? 0.0 : 100.0 * static_cast<double>(container.size()) / static_cast<double>(input.size());

        printf("%s -> %s: %zu -> %zu bytes packed (payload %zu -> %zu bytes, %.1f%%)\n", inPath, outPath, input.size(), packed.size(), input.size(),
               container.size(), ratio);

        return kExitOk;
    }

    // --no-reloc mode: picks the packed exe's own ImageBase so the original program's sections
    // land at their exact original virtual addresses once the OS loader maps it.
    // No VirtualAlloc, no relocation-apply loop, no section-copy pass (decompressNoReloc decodes
    // each hunk straight to its final VA inside ".orig").
    // Loses ASLR; rejects payloads with exports or TLS.
    int cmdPackNoReloc(const char* inPath, const char* outPath, bool quiet, std::vector<uint8_t>* outPacked = nullptr) {
        char stubPath[MAX_PATH];
        const char* stubName = "fenris-stub-noreloc.exe";

        if (!findStubTemplatePath(stubPath, stubName)) {
            printf("fenris: cannot locate %s next to this executable\n", stubName);
            return kExitError;
        }

        std::vector<uint8_t> stub;
        if (!readWholeFile(stubPath, stub) || !isPe64(stub.data(), stub.size())) {
            printf("fenris: cannot read stub template '%s'\n", stubPath);
            return kExitError;
        }

        std::vector<uint8_t> input;
        if (!readWholeFile(inPath, input)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        if (!isPe64(input.data(), input.size())) {
            printf("fenris: '%s' is not a valid PE64 (x64) executable\n", inPath);
            return kExitError;
        }

        // See cmdPack's identical block for why: carried uncompressed as a separate section on
        // the packed exe itself, not through the main stream.
        ResourceSectionInfo rsrc{};
        const bool hasRsrc = findResourceSection(input, rsrc);
        std::vector<uint8_t> rsrcBytes;

        if (hasResourceSection(input.data(), input.size()) && !hasRsrc) {
            printf("fenris: '%s' has a resource section fenris can't locate by RVA -- refusing to pack\n", inPath);
            return kExitError;
        }

        if (hasRsrc) {
            printf(
                "fenris: '%s' has %u bytes of resources (icons/version info/manifest/...) -- carried uncompressed, not compressed\n",
                inPath, rsrc.byteCount);
            rsrcBytes.assign(input.begin() + rsrc.rawOffset, input.begin() + rsrc.rawOffset + rsrc.byteCount);
            memset(input.data() + rsrc.rawOffset, 0, rsrc.rawSizeOnDisk);
        }

        const NoRelocRejectReason reject = checkNoRelocEligible(input.data(), input.size());

        if (reject != NoRelocRejectReason::kNone) {
            const char* why = reject == NoRelocRejectReason::kHasExports ? "has an export table (not supported by --no-reloc)"
                : reject == NoRelocRejectReason::kHasTls                 ? "has a TLS directory (not supported by --no-reloc)"
                                                                         : "is not eligible for --no-reloc";

            printf("fenris: '%s' %s\n", inPath, why);
            return kExitError;
        }

        // needed below to place and size the .orig placeholder
        const auto* inDos = reinterpret_cast<const IMAGE_DOS_HEADER*>(input.data());
        const auto* inNt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(input.data() + inDos->e_lfanew);
        const uint64_t originalImageBase = inNt->OptionalHeader.ImageBase;
        const uint32_t originalSizeOfImage = inNt->OptionalHeader.SizeOfImage;

        std::vector<Hunk> hunks;
        if (!findHunkOffsets(input.data(), input.size(), hunks)) {
            hunks = {{0, 0, 0}};
        }

        std::vector<ThunkRange> thunkRanges;

        findImportThunkRanges(input.data(), input.size(), thunkRanges);
        xorThunkRanges(input.data(), input.size(), thunkRanges);

        const std::vector<uint8_t>& payloadSrc = input;
        const size_t capacity = payloadSrc.size() + payloadSrc.size() / 2 + kSafetyMargin;
        std::vector<uint8_t> compressed(capacity);
        uint32_t compressedLen[kNumStreams];
        uint32_t decompressedLen[kNumStreams];
        ProgressState encodeState{"compressing", quiet};
        const size_t compressedSize = compress(
            payloadSrc, hunks, compressed, compressedLen, decompressedLen, &printProgress, &encodeState);

        finishProgress(encodeState);

        if (compressedSize == 0 && !payloadSrc.empty()) {
            printf("fenris: compression overflowed output buffer\n");
            return kExitError;
        }

        ArchiveHeader header{kArchiveMagic, static_cast<uint64_t>(payloadSrc.size()), static_cast<uint32_t>(hunks.size()), {}, {}};

        memcpy(header.compressedLen, compressedLen, sizeof(compressedLen));
        memcpy(header.decompressedLen, decompressedLen, sizeof(decompressedLen));

        // Must run before stripAndCaptureS2 compresses .s2.
        {
            const ArchiveHeader sentinel = kPackedHeaderSentinel;
            const PatchResult patchResult = patchSectionBytes(
                stub,
                kS2SectionName,
                reinterpret_cast<const uint8_t*>(&sentinel),
                reinterpret_cast<const uint8_t*>(&header),
                sizeof(header));

            if (patchResult != PatchResult::kOk) {
                printf("fenris: internal error patching stub template (sentinel not found/unique in .s2)\n");
                return kExitError;
            }
        }

        // Reserves room for the TWO sections appended below (.fdat and .orig), plus a 3rd
        // for resources (if any). Must run BEFORE the container is sized: where the import
        // descriptors/names go depends on the free room left.
        std::vector<uint8_t> withCapture;
        if (!stripAndCaptureS2(stub, 2 + (hasRsrc ? 1 : 0), withCapture, hasRsrc ? IMAGE_DIRECTORY_ENTRY_RESOURCE + 1 : 2)) {
            return kExitError;
        }

        // Appended AFTER stripAndCaptureS2's own .text truncation (never before)
        // but still ahead of .fdat/.orig, preserving "those two are the last two".
        std::vector<uint8_t> withResource;
        if (hasRsrc) {
            if (!appendResourceSection(withCapture, rsrcBytes, rsrc.rva, withResource)) {
                return kExitError;
            }

            withCapture = std::move(withResource);
        }

        // container = [IAT][hunk table][compressed streams] (+ import metadata, if neither .text's
        // padding nor the header block has room: costs kLoaderImportMetaBytes of .fdat then)
        ImportMetaPlacement freeMeta;
        const bool metaInContainer = !findFreeImportMeta(withCapture, freeMeta);
        const size_t hunkTableBytes = hunks.size() * sizeof(Hunk);
        const size_t containerTail = metaInContainer ? kLoaderImportMetaBytes : 0;
        std::vector<uint8_t> container(kIatBytes + hunkTableBytes + compressedSize + containerTail);

        if (hunkTableBytes) {
            memcpy(container.data() + kIatBytes, hunks.data(), hunkTableBytes);
        }

        memcpy(container.data() + kIatBytes + hunkTableBytes, compressed.data(), compressedSize);

        std::vector<uint8_t> withPayload;
        if (!appendPeSection(
                withCapture.data(),
                withCapture.size(),
                kPayloadSectionName,
                IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ,
                container.data(),
                container.size(),
                withPayload)) {
            printf("fenris: no room in stub template for the payload section\n");
            return kExitError;
        }

        constexpr uint32_t k64K = 0x10000u;
        const auto* wpDos = reinterpret_cast<const IMAGE_DOS_HEADER*>(withPayload.data());
        const auto* wpNt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(withPayload.data() + wpDos->e_lfanew);
        const uint32_t secAlign = wpNt->OptionalHeader.SectionAlignment;

        // .orig starts immediately after .fdat, contiguous (a gap between sections is rejected by
        // the loader as "not a valid application") without padding .fdat.VirtualSize, so
        // recoverPatchedHeader's exact container-size check still holds.
        const IMAGE_SECTION_HEADER* lastSec = &IMAGE_FIRST_SECTION(wpNt)[wpNt->FileHeader.NumberOfSections - 1];
        const uint32_t origVA = (lastSec->VirtualAddress + lastSec->Misc.VirtualSize + (secAlign - 1)) & ~(secAlign - 1);

        // packed exe's ImageBase = originalImageBase - reserveBelow, with reserveBelow 64K-aligned
        // and >= origVA, so originalImageBase falls inside .orig at RVA reserveBelow.
        const uint32_t reserveBelow = (origVA + (k64K - 1)) & ~(k64K - 1);

        // .orig, from the bottom: [wasted slack][final image][extra][scratch].
        // All BSS, so oversizing is free; upper-bound the stream/extra region and add a page of slack.
        const uint32_t imageRegion = (originalSizeOfImage + (secAlign - 1)) & ~(secAlign - 1);
        uint64_t decompressedTotal = static_cast<uint64_t>(input.size());  // codeBytes upper bound

        for (int i = 0; i < kNumStreams; i++) {
            decompressedTotal += decompressedLen[i];
        }

        const uint32_t extraRegion = (static_cast<uint32_t>(decompressedTotal) + (secAlign - 1)) & ~(secAlign - 1);
        const uint32_t scratchRegion = (static_cast<uint32_t>(scratchBytes()) + (secAlign - 1)) & ~(secAlign - 1);
        const uint32_t origVirtualSize = (reserveBelow - origVA) + imageRegion + extraRegion + scratchRegion + secAlign;

        constexpr char kOrigSectionName[8] = {'.', 'o', 'r', 'i', 'g', '\0', '\0', '\0'};
        std::vector<uint8_t> withOrig;

        if (!appendBssSection(
                withPayload.data(),
                withPayload.size(),
                kOrigSectionName,
                IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_UNINITIALIZED_DATA,
                origVA,
                origVirtualSize,
                withOrig)) {
            printf("fenris: could not append the --no-reloc placeholder section\n");
            return kExitError;
        }

        std::vector<uint8_t> finalPacked;
        std::vector<uint8_t> packed = compactPeHeaders(withOrig.data(), withOrig.size(), 0, finalPacked) ? std::move(finalPacked) : std::move(withOrig);

        // Clear DYNAMIC_BASE (+ HIGH_ENTROPY_VA, meaningless without it): this file must not be relocated or the
        // address arithmetic above breaks. Safe, since the stub is fully position-independent (zero base relocations).
        const auto* pkDos = reinterpret_cast<const IMAGE_DOS_HEADER*>(packed.data());
        auto* pkNt = reinterpret_cast<IMAGE_NT_HEADERS64*>(packed.data() + pkDos->e_lfanew);

        pkNt->OptionalHeader.ImageBase = originalImageBase - reserveBelow;
        pkNt->OptionalHeader.DllCharacteristics &= ~static_cast<WORD>(IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE | IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA);

        if (!writeLoaderImportTable(packed, metaInContainer)) {
            printf("fenris: internal error building the packed image's import table\n");
            return kExitError;
        }

        if (outPacked) {
            *outPacked = std::move(packed);
            return kExitOk;
        }

        if (!writeWholeFile(outPath, packed.data(), packed.size())) {
            printf("fenris: cannot write '%s'\n", outPath);
            return kExitError;
        }

        const double ratio = input.empty() ? 0.0 : 100.0 * static_cast<double>(container.size()) / static_cast<double>(input.size());

        printf("%s -> %s: %zu -> %zu bytes packed (payload %zu -> %zu bytes, %.1f%%)\n", inPath, outPath, input.size(), packed.size(), input.size(),
               container.size(), ratio);

        return kExitOk;
    }

    enum class RelocMode {
        kAuto,          // no-reloc stub if the input is eligible, else the general stub
        kForceGeneral,  // --reloc
        kForceNoReloc,  // --no-reloc
    };

    // Default pack entry: auto-selects the address-preserving no-reloc stub for eligible inputs
    // (PE64, no exports/TLS), else the general ASLR-preserving stub. `--reloc`/`--no-reloc` force
    // it. Resources don't affect eligibility either way; cmdPack/cmdPackNoReloc handle them.
    int cmdPackAuto(const char* inPath, const char* outPath, bool quiet, RelocMode mode) {
        std::vector<uint8_t> probe;
        if (!readWholeFile(inPath, probe)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        if (!isPe64(probe.data(), probe.size())) {
            printf("fenris: '%s' is not a valid PE64 (x64) executable\n", inPath);
            return kExitError;
        }

        const bool eligible = checkNoRelocEligible(probe.data(), probe.size()) == NoRelocRejectReason::kNone;
        const bool noReloc = (mode == RelocMode::kForceNoReloc) || (mode == RelocMode::kAuto && eligible);

        std::vector<uint8_t> chosen;
        const int rc = noReloc ? cmdPackNoReloc(inPath, outPath, quiet, &chosen) : cmdPack(inPath, outPath, quiet, &chosen);

        if (rc != kExitOk || chosen.empty()) {
            return kExitError;
        }

        if (!writeWholeFile(outPath, chosen.data(), chosen.size())) {
            printf("fenris: cannot write '%s'\n", outPath);
            return kExitError;
        }

        // Keep this format stable: "<orig> -> <packed> bytes packed" (tokens 4 & 6) is meant to be
        // machine-parseable by scripts wrapping `fenris pack`.
        printf("%s -> %s: %zu -> %zu bytes packed [%s stub]\n", inPath, outPath, probe.size(), chosen.size(), noReloc ? "no-reloc" : "general");

        return kExitOk;
    }

    int cmdUnpack(const char* inPath, const char* outPath, bool quiet) {
        std::vector<uint8_t> packed;
        if (!readWholeFile(inPath, packed)) {
            printf("fenris: cannot read '%s'\n", inPath);
            return kExitError;
        }

        // The header is patched into the stub image, in ".s2" (on disk only compressed, in S2cBlob).
        // Reconstruct Stage 2 first and scan that. A --no-reloc container opens with the synthesised
        // IAT; recoverPatchedHeader's size check tells the two layouts apart.
        std::vector<uint8_t> stage2;
        ArchiveHeader header;
        bool loaderImports = false;

        if (!decompressStage2(packed.data(), packed.size(), stage2)) {
            printf("fenris: '%s' has no recoverable header (corrupt, or not a fenris-packed exe)\n", inPath);
            return kExitError;
        }

        if (!recoverPatchedHeader(
                packed.data(),
                packed.size(),
                stage2.data(),
                stage2.size(),
                kPayloadSectionName,
                header,
                &loaderImports)) {
            printf("fenris: '%s' has no recoverable header (corrupt, or not a fenris-packed exe)\n", inPath);
            return kExitError;
        }

        size_t containerSize;
        const uint8_t* container = findPeSection(packed.data(), packed.size(), kPayloadSectionName, containerSize);

        if (!container) {
            printf("fenris: '%s' has no valid payload section\n", inPath);
            return kExitError;
        }

        if (loaderImports) {
            container += kIatBytes;
            containerSize -= kIatBytes;
        }

        const size_t hunkTableBytes = static_cast<size_t>(header.numHunks) * sizeof(Hunk);

        if (containerSize < hunkTableBytes) {
            printf("fenris: '%s' is truncated\n", inPath);
            return kExitError;
        }

        std::vector<Hunk> hunks(header.numHunks);

        if (hunkTableBytes > 0) {
            memcpy(hunks.data(), container, hunkTableBytes);
        }

        const uint8_t* payload = container + hunkTableBytes;
        const size_t payloadSize = containerSize - hunkTableBytes;
        std::vector<uint8_t> output(static_cast<size_t>(header.originalSize));
        ProgressState decodeState{"decompressing", quiet};

        decompress(
            std::span(payload, payloadSize),
            header.compressedLen,
            header.decompressedLen,
            hunks,
            output,
            &printProgress,
            &decodeState);
        finishProgress(decodeState);

        // Undo cmdPack/cmdPackNoReloc's resource handling: output's own header still describes
        // its original .rsrc section (only its CONTENT was zeroed before compression), so
        // findResourceSection recovers where to splice back to. The real bytes ride along in
        // the packed file's own ".frsrc" section (located the same way, since cmdPack pointed
        // its own resource directory there), rebased to ITS rva at pack time; reverse that.
        ResourceSectionInfo packedRsrc{};
        ResourceSectionInfo originalRsrc{};

        if (findResourceSection(packed, packedRsrc) && findResourceSection(output, originalRsrc)
            && packedRsrc.byteCount == originalRsrc.byteCount) {
            std::vector<uint8_t> rebased(
                packed.data() + packedRsrc.rawOffset, packed.data() + packedRsrc.rawOffset + packedRsrc.byteCount);

            rebaseResourceDirectory(
                rebased.data(),
                rebased.size(),
                0,
                static_cast<int64_t>(originalRsrc.rva) - static_cast<int64_t>(packedRsrc.rva));

            memcpy(output.data() + originalRsrc.rawOffset, rebased.data(), rebased.size());
        }

        // Undo cmdPack's IAT/ILT decorrelation: find the same ranges again and XOR back. Only
        // needed for this CLI round-trip guarantee.
        // The stub's own peLoadAndRun never does this, since it overwrites the IAT before ever
        // reading it.
        std::vector<ThunkRange> thunkRanges;

        findImportThunkRanges(output.data(), output.size(), thunkRanges);
        xorThunkRanges(output.data(), output.size(), thunkRanges);

        if (!writeWholeFile(outPath, output.data(), output.size())) {
            printf("fenris: cannot write '%s'\n", outPath);
            return kExitError;
        }

        printf("%s -> %s: %zu bytes\n", inPath, outPath, output.size());

        return kExitOk;
    }

    void printBanner() {
        printf("  ███████╗███████╗███╗   ██╗██████╗ ██╗███████╗\n");
        printf("  ██╔════╝██╔════╝████╗  ██║██╔══██╗██║██╔════╝\n");
        printf("  █████╗  █████╗  ██╔██╗ ██║██████╔╝██║███████╗\n");
        printf("  ██╔══╝  ██╔══╝  ██║╚██╗██║██╔══██╗██║╚════██║\n");
        printf("  ██║     ███████╗██║ ╚████║██║  ██║██║███████║\n");
        printf("  ╚═╝     ╚══════╝╚═╝  ╚═══╝╚═╝  ╚═╝╚═╝╚══════╝\n");
        printf("\n              x64 EXECUTABLE PACKER\n\n");
    }

    void printUsage() {
        printf("usage:\n");
        printf("  fenris compress|-c <in> <out> [--quiet]\n");
        printf("  fenris decompress|-d <in> <out> [--quiet]\n");
        printf("  fenris test|-t <in> [--quiet]\n");
        printf("  fenris dump <in> [--quiet]\n");
        printf("  fenris stub-overhead\n");
        printf("  fenris pack|-p <in.exe> <out.exe> [--quiet] [--reloc | --no-reloc]\n");
        printf("  fenris unpack|-u <packed.exe> <out.exe> [--quiet]\n");
        printf(
            "\npack auto-uses the smaller address-preserving (no-reloc) stub for eligible inputs\n"
            "  (no exports/TLS/.rsrc); such packed exes lose ASLR. --reloc forces the general\n"
            "  ASLR-preserving stub; --no-reloc forces no-reloc (errors if the input is ineligible).\n");
        printf(
            "\n--quiet suppresses the progress indicator (result line still "
            "prints).\n");
    }
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);

    std::vector<const char*> args;

    bool quiet = false;
    bool noReloc = false;
    bool forceReloc = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "--no-reloc") == 0) {
            noReloc = true;
        } else if (strcmp(argv[i], "--reloc") == 0) {
            forceReloc = true;
        } else {
            args.push_back(argv[i]);
        }
    }

    if (!quiet) {
        printBanner();
    }

    if (args.empty()) {
        printUsage();
        return kExitError;
    }

    const char* cmd = args[0];

    struct CommandAlias {
        const char* short_;
        const char* full;
    };
    static constexpr CommandAlias kCommandAliases[] = {
        {"-c", "compress"}, {"-d", "decompress"}, {"-t", "test"}, {"-p", "pack"}, {"-u", "unpack"},
    };

    for (const auto& alias : kCommandAliases) {
        if (strcmp(cmd, alias.short_) == 0) {
            cmd = alias.full;
            break;
        }
    }

    if (strcmp(cmd, "compress") == 0 && args.size() == 3) {
        return cmdCompress(args[1], args[2], quiet);
    }

    if (strcmp(cmd, "decompress") == 0 && args.size() == 3) {
        return cmdDecompress(args[1], args[2], quiet);
    }

    if (strcmp(cmd, "test") == 0 && args.size() == 2) {
        return cmdTest(args[1], quiet);
    }

    if (strcmp(cmd, "dump") == 0 && args.size() == 2) {
        return cmdDump(args[1], quiet);
    }

    if (strcmp(cmd, "stub-overhead") == 0 && (args.size() == 1 || args.size() == 2)) {
        return args.size() == 2 ? cmdStubOverhead(args[1]) : cmdStubOverhead();
    }

    if (strcmp(cmd, "pack") == 0 && args.size() == 3) {
        const RelocMode mode = noReloc ? RelocMode::kForceNoReloc : forceReloc ? RelocMode::kForceGeneral : RelocMode::kAuto;

        return cmdPackAuto(args[1], args[2], quiet, mode);
    }

    if (strcmp(cmd, "unpack") == 0 && args.size() == 3) {
        return cmdUnpack(args[1], args[2], quiet);
    }

    printUsage();

    return kExitError;
}
