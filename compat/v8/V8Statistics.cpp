/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8Statistics.h"
#include "V8Operations.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstdio>

namespace v8 {
namespace detail {

namespace {
std::atomic<bool> logTimers{ false };
std::atomic<bool> runtimeCalls{ false };
std::atomic<bool> verboseGC{ false };
std::atomic<bool> slowHistograms{ false };

struct Dispatch {
    explicit Dispatch(bool& active)
        : flag(active)
    {
        flag = true;
    }
    ~Dispatch() { flag = false; }
    bool& flag;
};
} // namespace

static int64_t clockMicros()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void IsolateMetrics::begin(int reason, Isolate::Priority priority, Id context)
{
    // MARK_START can be repeated after an abandoned incremental slice.
    auto& cycle = current.emplace();
    cycle.start = clockMicros();
    if (delivery) {
        cycle.reason = reason;
        cycle.priority = priority;
        cycle.context = context;
        cycle.objectsBefore = Escargot::Memory::allocatedHeapSize();
        cycle.capacityBefore = Escargot::Memory::heapSize();
    }
}

void IsolateMetrics::marked()
{
    if (current && delivery)
        current->marked = clockMicros();
}

void IsolateMetrics::reclaim()
{
    if (current && delivery)
        current->reclaim = clockMicros();
}

void IsolateMetrics::end()
{
    if (!current)
        return;
    auto& cycle = current.value();
    cycle.end = clockMicros();
    atomicMicros += cycle.end - cycle.start;
    if (delivery) {
        cycle.objectsAfter = Escargot::Memory::allocatedHeapSize();
        cycle.capacityAfter = Escargot::Memory::heapSize();
        // Bound the queue during a long, uninterrupted guest call. Preserve
        // the most recent sample and account for all pauses in LongTaskStats.
        if (delivery->count < delivery->pending.size())
            ++delivery->count;
        delivery->pending[delivery->count - 1] = cycle;
    }
    current.reset();
}

static metrics::GarbageCollectionSizes collectionSizes(int64_t before, int64_t after)
{
    return { before, after, std::max<int64_t>(0, before - after) };
}

void IsolateMetrics::dispatch()
{
    if (!delivery || dispatching)
        return;
    Dispatch scope(dispatching);
#if defined(ENABLE_WASM)
    if (!delivery->wasm.empty())
        dispatchWasm();
#endif
    if (!delivery || !delivery->count)
        return;
    auto recorder = delivery->recorder;
    // A host may collect again or replace the recorder from a callback.
    auto first = delivery->pending.begin();
    std::vector<Cycle> events(first, first + delivery->count);
    delivery->count = 0;
    for (const auto& cycle : events) {
        if (!delivery || delivery->recorder != recorder)
            break;
        metrics::GarbageCollectionFullCycle event;
        event.reason = cycle.reason;
        event.priority = cycle.priority;
        event.objects = collectionSizes(cycle.objectsBefore, cycle.objectsAfter);
        event.memory = collectionSizes(cycle.capacityBefore, cycle.capacityAfter);
        auto& phases = event.total;
        phases.total_wall_clock_duration_in_us = cycle.end - cycle.start;
        if (cycle.marked >= cycle.start)
            phases.mark_wall_clock_duration_in_us = cycle.marked - cycle.start;
        if (cycle.reclaim >= cycle.start)
            phases.sweep_wall_clock_duration_in_us = cycle.end - cycle.reclaim;
        event.main_thread = event.main_thread_atomic = phases;
        if (cycle.objectsBefore)
            event.collection_rate_in_percent = static_cast<double>(event.objects.bytes_freed) / cycle.objectsBefore;
        if (phases.total_wall_clock_duration_in_us) {
            event.efficiency_in_bytes_per_us = static_cast<double>(event.objects.bytes_freed) / phases.total_wall_clock_duration_in_us;
            event.main_thread_efficiency_in_bytes_per_us = event.efficiency_in_bytes_per_us;
        }
        recorder->AddMainThreadEvent(event, cycle.context);
    }
}

#if defined(ENABLE_WASM)
void IsolateMetrics::dispatchWasm()
{
    auto recorder = delivery->recorder;
    auto pending = std::move(delivery->wasm);
    for (const auto& [context, event] : pending) {
        if (!delivery || delivery->recorder != recorder)
            break;
        if (event.kind == Escargot::V8WasmActivity::Kind::Instance) {
            metrics::WasmModuleInstantiated instance;
            instance.async = event.async;
            instance.success = event.success;
            instance.imported_function_count = event.functions;
            instance.wall_clock_duration_in_us = event.duration;
            recorder->AddMainThreadEvent(instance, context);
            continue;
        }
        // Walrus decodes and compiles in one call. Both events describe
        // that interval. The C API does not expose a generated code size.
        metrics::WasmModuleDecoded decoded(event.async, event.streamed, event.success, event.moduleBytes, event.functions, event.duration);
        recorder->AddMainThreadEvent(decoded, context);
        if (!event.success || event.cached || !delivery || delivery->recorder != recorder)
            continue;
        metrics::WasmModuleCompiled compiled;
        compiled.async = event.async;
        compiled.streamed = event.streamed;
        compiled.success = true;
        compiled.wall_clock_duration_in_us = event.duration;
        recorder->AddMainThreadEvent(compiled, context);
    }
}
#endif

void IsolateMetrics::dispose()
{
    if (delivery) {
        auto old = std::move(delivery);
#if defined(ENABLE_WASM)
        if (old->modules)
            old->recorder->AddThreadSafeEvent(metrics::WasmModulesPerIsolate{ old->modules });
#endif
        old->recorder->NotifyIsolateDisposal();
    }
}

bool RuntimeStats::setFlag(const std::string& flag)
{
    if (flag.compare(0, 2, "--") != 0)
        return false;
    bool enable = flag.compare(0, 4, "--no") != 0;
    auto option = flag.substr(enable ? 2 : flag[4] == '-' ? 5
                                                          : 4);
    if (option == "log-timer-events")
        logTimers = enable;
    else if (option == "runtime-call-stats" || option == "rcs")
        runtimeCalls = enable;
    else if (option == "slow-histograms")
        slowHistograms = enable;
    else if (option == "trace-gc-verbose")
        verboseGC = enable;
    else
        return false;
    return true;
}

void RuntimeStats::resetFlags()
{
    logTimers = false;
    runtimeCalls = false;
    verboseGC = false;
    slowHistograms = false;
}

bool RuntimeStats::enabled()
{
    return runtimeCalls || verboseGC;
}

void RuntimeStats::setLookup(CounterLookupCallback callback)
{
    m_lookup = callback;
    m_counters.clear();
    ++m_revision;
}

void RuntimeStats::setFactory(CreateHistogramCallback callback)
{
    m_create = callback;
    m_histograms.clear();
    ++m_revision;
}

// Host-owned counter slots, including unavailable counters, stay cached
// until the lookup changes. The callback may itself replace the lookup.
Optional<int*> RuntimeStats::counter(const char* name)
{
    auto lookup = m_lookup.unwrap();
    if (!lookup)
        return {};
    auto it = m_counters.find(name);
    if (it != m_counters.end())
        return it->second;
    size_t revision = m_revision;
    auto* slot = lookup(name);
    if (revision != m_revision)
        return {};
    auto& result = m_counters[name];
    if (slot)
        result = slot;
    return result;
}

// Retry missing histograms on the next measurement. Do not deliver an
// old sample to a new factory if the host changes it inside a timer.
void RuntimeStats::prepare(const char* name, int min, int max, size_t buckets)
{
    auto create = m_create.unwrap();
    if (!create || m_histograms.find(name) != m_histograms.end())
        return;
    size_t revision = m_revision;
    auto* handle = create(name, min, max, buckets);
    if (handle && revision == m_revision)
        m_histograms.emplace(name, handle);
}

void RuntimeStats::sample(const char* name, size_t value)
{
    auto it = m_histograms.find(name);
    if (it != m_histograms.end()) {
        if (auto add = addSample.unwrap())
            add(it->second, static_cast<int>(std::min<size_t>(value, INT_MAX)));
    }
}

void RuntimeStats::event(const char* name, bool start)
{
    if (logTimers) {
        if (auto notify = logger.unwrap())
            notify(name, start ? kStart : kEnd);
    }
}

bool RuntimeStats::activity(void* data, Kind kind, bool start, int64_t micros)
{
    auto& stats = *static_cast<RuntimeStats*>(data);
    if (stats.m_dispatching)
        return false;
    if (start && !runtimeCalls && !(logTimers && stats.logger.unwrap())
        && !(kind == Kind::Script && stats.m_lookup.unwrap())
        && !((kind != Kind::Execute || slowHistograms) && stats.m_create.unwrap()))
        return false;
    Dispatch guard(stats.m_dispatching);
    stats.record(kind, start, micros);
    return true;
}

void RuntimeStats::record(Kind kind, bool start, int64_t micros)
{
    if (!start && runtimeCalls) {
        auto& total = m_totals[static_cast<size_t>(kind)];
        ++total.calls;
        total.micros += micros;
    }
    auto measure = [&](const char* name, int max = 1000000, bool log = true) {
        if (start)
            prepare(name, 0, max);
        else
            sample(name, micros);
        if (log)
            event(name, start);
    };
    switch (kind) {
    case Kind::Script:
        if (start) {
            measure("V8.CompileScriptMicroSeconds");
            auto misses = counter("c:V8.CompilationCacheMisses");
            if (misses && *misses.value() < INT_MAX)
                ++*misses.value();
            event("V8.CompileCode", true);
        }
        measure("V8.CompileMicroSeconds");
        if (!start) {
            event("V8.CompileCode", false);
            measure("V8.CompileScriptMicroSeconds");
        }
        break;
    case Kind::Eval:
    case Kind::Lazy:
        if (start)
            event("V8.CompileCode", true);
        if (kind == Kind::Eval)
            measure("V8.CompileEvalMicroSeconds");
        else
            measure("V8.CompileLazyMicroSeconds", 10000000, false);
        if (!start)
            event("V8.CompileCode", false);
        break;
    case Kind::Execute:
        if (slowHistograms) {
            if (start)
                prepare("V8.ExecuteMicroSeconds", 0, 1000000);
            else if (m_histograms.count("V8.ExecuteMicroSeconds")) {
                longTaskExecute += micros;
                sample("V8.ExecuteMicroSeconds", micros);
            }
        }
        event(start ? "V8.Execute" : "V8.ExecuteMicroSeconds", start);
        event(start ? "V8.ExecuteMicroSeconds" : "V8.Execute", start);
        break;
    case Kind::LowMemory:
        if (start)
            prepare("V8.GCLowMemoryNotification", 0, 10000);
        else
            sample("V8.GCLowMemoryNotification", micros / 1000);
        event("V8.GCLowMemoryNotification", start);
        break;
    case Kind::Count:
        break;
    }
}

void RuntimeStats::afterGC()
{
    if (m_dispatching || (!m_create.unwrap() && !m_lookup.unwrap() && !verboseGC))
        return;
    Dispatch guard(m_dispatching);
    size_t capacity, free;
    Escargot::V8Operations::heapUsage(capacity, free);
    size_t used = capacity - free;
    if (auto alive = counter("c:V8.AliveAfterLastGC"))
        *alive.value() = static_cast<int>(std::min<size_t>(used, INT_MAX));
    m_peakCommitted = std::max(m_peakCommitted, capacity);
    auto memory = [&](const char* name, size_t bytes) {
        prepare(name, 1000, 500000);
        sample(name, bytes / 1024);
    };
    memory("V8.MemoryHeapSampleTotalCommitted", capacity);
    memory("V8.MemoryHeapSampleMaximumCommitted", m_peakCommitted);
    memory("V8.MemoryHeapSampleTotalUsed", used);
    if (verboseGC) {
        std::fprintf(stderr, "Escargot heap %zu KiB used, %zu KiB committed\n", used / 1024, capacity / 1024);
        if (auto readExternal = external.unwrap())
            std::fprintf(stderr, "External memory global %zu KB\n", readExternal() / 1024);
    }
}

void RuntimeStats::dump()
{
    const char* names[] = { "CompileScript", "CompileEval", "CompileLazy", "Execute", "GCLowMemoryNotification" };
    static_assert(sizeof(names) / sizeof(names[0]) == static_cast<size_t>(Kind::Count));
    for (size_t i = 0; i < m_totals.size(); ++i) {
        auto& total = m_totals[i];
        if (total.calls)
            std::fprintf(stdout, "%s %.3f ms %llu calls\n", names[i], total.micros / 1000.0, static_cast<unsigned long long>(total.calls));
        total = {};
    }
}

} // namespace detail
} // namespace v8
