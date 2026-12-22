/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8-cppgc.h"
#include "v8-platform.h"
#include "V8CompatInternal.h"

#include <map>

namespace v8 {

struct CppHeap::Impl {
    // This table is outside the managed heap. A wrapper or another native
    // object must reach the payload before Trace() can visit its members.
    struct Record {
        // Published and in-construction records always have a target.
        // A wrapper can retain the cleared record after finalization.
        detail::CppHeapReference reference;
        const cppgc::AllocationHandle::TypeInfo* type;
        size_t size;
        Optional<Record*> next;
        bool visited;
    };
    size_t pageSize = 0;
    std::map<uintptr_t, Record*> records;
    // A constructor can register its own JS wrapper. Keep these records
    // discoverable without invoking Trace on a partially initialized object.
    Optional<Record*> constructing;
    enum class State : uint8_t { Active,
                                 Terminating,
                                 Terminated };
    State state = State::Active;

    Optional<Record*> findRecord(const void* address) const
    {
        auto ptr = reinterpret_cast<uintptr_t>(address);
        auto it = records.upper_bound(ptr);
        if (it == records.begin())
            return {};
        --it;
        if (ptr - it->first < it->second->size)
            return it->second;
        return {};
    }

    static void finalize(void* object, void* data)
    {
        auto* record = static_cast<Record*>(data);
        auto& target = record->reference.target;
        if (target) {
            target->heap->m_impl->records.erase(reinterpret_cast<uintptr_t>(object));
            target.reset();
            record->type->destroy(object);
        }
    }

    struct Marker final : cppgc::Visitor {
        Marker(Impl& heap, Escargot::Memory::GCMarkingContext& context)
            : heap(heap)
            , context(context)
        {
        }

        void enqueue(Record* record)
        {
            if (!record->visited) {
                record->visited = true;
                record->next = pending;
                pending = record;
            }
        }

        void visit(const void* object) override
        {
            if (auto record = heap.findRecord(object)) {
                context.markAllocation(record.value()->reference.target->object);
                enqueue(record.value());
            }
        }

        void visit(const TracedGlobalBase& handle) override
        {
            if (auto value = handle.tracedValue())
                context.mark(value.value());
        }

        void drain()
        {
            // A child can already be marked when the visitor encounters
            // it. Visit the complete graph even when marking a native
            // edge leaves the collector's work list empty.
            while (pending) {
                auto* record = pending.value();
                pending = record->next;
                record->next.reset();
                record->type->trace(record->reference.target->object, this);
            }
        }

        Impl& heap;
        Escargot::Memory::GCMarkingContext& context;
        Optional<Record*> pending;
    };
};

std::unique_ptr<CppHeap> CppHeap::Create(Platform* platform, const CppHeapCreateParams& params)
{
    if (!params.custom_spaces.empty()) {
        detail::Failure::api("CppHeap::Create", "Custom allocation spaces are unavailable");
        return {};
    }
    auto descriptor = params.wrapper_descriptor;
    bool disabled = descriptor.wrappable_type_index == -1 && descriptor.wrappable_instance_index == -1
        && descriptor.embedder_id_for_garbage_collected == WrapperDescriptor::kUnknownEmbedderId;
    if (!disabled && (descriptor.wrappable_type_index < 0 || descriptor.wrappable_instance_index < 0 || descriptor.wrappable_instance_index == descriptor.wrappable_type_index || descriptor.embedder_id_for_garbage_collected == WrapperDescriptor::kUnknownEmbedderId)) {
        detail::Failure::api("CppHeap::Create", "Invalid wrapper descriptor");
        return {};
    }
    auto heap = std::unique_ptr<CppHeap>(new CppHeap(descriptor));
    if (platform) {
        internal::Optional<PageAllocator*> allocator(platform->GetPageAllocator());
        if (allocator.unwrap())
            heap->m_impl->pageSize = allocator.unwrap()->CommitPageSize();
    }
    return heap;
}

CppHeap::CppHeap(WrapperDescriptor descriptor)
    : m_impl(new Impl())
    , m_allocation(*this)
    , m_descriptor(descriptor)
{
}

CppHeap::~CppHeap()
{
    if (m_isolate)
        m_isolate.value()->DetachCppHeap();
    Terminate();
}

void CppHeap::Terminate()
{
    if (m_isolate) {
        detail::Failure::api("CppHeap::Terminate", "Detach the C++ heap before termination");
        return;
    }
    if (m_impl->state != Impl::State::Active)
        return;
    if (m_impl->constructing) {
        detail::Failure::api("CppHeap::Terminate", "An allocation is in progress");
        return;
    }
    m_impl->state = Impl::State::Terminating;
    // A finalizer can already be queued. Each record stays with its
    // registration and the callback will observe that the owner is gone.
    while (!m_impl->records.empty()) {
        auto entry = m_impl->records.begin();
        Impl::finalize(entry->second->reference.target->object, entry->second);
    }
    m_impl->state = Impl::State::Terminated;
}

cppgc::HeapStatistics CppHeap::CollectStatistics(cppgc::HeapStatistics::DetailLevel detailLevel)
{
    using Statistics = cppgc::HeapStatistics;
    Statistics stats;
    stats.detail_level = detailLevel;
    Statistics::SpaceStatistics space;
    std::map<std::string_view, size_t> types;
    Optional<uintptr_t> lastPage;
    // BDWGC shares pages with JS and other heaps. Charge only the live
    // payload blocks to this space, including allocator rounding. There
    // is no per-CppHeap page pool, discarded memory or separate free list.
    for (const auto& entry : m_impl->records) {
        auto* record = entry.second;
        auto* object = record->reference.target->object;
        auto allocated = Escargot::V8Operations::allocationSize(object);
        stats.committed_size_bytes += allocated;
        stats.used_size_bytes += record->size;
        if (detailLevel == Statistics::kBrief)
            continue;

        // Group by the page containing the start of the allocation. Count
        // large allocations once, even if they span multiple pages.
        auto pageIndex = m_impl->pageSize ? entry.first / m_impl->pageSize : entry.first;
        if (lastPage != pageIndex) {
            space.page_stats.emplace_back();
            lastPage = pageIndex;
        }
        auto& page = space.page_stats.back();
        page.committed_size_bytes += allocated;
        page.resident_size_bytes += allocated;
        page.used_size_bytes += record->size;

        auto name = record->type->name(object);
        if (name.empty())
            continue;
        auto type = types.try_emplace(name, types.size());
        if (type.second)
            stats.type_names.emplace_back(type.first->first);
        size_t index = type.first->second;
        if (index >= page.object_statistics.size())
            page.object_statistics.resize(index + 1);
        auto& objects = page.object_statistics[index];
        objects.allocated_bytes += record->size;
        ++objects.object_count;
    }
    stats.resident_size_bytes = stats.committed_size_bytes;
    if (detailLevel == Statistics::kDetailed) {
        space.name = "Escargot C++ heap";
        space.committed_size_bytes = stats.committed_size_bytes;
        space.resident_size_bytes = stats.resident_size_bytes;
        space.used_size_bytes = stats.used_size_bytes;
        stats.space_stats.push_back(std::move(space));
    }
    return stats;
}

bool CppHeap::canAttach() const
{
    return !m_isolate && m_impl->state == Impl::State::Active;
}

bool CppHeap::contains(const void* address) const
{
    return m_impl->findRecord(address).has_value();
}

Optional<detail::CppHeapReference*> CppHeap::reference(void* object) const
{
    for (auto pending = m_impl->constructing; pending; pending = pending.value()->next) {
        auto& reference = pending.value()->reference;
        if (reference.target->object == object)
            return &reference;
    }
    auto found = m_impl->records.find(reinterpret_cast<uintptr_t>(object));
    if (found == m_impl->records.end())
        return {};
    return &found->second->reference;
}

void CppHeap::published(const void* address, size_t size, size_t registrations)
{
    if (m_isolate && m_registrations != registrations)
        m_isolate.value()->updateCppHandles(address, size, m_registrations - registrations);
}

void CppHeap::markStart()
{
    for (auto& entry : m_impl->records)
        entry.second->visited = false;
}

void CppHeap::trace(Escargot::Memory::GCMarkingContext& context)
{
    Impl::Marker visitor(*m_impl, context);
    for (auto& entry : m_impl->records) {
        auto* record = entry.second;
        if (!record->visited && context.isMarkedAllocation(record->reference.target->object))
            visitor.enqueue(record);
    }
    visitor.drain();
}

} // namespace v8

namespace cppgc {
AllocationHandle::Allocation::Allocation(AllocationHandle& handle, size_t size, const TypeInfo& type)
    : handle(handle)
{
    using Impl = v8::CppHeap::Impl;
    auto& heap = *handle.m_heap.m_impl;
    if (heap.state == Impl::State::Terminated) {
        v8::detail::Failure::api("MakeGarbageCollected", "C++ heap has terminated");
        std::abort();
    }
    // Hold both allocations through construction. Direct members are scanned
    // conservatively until the completed object's Trace method can run.
    recordStorage = Escargot::Memory::gcMallocAtomic(sizeof(Impl::Record));
    object = Escargot::Memory::gcMalloc(size);
    registrations = handle.m_heap.m_registrations;
    heap.constructing = new (recordStorage) Impl::Record{
        { v8::detail::CppHeapReference::Target{ &handle.m_heap, object } }, &type, size, heap.constructing, false
    };
}

AllocationHandle::Allocation::~Allocation()
{
    auto& pending = handle.m_heap.m_impl->constructing;
    if (pending && pending.value() == recordStorage) {
        // The constructor threw after exposing its wrapper.
        pending.value()->reference.target.reset();
        pending = pending.value()->next;
    }
}

void AllocationHandle::Allocation::publish()
{
    using Impl = v8::CppHeap::Impl;
    auto& heap = *handle.m_heap.m_impl;
    auto* record = static_cast<Impl::Record*>(recordStorage);
    heap.records.emplace(reinterpret_cast<uintptr_t>(object), record);
    heap.constructing = record->next;
    record->next.reset();
    Escargot::Memory::gcRegisterFinalizer(object, Impl::finalize, record);
    handle.m_heap.published(object, record->size, registrations);
}

} // namespace cppgc
