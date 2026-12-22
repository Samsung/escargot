/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_STATISTICS_H
#define ESCARGOT_V8_STATISTICS_H

#include "v8.h"
#include "v8-metrics.h"
#include "V8Activity.h"
#include <array>
#include <map>

namespace v8 {
namespace detail {

struct IsolateMetrics {
    using Id = metrics::Recorder::ContextId;
    struct Cycle {
        Id context;
        Isolate::Priority priority;
        int reason;
        int64_t start;
        int64_t marked;
        int64_t reclaim;
        int64_t end;
        int64_t objectsBefore;
        int64_t objectsAfter;
        int64_t capacityBefore;
        int64_t capacityAfter;
    };

    // Collector listeners run under the allocation lock. Defer allocation
    // and host calls until the outer API call returns to the embedder.
    struct Delivery {
        std::shared_ptr<metrics::Recorder> recorder;
        std::array<Cycle, 64> pending;
        size_t count = 0;
#if defined(ENABLE_WASM)
        std::vector<std::pair<Id, Escargot::V8WasmActivity>> wasm;
        size_t modules = 0;
#endif
    };

    void begin(int reason, Isolate::Priority priority, Id context);
    void marked();
    void reclaim();
    void end();
    void dispatch();
#if defined(ENABLE_WASM)
    void dispatchWasm();
#endif
    void dispose();

    std::unique_ptr<Delivery> delivery;
    bool dispatching = false;
    int64_t atomicMicros = 0;
    Optional<Cycle> current;
};

struct RuntimeStats {
    using Kind = Escargot::V8Activity::Kind;
    struct Total {
        uint64_t calls = 0;
        uint64_t micros = 0;
    };

    static bool setFlag(const std::string& flag);
    static void resetFlags();
    static bool enabled();
    static bool activity(void* data, Kind kind, bool start, int64_t micros);

    void setLookup(CounterLookupCallback callback);
    void setFactory(CreateHistogramCallback callback);
    void afterGC();
    int64_t longTaskExecute = 0;
    void dump();

    PointerField<std::remove_pointer_t<AddHistogramSampleCallback>> addSample;
    PointerField<std::remove_pointer_t<LogEventCallback>> logger;
    PointerField<std::remove_pointer_t<Isolate::GetExternallyAllocatedMemoryInBytesCallback>> external;

private:
    Optional<int*> counter(const char* name);
    void prepare(const char* name, int min, int max, size_t buckets = 50);
    void record(Kind kind, bool start, int64_t micros);
    void event(const char* name, bool start);
    void sample(const char* name, size_t value);

    PointerField<std::remove_pointer_t<CounterLookupCallback>> m_lookup;
    PointerField<std::remove_pointer_t<CreateHistogramCallback>> m_create;
    std::map<std::string, Optional<int*>, std::less<>> m_counters;
    std::map<std::string, void*, std::less<>> m_histograms;
    std::array<Total, static_cast<size_t>(Kind::Count)> m_totals{};
    size_t m_revision = 0;
    size_t m_peakCommitted = 0;
    bool m_dispatching = false;
};

} // namespace detail
} // namespace v8

#endif
