/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_VERSION_STRING_H
#define ESCARGOT_V8_VERSION_STRING_H

#include "v8-version.h"

#define ESCARGOT_V8_STRINGIFY_IMPL(value) #value
#define ESCARGOT_V8_STRINGIFY(value) ESCARGOT_V8_STRINGIFY_IMPL(value)

#ifndef V8_EMBEDDER_STRING
#define V8_EMBEDDER_STRING ""
#endif
#if V8_IS_CANDIDATE_VERSION
#define V8_CANDIDATE_STRING " (candidate)"
#else
#define V8_CANDIDATE_STRING ""
#endif
#if V8_PATCH_LEVEL > 0
#define ESCARGOT_V8_PATCH_STRING "." ESCARGOT_V8_STRINGIFY(V8_PATCH_LEVEL)
#else
#define ESCARGOT_V8_PATCH_STRING ""
#endif
#define V8_VERSION_STRING                   \
    ESCARGOT_V8_STRINGIFY(V8_MAJOR_VERSION) \
    "." ESCARGOT_V8_STRINGIFY(V8_MINOR_VERSION) "." ESCARGOT_V8_STRINGIFY(V8_BUILD_NUMBER) ESCARGOT_V8_PATCH_STRING V8_EMBEDDER_STRING V8_CANDIDATE_STRING

#endif
