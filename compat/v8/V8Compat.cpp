/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"
#include "v8-cppgc.h"
#include "V8Statistics.h"
#include "v8-profiler.h"
#include "v8-metrics.h"
#include "v8-fast-api-calls.h"
#include "internal/PlatformLifecycle.h"
#include "internal/JobQueueRef.h"
#include <libplatform/libplatform.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <random>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>
#if defined(__linux__)
#include <sys/mman.h>
#endif

namespace v8 {

detail::CallbackArguments::CallbackArguments(Isolate* isolate, Escargot::ExecutionStateRef* state, size_t count, Values values,
                                             Escargot::ObjectRef* receiver, Escargot::ValueRef* data)
    : m_isolate(isolate)
    , m_state(state)
    , m_count(count)
    , m_values(values)
    , m_overflow(count > inlineCapacity ? new Local<Value>[count] : nullptr)
    , m_slots(m_overflow ? m_overflow.get() : m_inline)
    , m_receiver(receiver)
    , m_data(data)
{
}

Local<Value> detail::CallbackArguments::load(size_t index) const
{
    auto* value = m_values.unwrap() ? m_values.unwrap()[index]
                                    : Escargot::V8Operations::callbackArgument(m_state, index);
    return m_slots[index] = m_isolate->wrapValue(value);
}

Local<Object> detail::CallbackArguments::receiver() const
{
    if (m_wrappedReceiver.IsEmpty())
        m_wrappedReceiver = m_isolate->wrapValue(m_receiver).As<Object>();
    return m_wrappedReceiver;
}

Local<Value> detail::CallbackArguments::data() const
{
    if (m_wrappedData.IsEmpty())
        m_wrappedData = m_data->isUndefined() ? undefined() : m_isolate->wrapValue(m_data);
    return m_wrappedData;
}

Local<Value> detail::CallbackArguments::undefined() const
{
    if (m_undefined.IsEmpty())
        m_undefined = Undefined(m_isolate);
    return m_undefined;
}

void detail::CallbackArguments::materialize() const
{
    receiver();
    data();
    undefined();
    for (size_t i = 0; i < m_count; ++i)
        (*this)[i];
}

class ExecutionContextScope {
public:
    ExecutionContextScope(Isolate* isolate, Local<Context> context);
    ~ExecutionContextScope();
    ExecutionContextScope(const ExecutionContextScope&) = delete;
    ExecutionContextScope& operator=(const ExecutionContextScope&) = delete;

private:
    Isolate* m_isolate;
    Optional<Context*> m_previous;
};

namespace {

#if defined(__linux__)
// A large JS buffer may be mostly untouched. calloc can reuse dirty heap
// pages and eagerly clear the entire buffer. Use zero-filled anonymous
// pages for both JS-created buffers and the default V8 allocator.
constexpr size_t mappingThreshold = 1024 * 1024;

Optional<void*> mapArrayBuffer(size_t size)
{
    void* mapping = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED)
        return {};
    return mapping;
}
#endif

class EscargotPlatform final : public Escargot::PlatformRef {
public:
    void* onMallocArrayBufferObjectDataBuffer(size_t size) override
    {
#if defined(__linux__)
        if (size >= mappingThreshold) {
            auto mapping = mapArrayBuffer(size);
            if (!mapping) {
                return nullptr;
            }
            return mapping.value();
        }
#endif
        return Escargot::PlatformRef::onMallocArrayBufferObjectDataBuffer(size);
    }

    void onFreeArrayBufferObjectDataBuffer(void* data, size_t size, void* user) override
    {
        if (!data) {
            return;
        }
#if defined(__linux__)
        if (size >= mappingThreshold) {
            munmap(data, size);
            return;
        }
#endif
        Escargot::PlatformRef::onFreeArrayBufferObjectDataBuffer(data, size, user);
    }

    void* onReallocArrayBufferObjectDataBuffer(void* data, size_t oldSize, size_t size) override
    {
#if defined(__linux__)
        if (oldSize >= mappingThreshold || size >= mappingThreshold) {
            if (!size) {
                onFreeArrayBufferObjectDataBuffer(data, oldSize, nullptr);
                return nullptr;
            }
            if (auto* replacement = onMallocArrayBufferObjectDataBuffer(size)) {
                if (data) {
                    std::memcpy(replacement, data, std::min(oldSize, size));
                    onFreeArrayBufferObjectDataBuffer(data, oldSize, nullptr);
                }
                return replacement;
            }
            return nullptr;
        }
#endif
        return Escargot::PlatformRef::onReallocArrayBufferObjectDataBuffer(data, oldSize, size);
    }

    void markJSJobEnqueued(Escargot::ContextRef*) override {}
    void markJSJobFromAnotherThreadExists(Escargot::ContextRef*) override {}

    LoadModuleResult onLoadModule(Escargot::ContextRef*, Escargot::ScriptRef*,
                                  Escargot::StringRef*, ModuleType) override
    {
        return LoadModuleResult(Escargot::ErrorObjectRef::Code::TypeError,
                                Escargot::StringRef::createFromASCII("Unresolved module request"));
    }

    void didLoadModule(Escargot::ContextRef*, Escargot::OptionalRef<Escargot::ScriptRef>,
                       Escargot::ScriptRef*) override
    {
    }
};

bool g_ownsPlatform = false;
bool g_optimizeForSize = false;
std::atomic<bool> g_sharedArrayBufferEnabled{ true };
std::atomic<bool> g_perContextSharedArrayBuffer{ false };
std::atomic<bool> g_trackHeapObjects{ false };
std::atomic<bool> g_reclaimUnmodifiedWrappers{ true };
std::atomic<bool> g_abortOnUncaughtException{ false };
std::atomic<internal::Optional<EntropySource>> g_entropySource{};
std::atomic<int> g_randomSeed{ 0 };
std::atomic<uint64_t> g_hashSeed{ 0 };
std::atomic<internal::Optional<DcheckErrorCallback>> g_dcheckHandler{};
std::atomic<internal::Optional<V8FatalErrorCallback>> g_fatalHandler{};
std::atomic<internal::Optional<OOMErrorCallback>> g_outOfMemoryHandler{};
thread_local bool g_reportingFailure = false;
Optional<Platform*> g_v8Platform;
std::mutex g_platformMutex;
thread_local Optional<Isolate*> g_currentIsolate;
thread_local uintptr_t g_nativeStackLimit = 0;
thread_local unsigned g_threadRuntimeUsers = 0;
thread_local bool g_ownsThreadInitialization = false;
thread_local Optional<Escargot::ExecutionStateRef*> g_callbackState;
thread_local size_t g_callbackDepth = 0;
std::atomic<unsigned> g_runtimeUsers{ 0 };
std::atomic<bool> g_lockerActive{ false };

// Cobalt creates its platform on a web module thread and disposes it on
// shutdown on a different thread. Each isolate thread owns its own GC state.
void initializePlatformIfNeeded()
{
    if (!g_ownsPlatform) {
        g_ownsPlatform = Escargot::PlatformLifecycle::initializeIfNeeded(
            []() -> Escargot::PlatformRef* { return new EscargotPlatform(); });
    }
}

using detail::CallbackStateScope;

using ScriptHolder = Escargot::PersistentRefHolder<Escargot::ScriptRef>;

std::vector<StackFrame::Frame> copyFrames(
    const Escargot::GCManagedVector<Escargot::Evaluator::StackTraceData>& trace, size_t limit)
{
    std::vector<StackFrame::Frame> result;
    result.reserve(std::min(limit, trace.size()));
    for (size_t i = 0; i < trace.size() && result.size() < limit; ++i) {
        const auto& frame = trace[i];
        if (!frame.isAssociatedWithJavaScriptCode || frame.loc.line == SIZE_MAX)
            continue;
        StackFrame::Frame item;
        if (frame.functionName)
            item.functionName = frame.functionName->toStdUTF8String();
        if (frame.srcName)
            item.scriptName = frame.srcName->toStdUTF8String();
        item.line = static_cast<int>(frame.loc.line);
        item.column = static_cast<int>(frame.loc.column);
        item.position = frame.loc.index <= INT_MAX ? static_cast<int>(frame.loc.index) : -1;
        item.constructor = frame.isConstructor;
        item.eval = frame.isEval;
        item.user = frame.isAssociatedWithJavaScriptCode;
        if (auto script = frame.script)
            item.script = std::make_shared<ScriptHolder>(script.value());
        result.push_back(std::move(item));
    }
    return result;
}

StackTrace::Capture captureFrames(std::vector<StackFrame::Frame> frames, int id = 0)
{
    return std::make_shared<const StackTrace::Snapshot>(StackTrace::Snapshot{
        std::move(frames), id ? id : Escargot::V8Operations::nextStackTraceId() });
}

StackTrace::Capture errorTrace(Local<Context> context, Escargot::ValueRef* value, size_t limit)
{
    if (!limit || context.IsEmpty() || !value->isErrorObject())
        return {};
    auto* error = value->asErrorObject();
    auto frames = Escargot::V8Operations::errorFrames(context->escargotContext(), error, limit);
    if (!frames.size())
        return {};
    return captureFrames(copyFrames(frames, limit), Escargot::V8Operations::stackTraceId(error));
}

// Both the template and the resulting function trace their extra data. A
// persistent handle here would root the callback's data even when the data
// points back to an otherwise unreachable function.
struct CallbackData {
    Isolate* isolate;
    Optional<FunctionCallback> callback;
    Escargot::ValueRef* data;
    Optional<Escargot::FunctionTemplateRef*> receiver;
    Optional<Escargot::FunctionTemplateRef*> functionTemplate;
    bool acceptAnyReceiver = true;
    Optional<Escargot::StringRef*> interfaceName{};
    Optional<Escargot::StringRef*> className{};
    ExceptionContext exceptionContext = ExceptionContext::kUnknown;
};

// Propagation is synchronous with ThrowException, even if a native TryCatch
// consumes the exception before the callback returns. Keep the active API
// entry on the stack so nested JavaScript calls report their own metadata.
struct ApiExceptionScope;
thread_local Optional<ApiExceptionScope*> g_apiExceptionScope;

struct ApiExceptionScope {
    Optional<ApiExceptionScope*> previous = g_apiExceptionScope;
    size_t depth = g_callbackDepth;
    Isolate* isolate;
    ExceptionContext context;
    Optional<CallbackData*> function;
    Optional<const detail::CallbackArguments*> pendingArguments;
    size_t lastEscape = SIZE_MAX;
    std::unique_ptr<Data> returnedHandle;
    Optional<Escargot::ObjectRef*> holder;
    Optional<Escargot::ValueRef*> key;

    ApiExceptionScope(CallbackData* data, bool constructing)
        : isolate(data->isolate)
        , context(constructing ? ExceptionContext::kConstructor : data->exceptionContext)
        , function(data)
    {
        g_apiExceptionScope = this;
    }
    ApiExceptionScope(Isolate* owner, ExceptionContext kind, Escargot::ObjectRef* object, Optional<Escargot::ValueRef*> name)
        : isolate(owner)
        , context(kind)
        , holder(object)
        , key(name)
    {
        g_apiExceptionScope = this;
    }
    ~ApiExceptionScope()
    {
        g_apiExceptionScope = previous;
    }

    void report(ExceptionPropagationCallback callback, Local<Object> exception)
    {
        HandleScope handles(isolate);
        TryCatch ignore(isolate);
        auto interfaceName = String::Empty(isolate);
        auto propertyName = interfaceName;
        if (function) {
            auto* data = function.value();
            if (data->interfaceName)
                interfaceName = isolate->wrapValue(data->interfaceName.value()).As<String>();
            if (data->className)
                propertyName = isolate->wrapValue(data->className.value()).As<String>();
        } else if (holder) {
            interfaceName = isolate->wrapValue(holder.value()).As<Object>()->GetConstructorName();
            if (key) {
                auto name = isolate->wrapValue(key.value());
                if (name->IsSymbol()) {
                    auto description = name.As<Symbol>()->Description(isolate);
                    if (description->IsString()) {
                        auto left = String::NewFromUtf8Literal(isolate, "[");
                        auto right = String::NewFromUtf8Literal(isolate, "]");
                        propertyName = String::Concat(isolate, String::Concat(isolate, left, description.As<String>()), right);
                    }
                } else {
                    propertyName = name->ToString(isolate->GetCurrentContext()).FromMaybe(propertyName);
                }
            }
        }
        callback(ExceptionPropagationMessage(isolate, exception, interfaceName, propertyName, context));
        ignore.Reset();
    }
};

CallbackData* makeCallbackData(Isolate* isolate, FunctionCallback callback, Local<Value> data)
{
    return new (Escargot::Memory::gcMalloc(sizeof(CallbackData))) CallbackData{
        isolate, callback ? Optional<FunctionCallback>(callback) : std::nullopt, data.IsEmpty() ? Escargot::ValueRef::createUndefined() : data->escargotValue(), {}, {}
    };
}

// A host callback can synchronously re-enter JS or capture the current
// stack. Keep its caller chain while still using the requested realm.
template <typename F>
Escargot::Evaluator::EvaluatorResult executeWithCaller(Local<Context> context, F action)
{
    auto run = [](Escargot::ExecutionStateRef* state, void* data, void*) -> Escargot::ValueRef* {
        return (*static_cast<F*>(data))(state);
    };
    if (g_callbackState)
        return Escargot::Evaluator::executeFunction(context->escargotContext(), g_callbackState.value(), run, &action, nullptr);
    return Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), run, static_cast<void*>(&action), static_cast<void*>(nullptr));
}

Local<Value> makeError(Local<String> message, Isolate* isolate,
                       Escargot::ErrorObjectRef::Code code, Local<Value> options = {})
{
    if (isolate == nullptr) {
        isolate = Isolate::GetCurrent();
    }
    if (isolate == nullptr || message.IsEmpty()) {
        return {};
    }
    Local<Context> context = isolate->GetCurrentContext();
    if (context.IsEmpty()) {
        return {};
    }
    auto result = executeWithCaller(context, [&](Escargot::ExecutionStateRef* state) {
        auto* error = Escargot::ErrorObjectRef::create(state, code, message->escargotValue()->asString());
        if (!options.IsEmpty())
            Escargot::V8Operations::setErrorCause(state, error, options->escargotValue());
        return error;
    });
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    return isolate->wrapValue(result.result);
}

constexpr uint64_t kTemplateFieldsMagic = UINT64_C(0x45535638544d504c);
constexpr uint64_t kObjectFieldsMagic = UINT64_C(0x455356384f424a46);
constexpr uint64_t kExternalMagic = UINT64_C(0x455356384558544e);

struct ExternalData {
    uint64_t magic;
    Optional<void*> pointer;
};

struct TemplateFieldsData {
    uint64_t magic;
    int count;
    Optional<Escargot::FunctionTemplateRef*> constructor;
};

Escargot::ObjectTemplateRef* ensureInstanceTemplate(Escargot::FunctionTemplateRef* functionTemplate)
{
    auto* instanceTemplate = functionTemplate->instanceTemplate();
    if (instanceTemplate->instanceExtraData() == nullptr) {
        auto* metadata = new (Escargot::Memory::gcMalloc(sizeof(TemplateFieldsData))) TemplateFieldsData{
            kTemplateFieldsMagic, 0, functionTemplate
        };
        instanceTemplate->setInstanceExtraData(metadata);
    }
    return instanceTemplate;
}

struct InternalSlot {
    Optional<void*> pointer;
    enum Kind { Pointer,
                CppHeapPointer,
                Value,
                Data };
    Kind kind = Pointer;

    bool isPointer() const { return kind == Pointer || kind == CppHeapPointer; }
    Optional<detail::CppHeapReference::Target> cppHeapTarget() const
    {
        if (kind != CppHeapPointer || !pointer)
            return {};
        return static_cast<detail::CppHeapReference*>(pointer.value())->target;
    }
    Optional<void*> alignedPointer() const
    {
        if (kind == Pointer)
            return pointer;
        if (auto target = cppHeapTarget())
            return target->object;
        return {};
    }
};

struct ObjectFieldsData {
    uint64_t magic;
    int count;
    CppHeapPointerTag tag;
    Optional<Escargot::FunctionTemplateRef*> constructor;
    internal::Optional<void*> wrappable;

    InternalSlot* slots() { return reinterpret_cast<InternalSlot*>(this + 1); }
};

uint64_t extraDataMagic(void* data)
{
    if (data == nullptr) {
        return 0;
    }
    uint64_t magic;
    std::memcpy(&magic, data, sizeof(magic));
    return magic;
}

bool usesBufferFields(Escargot::ObjectRef* object)
{
    return object->isArrayBufferObject() || object->isSharedArrayBufferObject() || object->isArrayBufferView();
}

int internalFieldCount(Escargot::ObjectRef* object)
{
    void* data = object->extraData();
    uint64_t magic = extraDataMagic(data);
    if (magic == kTemplateFieldsMagic) {
        return static_cast<TemplateFieldsData*>(data)->count;
    }
    if (magic == kObjectFieldsMagic) {
        return static_cast<ObjectFieldsData*>(data)->count;
    }
    return !data && usesBufferFields(object) ? ArrayBuffer::kInternalFieldCount : 0;
}

Optional<ObjectFieldsData*> ensureObjectFields(Escargot::ObjectRef* object)
{
    void* data = object->extraData();
    if (extraDataMagic(data) == kObjectFieldsMagic) {
        return static_cast<ObjectFieldsData*>(data);
    }
    TemplateFieldsData defaults{ kTemplateFieldsMagic, usesBufferFields(object) ? ArrayBuffer::kInternalFieldCount : 0, {} };
    if (!data)
        data = &defaults;
    if (extraDataMagic(data) != kTemplateFieldsMagic) {
        return {};
    }
    auto* metadata = static_cast<TemplateFieldsData*>(data);
    int count = metadata->count;
    size_t size = sizeof(ObjectFieldsData) + static_cast<size_t>(count) * sizeof(InternalSlot);
    auto* fields = new (Escargot::Memory::gcMalloc(size)) ObjectFieldsData{
        kObjectFieldsMagic, count, CppHeapPointerTag::kNullTag, metadata->constructor, {}
    };
    for (int i = 0; i < count; ++i) {
        new (&fields->slots()[i]) InternalSlot();
    }
    object->setExtraData(fields);
    if (count >= 2)
        Isolate::GetCurrent()->registerWrapper(object);
    return fields;
}

Optional<Escargot::FunctionTemplateRef*> apiObjectConstructor(Escargot::ValueRef* value)
{
    if (value->isObject()) {
        if (auto* data = value->asObject()->extraData()) {
            auto magic = extraDataMagic(data);
            if (magic == kTemplateFieldsMagic)
                return static_cast<TemplateFieldsData*>(data)->constructor;
            if (magic == kObjectFieldsMagic)
                return static_cast<ObjectFieldsData*>(data)->constructor;
        }
    }
    return {};
}

bool hasInstance(Escargot::FunctionTemplateRef* expected, Escargot::ValueRef* value)
{
    auto constructor = apiObjectConstructor(value);
    while (constructor) {
        if (constructor.value() == expected)
            return true;
        auto parent = constructor.value()->parent();
        if (!parent.hasValue())
            break;
        constructor = parent.value();
    }
    return false;
}

void checkReceiver(Escargot::ExecutionStateRef* state, Escargot::FunctionTemplateRef* expected, Escargot::ValueRef* receiver)
{
    if (!hasInstance(expected, receiver)) {
        state->throwException(Escargot::ErrorObjectRef::create(state, Escargot::ErrorObjectRef::Code::TypeError,
                                                               Escargot::StringRef::createFromASCII("Illegal invocation")));
    }
}

Escargot::ObjectRef* globalReceiver(Escargot::ContextRef* context)
{
    return Escargot::V8Operations::isGlobalAttached(context) ? context->globalObjectProxy() : context->globalObject();
}

Escargot::ValueRef* runFunctionCallback(Escargot::ExecutionStateRef* state,
                                        Escargot::ValueRef* thisValue, size_t argc,
                                        detail::CallbackArguments::Values argv,
                                        Escargot::OptionalRef<Escargot::ObjectRef> newTarget, CallbackData* callbackData)
{
    Isolate* isolate = callbackData->isolate;
    HandleScope scope(isolate);
    Local<Context> context = isolate->GetCurrentContext();
    if (context.IsEmpty() || context->escargotContext() != state->context()) {
        context = isolate->makeLocal<Context>(isolate, state->context());
    }
    ExecutionContextScope contextScope(isolate, context);
    CallbackStateScope callbackScope(state);

    auto* receiver = thisValue->isUndefined() || thisValue->isNull()
        ? globalReceiver(context->escargotContext())
        : thisValue->toObject(state);
    if (!callbackData->acceptAnyReceiver)
        Escargot::V8Operations::checkAccess(state, receiver);
    if (callbackData->receiver)
        checkReceiver(state, callbackData->receiver.value(), thisValue);
    detail::CallbackArguments arguments(isolate, state, argc, argv, receiver, callbackData->data);
    auto target = newTarget.hasValue() ? isolate->wrapValue(newTarget.value()) : Local<Value>();
    FunctionCallbackInfo<Value> info(isolate, arguments, target);
    if (callbackData->callback.has_value()) {
        ApiExceptionScope active(callbackData, newTarget.hasValue());
        active.pendingArguments = &arguments;
        callbackData->callback.value()(info);
    } else {
        info.GetReturnValue().Set(arguments.receiver());
    }
    auto exception = isolate->takeException();
    if (exception.has_value()) {
        state->throwException(exception.value());
        return Escargot::ValueRef::createUndefined();
    }
    return info.result().value_or(Escargot::ValueRef::createUndefined());
}

Escargot::ValueRef* runFunctionTemplateCallback(
    Escargot::ExecutionStateRef* state, Escargot::ValueRef* thisValue,
    size_t argc, Escargot::ValueRef** argv,
    Escargot::OptionalRef<Escargot::ObjectRef> newTarget)
{
    auto* callbackData = static_cast<CallbackData*>(state->resolveCallee()->extraData());
    if (newTarget.hasValue() && thisValue->asObject()->extraData() == nullptr) {
        if (callbackData->functionTemplate.has_value()) {
            auto* instanceTemplate = ensureInstanceTemplate(callbackData->functionTemplate.value());
            thisValue->asObject()->setExtraData(instanceTemplate->instanceExtraData());
        }
    }
    auto* result = runFunctionCallback(state, thisValue, argc, detail::CallbackArguments::Values(argv), newTarget, callbackData);
    return newTarget.hasValue() && !result->isObject() ? thisValue : result;
}

} // namespace

detail::RuntimeScope::RuntimeScope(bool borrowed)
{
    if (borrowed) {
        ++g_threadRuntimeUsers;
        ++g_runtimeUsers;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_platformMutex);
        initializePlatformIfNeeded();
        m_optimizeForSize = g_optimizeForSize;
        ++g_runtimeUsers;
    }
    if (g_threadRuntimeUsers == 0 && !Escargot::Globals::isInitialized()) {
        Escargot::Globals::initializeThread();
        g_ownsThreadInitialization = true;
        // Only tune a collector created by the adapter. Preserve an existing
        // host thread's policy and BDWGC's explicit environment override.
        if (m_optimizeForSize && !std::getenv("GC_FREE_SPACE_DIVISOR")) {
            // Halve the normal allocation budget (Heap::initialize uses 12).
            Escargot::Memory::setGCFrequency(24);
        }
    }
    ++g_threadRuntimeUsers;
}

bool detail::RuntimeScope::ownsCollectorExclusively() const
{
    return g_ownsThreadInitialization && g_threadRuntimeUsers == 1;
}

detail::RuntimeScope::~RuntimeScope()
{
    if (--g_threadRuntimeUsers == 0 && g_ownsThreadInitialization) {
        Escargot::Globals::finalizeThread();
        g_ownsThreadInitialization = false;
    }
    --g_runtimeUsers;
}

detail::CallbackStateScope::CallbackStateScope(Escargot::ExecutionStateRef* state)
    : m_previous(g_callbackState)
{
    g_callbackState = state;
    ++g_callbackDepth;
}

detail::CallbackStateScope::~CallbackStateScope()
{
    g_callbackState = m_previous;
    --g_callbackDepth;
}

// A failed parse has no ScriptRef. Retain the source and origin independently
// of the handles used to compile it, just as for a successfully parsed script.
struct Message::ParseSource {
    Escargot::PersistentRefHolder<Escargot::ScriptSourceRef> text;
    Escargot::PersistentRefHolder<Escargot::ValueRef> resource;
    Escargot::PersistentRefHolder<Escargot::ValueRef> sourceMap;
    int lineOffset = 0;
    int columnOffset = 0;
    int scriptId = -1;
    ScriptOriginOptions options;
};

Optional<Escargot::ScriptSourceRef*> Message::Source::text() const
{
    if (script)
        return script->get()->source();
    if (parse)
        return parse->text.get();
    return {};
}

struct MicrotaskQueue::Impl {
    using Completion = std::pair<MicrotasksCompletedCallbackWithData, Optional<void*>>;
    Impl(Isolate* owner, MicrotasksPolicy policy, bool isDefault)
        : owner(owner)
        , policy(policy)
        , queue(isDefault ? Escargot::JobQueueRef::defaultQueue(owner->escargotVM()) : Escargot::JobQueueRef::create())
    {
    }

    Optional<Isolate*> owner;
    MicrotasksPolicy policy;
    Escargot::PersistentRefHolder<Escargot::JobQueueRef> queue;
    std::vector<Completion> completed;
    std::vector<MicrotasksCompletedCallback> legacyCompleted;
    int scopeDepth = 0;
    int suppressDepth = 0;
    bool running = false;
};

struct Isolate::Impl : Escargot::Memory::GCMarkingListener {
    explicit Impl(bool borrowed)
        : runtime(borrowed)
        , borrowedVM(borrowed)
    {
    }

    detail::RuntimeScope runtime;
    std::thread::id ownerThread = std::this_thread::get_id();
    std::recursive_mutex lockerMutex;
    size_t lockerDepth = 0;
    // The registry itself is native memory, and every entry is weak. A JS
    // wrapper is reported only after the native collector has marked it.
    // Each object is registered once, when its template fields are materialized.
    // Moving a holder leaves its GC disappearing-link slot at a stable address.
    struct Wrapper {
        Escargot::PersistentRefHolder<Escargot::ObjectRef> holder;
        bool reported = false;
    };
    std::vector<Wrapper> wrappers;
    bool tracing = false;
    bool wrappersNeedPrune = false;
    bool inTraceEpilogue = false;
    bool contextsNeedPrune = false;

    static void markStart(void* data)
    {
        auto* self = static_cast<Impl*>(data);
        // An incremental mark can be abandoned and restarted. Finish the old
        // embedder session before dropping its visited set.
        markEnd(data);
        if (self->cppHeap)
            self->cppHeap.value()->markStart();
        if (self->collecting || (g_currentIsolate && g_currentIsolate.value()->m_impl.get() == self)) {
            auto id = metrics::Recorder::ContextId::Empty();
            if (self->metrics.delivery && self->currentContext)
                id = metrics::Recorder::GetContextId(Local<Context>(self->currentContext.value()));
            // V8's low-memory and testing GC reasons. Automatic collections
            // do not expose a corresponding V8 reason.
            int reason = self->collecting ? (self->traceFlags == EmbedderHeapTracer::kReduceMemory ? 14 : 21) : -1;
            self->metrics.begin(reason, self->priority.load(), id);
        }
        for (auto& slot : self->finalizers) {
            if (slot.state == Finalizable::Candidate)
                slot.state = Finalizable::Weak;
        }
        for (auto& wrapper : self->wrappers) {
            wrapper.reported = false;
        }
    }

    static void collectionFinished(void* data)
    {
        auto* self = static_cast<Impl*>(data);
        ++self->gcEpoch;
        if (self->cppHeap)
            self->cppHeap.value()->markEnd();
        self->metrics.marked();
        for (auto& slot : self->finalizers) {
            if (slot.state == Finalizable::Candidate)
                slot.state = Finalizable::Pending;
        }
        markEnd(data);
    }

    static void reclaimStart(void* data)
    {
        static_cast<Impl*>(data)->metrics.reclaim();
    }

    static void reclaimEnd(void* data)
    {
        static_cast<Impl*>(data)->metrics.end();
    }

    static void markEnd(void* data)
    {
        auto* self = static_cast<Impl*>(data);
        self->wrappersNeedPrune = true;
        self->contextsNeedPrune = true;
        self->disposedContexts = 0;
        if (self->tracing) {
            EmbedderHeapTracer::TraceSummary summary;
            self->inTraceEpilogue = true;
            self->embedderHeapTracer.value()->TraceEpilogue(&summary);
            self->embedderBytes = summary.allocated_size;
            self->inTraceEpilogue = false;
            self->tracing = false;
        }
    }

    void pruneWrappers()
    {
        if (!wrappersNeedPrune || tracing) {
            return;
        }
        wrappersNeedPrune = false;
        wrappers.erase(std::remove_if(wrappers.begin(), wrappers.end(),
                                      [](Wrapper& wrapper) { return !wrapper.holder.get(); }),
                       wrappers.end());
    }

    void retainFinalizers(Escargot::Memory::GCMarkingContext& context) override
    {
        // Classify all aliases before retaining any object. A pending
        // target and its native resources must survive every collection
        // until the host can decide whether to resurrect it.
        for (auto& slot : finalizers) {
            if (slot.state == Finalizable::Weak && !context.isMarked(slot.target))
                slot.state = Finalizable::Candidate;
        }
        for (auto& slot : finalizers) {
            if (slot.state != Finalizable::Weak && !context.isMarked(slot.target))
                context.mark(slot.target);
        }
        if (checkingRoots) {
            using State = TracedGlobalBase::RootState;
            // Classify aliases together, before marking any candidate. Retain
            // their values until the host can reset the corresponding handles
            // outside the collector's marking lock.
            for (auto* handle : tracedGlobals) {
                if (handle->m_rootState == State::Candidate) {
                    auto value = handle->tracedValue();
                    if (value && !context.isMarked(value.value()))
                        handle->m_rootState = State::PendingReset;
                }
            }
            for (auto* handle : tracedGlobals) {
                if (handle->m_rootState == State::PendingReset) {
                    auto value = handle->tracedValue();
                    if (value && !context.isMarked(value.value()))
                        context.mark(value.value());
                }
            }
        }
    }

    void traceWrappers(Escargot::Memory::GCMarkingContext& context, CppHeap* heap)
    {
        auto descriptor = heap->wrapper_descriptor();
        int typeIndex = descriptor.wrappable_type_index;
        int instanceIndex = descriptor.wrappable_instance_index;
        if (typeIndex < 0 || instanceIndex < 0)
            return;
        for (auto& wrapper : wrappers) {
            Escargot::OptionalRef<Escargot::ObjectRef> object = wrapper.holder.get();
            if (!object || !context.isMarked(object.value()))
                continue;
            auto* fields = static_cast<ObjectFieldsData*>(object->extraData());
            if (extraDataMagic(fields) != kObjectFieldsMagic || typeIndex >= fields->count || instanceIndex >= fields->count)
                continue;
            auto target = fields->slots()[instanceIndex].cppHeapTarget();
            if (!target || target->heap != heap)
                continue;
            // Either field can be rewritten. Only interpret the type for
            // a live allocation that belongs to the currently attached heap.
            if (auto type = fields->slots()[typeIndex].alignedPointer()) {
                uint16_t id;
                std::memcpy(&id, type.value(), sizeof(id));
                if (id == descriptor.embedder_id_for_garbage_collected)
                    context.markAllocation(target->object);
            }
        }
    }

    void trace(Escargot::Memory::GCMarkingContext& context) override
    {
        if (cppHeap) {
            traceWrappers(context, cppHeap.value());
            cppHeap.value()->trace(context);
        }
        if (!embedderHeapTracer.has_value()) {
            return;
        }
        auto* tracer = embedderHeapTracer.value();
        tracer->m_markingContext = &context;
        if (!tracing) {
            tracing = true;
            tracer->TracePrologue(traceFlags);
            tracer->EnterFinalPause(std::exchange(nextStackState, StackState::kMayContainHeapPointers));
            if (embedderStackStart) {
                for (auto* handle : tracedGlobals) {
                    if (handle->m_stackRoot)
                        tracer->RegisterEmbedderReference(*handle);
                }
            }
        }
        std::vector<std::pair<void*, void*>> references;
        for (auto& wrapper : wrappers) {
            Escargot::OptionalRef<Escargot::ObjectRef> object = wrapper.holder.get();
            if (wrapper.reported || !object || !context.isMarked(object.value())) {
                continue;
            }
            auto* fields = static_cast<ObjectFieldsData*>(object->extraData());
            if (fields->count < 2 || !fields->slots()[1].isPointer())
                continue;
            auto first = fields->slots()[0].alignedPointer();
            if (!first)
                continue;
            wrapper.reported = true;
            references.emplace_back(first.value(), fields->slots()[1].alignedPointer().value_or(nullptr));
        }
        if (!references.empty()) {
            tracer->RegisterV8References(references);
        }
        do {
            tracer->AdvanceTracing(std::numeric_limits<double>::infinity());
        } while (!tracer->IsTracingDone());
        tracer->m_markingContext.reset();
        // RegisterEmbedderReference pushes onto the native mark stack. Its
        // drain may discover more wrappers and invoke this hook again.
    }

    struct ContextSettings {
        explicit ContextSettings(Escargot::ContextRef* context)
            : owner(context)
        {
            owner.setWeak();
        }

        Escargot::PersistentRefHolder<Escargot::ContextRef> owner;
        bool allowCodeGeneration = true;
        metrics::Recorder::ContextId recorderId;
        bool hasPromiseHooks = false;
        Optional<Context::AbortScriptExecutionCallback> abortScript;
        Optional<MicrotaskQueue*> queue;
        std::string codeGenerationError = "Code generation from strings disallowed";
#if defined(ENABLE_WASM)
        std::string wasmCodeGenerationError = "Wasm code generation disallowed by embedder";
#endif
    };

    struct ExceptionInfo {
        std::string text;
        std::string sourceName;
        Message::Source source;
        int line = 0;
        int column = 0;
        StackTrace::Capture trace;
    };

    Escargot::PersistentRefHolder<Escargot::VMInstanceRef> vm;
    std::shared_ptr<ArrayBuffer::Allocator> arrayBufferAllocator;
    std::unique_ptr<HeapProfiler> heapProfiler;
    std::shared_ptr<detail::CpuProfiles> cpuProfiles;
    std::shared_ptr<detail::CodeListeners> codeListeners;
    std::vector<std::unique_ptr<Data>> handles;

    // Use separate pools so a callback can alternate between argument
    // types without replacing a wrapper. Only active slots root JS values.
    static constexpr uint8_t maxCachedLocalsPerType = 32;
    using LocalDepths = std::array<uint8_t, LocalValues::count>;
    std::array<std::vector<std::unique_ptr<Value>>, LocalValues::count> localValues;
    LocalDepths localDepths{};
    std::vector<LocalDepths> localScopes;

    void trimLocalValues()
    {
        for (size_t i = 0; i < LocalValues::count; ++i) {
            localValues[i].resize(localDepths[i]);
            localValues[i].shrink_to_fit();
        }
        localScopes.shrink_to_fit();
    }

    struct EnteredContext {
        Optional<Context*> previous;
        Optional<Context*> previousEntered;
        std::unique_ptr<Context> retained;
    };
    std::vector<EnteredContext> enteredContexts;
    std::vector<Optional<Isolate*>> previousIsolates;
    Optional<Context*> currentContext;
    Optional<Context*> enteredContext;
    Optional<Context::BackupIncumbentScope*> incumbent;
    detail::ExtensionTemplates extensionTemplates;
    Escargot::PersistentRefHolder<Escargot::ValueRef> exception;
    ExceptionInfo exceptionInfo;
    Optional<EmbedderHeapTracer*> embedderHeapTracer;
    std::unique_ptr<CppHeap> ownedCppHeap;
    Optional<CppHeap*> cppHeap;
    Optional<ReleaseCppHeapCallback> releaseCppHeap;
    Optional<EmbedderRootsHandler*> rootsHandler;
    bool checkingRoots = false;
    std::vector<TracedGlobalBase*> tracedGlobals;
    // The wrapper behind a Global remains at a stable address across moves.
    // A registration number disambiguates reuse during a visitor callback.
    struct TaggedHandle {
        uint16_t id;
        uint64_t registration;
    };
    std::unordered_map<Value*, TaggedHandle> taggedHandles;
    using SymbolRegistry = std::unordered_map<std::u16string, Escargot::PersistentRefHolder<Escargot::SymbolRef>>;
    SymbolRegistry apiSymbols;
    SymbolRegistry privateSymbols;
    Escargot::PersistentRefHolder<Escargot::WeakMapObjectRef> privateData;
    struct ExternalString {
        Optional<Isolate*> owner;
        String::ExternalStringResourceBase* resource;
        size_t sourceBytes = 0;
    };
    // GC finalizers remove entries. The index does not root the strings.
    std::unordered_map<Escargot::StringRef*, ExternalString*> externalStrings;
    uint64_t hashSeed = 0;
    bool borrowedVM = false;
    uint64_t nextRegistration = 0;
    struct Listener {
        Isolate::MessageCallback callback;
        int levels;
        std::shared_ptr<Escargot::PersistentRefHolder<Escargot::ValueRef>> data;
    };
    std::vector<Listener> messageListeners;
    int stackTraceLimit = 0;
    Optional<PrepareStackTraceCallback> prepareStackTrace;
    Optional<ExceptionPropagationCallback> exceptionPropagation;
    Optional<FatalErrorCallback> fatalErrorHandler;
    Optional<OOMErrorCallback> outOfMemoryHandler;
    Optional<AbortOnUncaughtExceptionCallback> abortOnUncaught;
    bool reportingUncaught = false;
    bool fatalError = false;
    bool reportingException = false;
    Optional<TryCatch*> currentTryCatch;
    struct GCListeners {
        using Function = std::variant<GCCallback, GCCallbackWithData>;
        struct Listener {
            Function callback;
            detail::PointerField<void> data;
            GCType filter;
        };
        std::vector<Listener> listeners;

        void remove(Function callback, void* data)
        {
            listeners.erase(std::remove_if(listeners.begin(), listeners.end(), [&](const Listener& entry) {
                                return entry.callback == callback && entry.data.unwrap() == data;
                            }),
                            listeners.end());
        }

        void notify(Isolate* isolate, GCCallbackFlags flags)
        {
            // The collector is non-generational. Report the actual full
            // collection even when the host requested a minor collection.
            auto copy = listeners;
            for (const auto& entry : copy) {
                if (!(entry.filter & kGCTypeMarkSweepCompact))
                    continue;
                if (auto callback = std::get_if<GCCallback>(&entry.callback))
                    (*callback)(isolate, kGCTypeMarkSweepCompact, flags);
                else
                    std::get<GCCallbackWithData>(entry.callback)(isolate, kGCTypeMarkSweepCompact, flags, entry.data.unwrap());
            }
        }
    };
    GCListeners gcPrologueCallbacks;
    GCListeners gcEpilogueCallbacks;
    bool collecting = false;
    StackState nextStackState = StackState::kMayContainHeapPointers;
    EmbedderHeapTracer::TraceFlags traceFlags = EmbedderHeapTracer::kNoFlags;
    uintptr_t embedderStackStart = 0;
    size_t embedderBytes = 0;
    int64_t externalAllocatedMemory = 0;
    struct Measurement {
        std::unique_ptr<MeasureMemoryDelegate> delegate;
        std::vector<Escargot::PersistentRefHolder<Escargot::ContextRef>> selected;
        MeasureMemoryExecution execution;
        size_t epoch;
    };
    std::vector<Measurement> measurements;
    struct TaskTarget {
        Isolate* isolate;
    };
    std::shared_ptr<TaskTarget> taskTarget;
    const std::shared_ptr<TaskTarget>& targetFor(Isolate* isolate)
    {
        if (!taskTarget)
            taskTarget = std::make_shared<TaskTarget>(TaskTarget{ isolate });
        return taskTarget;
    }

    std::shared_ptr<TaskRunner> foregroundRunner(Isolate* isolate)
    {
        std::shared_ptr<TaskRunner> runner;
        if (g_v8Platform) {
            auto priority = this->priority.load();
            if (batterySaver || frozen || (idle && !isLoading()))
                priority = Priority::kBestEffort;
            if (priority != Priority::kUserBlocking)
                runner = g_v8Platform.value()->GetForegroundTaskRunner(isolate, priority == Priority::kBestEffort ? TaskPriority::kBestEffort : TaskPriority::kUserVisible);
            // Older embedders implement only the single-argument overload.
            if (!runner)
                runner = g_v8Platform.value()->GetForegroundTaskRunner(isolate);
        }
        return runner;
    }

    bool waitsUseTaskRunner = false;
    static std::function<void()> asyncWaitCompletion()
    {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate)
            return {};
        auto runner = isolate->m_impl->foregroundRunner(isolate);
        isolate->m_impl->waitsUseTaskRunner = !!runner;
        if (!runner)
            return {};
        struct Completion final : Task {
            explicit Completion(const std::weak_ptr<TaskTarget>& owner)
                : owner(owner)
            {
            }
            void Run() override
            {
                auto target = owner.lock();
                if (!target || target->isolate->ownerThread() != std::this_thread::get_id())
                    return;
                auto* isolate = target->isolate;
                auto* vm = isolate->escargotVM();
                if (!vm->hasCompletedJobFromAnotherThread())
                    return;
                Isolate::Scope entered(isolate);
                HandleScope handles(isolate);
                // Settle the wait now. Promise reactions belong to the
                // context's next normal microtask checkpoint.
                vm->executePendingJobFromAnotherThread();
            }
            std::weak_ptr<TaskTarget> owner;
        };
        // Capture the runner on the owner thread. The waiting worker must
        // never enter the VM or dereference a potentially disposed isolate.
        std::weak_ptr<TaskTarget> owner = isolate->m_impl->targetFor(isolate);
        return [runner, owner] { runner->PostTask(std::make_unique<Completion>(owner)); };
    }

    size_t gcEpoch = 0;
    size_t statsEpoch = 0;
    struct LimitCallback {
        NearHeapLimitCallback callback;
        detail::PointerField<void> data;
    };
    std::vector<LimitCallback> limitCallbacks;
    size_t initialBudget = SIZE_MAX;
    size_t heapBudget = SIZE_MAX;
    size_t youngBudget = 0;
    size_t lastLiveBytes = 0;
    double restoreThreshold = 0;
    size_t totalBudget() const
    {
        return heapBudget + std::min(youngBudget, SIZE_MAX - heapBudget);
    }
    bool measurementPosted = false;
    detail::IsolateMetrics metrics;
    std::unique_ptr<detail::RuntimeStats> stats;
    bool trackHeapObjects = g_trackHeapObjects.load(std::memory_order_relaxed);
    std::vector<detail::HeapClass> objectStats;
    // Global moves transfer the index, while the owned clone stays put.
    // Keep labels sparse so ordinary handles need only a pointer-sized slot.
    std::vector<internal::Optional<Data*>> globals;
    std::vector<uint32_t> freeGlobals;
    std::unordered_map<Data*, std::string> retainerLabels;
    size_t peakHandleStorage = 0;
    size_t measureHandleStorage()
    {
        // The native allocation statistic covers isolate and handle table
        // storage, including inactive entry stacks retained for reuse.
        size_t current = sizeof(Isolate) + sizeof(Impl) + handles.capacity() * sizeof(handles[0])
            + localScopes.capacity() * sizeof(LocalDepths)
            + globals.capacity() * sizeof(globals[0])
            + freeGlobals.capacity() * sizeof(freeGlobals[0])
            + tracedGlobals.capacity() * sizeof(tracedGlobals[0])
            + wrappers.capacity() * sizeof(wrappers[0])
            + previousIsolates.capacity() * sizeof(previousIsolates[0])
            + enteredContexts.capacity() * sizeof(enteredContexts[0]);
        for (const auto& slots : localValues)
            current += slots.capacity() * sizeof(slots[0]) + slots.size() * sizeof(Value);
        peakHandleStorage = std::max(current, peakHandleStorage);
        return current;
    }
    size_t phantomResets = 0;
    int disposedContexts = 0;
    std::atomic<MemoryPressureLevel> pressure{ MemoryPressureLevel::kNone };
    std::atomic<Priority> priority{ Priority::kUserBlocking };
    std::atomic<bool> memorySaver{ false };
    std::atomic<bool> batterySaver{ false };
    std::atomic<bool> frozen{ false };
    bool idle = false;
    std::atomic<double> loadDeadline{ 0 };
    bool isLoading() const
    {
        auto deadline = loadDeadline.load(std::memory_order_relaxed);
        return deadline && g_v8Platform && g_v8Platform.value()->MonotonicallyIncreasingTime() < deadline;
    }
    bool sizeModeFromPolicy = false;
    uintptr_t requestedStackLimit = 0;
    std::unordered_map<Escargot::ContextRef*, ContextSettings> contextSettings;
    std::function<ModifyCodeGenerationFromStringsResult(Local<Context>, Local<Value>, bool)> modifyCodeGeneration;
    Optional<AllowWasmCodeGenerationCallback> allowWasmCodeGeneration;
#if defined(ENABLE_WASM)
    Escargot::V8Operations::WasmSources wasmSources;
    Optional<ExtensionCallback> wasmModule;
    Optional<ExtensionCallback> wasmInstance;
    Optional<WasmStreamingCallback> wasmStreaming;
    Optional<WasmAsyncResolvePromiseCallback> wasmResolve;
    struct StreamEntry {
        Global<Value> key;
        std::shared_ptr<WasmStreaming> pending;
        std::weak_ptr<WasmStreaming> stream;
    };
    std::vector<std::unique_ptr<StreamEntry>> wasmStreams;
#endif
    Optional<HostInitializeImportMetaObjectCallback> initializeImportMeta;
    Optional<UseCounterCallback> useCounter;
    Optional<AtomicsWaitCallback> waitCallback;
    Optional<void*> waitCallbackData;
    Optional<HostCreateShadowRealmContextCallback> createShadowRealm;
    Optional<IsJSApiWrapperNativeErrorCallback> wrapperError;
    Optional<SharedArrayBufferConstructorEnabledCallback> sharedArrayBufferEnabled;
    Optional<JavaScriptCompileHintsMagicEnabledCallback> compileHintsMagicEnabled;
    bool perContextSharedArrayBuffer = g_perContextSharedArrayBuffer.load(std::memory_order_relaxed);
    Optional<HostImportModuleDynamicallyCallback> dynamicImport;
    Optional<LegacyHostImportModuleDynamicallyCallback> legacyDynamicImport;
    Optional<PromiseHook> promiseHook;
    bool promiseHooksRegistered = false;
    Optional<PromiseRejectCallback> promiseRejection;
    Optional<FailedAccessCheckCallback> failedAccess;
    std::vector<BeforeCallEnteredCallback> beforeCall;
    std::vector<CallCompletedCallback> afterCall;
    std::unique_ptr<MicrotaskQueue> defaultQueue;
    std::vector<MicrotaskQueue*> customQueues;
    MicrotaskQueue* queueFor(Local<Context> context)
    {
        if (!customQueues.empty() && !context.IsEmpty()) {
            auto found = contextSettings.find(context->escargotContext());
            if (found != contextSettings.end() && found->second.queue)
                return found->second.queue.value();
        }
        return defaultQueue.get();
    }
    void notifyCallHooks(Isolate* isolate, const std::vector<CallCompletedCallback>& callbacks)
    {
        if (callbacks.empty() || notifyingCallHooks)
            return;
        notifyingCallHooks = true;
        auto snapshot = callbacks;
        for (auto callback : snapshot)
            callback(isolate);
        notifyingCallHooks = false;
    }
    bool notifyingCallHooks = false;
    struct Interrupt {
        InterruptCallback callback;
        Optional<void*> data;
    };
    enum class Execution { Running,
                           Requested,
                           Terminating };
    std::atomic<Execution> execution{ Execution::Running };
    std::mutex interruptMutex;
    std::vector<Interrupt> interrupts;
    std::vector<std::pair<uint32_t, bool>> globalReleases;

    static bool deliverInterrupts(void* data, Escargot::ExecutionStateRef* state)
    {
        auto* isolate = static_cast<Isolate*>(data);
        auto& impl = *isolate->m_impl;
        if (impl.cpuProfiles)
            detail::collectCpuSample(*impl.cpuProfiles, state, false);
        std::vector<Interrupt> tasks;
        std::vector<std::pair<uint32_t, bool>> releases;
        {
            std::lock_guard<std::mutex> lock(impl.interruptMutex);
            tasks.swap(impl.interrupts);
            releases.swap(impl.globalReleases);
        }
        for (auto release : releases)
            isolate->releaseGlobal(release.first, release.second);
        // Embedders may request more interrupts or termination from a callback.
        isolate->updateMemoryPolicy();
        isolate->handleMemoryPressure();
        for (const auto& task : tasks)
            task.callback(isolate, task.data.value_or(nullptr));
        auto requested = Execution::Requested;
        return impl.execution.compare_exchange_strong(requested, Execution::Terminating);
    }

    unsigned apiCallDepth = 0;
    unsigned runningMicrotasks = 0;
    struct Finalizable {
        Escargot::ValueRef* target;
        void* data;
        void (*invoke)(void*, bool);
        enum State { Weak,
                     Candidate,
                     Pending };
        State state = Weak;
    };
    std::vector<Finalizable> finalizers;
    std::unordered_map<void*, void (*)(void*)> weakHandles;
    bool runningWeakSecondPasses = false;
    std::vector<std::function<void()>> weakSecondPasses;
};

struct TryCatch::Impl {
    size_t callbackDepth = g_callbackDepth;
    bool captureMessage = true;
    bool terminated = false;
    bool canContinue = true;
    bool verbose = false;
    Escargot::PersistentRefHolder<Escargot::ValueRef> exception;
    Isolate::Impl::ExceptionInfo info;
    Escargot::PersistentRefHolder<Escargot::ValueRef> previousException;
    Isolate::Impl::ExceptionInfo previousInfo;
};

ExecutionContextScope::ExecutionContextScope(Isolate* isolate, Local<Context> context)
    : m_isolate(isolate)
    , m_previous(isolate->m_impl->currentContext)
{
    isolate->m_impl->currentContext = context.get();
}

ExecutionContextScope::~ExecutionContextScope()
{
    m_isolate->m_impl->currentContext = m_previous;
}

class ApiCallScope {
public:
    enum Hooks { kSkipHooks,
                 kNotifyHooks };
    explicit ApiCallScope(Local<Context> context, Hooks hooks = kSkipHooks)
        : m_isolate(context->GetIsolate())
        , m_contextScope(m_isolate, context)
        , m_hooks(hooks)
    {
        auto& impl = *m_isolate->m_impl;
        if (!impl.apiCallDepth && !impl.runningMicrotasks && m_hooks == kNotifyHooks
            && impl.execution.load(std::memory_order_relaxed) == Isolate::Impl::Execution::Terminating) {
            auto terminated = Isolate::Impl::Execution::Terminating;
            impl.execution.compare_exchange_strong(terminated, Isolate::Impl::Execution::Running);
        }
        if (impl.apiCallDepth && impl.exception.get()) {
            // A native constructor can schedule a throw, then enter another
            // callback while finishing its wrapper. Only its own callback
            // exit should consume the pending exception.
            m_suspended.reset(new SuspendedException{
                std::move(impl.exception), std::move(impl.exceptionInfo) });
            impl.exceptionInfo = {};
        }
        ++impl.apiCallDepth;
        if (m_hooks == kNotifyHooks)
            impl.notifyCallHooks(m_isolate, impl.beforeCall);
    }

    ~ApiCallScope()
    {
        auto& impl = *m_isolate->m_impl;
        if (m_suspended && !impl.exception.get()) {
            impl.exception = std::move(m_suspended->exception);
            impl.exceptionInfo = std::move(m_suspended->info);
        }
        if (--impl.apiCallDepth == 0) {
            m_isolate->drainWeakSecondPasses();
            if (impl.exception.get()) {
                // A C++ handler owns a caught exception. Do not leave it pending
                // for a later successful JavaScript call or run jobs on failure.
                if (impl.currentTryCatch.has_value()) {
                    m_isolate->takeException();
                }
            } else if (!m_isolate->IsExecutionTerminating()) {
                auto* queue = impl.queueFor(m_isolate->GetCurrentContext());
                if (queue->m_impl->policy == MicrotasksPolicy::kAuto)
                    queue->PerformCheckpoint(m_isolate);
            }
            if (m_hooks == kNotifyHooks)
                impl.notifyCallHooks(m_isolate, impl.afterCall);
        }
    }

    ApiCallScope(const ApiCallScope&) = delete;
    ApiCallScope& operator=(const ApiCallScope&) = delete;

private:
    struct SuspendedException {
        Escargot::PersistentRefHolder<Escargot::ValueRef> exception;
        Isolate::Impl::ExceptionInfo info;
    };
    std::unique_ptr<SuspendedException> m_suspended;
    Isolate* m_isolate;
    ExecutionContextScope m_contextScope;
    Hooks m_hooks;
};

// Execute with the requested realm even if the API is invoked from another
// context. Keep exception capture and the outermost checkpoint in one place.
Optional<Escargot::ValueRef*> detail::evaluateRaw(Local<Context> context, Operation action, void* data)
{
    if (context.IsEmpty())
        return {};
    auto* isolate = context->GetIsolate();
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), action, data);
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    return result.result;
}

using detail::evaluate;

MaybeLocal<Value> JSON::Parse(Local<Context> context, Local<String> text)
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        auto* global = state->context()->globalObject();
        Escargot::ValueRef* arg = text->escargotValue();
        return global->jsonParse()->call(state, global->json(), 1, &arg);
    });
    if (!result)
        return {};
    return context->GetIsolate()->wrapValue(result.value());
}

MaybeLocal<String> JSON::Stringify(Local<Context> context, Local<Value> value, Local<String> gap)
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        auto* global = state->context()->globalObject();
        auto* undefined = Escargot::ValueRef::createUndefined();
        Escargot::ValueRef* args[] = { value->escargotValue(), undefined,
                                       gap.IsEmpty() ? undefined : gap->escargotValue() };
        return global->jsonStringify()->call(state, global->json(), 3, args);
    });
    if (!result)
        return {};
    auto* isolate = context->GetIsolate();
    if (result.value()->isUndefined())
        return String::NewFromUtf8Literal(isolate, "undefined");
    return isolate->makeLocal<String>(result.value()->asString());
}

Value::Value(Escargot::ValueRef* value)
    : m_value(value)
{
}

inline void Value::Root::setLocal(Escargot::OptionalRef<Escargot::ValueRef> value)
{
    // Only clones may become weak. A reusable local owns its strong slot
    // for the whole time it spends in the isolate's cache.
    assert(m_holder && !isWeak());
    *m_holder = value.get();
}

Data* Value::clone() const { return new Value(escargotValue()); }

// Inlining can spill the weak target's Optional into the caller's frame, where
// conservative GC keeps seeing it after the query ends. Keep that temporary in
// this frame and return only bool to callers that do not need the target.
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
bool
TracedGlobalBase::IsEmpty() const
{
    return !tracedValue().has_value();
}


bool Value::IsUndefined() const { return escargotValue()->isUndefined(); }
bool Value::IsNull() const { return escargotValue()->isNull(); }
bool Value::IsBoolean() const { return escargotValue()->isBoolean(); }
bool Value::IsNumber() const { return escargotValue()->isNumber(); }
bool Value::IsInt32() const { return escargotValue()->isInt32(); }
bool Value::IsBigInt() const { return escargotValue()->isBigInt(); }
bool Value::IsString() const { return escargotValue()->isString(); }
bool Value::IsSymbol() const { return escargotValue()->isSymbol(); }
bool Value::IsObject() const { return escargotValue()->isObject(); }
bool Value::IsFunction() const { return escargotValue()->isCallable(); }
bool Value::IsArray() const { return escargotValue()->isArrayObject(); }
bool Value::IsArrayBuffer() const { return escargotValue()->isArrayBufferObject(); }
bool Value::IsSharedArrayBuffer() const { return escargotValue()->isSharedArrayBufferObject(); }
bool Value::IsArrayBufferView() const { return escargotValue()->isArrayBufferView(); }
bool Value::IsDataView() const { return escargotValue()->isDataViewObject(); }
bool Value::IsTypedArray() const { return escargotValue()->isTypedArrayObject(); }
#define ESCARGOT_V8_TYPED_ARRAY_IS(Name, EscargotName, Element) \
    bool Value::Is##Name() const { return escargotValue()->is##EscargotName(); }
ESCARGOT_V8_TYPED_ARRAY_LIST(ESCARGOT_V8_TYPED_ARRAY_IS)
#undef ESCARGOT_V8_TYPED_ARRAY_IS
bool Value::IsPromise() const { return escargotValue()->isPromiseObject(); }
bool Value::IsDate() const { return escargotValue()->isDateObject(); }
bool Value::IsExternal() const
{
    return escargotValue()->isObject()
        && extraDataMagic(escargotValue()->asObject()->extraData()) == kExternalMagic;
}

// A numeric handle needs no context or JS entry for primitive conversions.
static int32_t numberToInt32(double number)
{
    if (!std::isfinite(number))
        return 0;
    double value = std::fmod(std::trunc(number), 4294967296.0);
    if (value >= 2147483648.0)
        value -= 4294967296.0;
    else if (value < -2147483648.0)
        value += 4294967296.0;
    return static_cast<int32_t>(value);
}

static int64_t numberToInt64(double number)
{
    if (std::isnan(number))
        return 0;
    if (number >= 0x1p63)
        return std::numeric_limits<int64_t>::max();
    if (number <= -0x1p63)
        return std::numeric_limits<int64_t>::min();
    return static_cast<int64_t>(number);
}

Maybe<double> Value::NumberValue(Local<Context> context) const
{
    if (IsNumber())
        return escargotValue()->asNumber();
    if (context.IsEmpty())
        return {};
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* value) {
            return Escargot::ValueRef::create(value->toNumber(state));
        },
        escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return result.result->asNumber();
}

Maybe<int32_t> Value::Int32Value(Local<Context> context) const
{
    if (IsNumber())
        return numberToInt32(escargotValue()->asNumber());
    if (context.IsEmpty())
        return {};
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* value) {
            return Escargot::ValueRef::create(value->toInt32(state));
        },
        escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return result.result->asInt32();
}

Maybe<uint32_t> Value::Uint32Value(Local<Context> context) const
{
    if (IsNumber())
        return static_cast<uint32_t>(numberToInt32(escargotValue()->asNumber()));
    if (context.IsEmpty())
        return {};
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        auto* value = escargotValue();
        if (!value->isNumber()) {
            // V8 clamps a negative small integer produced by coercion. A
            // number passed directly instead uses the full unsigned range.
            value = Escargot::ValueRef::create(value->toNumber(state));
            if (value->isInt32() && value->asInt32() < 0)
                return Escargot::ValueRef::create(0);
        }
        return Escargot::ValueRef::create(value->toUint32(state));
    });
    if (!result)
        return {};
    return static_cast<uint32_t>(result.value()->asNumber());
}

Maybe<int64_t> Value::IntegerValue(Local<Context> context) const
{
    if (IsNumber())
        return numberToInt64(escargotValue()->asNumber());
    if (context.IsEmpty())
        return {};
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* value) {
            return Escargot::ValueRef::create(value->toInteger(state));
        },
        escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return numberToInt64(result.result->asNumber());
}

Local<Boolean> Value::ToBoolean(Isolate* isolate) const
{
    return Boolean::New(isolate, BooleanValue(isolate));
}

bool Value::BooleanValue(Isolate*) const
{
    // ECMAScript ToBoolean is independent of the current realm.
    return escargotValue()->toBoolean(nullptr);
}

Maybe<bool> Value::BooleanValue(Local<Context> context) const
{
    if (context.IsEmpty())
        return {};
    return Just(BooleanValue(context->GetIsolate()));
}

Local<String> Value::TypeOf(Isolate* isolate) const
{
    if (IsUndefined())
        return String::NewFromUtf8Literal(isolate, "undefined");
    if (IsBoolean())
        return String::NewFromUtf8Literal(isolate, "boolean");
    if (IsNumber())
        return String::NewFromUtf8Literal(isolate, "number");
    if (IsString())
        return String::NewFromUtf8Literal(isolate, "string");
    if (IsBigInt())
        return String::NewFromUtf8Literal(isolate, "bigint");
    if (IsSymbol())
        return String::NewFromUtf8Literal(isolate, "symbol");
    if (IsFunction())
        return String::NewFromUtf8Literal(isolate, "function");
    return String::NewFromUtf8Literal(isolate, "object");
}

MaybeLocal<Number> Value::ToNumber(Local<Context> context) const
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* value) {
            return Escargot::ValueRef::create(value->toNumber(state));
        },
        escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result).As<Number>();
}

MaybeLocal<Object> Value::ToObject(Local<Context> context) const
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* value) {
            if (value->isUndefined() || value->isNull()) {
                state->throwException(Escargot::ErrorObjectRef::create(state, Escargot::ErrorObjectRef::Code::TypeError,
                                                                       Escargot::StringRef::createFromASCII("Cannot convert undefined or null to object")));
            }
            return static_cast<Escargot::ValueRef*>(value->toObject(state));
        },
        escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result).As<Object>();
}

MaybeLocal<String> Value::ToString(Local<Context> context) const
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* value) -> Escargot::ValueRef* {
            return value->toString(state);
        },
        escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->makeLocal<String>(result.result->asString());
}

Name::Name(Escargot::ValueRef* value)
    : Primitive(value)
{
}

Data* Name::clone() const { return new Name(escargotValue()); }

Symbol::Symbol(Escargot::SymbolRef* value)
    : v8::Name(value)
{
}

Data* Symbol::clone() const { return new Symbol(escargotValue()->asSymbol()); }

Local<Symbol> Symbol::New(Isolate* isolate, Local<String> description)
{
    Escargot::OptionalRef<Escargot::StringRef> text(
        description.IsEmpty() ? nullptr : description->escargotValue()->asString());
    return isolate->makeLocal<Symbol>(Escargot::SymbolRef::create(text));
}

Escargot::SymbolRef* Isolate::apiSymbol(Local<String> name, bool isPrivate)
{
    auto* string = name->escargotValue()->asString();
    auto data = string->stringBufferAccessData();
    std::u16string key;
    key.reserve(data.length);
    for (size_t i = 0; i < data.length; ++i)
        key.push_back(data.charAt(i));
    auto& symbols = isPrivate ? m_impl->privateSymbols : m_impl->apiSymbols;
    auto& entry = symbols[std::move(key)];
    if (!entry.get())
        entry.reset(Escargot::SymbolRef::create(string));
    return entry.get();
}

Local<Symbol> Symbol::For(Isolate* isolate, Local<String> name)
{
    return isolate->makeLocal<Symbol>(Escargot::SymbolRef::fromGlobalSymbolRegistry(
        isolate->escargotVM(), name->escargotValue()->asString()));
}

Local<Symbol> Symbol::ForApi(Isolate* isolate, Local<String> name)
{
    return isolate->makeLocal<Symbol>(isolate->apiSymbol(name, false));
}

Local<Private> Private::New(Isolate* isolate, Local<String> name)
{
    return isolate->makeLocal<Private>(Escargot::SymbolRef::create(
        name.IsEmpty() ? nullptr : name->escargotValue()->asString()));
}

Local<Private> Private::ForApi(Isolate* isolate, Local<String> name)
{
    return isolate->makeLocal<Private>(isolate->apiSymbol(name, true));
}

Local<Value> Private::Name() const
{
    return owner()->wrapValue(m_key.get()->descriptionValue());
}

Escargot::OptionalRef<Escargot::MapObjectRef> Isolate::privateProperties(
    Escargot::ExecutionStateRef* state, Escargot::ValueRef* receiver, bool create)
{
    // A weak table keeps the hidden slots off JS objects, including proxies
    // and frozen objects. A slot pointing back to its receiver forms no root.
    auto& receivers = m_impl->privateData;
    if (!receivers.get()) {
        if (!create)
            return {};
        receivers.reset(Escargot::WeakMapObjectRef::create(state));
    }
    auto* entry = receivers.get()->get(state, receiver);
    if (entry->isMapObject())
        return entry->asMapObject();
    if (!create)
        return {};
    auto* slots = Escargot::MapObjectRef::create(state);
    receivers.get()->set(state, receiver, slots);
    return slots;
}

Maybe<bool> Object::SetPrivate(Local<Context> context, Local<Private> key, Local<Value> value)
{
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        auto slots = owner()->privateProperties(state, escargotValue(), true);
        if (!slots.hasValue())
            return false;
        slots.value()->set(state, key->m_key.get(), value->escargotValue());
        return true;
    });
}

MaybeLocal<Value> Object::GetPrivate(Local<Context> context, Local<Private> key)
{
    return detail::evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
        auto slots = owner()->privateProperties(state, escargotValue(), false);
        return slots.hasValue() ? slots.value()->get(state, key->m_key.get()) : Escargot::ValueRef::createUndefined();
    });
}

Maybe<bool> Object::HasPrivate(Local<Context> context, Local<Private> key)
{
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        auto slots = owner()->privateProperties(state, escargotValue(), false);
        return slots.hasValue() && slots.value()->has(state, key->m_key.get());
    });
}

Maybe<bool> Object::DeletePrivate(Local<Context> context, Local<Private> key)
{
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        auto slots = owner()->privateProperties(state, escargotValue(), false);
        if (slots.hasValue())
            slots.value()->deleteOperation(state, key->m_key.get());
        return true;
    });
}

Local<Symbol> Symbol::GetAsyncIterator(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->asyncIteratorSymbol());
}

Local<Symbol> Symbol::GetAsyncDispose(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->asyncDisposeSymbol());
}

Local<Symbol> Symbol::GetDispose(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->disposeSymbol());
}

Local<Symbol> Symbol::GetHasInstance(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->hasInstanceSymbol());
}

Local<Symbol> Symbol::GetIsConcatSpreadable(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->isConcatSpreadableSymbol());
}

Local<Symbol> Symbol::GetIterator(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->iteratorSymbol());
}

Local<Symbol> Symbol::GetMatch(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->matchSymbol());
}

Local<Symbol> Symbol::GetMatchAll(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->matchAllSymbol());
}

Local<Symbol> Symbol::GetReplace(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->replaceSymbol());
}

Local<Symbol> Symbol::GetSearch(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->searchSymbol());
}

Local<Symbol> Symbol::GetSpecies(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->speciesSymbol());
}

Local<Symbol> Symbol::GetSplit(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->splitSymbol());
}

Local<Symbol> Symbol::GetToPrimitive(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->toPrimitiveSymbol());
}

Local<Symbol> Symbol::GetToStringTag(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->toStringTagSymbol());
}

Local<Symbol> Symbol::GetUnscopables(Isolate* isolate)
{
    return isolate->makeLocal<Symbol>(isolate->escargotVM()->unscopablesSymbol());
}

Local<Value> Symbol::Name() const
{
    Isolate* isolate = Isolate::GetCurrent();
    return isolate->wrapValue(escargotValue()->asSymbol()->descriptionValue());
}

Number::Number(Escargot::ValueRef* value)
    : Numeric(value)
{
}

Data* Number::clone() const { return new Number(escargotValue()); }

Local<Number> Number::New(Isolate* isolate, double value)
{
    return isolate->wrapValue(Escargot::ValueRef::create(value)).As<Number>();
}

double Number::Value() const
{
    return escargotValue()->asNumber();
}

Integer::Integer(Escargot::ValueRef* value)
    : v8::Number(value)
{
}

Data* Integer::clone() const { return new Integer(escargotValue()); }

Local<Integer> Integer::New(Isolate* isolate, int32_t value)
{
    return isolate->makeLocal<Int32>(Escargot::ValueRef::create(value));
}

Local<Integer> Integer::NewFromUnsigned(Isolate* isolate, uint32_t value)
{
    if (value <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
        return New(isolate, static_cast<int32_t>(value));
    return isolate->makeLocal<Uint32>(Escargot::ValueRef::create(value));
}

Int32::Int32(Escargot::ValueRef* value)
    : Integer(value)
{
}

Data* Int32::clone() const { return new Int32(escargotValue()); }
int32_t Int32::Value() const { return static_cast<int32_t>(escargotValue()->asNumber()); }

BigInt::BigInt(Escargot::BigIntRef* value)
    : Numeric(value)
{
}

Data* BigInt::clone() const { return new BigInt(escargotValue()->asBigInt()); }

Local<BigInt> BigInt::New(Isolate* isolate, int64_t value)
{
    return isolate->makeLocal<BigInt>(Escargot::BigIntRef::create(value));
}

Local<BigInt> BigInt::NewFromUnsigned(Isolate* isolate, uint64_t value)
{
    return isolate->makeLocal<BigInt>(Escargot::BigIntRef::create(value));
}

int64_t BigInt::Int64Value(bool* lossless) const
{
    auto* number = escargotValue()->asBigInt();
    int64_t value = number->toInt64();
    if (lossless)
        *lossless = number->equals(Escargot::BigIntRef::create(value));
    return value;
}

uint64_t BigInt::Uint64Value(bool* lossless) const
{
    auto* number = escargotValue()->asBigInt();
    uint64_t value = number->toUint64();
    if (lossless)
        *lossless = number->equals(Escargot::BigIntRef::create(value));
    return value;
}

Boolean::Boolean(Escargot::ValueRef* value)
    : Primitive(value)
{
}

Data* Boolean::clone() const { return new Boolean(escargotValue()); }

Local<Boolean> Boolean::New(Isolate* isolate, bool value)
{
    return isolate->makeLocal<Boolean>(Escargot::ValueRef::create(value));
}

bool Boolean::Value() const
{
    return escargotValue()->asBoolean();
}

Object::Object(Escargot::ValueRef* value)
    : Value(value)
{
}

Data* Object::clone() const { return new Object(escargotValue()); }

Local<Object> Object::New(Isolate* isolate)
{
    Local<Context> context = isolate->GetCurrentContext();
    if (context.IsEmpty()) {
        return {};
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state) -> Escargot::ValueRef* {
            return Escargot::ObjectRef::create(state);
        });
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    return isolate->makeLocal<Object>(result.result->asObject());
}

Local<Object> Object::New(Isolate* isolate, Local<Value> prototypeOrNull,
                          Local<Name>* names, Local<Value>* values, size_t length)
{
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty() || prototypeOrNull.IsEmpty() || !(prototypeOrNull->IsObject() || prototypeOrNull->IsNull()) || (length && (!names || !values))) {
        return {};
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* prototype,
           Local<Name>* keys, Local<Value>* entries, size_t count) -> Escargot::ValueRef* {
            auto* object = Escargot::ObjectRef::create(state);
            if (!object->setPrototype(state, prototype))
                return Escargot::ValueRef::createUndefined();
            for (size_t i = 0; i < count; ++i) {
                // Defining a row must not run inherited setters, including __proto__.
                if (!object->defineDataProperty(state, keys[i]->escargotValue(),
                                                entries[i]->escargotValue(), true, true, true))
                    return Escargot::ValueRef::createUndefined();
            }
            return object;
        },
        prototypeOrNull->escargotValue(), names, values, length);
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    if (!result.result->isObject())
        return {};
    return isolate->makeLocal<Object>(result.result->asObject());
}

bool Value::StrictEquals(Local<Value> other) const
{
    if (other.IsEmpty())
        return false;
    auto* left = escargotValue();
    auto* right = other->escargotValue();
    // Strict equality needs no active context. Compare numbers before identity
    // so NaN is unequal to itself and the two signed zeros compare equal.
    if (left->isNumber())
        return right->isNumber() && left->asNumber() == right->asNumber();
    if (left == right)
        return true;
    if (left->isString())
        return right->isString() && left->asString()->equals(right->asString());
    if (left->isBigInt())
        return right->isBigInt() && left->asBigInt()->equals(right->asBigInt());
    return false;
}

Maybe<bool> Value::Equals(Local<Context> context, Local<Value> other) const
{
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* left, Escargot::ValueRef* right) -> Escargot::ValueRef* { return Escargot::ValueRef::create(left->abstractEqualsTo(state, right)); }, escargotValue(), other->escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return Just(result.result->asBoolean());
}

Maybe<bool> Object::DefineOwnProperty(Local<Context> context, Local<Name> key,
                                      Local<Value> value, PropertyAttribute attributes)
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object, Escargot::ValueRef* key, Escargot::ValueRef* value, int attributes) -> Escargot::ValueRef* { return Escargot::ValueRef::create(object->defineDataProperty(state, key, value,
                                                                                                                                                                                                                                                                                                                           !(attributes & ReadOnly), !(attributes & DontEnum), !(attributes & DontDelete))); }, escargotValue()->asObject(), key->escargotValue(), value->escargotValue(), static_cast<int>(attributes));
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return Just(result.result->asBoolean());
}

MaybeLocal<Context> Object::GetCreationContext()
{
    auto* object = escargotValue()->asObject();
    // Global proxies do not inherit from their target's Object prototype.
    if (object->isGlobalObjectProxyObject()) {
        Escargot::OptionalRef<Escargot::GlobalObjectRef> target = object->asGlobalObjectProxyObject()->target();
        if (!target)
            return {};
        object = target.value()->object();
    }
    auto context = object->creationContext();
    if (!context.hasValue())
        return {};
    auto* isolate = GetIsolate();
    return isolate->makeLocal<Context>(isolate, context.value());
}

Maybe<bool> Object::Delete(Local<Context> context, Local<Value> key)
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object, Escargot::ValueRef* key) -> Escargot::ValueRef* { return Escargot::ValueRef::create(object->deleteOwnProperty(state, key)); }, escargotValue()->asObject(), key->escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return Just(result.result->asBoolean());
}

Maybe<bool> Object::Delete(Local<Context> context, uint32_t index)
{
    return Delete(context, context->GetIsolate()->wrapValue(Escargot::ValueRef::create(index)));
}

MaybeLocal<Value> Object::Get(Local<Context> context, Local<Value> key)
{
    return Get(context, key, {});
}

MaybeLocal<Value> Object::Get(Local<Context> context, Local<Value> key, MaybeLocal<Object> receiver)
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(), Escargot::V8Operations::getProperty,
        escargotValue()->asObject(), key->escargotValue(),
        receiver.FromMaybe(Local<Object>(this))->escargotValue()->asObject());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result);
}

MaybeLocal<Value> Object::Get(Local<Context> context, uint32_t index)
{
    return Get(context, context->GetIsolate()->wrapValue(Escargot::ValueRef::create(index)));
}

Maybe<bool> Object::Has(Local<Context> context, Local<Value> key)
{
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object, Escargot::ValueRef* name) -> Escargot::ValueRef* {
            return Escargot::ValueRef::create(object->hasProperty(state, name));
        },
        escargotValue()->asObject(), key->escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return Just(result.result->asBoolean());
}

Maybe<bool> Object::Has(Local<Context> context, uint32_t index)
{
    return Has(context, context->GetIsolate()->wrapValue(Escargot::ValueRef::create(index)));
}

static Maybe<bool> hasOwnProperty(Local<Context> context, Escargot::ObjectRef* object,
                                  Escargot::ValueRef* key)
{
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* target,
           Escargot::ValueRef* name) -> Escargot::ValueRef* {
            return Escargot::ValueRef::create(target->hasOwnProperty(state, name));
        },
        object, key);
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return Just(result.result->asBoolean());
}

Maybe<bool> Object::HasOwnProperty(Local<Context> context, Local<Name> key)
{
    return hasOwnProperty(context, escargotValue()->asObject(), key->escargotValue());
}

Maybe<bool> Object::HasOwnProperty(Local<Context> context, uint32_t index)
{
    return hasOwnProperty(context, escargotValue()->asObject(), Escargot::ValueRef::create(index));
}

MaybeLocal<Array> Object::GetPropertyNames(Local<Context> context)
{
    return GetPropertyNames(context, KeyCollectionMode::kIncludePrototypes,
                            static_cast<PropertyFilter>(ONLY_ENUMERABLE | SKIP_SYMBOLS),
                            IndexFilter::kIncludeIndices);
}

MaybeLocal<Array> Object::GetOwnPropertyNames(Local<Context> context)
{
    return GetOwnPropertyNames(context, static_cast<PropertyFilter>(ONLY_ENUMERABLE | SKIP_SYMBOLS));
}

MaybeLocal<Array> Object::GetOwnPropertyNames(Local<Context> context, PropertyFilter filter,
                                              KeyConversionMode conversion)
{
    return GetPropertyNames(context, KeyCollectionMode::kOwnOnly, filter,
                            IndexFilter::kIncludeIndices, conversion);
}

MaybeLocal<Array> Object::GetPropertyNames(Local<Context> context, KeyCollectionMode mode,
                                           PropertyFilter filter, IndexFilter indices,
                                           KeyConversionMode conversion)
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        using Object = Escargot::ObjectRef;
        using Value = Escargot::ValueRef;
        auto* names = Escargot::ValueVectorRef::create();
        auto* seen = Escargot::SetObjectRef::create(state);
        Escargot::OptionalRef<Object> current = escargotValue()->asObject();
        while (current.hasValue() && !seen->has(state, current.value())) {
            auto* object = current.value();
            seen->add(state, object);
            auto intercepted = Escargot::V8Operations::interceptedKeys(state, object,
                                                                       { !!(filter & ONLY_ENUMERABLE), !!(filter & SKIP_SYMBOLS), !!(filter & SKIP_STRINGS),
                                                                         indices == IndexFilter::kSkipIndices, true, !!(filter & ONLY_WRITABLE), !!(filter & ONLY_CONFIGURABLE) });
            auto* keys = intercepted.hasValue() ? intercepted.value() : object->ownPropertyKeys(state);
            for (size_t i = 0; i < keys->size(); ++i) {
                auto* key = keys->at(i);
                if (intercepted.hasValue()) {
                    if (!seen->has(state, key)) {
                        seen->add(state, key);
                        names->pushBack(key->isNumber() && conversion == KeyConversionMode::kConvertToString
                                            ? key->toString(state)
                                            : key);
                    }
                    continue;
                }
                if ((filter & (key->isSymbol() ? SKIP_SYMBOLS : SKIP_STRINGS)) || seen->has(state, key))
                    continue;
                auto index = key->isSymbol() ? Value::InvalidIndexPropertyValue : key->tryToUseAsIndexProperty(state);
                if (index != Value::InvalidIndexPropertyValue && indices == IndexFilter::kSkipIndices)
                    continue;
                // A non-enumerable own property shadows the same inherited key.
                // Inspect flags directly so a native accessor never runs here.
                if (filter & (ONLY_WRITABLE | ONLY_ENUMERABLE | ONLY_CONFIGURABLE)) {
                    auto attrs = object->getOwnPropertyAttributes(state, key);
                    if (attrs == Object::NotPresent)
                        continue;
                    seen->add(state, key);
                    if (((filter & ONLY_ENUMERABLE) && (attrs & Object::NonEnumerablePresent))
                        || ((filter & ONLY_CONFIGURABLE) && (attrs & Object::NonConfigurablePresent))
                        || ((filter & ONLY_WRITABLE) && (attrs & Object::NonWritablePresent)))
                        continue;
                } else {
                    seen->add(state, key);
                }
                if (index != Value::InvalidIndexPropertyValue && conversion == KeyConversionMode::kKeepNumbers)
                    key = Value::create(index);
                names->pushBack(key);
            }
            if (mode == KeyCollectionMode::kOwnOnly)
                break;
            current = object->getPrototypeObject(state);
        }
        return Escargot::ArrayObjectRef::create(state, names);
    });
    if (!result)
        return {};
    return context->GetIsolate()->makeLocal<Array>(result.value()->asArrayObject());
}

MaybeLocal<Value> Object::GetOwnPropertyDescriptor(Local<Context> context, Local<Name> key)
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asObject()->getOwnPropertyDescriptor(state, key->escargotValue());
    });
    if (!result)
        return {};
    return context->GetIsolate()->wrapValue(result.value());
}

Maybe<PropertyAttribute> Object::GetPropertyAttributes(Local<Context> context, Local<Value> key)
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        using Object = Escargot::ObjectRef;
        auto* name = key->IsSymbol() ? key->escargotValue() : key->escargotValue()->toString(state);
        Escargot::OptionalRef<Object> current = escargotValue()->asObject();
        auto* visited = Escargot::SetObjectRef::create(state);
        while (current.hasValue() && !visited->has(state, current.value())) {
            auto* object = current.value();
            auto attrs = object->getOwnPropertyAttributes(state, name);
            if (attrs != Object::NotPresent) {
                return Escargot::ValueRef::create(((attrs & Object::NonWritablePresent) ? ReadOnly : 0)
                                                  | ((attrs & Object::NonEnumerablePresent) ? DontEnum : 0)
                                                  | ((attrs & Object::NonConfigurablePresent) ? DontDelete : 0));
            }
            visited->add(state, object);
            current = object->getPrototypeObject(state);
        }
        return Escargot::ValueRef::create(int(None));
    });
    if (!result)
        return {};
    return Just(static_cast<PropertyAttribute>(result.value()->asInt32()));
}

Maybe<bool> Object::Set(Local<Context> context, Local<Value> key, Local<Value> value)
{
    return Set(context, key, value, {});
}

Maybe<bool> Object::Set(Local<Context> context, Local<Value> key, Local<Value> value, MaybeLocal<Object> receiver)
{
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        Escargot::V8Operations::setProperty,
        escargotValue()->asObject(), key->escargotValue(), value->escargotValue(),
        receiver.FromMaybe(Local<Object>(this))->escargotValue()->asObject());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    // Non-strict assignment succeeds at the API boundary even if a
    // descriptor or proxy rejects the write without throwing.
    return Just(true);
}

Maybe<bool> Object::Set(Local<Context> context, uint32_t index, Local<Value> value)
{
    return Set(context, context->GetIsolate()->wrapValue(Escargot::ValueRef::create(index)), value);
}

MaybeLocal<Value> Object::CallAsFunction(Local<Context> context,
                                         Local<Value> receiver, int argc,
                                         Local<Value> argv[])
{
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    if (argc < 0 || (argc != 0 && argv == nullptr)) {
        return {};
    }
    std::vector<Escargot::ValueRef*> arguments;
    arguments.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        arguments.push_back(argv[i].IsEmpty()
                                ? Escargot::ValueRef::createUndefined()
                                : argv[i]->escargotValue());
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* callable,
           Escargot::ValueRef* thisValue, size_t count,
           Escargot::ValueRef** values) -> Escargot::ValueRef* {
            return callable->call(state, thisValue, count, values);
        },
        escargotValue(),
        receiver.IsEmpty() ? Escargot::ValueRef::createUndefined()
                           : receiver->escargotValue(),
        arguments.size(), arguments.data());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result);
}

WeakCallbackFields weakCallbackFields(Escargot::ObjectRef* object)
{
    WeakCallbackFields result;
    void* data = object->extraData();
    if (extraDataMagic(data) == kObjectFieldsMagic) {
        auto* fields = static_cast<ObjectFieldsData*>(data);
        for (int i = 0; i < kEmbedderFieldsInWeakCallback && i < fields->count; ++i) {
            result[i] = fields->slots()[i].alignedPointer();
        }
    }
    return result;
}

Local<Value> Object::GetPrototype()
{
    auto* isolate = Isolate::GetCurrent();
    auto* object = escargotValue()->asObject();
    // V8 exposes its hidden global object through the C++ API, while JS
    // Object.getPrototypeOf(globalThis) observes the global template prototype.
    if (object->isGlobalObjectProxyObject()) {
        Escargot::OptionalRef<Escargot::GlobalObjectRef> target = object->asGlobalObjectProxyObject()->target();
        if (target)
            return isolate->wrapValue(target.value());
        auto remote = Escargot::V8Operations::remotePrototype(object);
        return remote ? isolate->wrapValue(remote.value()) : Local<Value>(Null(isolate));
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(isolate->GetCurrentContext()->escargotContext(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object) -> Escargot::ValueRef* { return object->getPrototype(state); }, object);
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    return isolate->wrapValue(result.result);
}

Maybe<bool> Object::SetPrototype(Local<Context> context, Local<Value> prototype)
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object, Escargot::ValueRef* prototype) -> Escargot::ValueRef* { return Escargot::ValueRef::create(object->setPrototype(state, prototype)); }, escargotValue()->asObject(), prototype->escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return Just(result.result->asBoolean());
}

bool Object::IsApiWrapper() const
{
    auto* object = escargotValue()->asObject();
    if (object->isGlobalObjectProxyObject() || object->isGlobalObject() || internalFieldCount(object))
        return true;
    auto* data = object->extraData();
    if (extraDataMagic(data) == kTemplateFieldsMagic)
        return static_cast<TemplateFieldsData*>(data)->constructor.has_value();
    if (extraDataMagic(data) == kObjectFieldsMagic) {
        auto* fields = static_cast<ObjectFieldsData*>(data);
        return fields->constructor.has_value() || fields->wrappable.unwrap();
    }
    return false;
}

int Object::InternalFieldCount() const
{
    return internalFieldCount(escargotValue()->asObject());
}

Local<Object> Object::wrapperObject(const PersistentBase<Object>& object)
{
    return object.m_value;
}

Local<Object> Object::wrapperObject(const BasicTracedReference<Object>& object)
{
    return object.IsEmpty() ? Local<Object>() : Local<Object>(static_cast<Object*>(object.m_value.get()));
}

void Object::setWrappable(internal::Optional<void*> pointer, CppHeapPointerTag tag)
{
    auto* object = escargotValue()->asObject();
    if (!pointer.unwrap() && extraDataMagic(object->extraData()) != kObjectFieldsMagic)
        return;
    if (auto fields = ensureObjectFields(object)) {
        // This is a separate embedder-owned pointer. Numbered internal
        // fields remain available to the host and its heap tracer.
        fields.value()->wrappable = pointer;
        fields.value()->tag = pointer.unwrap() ? tag : CppHeapPointerTag::kNullTag;
    }
}

internal::Optional<void*> Object::wrappable(CppHeapPointerTagRange tags) const
{
    auto* fields = static_cast<ObjectFieldsData*>(escargotValue()->asObject()->extraData());
    if (extraDataMagic(fields) != kObjectFieldsMagic || fields->tag < tags.lower_bound || fields->tag > tags.upper_bound)
        return {};
    return fields->wrappable;
}

void Object::SetAlignedPointerInInternalField(int index, void* value)
{
    auto* object = escargotValue()->asObject();
    if (index < 0 || index >= internalFieldCount(object)) {
        return;
    }
    auto fields = ensureObjectFields(object);
    if (!fields)
        return;
    auto& slot = fields.value()->slots()[index];
    auto heap = GetIsolate()->m_impl->cppHeap;
    if (value && heap) {
        auto descriptor = heap.value()->wrapper_descriptor();
        if (descriptor.wrappable_instance_index == index && descriptor.wrappable_type_index < fields.value()->count) {
            if (auto ref = heap.value()->reference(value)) {
                slot = { ref.value(), InternalSlot::CppHeapPointer };
                return;
            }
        }
    }
    slot = { value == nullptr ? Optional<void*>() : Optional<void*>(value), InternalSlot::Pointer };
}

void* Object::GetAlignedPointerFromInternalField(int index) const
{
    if (auto* data = escargotValue()->asObject()->extraData()) {
        if (extraDataMagic(data) == kObjectFieldsMagic) {
            auto* fields = static_cast<ObjectFieldsData*>(data);
            if (index >= 0 && index < fields->count)
                return fields->slots()[index].alignedPointer().value_or(nullptr);
        }
    }
    return nullptr;
}

bool detail::hasNativeWrapper(Escargot::ObjectRef* object)
{
    auto* fields = static_cast<ObjectFieldsData*>(object->extraData());
    if (extraDataMagic(fields) != kObjectFieldsMagic)
        return false;
    if (fields->wrappable.unwrap())
        return true;
    if (usesBufferFields(object))
        return false;
    for (int i = 0; i < fields->count; ++i) {
        const auto& slot = fields->slots()[i];
        if (slot.alignedPointer())
            return true;
    }
    return false;
}

void detail::visitHeapObject(Escargot::ObjectRef* object, Escargot::V8Operations::HeapVisitor& visitor)
{
    Escargot::V8Operations::visitObjectEdges(object, visitor);
    auto* fields = static_cast<ObjectFieldsData*>(object->extraData());
    if (extraDataMagic(fields) != kObjectFieldsMagic)
        return;
    for (int i = 0; i < fields->count; ++i) {
        const auto& slot = fields->slots()[i];
        if (slot.kind != InternalSlot::Value || !slot.pointer)
            continue;
        auto* value = static_cast<Escargot::ValueRef*>(slot.pointer.value());
        if (value->isPointerValue() || (visitor.exposeNumbers && value->isNumber()))
            visitor.internal(std::to_string(i).c_str(), value);
    }
}

void Object::SetInternalField(int index, Local<detail::InternalFieldType> value)
{
    auto* object = escargotValue()->asObject();
    if (index < 0 || index >= internalFieldCount(object)) {
        return;
    }
    auto fields = ensureObjectFields(object);
    if (!fields)
        return;
    auto native = value.IsEmpty() ? Optional<Escargot::ValueRef*>(Escargot::ValueRef::createUndefined()) : value->nativeValue();
    if (native) {
        fields.value()->slots()[index] = { native.value(), InternalSlot::Value };
        return;
    }
    auto stored = value->storeField();
    if (stored) {
        fields.value()->slots()[index] = { stored.value(), InternalSlot::Data };
    } else {
        detail::Failure::api("v8::Object::SetInternalField", "Unsupported internal field data");
    }
}

Local<detail::InternalFieldType> Object::GetInternalField(int index) const
{
    auto* object = escargotValue()->asObject();
    if (index < 0 || index >= internalFieldCount(object)) {
        return {};
    }
    void* data = object->extraData();
    if (extraDataMagic(data) != kObjectFieldsMagic) {
        return Undefined(Isolate::GetCurrent());
    }
    InternalSlot& slot = static_cast<ObjectFieldsData*>(data)->slots()[index];
    if (slot.pointer) {
        if (slot.kind == InternalSlot::Value)
            return owner()->wrapValue(static_cast<Escargot::ValueRef*>(slot.pointer.value()));
#if !defined(ESCARGOT_V8_COMPAT_COBALT)
        if (slot.kind == InternalSlot::Data)
            return owner()->adoptLocal(static_cast<detail::StoredField*>(slot.pointer.value())->load());
#endif
    }
    return Undefined(owner());
}

Array::Array(Escargot::ArrayObjectRef* value)
    : Object(value)
{
}

Data* Array::clone() const { return new Array(escargotValue()->asArrayObject()); }

Local<Array> Array::New(Isolate* isolate, int length)
{
    Local<Context> context = isolate->GetCurrentContext();
    if (context.IsEmpty())
        return {};
    length = std::max(length, 0);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, uint64_t size) -> Escargot::ValueRef* {
            return Escargot::ArrayObjectRef::create(state, size);
        },
        static_cast<uint64_t>(length));
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    return isolate->makeLocal<Array>(result.result->asArrayObject());
}

Local<Array> Array::New(Isolate* isolate, Local<Value>* elements, size_t length)
{
    if (length > static_cast<size_t>(std::numeric_limits<int>::max())
        || (length != 0 && elements == nullptr))
        return {};
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty())
        return {};
    ApiCallScope callScope(context);
    std::vector<Escargot::ValueRef*> values;
    values.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        values.push_back(elements[i].IsEmpty() ? Escargot::ValueRef::createUndefined()
                                               : elements[i]->escargotValue());
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), [](Escargot::ExecutionStateRef* state, size_t length, Escargot::ValueRef** values) -> Escargot::ValueRef* {
            auto* array = Escargot::ArrayObjectRef::create(state, length);
            for (size_t i = 0; i < length; ++i) {
                array->defineDataProperty(state, Escargot::ValueRef::create(static_cast<uint32_t>(i)),
                                          values[i], true, true, true);
            }
            return array; }, length, values.data());
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    return isolate->makeLocal<Array>(result.result->asArrayObject());
}

bool detail::copyNumericArray(Local<Array> source, void* destination, uint32_t maxLength, CTypeInfo::Type type)
{
    if (source.IsEmpty())
        return false;
    auto context = source->owner()->GetCurrentContext();
    if (context.IsEmpty())
        return false;
    using Buffer = Escargot::V8Operations::NumericBuffer;
    Buffer buffer;
    switch (type) {
    case CTypeInfo::Type::kInt32:
        buffer = Buffer::Int32;
        break;
    case CTypeInfo::Type::kUint32:
        buffer = Buffer::Uint32;
        break;
    case CTypeInfo::Type::kFloat32:
        buffer = Buffer::Float;
        break;
    case CTypeInfo::Type::kFloat64:
        buffer = Buffer::Double;
        break;
    default:
        return false;
    }
    return Escargot::V8Operations::copyNumericArray(context->escargotContext(), source->escargotValue()->asObject(), destination, maxLength, buffer);
}

uint32_t Array::Length() const
{
    Isolate* isolate = Isolate::GetCurrent();
    Local<Context> context = isolate->GetCurrentContext();
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* array)
            -> Escargot::ValueRef* {
            return Escargot::ValueRef::create(array->length(state));
        },
        escargotValue()->asObject());
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return 0;
    }
    return result.result->asUInt32();
}

namespace {
class DefaultArrayBufferAllocator final : public ArrayBuffer::Allocator {
public:
    void* Allocate(size_t length) override
    {
#if defined(__linux__)
        if (length >= mappingThreshold) {
            auto mapping = mapArrayBuffer(length);
            if (!mapping)
                return nullptr;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_mappings.insert(mapping.value());
            return mapping.value();
        }
#endif
        return std::calloc(length, 1);
    }

    void* AllocateUninitialized(size_t length) override { return std::malloc(length); }

    void Free(void* data, size_t length) override
    {
#if defined(__linux__)
        // Cobalt also transfers malloc-backed data via kInternalized. Only
        // unmap buffers allocated by this allocator's zero-filled path.
        if (length >= mappingThreshold) {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_mappings.erase(data)) {
                munmap(data, length);
                return;
            }
        }
#else
        (void)length;
#endif
        std::free(data);
    }

#if defined(__linux__)
private:
    std::mutex m_mutex;
    std::unordered_set<void*> m_mappings;
#endif
};
} // namespace

ArrayBuffer::Allocator* ArrayBuffer::Allocator::NewDefaultAllocator()
{
    return new DefaultArrayBufferAllocator();
}

Date::Date(Escargot::DateObjectRef* value)
    : Object(value)
{
}

Data* Date::clone() const
{
    return new Date(escargotValue()->asDateObject());
}

MaybeLocal<Value> Date::New(Local<Context> context, double time)
{
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, double value) -> Escargot::ValueRef* {
            auto* date = Escargot::DateObjectRef::create(state);
            date->setTimeValue(state, Escargot::ValueRef::create(value));
            return date;
        },
        time);
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return Local<Value>(context->GetIsolate()->makeLocal<Date>(
        result.result->asDateObject()));
}

double Date::ValueOf() const
{
    return escargotValue()->asDateObject()->primitiveValue();
}

External::External(Escargot::ObjectRef* value)
    : Object(value)
{
}

Data* External::clone() const
{
    return new External(escargotValue()->asObject());
}

Local<External> External::New(Isolate* isolate, void* value)
{
    // Global templates receive callback data before a context is entered.
    auto* object = isolate->escargotVM()->createObjectWithNullPrototype();
    auto* metadata = new (Escargot::Memory::gcMalloc(sizeof(ExternalData))) ExternalData{
        kExternalMagic, value == nullptr ? Optional<void*>() : Optional<void*>(value)
    };
    object->setExtraData(metadata);
    Escargot::V8Operations::sealExternal(object);
    return isolate->makeLocal<External>(object);
}

void* External::Value() const
{
    void* data = escargotValue()->asObject()->extraData();
    return extraDataMagic(data) == kExternalMagic
        ? static_cast<ExternalData*>(data)->pointer.value_or(nullptr)
        : nullptr;
}

Promise::Promise(Escargot::PromiseObjectRef* value)
    : Object(value)
{
}

Data* Promise::clone() const
{
    return new Promise(escargotValue()->asPromiseObject());
}

Promise::PromiseState Promise::State() const
{
    switch (escargotValue()->asPromiseObject()->state()) {
    case Escargot::PromiseObjectRef::Pending:
        return kPending;
    case Escargot::PromiseObjectRef::FulFilled:
        return kFulfilled;
    case Escargot::PromiseObjectRef::Rejected:
        return kRejected;
    }
    return kPending;
}

Local<Value> Promise::Result() const
{
    return Isolate::GetCurrent()->wrapValue(
        escargotValue()->asPromiseObject()->promiseResult());
}

MaybeLocal<Promise> Promise::Then(Local<Context> context,
                                  Local<Function> onFulfilled,
                                  Local<Function> onRejected)
{
    ApiCallScope callScope(context);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::PromiseObjectRef* promise,
           Escargot::ValueRef* fulfilled, Escargot::ValueRef* rejected)
            -> Escargot::ValueRef* {
            return rejected->isUndefined()
                ? promise->then(state, fulfilled)
                : promise->then(state, fulfilled, rejected);
        },
        escargotValue()->asPromiseObject(),
        onFulfilled.IsEmpty() ? Escargot::ValueRef::createUndefined()
                              : onFulfilled->escargotValue(),
        onRejected.IsEmpty() ? Escargot::ValueRef::createUndefined()
                             : onRejected->escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->makeLocal<Promise>(result.result->asPromiseObject());
}

Promise::Resolver::Resolver(Escargot::PromiseObjectRef* value)
    : Object(value)
{
}

Data* Promise::Resolver::clone() const
{
    return new Resolver(escargotValue()->asPromiseObject());
}

MaybeLocal<Promise::Resolver> Promise::Resolver::New(Local<Context> context)
{
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state) -> Escargot::ValueRef* {
            return Escargot::PromiseObjectRef::create(state);
        });
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->makeLocal<Resolver>(result.result->asPromiseObject());
}

bool Promise::HasHandler() const
{
    return Escargot::V8Operations::promiseHasHandler(escargotValue()->asPromiseObject());
}

void Promise::MarkAsHandled()
{
    Escargot::V8Operations::markPromiseAsHandled(escargotValue()->asPromiseObject());
}

MaybeLocal<Promise> Promise::Catch(Local<Context> context, Local<Function> handler)
{
    return Then(context, {}, handler);
}

Local<Promise> Promise::Resolver::GetPromise() const
{
    return Isolate::GetCurrent()->makeLocal<Promise>(escargotValue()->asPromiseObject());
}

Maybe<bool> Promise::Resolver::Resolve(Local<Context> context, Local<Value> value)
{
    Isolate* isolate = context->GetIsolate();
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto* promise = escargotValue()->asPromiseObject();
    if (promise->state() != Escargot::PromiseObjectRef::Pending) {
        return true;
    }
    Escargot::PersistentRefHolder<Escargot::ValueRef> getterException;
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::PromiseObjectRef* promise,
           Escargot::ValueRef* resolution,
           Escargot::PersistentRefHolder<Escargot::ValueRef>* exception) -> Escargot::ValueRef* {
#if defined(ESCARGOT_V8_COMPAT_COBALT)
            auto caught = promise->resolveWithCheckpoint(state, resolution, [](Escargot::ExecutionStateRef*) {
                auto* isolate = Isolate::GetCurrent();
                isolate->GetCurrentContext()->GetMicrotaskQueue()->PerformCheckpoint(isolate);
            });
#else
            auto caught = promise->resolve(state, resolution);
#endif
            if (caught.hasValue()) {
                exception->reset(caught.value());
            }
            return Escargot::ValueRef::create(true);
        },
        promise, value->escargotValue(), &getterException);
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    if (getterException.get()) {
        isolate->recordHandledException(getterException.get());
    }

    return true;
}

Maybe<bool> Promise::Resolver::Reject(Local<Context> context, Local<Value> value)
{
    Isolate* isolate = context->GetIsolate();
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    auto* promise = escargotValue()->asPromiseObject();
    if (promise->state() != Escargot::PromiseObjectRef::Pending) {
        return true;
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::PromiseObjectRef* promise,
           Escargot::ValueRef* reason) -> Escargot::ValueRef* {
#if defined(ESCARGOT_V8_COMPAT_COBALT)
            promise->rejectWithCheckpoint(state, reason, [](Escargot::ExecutionStateRef*) {
                auto* isolate = Isolate::GetCurrent();
                isolate->GetCurrentContext()->GetMicrotaskQueue()->PerformCheckpoint(isolate);
            });
#else
            promise->reject(state, reason);
#endif
            return Escargot::ValueRef::create(true);
        },
        promise, value->escargotValue());
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }

    return true;
}

Function::Function(Escargot::ValueRef* value)
    : Object(value->asObject())
{
}

Data* Function::clone() const { return new Function(escargotValue()); }

void Function::SetName(Local<String> name)
{
    auto* isolate = GetIsolate();
    auto context = isolate->GetCurrentContext();
    if (!context.IsEmpty() && !name.IsEmpty()) {
        if (DefineOwnProperty(context, String::NewFromUtf8Literal(isolate, "name"), name,
                              static_cast<PropertyAttribute>(ReadOnly | DontEnum))
                .FromMaybe(false)
            && Escargot::V8Operations::functionInfo(escargotValue()).script) {
            SetPrivate(context, Private::ForApi(isolate, String::NewFromUtf8Literal(isolate, "v8.Function.name")), name);
        }
    }
}

MaybeLocal<Function> Function::New(Local<Context> context, FunctionCallback callback, Local<Value> data,
                                   int length, ConstructorBehavior behavior, SideEffectType effects)
{
    if (!callback || length < 0 || context.IsEmpty())
        return {};
    auto* isolate = context->GetIsolate();
    auto shape = FunctionTemplate::New(isolate, callback, data, {}, length, behavior, effects);
    // One-shot functions must not retain their callback data in the realm's
    // persistent template cache.
    auto* function = shape->escargotFunctionTemplate()->instantiate(context->escargotContext(), false);
    return isolate->makeLocal<Function>(function->asFunctionObject());
}

MaybeLocal<Value> Function::Call(Local<Context> context, Local<Value> receiver,
                                 int argc, Local<Value> argv[])
{
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    Escargot::V8Activity activity(context->GetIsolate()->escargotVM(), Escargot::V8Activity::Kind::Execute);
    if (argc < 0 || (argc != 0 && argv == nullptr)) {
        return {};
    }
    std::vector<Escargot::ValueRef*> arguments;
    arguments.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        arguments.push_back(argv[i].IsEmpty()
                                ? Escargot::ValueRef::createUndefined()
                                : argv[i]->escargotValue());
    }
    auto result = executeWithCaller(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->call(state, receiver.IsEmpty() ? Escargot::ValueRef::createUndefined() : receiver->escargotValue(),
                                     arguments.size(), arguments.data());
    });
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result);
}

MaybeLocal<Object> Function::NewInstance(Local<Context> context, int argc, Local<Value> argv[]) const
{
    if (!IsConstructor()) {
        owner()->ThrowException(Exception::TypeError(String::NewFromUtf8Literal(owner(), "Value is not a constructor")));
        return {};
    }
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    Escargot::V8Activity activity(context->GetIsolate()->escargotVM(), Escargot::V8Activity::Kind::Execute);
    if (argc < 0 || (argc != 0 && argv == nullptr))
        return {};
    std::vector<Escargot::ValueRef*> arguments;
    arguments.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        arguments.push_back(argv[i].IsEmpty() ? Escargot::ValueRef::createUndefined()
                                              : argv[i]->escargotValue());
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* function, size_t argc, Escargot::ValueRef** argv) -> Escargot::ValueRef* { return function->construct(state, argc, argv); }, escargotValue(), arguments.size(), arguments.data());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result).As<Object>();
}

Template::Template(Escargot::TemplateRef* value)
    : m_template(value)
{
}

void Template::Set(Local<Name> name, Local<Data> value, PropertyAttribute attributes)
{
    if (name.IsEmpty() || value.IsEmpty())
        return;
    auto* key = name->escargotValue();
    if (value->IsValue()) {
        escargotTemplate()->set(key, value.As<Value>()->escargotValue(),
                                !(attributes & ReadOnly), !(attributes & DontEnum),
                                !(attributes & DontDelete));
        return;
    }
    if (!value->IsFunctionTemplate() && !value->IsObjectTemplate())
        return;
    if (value->IsFunctionTemplate() && key->isString()) {
        value.As<FunctionTemplate>()->escargotFunctionTemplate()->setInferredName(
            Escargot::AtomicStringRef::create(owner()->escargotVM(), key->asString()));
    }
    escargotTemplate()->set(key, value.As<Template>()->escargotTemplate(),
                            !(attributes & ReadOnly), !(attributes & DontEnum),
                            !(attributes & DontDelete));
}

void Template::SetAccessorProperty(Local<Name> name, Local<FunctionTemplate> getter,
                                   Local<FunctionTemplate> setter,
                                   PropertyAttribute attributes, AccessControl)
{
    escargotTemplate()->setAccessorProperty(
        name->escargotValue(),
        getter.IsEmpty() ? nullptr : getter->escargotFunctionTemplate(),
        setter.IsEmpty() ? nullptr : setter->escargotFunctionTemplate(),
        !(attributes & DontEnum), !(attributes & DontDelete));
}

template <typename T>
Local<Object> PropertyCallbackInfo<T>::HolderV2() const
{
    if (!m_holder.IsEmpty() && m_holder->escargotValue()->asObject()->isGlobalObject()) {
        auto context = m_holder->GetCreationContext();
        if (!context.IsEmpty())
            return context.ToLocalChecked()->Global();
    }
    return m_holder;
}

template class PropertyCallbackInfo<Value>;
template class PropertyCallbackInfo<Integer>;
template class PropertyCallbackInfo<Boolean>;
template class PropertyCallbackInfo<Array>;
template class PropertyCallbackInfo<void>;

PropertyDescriptor::PropertyDescriptor(Isolate* isolate,
                                       const Escargot::ObjectPropertyDescriptorRef& descriptor)
{
    if (descriptor.hasValue())
        m_data.m_value = isolate->wrapValue(descriptor.value());
    if (descriptor.hasGetter())
        m_data.m_get = isolate->wrapValue(descriptor.getter());
    if (descriptor.hasSetter())
        m_data.m_set = isolate->wrapValue(descriptor.setter());
    if (descriptor.hasWritable())
        m_data.m_writable = descriptor.isWritable();
    if (descriptor.hasEnumerable())
        m_data.m_enumerable = descriptor.isEnumerable();
    if (descriptor.hasConfigurable())
        m_data.m_configurable = descriptor.isConfigurable();
}

namespace {
template <typename T, typename Callback>
Escargot::OptionalRef<Escargot::ValueRef> invokePropertyCallback(
    Isolate* isolate, Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
    Escargot::ValueRef* receiver, Optional<Escargot::ValueRef*> data, ExceptionContext kind,
    Optional<Escargot::ValueRef*> key, Callback callback, bool write = false)
{
    HandleScope handles(isolate);
    auto context = isolate->makeLocal<Context>(isolate, state->context());
    ExecutionContextScope contextScope(isolate, context);
    CallbackStateScope callbackScope(state);
    PropertyCallbackInfo<T> info(isolate, isolate->wrapValue(self).As<Object>(),
                                 isolate->wrapValue(receiver->toObject(state)).As<Object>(),
                                 isolate->wrapValue(data.value_or(Escargot::ValueRef::createUndefined())), write && Escargot::V8Operations::shouldThrowOnError(state));
    ApiExceptionScope active(isolate, kind, self, key);
    callback(info);
    auto exception = isolate->takeException();
    if (exception.has_value())
        state->throwException(exception.value());
    return Escargot::OptionalRef<Escargot::ValueRef>(info.result().value_or(nullptr));
}

template <typename Key>
struct AccessorData : Escargot::ObjectRef::NativeDataAccessorPropertyData {
    using Getter = void (*)(Local<Key>, const PropertyCallbackInfo<Value>&);
    using Setter = void (*)(Local<Key>, Local<Value>, const PropertyCallbackInfo<void>&);

    Isolate* isolate;
    Escargot::ValueRef* name;
    Getter getter;
    Optional<Setter> setter;
    Optional<Escargot::ValueRef*> data;
    Optional<Escargot::FunctionTemplateRef*> receiverTemplate;
    bool lazy = false;

    // The base allocates atomic memory. Trace the callback name and data
    // as long as either the template or an instance retains this accessor.
    void* operator new(size_t size) { return Escargot::Memory::gcMalloc(size); }

    AccessorData(Isolate* isolate, Local<Key> name, Getter getter,
                 Setter setter, Local<Value> data, PropertyAttribute attributes)
        : NativeDataAccessorPropertyData(!(attributes & ReadOnly), !(attributes & DontEnum),
                                         !(attributes & DontDelete), read, setter ? write : nullptr)
        , isolate(isolate)
        , name(name->escargotValue())
        , getter(getter)
    {
        // V8 installs native accessors newest first, before ordinary keys.
        m_prependToTemplate = true;
        if (setter)
            this->setter = setter;
        if (!data.IsEmpty())
            this->data = data->escargotValue();
    }

    static Escargot::ValueRef* read(Escargot::ExecutionStateRef* state,
                                    Escargot::ObjectRef* self, Escargot::ValueRef* receiver,
                                    NativeDataAccessorPropertyData* raw)
    {
        auto* record = static_cast<AccessorData*>(raw);
        if (record->receiverTemplate)
            checkReceiver(state, record->receiverTemplate.value(), receiver);
        auto result = invokePropertyCallback<Value>(record->isolate, state, self, receiver, record->data, ExceptionContext::kAttributeGet, record->name, [&](const auto& info) {
            record->getter(record->isolate->wrapValue(record->name).template As<Key>(), info);
        });
        auto* value = result.hasValue() ? result.value() : Escargot::ValueRef::createUndefined();
        if (record->lazy)
            Escargot::V8Operations::cacheLazyProperty(state, self, record->name, record, value);
        return value;
    }

    static bool write(Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
                      Escargot::ValueRef* receiver, NativeDataAccessorPropertyData* raw,
                      Escargot::ValueRef* input)
    {
        auto* record = static_cast<AccessorData*>(raw);
        if (record->receiverTemplate)
            checkReceiver(state, record->receiverTemplate.value(), receiver);
        if (!record->setter)
            return false;
        invokePropertyCallback<void>(record->isolate, state, self, receiver, record->data, ExceptionContext::kAttributeSet, record->name, [&](const auto& info) { record->setter.value()(record->isolate->wrapValue(record->name).template As<Key>(),
                                                                                                                                                                                         record->isolate->wrapValue(input), info); }, true);
        return true;
    }
};

template <typename Key>
struct PropertyHandlerData {
    using Configuration = PropertyHandlerConfiguration<Key>;
    Isolate* isolate;
    Configuration configuration;
    Optional<Escargot::ValueRef*> data;

    PropertyHandlerData(Isolate* isolate, const Configuration& configuration)
        : isolate(isolate)
        , configuration(configuration)
    {
        if (!configuration.data.IsEmpty())
            data = configuration.data->escargotValue();
        // Locals belong to the caller's HandleScope; keep the native value in
        // this GC-scanned record, which is owned by the native template/objects.
        this->configuration.data = {};
    }

    static constexpr bool indexed = std::is_same<Key, uint32_t>::value;

    Key key(Escargot::ExecutionStateRef* state, Escargot::ValueRef* name)
    {
        if constexpr (std::is_same<Key, uint32_t>::value) {
            return name->toUint32(state);
        } else {
            return isolate->wrapValue(name->isSymbol() ? name : name->toString(state)).template As<Name>();
        }
    }

    template <typename T, typename Callback>
    Escargot::OptionalRef<Escargot::ValueRef> invoke(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, ExceptionContext kind, Optional<Escargot::ValueRef*> name, Callback callback, bool write = false)
    {
        return invokePropertyCallback<T>(isolate, state, self, receiver, data, kind, name, callback, write);
    }

    template <typename LegacyResult, typename CurrentResult = LegacyResult, typename Slot, typename Call>
    Escargot::OptionalRef<Escargot::ValueRef> intercept(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, ExceptionContext kind, Escargot::ValueRef* name,
        const Slot& slot, Call call, bool write = false)
    {
        if (auto callback = slot.current.unwrap()) {
            Intercepted handled = Intercepted::kNo;
            auto result = invoke<CurrentResult>(state, self, receiver, kind, name, [&](const auto& info) { handled = call(callback, info); }, write);
            if (handled == Intercepted::kNo)
                return {};
            if (result.hasValue())
                return result;
            if constexpr (std::is_void<CurrentResult>::value || std::is_same<CurrentResult, Boolean>::value)
                return Escargot::ValueRef::create(true);
            return Escargot::ValueRef::createUndefined();
        }
        auto result = invoke<LegacyResult>(state, self, receiver, kind, name, [&](const auto& info) { call(slot.legacy.unwrap(), info); }, write);
        // Legacy setters and definers use any returned value, including
        // false and undefined, to signal success.
        if constexpr (std::is_void<CurrentResult>::value) {
            if (result.hasValue())
                return Escargot::ValueRef::create(true);
        }
        return result;
    }

    static Escargot::OptionalRef<Escargot::ValueRef> getter(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, void* data, Escargot::ValueRef* name)
    {
        auto* handler = static_cast<PropertyHandlerData*>(data);
        return handler->template intercept<Value>(state, self, receiver, indexed ? ExceptionContext::kIndexedGetter : ExceptionContext::kNamedGetter, name, handler->configuration.getter, [&](auto callback, const auto& info) {
            return callback(handler->key(state, name), info);
        });
    }
    static Escargot::OptionalRef<Escargot::ValueRef> setter(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, void* data, Escargot::ValueRef* name, Escargot::ValueRef* value)
    {
        auto* handler = static_cast<PropertyHandlerData*>(data);
        return handler->template intercept<Value, void>(state, self, receiver, indexed ? ExceptionContext::kIndexedSetter : ExceptionContext::kNamedSetter, name, handler->configuration.setter, [&](auto callback, const auto& info) { return callback(handler->key(state, name), handler->isolate->wrapValue(value), info); }, true);
    }
    static Escargot::ObjectTemplatePropertyAttribute query(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, void* data, Escargot::ValueRef* name)
    {
        auto* handler = static_cast<PropertyHandlerData*>(data);
        auto result = handler->template intercept<Integer>(state, self, receiver, indexed ? ExceptionContext::kIndexedQuery : ExceptionContext::kNamedQuery, name, handler->configuration.query, [&](auto callback, const auto& info) {
            return callback(handler->key(state, name), info);
        });
        using Attribute = Escargot::ObjectTemplatePropertyAttribute;
        if (!result.hasValue())
            return Attribute::PropertyAttributeNotExist;
        int flags = result.value()->toInt32(state);
        auto attributes = Attribute::PropertyAttributeExist;
        if (!(flags & ReadOnly))
            attributes = attributes | Attribute::PropertyAttributeWritable;
        if (!(flags & DontEnum))
            attributes = attributes | Attribute::PropertyAttributeEnumerable;
        if (!(flags & DontDelete))
            attributes = attributes | Attribute::PropertyAttributeConfigurable;
        return attributes;
    }
    static Escargot::OptionalRef<Escargot::ValueRef> deleter(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, void* data, Escargot::ValueRef* name)
    {
        auto* handler = static_cast<PropertyHandlerData*>(data);
        return handler->template intercept<Boolean>(state, self, receiver, indexed ? ExceptionContext::kIndexedDeleter : ExceptionContext::kNamedDeleter, name, handler->configuration.deleter, [&](auto callback, const auto& info) { return callback(handler->key(state, name), info); }, true);
    }
    static Escargot::ValueVectorRef* enumerator(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, void* data)
    {
        auto* handler = static_cast<PropertyHandlerData*>(data);
        auto result = handler->template invoke<Array>(state, self, receiver, ExceptionContext::kNamedEnumerator, {}, [&](const auto& info) {
            handler->configuration.enumerator(info);
        });
        auto* keys = Escargot::ValueVectorRef::create();
        if (result.hasValue() && result.value()->isArrayObject()) {
            auto* array = result.value()->asArrayObject();
            for (uint32_t i = 0; i < array->length(state); ++i) {
                keys->pushBack(array->get(state, Escargot::ValueRef::create(i)));
            }
        }
        return keys;
    }
    static Escargot::OptionalRef<Escargot::ValueRef> definer(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, void* data, Escargot::ValueRef* name,
        const Escargot::ObjectPropertyDescriptorRef& descriptor)
    {
        auto* handler = static_cast<PropertyHandlerData*>(data);
        return handler->template intercept<Value, void>(state, self, receiver, indexed ? ExceptionContext::kIndexedDefiner : ExceptionContext::kNamedDefiner, name, handler->configuration.definer, [&](auto callback, const auto& info) {
            PropertyDescriptor desc(handler->isolate, descriptor);
            return callback(handler->key(state, name), desc, info); }, true);
    }
    static Escargot::OptionalRef<Escargot::ValueRef> descriptor(
        Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self,
        Escargot::ValueRef* receiver, void* data, Escargot::ValueRef* name)
    {
        auto* handler = static_cast<PropertyHandlerData*>(data);
        return handler->template intercept<Value>(state, self, receiver, indexed ? ExceptionContext::kIndexedDescriptor : ExceptionContext::kNamedDescriptor, name, handler->configuration.descriptor, [&](auto callback, const auto& info) {
            return callback(handler->key(state, name), info);
        });
    }
    Escargot::ObjectTemplatePropertyHandlerConfiguration nativeConfiguration()
    {
        const auto& c = configuration;
        Escargot::ObjectTemplatePropertyHandlerConfiguration result(
            c.getter ? getter : nullptr, c.setter ? setter : nullptr,
            c.query ? query : nullptr, c.deleter ? deleter : nullptr,
            c.enumerator ? enumerator : nullptr, c.definer ? definer : nullptr,
            c.descriptor ? descriptor : nullptr, this);
        result.nonMasking = (static_cast<int>(c.flags) & static_cast<int>(PropertyHandlerFlags::kNonMasking)) != 0;
        result.onlyInterceptStrings = (static_cast<int>(c.flags) & static_cast<int>(PropertyHandlerFlags::kOnlyInterceptStrings)) != 0;
        return result;
    }
};
} // namespace

void ObjectTemplate::SetAccessor(Local<String> name, AccessorGetterCallback getter,
                                 AccessorSetterCallback setter, Local<Value> data,
                                 AccessControl, PropertyAttribute attributes, Local<AccessorSignature> signature, SideEffectType, SideEffectType)
{
    if (!getter || name.IsEmpty())
        return;
    auto* record = new AccessorData<String>(Isolate::GetCurrent(), name, getter, setter, data, setter ? attributes : static_cast<PropertyAttribute>(attributes | ReadOnly));
    if (!signature.IsEmpty() && signature->receiver())
        record->receiverTemplate = signature->receiver();
    escargotTemplate()->setNativeDataAccessorProperty(record->name, record, true);
}

void Template::SetNativeDataProperty(Local<Name> name, AccessorNameGetterCallback getter,
                                     AccessorNameSetterCallback setter, Local<Value> data,
                                     PropertyAttribute attributes, Local<AccessorSignature> signature, AccessControl, SideEffectType, SideEffectType)
{
    if (!getter || name.IsEmpty())
        return;
    auto* record = new AccessorData<Name>(owner(), name, getter, setter, data, attributes);
    if (!signature.IsEmpty() && signature->receiver())
        record->receiverTemplate = signature->receiver();
    // A configurable read-only property can still be defined explicitly.
    record->m_replaceOnWrite = !setter;
    escargotTemplate()->setNativeDataAccessorProperty(record->name, record);
}

void Template::SetNativeDataProperty(Local<String> name, AccessorGetterCallback getter,
                                     AccessorSetterCallback setter, Local<Value> data,
                                     PropertyAttribute attributes, Local<AccessorSignature> signature, AccessControl, SideEffectType, SideEffectType)
{
    if (!getter || name.IsEmpty())
        return;
    auto* record = new AccessorData<String>(owner(), name, getter, setter, data, attributes);
    if (!signature.IsEmpty() && signature->receiver())
        record->receiverTemplate = signature->receiver();
    // A configurable read-only property can still be defined explicitly.
    record->m_replaceOnWrite = !setter;
    escargotTemplate()->setNativeDataAccessorProperty(record->name, record);
}

void Template::SetLazyDataProperty(Local<Name> name, AccessorNameGetterCallback getter,
                                   Local<Value> data, PropertyAttribute attributes, SideEffectType, SideEffectType)
{
    if (!getter || name.IsEmpty())
        return;
    auto* record = new AccessorData<Name>(owner(), name, getter, nullptr, data, attributes);
    record->lazy = true;
    record->m_replaceOnWrite = true;
    escargotTemplate()->setNativeDataAccessorProperty(record->name, record);
}

void ObjectTemplate::SetAccessor(Local<Name> name, AccessorNameGetterCallback getter,
                                 AccessorNameSetterCallback setter, Local<Value> data,
                                 AccessControl, PropertyAttribute attributes, Local<AccessorSignature> signature, SideEffectType, SideEffectType)
{
    if (!getter || name.IsEmpty())
        return;
    if (!setter)
        attributes = static_cast<PropertyAttribute>(attributes | ReadOnly);
    auto* record = new AccessorData<Name>(owner(), name, getter, setter, data, attributes);
    if (!signature.IsEmpty() && signature->receiver())
        record->receiverTemplate = signature->receiver();
    escargotTemplate()->setNativeDataAccessorProperty(record->name, record, true);
}

namespace {
enum class AccessorKind { Accessor,
                          Native,
                          Lazy };

Maybe<bool> installAccessor(Object* target, Local<Context> context, Local<Name> name, AccessorNameGetterCallback getter,
                            AccessorNameSetterCallback setter, Local<Value> data, PropertyAttribute attributes, AccessorKind kind)
{
    if (!getter || name.IsEmpty())
        return Just(false);
    if (kind == AccessorKind::Accessor && !setter)
        attributes = static_cast<PropertyAttribute>(attributes | ReadOnly);
    auto* record = new AccessorData<Name>(target->GetIsolate(), name, getter, setter, data, attributes);
    record->lazy = kind == AccessorKind::Lazy;
    record->m_replaceOnWrite = kind != AccessorKind::Accessor && !setter;
    record->m_replaceExisting = true;
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return target->escargotValue()->asObject()->defineNativeDataAccessorProperty(state, record->name, record, kind == AccessorKind::Accessor);
    });
}
} // namespace

Maybe<bool> Object::SetNativeDataProperty(Local<Context> context, Local<Name> name, AccessorNameGetterCallback getter,
                                          AccessorNameSetterCallback setter, Local<Value> data,
                                          PropertyAttribute attributes, SideEffectType, SideEffectType)
{
    return installAccessor(this, context, name, getter, setter, data, attributes, AccessorKind::Native);
}

Maybe<bool> Object::SetLazyDataProperty(Local<Context> context, Local<Name> name, AccessorNameGetterCallback getter,
                                        Local<Value> data, PropertyAttribute attributes, SideEffectType, SideEffectType)
{
    return installAccessor(this, context, name, getter, nullptr, data, attributes, AccessorKind::Lazy);
}

Maybe<bool> Object::SetAccessor(Local<Context> context, Local<Name> name, AccessorNameGetterCallback getter,
                                AccessorNameSetterCallback setter, MaybeLocal<Value> data, AccessControl,
                                PropertyAttribute attributes, SideEffectType, SideEffectType)
{
    return installAccessor(this, context, name, getter, setter, data.FromMaybe({}), attributes, AccessorKind::Accessor);
}

void Isolate::SetFailedAccessCheckCallbackFunction(FailedAccessCheckCallback callback)
{
    m_impl->failedAccess = callback ? Optional<FailedAccessCheckCallback>(callback) : std::nullopt;
}

void ObjectTemplate::SetAccessCheckCallback(AccessCheckCallback callback, Local<Value> data)
{
    SetAccessCheckCallbackAndHandler(callback, {}, {}, data);
}

void ObjectTemplate::SetAccessCheckCallbackAndHandler(AccessCheckCallback callback,
                                                      const NamedPropertyHandlerConfiguration& named,
                                                      const IndexedPropertyHandlerConfiguration& indexed,
                                                      Local<Value> data)
{
    if (!callback)
        return;
    struct AccessData {
        Isolate* isolate;
        AccessCheckCallback callback;
        Escargot::ValueRef* data;
        PropertyHandlerData<Local<Name>> named;
        PropertyHandlerData<uint32_t> indexed;
    };
    auto* record = new (Escargot::Memory::gcMalloc(sizeof(AccessData))) AccessData{
        owner(), callback, data.IsEmpty() ? Escargot::ValueRef::createUndefined() : data->escargotValue(), { owner(), named }, { owner(), indexed }
    };
    Escargot::V8Operations::setAccessCheck(escargotObjectTemplate(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* self, bool report, void* raw) {
        auto* record = static_cast<AccessData*>(raw);
        auto* isolate = record->isolate;
        HandleScope handles(isolate);
        auto context = isolate->makeLocal<Context>(isolate, state->context());
        ExecutionContextScope contextScope(isolate, context);
        CallbackStateScope callbackScope(state);
        auto object = isolate->wrapValue(self).As<Object>();
        auto payload = isolate->wrapValue(record->data);
        bool allowed = false;
        if (report) {
            if (auto failed = isolate->m_impl->failedAccess)
                failed.value()(object, ACCESS_HAS, payload);
        } else {
            allowed = record->callback(context, object, payload);
        }
        if (auto exception = isolate->takeException())
            state->throwException(exception.value());
        return allowed; }, record, record->named.nativeConfiguration(), record->indexed.nativeConfiguration());
}

void ObjectTemplate::SetHandler(const NamedPropertyHandlerConfiguration& configuration)
{
    using Handler = PropertyHandlerData<Local<Name>>;
    auto* handler = new (Escargot::Memory::gcMalloc(sizeof(Handler))) Handler(Isolate::GetCurrent(), configuration);
    Escargot::V8Operations::setInterceptor(escargotObjectTemplate(), handler->nativeConfiguration(), false);
}

void ObjectTemplate::SetHandler(const IndexedPropertyHandlerConfiguration& configuration)
{
    using Handler = PropertyHandlerData<uint32_t>;
    auto* handler = new (Escargot::Memory::gcMalloc(sizeof(Handler))) Handler(Isolate::GetCurrent(), configuration);
    Escargot::V8Operations::setInterceptor(escargotObjectTemplate(), handler->nativeConfiguration(), true);
}

ObjectTemplate::ObjectTemplate(Escargot::ObjectTemplateRef* value)
    : Template(value)
{
}

Data* ObjectTemplate::clone() const
{
    return new ObjectTemplate(escargotObjectTemplate());
}

Escargot::ObjectTemplateRef* ObjectTemplate::escargotObjectTemplate() const
{
    return static_cast<Escargot::ObjectTemplateRef*>(escargotTemplate());
}

Local<ObjectTemplate> ObjectTemplate::New(Isolate* isolate, Local<FunctionTemplate> constructor)
{
    if (!constructor.IsEmpty()) {
        auto shape = isolate->makeLocal<ObjectTemplate>(Escargot::V8Operations::newObjectTemplate(constructor->escargotFunctionTemplate()));
        shape->SetInternalFieldCount(0);
        return shape;
    }
    return isolate->makeLocal<ObjectTemplate>(Escargot::ObjectTemplateRef::create());
}

MaybeLocal<Object> ObjectTemplate::NewInstance(Local<Context> context)
{
    return context->GetIsolate()->wrapValue(
                                    escargotObjectTemplate()->instantiate(context->escargotContext()))
        .As<Object>();
}

void ObjectTemplate::SetCallAsFunctionHandler(FunctionCallback callback, Local<Value> data)
{
    if (!callback)
        return;
    Escargot::V8Operations::setObjectCallHandler(escargotObjectTemplate(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* receiver, size_t argc, Escargot::ValueRef** argv, bool construct, void* payload) {
            Escargot::OptionalRef<Escargot::ObjectRef> target;
            if (construct)
                target = receiver;
            return runFunctionCallback(state, receiver, argc, detail::CallbackArguments::Values(argv), target, static_cast<CallbackData*>(payload)); }, makeCallbackData(owner(), callback, data));
}

void ObjectTemplate::SetInternalFieldCount(int count)
{
    if (count < 0 || count > 64) {
        return;
    }
    auto constructor = escargotObjectTemplate()->constructor();
    auto* metadata = new (Escargot::Memory::gcMalloc(sizeof(TemplateFieldsData))) TemplateFieldsData{
        kTemplateFieldsMagic, count,
        constructor.hasValue() ? Optional<Escargot::FunctionTemplateRef*>(constructor.value()) : Optional<Escargot::FunctionTemplateRef*>()
    };
    escargotObjectTemplate()->setInstanceExtraData(metadata);
}

int ObjectTemplate::InternalFieldCount() const
{
    if (extraDataMagic(escargotObjectTemplate()->instanceExtraData()) == kTemplateFieldsMagic) {
        auto* data = static_cast<TemplateFieldsData*>(escargotObjectTemplate()->instanceExtraData());
        return data->count;
    }
    return 0;
}

Local<Signature> Signature::New(Isolate* isolate, Local<FunctionTemplate> receiver)
{
    return isolate->makeLocal<Signature>(receiver.IsEmpty() ? nullptr : receiver->escargotFunctionTemplate());
}

FunctionTemplate::FunctionTemplate(Escargot::FunctionTemplateRef* value)
    : Template(value)
{
}

Data* FunctionTemplate::clone() const
{
    return new FunctionTemplate(escargotFunctionTemplate());
}

Escargot::FunctionTemplateRef* FunctionTemplate::escargotFunctionTemplate() const
{
    return static_cast<Escargot::FunctionTemplateRef*>(escargotTemplate());
}

Local<FunctionTemplate> FunctionTemplate::New(Isolate* isolate,
                                              FunctionCallback callback,
                                              Local<Value> data,
                                              Local<Signature> signature,
                                              int length, ConstructorBehavior behavior, SideEffectType,
                                              const CFunction* fast, uint16_t instanceType, uint16_t firstReceiverType, uint16_t lastReceiverType)
{
    // The interpreter uses the ordinary callback and its Signature. V8
    // reserves these numeric hints for optimizing that receiver check.
    constexpr uint16_t lastApiObjectType = 1000;
    if (fast && behavior != ConstructorBehavior::kThrow) {
        detail::Failure::api("FunctionTemplate::New", "Fast API calls are not supported for constructor functions");
        return {};
    }
    if (instanceType > lastApiObjectType) {
        detail::Failure::api("FunctionTemplate::New", "instance_type is outside the range of valid JSApiObject types");
        return {};
    }
    if (firstReceiverType > lastReceiverType || lastReceiverType > lastApiObjectType) {
        detail::Failure::api("FunctionTemplate::New", "allowed receiver instance type range is outside the range of valid JSApiObject types");
        return {};
    }
    if (length < 0) {
        detail::Failure::fatal(__FILE__, __LINE__, "Invalid function template length");
    }
    auto* reference = Escargot::FunctionTemplateRef::create(
        Escargot::AtomicStringRef::emptyAtomicString(), static_cast<size_t>(length), true, behavior == ConstructorBehavior::kAllow,
        runFunctionTemplateCallback);
    auto* callbackData = makeCallbackData(isolate, callback, data);
    if (!signature.IsEmpty()) {
        callbackData->receiver = signature->receiver();
    }
    callbackData->functionTemplate = reference;
    reference->setInstanceExtraData(callbackData);
    Escargot::V8Operations::setFrameCallback(reference, [](Escargot::ExecutionStateRef* state, Escargot::ValueRef* receiver, size_t argc, void* data) {
        return runFunctionCallback(state, receiver, argc, {}, {}, static_cast<CallbackData*>(data));
    });
    return isolate->makeLocal<FunctionTemplate>(reference);
}

Local<FunctionTemplate> FunctionTemplate::NewWithCFunctionOverloads(Isolate* isolate, FunctionCallback callback,
                                                                    Local<Value> data, Local<Signature> signature, int length,
                                                                    ConstructorBehavior behavior, SideEffectType effects,
                                                                    const MemorySpan<const CFunction>& overloads)
{
    for (size_t i = 0; i < overloads.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (overloads[i].ArgumentCount() == overloads[j].ArgumentCount())
                detail::Failure::fatal(__FILE__, __LINE__, "Fast API overloads must have different argument counts");
        }
    }
    if (!overloads.empty() && behavior != ConstructorBehavior::kThrow) {
        detail::Failure::api("FunctionTemplate::NewWithCFunctionOverloads", "Fast API calls are not supported for constructor functions");
        return {};
    }
    return New(isolate, callback, data, signature, length, behavior, effects);
}

Local<FunctionTemplate> FunctionTemplate::NewWithCache(Isolate* isolate, FunctionCallback callback,
                                                       Local<Private> cacheProperty, Local<Value> data,
                                                       Local<Signature> signature, int length, SideEffectType effects)
{
    if (cacheProperty.IsEmpty() || cacheProperty->owner() != isolate)
        return {};
    auto result = New(isolate, callback, data, signature, length, ConstructorBehavior::kAllow, effects);
    Escargot::V8Operations::setGetterCache(result->escargotFunctionTemplate(), cacheProperty->m_key.get(),
                                           [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* receiver, Escargot::SymbolRef* name) -> Escargot::OptionalRef<Escargot::ValueRef> {
                                               auto slots = Isolate::GetCurrent()->privateProperties(state, receiver, false);
                                               if (!slots.hasValue() || !slots.value()->has(state, name))
                                                   return {};
                                               return slots.value()->get(state, name);
                                           });
    return result;
}

void FunctionTemplate::SetAcceptAnyReceiver(bool value)
{
    auto* record = static_cast<CallbackData*>(escargotFunctionTemplate()->instanceExtraData());
    record->acceptAnyReceiver = value;
}

void FunctionTemplate::SetCallHandler(FunctionCallback callback, Local<Value> data, SideEffectType, const MemorySpan<const CFunction>&)
{
    auto* record = static_cast<CallbackData*>(escargotFunctionTemplate()->instanceExtraData());
    record->callback = callback ? Optional<FunctionCallback>(callback) : std::nullopt;
    record->data = data.IsEmpty() ? Escargot::ValueRef::createUndefined() : data->escargotValue();
}

MaybeLocal<Function> FunctionTemplate::GetFunction(Local<Context> context)
{
    auto* reference = escargotFunctionTemplate()->instantiate(context->escargotContext());
    return context->GetIsolate()->makeLocal<Function>(reference->asFunctionObject());
}

Local<ObjectTemplate> FunctionTemplate::InstanceTemplate()
{
    Isolate* isolate = Isolate::GetCurrent();
    return isolate->makeLocal<ObjectTemplate>(ensureInstanceTemplate(escargotFunctionTemplate()));
}

Local<ObjectTemplate> FunctionTemplate::PrototypeTemplate()
{
    Isolate* isolate = Isolate::GetCurrent();
    return isolate->makeLocal<ObjectTemplate>(escargotFunctionTemplate()->prototypeTemplate());
}

void FunctionTemplate::SetClassName(Local<String> name)
{
    auto* record = static_cast<CallbackData*>(escargotFunctionTemplate()->instanceExtraData());
    record->className = name->escargotValue()->asString();
    escargotFunctionTemplate()->setName(
        Escargot::AtomicStringRef::create(Isolate::GetCurrent()->escargotVM(),
                                          name->escargotValue()->asString()));
}

void FunctionTemplate::SetInterfaceName(Local<String> name)
{
    auto* record = static_cast<CallbackData*>(escargotFunctionTemplate()->instanceExtraData());
    record->interfaceName = name->escargotValue()->asString();
}

void FunctionTemplate::SetExceptionContext(ExceptionContext context)
{
    auto* record = static_cast<CallbackData*>(escargotFunctionTemplate()->instanceExtraData());
    record->exceptionContext = context;
}

void FunctionTemplate::Inherit(Local<FunctionTemplate> parent)
{
    escargotFunctionTemplate()->inherit(parent->escargotFunctionTemplate());
}

void FunctionTemplate::SetPrototypeProviderTemplate(Local<FunctionTemplate> provider)
{
    if (!provider.IsEmpty() && provider->owner() == owner()) {
        Escargot::V8Operations::setPrototypeProvider(escargotFunctionTemplate(), provider->escargotFunctionTemplate());
    }
}

void FunctionTemplate::SetLength(int length)
{
    if (length >= 0) {
        escargotFunctionTemplate()->setLength(static_cast<size_t>(length));
    }
}

void FunctionTemplate::RemovePrototype()
{
    escargotFunctionTemplate()->removePrototype();
}

void FunctionTemplate::ReadOnlyPrototype()
{
    escargotFunctionTemplate()->readOnlyPrototype();
}

void Template::SetIntrinsicDataProperty(Local<Name> name, Intrinsic intrinsic,
                                        PropertyAttribute attributes)
{
    if (name.IsEmpty())
        return;
    auto* key = name->escargotValue();
    if (IsFunctionTemplate() && intrinsic == kErrorPrototype && key->isString()
        && key->asString()->toStdUTF8String() == "prototype") {
        static_cast<FunctionTemplate*>(this)->escargotFunctionTemplate()->useIntrinsicErrorPrototype();
        return;
    }
    using Native = Escargot::V8Operations::Intrinsic;
    static constexpr Native intrinsics[] = {
        Native::ArrayProto_entries,
        Native::ArrayProto_forEach,
        Native::ArrayProto_keys,
        Native::ArrayProto_values,
        Native::ArrayPrototype,
        Native::AsyncIteratorPrototype,
        Native::ErrorPrototype,
        Native::IteratorPrototype,
        Native::MapIteratorPrototype,
        Native::ObjProto_valueOf,
        Native::SetIteratorPrototype
    };
    if (static_cast<size_t>(intrinsic) >= std::size(intrinsics))
        return;
    auto* entry = Escargot::V8Operations::intrinsicTemplate(intrinsics[intrinsic]);
    escargotTemplate()->set(key, entry, !(attributes & ReadOnly), !(attributes & DontEnum),
                            !(attributes & DontDelete));
}

void Template::SetPrivate(Local<Private> key, Local<Data> value, PropertyAttribute)
{
    if (key.IsEmpty() || value.IsEmpty() || key->owner() != owner() || value->owner() != owner())
        return;
    Escargot::OptionalRef<Escargot::ValueRef> plain;
    Escargot::OptionalRef<Escargot::TemplateRef> nested;
    if (value->IsValue())
        plain = value.As<Value>()->escargotValue();
    else if (value->IsFunctionTemplate() || value->IsObjectTemplate())
        nested = value.As<Template>()->escargotTemplate();
    else
        return;
    Escargot::V8Operations::setPrivate(escargotTemplate(), key->m_key.get(), plain, nested,
                                       [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* target,
                                          Escargot::SymbolRef* name, Escargot::ValueRef* property) {
                                           auto slots = Isolate::GetCurrent()->privateProperties(state, target, true);
                                           if (slots.hasValue())
                                               slots.value()->set(state, name, property);
                                       });
}

bool FunctionTemplate::IsLeafTemplateForApiObject(Local<Value> value) const
{
    return !value.IsEmpty() && apiObjectConstructor(value->escargotValue()) == escargotFunctionTemplate();
}

bool FunctionTemplate::HasInstance(Local<Value> value)
{
    return !value.IsEmpty() && hasInstance(escargotFunctionTemplate(), value->escargotValue());
}

Isolate::Isolate() = default;
Isolate::~Isolate() = default;

void V8::SetIsCrossOriginIsolated()
{
    g_sharedArrayBufferEnabled = true;
}

void V8::SetEntropySource(EntropySource source)
{
    g_entropySource.store(internal::Optional<EntropySource>(source));
}

static uint64_t isolateSeed()
{
    if (auto source = g_entropySource.load().unwrap()) {
        uint64_t seed = 0;
        if (source(reinterpret_cast<unsigned char*>(&seed), sizeof(seed)))
            return seed;
    }
    std::random_device source;
    return (static_cast<uint64_t>(source()) << 32) | source();
}

uint64_t Isolate::GetHashSeed()
{
    return m_impl->hashSeed;
}

void Isolate::initializeVM(Optional<Escargot::VMInstanceRef*> vm)
{
    m_impl.reset(new Impl(vm.has_value()));
    if (vm.has_value()) {
        m_impl->vm.reset(vm.value());
    } else {
        m_impl->vm = Escargot::VMInstanceRef::create();
    }
    m_impl->defaultQueue.reset(new MicrotaskQueue(this, MicrotasksPolicy::kAuto, true));
    Escargot::V8Operations::installInterruptHandler(escargotVM(), Impl::deliverInterrupts, this);
    m_impl->hashSeed = g_hashSeed.load();
    if (!m_impl->hashSeed)
        m_impl->hashSeed = isolateSeed();
    if (!m_impl->borrowedVM) {
        int seed = g_randomSeed.load();
        Escargot::V8Operations::setRandomSeed(escargotVM(), seed ? static_cast<uint64_t>(seed) : isolateSeed(), seed != 0);
        Escargot::V8Operations::setAsyncWaitCompletion(escargotVM(), Impl::asyncWaitCompletion);
    }
    Escargot::V8Operations::setSourcePolicy(escargotVM(), &Isolate::checkGeneratedSource);
#if defined(ENABLE_WASM)
    Escargot::V8Operations::setWasmHooks(escargotVM(), &Isolate::checkWasmCodeGeneration, m_impl->wasmSources);
#endif
    Escargot::V8Operations::setHostHooks(escargotVM(), [](Escargot::ExecutionStateRef* state) -> Escargot::OptionalRef<Escargot::ContextRef> {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate || state->context()->vmInstance() != isolate->escargotVM())
            return {};
        HandleScope handles(isolate);
        CallbackStateScope callbackState(state);
        auto context = isolate->makeLocal<Context>(isolate, state->context());
        ExecutionContextScope entered(isolate, context);
        auto callback = isolate->m_impl->createShadowRealm;
        auto realm = callback ? callback.value()(context).FromMaybe({}) : Context::New(isolate);
        if (auto exception = isolate->takeException())
            state->throwException(exception.value());
        if (realm.IsEmpty() || realm->GetIsolate() != isolate)
            return {};
        return realm->escargotContext(); }, [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object) {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate || state->context()->vmInstance() != isolate->escargotVM() || !isolate->m_impl->wrapperError)
            return false;
        HandleScope handles(isolate);
        CallbackStateScope callbackState(state);
        auto wrapper = isolate->wrapValue(object).As<Object>();
        if (!wrapper->IsApiWrapper())
            return false;
        auto context = isolate->makeLocal<Context>(isolate, state->context());
        ExecutionContextScope entered(isolate, context);
        bool result = isolate->m_impl->wrapperError.value()(isolate, wrapper);
        if (auto exception = isolate->takeException())
            state->throwException(exception.value());
        return result; }, []() -> std::function<void()> {
        if (!g_v8Platform)
            return {};
        auto* observer = g_v8Platform.value()->GetHighAllocationThroughputObserver();
        if (!observer)
            return {};
        // V8 leaves the normal allocation section for the high-throughput
        // operation and re-enters it on scope exit, including exceptions.
        observer->LeaveSection();
        return [observer] { observer->EnterSection(); }; });
    Escargot::V8Operations::setStackFormatter(escargotVM(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object, Escargot::ObjectRef* constructor, const Escargot::GCManagedVector<Escargot::V8Operations::CallSite>& sites, bool nested) -> Escargot::ValueRef* {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate)
            return Escargot::ValueRef::createUndefined();
        HandleScope handles(isolate);
        CallbackStateScope callbackState(state);
        auto context = isolate->makeLocal<Context>(isolate, state->context());
        ExecutionContextScope entered(isolate, context);
        Local<Value> result;
        bool ok = detail::formatStack(state, context, isolate->wrapValue(object).As<Object>(), isolate->wrapValue(constructor).As<Object>(),
                                      sites, isolate->m_impl->prepareStackTrace, nested)
                      .ToLocal(&result);
        if (auto exception = isolate->takeException())
            state->throwException(exception.value());
        return ok ? result->escargotValue() : Escargot::ValueRef::createUndefined();
    });
    Escargot::Memory::addGCMarkingListener(m_impl.get());
    Escargot::Memory::addGCEventListener(Escargot::Memory::MARK_START, Impl::markStart, m_impl.get());
    Escargot::Memory::addGCEventListener(Escargot::Memory::MARK_END, Impl::collectionFinished, m_impl.get());
    Escargot::Memory::addGCEventListener(Escargot::Memory::RECLAIM_START, Impl::reclaimStart, m_impl.get());
    Escargot::Memory::addGCEventListener(Escargot::Memory::RECLAIM_END, Impl::reclaimEnd, m_impl.get());
    if (detail::RuntimeStats::enabled())
        runtimeStats();
}

void Isolate::Deinitialize()
{
    if (!m_impl)
        return;
    if (IsInUse() || ownerThread() != std::this_thread::get_id()) {
        detail::Failure::api("v8::Isolate::Deinitialize()", "Deinitializing the isolate that is entered by a thread");
        return;
    }
    if (m_impl->stats) {
        Escargot::V8Operations::setActivityListener(escargotVM(), nullptr, nullptr);
        DumpAndResetStats();
    }
#if defined(ENABLE_WASM)
    for (auto& entry : m_impl->wasmStreams) {
        if (auto stream = entry->stream.lock())
            stream->Abort({});
    }
    m_impl->wasmStreams.clear();
#endif
    // Join the profiling timer before disconnecting the VM interrupt hook.
    m_impl->cpuProfiles.reset();
    m_impl->codeListeners.reset();
    m_impl->taskTarget.reset();
    if (!m_impl->borrowedVM && escargotVM()->hasPendingJobFromAnotherThread())
        Escargot::V8Operations::cancelAsyncWaiters(escargotVM());
    m_impl->limitCallbacks.clear();
    m_impl->trackHeapObjects = false;
    m_impl->restoreThreshold = 0;
    m_impl->measurements.clear();
    Escargot::V8Operations::removeInterruptHandler(escargotVM());
    if (m_impl->promiseHooksRegistered)
        escargotVM()->unregisterPromiseHook();
    if (m_impl->promiseRejection)
        escargotVM()->unregisterPromiseRejectCallback();
    if (g_v8Platform.has_value())
        platform::NotifyIsolateShutdown(g_v8Platform.value(), this);
    if (m_impl->embedderHeapTracer) {
        Impl::markEnd(m_impl.get());
        m_impl->embedderHeapTracer.value()->isolate_ = nullptr;
        m_impl->embedderHeapTracer.reset();
    }
    if (m_impl->cppHeap) {
        m_impl->cppHeap.value()->m_isolate.reset();
        m_impl->cppHeap.reset();
        if (m_impl->ownedCppHeap && m_impl->releaseCppHeap)
            m_impl->releaseCppHeap.value()(std::move(m_impl->ownedCppHeap));
        else
            m_impl->ownedCppHeap.reset();
    }
    Escargot::Memory::removeGCMarkingListener(m_impl.get());
    Escargot::Memory::removeGCEventListener(Escargot::Memory::MARK_START, Impl::markStart, m_impl.get());
    Escargot::Memory::removeGCEventListener(Escargot::Memory::MARK_END, Impl::collectionFinished, m_impl.get());
    Escargot::Memory::removeGCEventListener(Escargot::Memory::RECLAIM_START, Impl::reclaimStart, m_impl.get());
    Escargot::Memory::removeGCEventListener(Escargot::Memory::RECLAIM_END, Impl::reclaimEnd, m_impl.get());
    // Conservative stack roots can keep wrappers alive past the last explicit
    // collection. Their native finalizers must run while this isolate still
    // exists, rather than during an unrelated isolate's later collection.
    Escargot::Memory::disableGC();
    while (!m_impl->tracedGlobals.empty()) {
        m_impl->tracedGlobals.back()->dispose();
    }
    Escargot::Memory::enableGC();
    m_impl->wrappers.clear();
    drainWeakSecondPasses();
    m_impl->heapProfiler.reset();
    m_impl->metrics.dispose();
    m_impl->messageListeners.clear();
    m_impl->exceptionInfo = {};
    m_impl->handles.clear();
    m_impl->localDepths = {};
    m_impl->trimLocalValues();
    m_impl->enteredContexts.clear();
    while (!m_impl->customQueues.empty())
        m_impl->customQueues.back()->detach();
    m_impl->defaultQueue->detach();
    m_impl->contextSettings.clear();
    m_impl->extensionTemplates.clear();
    m_impl->apiSymbols.clear();
    m_impl->privateSymbols.clear();
    m_impl->privateData.reset(nullptr);
    m_impl->exception.reset(nullptr);
    while (!m_impl->externalStrings.empty()) {
        auto it = m_impl->externalStrings.begin();
        auto* string = it->first;
        auto* entry = it->second;
        if (m_impl->borrowedVM) {
            // A borrowed VM can still hold the string after isolate teardown.
            // Leave disposal to the string's GC finalizer.
            m_impl->externalStrings.erase(it);
            entry->owner.reset();
            entry->resource->Unaccount(this);
        } else {
            Escargot::Memory::gcUnregisterFinalizer(static_cast<void*>(string), finalizeExternalString, entry);
            finalizeExternalString(string, entry);
        }
    }
    // A Persistent with non-resetting traits leaves the slot owned by the
    // isolate. Its C++ wrapper may already be gone. Cancel GC callbacks before
    // releasing the remaining slots without touching the original wrappers.
    Escargot::Memory::disableGC();
    for (auto& item : m_impl->finalizers)
        item.invoke(item.data, true);
    m_impl->finalizers.clear();
    for (auto& item : m_impl->weakHandles)
        item.second(item.first);
    m_impl->weakHandles.clear();
    while (!m_impl->globals.empty()) {
        auto handle = m_impl->globals.back();
        m_impl->globals.pop_back();
        delete handle.unwrap();
    }
    Escargot::Memory::enableGC();
    if (m_impl->stackTraceLimit)
        Escargot::V8Operations::preserveErrorStack(m_impl->vm.get(), false);
    m_impl->vm.reset(nullptr);
    if (g_currentIsolate == this) {
        Escargot::V8Operations::applyStackLimit(g_nativeStackLimit, 0);
        g_currentIsolate.reset();
    }
    m_impl.reset();
}

Isolate* Isolate::Allocate()
{
    return Allocate(IsolateGroup::GetDefault());
}

Isolate* Isolate::Allocate(const IsolateGroup& group)
{
    if (group != IsolateGroup::GetDefault())
        detail::Failure::fatal(__FILE__, __LINE__, "Cannot allocate an isolate in an empty group");
    return new Isolate();
}

Isolate* Isolate::New(const CreateParams& params)
{
    return New(IsolateGroup::GetDefault(), params);
}

Isolate* Isolate::New(const IsolateGroup& group, const CreateParams& params)
{
    auto* isolate = Allocate(group);
    Initialize(isolate, params);
    return isolate;
}

void Isolate::Initialize(Isolate* isolate, const CreateParams& params)
{
    if (isolate->m_impl)
        detail::Failure::fatal(__FILE__, __LINE__, "Isolate already initialized");
    isolate->initializeVM({});
    if (auto callback = params.code_event_handler.unwrap())
        isolate->SetJitCodeEventHandler(kJitCodeEventDefault, callback);
    isolate->SetFatalErrorHandler(params.fatal_error_callback.unwrap());
    isolate->SetOOMErrorHandler(params.oom_error_callback.unwrap());
    isolate->SetAllowAtomicsWait(params.allow_atomics_wait);
    if (auto callback = params.counter_lookup_callback.unwrap())
        isolate->SetCounterFunction(callback);
    if (auto callback = params.create_histogram_callback.unwrap())
        isolate->SetCreateHistogramFunction(callback);
    if (auto callback = params.add_histogram_sample_callback.unwrap())
        isolate->SetAddHistogramSampleFunction(callback);
    isolate->SetStackLimit(reinterpret_cast<uintptr_t>(params.constraints.stack_limit()));
    isolate->configureHeapBudget(params.constraints);
    if (isolate->m_impl->runtime.optimizeForSize()) {
        auto* vm = isolate->escargotVM();
        vm->setConfig(vm->config() | static_cast<size_t>(Escargot::VMInstanceRef::ConfigFlag::OptimizeForSize));
    }
    if (auto* heap = params.cpp_heap.unwrap()) {
        isolate->AttachCppHeap(heap);
        if (isolate->GetCppHeap() == heap)
            isolate->m_impl->ownedCppHeap.reset(heap);
    }
    if (params.array_buffer_allocator_shared) {
        isolate->m_impl->arrayBufferAllocator = params.array_buffer_allocator_shared;
    } else if (auto* allocator = params.array_buffer_allocator.unwrap()) {
        isolate->m_impl->arrayBufferAllocator = std::shared_ptr<ArrayBuffer::Allocator>(
            allocator, [](ArrayBuffer::Allocator*) {});
    } else {
        isolate->m_impl->arrayBufferAllocator.reset(ArrayBuffer::Allocator::NewDefaultAllocator());
    }
}

Isolate* Isolate::NewFromEscargot(Escargot::VMInstanceRef* vm)
{
    // The hosting API already initialized this thread and owns its VM. The
    // adapter retains it without taking over process/thread initialization.
    auto* isolate = Allocate();
    isolate->initializeVM(vm);
    isolate->m_impl->arrayBufferAllocator.reset(ArrayBuffer::Allocator::NewDefaultAllocator());
    return isolate;
}

std::shared_ptr<ArrayBuffer::Allocator> Isolate::arrayBufferAllocator() const
{
    return m_impl->arrayBufferAllocator;
}

Isolate* Isolate::GetCurrent()
{
    return g_currentIsolate.value_or(nullptr);
}

void Isolate::Free(Isolate* isolate)
{
    if (isolate->m_impl)
        detail::Failure::fatal(__FILE__, __LINE__, "Isolate must be deinitialized before free");
    delete isolate;
}

void Isolate::Dispose()
{
    if (m_impl && (IsInUse() || ownerThread() != std::this_thread::get_id())) {
        detail::Failure::api("v8::Isolate::Dispose()", "Disposing the isolate that is entered by a thread");
        return;
    }
    Deinitialize();
    Free(this);
}

Escargot::VMInstanceRef* Isolate::escargotVM() const
{
    return m_impl->vm.get();
}

std::thread::id Isolate::ownerThread() const
{
    // Hosts can register a runner between Allocate() and Initialize().
    return m_impl ? m_impl->ownerThread : std::this_thread::get_id();
}

Local<Context> Isolate::GetCurrentContext() const
{
    return Local<Context>(m_impl->currentContext.value_or(nullptr));
}

Local<Context> Isolate::GetEnteredOrMicrotaskContext() const
{
    return m_impl->runningMicrotasks ? GetCurrentContext()
                                     : Local<Context>(m_impl->enteredContext.value_or(nullptr));
}

Local<Context> Isolate::GetIncumbentContext()
{
    auto backup = m_impl->incumbent;
    if (g_callbackState && (!backup || g_callbackDepth > backup.value()->m_callbackDepth)) {
        auto context = Escargot::V8Operations::incumbentContext(g_callbackState.value());
        if (context && context.value()->vmInstance() == escargotVM())
            return makeLocal<Context>(this, context.value());
    }
    return backup ? backup.value()->m_context : GetEnteredOrMicrotaskContext();
}

MaybeLocal<Data> Isolate::GetCurrentHostDefinedOptions()
{
    if (!g_callbackState || g_callbackState.value()->context()->vmInstance() != escargotVM())
        return {};
    auto frames = g_callbackState.value()->computeStackTrace(Escargot::Evaluator::StackTraceSource::Deferred);
    for (size_t i = 0; i < frames.size(); ++i) {
        auto& frame = frames[i];
        if (frame.script.hasValue()) {
            auto options = Escargot::V8Operations::scriptInfo(frame.script.value()).hostOptions;
            if (options.hasValue())
                return makeLocal<PrimitiveArray>(options.value());
            return PrimitiveArray::New(this, 0);
        }
    }
    return {};
}

Local<Value> Isolate::ThrowError(Local<String> message)
{
    return ThrowException(Exception::Error(message));
}

void Isolate::ClearCachesForTesting()
{
    Escargot::V8Operations::clearCaches(escargotVM());
}

int Isolate::GetStackTraceLimit()
{
    auto context = GetCurrentContext();
    if (context.IsEmpty())
        return 10;
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), [](Escargot::ExecutionStateRef* state) {
        return Escargot::ValueRef::create(Escargot::V8Operations::stackTraceLimit(state));
    });
    return result.isSuccessful() ? result.result->asInt32() : 10;
}

std::string Isolate::GetDefaultLocale()
{
    return Escargot::V8Operations::defaultLocale(escargotVM());
}

void Isolate::LocaleConfigurationChangeNotification()
{
    Escargot::V8Operations::refreshLocale(escargotVM());
}

Context::BackupIncumbentScope::BackupIncumbentScope(Local<Context> context)
    : m_context(context)
    , m_previous(context->GetIsolate()->m_impl->incumbent)
    , m_callbackDepth(g_callbackDepth)
    , m_stackAddress(Escargot::V8Operations::stackAddress())
{
    context->GetIsolate()->m_impl->incumbent = this;
}

Context::BackupIncumbentScope::~BackupIncumbentScope()
{
    auto& incumbent = m_context->GetIsolate()->m_impl->incumbent;
    if (incumbent != this)
        detail::Failure::fatal(__FILE__, __LINE__, "Unbalanced backup incumbent scope");
    incumbent = m_previous;
}

uint32_t Isolate::GetNumberOfDataSlots()
{
    return 4;
}

void Isolate::SetData(uint32_t slot, void* data)
{
    if (slot < m_dataSlots.size()) {
        m_dataSlots[slot] = data == nullptr ? Optional<void*>() : Optional<void*>(data);
    }
}

void* Isolate::GetData(uint32_t slot) const
{
    return slot < m_dataSlots.size() ? m_dataSlots[slot].value_or(nullptr) : nullptr;
}

std::shared_ptr<detail::CpuProfiles>& Isolate::cpuProfiles()
{
    return m_impl->cpuProfiles;
}

Escargot::OptionalRef<Escargot::ContextRef> Isolate::codeReplayContext()
{
    auto current = GetCurrentContext();
    if (!current.IsEmpty())
        return current->escargotContext();
    // Enable() also works outside a Context::Scope. A heap walk only
    // needs one live context to create its temporary execution state.
    for (auto& entry : m_impl->contextSettings) {
        if (auto* context = entry.second.owner.get())
            return context;
    }
    return {};
}

std::shared_ptr<detail::CodeListeners>& Isolate::codeListeners()
{
    return m_impl->codeListeners;
}

void CpuProfiler::CollectSample(Isolate* isolate, std::optional<uint64_t> traceId)
{
    auto& profiles = isolate->cpuProfiles();
    if (profiles)
        detail::collectCpuSample(*profiles, g_callbackState, true, traceId, isolate->m_impl->idle);
}

void CpuProfiler::sampleBoundary(CpuProfile* profile)
{
    detail::collectCpuSample(*m_isolate->cpuProfiles(), g_callbackState, true, std::nullopt, m_isolate->m_impl->idle, profile);
}

HeapProfiler* Isolate::GetHeapProfiler()
{
    if (!m_impl->heapProfiler)
        m_impl->heapProfiler.reset(new HeapProfiler(this));
    return m_impl->heapProfiler.get();
}

void Isolate::visitHeapRoots(const HeapRootVisitor& visitor)
{
    if (m_impl->currentContext)
        visitor(m_impl->currentContext.value(), {});
    for (const auto& scope : m_impl->enteredContexts) {
        if (scope.retained)
            visitor(scope.retained.get(), {});
    }
    auto& handles = m_impl->handles;
    for (size_t i = 0, count = handles.size(); i < count && i < handles.size(); ++i)
        visitor(handles[i].get(), {});
    for (size_t kind = 0; kind < LocalValues::count; ++kind) {
        auto& depth = m_impl->localDepths[kind];
        for (size_t i = 0, count = depth; i < count && i < depth; ++i)
            visitor(m_impl->localValues[kind][i].get(), {});
    }
    auto& traced = m_impl->tracedGlobals;
    for (size_t i = 0, count = traced.size(); i < count && i < traced.size(); ++i) {
        auto* handle = traced[i];
        if (!handle->m_weakened && handle->m_value)
            visitor(handle->m_value.get(), {});
    }
    // Snapshot building may allocate and run finalizers. Do not keep a
    // vector iterator across a visit that could remove a weak handle.
    auto& slots = m_impl->globals;
    auto& labels = m_impl->retainerLabels;
    for (size_t i = 0, count = slots.size(); i < count && i < slots.size(); ++i) {
        if (auto* handle = slots[i].unwrap()) {
            auto it = labels.find(handle);
            visitor(handle, it == labels.end() ? std::string_view{} : std::string_view(it->second));
        }
    }
}

bool Isolate::MeasureMemory(std::unique_ptr<MeasureMemoryDelegate> delegate, MeasureMemoryExecution execution)
{
    if (!delegate || ownerThread() != std::this_thread::get_id())
        return false;
    Impl::Measurement request{ std::move(delegate), {}, execution, m_impl->gcEpoch };
    {
        HandleScope scope(this);
        std::vector<Local<Context>> contexts;
        // Take a stable list before invoking user code. ShouldMeasure may
        // create contexts, run a GC, or enqueue another measurement.
        for (auto& pair : m_impl->contextSettings) {
            if (auto* context = pair.second.owner.get()) {
                if (Escargot::V8Operations::isGlobalAttached(context))
                    contexts.push_back(makeLocal<Context>(this, context));
            }
        }
        request.selected.reserve(contexts.size());
        for (auto context : contexts) {
            if (request.delegate->ShouldMeasure(context)) {
                request.selected.emplace_back(context->escargotContext());
                request.selected.back().setWeak();
            }
        }
    }
    request.epoch = m_impl->gcEpoch;
    m_impl->measurements.push_back(std::move(request));
    scheduleMeasurements();
    return true;
}

void Isolate::scheduleMeasurements()
{
    if (m_impl->measurementPosted || m_impl->measurements.empty())
        return;
    auto epoch = m_impl->gcEpoch;
    if (std::none_of(m_impl->measurements.begin(), m_impl->measurements.end(), [epoch](const auto& request) {
            return request.execution != MeasureMemoryExecution::kLazy || request.epoch != epoch;
        }))
        return;
    m_impl->measurementPosted = true;
    auto runner = m_impl->foregroundRunner(this);
    if (!runner) {
        // Hosts without a foreground runner drive completion at a checkpoint.
        EnqueueMicrotask([](void*) {
            if (auto* isolate = Isolate::GetCurrent())
                isolate->completeMeasurements();
        });
        return;
    }
    struct Completion final : public Task {
        explicit Completion(const std::shared_ptr<Impl::TaskTarget>& owner)
            : owner(owner)
        {
        }
        void Run() override
        {
            if (auto target = owner.lock())
                target->isolate->completeMeasurements();
        }
        std::weak_ptr<Impl::TaskTarget> owner;
    };
    runner->PostTask(std::make_unique<Completion>(m_impl->targetFor(this)));
}

void Isolate::completeMeasurements()
{
    if (!m_impl->measurementPosted || ownerThread() != std::this_thread::get_id())
        return;
    Isolate::Scope entered(this);
    std::vector<Impl::Measurement> pending;
    pending.swap(m_impl->measurements);
    auto epoch = m_impl->gcEpoch;
    if (std::any_of(pending.begin(), pending.end(), [epoch](const auto& request) {
            return request.execution != MeasureMemoryExecution::kLazy && request.epoch == epoch;
        })) {
        Escargot::Memory::gc();
        drainWeakSecondPasses();
    }
    for (auto& request : pending) {
        if (request.execution == MeasureMemoryExecution::kLazy && request.epoch == m_impl->gcEpoch) {
            m_impl->measurements.push_back(std::move(request));
            continue;
        }
        HandleScope handles(this);
        std::vector<Local<Context>> contexts;
        for (auto& selected : request.selected) {
            if (auto* context = selected.get()) {
                if (Escargot::V8Operations::isGlobalAttached(context))
                    contexts.push_back(makeLocal<Context>(this, context));
            }
        }
        auto report = detail::measureReachable(contexts);
        MemorySpan<const Local<Context>> measured(contexts.data(), contexts.size());
        MemorySpan<const size_t> sizes(report.sizes.data(), report.sizes.size());
        request.delegate->MeasurementComplete({ measured, sizes, report.shared, 0, 0 });
    }
    m_impl->measurementPosted = false;
    scheduleMeasurements();
}

size_t Isolate::NumberOfTrackedHeapObjectTypes()
{
    return detail::trackedClassCount();
}

void Isolate::collectObjectStatistics()
{
    HandleScope handles(this);
    std::vector<Local<Context>> contexts;
    for (auto& pair : m_impl->contextSettings) {
        if (auto* context = pair.second.owner.get())
            contexts.push_back(makeLocal<Context>(this, context));
    }
    // GC listeners only update the epoch. Allocate and traverse once the
    // collector is quiescent, before running any embedder callbacks.
    std::vector<Escargot::ValueRef*> roots;
    visitHeapRoots([&](Data* handle, Optional<std::string_view>) {
        if (handle->IsValue() && !handle->isWeakReference()) {
            if (auto value = handle->nativeValue())
                roots.push_back(value.value());
        }
    });
    auto sizes = detail::measureReachable(contexts, roots);
    size_t live = Escargot::V8Operations::bytecodeMemory(escargotVM());
    for (auto& entry : sizes.classes)
        live += entry.size;
    live += std::min(m_impl->embedderBytes, SIZE_MAX - live);
    if (m_impl->trackHeapObjects)
        m_impl->objectStats = std::move(sizes.classes);
    m_impl->statsEpoch = m_impl->gcEpoch;
    m_impl->lastLiveBytes = live;
    // BDWGC is shared. Apply a soft budget to reachable cells and bytecode
    // owned by this isolate, excluding external ArrayBuffer backing stores.
    if (m_impl->heapBudget > m_impl->initialBudget && live < m_impl->restoreThreshold * m_impl->initialBudget)
        m_impl->heapBudget = m_impl->initialBudget;
    if (!m_impl->limitCallbacks.empty() && live >= m_impl->heapBudget) {
        auto entry = m_impl->limitCallbacks.back();
        size_t raised = entry.callback(entry.data.unwrap(), m_impl->heapBudget, m_impl->initialBudget);
        m_impl->heapBudget = std::max(m_impl->heapBudget, raised);
    }
}

bool Isolate::GetHeapObjectStatisticsAtLastGC(HeapObjectStatistics* statistics, size_t index)
{
    if (!statistics || !m_impl->trackHeapObjects || index >= m_impl->objectStats.size())
        return false;
    const auto& entry = m_impl->objectStats[index];
    statistics->m_type = entry.type;
    statistics->m_subType = "";
    statistics->m_count = entry.count;
    statistics->m_size = entry.size;
    return true;
}

void Isolate::GetHeapStatistics(HeapStatistics* statistics) const
{
    *statistics = {};
    size_t available = 0;
    Escargot::V8Operations::heapUsage(statistics->m_totalHeapSize, available);
    statistics->m_usedHeapSize = statistics->m_totalHeapSize - available;
    statistics->m_heapSizeLimit = m_impl->totalBudget();
    statistics->m_available = statistics->m_heapSizeLimit == SIZE_MAX ? available
                                                                      : statistics->m_heapSizeLimit - std::min(statistics->m_heapSizeLimit, statistics->m_usedHeapSize);
    statistics->m_externalMemory = Escargot::V8Operations::externalMemory(escargotVM());
    statistics->m_globalHandleBytes = (m_impl->globals.size() - m_impl->freeGlobals.size()) * sizeof(void*);
    statistics->m_globalHandleCapacity = m_impl->globals.capacity() * sizeof(m_impl->globals[0]);
    statistics->m_nativeBytes = m_impl->measureHandleStorage();
    statistics->m_peakNativeBytes = m_impl->peakHandleStorage;
    for (auto& entry : m_impl->contextSettings) {
        if (auto* context = entry.second.owner.get()) {
            ++statistics->m_contexts;
            if (!Escargot::V8Operations::isGlobalAttached(context))
                ++statistics->m_detached;
        }
    }
}

void Isolate::noteExternalSource(Local<String> source)
{
    auto it = m_impl->externalStrings.find(source->escargotValue()->asString());
    if (it != m_impl->externalStrings.end())
        it->second->sourceBytes = static_cast<size_t>(source->Length()) * (source->IsExternalOneByte() ? 1 : 2);
}

bool Isolate::GetHeapCodeAndMetadataStatistics(HeapCodeStatistics* statistics) const
{
    if (!statistics)
        return false;
    statistics->m_bytecode = Escargot::V8Operations::bytecodeMemory(escargotVM());
    statistics->m_externalSource = 0;
    for (auto& entry : m_impl->externalStrings)
        statistics->m_externalSource += entry.second->sourceBytes;
    return true;
}

bool Isolate::GetHeapSpaceStatistics(HeapSpaceStatistics* statistics, size_t index) const
{
    if (!statistics || index >= NumberOfHeapSpaces())
        return false;
    Escargot::V8Operations::heapUsage(statistics->m_capacity, statistics->m_available);
    return true;
}

uint32_t Isolate::registerGlobal(Data* handle)
{
    auto& slots = m_impl->globals;
    auto& free = m_impl->freeGlobals;
    if (!free.empty()) {
        uint32_t index = free.back();
        free.pop_back();
        slots[index] = internal::Optional<Data*>(handle);
        return index;
    }
    if (slots.size() >= UINT32_MAX)
        detail::Failure::fatal(__FILE__, __LINE__, "Global handle table exhausted");
    slots.emplace_back(handle);
    return static_cast<uint32_t>(slots.size() - 1);
}

void Isolate::releaseGlobal(uint32_t slot, bool tagged)
{
    // A worker can replace a shared native reference while its owning
    // isolate is suspended. Only the owner's thread can free its GC slot.
    // The global table retains the clone until the interrupt or disposal.
    if (ownerThread() != std::this_thread::get_id()) {
        {
            std::lock_guard<std::mutex> lock(m_impl->interruptMutex);
            m_impl->globalReleases.emplace_back(slot, tagged);
        }
        Escargot::V8Operations::requestInterrupt(escargotVM());
        return;
    }
    auto& slots = m_impl->globals;
    auto& free = m_impl->freeGlobals;
    if (slot >= slots.size() || !slots[slot].unwrap())
        detail::Failure::fatal(__FILE__, __LINE__, "Invalid global handle slot");
    std::unique_ptr<Data> handle(slots[slot].unwrap());
    if (tagged)
        setClassId(static_cast<Value*>(handle.get()), 0);
    if (!m_impl->retainerLabels.empty())
        m_impl->retainerLabels.erase(handle.get());
    if (slot == slots.size() - 1) {
        slots.pop_back();
    } else {
        slots[slot] = {};
        free.push_back(slot);
    }
    if (slots.size() == free.size()) {
        slots.clear();
        free.clear();
    }
}

void Isolate::annotateGlobal(Data* handle, const char* label)
{
    if (label && *label)
        m_impl->retainerLabels[handle] = label;
    else
        m_impl->retainerLabels.erase(handle);
}


void Isolate::recordPhantomReset() { ++m_impl->phantomResets; }
size_t Isolate::NumberOfPhantomHandleResetsSinceLastCall() { return std::exchange(m_impl->phantomResets, 0); }
void Isolate::ClearKeptObjects() { Escargot::V8Operations::clearKeptObjects(escargotVM()); }
void Isolate::SetAllowAtomicsWait(bool allow) { Escargot::V8Operations::setAllowAtomicsWait(escargotVM(), allow); }

void Isolate::AtomicsWaitWakeHandle::Wake()
{
    Escargot::V8Operations::wakeWaiter(m_item);
}

void Isolate::SetMetricsRecorder(const std::shared_ptr<metrics::Recorder>& recorder)
{
    auto& delivery = m_impl->metrics.delivery;
    if (delivery && delivery->recorder == recorder)
        return;
    if (recorder) {
        auto replacement = std::make_unique<detail::IsolateMetrics::Delivery>();
        replacement->recorder = recorder;
        delivery = std::move(replacement);
    } else {
        delivery.reset();
    }
#if defined(ENABLE_WASM)
    auto record = [](Escargot::ExecutionStateRef* state, const Escargot::V8WasmActivity& activity) {
        if (!g_currentIsolate || g_currentIsolate.value()->escargotVM() != state->context()->vmInstance())
            return;
        auto* isolate = g_currentIsolate.value();
        HandleScope scope(isolate);
        auto context = isolate->makeLocal<Context>(isolate, state->context());
        auto id = metrics::Recorder::GetContextId(context);
        auto& target = isolate->m_impl->metrics.delivery;
        if (target) {
            target->wasm.emplace_back(id, activity);
            if (activity.kind == Escargot::V8WasmActivity::Kind::Module && activity.success && !activity.cached)
                ++target->modules;
        }
    };
    Escargot::V8Operations::setWasmRecorder(escargotVM(), recorder ? +record : nullptr);
#endif
}

metrics::Recorder::ContextId metrics::Recorder::GetContextId(Local<Context> context)
{
    if (context.IsEmpty())
        return {};
    auto& settings = context->GetIsolate()->m_impl->contextSettings;
    auto entry = settings.find(context->escargotContext());
    if (entry == settings.end() || !entry->second.owner.get())
        return {};
    auto& id = entry->second.recorderId;
    if (id.IsEmpty()) {
        static std::atomic<uintptr_t> nextId{ 1 };
        do {
            id = ContextId(nextId.fetch_add(1, std::memory_order_relaxed));
        } while (id.IsEmpty());
    }
    return id;
}

MaybeLocal<Context> metrics::Recorder::GetContext(Isolate* isolate, ContextId id)
{
    if (id.IsEmpty())
        return {};
    for (auto& entry : isolate->m_impl->contextSettings) {
        if (entry.second.recorderId == id) {
            if (auto* context = entry.second.owner.get())
                return isolate->makeLocal<Context>(isolate, context);
            break;
        }
    }
    return {};
}

void metrics::LongTaskStats::Reset(Isolate* isolate)
{
    auto& impl = *isolate->m_impl;
    impl.metrics.atomicMicros = 0;
    if (impl.stats)
        impl.stats->longTaskExecute = 0;
}

metrics::LongTaskStats metrics::LongTaskStats::Get(Isolate* isolate)
{
    auto& impl = *isolate->m_impl;
    LongTaskStats stats;
    stats.gc_full_atomic_wall_clock_duration_us = impl.metrics.atomicMicros;
    if (impl.stats)
        stats.v8_execute_us = impl.stats->longTaskExecute;
    return stats;
}

detail::RuntimeStats& Isolate::runtimeStats()
{
    if (!m_impl->stats) {
        m_impl->stats = std::make_unique<detail::RuntimeStats>();
        Escargot::V8Operations::setActivityListener(escargotVM(), detail::RuntimeStats::activity, m_impl->stats.get());
    }
    return *m_impl->stats;
}

void Isolate::SetGetExternallyAllocatedMemoryInBytesCallback(GetExternallyAllocatedMemoryInBytesCallback callback)
{
    runtimeStats().external = callback;
}

void Isolate::SetEventLogger(LogEventCallback callback)
{
    runtimeStats().logger = callback;
}

void Isolate::SetCounterFunction(CounterLookupCallback callback)
{
    runtimeStats().setLookup(callback);
}

void Isolate::SetCreateHistogramFunction(CreateHistogramCallback callback)
{
    runtimeStats().setFactory(callback);
}

void Isolate::SetAddHistogramSampleFunction(AddHistogramSampleCallback callback)
{
    runtimeStats().addSample = callback;
}

void Isolate::DumpAndResetStats()
{
    if (m_impl->stats)
        m_impl->stats->dump();
}

void Isolate::SetUseCounterCallback(UseCounterCallback callback)
{
    m_impl->useCounter = callback ? Optional<UseCounterCallback>(callback) : std::nullopt;
    if (!callback) {
        Escargot::V8Operations::setUseCounterCallback(escargotVM(), nullptr);
        return;
    }
    Escargot::V8Operations::setUseCounterCallback(escargotVM(), [](Escargot::VMInstanceRef* vm, unsigned feature) {
        auto* isolate = GetCurrent();
        if (isolate && isolate->escargotVM() == vm && isolate->m_impl->useCounter)
            isolate->m_impl->useCounter.value()(isolate, static_cast<UseCounterFeature>(feature));
    });
}

void Isolate::SetAtomicsWaitCallback(AtomicsWaitCallback callback, void* data)
{
    using Operations = Escargot::V8Operations;
    m_impl->waitCallback = callback ? Optional<AtomicsWaitCallback>(callback) : std::nullopt;
    m_impl->waitCallbackData = data ? Optional<void*>(data) : std::nullopt;
    if (!callback) {
        Operations::setWaitCallback(escargotVM(), nullptr);
        return;
    }
    Operations::setWaitCallback(escargotVM(), [](Escargot::ExecutionStateRef* state, Operations::WaitEvent event, Escargot::ValueRef* buffer, size_t offset, int64_t expected, double timeout, void* item) -> std::shared_ptr<void> {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate || !isolate->m_impl->waitCallback)
            return {};
        HandleScope handles(isolate);
        CallbackStateScope callbackState(state);
        std::shared_ptr<AtomicsWaitWakeHandle> handle;
        if (event == Operations::WaitEvent::Start)
            handle.reset(new AtomicsWaitWakeHandle(item));
        auto invoke = isolate->m_impl->waitCallback.value();
        invoke(static_cast<AtomicsWaitEvent>(event), isolate->wrapValue(buffer).As<SharedArrayBuffer>(),
               offset, expected, timeout, handle.get(), isolate->m_impl->waitCallbackData.value_or(nullptr));
        auto exception = isolate->takeException();
        if (exception && event != Operations::WaitEvent::Terminated)
            state->throwException(exception.value());
        return handle;
    });
}

void Isolate::SetPriority(Priority priority)
{
    if (m_impl->priority.exchange(priority) != priority)
        updateMemoryPolicy();
}

void Isolate::SetMemorySaverMode(bool enabled)
{
    if (m_impl->memorySaver.exchange(enabled) != enabled)
        updateMemoryPolicy();
}

void Isolate::Freeze(bool frozen)
{
    if (m_impl->frozen.exchange(frozen) != frozen)
        updateMemoryPolicy();
}

void Isolate::updateMemoryPolicy()
{
    if (m_impl->borrowedVM)
        return;
    if (ownerThread() != std::this_thread::get_id()) {
        Escargot::V8Operations::requestInterrupt(escargotVM());
        return;
    }
    // Keep a command-line or host setting intact when the last transient
    // request is withdrawn. Never retune the thread's shared collector.
    auto* vm = escargotVM();
    constexpr size_t sizeFlag = static_cast<size_t>(Escargot::VMInstanceRef::ConfigFlag::OptimizeForSize);
    bool compact = m_impl->memorySaver || m_impl->frozen || m_impl->priority == Priority::kBestEffort;
    if (compact && !(vm->config() & sizeFlag)) {
        m_impl->sizeModeFromPolicy = true;
        vm->setConfig(vm->config() | sizeFlag);
    } else if (!compact && m_impl->sizeModeFromPolicy) {
        m_impl->sizeModeFromPolicy = false;
        vm->setConfig(vm->config() & ~sizeFlag);
    }
}

void Isolate::SetBatterySaverMode(bool enabled)
{
    m_impl->batterySaver = enabled;
}

void Isolate::SetIdle(bool idle)
{
    m_impl->idle = idle;
}

void Isolate::SetIsLoading(bool loading)
{
    if (loading)
        UpdateLoadStartTime();
    else
        m_impl->loadDeadline.store(0, std::memory_order_relaxed);
}

void Isolate::UpdateLoadStartTime()
{
    // A missed end-of-load notification must not suppress idle work
    // indefinitely. Use the platform clock and V8's seven-second window.
    if (g_v8Platform)
        m_impl->loadDeadline.store(g_v8Platform.value()->MonotonicallyIncreasingTime() + 7, std::memory_order_relaxed);
}

void Isolate::SetRAILMode(RAILMode mode)
{
    SetIdle(mode == PERFORMANCE_IDLE);
    SetIsLoading(mode == PERFORMANCE_LOAD);
}

bool Isolate::IdleNotificationDeadline(double deadlineInSeconds)
{
    if (ownerThread() != std::this_thread::get_id())
        return false;
    // Escargot has one synchronous idle pass. Do not start it after the
    // deadline or while loading visible content.
    if (g_v8Platform && deadlineInSeconds > g_v8Platform.value()->MonotonicallyIncreasingTime()
        && (!m_impl->isLoading() || m_impl->frozen || m_impl->priority == Priority::kBestEffort))
        escargotVM()->enterIdleMode();
    return true;
}

void V8::SetDcheckErrorHandler(DcheckErrorCallback callback)
{
    g_dcheckHandler.store(internal::Optional<DcheckErrorCallback>(callback));
}

void V8::SetFatalErrorHandler(V8FatalErrorCallback callback)
{
    g_fatalHandler.store(internal::Optional<V8FatalErrorCallback>(callback));
}

void V8::SetFatalMemoryErrorCallback(OOMErrorCallback callback)
{
    g_outOfMemoryHandler.store(internal::Optional<OOMErrorCallback>(callback));
}

void Isolate::SetFatalErrorHandler(FatalErrorCallback callback)
{
    m_impl->fatalErrorHandler = callback ? Optional<FatalErrorCallback>(callback) : std::nullopt;
}

void Isolate::SetOOMErrorHandler(OOMErrorCallback callback)
{
    m_impl->outOfMemoryHandler = callback ? Optional<OOMErrorCallback>(callback) : std::nullopt;
}

void Isolate::SetAbortOnUncaughtExceptionCallback(AbortOnUncaughtExceptionCallback callback)
{
    m_impl->abortOnUncaught = callback ? Optional<AbortOnUncaughtExceptionCallback>(callback) : std::nullopt;
}

void Isolate::SetAddCrashKeyCallback(AddCrashKeyCallback callback)
{
    // BDWGC does not have V8's segregated spaces or executable code range.
    if (callback) {
        std::ostringstream address;
        address << "0x" << std::hex << reinterpret_cast<uintptr_t>(this);
        callback(CrashKeyId::kIsolateAddress, address.str());
    }
}

void detail::Failure::api(const char* location, const char* message)
{
    auto* isolate = Isolate::GetCurrent();
    if (isolate && isolate->m_impl && isolate->m_impl->fatalErrorHandler && !g_reportingFailure) {
        g_reportingFailure = true;
        isolate->m_impl->fatalErrorHandler.value()(location, message);
        isolate->m_impl->fatalError = true;
        g_reportingFailure = false;
        return;
    }
    std::fprintf(stderr, "Fatal error in %s\n%s\n", location, message);
    std::abort();
}

void detail::Failure::check(const char* file, int line, const char* message)
{
    if (auto callback = g_dcheckHandler.load().unwrap()) {
        if (!g_reportingFailure) {
            g_reportingFailure = true;
            callback(file, line, message);
            g_reportingFailure = false;
            return;
        }
    }
    fatal(file, line, message);
}

void detail::Failure::fatal(const char* file, int line, const char* message)
{
    if (auto callback = g_fatalHandler.load().unwrap()) {
        if (!g_reportingFailure) {
            g_reportingFailure = true;
            callback(file, line, message);
        }
    }
    std::fprintf(stderr, "Fatal error in %s at line %d\n%s\n", file, line, message);
    std::abort();
}

void detail::Failure::outOfMemory(Isolate* isolate, const char* location)
{
    // Backing stores are external allocations. Keep the failure path free
    // of further allocations, including construction of JavaScript errors.
    if (g_reportingFailure)
        std::abort();
    g_reportingFailure = true;
    auto notify = [location](OOMErrorCallback callback) {
#if defined(ESCARGOT_V8_COMPAT_COBALT)
        callback(location, false);
#else
        callback(location, OOMDetails{});
#endif
    };
    if (isolate->m_impl->outOfMemoryHandler)
        notify(isolate->m_impl->outOfMemoryHandler.value());
    else if (isolate->m_impl->fatalErrorHandler)
        isolate->m_impl->fatalErrorHandler.value()(location, "Allocation failed - process out of memory");
    isolate->m_impl->fatalError = true;
    if (auto callback = g_outOfMemoryHandler.load().unwrap())
        notify(callback);
    g_reportingFailure = false;
    fatal(__FILE__, __LINE__, "Process out of memory");
}

bool Isolate::IsDead()
{
    return !m_impl || m_impl->fatalError;
}

bool Isolate::HasPendingBackgroundTasks()
{
    // Stream and cache tasks are driven by the embedder. The VM's own
    // async waiters require foreground work to settle their promises.
    return escargotVM()->hasPendingJobFromAnotherThread();
}

void Isolate::MemoryPressureNotification(MemoryPressureLevel level)
{
    // Only the owner may enter the collector. An off-thread notification
    // wakes running JavaScript through the same path as RequestInterrupt.
    m_impl->pressure.store(level);
    if (ownerThread() != std::this_thread::get_id()) {
        if (level != MemoryPressureLevel::kNone)
            Escargot::V8Operations::requestInterrupt(escargotVM());
        return;
    }
    handleMemoryPressure();
}

void Isolate::handleMemoryPressure()
{
    auto level = m_impl->pressure.exchange(MemoryPressureLevel::kNone);
    if (level == MemoryPressureLevel::kCritical)
        LowMemoryNotification();
    else if (level == MemoryPressureLevel::kModerate)
        escargotVM()->enterIdleMode();
}

int Isolate::ContextDisposedNotification(bool dependentContext)
{
    if (!dependentContext) {
        m_impl->contextsNeedPrune = true;
        drainWeakSecondPasses();
    }
    if (m_impl->disposedContexts < INT_MAX)
        ++m_impl->disposedContexts;
    return m_impl->disposedContexts;
}

void Isolate::ContextDisposedNotification(ContextDependants dependants)
{
    ContextDisposedNotification(dependants == ContextDependants::kSomeDependants);
}

void Isolate::RequestGarbageCollectionForTesting(GarbageCollectionType type)
{
    RequestGarbageCollectionForTesting(type, StackState::kMayContainHeapPointers);
}

void Isolate::RequestGarbageCollectionForTesting(GarbageCollectionType type, StackState stackState)
{
    collectGarbage(false, stackState, type == kMinorGarbageCollection);
}

void Isolate::SetEmbedderRootsHandler(EmbedderRootsHandler* handler)
{
    m_impl->rootsHandler = handler ? Optional<EmbedderRootsHandler*>(handler) : Optional<EmbedderRootsHandler*>();
}

// Keep the inspected objects out of the caller's conservatively scanned frame.
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
void
Isolate::checkEmbedderRoots()
{
    Escargot::V8Operations::finishIncrementalCollection();
    if (!m_impl->rootsHandler || m_impl->embedderHeapTracer)
        return;
    auto* handler = m_impl->rootsHandler.value();
    auto& handles = m_impl->tracedGlobals;
    Escargot::Memory::disableGC();
    for (size_t index = 0, count = handles.size(); index < count && index < handles.size(); ++index) {
        auto* handle = handles[index];
        if (!handle->m_reference || handle->m_finalizer || handle->m_minorSurvivals >= 2)
            continue;
        auto value = handle->tracedValue();
        if (!value || !value.value()->isObject())
            continue;
        auto* object = value.value()->asObject();
        auto* data = object->extraData();
        auto magic = extraDataMagic(data);
        if ((magic != kTemplateFieldsMagic && magic != kObjectFieldsMagic)
            || usesBufferFields(object) || !Escargot::V8Operations::canDropWrapper(object))
            continue;
        if (!handle->m_droppable) {
            if (handler->m_handling == EmbedderRootsHandler::RootHandling::kDontQueryEmbedderForAnyReference)
                continue;
            // The host receives an independent view, never its own slot.
            HandleScope scope(this);
            TracedReference<Value> view(this, handle->Get(this).As<Value>());
            view.SetWrapperClassId(handle->WrapperClassId());
            bool root = handler->IsRoot(view);
            if (m_impl->rootsHandler != handler || m_impl->embedderHeapTracer)
                break;
            if (root || index >= handles.size() || handles[index] != handle || !(*handle == view))
                continue;
        }
        handle->m_rootState = TracedGlobalBase::RootState::Candidate;
    }
    if (!m_impl->embedderHeapTracer && m_impl->rootsHandler == handler) {
        m_impl->checkingRoots = true;
        for (auto* handle : handles) {
            if (handle->m_rootState == TracedGlobalBase::RootState::Candidate)
                handle->updateTracing(true);
        }
    }
    Escargot::Memory::enableGC();
}

void Isolate::resetEmbedderRoots()
{
    using State = TracedGlobalBase::RootState;
    auto& handles = m_impl->tracedGlobals;
    Escargot::Memory::disableGC();
    m_impl->checkingRoots = false;
    for (auto* handle : handles) {
        if (handle->m_rootState != State::Strong) {
            handle->updateTracing(m_impl->embedderHeapTracer.has_value());
            if (handle->m_rootState == State::Candidate)
                handle->m_rootState = State::Strong;
        }
    }
    Escargot::Memory::enableGC();
    // ResetRoot can remove the current slot as well as other handles.
    for (size_t index = 0; index < handles.size();) {
        auto* handle = handles[index];
        if (handle->m_rootState == State::PendingReset) {
            handle->m_rootState = State::Strong;
            if (m_impl->rootsHandler) {
                HandleScope scope(this);
                TracedReference<Value> view(this, handle->Get(this).As<Value>());
                view.SetWrapperClassId(handle->WrapperClassId());
                m_impl->rootsHandler.value()->ResetRoot(view);
            }
        }
        if (index < handles.size() && handles[index] == handle)
            ++index;
    }
}

void Isolate::collectGarbage(bool lowMemory, StackState stackState, bool minor)
{
    if (m_impl->collecting || m_impl->inTraceEpilogue
        || (m_impl->embedderHeapTracer && m_impl->embedderHeapTracer.value()->m_markingContext))
        return;
    m_impl->collecting = true;
    auto flags = lowMemory ? kNoGCCallbackFlags : kGCCallbackFlagForced;
    m_impl->gcPrologueCallbacks.notify(this, flags);
    if (stackState == StackState::kNoHeapPointers && m_impl->embedderHeapTracer)
        m_impl->embedderHeapTracer.value()->NotifyEmptyEmbedderStack();
    m_impl->nextStackState = stackState;
    m_impl->traceFlags = lowMemory ? EmbedderHeapTracer::kReduceMemory : EmbedderHeapTracer::kForced;
    // Enter idle mode before the explicit collection resets the allocation
    // count used to decide whether to prune compiled code.
    if (lowMemory)
        escargotVM()->enterIdleMode();
    // BDWGC performs a full mark for either request. Only minor requests
    // apply the embedder's young-reference policy, independently of tracing.
    bool checkRoots = minor && m_impl->rootsHandler && !m_impl->embedderHeapTracer
        && g_reclaimUnmodifiedWrappers && Escargot::V8Operations::canCheckEmbedderRoots();
    if (checkRoots)
        checkEmbedderRoots();
    Escargot::Memory::gc();
    for (auto* handle : m_impl->tracedGlobals) {
        if (handle->m_reference && handle->m_minorSurvivals < 2)
            handle->m_minorSurvivals = minor ? handle->m_minorSurvivals + 1 : 2;
    }
    if (checkRoots)
        resetEmbedderRoots();
    m_impl->traceFlags = EmbedderHeapTracer::kNoFlags;
    m_impl->nextStackState = StackState::kMayContainHeapPointers;
    drainWeakSecondPasses();
    m_impl->gcEpilogueCallbacks.notify(this, flags);
    m_impl->collecting = false;
}

void Isolate::LowMemoryNotification()
{
    if (m_impl->collecting || m_impl->inTraceEpilogue
        || (m_impl->embedderHeapTracer && m_impl->embedderHeapTracer.value()->m_markingContext))
        return;
    Escargot::V8Activity activity(escargotVM(), Escargot::V8Activity::Kind::LowMemory);
    collectGarbage(true, StackState::kMayContainHeapPointers);
    // A large, short-lived HandleScope can set a high-water mark that
    // outlives its objects. Release unused capacity on explicit pressure.
    m_impl->measureHandleStorage();
    m_impl->handles.shrink_to_fit();
    m_impl->trimLocalValues();
    m_impl->globals.shrink_to_fit();
    m_impl->freeGlobals.shrink_to_fit();
    m_impl->tracedGlobals.shrink_to_fit();
    if (m_impl->wrappers.empty()) {
        std::vector<Impl::Wrapper>().swap(m_impl->wrappers);
    } else {
        m_impl->wrappers.shrink_to_fit();
    }
}

void Isolate::AddGCPrologueCallback(GCCallback callback, GCType filter)
{
    if (callback)
        m_impl->gcPrologueCallbacks.listeners.push_back({ callback, nullptr, filter });
}

void Isolate::RemoveGCPrologueCallback(GCCallback callback)
{
    m_impl->gcPrologueCallbacks.remove(callback, nullptr);
}

void Isolate::AddGCPrologueCallback(GCCallbackWithData callback, void* data, GCType filter)
{
    if (callback)
        m_impl->gcPrologueCallbacks.listeners.push_back({ callback, data, filter });
}

void Isolate::RemoveGCPrologueCallback(GCCallbackWithData callback, void* data)
{
    m_impl->gcPrologueCallbacks.remove(callback, data);
}

void Isolate::AddGCEpilogueCallback(GCCallback callback, GCType filter)
{
    if (callback)
        m_impl->gcEpilogueCallbacks.listeners.push_back({ callback, nullptr, filter });
}

void Isolate::RemoveGCEpilogueCallback(GCCallback callback)
{
    m_impl->gcEpilogueCallbacks.remove(callback, nullptr);
}

void Isolate::AddGCEpilogueCallback(GCCallbackWithData callback, void* data, GCType filter)
{
    if (callback)
        m_impl->gcEpilogueCallbacks.listeners.push_back({ callback, data, filter });
}

void Isolate::RemoveGCEpilogueCallback(GCCallbackWithData callback, void* data)
{
    m_impl->gcEpilogueCallbacks.remove(callback, data);
}

int64_t Isolate::AdjustAmountOfExternalAllocatedMemory(int64_t change)
{
    if (change < 0 && change < -m_impl->externalAllocatedMemory) {
        m_impl->externalAllocatedMemory = 0;
    } else if (change > 0
               && change > std::numeric_limits<int64_t>::max()
                       - m_impl->externalAllocatedMemory) {
        m_impl->externalAllocatedMemory = std::numeric_limits<int64_t>::max();
    } else {
        m_impl->externalAllocatedMemory += change;
    }
    return m_impl->externalAllocatedMemory;
}

namespace {
// Match the generation split exposed by the V8 APIs. Escargot uses a
// non-generational collector, so these values describe the host's budget.
constexpr size_t heapMB = 1024 * 1024;
constexpr size_t heapPage = heapMB / 4;
constexpr size_t heapScale = sizeof(void*) / 4;
#if defined(ESCARGOT_V8_COMPAT_COBALT)
constexpr size_t maxSemiSpace = 8 * heapMB * heapScale;
#else
constexpr size_t maxSemiSpace = 32 * heapMB * heapScale;
#endif

size_t roundToHeapPage(size_t size)
{
    return (size + heapPage - 1) / heapPage * heapPage;
}

size_t youngGenerationSize(size_t old)
{
    size_t ratio = old <= 128 * heapMB * heapScale ? 256 : 1024 * heapMB * heapScale / maxSemiSpace;
    size_t semi = std::min(maxSemiSpace, std::max(heapMB / 2 * heapScale, old / ratio));
    return 3 * roundToHeapPage(semi);
}

void splitHeapSize(size_t size, size_t& old, size_t& young)
{
    old = young = 0;
    size_t upper = size;
    while (upper - old > 1) {
        size_t candidate = old + (upper - old) / 2;
        size_t nursery = youngGenerationSize(candidate);
        if (nursery <= size - candidate) {
            old = candidate;
            young = nursery;
        } else {
            upper = candidate;
        }
    }
}
} // namespace

void ResourceConstraints::ConfigureDefaultsFromHeapSize(size_t initial, size_t maximum)
{
    if (initial > maximum)
        detail::Failure::fatal(__FILE__, __LINE__, "Initial heap size exceeds the maximum");
    if (!maximum)
        return;
    splitHeapSize(maximum, m_maxOld, m_maxYoung);
    m_maxOld = std::max(m_maxOld, 4 * heapPage);
    m_maxYoung = std::max(m_maxYoung, youngGenerationSize(0));
    if (initial)
        splitHeapSize(initial, m_initialOld, m_initialYoung);
    if (sizeof(void*) == 8)
        m_codeRange = std::min(512 * heapMB, maximum);
}

void ResourceConstraints::ConfigureDefaults(uint64_t physicalMemory, uint64_t virtualMemoryLimit)
{
    uint64_t maximum = 1024 * heapMB * heapScale;
    if (sizeof(void*) == 8 && physicalMemory >= 15ULL * 1024 * heapMB)
        maximum *= 2;
    uint64_t size = std::min(maximum, physicalMemory / 4 * heapScale);
    m_maxOld = roundToHeapPage(std::max<size_t>(128 * heapMB * heapScale, size));
    m_maxYoung = youngGenerationSize(m_maxOld);
    if (sizeof(void*) == 8 && virtualMemoryLimit)
        m_codeRange = std::min<uint64_t>(512 * heapMB, virtualMemoryLimit / 8);
}

void Isolate::configureHeapBudget(const ResourceConstraints& constraints)
{
    size_t old = constraints.max_old_generation_size_in_bytes();
    old = old ? std::max(4 * heapPage, old / heapPage * heapPage) : 700 * heapMB * heapScale;
    size_t young = constraints.max_young_generation_size_in_bytes();
    size_t semi = maxSemiSpace;
    if (young) {
        semi = heapMB / 2 * heapScale;
        while (semi < young / 3 && semi <= SIZE_MAX / 6)
            semi *= 2;
    }
    m_impl->initialBudget = m_impl->heapBudget = old;
    m_impl->youngBudget = 3 * semi;
}

void Isolate::AddNearHeapLimitCallback(NearHeapLimitCallback callback, void* data)
{
    if (!callback || m_impl->limitCallbacks.size() >= 100)
        detail::Failure::fatal(__FILE__, __LINE__, "Invalid near heap limit callback registration");
    for (auto& entry : m_impl->limitCallbacks) {
        if (entry.callback == callback)
            detail::Failure::fatal(__FILE__, __LINE__, "Duplicate near heap limit callback");
    }
    m_impl->limitCallbacks.push_back({ callback, data });
}

void Isolate::RemoveNearHeapLimitCallback(NearHeapLimitCallback callback, size_t heapLimit)
{
    auto& entries = m_impl->limitCallbacks;
    auto found = std::find_if(entries.begin(), entries.end(), [callback](const Impl::LimitCallback& entry) {
        return entry.callback == callback;
    });
    if (found == entries.end())
        detail::Failure::fatal(__FILE__, __LINE__, "Missing near heap limit callback");
    entries.erase(found);
    if (heapLimit) {
        size_t live = m_impl->lastLiveBytes;
        size_t minimum = live + std::min(live / 4, SIZE_MAX - live);
        m_impl->heapBudget = std::min(m_impl->heapBudget, std::max(heapLimit, minimum));
    }
}

void Isolate::AutomaticallyRestoreInitialHeapLimit(double threshold)
{
    m_impl->restoreThreshold = threshold;
}

void Isolate::SetStackLimit(uintptr_t stackLimit)
{
    m_impl->requestedStackLimit = stackLimit;
    if (g_currentIsolate == this)
        Escargot::V8Operations::applyStackLimit(g_nativeStackLimit, stackLimit);
}

void Isolate::SetModifyCodeGenerationFromStringsCallback(
    ModifyCodeGenerationFromStringsCallback callback)
{
    m_impl->modifyCodeGeneration = callback;
}

void Isolate::SetModifyCodeGenerationFromStringsCallback(std::nullptr_t)
{
    m_impl->modifyCodeGeneration = {};
}

void Isolate::SetModifyCodeGenerationFromStringsCallback(v8::ModifyCodeGenerationFromStringsCallback callback)
{
    if (!callback)
        return SetModifyCodeGenerationFromStringsCallback(nullptr);
    m_impl->modifyCodeGeneration = [callback](Local<Context> context, Local<Value> source, bool) {
        return callback(context, source);
    };
}

void Isolate::SetAllowCodeGenerationFromStringsCallback(AllowCodeGenerationFromStringsCallback callback)
{
    if (!callback)
        return SetModifyCodeGenerationFromStringsCallback(nullptr);
    m_impl->modifyCodeGeneration = [callback](Local<Context> context, Local<Value> source, bool) {
        return ModifyCodeGenerationFromStringsResult{ !source->IsString() || callback(context, source.As<String>()), {} };
    };
}

void Isolate::SetWasmStreamingCallback(WasmStreamingCallback callback)
{
#if defined(ENABLE_WASM)
    m_impl->wasmStreaming = callback ? Optional<WasmStreamingCallback>(callback) : std::nullopt;
#endif
}

void Isolate::resolveWasmPromise(Local<Context> context, Local<Promise::Resolver> resolver, Local<Value> result, WasmAsyncSuccess success)
{
#if defined(ENABLE_WASM)
    if (auto callback = m_impl->wasmResolve) {
        callback.value()(this, context, resolver, result, success);
        return;
    }
#endif
    if (success == WasmAsyncSuccess::kSuccess)
        resolver->Resolve(context, result);
    else
        resolver->Reject(context, result);
}

Optional<WasmStreamingCallback> WasmStreaming::attach(Isolate* isolate, Local<Value> key, std::shared_ptr<WasmStreaming> stream)
{
#if defined(ENABLE_WASM)
    auto& impl = *isolate->m_impl;
    if (!impl.wasmStreaming)
        return {};
    auto& streams = impl.wasmStreams;
    streams.erase(std::remove_if(streams.begin(), streams.end(), [](const auto& entry) {
                      return entry->stream.expired();
                  }),
                  streams.end());
    using Entry = Isolate::Impl::StreamEntry;
    auto record = std::make_unique<Entry>();
    record->stream = stream;
    record->pending = std::move(stream);
    record->key.Reset(isolate, key);
    record->key.SetWeak<Entry>(record.get(), [](const WeakCallbackInfo<Entry>& info) {
        auto* entry = info.GetParameter();
        entry->key.Reset();
        entry->pending.reset(); }, WeakCallbackType::kParameter);
    streams.emplace_back(std::move(record));
    return impl.wasmStreaming;
#else
    return {};
#endif
}

std::shared_ptr<WasmStreaming> WasmStreaming::Unpack(Isolate* isolate, Local<Value> value)
{
#if defined(ENABLE_WASM)
    if (!value.IsEmpty() && value->owner() == isolate) {
        for (const auto& entry : isolate->m_impl->wasmStreams) {
            if (!entry->key.IsEmpty() && entry->key == value)
                return entry->stream.lock();
        }
    }
#endif
    return {};
}

void Isolate::SetWasmModuleCallback(ExtensionCallback callback)
{
#if defined(ENABLE_WASM)
    m_impl->wasmModule = callback ? Optional<ExtensionCallback>(callback) : std::nullopt;
    Escargot::V8Operations::setWasmConstructor(escargotVM(), true, callback ? &Isolate::interceptWasmConstructor : nullptr);
#endif
}

void Isolate::SetWasmInstanceCallback(ExtensionCallback callback)
{
#if defined(ENABLE_WASM)
    m_impl->wasmInstance = callback ? Optional<ExtensionCallback>(callback) : std::nullopt;
    Escargot::V8Operations::setWasmConstructor(escargotVM(), false, callback ? &Isolate::interceptWasmConstructor : nullptr);
#endif
}

void Isolate::SetAllowWasmCodeGenerationCallback(
    AllowWasmCodeGenerationCallback callback)
{
    m_impl->allowWasmCodeGeneration = callback == nullptr
        ? Optional<AllowWasmCodeGenerationCallback>()
        : Optional<AllowWasmCodeGenerationCallback>(callback);
}

void Isolate::registerContext(Escargot::ContextRef* context)
{
    Escargot::V8Operations::useV8SourcePositions(context);
    // A collected context's address can be reused before the next API exit.
    if (m_impl->contextSettings.erase(context) && m_impl->promiseHooksRegistered)
        updatePromiseHooks();
    m_impl->contextSettings.try_emplace(context, context);
}

#if defined(ENABLE_WASM)
Escargot::OptionalRef<Escargot::ValueRef> Isolate::interceptWasmConstructor(
    Escargot::ExecutionStateRef* state, bool module, Escargot::ValueRef* receiver,
    size_t argc, Escargot::OptionalRef<Escargot::ObjectRef> newTarget)
{
    if (!g_currentIsolate || g_currentIsolate.value()->escargotVM() != state->context()->vmInstance())
        return {};
    auto* isolate = g_currentIsolate.value();
    auto callback = module ? isolate->m_impl->wasmModule : isolate->m_impl->wasmInstance;
    if (!callback)
        return {};
    HandleScope scope(isolate);
    CallbackStateScope callbackState(state);
    auto context = isolate->makeLocal<Context>(isolate, state->context());
    ExecutionContextScope entered(isolate, context);
    auto* object = receiver->isObject() ? receiver->asObject() : globalReceiver(context->escargotContext());
    detail::CallbackArguments args(isolate, state, argc, {}, object, Escargot::ValueRef::createUndefined());
    args.materialize();
    auto target = newTarget.hasValue() ? isolate->wrapValue(newTarget.get()) : Local<Value>();
    FunctionCallbackInfo<Value> info(isolate, args, target);
    bool handled = callback.value()(info);
    if (auto exception = isolate->takeException())
        state->throwException(exception.value());
    if (!handled)
        return {};
    return info.result().value_or(Escargot::ValueRef::createUndefined());
}

bool Isolate::checkWasmCodeGeneration(Escargot::ExecutionStateRef* state, bool raise)
{
    if (!g_currentIsolate || g_currentIsolate.value()->escargotVM() != state->context()->vmInstance())
        return true;
    auto* isolate = g_currentIsolate.value();
    auto& impl = *isolate->m_impl;
    auto callback = impl.allowWasmCodeGeneration;
    if (!callback)
        return true;
    HandleScope scope(isolate);
    CallbackStateScope callbackState(state);
    auto context = isolate->makeLocal<Context>(isolate, state->context());
    ExecutionContextScope entered(isolate, context);
    bool allowed = callback.value()(context, String::Empty(isolate));
    if (auto exception = isolate->takeException())
        state->throwException(exception.value());
    if (!allowed && raise) {
        auto* ctx = state->context();
        const auto& message = impl.contextSettings.try_emplace(ctx, ctx).first->second.wasmCodeGenerationError;
        state->throwException(Escargot::V8Operations::wasmError(state, Escargot::V8Operations::WasmError::Compile,
                                                                Escargot::StringRef::createFromUTF8(message.data(), message.size())));
    }
    return allowed;
}
#endif

Escargot::ValueRef* Isolate::checkGeneratedSource(Escargot::ExecutionStateRef* state, Escargot::ValueRef* input, bool function, bool codeLike)
{
    auto* isolate = GetCurrent();
    if (!isolate)
        return input;
    auto& impl = *isolate->m_impl;
    auto it = impl.contextSettings.find(state->context());
    if (it == impl.contextSettings.end())
        return input;
    const auto& settings = it->second;
    if (settings.allowCodeGeneration && input->isString())
        return input;
    if (auto callback = impl.modifyCodeGeneration) {
        HandleScope scope(isolate);
        CallbackStateScope callbackState(state);
        auto context = isolate->makeLocal<Context>(isolate, state->context());
        ExecutionContextScope entered(isolate, context);
        auto source = isolate->wrapValue(input);
        if (function) {
            // Dynamic function constructors expose a parenthesized expression.
            source = String::Concat(isolate, String::NewFromUtf8Literal(isolate, "("),
                                    String::Concat(isolate, source.As<String>(), String::NewFromUtf8Literal(isolate, ")")));
        }
        auto result = callback(context, source, codeLike);
        if (auto exception = isolate->takeException())
            state->throwException(exception.value());
        if (result.codegen_allowed) {
            Local<String> replacement;
            if (result.modified_source.ToLocal(&replacement))
                return replacement->escargotValue();
            return input;
        }
    } else if (!input->isString()) {
        if (settings.allowCodeGeneration && input->isObject()
            && Escargot::V8Operations::hasFlag(input->asObject(), Escargot::V8Operations::TemplateFlag::CodeLike))
            return input->toString(state);
        return input;
    }
    const auto& message = settings.codeGenerationError;
    state->throwException(Escargot::EvalErrorObjectRef::create(state,
                                                               Escargot::StringRef::createFromUTF8(message.data(), message.size())));
    return input;
}

void Isolate::DateTimeConfigurationChangeNotification(TimeZoneDetection detection)
{
    if (detection == TimeZoneDetection::kRedetect) {
        ::tzset();
    }
}

EmbedderHeapTracer::~EmbedderHeapTracer()
{
    if (auto* owner = isolate())
        owner->SetEmbedderHeapTracer(nullptr);
}

void EmbedderHeapTracer::IterateTracedGlobalHandles(TracedGlobalHandleVisitor* visitor)
{
    auto* owner = isolate();
    if (!owner || !visitor)
        return;
    // Stack handles are roots, not entries in the embedder's handle table.
    // As with TracedGlobal::As, the visitor gets a view of the original slot.
    auto& handles = owner->m_impl->tracedGlobals;
    size_t index = 0;
    for (size_t left = handles.size(); left && index < handles.size(); --left) {
        auto* handle = handles[index];
        if (!handle->m_stackRoot && !handle->IsEmpty()) {
            if (handle->m_reference)
                visitor->VisitTracedReference(*reinterpret_cast<const TracedReference<Value>*>(handle));
            else
                visitor->VisitTracedGlobalHandle(*reinterpret_cast<const TracedGlobal<Value>*>(handle));
        }
        if (index < handles.size() && handles[index] == handle)
            ++index;
    }
}

void EmbedderHeapTracer::SetStackStart(void* start)
{
    if (auto* owner = isolate()) {
        NotifyEmptyEmbedderStack();
        owner->m_impl->embedderStackStart = reinterpret_cast<uintptr_t>(start);
    }
}

void EmbedderHeapTracer::NotifyEmptyEmbedderStack()
{
    if (auto* owner = isolate()) {
        for (auto* handle : owner->m_impl->tracedGlobals)
            handle->m_stackRoot = false;
    }
}

void EmbedderHeapTracer::FinalizeTracing()
{
    auto* owner = isolate();
    if (!owner || m_markingContext || owner->m_impl->inTraceEpilogue || !owner->m_impl->tracing)
        return;
    Escargot::V8Operations::finishIncrementalCollection();
    owner->drainWeakSecondPasses();
}

void EmbedderHeapTracer::GarbageCollectionForTesting(EmbedderStackState state)
{
    if (auto* owner = isolate())
        owner->RequestGarbageCollectionForTesting(Isolate::kFullGarbageCollection, state);
}

void EmbedderHeapTracer::IncreaseAllocatedSize(size_t bytes)
{
    auto* owner = isolate();
    if (!owner || !bytes)
        return;
    auto& total = owner->m_impl->embedderBytes;
    total += std::min(bytes, SIZE_MAX - total);
    if (!m_markingContext && !owner->m_impl->inTraceEpilogue)
        Escargot::V8Operations::accountEmbedderAllocation(owner->escargotVM(), bytes);
}

void EmbedderHeapTracer::DecreaseAllocatedSize(size_t bytes)
{
    if (auto* owner = isolate()) {
        auto& total = owner->m_impl->embedderBytes;
        total -= std::min(bytes, total);
    }
}

void EmbedderHeapTracer::ResetHandleInNonTracingGC(const TracedReference<Value>& handle)
{
    if (isolate() && handle.m_isolate.value_or(nullptr) == isolate())
        const_cast<TracedReference<Value>&>(handle).Reset();
}

void Isolate::SetEmbedderHeapTracer(EmbedderHeapTracer* tracer)
{
    if (GetEmbedderHeapTracer() == tracer)
        return;
    if (tracer && tracer->isolate())
        tracer->isolate()->SetEmbedderHeapTracer(nullptr);
    // Changing holder strength allocates. Do not collect halfway through a
    // detach, before all non-finalizable handles have become roots again.
    Escargot::Memory::disableGC();
    Impl::markEnd(m_impl.get());
    if (m_impl->embedderHeapTracer)
        m_impl->embedderHeapTracer.value()->isolate_ = nullptr;
    if (tracer)
        tracer->isolate_ = this;
    m_impl->embedderStackStart = 0;
    m_impl->embedderBytes = 0;
    m_impl->embedderHeapTracer = tracer == nullptr
        ? Optional<EmbedderHeapTracer*>()
        : Optional<EmbedderHeapTracer*>(tracer);
    for (TracedGlobalBase* handle : m_impl->tracedGlobals) {
        handle->m_stackRoot = false;
        handle->updateTracing(tracer != nullptr);
    }
    Escargot::Memory::enableGC();
}

void Isolate::AttachCppHeap(CppHeap* heap)
{
    if (m_impl->ownedCppHeap)
        return;
    if (m_impl->cppHeap || !heap || !heap->canAttach()) {
        detail::Failure::api("Isolate::AttachCppHeap", "Expected an unattached C++ heap and an isolate without a C++ heap");
        return;
    }
    heap->m_isolate = this;
    heap->m_registrations += m_impl->tracedGlobals.size();
    m_impl->cppHeap = heap;
    refreshTracedHandles();
}

void Isolate::DetachCppHeap()
{
    if (!m_impl->ownedCppHeap && m_impl->cppHeap) {
        m_impl->cppHeap.value()->m_isolate.reset();
        m_impl->cppHeap.reset();
        refreshTracedHandles();
    }
}

bool Isolate::tracesCppHandle(const TracedGlobalBase* handle) const
{
    return m_impl->cppHeap && m_impl->cppHeap.value()->contains(handle);
}

void Isolate::refreshTracedHandles()
{
    Escargot::Memory::disableGC();
    for (auto* handle : m_impl->tracedGlobals)
        handle->updateTracing(m_impl->embedderHeapTracer.has_value());
    Escargot::Memory::enableGC();
}

void Isolate::updateCppHandles(const void* address, size_t size, size_t registrations)
{
    // During construction a member's handle is a strong root. Once the
    // enclosing object can be traced, its Trace method owns those edges.
    // Registration appends and removal preserves order. Even if a GC
    // removed older handles, all new members are in this suffix.
    auto& handles = m_impl->tracedGlobals;
    Escargot::Memory::disableGC();
    auto begin = reinterpret_cast<uintptr_t>(address);
    for (size_t i = handles.size() - std::min(handles.size(), registrations); i < handles.size(); ++i) {
        auto* handle = handles[i];
        if (reinterpret_cast<uintptr_t>(handle) - begin < size)
            handle->updateTracing(true);
    }
    Escargot::Memory::enableGC();
}

CppHeap* Isolate::GetCppHeap() const
{
    return m_impl->cppHeap.value_or(nullptr);
}

void Isolate::SetReleaseCppHeapCallbackForTesting(ReleaseCppHeapCallback callback)
{
    m_impl->releaseCppHeap = callback ? Optional<ReleaseCppHeapCallback>(callback) : std::nullopt;
}

EmbedderHeapTracer* Isolate::GetEmbedderHeapTracer() const
{
    return m_impl->embedderHeapTracer.value_or(nullptr);
}

bool Isolate::InContext() const
{
    return m_impl->currentContext.has_value();
}

bool Isolate::AddMessageListener(MessageCallback callback, Local<Value> data)
{
    return AddMessageListenerWithErrorLevel(callback, kMessageError, data);
}

bool Isolate::AddMessageListenerWithErrorLevel(MessageCallback callback, int levels, Local<Value> data)
{
    if (!callback || (!data.IsEmpty() && data->owner() != this))
        return false;
    Impl::Listener listener{ callback, levels, {} };
    if (!data.IsEmpty())
        listener.data = std::make_shared<Escargot::PersistentRefHolder<Escargot::ValueRef>>(data->escargotValue());
    m_impl->messageListeners.push_back(std::move(listener));
    return true;
}

void Isolate::RemoveMessageListeners(MessageCallback callback)
{
    auto& listeners = m_impl->messageListeners;
    listeners.erase(std::remove_if(listeners.begin(), listeners.end(),
                                   [callback](const auto& entry) { return entry.callback == callback; }),
                    listeners.end());
}

void Isolate::registerExternalString(Escargot::StringRef* string, String::ExternalStringResourceBase* resource)
{
    auto* entry = new Impl::ExternalString{ this, resource };
    m_impl->externalStrings.emplace(string, entry);
    Escargot::Memory::gcRegisterFinalizer(static_cast<void*>(string), finalizeExternalString, entry);
}

Optional<String::ExternalStringResourceBase*> Isolate::externalResource(Escargot::StringRef* string)
{
    auto it = m_impl->externalStrings.find(string);
    if (it == m_impl->externalStrings.end())
        return {};
    return it->second->resource;
}

void Isolate::finalizeExternalString(void* target, void* data)
{
    std::unique_ptr<Impl::ExternalString> entry(static_cast<Impl::ExternalString*>(data));
    auto* resource = entry->resource;
    if (entry->owner) {
        auto* isolate = entry->owner.value();
        isolate->m_impl->externalStrings.erase(static_cast<Escargot::StringRef*>(target));
        resource->Unaccount(isolate);
    }
    if (!resource->IsCacheable())
        resource->Unlock();
    resource->Dispose();
}

void Isolate::VisitExternalResources(ExternalResourceVisitor* visitor)
{
    HandleScope handles(this);
    const auto snapshot = m_impl->externalStrings;
    for (const auto& item : snapshot) {
        auto it = m_impl->externalStrings.find(item.first);
        if (it != m_impl->externalStrings.end() && it->second == item.second)
            visitor->VisitExternalString(makeLocal<String>(item.first));
    }
}

void Isolate::setClassId(Value* handle, uint16_t id)
{
    if (!id) {
        m_impl->taggedHandles.erase(handle);
        return;
    }
    m_impl->taggedHandles[handle] = { id, ++m_impl->nextRegistration };
}

void Isolate::visitHandles(PersistentHandleVisitor* visitor, bool weakOnly)
{
    // A visitor may dispose the native owner of this or another handle.
    // Check the registration again before touching each borrowed wrapper.
    auto& live = m_impl->taggedHandles;
    const auto pending = live;
    for (const auto& item : pending) {
        auto it = live.find(item.first);
        if (it == live.end() || it->second.registration != item.second.registration)
            continue;
        auto* value = item.first;
        auto native = value->nativeValue();
        bool weak = value->isWeakReference();
        if (!native || (weakOnly && !weak))
            continue;
        HandleScope scope(this);
        Persistent<Value> view(this, wrapValue(native.value()));
        if (weak)
            view.SetWeak();
        view.m_classId = item.second.id;
        visitor->VisitPersistentHandle(&view, item.second.id);
        view.Reset();
    }
}

void Isolate::VisitHandlesWithClassIds(PersistentHandleVisitor* visitor)
{
    visitHandles(visitor, false);
}

void Isolate::VisitWeakHandles(PersistentHandleVisitor* visitor)
{
    visitHandles(visitor, true);
}

void Isolate::registerTracedGlobal(TracedGlobalBase* handle)
{
    uintptr_t start = m_impl->embedderStackStart;
    uintptr_t current = reinterpret_cast<uintptr_t>(&start);
    uintptr_t address = reinterpret_cast<uintptr_t>(handle);
    handle->m_stackRoot = start && address >= std::min(start, current) && address <= std::max(start, current);
    m_impl->tracedGlobals.push_back(handle);
    if (m_impl->cppHeap)
        ++m_impl->cppHeap.value()->m_registrations;
    handle->updateTracing(m_impl->embedderHeapTracer.has_value());
}

void Isolate::registerWrapper(Escargot::ObjectRef* object)
{
    // Creating the slot can trigger a collection. Complete it before
    // modifying the vector that the marking listener traverses.
    Escargot::PersistentRefHolder<Escargot::ObjectRef> holder(object);
    holder.setWeak();
    m_impl->pruneWrappers();
    m_impl->wrappers.push_back({ std::move(holder) });
}

void Isolate::unregisterTracedGlobal(TracedGlobalBase* handle)
{
    auto& handles = m_impl->tracedGlobals;
    if (!handles.empty() && handles.back() == handle) {
        handles.pop_back();
        return;
    }
    auto it = std::find(handles.begin(), handles.end(), handle);
    if (it != handles.end()) {
        handles.erase(it);
    }
}

void Isolate::registerFinalizer(Escargot::ValueRef* target, void* data, void (*invoke)(void*, bool))
{
    m_impl->finalizers.push_back({ target, data, invoke });
}

void Isolate::unregisterFinalizer(void* data)
{
    auto& entries = m_impl->finalizers;
    auto it = std::find_if(entries.begin(), entries.end(), [data](const auto& item) { return item.data == data; });
    if (it != entries.end()) {
        *it = entries.back();
        entries.pop_back();
    }
}

void Isolate::registerWeakHandle(void* data, void (*cancel)(void*))
{
    m_impl->weakHandles.emplace(data, cancel);
}

void Isolate::unregisterWeakHandle(void* data)
{
    m_impl->weakHandles.erase(data);
}

void Isolate::drainFinalizers()
{
    auto& entries = m_impl->finalizers;
    // A callback can remove a different handle, move it or trigger another
    // GC. Never use a saved slot or iterator after calling into the host.
    for (;;) {
        auto it = std::find_if(entries.begin(), entries.end(), [](const auto& slot) {
            return slot.state == Impl::Finalizable::Pending;
        });
        if (it == entries.end())
            return;
        HandleScope handles(this);
        it->invoke(it->data, false);
    }
}

void Isolate::enqueueWeakSecondPass(std::function<void()> callback)
{
    m_impl->weakSecondPasses.push_back(std::move(callback));
}

void Isolate::drainWeakSecondPasses()
{
    if (m_impl->runningWeakSecondPasses) {
        return;
    }
    m_impl->runningWeakSecondPasses = true;
    if (!m_impl->finalizers.empty() && g_currentIsolate == this)
        drainFinalizers();
    m_impl->pruneWrappers();
    if (m_impl->contextsNeedPrune) {
        m_impl->contextsNeedPrune = false;
        auto& settings = m_impl->contextSettings;
        bool removedHooks = false;
        for (auto it = settings.begin(); it != settings.end();) {
            if (!it->second.owner.get()) {
                removedHooks |= it->second.hasPromiseHooks;
                it = settings.erase(it);
            } else {
                ++it;
            }
        }
        if (removedHooks)
            updatePromiseHooks();
    }
    if (m_impl->statsEpoch != m_impl->gcEpoch && g_currentIsolate == this) {
        bool checkBudget = m_impl->restoreThreshold > 0 && m_impl->heapBudget > m_impl->initialBudget;
        if (!m_impl->limitCallbacks.empty() && !checkBudget) {
            // Avoid a graph walk while the entire heap fits the budget.
            size_t capacity, freeBytes;
            Escargot::V8Operations::heapUsage(capacity, freeBytes);
            checkBudget = capacity - freeBytes >= m_impl->heapBudget - std::min(m_impl->heapBudget, m_impl->embedderBytes);
        }
        if (m_impl->trackHeapObjects || checkBudget)
            collectObjectStatistics();
        else
            m_impl->statsEpoch = m_impl->gcEpoch;
        if (m_impl->stats)
            m_impl->stats->afterGC();
    }
    if (m_impl->codeListeners)
        dispatchCodeEvents();
    m_impl->metrics.dispatch();
    if (!m_impl->measurements.empty())
        scheduleMeasurements();
    while (!m_impl->weakSecondPasses.empty()) {
        auto callbacks = std::move(m_impl->weakSecondPasses);
        m_impl->weakSecondPasses.clear();
        for (auto& callback : callbacks) {
            callback();
        }
    }
    m_impl->runningWeakSecondPasses = false;
}

namespace {

class HostCallbackScope {
public:
    HostCallbackScope(Isolate* isolate, Escargot::ExecutionStateRef* state)
        : m_handles(isolate)
        , m_state(state)
        , m_context(callbackContext(isolate, state))
        , m_contextScope(isolate, m_context)
    {
    }
    Local<Context> context() const { return m_context; }

private:
    static Local<Context> callbackContext(Isolate* isolate, Escargot::ExecutionStateRef* state)
    {
        auto context = isolate->GetCurrentContext();
        if (context.IsEmpty() || context->escargotContext() != state->context())
            return isolate->makeLocal<Context>(isolate, state->context());
        return context;
    }
    HandleScope m_handles;
    CallbackStateScope m_state;
    Local<Context> m_context;
    ExecutionContextScope m_contextScope;
};

template <typename Callback>
void addCallback(std::vector<Callback>& callbacks, Callback callback)
{
    if (std::find(callbacks.begin(), callbacks.end(), callback) == callbacks.end())
        callbacks.push_back(callback);
}

template <typename Callback>
void removeCallback(std::vector<Callback>& callbacks, Callback callback)
{
    auto it = std::find(callbacks.begin(), callbacks.end(), callback);
    if (it != callbacks.end())
        callbacks.erase(it);
}

} // namespace

void Context::SetPromiseHooks(Local<Function> init, Local<Function> before, Local<Function> after, Local<Function> resolve)
{
    // Native hook order is init, resolve, before, after.
    Local<Function> callbacks[] = { init, resolve, before, after };
    Escargot::ValueRef* hooks[4];
    bool active = false;
    for (size_t i = 0; i < std::size(callbacks); ++i) {
        if (!callbacks[i].IsEmpty() && callbacks[i]->owner() != m_isolate)
            return;
        active |= !callbacks[i].IsEmpty();
        hooks[i] = callbacks[i].IsEmpty() ? Escargot::ValueRef::createUndefined() : callbacks[i]->escargotValue();
    }
    auto* ctx = escargotContext();
    auto& settings = m_isolate->m_impl->contextSettings;
    if (!active && !settings.count(ctx))
        return;
    settings.try_emplace(ctx, ctx).first->second.hasPromiseHooks = active;
    Escargot::V8Operations::setContextPromiseHooks(ctx, hooks);
    m_isolate->updatePromiseHooks();
}

void Isolate::RequestInterrupt(InterruptCallback callback, void* data)
{
    if (!callback)
        return;
    {
        std::lock_guard<std::mutex> lock(m_impl->interruptMutex);
        m_impl->interrupts.push_back({ callback, data ? Optional<void*>(data) : std::nullopt });
    }
    Escargot::V8Operations::requestInterrupt(escargotVM());
}

void Isolate::TerminateExecution()
{
    auto running = Impl::Execution::Running;
    if (m_impl->execution.compare_exchange_strong(running, Impl::Execution::Requested))
        Escargot::V8Operations::requestInterrupt(escargotVM());
}

void Isolate::CancelTerminateExecution()
{
    m_impl->execution.store(Impl::Execution::Running);
}

bool Isolate::IsExecutionTerminating()
{
    return m_impl->execution.load() == Impl::Execution::Terminating;
}

void Isolate::SetPromiseHook(PromiseHook hook)
{
    m_impl->promiseHook = hook ? Optional<PromiseHook>(hook) : std::nullopt;
    updatePromiseHooks();
}

void Isolate::updatePromiseHooks()
{
    const auto& settings = m_impl->contextSettings;
    bool enabled = m_impl->promiseHook || std::any_of(settings.begin(), settings.end(), [](const auto& entry) { return entry.second.hasPromiseHooks; });
    if (m_impl->promiseHooksRegistered == enabled)
        return;
    m_impl->promiseHooksRegistered = enabled;
    if (!enabled) {
        escargotVM()->unregisterPromiseHook();
        return;
    }
    escargotVM()->registerPromiseHook([](Escargot::ExecutionStateRef* state, Escargot::VMInstanceRef::PromiseHookType type,
                                         Escargot::PromiseObjectRef* promise, Escargot::ValueRef* parent) {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate || !promise)
            return;
        auto callback = Escargot::V8Operations::contextPromiseHook(state->context(), type);
        if (!callback && !isolate->m_impl->promiseHook)
            return;
        HostCallbackScope scope(isolate, state);
        auto observed = isolate->makeLocal<Promise>(promise);
        auto parentValue = isolate->wrapValue(parent);
        auto notifyIsolate = [&] {
            if (auto hook = isolate->m_impl->promiseHook)
                hook.value()(static_cast<PromiseHookType>(type), observed, parentValue);
        };
        if (type == Escargot::VMInstanceRef::Resolve)
            notifyIsolate();
        if (callback) {
            TryCatch reporting(isolate);
            reporting.SetVerbose(true);
            Local<Value> argv[] = { observed, parentValue };
            auto function = isolate->wrapValue(callback.value()).As<Function>();
            function->Call(scope.context(), Undefined(isolate), type == Escargot::VMInstanceRef::Init ? 2 : 1, argv);
        }
        if (type != Escargot::VMInstanceRef::Resolve)
            notifyIsolate();
    });
}

void Isolate::SetPromiseRejectCallback(PromiseRejectCallback callback)
{
    if (!callback) {
        if (m_impl->promiseRejection)
            escargotVM()->unregisterPromiseRejectCallback();
        m_impl->promiseRejection.reset();
        return;
    }
    m_impl->promiseRejection = callback;
    escargotVM()->registerPromiseRejectCallback([](Escargot::ExecutionStateRef* state, Escargot::PromiseObjectRef* promise, Escargot::ValueRef* reason,
                                                   Escargot::VMInstanceRef::PromiseRejectEvent event) {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate || !isolate->m_impl->promiseRejection)
            return;
        HostCallbackScope scope(isolate, state);
        auto type = static_cast<PromiseRejectEvent>(event);
        Local<Value> value;
        if (type != kPromiseHandlerAddedAfterReject)
            value = isolate->wrapValue(reason);
        isolate->m_impl->promiseRejection.value()(PromiseRejectMessage(isolate->makeLocal<Promise>(promise), type, value));
    });
}

MicrotaskQueue::MicrotaskQueue(Isolate* isolate, MicrotasksPolicy policy, bool isDefault)
    : m_impl(new Impl(isolate, policy, isDefault))
{
    if (!isDefault)
        isolate->m_impl->customQueues.push_back(this);
}

std::unique_ptr<MicrotaskQueue> MicrotaskQueue::New(Isolate* isolate, MicrotasksPolicy policy)
{
    return std::unique_ptr<MicrotaskQueue>(new MicrotaskQueue(isolate, policy, false));
}

MicrotaskQueue::~MicrotaskQueue()
{
    detach();
}

void MicrotaskQueue::detach()
{
    if (!m_impl->owner)
        return;
    auto& isolate = *m_impl->owner.value()->m_impl;
    for (auto& entry : isolate.contextSettings) {
        auto& settings = entry.second;
        if (settings.queue == this) {
            if (auto* context = settings.owner.get())
                Escargot::JobQueueRef::setContextQueue(context, {});
            settings.queue.reset();
        }
    }
    auto& queues = isolate.customQueues;
    queues.erase(std::remove(queues.begin(), queues.end(), this), queues.end());
    m_impl->owner.reset();
    m_impl->queue.reset(nullptr);
}

void MicrotaskQueue::EnqueueMicrotask(Isolate* isolate, Local<Function> task)
{
    if (m_impl->owner != isolate || task.IsEmpty() || task->GetIsolate() != isolate)
        return;
    HandleScope handles(isolate);
    auto context = task->GetCreationContext().FromMaybe(isolate->GetCurrentContext());
    if (context.IsEmpty())
        return;
    m_impl->queue.get()->enqueue(context->escargotContext(), [](Escargot::ExecutionStateRef* state, void* data) -> Escargot::ValueRef* {
        HostCallbackScope scope(Isolate::GetCurrent(), state);
        auto* function = static_cast<Escargot::ValueRef*>(data);
        return function->call(state, Escargot::ValueRef::createUndefined(), 0, nullptr); }, task->escargotValue());
}

void MicrotaskQueue::EnqueueMicrotask(Isolate* isolate, MicrotaskCallback callback, void* data)
{
    if (!callback || m_impl->owner != isolate)
        return;
    HandleScope handles(isolate);
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty())
        context = Context::New(isolate);
    if (context.IsEmpty())
        return;
    struct Task {
        MicrotaskCallback callback;
        Optional<void*> data;
    };
    auto* task = new (Escargot::Memory::gcMalloc(sizeof(Task))) Task{ callback, data ? Optional<void*>(data) : std::nullopt };
    m_impl->queue.get()->enqueue(context->escargotContext(), [](Escargot::ExecutionStateRef* state, void* raw) -> Escargot::ValueRef* {
        auto* owner = Isolate::GetCurrent();
        HostCallbackScope scope(owner, state);
        auto* task = static_cast<Task*>(raw);
        task->callback(task->data.value_or(nullptr));
        if (auto error = owner->takeException())
            state->throwException(error.value());
        return Escargot::ValueRef::createUndefined(); }, task);
}

void Isolate::EnqueueMicrotask(Local<Function> task)
{
    if (task.IsEmpty() || task->GetIsolate() != this)
        return;
    HandleScope handles(this);
    auto context = task->GetCreationContext().FromMaybe(GetCurrentContext());
    m_impl->queueFor(context)->EnqueueMicrotask(this, task);
}

void Isolate::EnqueueMicrotask(MicrotaskCallback callback, void* data)
{
    m_impl->defaultQueue->EnqueueMicrotask(this, callback, data);
}

void Isolate::AddBeforeCallEnteredCallback(BeforeCallEnteredCallback callback)
{
    if (callback)
        addCallback(m_impl->beforeCall, callback);
}

void Isolate::RemoveBeforeCallEnteredCallback(BeforeCallEnteredCallback callback)
{
    if (callback)
        removeCallback(m_impl->beforeCall, callback);
}

void Isolate::AddCallCompletedCallback(CallCompletedCallback callback)
{
    if (callback)
        addCallback(m_impl->afterCall, callback);
}

void Isolate::RemoveCallCompletedCallback(CallCompletedCallback callback)
{
    if (callback)
        removeCallback(m_impl->afterCall, callback);
}

void Isolate::AddMicrotasksCompletedCallback(MicrotasksCompletedCallback callback)
{
    if (callback)
        addCallback(m_impl->defaultQueue->m_impl->legacyCompleted, callback);
}

void Isolate::RemoveMicrotasksCompletedCallback(MicrotasksCompletedCallback callback)
{
    if (callback)
        removeCallback(m_impl->defaultQueue->m_impl->legacyCompleted, callback);
}

void Isolate::AddMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data)
{
    m_impl->defaultQueue->AddMicrotasksCompletedCallback(callback, data);
}

void Isolate::RemoveMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data)
{
    m_impl->defaultQueue->RemoveMicrotasksCompletedCallback(callback, data);
}

void MicrotaskQueue::AddMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data)
{
    if (callback)
        addCallback(m_impl->completed, Impl::Completion{ callback, data ? Optional<void*>(data) : std::nullopt });
}

void MicrotaskQueue::RemoveMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data)
{
    if (callback)
        removeCallback(m_impl->completed, Impl::Completion{ callback, data ? Optional<void*>(data) : std::nullopt });
}

void Isolate::PerformMicrotaskCheckpoint()
{
    m_impl->defaultQueue->PerformCheckpoint(this);
}

void MicrotaskQueue::PerformCheckpoint(Isolate* isolate)
{
    if (m_impl->owner != isolate || m_impl->running || m_impl->scopeDepth || m_impl->suppressDepth)
        return;
    struct Checkpoint {
        Checkpoint(Impl& state, unsigned& count)
            : state(state)
            , count(count)
        {
            state.running = true;
            ++count;
        }
        ~Checkpoint()
        {
            --count;
            state.running = false;
        }
        Impl& state;
        unsigned& count;
    } active(*m_impl, isolate->m_impl->runningMicrotasks);
    isolate->drainWeakSecondPasses();
    HandleScope handles(isolate);
    auto* vm = isolate->escargotVM();
    // A foreground completion must run as a task, after the checkpoint
    // of the script that issued Atomics.notify().
    if (!isolate->m_impl->waitsUseTaskRunner && vm->hasPendingJobFromAnotherThread() && vm->hasCompletedJobFromAnotherThread())
        vm->executePendingJobFromAnotherThread();
    auto* queue = m_impl->queue.get();
    while (queue->hasNextJob()) {
        auto result = queue->executeNext(isolate->escargotVM());
        if (!result.isSuccessful()) {
            if (isolate->IsExecutionTerminating())
                queue->discardMicrotasks();
            isolate->setException(result);
            break;
        }
    }
    // A job can compile a module without entering another C++ API scope.
    if (!isolate->m_impl->apiCallDepth) {
        if (isolate->m_impl->codeListeners)
            isolate->dispatchCodeEvents();
        isolate->m_impl->metrics.dispatch();
    }
    // A listener may remove itself or enqueue work for the next checkpoint.
    if (!m_impl->completed.empty() || !m_impl->legacyCompleted.empty()) {
        auto listeners = m_impl->completed;
        auto legacy = m_impl->legacyCompleted;
        for (const auto& listener : listeners)
            listener.first(isolate, listener.second.value_or(nullptr));
        for (auto callback : legacy)
            callback(isolate);
    }
    isolate->ClearKeptObjects();
}

bool MicrotaskQueue::IsRunningMicrotasks() const { return m_impl->running; }
int MicrotaskQueue::GetMicrotasksScopeDepth() const { return m_impl->scopeDepth; }

void Isolate::SetWasmAsyncResolvePromiseCallback(WasmAsyncResolvePromiseCallback callback)
{
#if defined(ENABLE_WASM)
    m_impl->wasmResolve = callback ? Optional<WasmAsyncResolvePromiseCallback>(callback) : std::nullopt;
    auto deliver = [](Escargot::ExecutionStateRef* state, Escargot::PromiseObjectRef* promise, Escargot::ValueRef* value, bool success) {
        if (!g_currentIsolate || g_currentIsolate.value()->escargotVM() != state->context()->vmInstance())
            return false;
        auto* isolate = g_currentIsolate.value();
        HostCallbackScope scope(isolate, state);
        isolate->resolveWasmPromise(scope.context(), isolate->makeLocal<Promise::Resolver>(promise), isolate->wrapValue(value),
                                    success ? WasmAsyncSuccess::kSuccess : WasmAsyncSuccess::kFail);
        if (auto exception = isolate->takeException())
            state->throwException(exception.value());
        return true;
    };
    Escargot::V8Operations::setWasmResolver(escargotVM(), callback ? +deliver : nullptr);
#endif
}

void Isolate::SetHostImportModuleDynamicallyCallback(HostImportModuleDynamicallyCallback callback)
{
    m_impl->legacyDynamicImport.reset();
    m_impl->dynamicImport = callback ? Optional<HostImportModuleDynamicallyCallback>(callback) : std::nullopt;
}

void Isolate::SetHostImportModuleDynamicallyCallback(LegacyHostImportModuleDynamicallyCallback callback)
{
    m_impl->dynamicImport.reset();
    m_impl->legacyDynamicImport = callback ? Optional<LegacyHostImportModuleDynamicallyCallback>(callback) : std::nullopt;
}

Escargot::PromiseObjectRef* Isolate::importDynamically(Escargot::ExecutionStateRef* state, Escargot::ScriptRef* script,
                                                       Escargot::StringRef* name, Escargot::PlatformRef::ModuleType type)
{
    auto* isolate = GetCurrent();
    HostCallbackScope scope(isolate, state);
    auto context = scope.context();
    auto specifier = isolate->wrapValue(name).As<String>();
    MaybeLocal<Promise> result;
    auto& impl = *isolate->m_impl;
    if (impl.dynamicImport) {
        auto origin = detail::scriptOrigin(isolate, script);
        auto options = origin.GetHostDefinedOptions();
        if (options.IsEmpty())
            options = PrimitiveArray::New(isolate, 0);
        auto* attrs = Escargot::ValueVectorRef::create(type == Escargot::PlatformRef::ModuleES ? 0 : 2);
        if (attrs->size()) {
            attrs->set(0, Escargot::StringRef::createFromASCII("type"));
            attrs->set(1, type == Escargot::PlatformRef::ModuleJSON ? Escargot::StringRef::createFromASCII("json") : Escargot::StringRef::createFromASCII("text"));
        }
        result = impl.dynamicImport.value()(context, options, origin.ResourceName(), specifier, isolate->makeLocal<FixedArray>(attrs));
    } else if (impl.legacyDynamicImport) {
        result = impl.legacyDynamicImport.value()(context, isolate->makeLocal<ScriptOrModule>(script), specifier);
    }

    if (auto error = isolate->takeException())
        state->throwException(error.value());
    Local<Promise> promise;
    if (result.ToLocal(&promise))
        return promise->escargotValue()->asPromiseObject();

    auto* rejected = Escargot::PromiseObjectRef::create(state);
    rejected->reject(state, Escargot::ErrorObjectRef::create(state, Escargot::ErrorObjectRef::Code::TypeError, Escargot::StringRef::createFromASCII("No dynamic import callback")));
    return rejected;
}

void Isolate::SetHostCreateShadowRealmContextCallback(HostCreateShadowRealmContextCallback callback)
{
    m_impl->createShadowRealm = callback ? Optional<HostCreateShadowRealmContextCallback>(callback) : std::nullopt;
}

void Isolate::SetIsJSApiWrapperNativeErrorCallback(IsJSApiWrapperNativeErrorCallback callback)
{
    m_impl->wrapperError = callback ? Optional<IsJSApiWrapperNativeErrorCallback>(callback) : std::nullopt;
}

void Isolate::SetJavaScriptCompileHintsMagicEnabledCallback(JavaScriptCompileHintsMagicEnabledCallback callback)
{
    m_impl->compileHintsMagicEnabled = callback ? Optional<JavaScriptCompileHintsMagicEnabledCallback>(callback) : std::nullopt;
}

void Isolate::SetSharedArrayBufferConstructorEnabledCallback(SharedArrayBufferConstructorEnabledCallback callback)
{
    m_impl->sharedArrayBufferEnabled = callback ? Optional<SharedArrayBufferConstructorEnabledCallback>(callback) : std::nullopt;
}

void Isolate::InstallConditionalFeatures(Local<Context> context)
{
    if (context.IsEmpty() || context->GetIsolate() != this)
        return;
    HandleScope handles(this);
    if (!g_sharedArrayBufferEnabled)
        return;
    if (m_impl->perContextSharedArrayBuffer) {
        auto callback = m_impl->sharedArrayBufferEnabled;
        if (!callback || !callback.value()(context))
            return;
    }
    detail::evaluate(context, [](Escargot::ExecutionStateRef* state) {
        Escargot::V8Operations::exposeSharedArrayBuffer(state, true);
        return Escargot::ValueRef::createUndefined();
    });
}

void Isolate::SetHostInitializeImportMetaObjectCallback(HostInitializeImportMetaObjectCallback callback)
{
    m_impl->initializeImportMeta = callback ? Optional<HostInitializeImportMetaObjectCallback>(callback) : std::nullopt;
}

void Isolate::initializeImportMeta(Escargot::ExecutionStateRef* state, Escargot::ScriptRef* script, Escargot::ObjectRef* meta)
{
    auto* isolate = GetCurrent();
    auto callback = isolate->m_impl->initializeImportMeta;
    if (!callback)
        return;
    HostCallbackScope scope(isolate, state);
    auto context = scope.context();
    callback.value()(context, isolate->makeLocal<Module>(script), isolate->wrapValue(meta).As<Object>());
    if (auto error = isolate->takeException())
        state->throwException(error.value());
}

void Isolate::SetMicrotasksPolicy(MicrotasksPolicy policy)
{
    m_impl->defaultQueue->m_impl->policy = policy;
}

MicrotasksPolicy Isolate::GetMicrotasksPolicy() const
{
    return m_impl->defaultQueue->m_impl->policy;
}

Isolate::SuppressMicrotaskExecutionScope::SuppressMicrotaskExecutionScope(Isolate* isolate, MicrotaskQueue* queue)
    : m_queue(queue ? queue : isolate->m_impl->defaultQueue.get())
{
    ++m_queue->m_impl->suppressDepth;
}

Isolate::SuppressMicrotaskExecutionScope::~SuppressMicrotaskExecutionScope()
{
    --m_queue->m_impl->suppressDepth;
}

MicrotasksScope::MicrotasksScope(Isolate* isolate, Type type)
    : MicrotasksScope(isolate, nullptr, type)
{
}

MicrotasksScope::MicrotasksScope(Local<Context> context, Type type)
    : MicrotasksScope(context->GetIsolate(), context->GetMicrotaskQueue(), type)
{
}

MicrotasksScope::MicrotasksScope(Isolate* isolate, MicrotaskQueue* queue, Type type)
    : m_isolate(isolate)
    , m_queue(queue ? queue : isolate->m_impl->defaultQueue.get())
    , m_type(type)
{
    if (type == kRunMicrotasks)
        ++m_queue->m_impl->scopeDepth;
}

MicrotasksScope::~MicrotasksScope()
{
    auto& queue = *m_queue->m_impl;
    if (m_type == kRunMicrotasks && --queue.scopeDepth == 0 && queue.policy == MicrotasksPolicy::kScoped)
        m_queue->PerformCheckpoint(m_isolate);
}

int MicrotasksScope::GetCurrentDepth(Isolate* isolate)
{
    return isolate->m_impl->defaultQueue->GetMicrotasksScopeDepth();
}

bool MicrotasksScope::IsRunningMicrotasks(Isolate* isolate)
{
    return isolate->m_impl->defaultQueue->IsRunningMicrotasks();
}

void MicrotasksScope::PerformCheckpoint(Isolate* isolate)
{
    isolate->PerformMicrotaskCheckpoint();
}

Local<Value> Isolate::ThrowException(Local<Value> exception)
{
    if (exception.IsEmpty()) {
        exception = wrapValue(Escargot::ValueRef::createUndefined());
    }
    if (m_impl->exceptionPropagation && !m_impl->reportingException && g_apiExceptionScope && exception->IsObject()) {
        auto* entry = g_apiExceptionScope.value();
        if (entry->isolate == this && entry->depth == g_callbackDepth) {
            m_impl->reportingException = true;
            entry->report(m_impl->exceptionPropagation.value(), exception.As<Object>());
            m_impl->reportingException = false;
        }
    }
    setException(exception->escargotValue());
    return Undefined(this);
}

void Isolate::SetExceptionPropagationCallback(ExceptionPropagationCallback callback)
{
    m_impl->exceptionPropagation = callback ? Optional<ExceptionPropagationCallback>(callback) : std::nullopt;
}

void Isolate::SetPrepareStackTraceCallback(PrepareStackTraceCallback callback)
{
    m_impl->prepareStackTrace = callback ? Optional<PrepareStackTraceCallback>(callback) : std::nullopt;
}

void Isolate::SetCaptureStackTraceForUncaughtExceptions(bool capture, int frameLimit, StackTrace::StackTraceOptions)
{
    m_impl->stackTraceLimit = capture ? std::max(0, frameLimit) : 0;
    Escargot::V8Operations::preserveErrorStack(m_impl->vm.get(), m_impl->stackTraceLimit > 0);
}

void Isolate::track(Data* value)
{
    value->setOwner(this);
    m_impl->handles.emplace_back(value);
}

Local<Value> Isolate::reuseLocalValue(size_t kind, Escargot::ValueRef* value)
{
    auto& slots = m_impl->localValues[kind];
    auto& depth = m_impl->localDepths[kind];
    if (depth == slots.size())
        return {};
    auto* handle = slots[depth++].get();
    handle->m_value.setLocal(value);
    return Local<Value>(handle);
}

void Isolate::trackLocalValue(size_t kind, Value* value)
{
    auto& slots = m_impl->localValues[kind];
    auto& depth = m_impl->localDepths[kind];
    // Use ordinary handles for large scopes or if a nested callback
    // populated this slot while allocating the new wrapper's root.
    if (depth == Impl::maxCachedLocalsPerType || depth != slots.size()) {
        track(value);
        return;
    }
    value->setOwner(this);
    slots.emplace_back(value);
    ++depth;
}

size_t Isolate::openHandleScope()
{
    // Arguments belong to the callback scope even if first read inside a
    // nested scope. Finish wrapping them before recording its boundary.
    if (g_apiExceptionScope) {
        auto* active = g_apiExceptionScope.value();
        if (active->isolate == this && active->pendingArguments) {
            auto* arguments = active->pendingArguments.value();
            active->pendingArguments.reset();
            arguments->materialize();
        }
    }
    m_impl->localScopes.push_back(m_impl->localDepths);
    return m_impl->handles.size();
}

size_t Isolate::handleCount() const
{
    size_t count = m_impl->handles.size();
    for (size_t depth : m_impl->localDepths)
        count += depth;
    return count;
}

void Isolate::closeHandles(size_t count)
{
    auto& handles = m_impl->handles;
    if (g_apiExceptionScope) {
        auto* entry = g_apiExceptionScope.value();
        // Node-API copies a callback's returned napi_value to ReturnValue
        // after local C++ scopes have unwound. An escaped value forwarded
        // across that boundary must keep its wrapper through the copy.
        if (entry->lastEscape >= count && entry->lastEscape < handles.size() && entry->isolate == this && entry->depth == g_callbackDepth) {
            entry->returnedHandle = std::move(handles[entry->lastEscape]);
            entry->lastEscape = SIZE_MAX;
        }
    }
    handles.resize(count);
    auto& start = m_impl->localScopes.back();
    for (size_t i = 0; i < LocalValues::count; ++i) {
        auto& depth = m_impl->localDepths[i];
        while (depth > start[i])
            m_impl->localValues[i][--depth]->m_value.setLocal({});
    }
    m_impl->localScopes.pop_back();
}

void Isolate::enterContext(Context* context, bool retain)
{
    auto& entry = m_impl->enteredContexts.emplace_back();
    entry.previous = m_impl->currentContext;
    entry.previousEntered = m_impl->enteredContext;
    if (retain) {
        // An explicit Enter may outlive the HandleScope used to create the
        // context. A Context::Scope already has a live owner on the stack.
        entry.retained.reset(new Context(this, context->escargotContext()));
        entry.retained->setOwner(this);
        context = entry.retained.get();
    }
    m_impl->currentContext = context;
    m_impl->enteredContext = context;
}

Data* Isolate::escapeHandle(Data* value, size_t& boundary)
{
    std::unique_ptr<Data> copy(value->clone());
    Data* escaped = copy.get();
    escaped->setOwner(this);
    m_impl->handles.insert(m_impl->handles.begin() + boundary, std::move(copy));
    if (g_apiExceptionScope && escaped->IsValue()) {
        auto* entry = g_apiExceptionScope.value();
        if (entry->isolate == this && entry->depth == g_callbackDepth)
            entry->lastEscape = boundary;
    }
    ++boundary;
    return escaped;
}

Local<Value> Isolate::wrapValue(Escargot::ValueRef* value)
{
    auto wrapObject = [this](Escargot::ObjectRef* object) -> Local<Value> {
        if (extraDataMagic(object->extraData()) == kExternalMagic)
            return makeLocal<External>(object);
        return makeLocal<Object>(object);
    };
    using Kind = Escargot::V8Operations::WrapperKind;
    switch (Escargot::V8Operations::wrapperKind(value)) {
    case Kind::Int32:
        return makeLocal<Int32>(value);
    case Kind::Uint32:
        return makeLocal<Uint32>(value);
    case Kind::Number:
        return makeLocal<Number>(value);
    case Kind::Boolean:
        return makeLocal<Boolean>(value);
    case Kind::String:
        return makeLocal<String>(value->asString());
    case Kind::Symbol:
        return makeLocal<Symbol>(value->asSymbol());
    case Kind::BigInt:
        return makeLocal<BigInt>(value->asBigInt());
    case Kind::Primitive:
        return makeLocal<Primitive>(value);
    case Kind::Proxy:
        return makeLocal<Proxy>(value);
    case Kind::Function:
        return makeLocal<Function>(value);
    case Kind::Array:
        return makeLocal<Array>(value->asArrayObject());
    case Kind::PlainObject:
        return wrapObject(value->asObject());
    case Kind::OtherObject:
        break;
    }

    if (value->isArrayBufferObject()) {
        return makeLocal<ArrayBuffer>(value->asArrayBufferObject());
    }
    if (value->isSharedArrayBufferObject()) {
        return makeLocal<SharedArrayBuffer>(value->asSharedArrayBufferObject());
    }
    if (value->isDataViewObject()) {
        return makeLocal<DataView>(value->asDataViewObject());
    }
#define ESCARGOT_V8_WRAP_TYPED_ARRAY(Name, EscargotName, Element) \
    if (value->is##EscargotName()) {                              \
        return makeLocal<Name>(value->as##EscargotName());        \
    }
    if (value->isTypedArrayObject()) {
        ESCARGOT_V8_TYPED_ARRAY_LIST(ESCARGOT_V8_WRAP_TYPED_ARRAY)
    }
#undef ESCARGOT_V8_WRAP_TYPED_ARRAY
    if (value->isPromiseObject()) {
        return makeLocal<Promise>(value->asPromiseObject());
    }
    if (value->isDateObject()) {
        return makeLocal<Date>(value->asDateObject());
    }
    if (value->isMapObject())
        return makeLocal<Map>(value);
    if (value->isSetObject())
        return makeLocal<Set>(value);
#if defined(ENABLE_WASM)
    if (Escargot::V8Operations::isWasmModule(value))
        return makeLocal<WasmModuleObject>(value);
    if (Escargot::V8Operations::isWasmMemory(value))
        return makeLocal<WasmMemoryObject>(value);
#endif
    if (value->isRegExpObject())
        return makeLocal<RegExp>(value);
    if (value->isBooleanObject())
        return makeLocal<BooleanObject>(value->asObject());
    if (value->isNumberObject())
        return makeLocal<NumberObject>(value->asObject());
    if (value->isBigIntObject())
        return makeLocal<BigIntObject>(value->asObject());
    if (value->isStringObject())
        return makeLocal<StringObject>(value->asObject());
    if (value->isSymbolObject())
        return makeLocal<SymbolObject>(value->asObject());
    return wrapObject(value->asObject());
}

void Isolate::setException(Escargot::ValueRef* value)
{
    m_impl->exception.reset(value);
    m_impl->exceptionInfo = {};
    // ThrowException only schedules the value. Formatting here can invoke
    // user getters, whose callback exit would consume this pending exception
    // before the surrounding JavaScript catch has a chance to see it.
    // A TryCatch inside this native callback sees ThrowException immediately.
    // Handlers outside the callback must wait until JavaScript has unwound.
    auto handler = m_impl->currentTryCatch;
    if (handler && handler.value()->m_impl->callbackDepth == g_callbackDepth) {
        captureException();
    }
}

void Isolate::recordHandledException(Escargot::ValueRef* value)
{
    // V8's external TryCatch observes a throwing `then` getter even though
    // the resolution procedure handles it by rejecting the promise.
    setException(value);
    captureException();
    takeException();
}

void Isolate::reportParseError(Local<Context> context, Escargot::ScriptSourceRef* source,
                               Optional<const ScriptOrigin*> origin,
                               const Escargot::ScriptParserRef::InitializeScriptResult& parsed)
{
    // The lexer prefixes its description with the line number. V8
    // carries the location separately on Message, including origin offsets.
    auto* description = parsed.parseErrorMessage;
    std::string prefix = "Line " + std::to_string(parsed.errorLine) + ": ";
    if (description->length() >= prefix.size()) {
        size_t i = 0;
        while (i < prefix.size() && description->charAt(i) == prefix[i])
            ++i;
        if (i == prefix.size())
            description = description->substring(i, description->length());
    }
    auto error = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ErrorObjectRef::Code code,
           Escargot::StringRef* message) -> Escargot::ValueRef* {
            return Escargot::ErrorObjectRef::create(state, code, message);
        },
        parsed.parseErrorCode, description);
    setException(error.isSuccessful() ? error.result : error.error.value());
    if (error.isSuccessful()) {
        std::string text;
        {
            TryCatch formatting(this);
            text = error.result->toStringWithoutException(context->escargotContext())->toStdUTF8String();
        }
        m_impl->exceptionInfo.text = std::move(text);
    }
    auto& info = m_impl->exceptionInfo;
    info.source.parse = std::make_shared<Message::ParseSource>();
    auto& saved = *info.source.parse;
    saved.text.reset(source);
    if (origin) {
        auto& value = *origin.value();
        if (!value.ResourceName().IsEmpty())
            saved.resource.reset(value.ResourceName()->escargotValue());
        if (!value.SourceMapUrl().IsEmpty())
            saved.sourceMap.reset(value.SourceMapUrl()->escargotValue());
        saved.lineOffset = value.LineOffset();
        saved.columnOffset = value.ColumnOffset();
        saved.options = value.Options();
        saved.scriptId = value.ScriptId();
        info.sourceName = value.resourceName();
    }
    if (parsed.errorIndex <= source->length()) {
        info.source.index = parsed.errorIndex;
        info.source.length = std::min(parsed.errorLength, source->length() - parsed.errorIndex);
        info.line = static_cast<int>(parsed.errorLine) + saved.lineOffset;
        info.column = static_cast<int>(parsed.errorIndex - source->lineStart(parsed.errorIndex));
        if (parsed.errorLine == 1)
            info.column += saved.columnOffset;
    }
    dispatchExceptionMessage();
}

void Isolate::setException(Escargot::Evaluator::EvaluatorResult& result)
{
    if (IsExecutionTerminating() && result.error.hasValue() && result.error.value()->isNull()) {
        if (m_impl->currentTryCatch) {
            auto& handler = *m_impl->currentTryCatch.value()->m_impl;
            handler.exception.reset(result.error.value());
            handler.info = {};
            handler.terminated = true;
            handler.canContinue = false;
        }
        return;
    }
    setException(result.error.value());
    auto context = GetCurrentContext();
    if (!context.IsEmpty()) {
        std::string text;
        {
            TryCatch formatting(this);
            text = result.error.value()->toStringWithoutException(context->escargotContext())->toStdUTF8String();
        }
        m_impl->exceptionInfo.text = std::move(text);
    }
    auto& info = m_impl->exceptionInfo;
    if (m_impl->stackTraceLimit && !info.trace) {
        info.trace = errorTrace(context, result.error.value(), m_impl->stackTraceLimit);
        if (!info.trace) {
            auto frames = copyFrames(result.stackTrace, m_impl->stackTraceLimit);
            if (!frames.empty())
                info.trace = captureFrames(std::move(frames));
        }
    }
    for (size_t i = 0; i < result.stackTrace.size(); ++i) {
        auto& first = result.stackTrace[i];
        if (!first.isAssociatedWithJavaScriptCode || first.loc.index == SIZE_MAX)
            continue;
        if (first.srcName)
            info.sourceName = first.srcName->toStdUTF8String();
        if (first.script) {
            info.source.script = std::make_shared<ScriptHolder>(first.script.value());
            info.source.index = first.loc.index;
        }
        info.line = static_cast<int>(first.loc.line);
        info.column = static_cast<int>(first.loc.column) - 1;
        break;
    }
    dispatchExceptionMessage();
}

void Isolate::dispatchExceptionMessage()
{
    captureException();
    auto handler = m_impl->currentTryCatch;
    auto pending = peekException();
    if (pending && g_abortOnUncaughtException && !m_impl->reportingUncaught) {
        // A C++ TryCatch is an external catcher. JavaScript handlers have
        // already run before the evaluator propagates an error here.
        m_impl->reportingUncaught = true;
        bool abort = true;
        if (m_impl->abortOnUncaught) {
            TryCatch reporting(this);
            abort = m_impl->abortOnUncaught.value()(this);
        }
        m_impl->reportingUncaught = false;
        if (abort) {
            std::fprintf(stderr, "Uncaught %s\n", m_impl->exceptionInfo.text.c_str());
            std::abort();
        }
    }
    if ((!handler || handler.value()->IsVerbose()) && pending) {
        Scope isolateScope(this);
        HandleScope handles(this);
        Local<Message> message = exceptionMessage();
        Local<Value> exception = wrapValue(pending.value());
        if (m_impl->messageListeners.empty()) {
            auto text = message->Get()->escargotValue()->asString()->toStdUTF8String();
            int position = message->GetStartPosition();
            if (position >= 0) {
                auto resource = message->GetScriptOrigin().ResourceName();
                auto name = !resource.IsEmpty() && resource->IsString()
                    ? resource->escargotValue()->asString()->toStdUTF8String()
                    : "<unknown>";
                std::printf("%s:%d: %s\n", name.c_str(), position, text.c_str());
            } else {
                std::printf("%s\n", text.c_str());
            }
        }
        auto listeners = m_impl->messageListeners;
        for (const auto& listener : listeners) {
            if (listener.levels & kMessageError) {
                // Listener exceptions must not replace the reported exception.
                TryCatch reporting(this);
                auto data = listener.data ? wrapValue(listener.data->get()) : exception;
                listener.callback(message, data);
            }
        }
    }
    if (handler && m_impl->apiCallDepth == 0)
        takeException();
}

void Isolate::captureException()
{
    if (m_impl->currentTryCatch.has_value() && m_impl->exception.get()) {
        auto& handler = *m_impl->currentTryCatch.value()->m_impl;
        if (handler.captureMessage && m_impl->stackTraceLimit && !m_impl->exceptionInfo.trace)
            m_impl->exceptionInfo.trace = errorTrace(GetCurrentContext(), m_impl->exception.get(), m_impl->stackTraceLimit);
        handler.exception.reset(m_impl->exception.get());
        handler.terminated = false;
        handler.canContinue = true;
        handler.info = handler.captureMessage ? m_impl->exceptionInfo : Impl::ExceptionInfo{};
    }
}

Optional<Escargot::ValueRef*> Isolate::peekException() const
{
    if (m_impl->exception.get() == nullptr) {
        return {};
    }
    return m_impl->exception.get();
}

Optional<Escargot::ValueRef*> Isolate::takeException()
{
    if (!m_impl->exception.get())
        return {};
    m_impl->exceptionInfo = {};
    return m_impl->exception.release();
}

Local<Message> Isolate::exceptionMessage()
{
    if (m_impl->exception.get() == nullptr) {
        return {};
    }
    const auto& info = m_impl->exceptionInfo;
    return makeLocal<Message>(this, info.text, info.sourceName,
                              info.source, info.line, info.column, info.trace);
}

// Serialize host access without transferring the VM's thread-local GC,
// handles or foreground runner. Isolate::Enter still checks the owner.
Locker::Locker(Isolate* isolate)
    : m_isolate(isolate)
{
    auto& impl = *isolate->m_impl;
    impl.lockerMutex.lock();
    ++impl.lockerDepth;
    g_lockerActive.store(true, std::memory_order_relaxed);
}

Locker::~Locker()
{
    auto& impl = *m_isolate->m_impl;
    --impl.lockerDepth;
    impl.lockerMutex.unlock();
}

bool Locker::IsActive()
{
    return g_lockerActive.load(std::memory_order_relaxed);
}

bool Locker::IsLocked(Isolate* isolate)
{
    auto& impl = *isolate->m_impl;
    std::unique_lock<std::recursive_mutex> guard(impl.lockerMutex, std::try_to_lock);
    return guard.owns_lock() && impl.lockerDepth;
}

Unlocker::Unlocker(Isolate* isolate)
    : m_isolate(isolate)
{
    if (!Locker::IsLocked(isolate))
        return;
    auto& impl = *isolate->m_impl;
    m_depth = impl.lockerDepth;
    impl.lockerDepth = 0;
    for (size_t i = 0; i < m_depth; ++i)
        impl.lockerMutex.unlock();
}

Unlocker::~Unlocker()
{
    if (!m_depth)
        return;
    auto& impl = *m_isolate->m_impl;
    for (size_t i = 0; i < m_depth; ++i)
        impl.lockerMutex.lock();
    impl.lockerDepth += m_depth;
}

void Isolate::Enter()
{
    if (ownerThread() != std::this_thread::get_id())
        detail::Failure::fatal(__FILE__, __LINE__, "Isolate entered on a non-owner thread");
    m_impl->previousIsolates.push_back(g_currentIsolate);
    if (!g_currentIsolate)
        g_nativeStackLimit = Escargot::V8Operations::stackLimit();
    Escargot::V8Operations::applyStackLimit(g_nativeStackLimit, m_impl->requestedStackLimit);
    g_currentIsolate = this;
}

void Isolate::Exit()
{
    if (g_currentIsolate != this || m_impl->previousIsolates.empty())
        detail::Failure::fatal(__FILE__, __LINE__, "Cannot exit an isolate that was never entered");
    g_currentIsolate = m_impl->previousIsolates.back();
    m_impl->previousIsolates.pop_back();
    Escargot::V8Operations::applyStackLimit(g_nativeStackLimit, g_currentIsolate ? (*g_currentIsolate)->m_impl->requestedStackLimit : 0);
}

void Isolate::DiscardThreadSpecificMetadata()
{
    // Only the owner enters the VM. Other Locker users leave no thread
    // state here. Never discard active scopes or persistent handles.
    if (!m_impl || ownerThread() != std::this_thread::get_id() || IsInUse())
        return;
    m_impl->previousIsolates.shrink_to_fit();
    m_impl->enteredContexts.shrink_to_fit();
    m_impl->handles.shrink_to_fit();
    m_impl->trimLocalValues();
}

bool Isolate::IsInUse() const
{
    return !m_impl->previousIsolates.empty();
}

ArrayBuffer::Allocator* Isolate::GetArrayBufferAllocator() const
{
    return m_impl->arrayBufferAllocator.get();
}

Isolate::Scope::Scope(Isolate* isolate)
    : m_isolate(isolate)
{
    m_isolate->Enter();
}

Isolate::Scope::~Scope()
{
    m_isolate->Exit();
}

HandleScope::HandleScope(Isolate* isolate)
    : m_isolate(isolate)
    , m_start(isolate->openHandleScope())
{
}

HandleScope::~HandleScope()
{
    m_isolate->closeHandles(m_start);
}

EscapableHandleScope::EscapableHandleScope(Isolate* isolate)
    : m_isolate(isolate)
    , m_start(isolate->openHandleScope())
{
}

EscapableHandleScope::~EscapableHandleScope()
{
    m_isolate->closeHandles(m_start);
}

namespace {

Escargot::ValueRef* ignoreConsoleCall(Escargot::ExecutionStateRef*, Escargot::ValueRef*,
                                      size_t, Escargot::ValueRef**, bool)
{
    // V8's console methods return undefined when no console delegate is installed.
    return Escargot::ValueRef::createUndefined();
}

Escargot::ObjectRef* createConsoleObject(Escargot::ExecutionStateRef* state, bool isContext)
{
    auto* console = Escargot::ObjectRef::create(state);
    const char* methods[] = {
        "debug", "error", "info", "log", "warn", "dir", "dirxml", "table",
        "trace", "group", "groupCollapsed", "groupEnd", "clear", "count",
        "countReset", "assert", "profile", "profileEnd", "time", "timeLog",
        "timeEnd", "timeStamp"
    };
    for (const char* method : methods) {
        auto* name = Escargot::AtomicStringRef::create(state->context(), method, std::strlen(method));
        Escargot::FunctionObjectRef::NativeFunctionInfo info(
            name, ignoreConsoleCall, isContext ? 1 : 0, true, false);
        auto* function = Escargot::FunctionObjectRef::create(state, info);
        console->defineDataProperty(state, name->string(), function, true, true, true);
    }
    if (!isContext) {
        auto* name = Escargot::AtomicStringRef::create(state->context(), "context");
        Escargot::FunctionObjectRef::NativeFunctionInfo info(name, [](Escargot::ExecutionStateRef* state, Escargot::ValueRef*, size_t, Escargot::ValueRef**, bool) -> Escargot::ValueRef* { return createConsoleObject(state, true); }, 1);
        console->defineDataProperty(state, name->string(),
                                    Escargot::FunctionObjectRef::create(state, info), true, true, true);
    }
    return console;
}

} // namespace

Context::Context(Isolate* isolate, Escargot::ContextRef* context)
    : m_isolate(isolate)
    , m_context(context)
{
}

Data* Context::clone() const { return new Context(m_isolate, escargotContext()); }

Local<Context> Context::New(Isolate* isolate, ExtensionConfiguration* extensions,
                            MaybeLocal<ObjectTemplate> shape, MaybeLocal<Value> globalObject,
                            DeserializeInternalFieldsCallback deserialize, MicrotaskQueue* queue)
{
    if (deserialize.callback.unwrap()
        || (queue && queue->m_impl->owner != isolate))
        return {};
    Escargot::OptionalRef<Escargot::ObjectRef> reuse;
    if (!globalObject.IsEmpty()) {
        auto value = globalObject.ToLocalChecked();
        if (value->owner() != isolate || !value->IsObject())
            return {};
        reuse = value->escargotValue()->asObject();
    }
    auto globalTemplate = shape.FromMaybe({});
    auto context = Escargot::ContextRef::create(isolate->escargotVM());
    isolate->registerContext(context.get());
    auto builtins = Escargot::Evaluator::executeWithDeferredSource(context.get(),
                                                                   [](Escargot::ExecutionStateRef* state) -> Escargot::ValueRef* {
                                                                       auto* console = createConsoleObject(state, false);
                                                                       state->context()->globalObject()->defineDataProperty(state,
                                                                                                                            Escargot::StringRef::createFromASCII("console"), console, true, false, true);
                                                                       return console;
                                                                   });
    if (!builtins.isSuccessful()) {
        isolate->setException(builtins);
        return {};
    }
    if (!g_sharedArrayBufferEnabled || isolate->m_impl->perContextSharedArrayBuffer) {
        auto result = Escargot::Evaluator::executeWithDeferredSource(context.get(), [](Escargot::ExecutionStateRef* state) {
            Escargot::V8Operations::exposeSharedArrayBuffer(state, false);
            return Escargot::ValueRef::createUndefined();
        });
        if (!result.isSuccessful()) {
            isolate->setException(result);
            return {};
        }
    }
    if (!globalTemplate.IsEmpty()) {
        auto* objectTemplate = globalTemplate->escargotObjectTemplate();
        auto* instance = objectTemplate->instantiate(context.get());
        auto* global = context->globalObject();
        if (!objectTemplate->installTo(context.get(), global))
            return {};
        global->setExtraData(objectTemplate->instanceExtraData());
        auto result = Escargot::Evaluator::executeWithDeferredSource(context.get(), [](Escargot::ExecutionStateRef* state, Escargot::ObjectRef* instance) -> Escargot::ValueRef* {
                auto* global = state->context()->globalObject();
                global->setObjectPrototype(state, Escargot::V8Operations::templatePrototype(instance));
                return global; }, instance);
        if (!result.isSuccessful()) {
            isolate->setException(result);
            return {};
        }
    }
    Escargot::OptionalRef<Escargot::ObjectTemplateRef> templateRef;
    if (!globalTemplate.IsEmpty())
        templateRef = globalTemplate->escargotObjectTemplate();
    auto attached = Escargot::Evaluator::executeWithDeferredSource(context.get(), [](Escargot::ExecutionStateRef* state, Escargot::OptionalRef<Escargot::ObjectRef> reuse, Escargot::OptionalRef<Escargot::ObjectTemplateRef> shape) -> Escargot::ValueRef* { return Escargot::ValueRef::create(Escargot::V8Operations::attachGlobal(state, reuse, shape)); }, reuse, templateRef);
    if (!attached.isSuccessful()) {
        isolate->setException(attached);
        return {};
    }
    if (!attached.result->asBoolean())
        return {};
    context->globalObjectProxy()->setExtraData(context->globalObject()->extraData());
    auto local = isolate->makeLocal<Context>(isolate, context.get());
    if (queue)
        local->SetMicrotaskQueue(queue);
    ExecutionContextScope scope(isolate, local);
#if defined(ENABLE_WASM)
    if (isolate->m_impl->wasmStreaming && !WasmStreaming::install(local))
        return {};
#endif
    if (!detail::installExtensions(local, extensions, isolate->m_impl->extensionTemplates)) {
        local->DetachGlobal();
        return {};
    }
    return local;
}

MicrotaskQueue* Context::GetMicrotaskQueue()
{
    return m_isolate->m_impl->queueFor(Local<Context>(this));
}

void Context::SetMicrotaskQueue(MicrotaskQueue* queue)
{
    auto& isolate = *m_isolate->m_impl;
    if (queue && queue->m_impl->owner != m_isolate)
        return;
    auto* target = queue ? queue : isolate.defaultQueue.get();
    if (target == GetMicrotaskQueue())
        return;
    auto* context = escargotContext();
    auto& settings = isolate.contextSettings.try_emplace(context, context).first->second;
    if (target == isolate.defaultQueue.get()) {
        settings.queue.reset();
        Escargot::JobQueueRef::setContextQueue(context, {});
    } else {
        settings.queue = target;
        Escargot::JobQueueRef::setContextQueue(context, target->m_impl->queue.get());
    }
}

void Context::Enter()
{
    m_isolate->enterContext(this, true);
}

void Context::Exit()
{
    auto& impl = *m_isolate->m_impl;
    if (impl.enteredContexts.empty() || !impl.enteredContext
        || impl.enteredContext.value()->escargotContext() != escargotContext()) {
        detail::Failure::api("v8::Context::Exit()", "Cannot exit non-entered context");
        return;
    }
    auto& entry = impl.enteredContexts.back();
    impl.currentContext = entry.previous;
    impl.enteredContext = entry.previousEntered;
    // Locals returned by GetCurrentContext remain usable until scope exit.
    if (entry.retained)
        impl.handles.emplace_back(std::move(entry.retained));
    impl.enteredContexts.pop_back();
}

bool Context::HasTemplateLiteralObject(Local<Value> object)
{
    return !object.IsEmpty() && object->owner() == m_isolate
        && Escargot::V8Operations::hasTemplateLiteralObject(escargotContext(), object->escargotValue());
}

Maybe<void> Context::DeepFreeze(DeepFreezeDelegate* delegate)
{
    using Ops = Escargot::V8Operations;
    struct State {
        Isolate* isolate;
        Optional<DeepFreezeDelegate*> delegate;
    } state{ GetIsolate(), delegate ? Optional<DeepFreezeDelegate*>(delegate) : std::nullopt };
    HandleScope scope(state.isolate);
    auto result = detail::evaluate(Local<Context>(this), [&](Escargot::ExecutionStateRef* exec) {
        Ops::deepFreeze(exec, [](Escargot::ObjectRef* object, Ops::HeapVisitor& graph, void* data) {
            if (extraDataMagic(object->extraData()) != kExternalMagic && (usesBufferFields(object) || !internalFieldCount(object)) && !detail::hasNativeWrapper(object))
                return true;
            auto& state = *static_cast<State*>(data);
            if (!state.delegate)
                return false;
            LocalVector<Object> children(state.isolate);
            auto wrapper = state.isolate->wrapValue(object).As<Object>();
            if (!state.delegate.value()->FreezeEmbedderObjectAndGetChildren(wrapper, children))
                return false;
            for (auto child : children) {
                if (child.IsEmpty() || child->owner() != state.isolate)
                    return false;
                graph.internal("embedder", child->escargotValue());
            }
            return true; }, &state);
        return Escargot::ValueRef::createUndefined();
    });
    return result ? JustVoid() : Nothing<void>();
}

Local<Object> Context::Global()
{
    return m_isolate->makeLocal<Object>(globalReceiver(escargotContext()));
}

namespace {
MaybeLocal<Object> makeRemoteObject(Isolate* isolate, Local<ObjectTemplate> shape, bool global, MaybeLocal<Value> globalObject)
{
    if (shape.IsEmpty() || shape->owner() != isolate)
        return {};
    Escargot::OptionalRef<Escargot::ObjectRef> reuse;
    if (!globalObject.IsEmpty()) {
        auto value = globalObject.ToLocalChecked();
        if (!value->IsObject() || value->owner() != isolate)
            return {};
        reuse = value->escargotValue()->asObject();
    }
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty()) {
        auto scratch = Escargot::ContextRef::create(isolate->escargotVM());
        context = isolate->makeLocal<Context>(isolate, scratch.get());
    }
    auto* native = shape->escargotObjectTemplate();
    auto result = detail::evaluate(context, [&](Escargot::ExecutionStateRef* state) -> Escargot::ValueRef* {
        auto object = Escargot::V8Operations::newRemote(state, native, global, reuse);
        if (!object)
            return Escargot::ValueRef::createUndefined();
        object.value()->setExtraData(native->instanceExtraData());
        return object.value();
    });
    if (!result || !result.value()->isObject())
        return {};
    return isolate->makeLocal<Object>(result.value()->asObject());
}
} // namespace

MaybeLocal<Object> Context::NewRemoteContext(Isolate* isolate, Local<ObjectTemplate> shape, MaybeLocal<Value> globalObject)
{
    return makeRemoteObject(isolate, shape, true, globalObject);
}

MaybeLocal<Object> FunctionTemplate::NewRemoteInstance()
{
    return makeRemoteObject(owner(), InstanceTemplate(), false, {});
}

void Context::DetachGlobal()
{
    Escargot::V8Operations::detachGlobal(escargotContext());
}

void Context::SetSecurityToken(Local<Value> token)
{
    if (!token.IsEmpty() && token->owner() == m_isolate)
        Escargot::V8Operations::setSecurityToken(escargotContext(), token->escargotValue());
}

Local<Value> Context::GetSecurityToken()
{
    return m_isolate->wrapValue(Escargot::V8Operations::securityToken(escargotContext()));
}

void Context::UseDefaultSecurityToken()
{
    Escargot::V8Operations::setSecurityToken(escargotContext(), {});
}

void Context::SetAbortScriptExecution(AbortScriptExecutionCallback callback)
{
    auto* target = escargotContext();
    auto& settings = m_isolate->m_impl->contextSettings.try_emplace(target, target).first->second;
    if (!callback) {
        settings.abortScript.reset();
        Escargot::V8Operations::setScriptAbort(target, {});
        return;
    }
    settings.abortScript = callback;
    Escargot::V8Operations::setScriptAbort(target, +[](Escargot::ContextRef* target) {
        auto* isolate = Isolate::GetCurrent();
        if (!isolate || target->vmInstance() != isolate->escargotVM())
            return;
        auto& contexts = isolate->m_impl->contextSettings;
        auto it = contexts.find(target);
        if (it == contexts.end() || !it->second.abortScript)
            return;
        auto callback = it->second.abortScript.value();
        HandleScope handles(isolate);
        auto context = isolate->makeLocal<Context>(isolate, target);
        ExecutionContextScope scope(isolate, context);
        callback(isolate, context); });
}

void Context::AllowCodeGenerationFromStrings(bool allow)
{
    auto& settings = m_isolate->m_impl->contextSettings;
    settings.try_emplace(escargotContext(), escargotContext()).first->second.allowCodeGeneration = allow;
}

bool Context::IsCodeGenerationFromStringsAllowed() const
{
    const auto& settings = m_isolate->m_impl->contextSettings;
    auto it = settings.find(escargotContext());
    return it == settings.end() || it->second.allowCodeGeneration;
}

void Context::SetErrorMessageForWasmCodeGeneration(Local<String> message)
{
#if defined(ENABLE_WASM)
    auto& settings = GetIsolate()->m_impl->contextSettings;
    auto* ctx = escargotContext();
    settings.try_emplace(ctx, ctx).first->second.wasmCodeGenerationError = message.IsEmpty() ? std::string() : message->escargotValue()->asString()->toStdUTF8String();
#endif
}

void Context::SetErrorMessageForCodeGenerationFromStrings(Local<String> message)
{
    auto& settings = m_isolate->m_impl->contextSettings;
    settings.try_emplace(escargotContext(), escargotContext()).first->second.codeGenerationError = message.IsEmpty() ? std::string() : message->escargotValue()->asString()->toStdUTF8String();
}

Context::Scope::Scope(Local<Context> context)
    : m_context(context.get())
    , m_previous(context->GetIsolate()->m_impl->currentContext)
    , m_previousEntered(context->GetIsolate()->m_impl->enteredContext)
{
    m_context->GetIsolate()->enterContext(m_context, false);
}

Context::Scope::~Scope()
{
    m_context->Exit();
    auto& impl = *m_context->GetIsolate()->m_impl;
    if (impl.currentContext != m_previous || impl.enteredContext != m_previousEntered)
        detail::Failure::fatal(__FILE__, __LINE__, "Unbalanced context scope");
}

Script::Script(Escargot::ScriptRef* script)
    : m_script(script)
    , m_code(Escargot::V8Operations::scriptCode(script).get())
{
}

Optional<Value*> Script::valueView()
{
    auto* function = m_function.get();
    if (function)
        return owner()->makeLocal<Function>(function).get();
    auto view = Escargot::V8Operations::scriptFunction(m_script.get(), true);
    if (!view)
        return {};
    return owner()->makeLocal<Function>(view.value()).get();
}

const void* Script::identity() const
{
    if (auto* function = m_function.get())
        return function;
    auto view = Escargot::V8Operations::scriptFunction(m_script.get(), false);
    return view ? static_cast<const void*>(view.value()) : m_script.get();
}

Data* Script::clone() const
{
    return new Script(m_script.get(), m_function.get(), m_code.get());
}

MaybeLocal<Script> Script::Compile(Local<Context> context, Local<String> source,
                                   const ScriptOrigin* origin)
{
    auto* sourceString = source->escargotValue()->asString();
    // Parsed functions retain their source. Use the VM's compressible storage
    // for large scripts so cold source text can be released between calls.
    // Copy UTF-16 code units directly, including unpaired surrogates.
    if (sourceString->length() >= 128 * 1024
        && Escargot::StringRef::isCompressibleStringEnabled()
        && !sourceString->isCompressibleString() && !sourceString->isReloadableString()) {
        auto buffer = sourceString->stringBufferAccessData();
        sourceString = buffer.has8BitContent
            ? Escargot::StringRef::createFromLatin1ToCompressibleString(
                  context->GetIsolate()->escargotVM(),
                  static_cast<const unsigned char*>(buffer.buffer), buffer.length)
            : Escargot::StringRef::createFromUTF16ToCompressibleString(
                  context->GetIsolate()->escargotVM(),
                  static_cast<const char16_t*>(buffer.buffer), buffer.length);
    }
    auto result = CompileSource(context, Escargot::ScriptSourceRef::createFromString(sourceString), origin);
    if (!result.IsEmpty() && sourceString == source->escargotValue()->asString())
        context->GetIsolate()->noteExternalSource(source);
    return result;
}

MaybeLocal<Script> Script::CompileUtf8(Local<Context> context, const char* source,
                                       size_t length, const ScriptOrigin* origin)
{
    return CompileSource(context, PrepareUtf8(context->GetIsolate(), source, length), origin);
}

Escargot::ScriptSourceRef* Script::PrepareUtf8(Isolate* isolate, std::string&& source)
{
    return Escargot::ScriptSourceRef::createFromOwnedUTF8(isolate->escargotVM(), std::move(source));
}

Escargot::ScriptSourceRef* Script::PrepareUtf8(Isolate* isolate, const char* source, size_t length)
{
    void* buffer = Escargot::ScriptSourceRef::allocateUTF8Buffer(length);
    if (length) {
        std::memcpy(buffer, source, length);
    }
    return Escargot::ScriptSourceRef::createFromAlreadyAllocatedUTF8Buffer(
        isolate->escargotVM(), buffer, length);
}

MaybeLocal<Script> Script::CompileSource(Local<Context> context, Escargot::ScriptSourceRef* scriptSource,
                                         const ScriptOrigin* origin)
{
    Isolate* isolate = context->GetIsolate();
    const std::string sourceName = origin == nullptr ? "v8-compat" : origin->resourceName();
    auto parsed = context->escargotContext()->scriptParser()->initializeScript(
        scriptSource, Escargot::StringRef::createFromUTF8(sourceName.data(), sourceName.size()));
    if (!parsed.isSuccessful()) {
        isolate->reportParseError(context, scriptSource, origin ? Optional<const ScriptOrigin*>(origin) : std::nullopt, parsed);
        return {};
    }
    detail::attachScriptOrigin(parsed.script.value(), origin);
    auto script = isolate->makeLocal<Script>(parsed.script.value());
    if (isolate->m_impl->codeListeners)
        isolate->dispatchCodeEvents();
    return script;
}

MaybeLocal<Value> Script::Run(Local<Context> context, Local<Data>)
{
    // The script's origin owns the import options, including on re-entry.
    return Run(context);
}

MaybeLocal<Value> Script::Run(Local<Context> context)
{
    if (context.IsEmpty() || context->GetIsolate() != owner())
        return {};
    if (auto* function = m_function.get()) {
        auto argument = Undefined(owner()).As<Value>();
        return owner()->makeLocal<Function>(function)->Call(context, context->Global(), 1, &argument);
    }
    // A bound script always runs in its creation realm.
    if (m_script.get()->context() != context->escargotContext())
        context = owner()->makeLocal<Context>(owner(), m_script.get()->context());
    Escargot::OptionalRef<Escargot::ByteCodeBlock> code = m_code.get();
    if (!code) {
        auto origin = detail::scriptOrigin(owner(), m_script.get());
        Local<Script> fresh;
        if (!CompileSource(context, m_script.get()->source(), &origin).ToLocal(&fresh))
            return {};
        Escargot::V8Operations::inheritCompileHints(fresh->m_script.get(), m_script.get());
        return fresh->Run(context);
    }
    ApiCallScope callScope(context, ApiCallScope::kNotifyHooks);
    Escargot::V8Activity activity(context->GetIsolate()->escargotVM(), Escargot::V8Activity::Kind::Execute);
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        Escargot::V8Operations::runScript, m_script.get(), code.value());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result);
}

Local<UnboundScript> Script::GetUnboundScript()
{
    if (auto* function = m_function.get()) {
        auto target = Escargot::V8Operations::unboundFunctionTarget(function);
        if (target)
            return owner()->makeLocal<UnboundScript>(m_script.get(), target.value());
        return {};
    }
    return owner()->makeLocal<UnboundScript>(m_script.get());
}

UnboundScript::UnboundScript(Escargot::ScriptRef* script)
    : m_script(script)
{
}

Data* UnboundScript::clone() const
{
    return m_function.get() ? new UnboundScript(m_script.get(), m_function.get()) : new UnboundScript(m_script.get());
}

Escargot::StringRef* UnboundScript::sourceCode() const
{
    return m_script.get() ? m_script.get()->sourceCode() : Escargot::StringRef::emptyString();
}

ScriptCompiler::CachedData::CachedData(const uint8_t* input, int size,
                                       BufferPolicy policy)
    : data(input)
    , length(size)
    , buffer_policy(policy)
{
}

ScriptCompiler::CachedData::~CachedData()
{
    if (buffer_policy == BufferOwned) {
        delete[] data.unwrap();
    }
}

ScriptCompiler::CachedData::CompatibilityCheckResult ScriptCompiler::CachedData::CompatibilityCheck(Isolate*)
{
    // Cache entries produced by this adapter contain UTF-8 source. Their
    // compatibility is independent of the host's machine code and CPU flags.
    if (length < 0 || (length && !data))
        return kLengthMismatch;
    if (!data)
        return kInvalidHeader;
    return Escargot::V8Operations::validCacheSource(data.unwrap(), length) ? kSuccess : kInvalidHeader;
}

ScriptCompiler::ConsumeCodeCacheTask::ConsumeCodeCacheTask(Isolate* isolate, std::unique_ptr<CachedData> data)
    : m_isolate(isolate)
    , m_data(std::move(data))
{
}

ScriptCompiler::ConsumeCodeCacheTask* ScriptCompiler::StartConsumingCodeCache(Isolate* isolate, std::unique_ptr<CachedData> data)
{
    if (!isolate || !data)
        return nullptr;
    return new ConsumeCodeCacheTask(isolate, std::move(data));
}

void ScriptCompiler::ConsumeCodeCacheTask::Run()
{
    detail::CompilationTimer timer(m_elapsed);
    m_valid = m_data->data && m_data->length >= 0
        && Escargot::V8Operations::decodeCacheSource(m_data->data.unwrap(), m_data->length, m_decoded);
}

void ScriptCompiler::ConsumeCodeCacheTask::SourceTextAvailable(Isolate* isolate, Local<String> text, const ScriptOrigin& origin)
{
    // May run concurrently with Run(). Do not retain a local handle, access
    // the decoded data or write to the worker's completion fields here.
    m_sourceLength = isolate == m_isolate && !text.IsEmpty() ? text->Length() : -1;
    m_resourceName = origin.resourceName();
}

bool ScriptCompiler::ConsumeCodeCacheTask::matches(Local<String> text, const ScriptOrigin& origin, const CachedData& data) const
{
    if (!m_valid || text->owner() != m_isolate || data.length != m_data->length || !data.data)
        return false;
    if (m_sourceLength && (*m_sourceLength != text->Length() || m_resourceName != origin.resourceName()))
        return false;
    if (data.data.unwrap() != m_data->data.unwrap()
        && std::memcmp(data.data.unwrap(), m_data->data.unwrap(), data.length))
        return false;
    auto input = text->escargotValue()->asString()->stringBufferAccessData();
    // ASCII entries use the already-owned bytes, avoiding a second copy.
    if (m_decoded.empty()) {
        if (input.length != static_cast<size_t>(data.length))
            return false;
        if (!input.length)
            return true;
        if (input.has8BitContent)
            return std::memcmp(input.buffer, data.data.unwrap(), input.length) == 0;
        return std::equal(data.data.unwrap(), data.data.unwrap() + data.length, static_cast<const char16_t*>(input.buffer));
    }
    if (input.length != m_decoded.size())
        return false;
    if (input.has8BitContent)
        return std::equal(m_decoded.begin(), m_decoded.end(), static_cast<const uint8_t*>(input.buffer));
    return std::memcmp(input.buffer, m_decoded.data(), input.length * sizeof(char16_t)) == 0;
}

ScriptCompiler::Source::Source(Local<String> source, const ScriptOrigin& origin,
                               CachedData* cachedData, ConsumeCodeCacheTask* task)
    : m_source(source)
    , m_origin(origin)
    , m_cachedData(cachedData)
    , m_task(task)
{
    if (!cachedData && task)
        m_cachedData.reset(new CachedData(task->m_data->data.unwrap(), task->m_data->length));
}

uint32_t ScriptCompiler::CachedDataVersionTag()
{
    return UINT32_C(0x45534335);
}

static ScriptCompiler::CachedData* cacheSource(Escargot::StringRef* text)
{
    using CachedData = ScriptCompiler::CachedData;
    // Escargot does not expose V8 bytecode cache blobs. Preserve source bytes
    // so Cobalt's cache path remains correct while recompiling on a cache hit.
    std::string source = text->toStdUTF8String();
    if (source.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return nullptr;
    }
    auto* bytes = new uint8_t[source.size()];
    std::memcpy(bytes, source.data(), source.size());
    return new CachedData(bytes, static_cast<int>(source.size()),
                          CachedData::BufferOwned);
}

ScriptCompiler::CachedData* ScriptCompiler::CreateCodeCache(Local<UnboundScript> script)
{
    return script.IsEmpty() || script->GetId() == UnboundScript::kNoScriptId ? nullptr : cacheSource(script->sourceCode());
}

ScriptCompiler::CachedData* ScriptCompiler::CreateCodeCache(Local<UnboundModuleScript> module)
{
    return module.IsEmpty() ? nullptr : cacheSource(module->sourceCode());
}

ScriptCompiler::CachedData* ScriptCompiler::CreateCodeCacheForFunction(Local<Function> function)
{
    if (function.IsEmpty())
        return nullptr;
    auto location = Escargot::V8Operations::functionInfo(function->escargotValue());
    if (!location.script.hasValue() || location.position != 0)
        return nullptr;
    auto* script = location.script.value();
    auto offset = Escargot::V8Operations::scriptInfo(script).functionBodyOffset;
    auto* source = script->sourceCode();
    if (offset <= 0 || static_cast<size_t>(offset) + 3 > source->length())
        return nullptr;
    return cacheSource(source->substring(offset, source->length() - 3));
}

MaybeLocal<Script> ScriptCompiler::Compile(Local<Context> context, Source* source,
                                           CompileOptions options, NoCacheReason)
{
    if (context.IsEmpty() || !source || source->source_string().IsEmpty() || !CompileOptionsIsValid(options))
        return {};
    detail::CompilationTimer timer(source->m_details.foreground_time_in_microseconds);
    source->checkCache(options);
    Local<Script> script;
    if (!Script::Compile(context, source->source_string(), &source->origin()).ToLocal(&script)
        || !applyCompileOptions(context, script->m_script.get(), options, source->m_compileHint.value_or(nullptr), source->m_hintData.value_or(nullptr)))
        return {};
    return script;
}

void ScriptCompiler::Source::checkCache(CompileOptions options)
{
    if (options == kConsumeCodeCache && m_cachedData) {
        if (m_task) {
            if (m_task->m_elapsed == CompilationDetails::kTimeNotMeasured)
                m_task->Run();
            m_details.background_time_in_microseconds = m_task->m_elapsed;
            m_cachedData->rejected = !m_task->matches(m_source, m_origin, *m_cachedData);
            return;
        }
        std::string text = m_source->escargotValue()->asString()->toStdUTF8String();
        CachedData* data = m_cachedData.get();
        data->rejected = data->length < 0
            || text.size() != static_cast<size_t>(data->length)
            || (!data->data && !text.empty())
            || (!text.empty()
                && std::memcmp(text.data(), data->data.unwrap(), text.size()) != 0);
    }
}

StackFrame::StackFrame(Frame frame)
    : m_frame(std::move(frame))
{
}

Data* StackFrame::clone() const { return new StackFrame(m_frame); }

Local<String> StackFrame::GetFunctionName() const
{
    if (m_frame.functionName.empty())
        return {};
    return String::NewFromUtf8(owner(), m_frame.functionName.c_str()).ToLocalChecked();
}

Local<String> StackFrame::GetScriptName() const
{
    if (m_frame.script) {
        auto info = Escargot::V8Operations::scriptInfo(m_frame.script->get());
        if (info.resource && info.resource.value()->isString())
            return owner()->makeLocal<String>(info.resource.value()->asString());
        return {};
    }
    if (m_frame.scriptName.empty())
        return {};
    return String::NewFromUtf8(owner(), m_frame.scriptName.c_str()).ToLocalChecked();
}

Local<String> StackFrame::GetScriptNameOrSourceURL() const
{
    if (m_frame.script) {
        auto url = owner()->makeLocal<UnboundScript>(m_frame.script->get())->GetSourceURL();
        if (url->IsString())
            return url.As<String>();
    }
    return GetScriptName();
}

Local<String> StackFrame::GetScriptSource() const
{
    if (!m_frame.script)
        return {};
    return owner()->makeLocal<String>(m_frame.script->get()->sourceCode());
}

Local<String> StackFrame::GetScriptSourceMappingURL() const
{
    if (!m_frame.script)
        return {};
    auto map = owner()->makeLocal<UnboundScript>(m_frame.script->get())->GetSourceMappingURL();
    return map->IsString() ? map.As<String>() : Local<String>();
}

int StackFrame::GetScriptId() const
{
    return m_frame.script ? Escargot::V8Operations::scriptInfo(m_frame.script->get()).id : UnboundScript::kNoScriptId;
}

static Location adjustedLocation(Isolate* isolate, const std::shared_ptr<ScriptHolder>& script, int line, int column, int position, bool frame = false)
{
    if (script) {
        if (position >= 0) {
            size_t start = script->get()->source()->lineStart(position);
            if (start <= static_cast<size_t>(position))
                column = position - static_cast<int>(start);
        }
        auto info = Escargot::V8Operations::scriptInfo(script->get());
        if (info.lineOffset || info.columnOffset) {
            if (frame) {
                HandleScope handles(isolate);
                auto url = isolate->makeLocal<UnboundScript>(script->get())->GetSourceURL();
                if (url->IsString())
                    return { line, column };
            }
            if (!line)
                column += info.columnOffset;
            line += info.lineOffset;
        }
    }
    return { line, column };
}

Location StackFrame::GetLocation() const
{
    return adjustedLocation(owner(), m_frame.script, m_frame.line - 1, m_frame.column - 1, m_frame.position, true);
}

Local<String> StackTrace::CurrentScriptNameOrSourceURL(Isolate* isolate)
{
    auto trace = CurrentStackTrace(isolate, 1);
    if (!trace->GetFrameCount())
        return {};
    return trace->GetFrame(isolate, 0)->GetScriptNameOrSourceURL();
}

StackTrace::StackTrace(Capture trace)
    : m_trace(std::move(trace))
{
}

Data* StackTrace::clone() const { return new StackTrace(m_trace); }

Local<StackTrace> StackTrace::CurrentStackTrace(Isolate* isolate, int frameLimit, StackTraceOptions)
{
    std::vector<StackFrame::Frame> frames;
    Local<Context> context = isolate->GetCurrentContext();
    if (g_callbackState.has_value() && frameLimit > 0) {
        frames = copyFrames(g_callbackState.value()->computeStackTrace(Escargot::Evaluator::StackTraceSource::Deferred), frameLimit);
        frames.erase(std::remove_if(frames.begin(), frames.end(),
                                    [](const auto& frame) { return frame.line <= 0; }),
                     frames.end());
    } else if (!context.IsEmpty() && frameLimit > 0) {
        Escargot::Evaluator::executeFunction(
            context->escargotContext(),
            [](Escargot::ExecutionStateRef* state, void* data)
                -> Escargot::ValueRef* {
                *static_cast<std::vector<StackFrame::Frame>*>(data) = copyFrames(state->computeStackTrace(Escargot::Evaluator::StackTraceSource::Deferred), SIZE_MAX);
                return Escargot::ValueRef::createUndefined();
            },
            &frames);
    }
    if (frameLimit > 0 && frames.size() > static_cast<size_t>(frameLimit)) {
        frames.resize(static_cast<size_t>(frameLimit));
    }
    return isolate->makeLocal<StackTrace>(captureFrames(std::move(frames)));
}

Local<StackFrame> StackTrace::GetFrame(Isolate* isolate, uint32_t index) const
{
    if (index >= m_trace->frames.size()) {
        return {};
    }
    return isolate->makeLocal<StackFrame>(m_trace->frames[index]);
}

Message::Message(Isolate* isolate, std::string text, std::string sourceName,
                 Source source, int line, int column,
                 StackTrace::Capture trace, bool uncaught)
    : m_isolate(isolate)
    , m_text(std::move(text))
    , m_sourceName(std::move(sourceName))
    , m_source(std::move(source))
    , m_line(line)
    , m_column(column)
    , m_uncaught(uncaught)
    , m_trace(std::move(trace))
{
}

Data* Message::clone() const { return new Message(*this); }

Local<String> Message::Get() const
{
    return String::NewFromUtf8(m_isolate, (m_uncaught ? "Uncaught " + m_text : m_text).c_str()).ToLocalChecked();
}

ScriptOrigin Message::GetScriptOrigin() const
{
    if (m_source.script)
        return detail::scriptOrigin(m_isolate, m_source.script->get());
    if (m_source.parse) {
        auto& saved = *m_source.parse;
        auto name = saved.resource.get() ? m_isolate->wrapValue(saved.resource.get()) : Undefined(m_isolate).As<Value>();
        auto map = saved.sourceMap.get() ? m_isolate->wrapValue(saved.sourceMap.get()) : Undefined(m_isolate).As<Value>();
        return ScriptOrigin(name, saved.lineOffset, saved.columnOffset, saved.options.IsSharedCrossOrigin(),
                            saved.scriptId, map, saved.options.IsOpaque(), saved.options.IsWasm(), saved.options.IsModule());
    }
    return ScriptOrigin(String::NewFromUtf8(m_isolate, m_sourceName.c_str())
                            .ToLocalChecked());
}

Local<Value> Message::GetScriptResourceName() const
{
    if (m_source.script) {
        auto url = m_isolate->makeLocal<UnboundScript>(m_source.script->get())->GetSourceURL();
        if (url->IsString())
            return url;
    }
    return GetScriptOrigin().ResourceName();
}

Maybe<int> Message::GetLineNumber(Local<Context>) const
{
    if (m_line <= 0)
        return {};
    return Just(adjustedLocation(m_isolate, m_source.script, m_line - 1, m_column, -1).GetLineNumber() + 1);
}

int Message::GetStartColumn() const
{
    return adjustedLocation(m_isolate, m_source.script, m_line - 1, m_column, GetStartPosition()).GetColumnNumber();
}

Maybe<int> Message::GetStartColumn(Local<Context>) const
{
    return m_column >= 0 ? Just(GetStartColumn()) : Nothing<int>();
}

int Message::GetEndColumn() const
{
    int column = GetStartColumn();
    return column < 0 || m_source.length > static_cast<size_t>(INT_MAX - column) ? column : column + static_cast<int>(m_source.length);
}

Maybe<int> Message::GetEndColumn(Local<Context>) const
{
    return m_column >= 0 ? Maybe<int>(GetEndColumn()) : Maybe<int>();
}

bool Message::IsSharedCrossOrigin() const
{
    if (m_source.parse)
        return m_source.parse->options.IsSharedCrossOrigin();
    return m_source.script && ScriptOriginOptions(Escargot::V8Operations::scriptInfo(m_source.script->get()).options).IsSharedCrossOrigin();
}

bool Message::IsOpaque() const
{
    if (m_source.parse)
        return m_source.parse->options.IsOpaque();
    return m_source.script && ScriptOriginOptions(Escargot::V8Operations::scriptInfo(m_source.script->get()).options).IsOpaque();
}

int Message::GetStartPosition() const
{
    return m_source.text() && m_source.index <= INT_MAX ? static_cast<int>(m_source.index) : -1;
}

int Message::GetEndPosition() const
{
    int start = GetStartPosition();
    return start < 0 || m_source.length > static_cast<size_t>(INT_MAX - start) ? start : start + static_cast<int>(m_source.length);
}

MaybeLocal<String> Message::GetSource(Local<Context>) const
{
    auto text = m_source.text();
    if (!text)
        return {};
    return m_isolate->makeLocal<String>(text.value()->string());
}

void Message::PrintCurrentStackTrace(Isolate* isolate, std::ostream& out, PrintCurrentStackTraceFilterCallback filter)
{
    HandleScope scope(isolate);
    auto stack = StackTrace::CurrentStackTrace(isolate, INT_MAX);
    for (int i = 0; i < stack->GetFrameCount(); ++i) {
        HandleScope frameScope(isolate);
        auto frame = stack->GetFrame(isolate, i);
        auto script = frame->GetScriptNameOrSourceURL();
        if (filter && !filter(isolate, script))
            continue;
        out << "    at ";
        auto function = frame->GetFunctionName();
        if (!function.IsEmpty()) {
            if (frame->IsConstructor())
                out << "new ";
            out << function->escargotValue()->asString()->toStdUTF8String() << " (";
        }
        out << (script.IsEmpty() ? "<anonymous>" : script->escargotValue()->asString()->toStdUTF8String())
            << ':' << frame->GetLineNumber() << ':' << frame->GetColumn();
        if (!function.IsEmpty())
            out << ')';
        out << '\n';
    }
}

void Message::PrintCurrentStackTrace(Isolate* isolate, FILE* out)
{
    if (!out)
        return;
    std::ostringstream stream;
    PrintCurrentStackTrace(isolate, stream);
    auto text = stream.str();
    std::fwrite(text.data(), 1, text.size(), out);
}

MaybeLocal<String> Message::GetSourceLine(Local<Context>) const
{
    auto text = m_source.text();
    if (m_line <= 0 || !text)
        return String::Empty(m_isolate);
    return m_isolate->makeLocal<String>(text.value()->sourceLine(m_source.index));
}

Local<StackTrace> Message::GetStackTrace() const
{
    return m_trace ? m_isolate->makeLocal<StackTrace>(m_trace) : Local<StackTrace>();
}

TryCatch::TryCatch(Isolate* isolate)
    : m_isolate(isolate)
    , m_previous(isolate->m_impl->currentTryCatch)
    , m_stackAddress(Escargot::V8Operations::stackAddress())
    , m_impl(new Impl())
{
    m_impl->previousInfo = isolate->m_impl->exceptionInfo;
    m_impl->previousException.reset(isolate->takeException().value_or(nullptr));
    isolate->m_impl->currentTryCatch = this;
}

TryCatch::~TryCatch()
{
    auto& isolate = *m_isolate->m_impl;
    isolate.currentTryCatch = m_previous;
    m_isolate->takeException();
    if (m_rethrow && m_impl->exception.get()) {
        isolate.exception.reset(m_impl->exception.get());
        isolate.exceptionInfo = m_impl->info;
        // During JavaScript execution, a surrounding JS catch may still handle
        // the rethrow before it reaches the next external C++ handler.
        if (m_previous && m_previous.value()->m_impl->callbackDepth == g_callbackDepth)
            m_isolate->captureException();
    } else if (m_impl->previousException.get()) {
        isolate.exception.reset(m_impl->previousException.get());
        isolate.exceptionInfo = m_impl->previousInfo;
    }
}

bool TryCatch::CanContinue() const { return m_impl->canContinue; }
bool TryCatch::HasTerminated() const { return m_impl->terminated; }

bool TryCatch::IsVerbose() const { return m_impl->verbose; }
void TryCatch::SetVerbose(bool verbose) { m_impl->verbose = verbose; }
void TryCatch::SetCaptureMessage(bool capture) { m_impl->captureMessage = capture; }

bool TryCatch::HasCaught() const
{
    return m_impl->exception.get() != nullptr;
}

Local<Value> TryCatch::Exception() const
{
    return HasCaught() ? m_isolate->wrapValue(m_impl->exception.get()) : Local<Value>();
}

Local<v8::Message> TryCatch::Message() const
{
    if (!HasCaught() || HasTerminated() || !m_impl->captureMessage) {
        return {};
    }
    const auto& info = m_impl->info;
    std::string text = info.text;
    auto context = m_isolate->GetCurrentContext();
    if (text.empty() && !context.IsEmpty()) {
        TryCatch formatting(m_isolate);
        text = m_impl->exception.get()->toStringWithoutException(context->escargotContext())->toStdUTF8String();
    }
    return m_isolate->makeLocal<v8::Message>(m_isolate, std::move(text), info.sourceName,
                                             info.source, info.line, info.column, info.trace);
}

MaybeLocal<Value> TryCatch::StackTrace(Local<Context> context) const
{
    return StackTrace(context, Exception());
}

MaybeLocal<Value> TryCatch::StackTrace(Local<Context> context, Local<Value> caught)
{
    if (context.IsEmpty() || caught.IsEmpty() || !caught->IsObject())
        return {};
    auto* isolate = context->GetIsolate();
    TryCatch formatting(isolate);
    auto key = String::NewFromUtf8Literal(isolate, "stack");
    auto object = caught.As<Object>();
    if (!object->Has(context, key).FromMaybe(false))
        return {};
    return object->Get(context, key);
}

void TryCatch::Reset()
{
    if (m_isolate->m_impl->currentTryCatch == this) {
        m_isolate->takeException();
    }
    m_impl->exception.reset(nullptr);
    m_impl->info = {};
    m_impl->terminated = false;
    m_rethrow = false;
}

Local<Value> TryCatch::ReThrow()
{
    m_rethrow = HasCaught();
    return m_rethrow ? Undefined(m_isolate) : Local<Value>();
}

Local<Message> Exception::CreateMessage(Isolate* isolate, Local<Value> exception)
{
    if (exception.IsEmpty())
        return {};
    auto* value = exception->escargotValue();
    for (auto handler = isolate->m_impl->currentTryCatch; handler; handler = handler.value()->m_previous) {
        if (handler.value()->m_impl->exception.get() == value)
            return handler.value()->Message();
    }
    if (isolate->peekException() == value)
        return isolate->exceptionMessage();
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty())
        return {};
    TryCatch formatting(isolate);
    auto text = value->toStringWithoutException(context->escargotContext())->toStdUTF8String();
    return isolate->makeLocal<Message>(isolate, std::move(text), std::string(), Message::Source(),
                                       0, 0, errorTrace(context, value, isolate->m_impl->stackTraceLimit));
}

Maybe<bool> Exception::CaptureStackTrace(Local<Context> context, Local<Object> object)
{
    if (context.IsEmpty() || object.IsEmpty())
        return Nothing<bool>();
    ApiCallScope scope(context);
    auto result = executeWithCaller(context, [&](Escargot::ExecutionStateRef* state) {
        Escargot::V8Operations::captureStack(state, object->escargotValue()->asObject());
        return Escargot::ValueRef::createUndefined();
    });
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return Nothing<bool>();
    }
    return Just(true);
}

Local<StackTrace> Exception::GetStackTrace(Local<Value> exception)
{
    if (exception.IsEmpty() || !exception->IsObject())
        return {};
    auto* isolate = exception->owner();
    auto* value = exception->escargotValue();
    for (auto handler = isolate->m_impl->currentTryCatch; handler; handler = handler.value()->m_previous) {
        auto& caught = *handler.value()->m_impl;
        if (caught.exception.get() == value && caught.info.trace)
            return isolate->makeLocal<StackTrace>(caught.info.trace);
    }
    if (isolate->peekException() == value)
        return isolate->exceptionMessage()->GetStackTrace();
    auto context = isolate->GetCurrentContext();
    auto limit = isolate->m_impl->stackTraceLimit;
    if (auto trace = errorTrace(context, value, limit))
        return isolate->makeLocal<StackTrace>(std::move(trace));
    return {};
}

Local<Value> Exception::Error(Local<String> message, Local<Value> options)
{
    return makeError(message, Isolate::GetCurrent(), Escargot::ErrorObjectRef::None, options);
}

Local<Value> Exception::Error(Local<String> message, Isolate* isolate)
{
    return makeError(message, isolate, Escargot::ErrorObjectRef::None);
}

Local<Value> Exception::TypeError(Local<String> message, Local<Value> options)
{
    return makeError(message, Isolate::GetCurrent(), Escargot::ErrorObjectRef::TypeError, options);
}

Local<Value> Exception::TypeError(Local<String> message, Isolate* isolate)
{
    return makeError(message, isolate, Escargot::ErrorObjectRef::TypeError);
}

Local<Value> Exception::RangeError(Local<String> message, Local<Value> options)
{
    return makeError(message, Isolate::GetCurrent(), Escargot::ErrorObjectRef::RangeError, options);
}

Local<Value> Exception::RangeError(Local<String> message, Isolate* isolate)
{
    return makeError(message, isolate, Escargot::ErrorObjectRef::RangeError);
}

Local<Value> Exception::ReferenceError(Local<String> message, Local<Value> options)
{
    return makeError(message, Isolate::GetCurrent(), Escargot::ErrorObjectRef::ReferenceError, options);
}

Local<Value> Exception::ReferenceError(Local<String> message, Isolate* isolate)
{
    return makeError(message, isolate, Escargot::ErrorObjectRef::ReferenceError);
}

Local<Value> Exception::SyntaxError(Local<String> message, Local<Value> options)
{
    return makeError(message, Isolate::GetCurrent(), Escargot::ErrorObjectRef::SyntaxError, options);
}

Local<Value> Exception::SyntaxError(Local<String> message, Isolate* isolate)
{
    return makeError(message, isolate, Escargot::ErrorObjectRef::SyntaxError);
}

Local<Value> Exception::URIError(Local<String> message, Isolate* isolate)
{
    return makeError(message, isolate, Escargot::ErrorObjectRef::URIError);
}

bool V8::InitializeICUDefaultLocation(const char*, const char* dataFile)
{
    // The engine uses the system ICU data and cannot load a V8 data file.
    return !dataFile || !*dataFile;
}

void V8::InitializeExternalStartupData(const char*)
{
    // Escargot bootstraps its builtins without an external startup blob.
}

bool V8::Initialize()
{
    std::lock_guard<std::mutex> lock(g_platformMutex);
    initializePlatformIfNeeded();
    return true;
}

void V8::InitializePlatform(Platform* platform)
{
    g_v8Platform = platform;
}

void V8::ShutdownPlatform()
{
    g_v8Platform.reset();
}

template <typename T>
static bool parseSeed(std::string_view option, std::atomic<T>& destination)
{
    auto* end = option.data() + option.size();
    T seed;
    auto result = std::from_chars(option.data() + option.find('=') + 1, end, seed);
    if (result.ec != std::errc() || result.ptr != end)
        return false;
    destination = seed;
    return true;
}

static bool applyFlag(std::string flag)
{
    std::replace(flag.begin(), flag.end(), '_', '-');
    if (flag == "--optimize-for-size")
        g_optimizeForSize = true;
    else if (flag.rfind("--random-seed=", 0) == 0)
        return parseSeed(flag, g_randomSeed);
    else if (flag.rfind("--hash-seed=", 0) == 0)
        return parseSeed(flag, g_hashSeed);
    else if (flag == "--abort-on-uncaught-exception")
        g_abortOnUncaughtException = true;
    else if (flag == "--no-abort-on-uncaught-exception" || flag == "--noabort-on-uncaught-exception")
        g_abortOnUncaughtException = false;
    else if (flag == "--reclaim-unmodified-wrappers")
        g_reclaimUnmodifiedWrappers = true;
    else if (flag == "--no-reclaim-unmodified-wrappers" || flag == "--noreclaim-unmodified-wrappers")
        g_reclaimUnmodifiedWrappers = false;
    else if (flag == "--track-gc-object-stats")
        g_trackHeapObjects = true;
    else if (flag == "--no-track-gc-object-stats" || flag == "--notrack-gc-object-stats")
        g_trackHeapObjects = false;
    else if (flag == "--harmony-sharedarraybuffer")
        g_sharedArrayBufferEnabled = true;
    else if (flag == "--no-harmony-sharedarraybuffer" || flag == "--noharmony-sharedarraybuffer")
        g_sharedArrayBufferEnabled = false;
    else if (flag == "--enable-sharedarraybuffer-per-context")
        g_perContextSharedArrayBuffer = true;
    else if (flag == "--no-enable-sharedarraybuffer-per-context" || flag == "--noenable-sharedarraybuffer-per-context")
        g_perContextSharedArrayBuffer = false;
    else if (flag == "--nooptimize-for-size" || flag == "--no-optimize-for-size")
        g_optimizeForSize = false;
    else
        return detail::RuntimeStats::setFlag(flag);
    return true;
}

void V8::SetFlagsFromCommandLine(int* argc, char** argv, bool removeFlags)
{
    if (!argc || !argv || *argc <= 1)
        return;
    std::lock_guard<std::mutex> lock(g_platformMutex);
    int count = 1;
    for (int i = 1; i < *argc; ++i) {
        const bool consumed = argv[i] && applyFlag(argv[i]);
        if (removeFlags && !consumed)
            argv[count++] = argv[i];
    }
    if (removeFlags && count < *argc) {
        argv[count] = nullptr;
        *argc = count;
    }
}

void V8::SetFlagsFromString(const char* flags)
{
    if (flags)
        SetFlagsFromString(flags, std::strlen(flags));
}

void V8::SetFlagsFromString(const char* flags, size_t length)
{
    if (!flags || !length)
        return;
    // Cobalt passes --optimize_for_size and can supply several flags in
    // one call. V8 accepts both underscores and hyphens in flag names.
    std::string options(flags, length);
    constexpr const char* whitespace = " \t\r\n";
    std::lock_guard<std::mutex> lock(g_platformMutex);
    size_t begin = 0;
    while ((begin = options.find_first_not_of(whitespace, begin)) != std::string::npos) {
        const size_t end = options.find_first_of(whitespace, begin);
        applyFlag(options.substr(begin, end - begin));
        begin = end;
    }
}

bool V8::Dispose()
{
    std::unique_lock<std::mutex> lock(g_platformMutex);
    if (g_runtimeUsers != 0) {
        return false;
    }
    if (g_ownsPlatform) {
        Escargot::PlatformLifecycle::finalize();
        g_ownsPlatform = false;
    }
    g_sharedArrayBufferEnabled = true;
    g_trackHeapObjects = false;
    g_perContextSharedArrayBuffer = false;
    g_reclaimUnmodifiedWrappers = true;
    detail::RuntimeStats::resetFlags();
    g_abortOnUncaughtException = false;
    g_dcheckHandler.store({});
    g_entropySource.store({});
    g_randomSeed = 0;
    g_hashSeed = 0;
    g_fatalHandler.store({});
    g_outOfMemoryHandler.store({});
    g_optimizeForSize = false;
    lock.unlock();
    detail::clearExtensions();
    return true;
}

const char* V8::GetVersion()
{
    return Escargot::Globals::version();
}

Local<Primitive> Undefined(Isolate* isolate)
{
    return isolate->makeLocal<Primitive>(Escargot::ValueRef::createUndefined());
}

Local<Primitive> Null(Isolate* isolate)
{
    return isolate->makeLocal<Primitive>(Escargot::ValueRef::createNull());
}

} // namespace v8
