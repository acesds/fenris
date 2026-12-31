/*
 * hashimport.h - Win32 API imports, found by hashing their names instead of an import table.
 *
 * Two implementations, picked at compile time: the PEB-walk/CRC32 hash matcher (the default,
 * for when the packed exe carries no import table at all), or a no-op that just reads straight
 * out of the OS loader's own IAT (FENRIS_LOADER_IMPORTS, the no-reloc stub).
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
#include <intrin.h>
#include <windows.h>
#include "peutil.h"

// The Win32 functions the stub imports.
// Their order is a wire contract with the packer's loader-resolved IAT (see archive.h).
enum ImportSlot {
#ifndef FENRIS_NO_RELOC
    kImportVirtualAlloc = 0,  // not needed by the no-reloc stub
#endif
    kImportLoadLibraryA,
    kImportGetProcAddress,
    kNumImports,
};

// The resolved function pointers, indexed by ImportSlot.
// These are unused (and unlinked) under FENRIS_LOADER_IMPORTS.
extern void* g_imports[kNumImports];

#ifdef FENRIS_LOADER_IMPORTS
// The OS loader already resolved these into the IAT the packer put at the front of the .fdat container.
extern void** g_iat;
#endif

using PfnVirtualAlloc = LPVOID(WINAPI*)(LPVOID, SIZE_T, DWORD, DWORD);
using PfnLoadLibraryA = HMODULE(WINAPI*)(LPCSTR);
using PfnGetProcAddress = FARPROC(WINAPI*)(HMODULE, LPCSTR);

namespace {
    // CRC-32C of an API name, seeded so the hashes below are specific to this stub.
    __forceinline uint32_t crc32Hash(const char* name) {
        uint32_t h = 0x5A17C0DEu;

        while (*name) {
            h = _mm_crc32_u32(h, static_cast<unsigned char>(*name++));
        }

        return h;
    }

    // CRC-32 hashes of API names; indices match the ImportSlot enum.
    constexpr uint32_t kHashes[kNumImports] = {
#ifndef FENRIS_NO_RELOC
        0x7B529D69u,  // VirtualAlloc
#endif
        0x6964D7AFu,  // LoadLibraryA
        0x75A6479Du,  // GetProcAddress
    };
}

#if defined(FENRIS_LOADER_IMPORTS)
// Nothing to do: the loader filled the IAT before the entry point ran.
__forceinline void resolveImports() {
}
#else
// Must be called once, before any other Win32 API use in the stub.
__forceinline void resolveImports() {
    // GS:[0x60]=PEB, PEB+0x18=LDR, LDR+0x10=InLoadOrderModuleList head
    uint8_t* peb = reinterpret_cast<uint8_t*>(__readgsqword(0x60));
    uint8_t* ldr = *reinterpret_cast<uint8_t**>(peb + 0x18);

    LIST_ENTRY* head = reinterpret_cast<LIST_ENTRY*>(ldr + 0x10);
    LIST_ENTRY* cur = head->Flink;

    int resolved = 0;

    while (cur != head && resolved < kNumImports) {
        uint8_t* base = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(cur) + 0x30);
        const IMAGE_NT_HEADERS* nt = getNtHeaders(base);
        const IMAGE_DATA_DIRECTORY& expDD = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];

        if (expDD.VirtualAddress) {
            const IMAGE_EXPORT_DIRECTORY* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + expDD.VirtualAddress);
            const DWORD* names = reinterpret_cast<const DWORD*>(base + exp->AddressOfNames);
            const WORD* ords = reinterpret_cast<const WORD*>(base + exp->AddressOfNameOrdinals);
            const DWORD* funcs = reinterpret_cast<const DWORD*>(base + exp->AddressOfFunctions);

            for (DWORD i = 0; i < exp->NumberOfNames && resolved < kNumImports; i++) {
                const DWORD rva = funcs[ords[i]];

                // Skip forwarded exports (RVA falls inside the export dir).
                if (static_cast<DWORD>(rva - expDD.VirtualAddress) < expDD.Size) {
                    continue;
                }

                const uint32_t h = crc32Hash(reinterpret_cast<const char*>(base + names[i]));
                void* fn = base + rva;

                for (int j = 0; j < kNumImports; j++) {
                    if (!g_imports[j] && h == kHashes[j]) {
                        g_imports[j] = fn;
                        resolved++;
                        break;
                    }
                }
            }
        }

        cur = cur->Flink;
    }
}

#endif

#ifdef FENRIS_LOADER_IMPORTS
#define g_LoadLibraryA (reinterpret_cast<PfnLoadLibraryA>(g_iat[kImportLoadLibraryA]))
#define g_GetProcAddress (reinterpret_cast<PfnGetProcAddress>(g_iat[kImportGetProcAddress]))
#else
#ifndef FENRIS_NO_RELOC
#define g_VirtualAlloc (reinterpret_cast<PfnVirtualAlloc>(g_imports[kImportVirtualAlloc]))
#endif
#define g_LoadLibraryA (reinterpret_cast<PfnLoadLibraryA>(g_imports[kImportLoadLibraryA]))
#define g_GetProcAddress (reinterpret_cast<PfnGetProcAddress>(g_imports[kImportGetProcAddress]))
#endif
