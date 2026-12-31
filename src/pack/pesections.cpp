/*
 * pesections.cpp - the guts of pesections.h.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "pesections.h"
#include <Windows.h>
#include <algorithm>
#include <cstring>
#include "lzdecoder.h"

namespace {
    const IMAGE_NT_HEADERS64* validatedNtHeaders(const uint8_t* data, size_t size) {
        if (size < sizeof(IMAGE_DOS_HEADER)) {
            return nullptr;
        }

        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);

        if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
            return nullptr;
        }

        if (dos->e_lfanew < 0 || static_cast<uint64_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > size) {
            return nullptr;
        }

        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(data + dos->e_lfanew);

        if (nt->Signature != IMAGE_NT_SIGNATURE) {
            return nullptr;
        }

        if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) {
            return nullptr;
        }

        if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            return nullptr;
        }

        return nt;
    }

    constexpr uint32_t alignUp(uint32_t val, uint32_t align) {
        return (val + align - 1u) & ~(align - 1u);
    }
}

bool isPe64(const uint8_t* data, size_t size) {
    return validatedNtHeaders(data, size) != nullptr;
}

bool hasResourceSection(const uint8_t* data, size_t size) {
    const IMAGE_NT_HEADERS64* nt = validatedNtHeaders(data, size);

    if (!nt) {
        return false;
    }

    if (nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_RESOURCE) {
        return false;
    }

    return nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE].Size != 0;
}

bool findHunkOffsets(const uint8_t* data, size_t size, std::vector<Hunk>& out) {
    const IMAGE_NT_HEADERS64* nt = validatedNtHeaders(data, size);

    if (!nt) {
        return false;
    }

    const uint8_t* sectionBase = reinterpret_cast<const uint8_t*>(&nt->OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader;
    const size_t numSections = nt->FileHeader.NumberOfSections;

    if (static_cast<size_t>(sectionBase - data) + numSections * sizeof(IMAGE_SECTION_HEADER) > size) {
        return false;
    }

    std::vector<Hunk> hunks;

    hunks.push_back({0, 0, 0});

    const auto* sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(sectionBase);

    for (size_t i = 0; i < numSections; i++) {
        const uint64_t rawOffset = sections[i].PointerToRawData;
        const uint64_t rawSize = sections[i].SizeOfRawData;

        if (rawSize == 0 || rawOffset == 0 || rawOffset >= size) {
            continue;
        }

        const bool isCode = (sections[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;        
        hunks.push_back({static_cast<uint32_t>(rawOffset), sections[i].VirtualAddress, isCode ? 1u : 0u});
    }

    std::sort(hunks.begin(), hunks.end(), [](const Hunk& a, const Hunk& b) { return a.offset < b.offset; });
    hunks.erase(std::unique(hunks.begin(), hunks.end(), [](const Hunk& a, const Hunk& b) { return a.offset == b.offset; }), hunks.end());
    out = std::move(hunks);

    return true;
}

bool appendPeSection(
    const uint8_t* peData,
    size_t peSize,
    const char secName[8],
    uint32_t characteristics,
    const uint8_t* payload,
    size_t payloadSize,
    std::vector<uint8_t>& out) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(peData);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(peData + dos->e_lfanew);

    const WORD nSec = nt->FileHeader.NumberOfSections;
    const DWORD secAlign = nt->OptionalHeader.SectionAlignment;
    const DWORD fileAlign = nt->OptionalHeader.FileAlignment;

    const uint8_t* sectionBase = reinterpret_cast<const uint8_t*>(&nt->OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader;
    const size_t secTableOff = static_cast<size_t>(sectionBase - peData);

    if (secTableOff + static_cast<size_t>(nSec + 1) * sizeof(IMAGE_SECTION_HEADER) > nt->OptionalHeader.SizeOfHeaders) {
        return false;
    }

    const auto* sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(sectionBase);
    const IMAGE_SECTION_HEADER& last = sections[nSec - 1];
    const DWORD nextVA = alignUp(last.VirtualAddress + last.Misc.VirtualSize, secAlign);

    // True end-of-file, not just the last header: a BSS section has SizeOfRawData == 0.
    DWORD nextFileOff = alignUp(nt->OptionalHeader.SizeOfHeaders, fileAlign);

    for (WORD i = 0; i < nSec; i++) {
        if (sections[i].SizeOfRawData > 0) {
            const DWORD end = sections[i].PointerToRawData + sections[i].SizeOfRawData;

            if (end > nextFileOff) {
                nextFileOff = end;
            }
        }
    }

    const DWORD rawSize = alignUp(static_cast<DWORD>(payloadSize), fileAlign);
    const size_t outSize = static_cast<size_t>(nextFileOff) + rawSize;

    // Copy the original image, then the new section's payload right after it.
    out.assign(outSize, 0);
    std::copy(peData, peData + std::min(peSize, static_cast<size_t>(nextFileOff)), out.begin());
    std::copy(payload, payload + payloadSize, out.begin() + nextFileOff);

    // Append its section header and patch the counts that changed.
    auto* outNt = reinterpret_cast<IMAGE_NT_HEADERS64*>(out.data() + dos->e_lfanew);
    auto* outSections = reinterpret_cast<IMAGE_SECTION_HEADER*>(out.data() + secTableOff);
    IMAGE_SECTION_HEADER& newSec = outSections[nSec];

    memset(&newSec, 0, sizeof(newSec));
    memcpy(newSec.Name, secName, 8);
    newSec.Misc.VirtualSize = static_cast<DWORD>(payloadSize);
    newSec.VirtualAddress = nextVA;
    newSec.SizeOfRawData = rawSize;
    newSec.PointerToRawData = nextFileOff;
    newSec.Characteristics = characteristics;

    outNt->FileHeader.NumberOfSections = static_cast<WORD>(nSec + 1);
    outNt->OptionalHeader.SizeOfImage = alignUp(nextVA + static_cast<DWORD>(payloadSize), secAlign);

    return true;
}

bool appendBssSection(
    const uint8_t* peData,
    size_t peSize,
    const char secName[8],
    uint32_t characteristics,
    uint32_t virtualAddress,
    uint32_t virtualSize,
    std::vector<uint8_t>& out) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(peData);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(peData + dos->e_lfanew);

    const WORD nSec = nt->FileHeader.NumberOfSections;
    const DWORD secAlign = nt->OptionalHeader.SectionAlignment;

    const uint8_t* sectionBase = reinterpret_cast<const uint8_t*>(&nt->OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader;
    const size_t secTableOff = static_cast<size_t>(sectionBase - peData);

    if (secTableOff + static_cast<size_t>(nSec + 1) * sizeof(IMAGE_SECTION_HEADER) > nt->OptionalHeader.SizeOfHeaders) {
        return false;
    }

    const auto* sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(sectionBase);
    const IMAGE_SECTION_HEADER& last = sections[nSec - 1];

    if (virtualAddress < alignUp(last.VirtualAddress + last.Misc.VirtualSize, secAlign) || (virtualAddress % secAlign) != 0) {
        return false;
    }

    out.assign(peData, peData + peSize);

    auto* outNt = reinterpret_cast<IMAGE_NT_HEADERS64*>(out.data() + dos->e_lfanew);
    auto* outSections = reinterpret_cast<IMAGE_SECTION_HEADER*>(out.data() + secTableOff);
    IMAGE_SECTION_HEADER& newSec = outSections[nSec];

    memset(&newSec, 0, sizeof(newSec));
    memcpy(newSec.Name, secName, 8);

    newSec.Misc.VirtualSize = virtualSize;
    newSec.VirtualAddress = virtualAddress;
    newSec.SizeOfRawData = 0;
    // PointerToRawData = 0 here makes the OS loader reject the image (empirically); past EOF works.
    newSec.PointerToRawData = static_cast<DWORD>(peSize);
    newSec.Characteristics = characteristics;

    outNt->FileHeader.NumberOfSections = static_cast<WORD>(nSec + 1);
    outNt->OptionalHeader.SizeOfImage = alignUp(virtualAddress + virtualSize, secAlign);

    return true;
}

NoRelocRejectReason checkNoRelocEligible(const uint8_t* data, size_t size) {
    const IMAGE_NT_HEADERS64* nt = validatedNtHeaders(data, size);

    if (!nt) {
        return NoRelocRejectReason::kNotPe64;
    }

    const IMAGE_OPTIONAL_HEADER64& opt = nt->OptionalHeader;

    if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_EXPORT && opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size) {
        return NoRelocRejectReason::kHasExports;
    }

    if (opt.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_TLS && opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].Size) {
        return NoRelocRejectReason::kHasTls;
    }

    return NoRelocRejectReason::kNone;
}

bool compactPeHeaders(const uint8_t* pe, size_t peSize, uint32_t extraSections, std::vector<uint8_t>& out, uint32_t minDataDirs) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(pe);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(pe + dos->e_lfanew);
    const IMAGE_FILE_HEADER& fh = nt->FileHeader;

    const DWORD fileAlign = nt->OptionalHeader.FileAlignment;
    const DWORD oldHdrSize = nt->OptionalHeader.SizeOfHeaders;
    const DWORD dirBytes = static_cast<DWORD>(sizeof(IMAGE_DATA_DIRECTORY));
    const DWORD oldNumDirs = nt->OptionalHeader.NumberOfRvaAndSizes;
    const DWORD kMinNumDirs = minDataDirs;

    DWORD numDirs = oldNumDirs;

    while (numDirs > kMinNumDirs && nt->OptionalHeader.DataDirectory[numDirs - 1].VirtualAddress == 0
           && nt->OptionalHeader.DataDirectory[numDirs - 1].Size == 0) {
        numDirs--;
    }

    const DWORD optHdrSize = fh.SizeOfOptionalHeader - (oldNumDirs - numDirs) * dirBytes;
    const DWORD peHdrSize = 4u + static_cast<DWORD>(sizeof(IMAGE_FILE_HEADER)) + optHdrSize + static_cast<DWORD>(fh.NumberOfSections) * static_cast<DWORD>(sizeof(IMAGE_SECTION_HEADER));
    const DWORD reservedHdrSize = peHdrSize + static_cast<DWORD>(extraSections) * static_cast<DWORD>(sizeof(IMAGE_SECTION_HEADER));
    const DWORD newHdrContent = static_cast<DWORD>(sizeof(IMAGE_DOS_HEADER)) + reservedHdrSize;
    const DWORD newHdrSize = alignUp(newHdrContent, fileAlign);

    if (newHdrSize > oldHdrSize) {
        return false;
    }

    const DWORD shift = oldHdrSize - newHdrSize;

    // Write the shrunk DOS header, then the NT header prefix and section table right after it.
    out.assign(peSize - shift, 0);
    memcpy(out.data(), pe, sizeof(IMAGE_DOS_HEADER));
    reinterpret_cast<IMAGE_DOS_HEADER*>(out.data())->e_lfanew = static_cast<LONG>(sizeof(IMAGE_DOS_HEADER));

    const DWORD ntPrefix = 4u + static_cast<DWORD>(sizeof(IMAGE_FILE_HEADER)) + optHdrSize;

    memcpy(out.data() + sizeof(IMAGE_DOS_HEADER), reinterpret_cast<const uint8_t*>(nt), ntPrefix);
    memcpy(out.data() + sizeof(IMAGE_DOS_HEADER) + ntPrefix, reinterpret_cast<const uint8_t*>(nt) + 4u + 
        sizeof(IMAGE_FILE_HEADER) + fh.SizeOfOptionalHeader, static_cast<size_t>(fh.NumberOfSections) * sizeof(IMAGE_SECTION_HEADER));

    // Patch the fields that changed size or value.
    auto* outNt = reinterpret_cast<IMAGE_NT_HEADERS64*>(out.data() + sizeof(IMAGE_DOS_HEADER));

    outNt->FileHeader.SizeOfOptionalHeader = static_cast<WORD>(optHdrSize);
    outNt->OptionalHeader.NumberOfRvaAndSizes = numDirs;
    outNt->OptionalHeader.SizeOfHeaders = newHdrSize;
    outNt->OptionalHeader.CheckSum = 0;

    // Every section's file offset shifts by the same amount the header shrank by.
    auto* secs = reinterpret_cast<IMAGE_SECTION_HEADER*>(reinterpret_cast<uint8_t*>(outNt) + ntPrefix);

    for (WORD i = 0; i < fh.NumberOfSections; i++) {
        if (secs[i].PointerToRawData) {
            secs[i].PointerToRawData -= shift;
        }
    }

    // Everything after the headers is unchanged, just moved up to meet the new header size.
    memcpy(out.data() + newHdrSize, pe + oldHdrSize, peSize - oldHdrSize);

    return true;
}

const uint8_t* findPeSection(const uint8_t* data, size_t fileSize, const char name[8], size_t& sizeOut) {
    if (fileSize < sizeof(IMAGE_DOS_HEADER)) {
        return nullptr;
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);

    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return nullptr;
    }

    const size_t ntOff = static_cast<size_t>(dos->e_lfanew);

    if (ntOff + 4 + sizeof(IMAGE_FILE_HEADER) > fileSize) {
        return nullptr;
    }

    const auto* fh = reinterpret_cast<const IMAGE_FILE_HEADER*>(data + ntOff + 4);
    const size_t secOff = ntOff + 4 + sizeof(IMAGE_FILE_HEADER) + fh->SizeOfOptionalHeader;
    const size_t nSec = fh->NumberOfSections;

    if (secOff + nSec * sizeof(IMAGE_SECTION_HEADER) > fileSize) {
        return nullptr;
    }

    const auto* hdr = reinterpret_cast<const IMAGE_SECTION_HEADER*>(data + secOff);

    for (size_t i = 0; i < nSec; i++) {
        // memcmp required: section names aren't null-terminated when a full 8 chars long.
        if (memcmp(hdr[i].Name, name, 8) == 0) {
            const size_t off = hdr[i].PointerToRawData;
            const size_t sz = hdr[i].SizeOfRawData;

            if (off + sz > fileSize) {
                return nullptr;
            }

            sizeOut = sz;

            return data + off;
        }
    }

    return nullptr;
}

PatchResult patchSectionBytes(std::vector<uint8_t>& peImage, const char sectionName[8], const uint8_t* pattern, const uint8_t* replacement, size_t patternLen) {
    const IMAGE_NT_HEADERS64* nt = validatedNtHeaders(peImage.data(), peImage.size());

    if (!nt) {
        return PatchResult::kSectionNotFound;
    }

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    
    size_t off = 0;
    size_t sz = 0;
    bool found = false;

    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (memcmp(sec[i].Name, sectionName, 8) == 0) {
            off = sec[i].PointerToRawData;
            sz = sec[i].SizeOfRawData;
            found = true;
            break;
        }
    }

    if (!found || off + sz > peImage.size()) {
        return PatchResult::kSectionNotFound;
    }

    size_t matchAt = 0;
    size_t matchCount = 0;

    for (size_t i = 0; i + patternLen <= sz; i++) {
        if (memcmp(peImage.data() + off + i, pattern, patternLen) == 0) {
            if (matchCount == 0) {
                matchAt = off + i;
            }

            matchCount++;

            if (matchCount > 1) {
                break;
            }
        }
    }

    if (matchCount == 0) {
        return PatchResult::kPatternNotFound;
    }

    if (matchCount > 1) {
        return PatchResult::kPatternNotUnique;
    }

    memcpy(peImage.data() + matchAt, replacement, patternLen);

    return PatchResult::kOk;
}

bool findS2cBlob(const uint8_t* pe, size_t peSize, int& textIndex, size_t& blobFileOffset) {
    static constexpr char kText[8] = {'.', 't', 'e', 'x', 't', 0, 0, 0};

    const IMAGE_NT_HEADERS64* nt = validatedNtHeaders(pe, peSize);

    if (!nt) {
        return false;
    }

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (memcmp(sec[i].Name, kText, 8) != 0) {
            continue;
        }

        if (sec[i].Misc.VirtualSize < sizeof(S2cBlob)) {
            return false;
        }

        const size_t offset = static_cast<size_t>(sec[i].PointerToRawData) + sec[i].Misc.VirtualSize - sizeof(S2cBlob);

        if (offset + sizeof(uint32_t) > peSize) {
            return false;
        }

        textIndex = i;
        blobFileOffset = offset;

        return true;
    }

    return false;
}

bool decompressStage2(const uint8_t* peData, size_t peSize, std::vector<uint8_t>& out) {
    static constexpr char kS2[8] = {'.', 's', '2', 0, 0, 0, 0, 0};
    const IMAGE_NT_HEADERS64* nt = validatedNtHeaders(peData, peSize);

    int textIndex;
    size_t blob;

    if (!nt || !findS2cBlob(peData, peSize, textIndex, blob)) {
        return false;
    }

    uint32_t s2VirtualSize = 0;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (memcmp(sec[i].Name, kS2, 8) == 0) {
            s2VirtualSize = sec[i].Misc.VirtualSize;
        }
    }

    uint32_t s2cSize;

    memcpy(&s2cSize, peData + blob, sizeof(s2cSize));

    if (s2VirtualSize == 0 || s2cSize > kS2cReserveBytes || blob + offsetof(S2cBlob, data) + s2cSize > peSize) {
        return false;
    }

    out.assign(s2VirtualSize, 0);
    lz::decompress(peData + blob + offsetof(S2cBlob, data), s2cSize, out.data(), out.size());

    return true;
}

bool recoverPatchedHeader(
    const uint8_t* peData,
    size_t peSize,
    const uint8_t* searchBytes,
    size_t searchSize,
    const char payloadSectionName[8],
    ArchiveHeader& out,
    bool* outLoaderImports) {
    const IMAGE_NT_HEADERS64* nt = validatedNtHeaders(peData, peSize);

    if (!nt) {
        return false;
    }

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

    if (searchBytes == nullptr || searchSize < sizeof(ArchiveHeader)) {
        return false;
    }

    // Misc.VirtualSize, not the FileAlignment-padded SizeOfRawData findPeSection uses.
    size_t payloadSize = 0;
    bool payloadFound = false;

    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (memcmp(sec[i].Name, payloadSectionName, 8) == 0) {
            payloadSize = sec[i].Misc.VirtualSize;
            payloadFound = true;
            break;
        }
    }

    if (!payloadFound) {
        return false;
    }

    const uint32_t magic = kArchiveMagic;
    const auto* magicBytes = reinterpret_cast<const uint8_t*>(&magic);

    int matchCount = 0;
    ArchiveHeader candidateOut{};
    bool candidateLoaderImports = false;

    for (size_t i = 0; i + sizeof(ArchiveHeader) <= searchSize; i++) {
        if (memcmp(searchBytes + i, magicBytes, sizeof(magic)) != 0) {
            continue;
        }

        ArchiveHeader candidate;

        memcpy(&candidate, searchBytes + i, sizeof(ArchiveHeader));

        if (candidate.numHunks > 4096) {
            continue;
        }

        uint64_t expected = static_cast<uint64_t>(candidate.numHunks) * sizeof(Hunk);

        for (uint32_t s = 0; s < kNumStreams; s++) {
            expected += candidate.compressedLen[s];
        }

        // See this function's header comment for the two loader-import sizes tried here.
        const bool loaderImports = (expected + kLoaderImportContainerBytes == payloadSize)
            || (expected + kLoaderImportContainerBytes + kLoaderImportMetaBytes == payloadSize);

        if (expected != payloadSize && !loaderImports) {
            continue;
        }

        candidateLoaderImports = loaderImports;
        matchCount++;

        if (matchCount == 1) {
            candidateOut = candidate;
        }
    }

    if (matchCount != 1) {
        return false;
    }

    out = candidateOut;

    if (outLoaderImports) {
        *outLoaderImports = candidateLoaderImports;
    }

    return true;
}
