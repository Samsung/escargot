/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_COMPAT_INTERNAL_H
#define ESCARGOT_V8_COMPAT_INTERNAL_H

#include "v8.h"
#include "V8Operations.h"
#include <chrono>
#include <map>

namespace v8 {
namespace detail {

// Stored at the start of an atomic allocation. A scanned internal field
// keeps the record alive without making the payload an unconditional root.
struct CppHeapReference {
    struct Target {
        CppHeap* heap;
        void* object;
    };
    Optional<Target> target;
};

void collectCpuSample(CpuProfiles& profiles, Optional<Escargot::ExecutionStateRef*> state, bool manual,
                      std::optional<uint64_t> traceId = std::nullopt, bool idle = false, Optional<CpuProfile*> target = {});

// Isolates and detached C++ heaps share a thread-local collector. The
// last user releases it only if the adapter initialized it.
class RuntimeScope {
public:
    explicit RuntimeScope(bool borrowed = false);
    RuntimeScope(const RuntimeScope&) = delete;
    RuntimeScope& operator=(const RuntimeScope&) = delete;
    ~RuntimeScope();

    bool optimizeForSize() const { return m_optimizeForSize; }
    bool ownsCollectorExclusively() const;

private:
    bool m_optimizeForSize = false;
};

class CallbackStateScope {
public:
    explicit CallbackStateScope(Escargot::ExecutionStateRef* state);
    ~CallbackStateScope();

private:
    Optional<Escargot::ExecutionStateRef*> m_previous;
};

class CompilationTimer {
    using Clock = std::chrono::steady_clock;

public:
    explicit CompilationTimer(int64_t& elapsed)
        : m_elapsed(elapsed)
        , m_start(Clock::now())
    {
    }
    ~CompilationTimer()
    {
        m_elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - m_start).count();
    }

private:
    int64_t& m_elapsed;
    Clock::time_point m_start;
};


using ExtensionTemplates = std::map<std::pair<Extension*, std::string>, Escargot::PersistentRefHolder<Escargot::FunctionTemplateRef>>;
bool installExtensions(Local<Context> context, ExtensionConfiguration* configuration, ExtensionTemplates& templates);
void clearExtensions();

MaybeLocal<Value> formatStack(Escargot::ExecutionStateRef* state, Local<Context> context, Local<Object> error, Local<Object> constructor,
                              const Escargot::GCManagedVector<Escargot::V8Operations::CallSite>& sites,
                              Optional<PrepareStackTraceCallback> callback, bool nested);

struct HeapClass {
    const char* type;
    size_t count;
    size_t size;
};
bool hasNativeWrapper(Escargot::ObjectRef* object);
void visitHeapObject(Escargot::ObjectRef* object, Escargot::V8Operations::HeapVisitor& visitor);
struct HeapMeasurement {
    std::vector<size_t> sizes;
    size_t shared = 0;
    std::vector<HeapClass> classes;
};
HeapMeasurement measureReachable(const std::vector<Local<Context>>& contexts, const std::vector<Escargot::ValueRef*>& roots = {});
size_t trackedClassCount();

void attachScriptOrigin(Escargot::ScriptRef* script, const ScriptOrigin* origin);
ScriptOrigin scriptOrigin(Isolate* isolate, Escargot::ScriptRef* script);

using Operation = Escargot::ValueRef* (*)(Escargot::ExecutionStateRef*, void*);
Optional<Escargot::ValueRef*> evaluateRaw(Local<Context> context, Operation action, void* data);

template <typename F>
Optional<Escargot::ValueRef*> evaluate(Local<Context> context, F action)
{
    return evaluateRaw(context, [](Escargot::ExecutionStateRef* state, void* data) -> Escargot::ValueRef* { return (*static_cast<F*>(data))(state); }, &action);
}

template <typename T, typename F>
MaybeLocal<T> evaluateLocal(Local<Context> context, F action)
{
    auto result = evaluate(context, action);
    if (!result)
        return {};
    return context->GetIsolate()->wrapValue(result.value()).template As<T>();
}

template <typename F>
Maybe<bool> evaluateBoolean(Local<Context> context, F action)
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        return Escargot::ValueRef::create(action(state));
    });
    if (!result)
        return {};
    return Just(result.value()->asBoolean());
}

} // namespace detail
} // namespace v8
#endif
