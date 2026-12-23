/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8-cppgc.h"
#include "v8-platform.h"
#include "cppgc/persistent.h"
#include "V8CompatInternal.h"

#include <map>
#include <mutex>

namespace cppgc {
namespace internal {
// The collector owns the base slot and clears weak links before finalizers.
// Retain the adjustment separately so even a non-leading mixin points to the
// right subobject without keeping an interior pointer on the native stack.
struct PersistentSlot {
    PersistentSlot(uint8_t* base, size_t offset, bool weak)
        : root(base)
        , offset(offset)
    {
        if (weak)
            root.setWeak();
        std::lock_guard<std::mutex> guard(lock);
        next = first;
        if (next)
            next.value()->previous = this;
        first = this;
        ++registrations;
    }

    ~PersistentSlot()
    {
        std::lock_guard<std::mutex> guard(lock);
        if (previous)
            previous.value()->next = next;
        else
            first = next;
        if (next)
            next.value()->previous = previous;
    }

    // Explicit shutdown and constructor unwinding bypass normal GC.
    // Detach only the slots that belong to the objects being discarded.
    template <typename Predicate>
    static void invalidate(Predicate matches)
    {
        std::lock_guard<std::mutex> guard(lock);
        for (auto slot = first; slot; slot = slot.value()->next) {
            auto& root = slot.value()->root;
            v8::internal::Optional<uint8_t*> base(root.get());
            if (base.unwrap() && matches(base.unwrap()))
                root.reset(nullptr);
        }
    }

    Escargot::PersistentRefHolder<uint8_t> root;
    size_t offset;
    v8::Optional<PersistentSlot*> previous;
    v8::Optional<PersistentSlot*> next;
    // Persistent handles are created on the owning heap's thread.
    static thread_local size_t registrations;
    static std::mutex lock;
    static v8::Optional<PersistentSlot*> first;
};
thread_local size_t PersistentSlot::registrations = 0;
std::mutex PersistentSlot::lock;
v8::Optional<PersistentSlot*> PersistentSlot::first;

PersistentBase::PersistentBase() = default;
PersistentBase::PersistentBase(PersistentBase&&) noexcept = default;
PersistentBase& PersistentBase::operator=(PersistentBase&&) noexcept = default;
PersistentBase::~PersistentBase() = default;

void PersistentBase::assign(v8::internal::Optional<const void*> value, bool weak)
{
    if (!value.unwrap()) {
        m_slot.reset();
        return;
    }
    if (get().unwrap() == value.unwrap())
        return;
    auto base = Escargot::V8Operations::allocationBase(value.unwrap());
    if (!base) {
        v8::detail::Failure::api("cppgc::Persistent", "Expected a managed object");
        return;
    }
    auto offset = reinterpret_cast<uintptr_t>(value.unwrap()) - reinterpret_cast<uintptr_t>(base.value());
    m_slot = std::make_unique<PersistentSlot>(base.value(), offset, weak);
}

v8::internal::Optional<void*> PersistentBase::get() const
{
    if (!m_slot)
        return {};
    v8::internal::Optional<uint8_t*> base(m_slot->root.get());
    if (!base.unwrap())
        return {};
    return v8::internal::Optional<void*>(base.unwrap() + m_slot->offset);
}
} // namespace internal
} // namespace cppgc

namespace v8 {

struct CppHeap::Impl final : Escargot::Memory::GCMarkingListener {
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
    // Spaces partition the live allocations by type on BDWGC's shared,
    // nonmoving heap. Only publish counters after a completed mark.
    struct CustomSpace {
        size_t markedBytes = 0;
        size_t lastGCBytes = 0;
    };
    std::vector<CustomSpace> customSpaces;
    size_t pageSize = 0;
    std::map<uintptr_t, Record*> records;
    // A constructor can register its own JS wrapper. Keep these records
    // discoverable without invoking Trace on a partially initialized object.
    Optional<Record*> constructing;
    enum class State : uint8_t { Active,
                                 Terminating,
                                 Terminated };
    State state = State::Active;
    Optional<detail::RuntimeScope> detachedRuntime;
    bool collecting = false;

    static void markStart(void* data)
    {
        auto* heap = static_cast<Impl*>(data);
        for (auto& entry : heap->records)
            entry.second->visited = false;
        for (auto& space : heap->customSpaces)
            space.markedBytes = 0;
    }

    static void markEnd(void* data)
    {
        for (auto& space : static_cast<Impl*>(data)->customSpaces)
            space.lastGCBytes = space.markedBytes;
    }

    void trace(Escargot::Memory::GCMarkingContext& context) override;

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
                if (auto index = record->type->customSpace)
                    heap.customSpaces[index->value].markedBytes += record->size;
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
    for (size_t i = 0; i < params.custom_spaces.size(); ++i) {
        const auto& space = params.custom_spaces[i];
        if (!space || space->GetCustomSpaceIndex().value != i) {
            detail::Failure::api("CppHeap::Create", "Expected consecutive custom spaces starting at zero");
            return {};
        }
    }
    auto descriptor = params.wrapper_descriptor;
    bool disabled = descriptor.wrappable_type_index == -1 && descriptor.wrappable_instance_index == -1
        && descriptor.embedder_id_for_garbage_collected == WrapperDescriptor::kUnknownEmbedderId;
    if (!disabled && (descriptor.wrappable_type_index < 0 || descriptor.wrappable_instance_index < 0 || descriptor.wrappable_instance_index == descriptor.wrappable_type_index || descriptor.embedder_id_for_garbage_collected == WrapperDescriptor::kUnknownEmbedderId)) {
        detail::Failure::api("CppHeap::Create", "Invalid wrapper descriptor");
        return {};
    }
    auto heap = std::unique_ptr<CppHeap>(new CppHeap(descriptor));
    heap->m_impl->customSpaces.resize(params.custom_spaces.size());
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
    using Slot = cppgc::internal::PersistentSlot;
    auto belongsToHeap = [&](uint8_t* base) {
        return m_impl->records.count(reinterpret_cast<uintptr_t>(base)) != 0;
    };
    Slot::invalidate(belongsToHeap);
    // A finalizer can already be queued. Each record stays with its
    // registration and the callback will observe that the owner is gone.
    while (!m_impl->records.empty()) {
        auto entry = m_impl->records.begin();
        auto* object = entry->second->reference.target->object;
        auto registrations = Slot::registrations;
        Impl::finalize(object, entry->second);
        // Destructors may create new objects and register new roots.
        if (registrations != Slot::registrations) {
            Slot::invalidate([&](uint8_t* base) { return base == object || belongsToHeap(base); });
        }
    }
    m_impl->state = Impl::State::Terminated;
    if (m_impl->detachedRuntime) {
        Escargot::Memory::removeGCEventListener(Escargot::Memory::MARK_START, Impl::markStart, m_impl.get());
        Escargot::Memory::removeGCEventListener(Escargot::Memory::MARK_END, Impl::markEnd, m_impl.get());
        Escargot::Memory::removeGCMarkingListener(m_impl.get());
        m_impl->detachedRuntime.reset();
    }
}

void CppHeap::EnableDetachedGarbageCollectionsForTesting()
{
    if (m_impl->detachedRuntime)
        return;
    if (!canAttach()) {
        detail::Failure::api("CppHeap::EnableDetachedGarbageCollectionsForTesting", "Expected an active, unattached C++ heap");
        return;
    }
    // Without an isolate there is no wrapper pass to drive native tracing.
    // Listen to allocation-driven collections as well as explicit requests.
    m_impl->detachedRuntime.emplace();
    Escargot::Memory::addGCMarkingListener(m_impl.get());
    Escargot::Memory::addGCEventListener(Escargot::Memory::MARK_START, Impl::markStart, m_impl.get());
    Escargot::Memory::addGCEventListener(Escargot::Memory::MARK_END, Impl::markEnd, m_impl.get());
}

void CppHeap::CollectGarbageForTesting(cppgc::EmbedderStackState stackState)
{
    collectForTesting(Isolate::kFullGarbageCollection, stackState);
}

void CppHeap::CollectGarbageInYoungGenerationForTesting(cppgc::EmbedderStackState stackState)
{
    collectForTesting(Isolate::kMinorGarbageCollection, stackState);
}

void CppHeap::collectForTesting(Isolate::GarbageCollectionType type, cppgc::EmbedderStackState stackState)
{
    if (m_isolate) {
        m_isolate.value()->RequestGarbageCollectionForTesting(type, stackState);
        return;
    }
    if (!m_impl->detachedRuntime || m_impl->state != Impl::State::Active) {
        detail::Failure::api("CppHeap::CollectGarbageForTesting", "Enable detached collections or attach the C++ heap");
        return;
    }
    if (m_impl->collecting)
        return;
    // BDWGC performs a full mark for either request. An empty embedder
    // stack says nothing about a host VM, another heap, or unpublished
    // objects held on the stack during construction.
    m_impl->collecting = true;
    if (stackState == cppgc::EmbedderStackState::kNoHeapPointers && !m_impl->constructing
        && m_impl->detachedRuntime->ownsCollectorExclusively())
        Escargot::V8Operations::collectWithoutStackForTesting();
    else
        Escargot::Memory::gc();
    m_impl->collecting = false;
}

cppgc::HeapStatistics CppHeap::CollectStatistics(cppgc::HeapStatistics::DetailLevel detailLevel)
{
    using Statistics = cppgc::HeapStatistics;
    Statistics stats;
    stats.detail_level = detailLevel;
    std::map<std::string_view, size_t> types;
    std::vector<Optional<uintptr_t>> lastPages;
    if (detailLevel == Statistics::kDetailed) {
        auto count = 1 + m_impl->customSpaces.size();
        lastPages.resize(count);
        stats.space_stats.resize(count);
        stats.space_stats.front().name = "Escargot C++ heap";
        for (size_t i = 1; i < count; ++i)
            stats.space_stats[i].name = "CustomSpace" + std::to_string(i - 1);
    }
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

        const auto& custom = record->type->customSpace;
        size_t spaceIndex = custom ? custom->value + 1 : 0;
        auto& space = stats.space_stats[spaceIndex];
        space.committed_size_bytes += allocated;
        space.resident_size_bytes += allocated;
        space.used_size_bytes += record->size;
        auto& lastPage = lastPages[spaceIndex];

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
    return stats;
}

void CppHeap::CollectCustomSpaceStatisticsAtLastGC(std::vector<cppgc::CustomSpaceIndex> spaces,
                                                   std::unique_ptr<CustomSpaceStatisticsReceiver> receiver)
{
    if (!receiver) {
        detail::Failure::api("CppHeap::CollectCustomSpaceStatisticsAtLastGC", "Expected a receiver");
        return;
    }
    // A receiver can itself initiate another collection. Snapshot all
    // requested counts before invoking it, including repeated indices.
    std::vector<size_t> bytes;
    bytes.reserve(spaces.size());
    for (auto index : spaces) {
        if (index.value >= m_impl->customSpaces.size()) {
            detail::Failure::api("CppHeap::CollectCustomSpaceStatisticsAtLastGC", "Unknown custom space");
            return;
        }
        bytes.push_back(m_impl->customSpaces[index.value].lastGCBytes);
    }
    for (size_t i = 0; i < spaces.size(); ++i)
        receiver->AllocatedBytes(spaces[i], bytes[i]);
}

bool CppHeap::canAttach() const
{
    return !m_isolate && !m_impl->detachedRuntime && m_impl->state == Impl::State::Active;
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
    Impl::markStart(m_impl.get());
}

void CppHeap::markEnd()
{
    Impl::markEnd(m_impl.get());
}

void CppHeap::trace(Escargot::Memory::GCMarkingContext& context)
{
    m_impl->trace(context);
}

void CppHeap::Impl::trace(Escargot::Memory::GCMarkingContext& context)
{
    Marker visitor(*this, context);
    for (auto& entry : records) {
        auto* record = entry.second;
        if (!record->visited && context.isMarkedAllocation(record->reference.target->object))
            visitor.enqueue(record);
    }
    visitor.drain();
}

} // namespace v8

namespace cppgc {
thread_local v8::internal::Optional<AllocationHandle::Construction*> AllocationHandle::Construction::current;

AllocationHandle::Construction::Construction()
    : previous(current)
{
    current = v8::internal::Optional<Construction*>(this);
}

AllocationHandle::Construction::~Construction()
{
    current = previous;
}

void* AllocationHandle::Construction::allocate(AllocationHandle& handle, size_t size, const TypeInfo& type)
{
    if (auto* frame = current.unwrap(); frame && !frame->allocation)
        return frame->allocation.emplace(handle, size, type).object;
    v8::detail::Failure::api("MakeGarbageCollected", "Expected one allocation per construction");
    std::abort();
}

void AllocationHandle::Construction::publish(const void* object)
{
    if (auto* frame = current.unwrap(); frame && frame->allocation && frame->allocation->object == object) {
        frame->allocation->publish();
        frame->allocation.reset();
        return;
    }
    v8::detail::Failure::api("MarkObjectAsFullyConstructed", "Expected the pending allocation");
    std::abort();
}

AllocationHandle::Allocation::Allocation(AllocationHandle& handle, size_t size, const TypeInfo& type)
    : handle(handle)
{
    using Impl = v8::CppHeap::Impl;
    auto& heap = *handle.m_heap.m_impl;
    if (heap.state == Impl::State::Terminated) {
        v8::detail::Failure::api("MakeGarbageCollected", "C++ heap has terminated");
        std::abort();
    }
    if (type.customSpace && type.customSpace->value >= heap.customSpaces.size()) {
        v8::detail::Failure::api("MakeGarbageCollected", "Custom space is not registered on this heap");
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
        internal::PersistentSlot::invalidate([&](uint8_t* base) { return base == object; });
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
