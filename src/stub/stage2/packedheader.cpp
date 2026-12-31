/*
 * packedheader.cpp - g_packedHeader's definition, and only that. It lives alone on purpose: if
 * its initializer were visible in the same TU as a read, the compiler could constant-fold that
 * read straight into instruction immediates, quietly defeating pack-time byte patching (no real
 * memory load left to overwrite). Keeping it in its own TU forces a genuine load no matter what
 * optimization level you throw at it.
 *
 * Part of fenris, an experimental exe file compressor.
 * Copyright (c) 2026 Alex Schumacher
 *
 * Licensed under the MIT License; see the LICENSE file for details.
 * https://opensource.org/licenses/MIT
 */

#include "packedheader.h"

const ArchiveHeader g_packedHeader = kPackedHeaderSentinel;
