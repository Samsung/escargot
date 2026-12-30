/*
 * Copyright (c) 2017-present Samsung Electronics Co., Ltd
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301
 *  USA
 */

#ifndef __EscargotJob__
#define __EscargotJob__

#include "SandBox.h"
#include "runtime/PromiseObject.h"

namespace Escargot {

class ExecutionState;
class FinalizationRegistryObject;

#if defined(ESCARGOT_V8_COMPAT)
struct V8ContinuationData;
#endif

class Job : public gc {
public:
    virtual ~Job() {}

    virtual SandBox::SandBoxResult run() = 0;
#if defined(ESCARGOT_V8_COMPAT)
    virtual bool isMicrotask() const { return true; }
#endif
    Context* relatedContext() const
    {
        return m_relatedContext;
    }

#if defined(ESCARGOT_V8_COMPAT)
    Optional<V8ContinuationData*> continuationData() const { return m_continuationData; }
    void setContinuationData(Optional<V8ContinuationData*> data) { m_continuationData = data; }
#endif

protected:
    explicit Job(Context* relatedContext)
        : m_relatedContext(relatedContext)
#if defined(ESCARGOT_V8_COMPAT)
        , m_continuationData(captureContinuation(relatedContext))
#endif
    {
    }

private:
    Context* m_relatedContext;
#if defined(ESCARGOT_V8_COMPAT)
    static Optional<V8ContinuationData*> captureContinuation(Context* context);
    Optional<V8ContinuationData*> m_continuationData;
#endif
};

// https://www.ecma-international.org/ecma-262/10.0/#sec-promisereactionjob
class PromiseReactionJob : public Job {
public:
    PromiseReactionJob(Context* relatedContext, PromiseReaction reaction, Value argument)
        : Job(relatedContext)
        , m_reaction(reaction)
        , m_argument(argument)
    {
    }

    SandBox::SandBoxResult run();

private:
    PromiseReaction m_reaction;
    Value m_argument;
};

// https://www.ecma-international.org/ecma-262/10.0/#sec-promiseresolvethenablejob
class PromiseResolveThenableJob : public Job {
public:
    PromiseResolveThenableJob(Context* relatedContext, PromiseObject* promise, Object* thenable, Object* then)
        : Job(relatedContext)
        , m_promise(promise)
        , m_thenable(thenable)
        , m_then(then)
    {
    }

    SandBox::SandBoxResult run();

private:
    PromiseObject* m_promise;
    Object* m_thenable;
    Object* m_then;
};

class CleanupSomeJob : public Job {
public:
    CleanupSomeJob(Context* relatedContext, FinalizationRegistryObject* object, Optional<Object*> callback)
        : Job(relatedContext)
        , m_object(object)
        , m_callback(callback)
    {
    }

#if defined(ESCARGOT_V8_COMPAT)
    bool isMicrotask() const override { return false; }
#endif
    SandBox::SandBoxResult run();

private:
    FinalizationRegistryObject* m_object;
    Optional<Object*> m_callback;
};

// Runs a FinalizationRegistry cleanup callback for a target the GC collected.
// FinalizationRegistryObject::finalizer() always defers the callback to this job.
class FinalizationRegistryCleanupJob : public Job {
    friend class JobQueue;

public:
    FinalizationRegistryCleanupJob(Context* relatedContext, FinalizationRegistryObject* registry, Object* callback, const EncodedValue& heldValue)
        : Job(relatedContext)
        , m_registry(registry)
        , m_callback(callback)
        , m_heldValue(heldValue)
        , m_nextJobFromFinalizer(nullptr)
    {
    }

#if defined(ESCARGOT_V8_COMPAT)
    bool isMicrotask() const override { return false; }
#endif
    SandBox::SandBoxResult run();

private:
    FinalizationRegistryObject* m_registry;
    // the callback in effect when the target was collected; cleanupSome() can
    // substitute its own for the duration of its collection
    Object* m_callback;
    EncodedValue m_heldValue;
    FinalizationRegistryCleanupJob* m_nextJobFromFinalizer;
};

class EvaluateJob : public Job {
public:
    typedef Value (*Callback)(ExecutionState& state, void* data);
    EvaluateJob(Context* relatedContext, Callback callback, void* data)
        : Job(relatedContext)
        , m_callback(callback)
        , m_data(data)
    {
    }

    SandBox::SandBoxResult run();

private:
    Callback m_callback;
    void* m_data;
};

} // namespace Escargot
#endif // __EscargotJob__
