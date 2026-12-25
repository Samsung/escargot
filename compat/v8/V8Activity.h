/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_ACTIVITY_H
#define ESCARGOT_V8_ACTIVITY_H

#include <EscargotPublic.h>
#include <chrono>
#include <cstdint>

namespace Escargot {

class Context;

#if defined(ENABLE_WASM)
class ExecutionState;

struct V8WasmActivity {
    enum class Kind { Module,
                      Instance };
    using Listener = void (*)(ExecutionStateRef*, const V8WasmActivity&);

    explicit V8WasmActivity(ExecutionState& state);
    explicit operator bool() const { return m_active; }
    void finish(ExecutionState& state, Kind operation, bool succeeded);

    Kind kind = Kind::Module;
    bool async = false;
    bool streamed = false;
    bool cached = false;
    bool success = false;
    size_t moduleBytes = 0;
    size_t functions = 0;
    int64_t duration = 0;

private:
    bool m_active = false;
    std::chrono::steady_clock::time_point m_start;
};
#endif

// Shared by the compiler and the adapter. Keep timing off the normal path
// until an embedder asks the owning VM for statistics.
class ESCARGOT_EXPORT V8Activity {
public:
    enum class Kind { Script,
                      Eval,
                      Lazy,
                      Execute,
                      LowMemory,
                      Count };
    using Listener = bool (*)(void*, Kind, bool, int64_t);

    V8Activity(Context* context, Kind kind);
    V8Activity(VMInstanceRef* vm, Kind kind);
    ~V8Activity();
    V8Activity(const V8Activity&) = delete;
    V8Activity& operator=(const V8Activity&) = delete;

private:
    using Clock = std::chrono::steady_clock;
    VMInstanceRef* m_vm;
    Kind m_kind;
    bool m_active = false;
    Clock::time_point m_start;
};

} // namespace Escargot

#endif
