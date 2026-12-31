/*
 * peutil.h - One tiny PE64 header-walking helper, used everywhere.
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

// Walks a PE image's DOS header to find its NT header, given the image's base address.
__declspec(noinline) inline const IMAGE_NT_HEADERS* getNtHeaders(const uint8_t* base) {
    return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
}
