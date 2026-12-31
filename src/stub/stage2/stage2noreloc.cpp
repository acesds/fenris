/*
 * stage2noreloc.cpp - the --no-reloc (address-preserving) packed exe's Stage-2 core.
 *
 * The no-reloc twin of stage2.cpp, with a cheaper loader tail. cmdPackNoReloc already picks the
 * packed exe's own ImageBase, so once the OS loader maps it, the ".orig" placeholder section
 * sits exactly at the original program's preferred base, already committed. No allocation, no
 * relocation-apply loop, no staging buffer, no section-copy pass: decompressNoReloc decodes each
 * hunk straight to its final VA inside ".orig" and hands back that base. finishLoad is the
 * shared tail either way (import resolution, entry jump); no protection fixup needed since
 * every mapping here is RWX.
 *
 * Same ".s2"/".s2d" pragmas as stage2.cpp - see that file's header for why.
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
    const WORD numSections = nt->FileHeader.NumberOfSections;

    // cmdPackNoReloc appends exactly two sections, always in this order:
    // - ".fdat": the payload container
    // - ".orig": a BSS placeholder covering [final image][staging][scratch]
    const IMAGE_SECTION_HEADER& fdatSec = sec[numSections - 2];
    const IMAGE_SECTION_HEADER& origSec = sec[numSections - 1];

    const uint8_t* container = selfBase + fdatSec.VirtualAddress;

#ifdef FENRIS_LOADER_IMPORTS
    // The container opens with the import address table the OS loader already filled in.
    static_assert(kNumImports == kNumLoaderImports, "IAT slot order is a wire contract with the packer");
    g_iat = reinterpret_cast<void**>(const_cast<uint8_t*>(container));
    container += kIatBytes;
#endif

    const Hunk* hunks = reinterpret_cast<const Hunk*>(container);
    const uint8_t* payload = container + static_cast<size_t>(g_packedHeader.numHunks) * sizeof(Hunk);

    uint8_t* origBase = selfBase + origSec.VirtualAddress;
    uint8_t* scratch = origBase + origSec.Misc.VirtualSize - kScratchBytes;

    const size_t extraBytes = computeExtraBytes(g_packedHeader);
    constexpr size_t kAlign = 8;
    const size_t extraBytesAligned = (extraBytes + (kAlign - 1)) & ~static_cast<size_t>(kAlign - 1);
    uint8_t* extra = scratch - extraBytesAligned;

    uint8_t* image = decompressNoReloc(payload, g_packedHeader, hunks, extra, scratch);

    finishLoad(image, getNtHeaders(image));
}

#pragma code_seg()
#pragma const_seg()
