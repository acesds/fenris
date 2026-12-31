/*
 * peloader.h - The stub's own tiny in-process PE loader.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#define WIN32_LEAN_AND_MEAN

#include <cstdint>
#include <windows.h>
#include "hashimport.h"
#include "memops.h"

// Resolves imports and jumps to the payload's entry point.
// Returns 1 if an import DLL fails to load; never returns on success (payload's entry point calls ExitProcess).
__forceinline int finishLoad(uint8_t* base, const IMAGE_NT_HEADERS* nt) {
    const IMAGE_OPTIONAL_HEADER& opt = nt->OptionalHeader;
    const IMAGE_DATA_DIRECTORY& impDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];

    if (impDir.Size) {
        const IMAGE_IMPORT_DESCRIPTOR* imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + impDir.VirtualAddress);

        for (; imp->Name; imp++) {
            HMODULE dll = g_LoadLibraryA(reinterpret_cast<const char*>(base + imp->Name));
            if (!dll) {
                return 1;
            }

            const IMAGE_THUNK_DATA* lookup = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk);
            IMAGE_THUNK_DATA* iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);

            for (; lookup->u1.AddressOfData; lookup++, iat++) {
                // IMAGE_IMPORT_BY_NAME's string starts 2 bytes in, past the hint.
                const char* const name = reinterpret_cast<const char*>(base + lookup->u1.AddressOfData + 2);
                iat->u1.Function = reinterpret_cast<uintptr_t>(g_GetProcAddress(dll, name));
            }
        }
    }

    // Hand control to the payload's entry point; it calls ExitProcess and never returns.
    void (*entry)() = reinterpret_cast<void (*)()>(base + opt.AddressOfEntryPoint);
    entry();

    return 0;
}

#ifndef FENRIS_NO_RELOC  // reloc path only

// Copies headers, then each section from its file offset to its RVA.
__forceinline void copySections(uint8_t* dst, const uint8_t* src, const IMAGE_NT_HEADERS* nt) {
    memCopy(dst, src, nt->OptionalHeader.SizeOfHeaders);

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (sec[i].SizeOfRawData) {
            memCopy(dst + sec[i].VirtualAddress, src + sec[i].PointerToRawData, sec[i].SizeOfRawData);
        }
    }
}

// Maps a decompressed PE64 into the current process and jumps to its entry point.
// Returns 0 on success, or a non-zero error code on failure.
__forceinline int peLoadAndRun(uint8_t* image) {
    const IMAGE_NT_HEADERS* nt = getNtHeaders(image);
    const IMAGE_OPTIONAL_HEADER& opt = nt->OptionalHeader;

    // Allocate the image, then copy its sections in.
    uint8_t* base = reinterpret_cast<uint8_t*>(g_VirtualAlloc(nullptr, opt.SizeOfImage, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

    if (!base) {
        return 1;
    }

    copySections(base, image, nt);

    // Apply base relocations if the allocation didn't land at the preferred address.
    const intptr_t delta = reinterpret_cast<intptr_t>(base) - static_cast<intptr_t>(opt.ImageBase);
    const IMAGE_DATA_DIRECTORY& relocDir = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

    if (delta && relocDir.Size) {
        uint8_t* p = base + relocDir.VirtualAddress;
        const uint8_t* end = p + relocDir.Size;

        while (p < end) {
            const IMAGE_BASE_RELOCATION* blk = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(p);
            const WORD* e = reinterpret_cast<const WORD*>(blk + 1);
            const WORD* blkEnd = reinterpret_cast<const WORD*>(p + blk->SizeOfBlock);

            for (; e < blkEnd; e++) {
                // high nibble nonzero = DIR64; 0 = padding, skip
                if (*e & 0xF000) {
                    *reinterpret_cast<uint64_t*>(base + blk->VirtualAddress + (*e & 0x0FFF)) += static_cast<uint64_t>(delta);
                }
            }

            p += blk->SizeOfBlock;
        }
    }

    return finishLoad(base, nt);
}

#endif
