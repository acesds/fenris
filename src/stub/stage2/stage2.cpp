/*
 * stage2.cpp - the real stub logic, placed in its own section (".s2") so cmdPack can strip the
 * on-disk bytes and swap in a compressed copy.
 *
 * Code goes to ".s2" via code_seg, constants to ".s2d" via const_seg. They're separate because
 * const_seg(".s2") directly would make lld-link emit two same-named sections that pack-time
 * lookup can't tell apart, so /MERGE:.s2d=.s2 folds them back together. ".s2d" is read-only
 * because MSVC rejects a const_seg declared read/write/execute (C2194).
 *
 * CRITICAL: every #include below comes after the pragmas, so its COMDATs and tables land in
 * the compressed section. That's only safe while no other TU instantiates them; stage1.cpp
 * includes none of these headers. (A shared `__declspec(noinline) inline` body once got
 * instantiated in both TUs, the linker kept the ".s2" copy for a Stage 1 caller, and it jumped
 * into zeroed memory. __forceinline is immune, since it's substituted at the call site.)
 *
 * resolveImports() runs first in realStubEntry via hashimport.h's PEB-walk/CRC32 resolver, so
 * the packed exe carries no import table.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// the image's own base address, provided by the linker
extern "C" IMAGE_DOS_HEADER __ImageBase;

#pragma section(".s2", read, write, execute)
#pragma code_seg(".s2")
#pragma section(".s2d", read)
#pragma const_seg(".s2d")

#include "archive.h"
#include "decoder.h"
#include "hashimport.h"
#include "packedheader.h"
#include "peloader.h"

extern "C" void realStubEntry() {
    resolveImports();

    uint8_t* selfBase = reinterpret_cast<uint8_t*>(&__ImageBase);
    const IMAGE_NT_HEADERS* nt = getNtHeaders(selfBase);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const IMAGE_SECTION_HEADER& lastSection = sec[nt->FileHeader.NumberOfSections - 1];
    const uint8_t* container = selfBase + lastSection.VirtualAddress;
    const Hunk* hunks = reinterpret_cast<const Hunk*>(container);
    const uint8_t* payload = container + static_cast<size_t>(g_packedHeader.numHunks) * sizeof(Hunk);
    const size_t originalSize = static_cast<size_t>(g_packedHeader.originalSize);

    const size_t extraBytes = computeExtraBytes(g_packedHeader);
    constexpr size_t kAlign = 8;
    const size_t outBufBytes = (originalSize + (kAlign - 1)) & ~static_cast<size_t>(kAlign - 1);
    const size_t extraBytesAligned = (extraBytes + (kAlign - 1)) & ~static_cast<size_t>(kAlign - 1);
    const size_t totalBytes = outBufBytes + extraBytesAligned + kScratchBytes;

    uint8_t* block = reinterpret_cast<uint8_t*>(g_VirtualAlloc(nullptr, totalBytes, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!block) {
        return;
    }

    uint8_t* outBuf = block;
    uint8_t* extra = block + outBufBytes;
    uint8_t* scratch = block + outBufBytes + extraBytesAligned;

    decompress(payload, g_packedHeader, hunks, outBuf, extra, scratch);
    peLoadAndRun(outBuf);
}

#pragma code_seg()
#pragma const_seg()
