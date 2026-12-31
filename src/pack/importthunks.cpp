/*
 * importthunks.cpp - The guts of importthunks.h.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#define WIN32_LEAN_AND_MEAN

#include "importthunks.h"
#include <Windows.h>
#include <cstring>
#include "pesections.h"

namespace {
    // Returns 0 (never a valid thunk offset) if rva falls in no section.
    uint64_t rvaToFileOffset(const IMAGE_NT_HEADERS64* nt, uint32_t rva) {
        const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);

        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            const IMAGE_SECTION_HEADER& s = sections[i];

            if (rva >= s.VirtualAddress && rva < s.VirtualAddress + s.Misc.VirtualSize) {
                return static_cast<uint64_t>(s.PointerToRawData) + (rva - s.VirtualAddress);
            }
        }

        return 0;
    }
}

bool findImportThunkRanges(const uint8_t* data, size_t size, std::vector<ThunkRange>& out) {
    out.clear();

    if (!isPe64(data, size)) {
        return false;
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(data);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(data + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];

    if (impDir.Size == 0) {
        return true;
    }

    const uint64_t impOff = rvaToFileOffset(nt, impDir.VirtualAddress);
    if (impOff == 0 || impOff + impDir.Size > size) {
        return true;
    }

    const auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(data + impOff);
    const size_t maxDescs = impDir.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);

    for (size_t d = 0; d < maxDescs && desc[d].Name; d++) {
        if (desc[d].OriginalFirstThunk == 0) {
            continue;
        }

        const uint64_t iltOff = rvaToFileOffset(nt, desc[d].OriginalFirstThunk);
        const uint64_t iatOff = rvaToFileOffset(nt, desc[d].FirstThunk);

        if (iltOff == 0 || iatOff == 0) {
            continue;
        }

        uint32_t count = 0;

        while (iltOff + static_cast<uint64_t>(count + 1) * 8 <= size) {
            uint64_t entry;

            memcpy(&entry, data + iltOff + static_cast<uint64_t>(count) * 8, 8);

            if (entry == 0) {
                break;
            }

            count++;
        }

        if (count > 0 && iatOff + static_cast<uint64_t>(count) * 8 <= size) {
            out.push_back({iatOff, iltOff, count});
        }
    }

    return true;
}

void xorThunkRanges(uint8_t* data, size_t size, const std::vector<ThunkRange>& ranges) {
    for (const ThunkRange& r : ranges) {
        const uint64_t bytes = static_cast<uint64_t>(r.count) * 8;
        if (r.iatOffset + bytes > size || r.iltOffset + bytes > size) {
            continue;
        }

        for (uint64_t i = 0; i < bytes; i++) {
            data[r.iatOffset + i] ^= data[r.iltOffset + i];
        }
    }
}
