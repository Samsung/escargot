/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_ALLOCATION_H
#define ESCARGOT_CPPGC_ALLOCATION_H

#include "custom-space.h"
#include "name-provider.h"
#include "visitor.h"
#include <new>
#include <string_view>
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

    struct TypeInfo {
        void (*trace)(const void*, Visitor*);
        void (*destroy)(void*);
        std::string_view (*name)(const void*);
        v8::Optional<CustomSpaceIndex> customSpace;
    };
    template <typename T>
    static constexpr v8::Optional<CustomSpaceIndex> customSpace()
    {
        using Space = typename SpaceTrait<T>::Space;
        if constexpr (std::is_void_v<Space>) {
            return {};
        } else {
            static_assert(std::is_base_of_v<CustomSpaceBase, Space>);
            return Space::kSpaceIndex;
        }
    }
    template <typename T>
    static std::string_view typeName(const void* object)
    {
        if constexpr (!NameProvider::SupportsCppClassNamesAsObjectNames()) {
            return {};
        } else if constexpr (std::is_base_of_v<NameProvider, T>) {
            v8::internal::Optional<const char*> name(static_cast<const T*>(object)->GetHumanReadableName());
            return name.unwrap() ? name.unwrap() : NameProvider::kNoNameDeducible;
        } else {
#if defined(__clang__) || defined(__GNUC__)
            constexpr std::string_view signature = __PRETTY_FUNCTION__;
            constexpr auto start = signature.find("T = ") + 4;
            constexpr auto suffix = signature.find("; std::string_view =", start);
            constexpr auto end = suffix == std::string_view::npos ? signature.rfind(']') : suffix;
            return signature.substr(start, end - start);
#elif defined(_MSC_VER)
            constexpr std::string_view signature = __FUNCSIG__;
            constexpr auto start = signature.find("typeName<") + sizeof("typeName<") - 1;
            return signature.substr(start, signature.rfind(">(") - start);
#else
            return NameProvider::kNoNameDeducible;
#endif
        }
    }
    struct Allocation {
        Allocation(AllocationHandle& handle, size_t size, const TypeInfo& type);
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
    static constexpr AllocationHandle::TypeInfo type{
        [](const void* instance, Visitor* visitor) { static_cast<const T*>(instance)->Trace(visitor); },
        [](void* instance) { static_cast<T*>(instance)->~T(); },
        AllocationHandle::typeName<T>,
        AllocationHandle::customSpace<T>()
    };
    AllocationHandle::Allocation allocation(handle, sizeof(T), type);
    auto* object = ::new (allocation.object) T(std::forward<Args>(args)...);
    allocation.publish();
    return object;
}

} // namespace cppgc
#endif
