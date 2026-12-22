/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_GARBAGE_COLLECTED_H
#define ESCARGOT_CPPGC_GARBAGE_COLLECTED_H

#include <cstddef>
#include <cstdlib>

namespace cppgc {
class Visitor;

template <typename T>
class GarbageCollected {
public:
    using IsGarbageCollectedTypeMarker = void;
    using ParentMostGarbageCollectedType = T;

    void* operator new(size_t) = delete;
    void* operator new[](size_t) = delete;

protected:
    GarbageCollected() = default;
    ~GarbageCollected() = default;
    // A virtual destructor needs an accessible deallocator. Only the
    // collector may reclaim the storage.
    void operator delete(void*) noexcept { std::abort(); }
    void operator delete[](void*) = delete;
};

class GarbageCollectedMixin {
public:
    using IsGarbageCollectedMixinTypeMarker = void;
    void* operator new(size_t) = delete;
    void* operator new[](size_t) = delete;
    void operator delete[](void*) = delete;
    virtual void Trace(Visitor*) const {}
};
} // namespace cppgc
#endif
