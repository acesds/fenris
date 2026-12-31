cmake_minimum_required(VERSION 3.21)

project(fenris VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# CMake's MSVC default adds /EHsc; strip it so our own /EHs-c- (no exceptions --
# fenris never uses C++ exceptions) isn't overridden on the command line.
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

# =============================================================================
# Source groups -- organized by concept (see README.md's directory
# layout). The substrate (engine/format/filter/lz) is shared; pack/ is the
# pack-time compressor; stub/{stage1,stage2}/ is the runtime decompressor.
# Each group's role is documented inline at its set() below.
# =============================================================================

# The context-mixing prediction engine: contextmodel (the whole model in one
# class), textmodel/matchmodel (per-byte submodel state), mixer/statemap/
# hashtable (primitives), rangecoder/logdomain/mathutils/memops (numeric
# substrate), decodeloop (model placement + per-bit decode loop).
set(ENGINE_SOURCES
    src/engine/rangecoder.h
    src/engine/memops.h
    src/engine/mathutils.h
    src/engine/logdomain.h
    src/engine/hashtable.h
    src/engine/statemap.h
    src/engine/mixer.h
    src/engine/matchmodel.h
    src/engine/textmodel.h
    src/engine/contextmodel.h
    src/engine/decodeloop.h
)

# What the compressed bytes mean: the archive/hunk wire formats.
set(FORMAT_SOURCES
    src/format/archive.h
    src/format/hunk.h
)

# The x64 instruction parser (shared with the model) and the reversible
# branch/RIP-target transform built on it (applied at pack, reversed in Stage 2).
set(FILTER_SOURCES
    src/filter/x64decode.h
    src/filter/exefilter.h
)

# engine + format + filter: the whole substrate compiled into BOTH fenris.exe
# and fenris-stub.exe. "Shared" = shared source, not a shared binary -- every
# class takes caller-provided scratch, so the CLI (std::vector) and the stub
# (VirtualAlloc) drive the same implementation.
set(SHARED_SOURCES
    ${ENGINE_SOURCES}
    ${FORMAT_SOURCES}
    ${FILTER_SOURCES}
)

# The Stage-1 bootstrap LZ codec's C++ half (format + pack-time encoder +
# reference decoder). The shipped hand-written ASM decoder (lzdecoder.asm)
# is added per-target. cmdPack compresses .s2 with lz::compress(lzencoder.h)
# and self-checks the round-trip with lz::decompress(lzdecoder.h, the same
# reference fenris-stub's own ASM decoder is verified against).
set(LZ_SOURCES
    src/lz/lzformat.h
    src/lz/lzencoder.h
    src/lz/lzdecoder.h
)

# Pack-time-only PE64 read/rewrite: PeSections (hunk-boundary detection +
# validation), ImportThunks (IAT/ILT decorrelation).
set(PACK_PE_SOURCES
    src/pack/pesections.h
    src/pack/pesections.cpp
    src/pack/importthunks.h
    src/pack/importthunks.cpp
)

# Pack-time-only, the fenris.exe compressor: CLI driver (main/FileIo/Progress),
# the CM encode driver (Codec: compress() + a thin decompress() wrapper), and
# the pack-time PE code above. Never linked into fenris-stub.
set(PACK_SOURCES
    src/pack/main.cpp
    src/pack/fileio.h
    src/pack/fileio.cpp
    src/pack/progress.h
    src/pack/progress.cpp
    src/pack/codec.h
    src/pack/codec.cpp
    ${PACK_PE_SOURCES}
)

set(FENRIS_SOURCES
    ${SHARED_SOURCES}
    ${LZ_SOURCES}
    ${PACK_SOURCES}
)

add_executable(${PROJECT_NAME} ${FENRIS_SOURCES})
# stub/stage2 is on the path for packedheader.h, which main.cpp includes to read
# the archive header sentinel (the .cpp is not linked; the sentinel is header-only).
target_include_directories(${PROJECT_NAME} PRIVATE
    src/engine src/format src/filter src/lz src/pack src/stub/stage2)
source_group(TREE "${CMAKE_SOURCE_DIR}/src" FILES ${FENRIS_SOURCES})

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /W4
        /EHs-c-
        /utf-8
        $<$<CONFIG:Release>:/O2>
        $<$<CONFIG:Release>:/GL>
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        _CRT_SECURE_NO_WARNINGS
    )
    target_link_options(${PROJECT_NAME} PRIVATE
        $<$<CONFIG:Release>:/LTCG>
    )
endif()

# Static CRT, so fenris.exe runs without the Visual C++ redistributable installed.
# (The stubs link no CRT at all.)
set_target_properties(${PROJECT_NAME} PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
)

# fenris.exe locates the stub templates next to its own path at runtime
# (findStubTemplatePath, main.cpp), so all three must ship together -- the
# stub install() calls below land in the same DESTINATION.
install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)

# =============================================================================
# Stub targets (Windows/MSVC only)
#
#   STUB_LOADER_SOURCES — hash-resolved imports + in-process PE loader, used
#                          by both fenris-stub and fenris-stub-noreloc.
#   fenris-stub          — the packed exe's own entry point: resolves its
#                          own imports (HashImport), locates the payload
#                          container appended as its own last PE section,
#                          decompresses it (stub/stage2/decoder.h, a thin
#                          VirtualAlloc wrapper around the shared prediction
#                          engine), and hands the result to peLoadAndRun.
#                          Built WITHOUT /GL/LTCG: an earlier attempt to
#                          recover the cross-TU inlining lost when the
#                          shared engine split into one .cpp per class
#                          (see SHARED_SOURCES above) enabled /GL+/LTCG for
#                          this target, but /GL is incompatible with
#                          /nodefaultlib (breaks __chkstk) and both flags
#                          were removed again (commit f13ef0b). No whole-
#                          program optimization means no cross-TU inlining
#                          here -- any code that must be dead-code-eliminated
#                          for this target specifically needs a compile-time
#                          mechanism (template/if constexpr) rather than a
#                          runtime check on a stub-side-constant value; see
#                          engine/decodeloop.h's Progress template parameter
#                          for the pattern.
# =============================================================================
if(WIN32 AND MSVC)
    # ml64.exe (MASM) for src/lz/lzdecoder.asm -- a hand-written x64 replacement for
    # lzdecoder.h's decompress(), the Stage-1 bootstrap's own decompressor (see
    # README.md's stub-packaging section). Enabled here, not in the top-level
    # project() LANGUAGES list, since it's only needed inside this Windows/MSVC-only block.
    enable_language(ASM_MASM)

    set(STUB_LOADER_SOURCES
        src/stub/stage2/hashimport.h
        src/stub/stage2/hashimport.cpp
        src/stub/stage2/peloader.h
        src/stub/stage2/peutil.h
    )
    # clang-cl (unlike MSVC's lenient intrin.h) requires the crc32 target feature explicitly
    # enabled to inline _mm_crc32_u32 (hashimport.h's crc32Hash).
    set(FENRIS_CLANG_CRC32_FLAG "$<$<CXX_COMPILER_ID:Clang>:-mcrc32>")

    # fenris-stub: two-stage self-compressing bootstrap (see README.md's stub-packaging
    # section for the full architecture). stage1.cpp is the always-resident Stage-1
    # bootstrap (hand-written x64 ASM LZ decoder, lzdecoder.asm); stage2.cpp (compiled
    # into ".s2", stripped from disk by cmdPack and replaced with a compressed capture)
    # is the real decoder -- same magic check, same one-VirtualAlloc layout, same
    # Decompress+peLoadAndRun tail, using the shared decoder.h/decodeloop.h/archive.h.
    set(FENRIS_STUB_SOURCES
        ${STUB_LOADER_SOURCES}
        ${SHARED_SOURCES}
        src/stub/stage2/decoder.h
        src/stub/crtshims.cpp
        src/stub/stage2/packedheader.h
        src/stub/stage2/packedheader.cpp
        src/lz/lzdecoder.asm
        src/stub/stage2/stage2.cpp
        src/stub/stage1/stage1.cpp
    )
    # /clang:-fno-unwind-tables (on every stub variant below): clang-cl emits x64
    # .pdata/.xdata SEH unwind info per function, which lld merges into .s2 and the
    # packer compresses along with the rest of Stage 2. The stub is
    # freestanding and manually mapped (Stage 1 jmp's straight into realStubEntry);
    # the OS never registers its function table, and nothing here throws or unwinds,
    # so that unwind data is pure dead weight. Dropping it takes the no-reloc
    # Stage 2 from 5,620 -> 5,380 raw and compressed 3,525 -> 3,460 (-65) at the time.
    # The /clang: prefix forwards
    # the flag to the clang driver (clang-cl silently ignores the bare -f... form).
    add_executable(fenris-stub ${FENRIS_STUB_SOURCES})
    target_include_directories(fenris-stub PRIVATE src/stub/stage2 src/stub/stage1 src/engine src/format src/filter src/lz)
    source_group(TREE "${CMAKE_SOURCE_DIR}/src" FILES ${FENRIS_STUB_SOURCES})
    # Scoped to CXX only: ml64 (ASM_MASM) doesn't understand these clang-cl/codegen flags and
    # emits an A4018 "invalid command-line option" warning (harmless, but noisy) for each one
    # if they leak onto lzdecoder.asm's assemble line.
    target_compile_options(fenris-stub PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/GS- /Os /Oi /Oy /EHs-c- /GF /clang:-fno-unwind-tables /clang:-fno-asynchronous-unwind-tables ${FENRIS_CLANG_CRC32_FLAG}>
    )
    target_compile_definitions(fenris-stub PRIVATE NDEBUG FENRIS_STUB_BUILD)
    # No kernel32.lib: Stage 1 calls no Win32 API at all, and Stage 2 resolves everything through
    # hashimport.h's PEB-walk/CRC32 matcher -- so the shipped exe has no import table, and the
    # resolver itself lives in the compressed ".s2". Measured: .text 1,348B -> 972B.
    target_link_options(fenris-stub PRIVATE
        /entry:pieStubEntryPoint
        /subsystem:console
        /nodefaultlib
        /manifest:no
        /STACK:1048576,1048576
        /OPT:REF,ICF
        # lld-link ignores a bare /MAP; /lldmap writes the per-symbol size breakdown used for
        # stub-size analysis (see README.md's stub-packaging section).
        /lldmap:${CMAKE_BINARY_DIR}/bin/$<CONFIG>/fenris-stub.map
        /MERGE:LZT=.text
        /MERGE:ZS2C=.text  # Stage 1's S2cBlob (the compressed Stage 2), last in .text
        /MERGE:.rdata=.s2
        /MERGE:.xdata=.s2
        /MERGE:.pdata=.s2
        /MERGE:.s2d=.s2
        /SECTION:.text,ER
        /SECTION:.s2,RWE
    )
    set_target_properties(fenris-stub PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
    )

    # fenris-stub-noreloc: the --no-reloc (address-preserving) stub template. Identical two-stage
    # packaging and link recipe to fenris-stub, swapping only Stage 2's core -- stage2.cpp's
    # VirtualAlloc/relocate/copy loader for stage2noreloc.cpp's decompress-in-place +
    # copySections + finishLoad tail (see that file, and cmdPackNoReloc in src/pack/main.cpp).
    # cmdPackNoReloc picks the packed exe's ImageBase and clears its DYNAMIC_BASE bit directly, so
    # this template needs no special ImageBase/DYNAMICBASE flags of its own; the stub itself is
    # fully position-independent (zero base relocations), so the ImageBase rewrite is safe.
    set(FENRIS_STUB_NORELOC_SOURCES
        ${STUB_LOADER_SOURCES}
        ${SHARED_SOURCES}
        src/stub/stage2/decoder.h
        src/stub/crtshims.cpp
        src/stub/stage2/packedheader.h
        src/stub/stage2/packedheader.cpp
        src/lz/lzdecoder.asm
        src/stub/stage2/stage2noreloc.cpp
        src/stub/stage1/stage1.cpp
    )
    add_executable(fenris-stub-noreloc ${FENRIS_STUB_NORELOC_SOURCES})
    target_include_directories(fenris-stub-noreloc PRIVATE src/stub/stage2 src/stub/stage1 src/engine src/format src/filter src/lz)
    source_group(TREE "${CMAKE_SOURCE_DIR}/src" FILES ${FENRIS_STUB_NORELOC_SOURCES})
    target_compile_options(fenris-stub-noreloc PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/GS- /Os /Oi /Oy /EHs-c- /GF /clang:-fno-unwind-tables /clang:-fno-asynchronous-unwind-tables ${FENRIS_CLANG_CRC32_FLAG}>
    )
    # FENRIS_LOADER_IMPORTS: the packed exe carries a real import table (the packer synthesises it
    # into .text's padding or .fdat), so the OS loader resolves LoadLibraryA/GetProcAddress before
    # the entry point runs and the stub's PEB-walk/CRC32 resolver goes away.
    target_compile_definitions(fenris-stub-noreloc PRIVATE NDEBUG FENRIS_STUB_BUILD FENRIS_NO_RELOC FENRIS_LOADER_IMPORTS)
    target_link_options(fenris-stub-noreloc PRIVATE
        /entry:pieStubEntryPoint
        /subsystem:console
        /nodefaultlib
        /manifest:no
        /STACK:1048576,1048576
        /OPT:REF,ICF
        /lldmap:${CMAKE_BINARY_DIR}/bin/$<CONFIG>/fenris-stub-noreloc.map
        /MERGE:LZT=.text
        /MERGE:ZS2C=.text  # Stage 1's S2cBlob (the compressed Stage 2), last in .text
        /MERGE:.rdata=.s2
        /MERGE:.xdata=.s2
        /MERGE:.pdata=.s2
        /MERGE:.s2d=.s2
        /SECTION:.text,ER
        /SECTION:.s2,RWE
    )
    set_target_properties(fenris-stub-noreloc PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>"
    )

    install(TARGETS fenris-stub fenris-stub-noreloc RUNTIME DESTINATION bin)
endif()

# =============================================================================
# format -- reformats every source/header file under src/ in-place via
# clang-format, using this repo's .clang-format. Not part of the default
# build; run explicitly:
#   cmake --build build --target format
# =============================================================================
find_program(CLANG_FORMAT_EXE
    NAMES clang-format
    PATHS
        "$ENV{ProgramFiles}/Microsoft Visual Studio/2022/Community/VC/Tools/Llvm/bin"
        "$ENV{ProgramFiles}/Microsoft Visual Studio/2022/Professional/VC/Tools/Llvm/bin"
        "$ENV{ProgramFiles}/Microsoft Visual Studio/2022/Enterprise/VC/Tools/Llvm/bin"
        "$ENV{ProgramFiles}/LLVM/bin"
)
if(CLANG_FORMAT_EXE)
    file(GLOB_RECURSE ALL_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/src/*.h"
        "${CMAKE_SOURCE_DIR}/src/*.cpp"
    )
    add_custom_target(format
        COMMAND "${CLANG_FORMAT_EXE}" -i --style=file ${ALL_SOURCE_FILES}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Formatting all source files with clang-format"
        VERBATIM
    )
else()
    message(STATUS "clang-format not found; 'format' target not available")
endif()
