/*
 * stage1.cpp - Stage 1 of the decompression stub. 
 *
 * This part is always there and uncompressed. The packed exe has no second image, 
 * so Stage 1 decompresses the real stub core (realStubEntry and the rest of stage2.cpp) 
 * back to its linker-assigned address in ".s2", then jumps to it. The compressed copy
 * lives in g_s2c, dropped in behind this code by the packer. Stage 1 touches no Win32 API;
 * import resolution happens in Stage 2, so the packed exe doesn't need an import table.
 *
 * IMPORTANT: Keep this file clear of any header that also lands in ".s2", hashimport.h
 * above all. Its peutil.h dependency, getNtHeaders, is a real COMDAT-shared inline body,
 * not force-inlined - if it got instantiated in both TUs, the linker could keep the
 * ".s2"-tagged copy for Stage 1 too, which would jump into ".s2" while that's still 
 * all zeros. Stage 2 owns every such symbol exclusively, precisely so that can't happen.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include <cstdint>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "archive.h"

// Stack-probe stub: satisfies the compiler's __chkstk calls without pulling in the CRT.
extern "C" void __chkstk() {
}

// Stage 2's entry point; defined in stage2.cpp/stage2noreloc.cpp, compiled into the .s2 section.
extern "C" void realStubEntry();

// Decompresses srcSize bytes at src into dstSize bytes at dst; defined in lzdecoder.asm.
extern "C" void lzDecompressAsm(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t dstSize);

// the image's own base address, provided by the linker
extern "C" IMAGE_DOS_HEADER __ImageBase;

// The compressed Stage 2, filled in by the packer (see S2cBlob).
// Its own section merges into .text last (/MERGE:ZS2C=.text), so it shares Stage 1's file block.
#pragma section("ZS2C", read)
extern "C" __declspec(allocate("ZS2C")) const S2cBlob g_s2c = {kS2cSentinel, 0, 0, {}};

// The packed exe's entry point: unpacks Stage 2 in place, then hands control to it.
extern "C" void pieStubEntryPoint() {
    // The initializers are only the unpacked template's; the packer rewrites them.
    const volatile S2cBlob& blob = g_s2c;
    uint8_t* base = reinterpret_cast<uint8_t*>(&__ImageBase);

    lzDecompressAsm(g_s2c.data, blob.size, base + blob.dstRva, blob.dstSize);
    realStubEntry();  // never returns
}
