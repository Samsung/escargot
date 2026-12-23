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
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string_view>
#include <type_traits>
#include <utility>

namespace v8 {
class CppHeap;
}
namespace cppgc {
struct AdditionalBytes;

class AllocationHandle {
    friend class v8::CppHeap;
    template <typename T>
    friend class MakeGarbageCollectedTraitBase;
    template <typename T, typename... Args>
    friend T* MakeGarbageCollected(AllocationHandle&, Args&&...);
    template <typename T, typename... Args>
    friend T* MakeGarbageCollected(AllocationHandle&, AdditionalBytes, Args&&...);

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
    // A custom trait allocates and publishes in separate calls. Keep the
    // in-progress allocation on its caller's stack, including through a
    // nested construction or a throwing constructor.
    struct Construction {
        Construction();
        Construction(const Construction&) = delete;
        ~Construction();
        static void* allocate(AllocationHandle& handle, size_t size, const TypeInfo& type);
        static void publish(const void* object);

        v8::Optional<Allocation> allocation;
        v8::internal::Optional<Construction*> previous;
        static thread_local v8::internal::Optional<Construction*> current;
    };
    v8::CppHeap& m_heap;
};

struct AdditionalBytes {
    constexpr explicit AdditionalBytes(size_t bytes)
        : value(bytes)
    {
    }
    const size_t value;
};

template <typename T>
class MakeGarbageCollectedTraitBase {
protected:
    static void* Allocate(AllocationHandle& handle, size_t size)
    {
        static_assert(std::is_base_of_v<GarbageCollected<typename T::ParentMostGarbageCollectedType>, T>);
        static_assert(alignof(T) <= alignof(std::max_align_t));
        static constexpr AllocationHandle::TypeInfo type{
            [](const void* instance, Visitor* visitor) { static_cast<const T*>(instance)->Trace(visitor); },
            [](void* instance) { static_cast<T*>(instance)->~T(); },
            AllocationHandle::typeName<T>,
            AllocationHandle::customSpace<T>()
        };
        if (size < sizeof(T))
            std::abort();
        return AllocationHandle::Construction::allocate(handle, size, type);
    }

    static void MarkObjectAsFullyConstructed(const void* object)
    {
        AllocationHandle::Construction::publish(object);
    }
};

template <typename T>
class MakeGarbageCollectedTrait : public MakeGarbageCollectedTraitBase<T> {
public:
    template <typename... Args>
    static T* Call(AllocationHandle& handle, Args&&... args)
    {
        return Call(handle, AdditionalBytes(0), std::forward<Args>(args)...);
    }

    template <typename... Args>
    static T* Call(AllocationHandle& handle, AdditionalBytes trailing, Args&&... args)
    {
        if (trailing.value > SIZE_MAX - sizeof(T))
            std::abort();
        void* memory = MakeGarbageCollectedTraitBase<T>::Allocate(handle, sizeof(T) + trailing.value);
        auto* object = ::new (memory) T(std::forward<Args>(args)...);
        MakeGarbageCollectedTraitBase<T>::MarkObjectAsFullyConstructed(object);
        return object;
    }
};

template <typename T, typename = void>
struct PostConstructionCallbackTrait {
    static void Call(T*) {}
};

template <typename T, typename... Args>
T* MakeGarbageCollected(AllocationHandle& handle, Args&&... args)
{
    AllocationHandle::Construction construction;
    auto* object = MakeGarbageCollectedTrait<T>::Call(handle, std::forward<Args>(args)...);
    PostConstructionCallbackTrait<T>::Call(object);
    return object;
}

template <typename T, typename... Args>
T* MakeGarbageCollected(AllocationHandle& handle, AdditionalBytes trailing, Args&&... args)
{
    AllocationHandle::Construction construction;
    auto* object = MakeGarbageCollectedTrait<T>::Call(handle, trailing, std::forward<Args>(args)...);
    PostConstructionCallbackTrait<T>::Call(object);
    return object;
}

} // namespace cppgc
#endif
