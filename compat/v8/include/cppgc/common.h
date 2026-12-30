/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef INCLUDE_CPPGC_COMMON_H_
#define INCLUDE_CPPGC_COMMON_H_

namespace cppgc {
enum class EmbedderStackState {
    kMayContainHeapPointers,
    kNoHeapPointers,
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    kUnknown = kMayContainHeapPointers,
    kNonEmpty = kMayContainHeapPointers,
    kEmpty = kNoHeapPointers,
#endif
};
} // namespace cppgc

#endif
