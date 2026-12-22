/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_ALLOCATION_H
#define ESCARGOT_CPPGC_ALLOCATION_H

#include "visitor.h"
#include <new>
#include <type_traits>
#include <utility>

namespace v8 {
class CppHeap;
}
namespace cppgc {

class AllocationHandle {
    friend class v8::CppHeap;
    template <typename T, typename... Args>
    friend T* MakeGarbageCollected(AllocationHandle&, Args&&...);

    explicit AllocationHandle(v8::CppHeap& heap)
        : m_heap(heap)
    {
    }

    using TraceCallback = void (*)(const void*, Visitor*);
    using DestroyCallback = void (*)(void*);
    struct Allocation {
        Allocation(AllocationHandle& handle, size_t size, TraceCallback trace, DestroyCallback destroy);
        Allocation(const Allocation&) = delete;
        ~Allocation();
        void publish();

        AllocationHandle& handle;
        void* object;
        void* recordStorage;
        size_t registrations;
    };
    v8::CppHeap& m_heap;
};

template <typename T, typename... Args>
T* MakeGarbageCollected(AllocationHandle& handle, Args&&... args)
{
    static_assert(std::is_base_of_v<GarbageCollected<typename T::ParentMostGarbageCollectedType>, T>);
    static_assert(alignof(T) <= alignof(std::max_align_t));
    AllocationHandle::Allocation allocation(
        handle, sizeof(T), [](const void* instance, Visitor* visitor) { static_cast<const T*>(instance)->Trace(visitor); },
        [](void* instance) { static_cast<T*>(instance)->~T(); });
    auto* object = ::new (allocation.object) T(std::forward<Args>(args)...);
    allocation.publish();
    return object;
}

} // namespace cppgc
#endif
