/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8-cppgc.h"

#include <map>

namespace v8 {

struct CppHeap::Impl {
    // This table is outside the managed heap. A wrapper or another native
    // object must reach the payload before Trace() can visit its members.
    struct Record {
        Optional<Impl*> owner;
        cppgc::AllocationHandle::TraceCallback trace;
        cppgc::AllocationHandle::DestroyCallback destroy;
        void* object;
        size_t size;
        Optional<Record*> next;
        bool visited;
    };
    std::map<uintptr_t, Record*> records;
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
        if (record->owner) {
            record->owner.value()->records.erase(reinterpret_cast<uintptr_t>(object));
            record->owner.reset();
            record->destroy(object);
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
                context.markAllocation(record.value()->object);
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
                record->trace(record->object, this);
            }
        }

        Impl& heap;
        Escargot::Memory::GCMarkingContext& context;
        Optional<Record*> pending;
    };
};

std::unique_ptr<CppHeap> CppHeap::Create(Platform*, const CppHeapCreateParams& params)
{
    if (!params.custom_spaces.empty()) {
        detail::Failure::api("CppHeap::Create", "Custom allocation spaces are unavailable");
        return {};
    }
    return std::unique_ptr<CppHeap>(new CppHeap());
}

CppHeap::CppHeap()
    : m_impl(new Impl())
    , m_allocation(*this)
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
    m_impl->state = Impl::State::Terminating;
    // A finalizer can already be queued. Each record stays with its
    // registration and the callback will observe that the owner is gone.
    while (!m_impl->records.empty()) {
        auto entry = m_impl->records.begin();
        Impl::finalize(entry->second->object, entry->second);
    }
    m_impl->state = Impl::State::Terminated;
}

bool CppHeap::canAttach() const
{
    return !m_isolate && m_impl->state == Impl::State::Active;
}

bool CppHeap::contains(const void* address) const
{
    return m_impl->findRecord(address).has_value();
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
        if (!record->visited && context.isMarkedAllocation(record->object))
            visitor.enqueue(record);
    }
    visitor.drain();
}

} // namespace v8

namespace cppgc {
AllocationHandle::Allocation AllocationHandle::allocate(size_t size)
{
    if (m_heap.m_impl->state == v8::CppHeap::Impl::State::Terminated) {
        v8::detail::Failure::api("MakeGarbageCollected", "C++ heap has terminated");
        std::abort();
    }
    // A constructor may allocate children and then trigger collection
    // before it is safe to call Trace on the parent. Scan in-object
    // pointers conservatively from the moment storage is allocated.
    // Reserve the record as well. After construction, publish the
    // object's Trace callback before making another managed allocation.
    // Members in external storage are visible only through that callback.
    void* record = Escargot::Memory::gcMallocAtomic(sizeof(v8::CppHeap::Impl::Record));
    return { Escargot::Memory::gcMalloc(size), record, m_heap.m_registrations };
}

void AllocationHandle::publish(Allocation allocation, size_t size, TraceCallback trace, DestroyCallback destroy)
{
    using Impl = v8::CppHeap::Impl;
    auto& heap = *m_heap.m_impl;
    auto* object = allocation.object;
    auto* record = new (allocation.recordStorage) Impl::Record{
        &heap, trace, destroy, object, size, {}, false
    };
    heap.records.emplace(reinterpret_cast<uintptr_t>(object), record);
    Escargot::Memory::gcRegisterFinalizer(object, Impl::finalize, record);
    m_heap.published(object, size, allocation.registrations);
}

} // namespace cppgc
