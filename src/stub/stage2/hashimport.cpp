/*
 * hashimport.cpp - Just the storage for the import arrays declared in hashimport.h.
 * resolveImports() itself lives there too, inline.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include "hashimport.h"

#ifdef FENRIS_LOADER_IMPORTS
void** g_iat = nullptr;
#else
void* g_imports[kNumImports] = {};
#endif
