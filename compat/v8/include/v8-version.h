/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_VERSION_H
#define ESCARGOT_V8_VERSION_H

// Select the source API expected by Cobalt or current Node addons.
// These numbers describe the headers. V8::GetVersion reports the engine.
#if !defined(V8_MAJOR_VERSION)
#if defined(ESCARGOT_V8_COMPAT_COBALT)
#define V8_MAJOR_VERSION 8
#define V8_MINOR_VERSION 8
#else
#define V8_MAJOR_VERSION 13
#define V8_MINOR_VERSION 6
#endif
#endif
#ifndef V8_BUILD_NUMBER
#define V8_BUILD_NUMBER 0
#endif
#ifndef V8_PATCH_LEVEL
#define V8_PATCH_LEVEL 0
#endif
#ifndef V8_IS_CANDIDATE_VERSION
#define V8_IS_CANDIDATE_VERSION 0
#endif

#endif
