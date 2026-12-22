/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_HEAP_H
#define ESCARGOT_CPPGC_HEAP_H

#include "allocation.h"
#include "common.h"

namespace cppgc {
class HeapHandle {
    friend class v8::CppHeap;
    HeapHandle() = default;
};
class CustomSpaceBase {
public:
    virtual ~CustomSpaceBase() = default;
};
} // namespace cppgc
#endif
