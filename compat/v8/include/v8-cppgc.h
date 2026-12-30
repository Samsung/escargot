/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_CPPGC_H
#define ESCARGOT_V8_CPPGC_H

#include "cppgc/heap.h"
#include "cppgc/heap-statistics.h"
#include "v8.h"

namespace v8 {

namespace detail {
struct CppHeapReference;
}

// Older embedders describe JS-to-C++ edges using two internal fields.
// The first uint16_t in the type information identifies managed instances.
struct WrapperDescriptor final {
    using InternalFieldIndex = int;
    static constexpr uint16_t kUnknownEmbedderId = UINT16_MAX;

    constexpr WrapperDescriptor(InternalFieldIndex type, InternalFieldIndex instance, uint16_t id)
        : wrappable_type_index(type)
        , wrappable_instance_index(instance)
        , embedder_id_for_garbage_collected(id)
    {
    }
    InternalFieldIndex wrappable_type_index;
    InternalFieldIndex wrappable_instance_index;
    uint16_t embedder_id_for_garbage_collected;
};

struct CppHeapCreateParams {
    explicit CppHeapCreateParams(std::vector<std::unique_ptr<cppgc::CustomSpaceBase>> spaces)
        : CppHeapCreateParams(std::move(spaces), { -1, -1, WrapperDescriptor::kUnknownEmbedderId })
    {
    }
    CppHeapCreateParams(std::vector<std::unique_ptr<cppgc::CustomSpaceBase>> spaces, WrapperDescriptor descriptor)
        : custom_spaces(std::move(spaces))
        , wrapper_descriptor(descriptor)
    {
    }
    CppHeapCreateParams(const CppHeapCreateParams&) = delete;
    CppHeapCreateParams& operator=(const CppHeapCreateParams&) = delete;
    std::vector<std::unique_ptr<cppgc::CustomSpaceBase>> custom_spaces;
    WrapperDescriptor wrapper_descriptor;
};

class CustomSpaceStatisticsReceiver {
public:
    virtual ~CustomSpaceStatisticsReceiver() = default;
    virtual void AllocatedBytes(cppgc::CustomSpaceIndex spaceIndex, size_t bytes) = 0;
};

class CppHeap {
public:
    static std::unique_ptr<CppHeap> Create(Platform* platform, const CppHeapCreateParams& params);
    virtual ~CppHeap();
    cppgc::AllocationHandle& GetAllocationHandle() { return m_allocation; }
    cppgc::HeapHandle& GetHeapHandle() { return m_handle; }
    WrapperDescriptor wrapper_descriptor() const { return m_descriptor; }
    void Terminate();
    void EnableDetachedGarbageCollectionsForTesting();
    void CollectGarbageForTesting(cppgc::EmbedderStackState stackState);
    void CollectGarbageInYoungGenerationForTesting(cppgc::EmbedderStackState stackState);
    cppgc::HeapStatistics CollectStatistics(cppgc::HeapStatistics::DetailLevel detailLevel);
    void CollectCustomSpaceStatisticsAtLastGC(std::vector<cppgc::CustomSpaceIndex> spaces,
                                              std::unique_ptr<CustomSpaceStatisticsReceiver> receiver);

private:
    friend class Isolate;
    friend class cppgc::AllocationHandle;
    friend class Object;
    explicit CppHeap(WrapperDescriptor descriptor);
    Optional<detail::CppHeapReference*> reference(void* object) const;
    bool canAttach() const;
    void collectForTesting(Isolate::GarbageCollectionType type, cppgc::EmbedderStackState stackState);
    void markStart();
    void markEnd();
    void trace(Escargot::Memory::GCMarkingContext& context);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    cppgc::AllocationHandle m_allocation;
    cppgc::HeapHandle m_handle;
    WrapperDescriptor m_descriptor;
    bool contains(const void* address) const;
    void published(const void* address, size_t size, size_t registrations);
    size_t m_registrations = 0;
    Optional<Isolate*> m_isolate;
};
} // namespace v8
#endif
