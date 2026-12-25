/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_METRICS_H
#define ESCARGOT_V8_METRICS_H

#include "v8.h"

namespace v8 {
namespace metrics {

// A negative value denotes a phase or measurement the collector does not report.
struct GarbageCollectionPhases {
    int64_t total_wall_clock_duration_in_us = -1;
    int64_t compact_wall_clock_duration_in_us = -1;
    int64_t mark_wall_clock_duration_in_us = -1;
    int64_t sweep_wall_clock_duration_in_us = -1;
    int64_t weak_wall_clock_duration_in_us = -1;
};

struct GarbageCollectionSizes {
    int64_t bytes_before = -1;
    int64_t bytes_after = -1;
    int64_t bytes_freed = -1;
};

struct GarbageCollectionFullCycle {
    int reason = -1;
    Optional<Isolate::Priority> priority;
    GarbageCollectionPhases total, total_cpp;
    GarbageCollectionPhases main_thread, main_thread_cpp;
    GarbageCollectionPhases main_thread_atomic, main_thread_atomic_cpp;
    GarbageCollectionPhases main_thread_incremental, main_thread_incremental_cpp;
    GarbageCollectionSizes objects, objects_cpp;
    GarbageCollectionSizes memory, memory_cpp;
    double collection_rate_in_percent = -1;
    double collection_rate_cpp_in_percent = -1;
    double efficiency_in_bytes_per_us = -1;
    double efficiency_cpp_in_bytes_per_us = -1;
    double main_thread_efficiency_in_bytes_per_us = -1;
    double main_thread_efficiency_cpp_in_bytes_per_us = -1;
    double collection_weight_in_percent = -1;
    double collection_weight_cpp_in_percent = -1;
    double main_thread_collection_weight_in_percent = -1;
    double main_thread_collection_weight_cpp_in_percent = -1;
    int64_t incremental_marking_start_stop_wall_clock_duration_in_us = -1;
};

struct GarbageCollectionFullMainThreadIncrementalMark {
    int64_t wall_clock_duration_in_us = -1;
    int64_t cpp_wall_clock_duration_in_us = -1;
};

struct GarbageCollectionFullMainThreadIncrementalSweep {
    int64_t wall_clock_duration_in_us = -1;
    int64_t cpp_wall_clock_duration_in_us = -1;
};

template <typename Event>
struct GarbageCollectionBatchedEvents {
    std::vector<Event> events;
};

using GarbageCollectionFullMainThreadBatchedIncrementalMark = GarbageCollectionBatchedEvents<GarbageCollectionFullMainThreadIncrementalMark>;
using GarbageCollectionFullMainThreadBatchedIncrementalSweep = GarbageCollectionBatchedEvents<GarbageCollectionFullMainThreadIncrementalSweep>;

struct GarbageCollectionYoungCycle {
    int reason = -1;
    Optional<Isolate::Priority> priority;
    int64_t total_wall_clock_duration_in_us = -1;
    int64_t main_thread_wall_clock_duration_in_us = -1;
    double collection_rate_in_percent = -1;
    double efficiency_in_bytes_per_us = -1;
    double main_thread_efficiency_in_bytes_per_us = -1;
};

struct WasmModuleDecoded {
    WasmModuleDecoded() = default;
    WasmModuleDecoded(bool async, bool streamed, bool success, size_t bytes, size_t functions, int64_t duration)
        : async(async)
        , streamed(streamed)
        , success(success)
        , module_size_in_bytes(bytes)
        , function_count(functions)
        , wall_clock_duration_in_us(duration)
    {
    }
    bool async = false;
    bool streamed = false;
    bool success = false;
    size_t module_size_in_bytes = 0;
    size_t function_count = 0;
    int64_t wall_clock_duration_in_us = -1;
    int64_t wall_clock_time_in_us = -1;
};

struct WasmModuleCompiled {
    WasmModuleCompiled() = default;
    WasmModuleCompiled(bool async, bool streamed, bool cached, bool deserialized, bool lazy,
                       bool success, size_t bytes, size_t bailouts, int64_t duration)
        : async(async)
        , streamed(streamed)
        , cached(cached)
        , deserialized(deserialized)
        , lazy(lazy)
        , success(success)
        , code_size_in_bytes(bytes)
        , liftoff_bailout_count(bailouts)
        , wall_clock_duration_in_us(duration)
    {
    }
    bool async = false;
    bool streamed = false;
    bool cached = false;
    bool deserialized = false;
    bool lazy = false;
    bool success = false;
    size_t code_size_in_bytes = 0;
    size_t liftoff_bailout_count = 0;
    int64_t wall_clock_duration_in_us = -1;
    int64_t wall_clock_time_in_us = -1;
};

struct WasmModuleInstantiated {
    bool async = false;
    bool success = false;
    size_t imported_function_count = 0;
    int64_t wall_clock_duration_in_us = -1;
    int64_t wall_clock_time_in_us = -1;
};

struct WasmModuleTieredUp {
    bool lazy = false;
    size_t code_size_in_bytes = 0;
    int64_t wall_clock_time_in_us = -1;
    int64_t wall_clock_duration_in_us = -1;
};

struct WasmModulesPerIsolate {
    size_t count = 0;
};

class Recorder {
public:
    class ContextId {
    public:
        ContextId() = default;
#if defined(ESCARGOT_V8_COMPAT_COBALT)
        static const ContextId Empty() { return {}; }
#else
        static ContextId Empty() { return {}; }
#endif
        bool IsEmpty() const { return !m_id; }
        bool operator==(const ContextId& other) const { return m_id == other.m_id; }
        bool operator!=(const ContextId& other) const { return !(*this == other); }

    private:
        explicit ContextId(uintptr_t id)
            : m_id(id)
        {
        }
        friend class Recorder;
        uintptr_t m_id = 0;
    };

    virtual ~Recorder() = default;
    virtual void AddMainThreadEvent(const GarbageCollectionFullCycle&, ContextId) {}
    virtual void AddMainThreadEvent(const GarbageCollectionFullMainThreadIncrementalMark&, ContextId) {}
    virtual void AddMainThreadEvent(const GarbageCollectionFullMainThreadIncrementalSweep&, ContextId) {}
    virtual void AddMainThreadEvent(const GarbageCollectionFullMainThreadBatchedIncrementalMark&, ContextId) {}
    virtual void AddMainThreadEvent(const GarbageCollectionFullMainThreadBatchedIncrementalSweep&, ContextId) {}
    virtual void AddMainThreadEvent(const GarbageCollectionYoungCycle&, ContextId) {}
    virtual void AddMainThreadEvent(const WasmModuleDecoded&, ContextId) {}
    virtual void AddMainThreadEvent(const WasmModuleCompiled&, ContextId) {}
    virtual void AddMainThreadEvent(const WasmModuleInstantiated&, ContextId) {}
    virtual void AddMainThreadEvent(const WasmModuleTieredUp&, ContextId) {}
    virtual void AddThreadSafeEvent(const WasmModulesPerIsolate&) {}
    virtual void NotifyIsolateDisposal() {}

    static ContextId GetContextId(Local<Context> context);
    static MaybeLocal<Context> GetContext(Isolate* isolate, ContextId id);
};

struct LongTaskStats {
    static void Reset(Isolate* isolate);
    static LongTaskStats Get(Isolate* isolate);

    int64_t gc_full_atomic_wall_clock_duration_us = 0;
    int64_t gc_full_incremental_wall_clock_duration_us = 0;
    int64_t gc_young_wall_clock_duration_us = 0;
    int64_t v8_execute_us = 0;
};

} // namespace metrics
} // namespace v8

#endif
