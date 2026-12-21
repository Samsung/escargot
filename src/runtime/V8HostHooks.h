/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_HOST_HOOKS_H
#define ESCARGOT_V8_HOST_HOOKS_H

#include <functional>
#include <random>

namespace Escargot {

class ArrayBuffer;
class Object;
struct V8VMData;

class V8HostHooks {
public:
    class AllocationSection {
    public:
        explicit AllocationSection(ExecutionState& state);
        ~AllocationSection();
        AllocationSection(const AllocationSection&) = delete;
        AllocationSection& operator=(const AllocationSection&) = delete;

    private:
        std::function<void()> m_finish;
    };
    static std::mt19937& randomEngine(ExecutionState& state);
    static Context* createShadowRealm(ExecutionState& state);
    static Optional<String*> boundScriptSource(Object* function);
    static bool isWrapperError(ExecutionState& state, Object* object);
    static std::function<void()> asyncWaitCompletion(ExecutionState& state);
#if defined(ENABLE_THREADING)
    static Value atomicsWait(ExecutionState& state, V8VMData& data, ArrayBuffer* buffer, size_t offset, const Value& expected, double timeout);
#endif
};

} // namespace Escargot
#endif
