/*
 * fileio.h - Dumb little file read/write helpers for the CLI.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Reads the whole file at path into out.
bool readWholeFile(const char* path, std::vector<uint8_t>& out);

// Writes size bytes to path, replacing any existing file.
bool writeWholeFile(const char* path, const uint8_t* data, size_t size);
