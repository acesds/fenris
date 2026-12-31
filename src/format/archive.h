/*
 * archive.h - On-disk archive/payload-container layout, shared by the CLI and the stub.
 *
 * A packed file carries one container: an ArchiveHeader, the hunk table (see hunk.h), and the
 * compressed streams, all back-to-back. Just one stream really - the whole original file, code
 * hunks already x64-filtered in place (see exefilter.h). Both the packer (CLI) and the
 * decompression stub include this header, so what's below is a wire contract: break the layout,
 * bump kArchiveMagic.
 *
 * Besides the container itself, this header also describes two things the packer and the stub
 * need to agree on:
 *
 * - Loader-resolved imports (--no-reloc). The packed exe carries a real import table that the OS
 *   loader resolves, instead of the stub PEB-walking and hashing export names itself. The IAT
 *   (kIatBytes) is the first thing in the .fdat container, entries in kLoaderImportNames order,
 *   matching the stub's ImportSlot enum. The rest of the table (descriptors, ILT, name strings,
 *   kLoaderImportMetaBytes) sits in .text's padding after the compressed Stage 2 and is read only
 *   by the OS loader via the import data directory, never by the stub.
 *
 * - S2cBlob, the compressed Stage 2 riding along inside Stage 1's own section. stage1.cpp
 *   reserves it as the last thing in .text; the packer fills it in and trims .text's on-disk
 *   size to what's used. Until packed, size holds kS2cSentinel. dstRva/dstSize describe .s2,
 *   where Stage 2 is decompressed to, so Stage 1 needs no PE parsing.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstdint>
#include "hunk.h"

// Bump this on any breaking wire-format change so an old container is rejected instead of decoded as garbage.
inline constexpr uint32_t kArchiveMagic = 0x394E'4652u;  // "RFN9" little-endian

// compressed streams in a container, indexed by StreamIndex
inline constexpr int kNumStreams = 1;

enum StreamIndex : int {
    kStreamData = 0,  // the whole file, code hunks x64-filtered in place (exefilter.h)
};

// number of loader-resolved imports (layout described in the header comment)
inline constexpr int kNumLoaderImports = 2;

// Kernel32 functions imported by the loader, in IAT order.
inline constexpr const char* kLoaderImportNames[kNumLoaderImports] = {
    "LoadLibraryA",
    "GetProcAddress",
};

// size of the IAT: one 8-byte slot per import plus a null terminator
inline constexpr uint32_t kIatBytes = (kNumLoaderImports + 1) * 8;

// descriptors 40 + "LoadLibraryA" 16 + "GetProcAddress" 18 + "kernel32.dll" 14 = 88
inline constexpr uint32_t kLoaderImportMetaBytes = 88;

// container growth caused by the loader imports (just the IAT)
inline constexpr uint32_t kLoaderImportContainerBytes = kIatBytes;

// value of S2cBlob::size until the packer fills the blob in
inline constexpr uint32_t kS2cSentinel = 0x43533246u;  // "F2SC"

// space reserved for the compressed data
inline constexpr uint32_t kS2cReserveBytes = 8192;

struct S2cBlob {
    uint32_t size;                      // compressed size in bytes; kS2cSentinel until packed
    uint32_t dstRva;                    // RVA of .s2, where Stage 2 is decompressed to
    uint32_t dstSize;                   // decompressed size of Stage 2
    uint8_t  data[kS2cReserveBytes];    // the compressed Stage 2 (only the first size bytes are used)
};

// fixed-size header at the start of the container
struct ArchiveHeader {
    uint32_t magic;                         // kArchiveMagic
    uint64_t originalSize;
    uint32_t numHunks;                      // entries in the hunk table that follows the header
    uint32_t compressedLen[kNumStreams];    // per StreamIndex, back-to-back after the hunk table
    uint32_t decompressedLen[kNumStreams];  // per StreamIndex, size once decompressed
};
