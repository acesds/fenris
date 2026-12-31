/*
 * fileio.cpp - The guts of fileio.h.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include "fileio.h"
#include <cstdio>

bool readWholeFile(const char* path, std::vector<uint8_t>& out) {
    FILE* fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }

    _fseeki64(fp, 0, SEEK_END);
    const int64_t size = _ftelli64(fp);
    _fseeki64(fp, 0, SEEK_SET);

    if (size < 0) {
        fclose(fp);
        return false;
    }

    out.resize(static_cast<size_t>(size));
    const size_t bytesRead = fread(out.data(), 1, out.size(), fp);
    fclose(fp);

    return bytesRead == out.size();
}

bool writeWholeFile(const char* path, const uint8_t* data, size_t size) {
    FILE* fp = fopen(path, "wb");
    if (!fp) {
        return false;
    }

    const size_t bytesWritten = fwrite(data, 1, size, fp);
    fclose(fp);

    return bytesWritten == size;
}
