/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "Escargot.h"
#include "V8Operations.h"
#include <unordered_map>
#include "interpreter/ByteCode.h"
#include "runtime/SandBox.h"
#include "parser/CodeBlock.h"
#include "parser/Lexer.h"
#include "parser/Script.h"
#include "parser/ScriptParser.h"
#include "parser/esprima_cpp/esprima.h"
#include "parser/ast/CommonASTData.h"
#include "runtime/Context.h"
#include "runtime/V8SourcePolicy.h"
#include "runtime/V8HostHooks.h"
#if defined(ENABLE_WASM)
#include "wasm.h"
#include "runtime/ThreadLocal.h"
#include "wasm/WASMModuleData.h"
#include "wasm/WASMObject.h"
#include "wasm/WASMOperations.h"
#include "runtime/ExtendedNativeFunctionObject.h"
#endif
#include "runtime/V8UseCounter.h"
#if defined(ESCARGOT_V8_COMPAT)
#include "runtime/V8ErrorStack.h"
#endif
#include "runtime/Environment.h"
#include "runtime/DateObject.h"
#include "runtime/Global.h"
#include "runtime/BigInt.h"
#include "runtime/GlobalObject.h"
#include "runtime/GlobalObjectProxyObject.h"
#include "runtime/VMInstance.h"
#include "runtime/PromiseObject.h"
#include "runtime/ProxyObject.h"
#include "runtime/ArrayObject.h"
#include "runtime/ArrayBufferObject.h"
#include "runtime/ObjectTemplate.h"
#include "runtime/ObjectTemplateAccess.h"
#include "runtime/FunctionTemplate.h"
#include "runtime/KeyedCollectionHashIndex.h"
#include "runtime/MapObject.h"
#include "runtime/SetObject.h"
#include "runtime/WeakMapObject.h"
#include "runtime/WeakSetObject.h"
#include "runtime/RopeString.h"
#include "runtime/RegExpObject.h"
#include "runtime/TypedArrayObject.h"
#include "runtime/NativeFunctionObject.h"
#include "runtime/BoundFunctionObject.h"
#include "runtime/ScriptFunctionObject.h"
#include "runtime/ScriptClassConstructorFunctionObject.h"
#include "runtime/BigInt.h"
#include "runtime/ErrorObject.h"
#include "api/internal/ValueAdapter.h"

#include <gc/gc_mark.h>
#include <simdutf.h>
#include <atomic>
#include <cmath>
#include <limits>
#include <tuple>

namespace Escargot {

V8Operations::WrapperKind V8Operations::wrapperKind(ValueRef* value)
{
    // Decode the public value once before selecting a local wrapper.
    auto v = toImpl(value);
    if (v.isInt32())
        return WrapperKind::Int32;
    if (v.isNumber()) {
        double number = v.asNumber();
        if (number > std::numeric_limits<int32_t>::max() && number <= std::numeric_limits<uint32_t>::max()
            && std::trunc(number) == number)
            return WrapperKind::Uint32;
        return WrapperKind::Number;
    }
    if (v.isBoolean())
        return WrapperKind::Boolean;
    if (v.isString())
        return WrapperKind::String;
    if (v.isSymbol())
        return WrapperKind::Symbol;
    if (v.isBigInt())
        return WrapperKind::BigInt;
    if (!v.isObject())
        return WrapperKind::Primitive;

    // Subclasses may need specialized wrappers, even if they share the
    // structure of an ordinary object. Match only the two exact vtables.
    auto* obj = v.asObject();
    if (obj->hasVTag(Object::g_objectTag) || obj->hasVTag(Object::g_prototypeObjectTag))
        return WrapperKind::PlainObject;
    if (obj->isArrayObject())
        return WrapperKind::Array;
    if (obj->isProxyObject())
        return WrapperKind::Proxy;
    if (obj->isCallable())
        return WrapperKind::Function;
    return WrapperKind::OtherObject;
}

bool V8Operations::isAsyncFunction(ValueRef* value)
{
    auto v = toImpl(value);
    return v.isPointerValue() && v.asPointerValue()->isScriptFunctionObject()
        && v.asPointerValue()->asScriptFunctionObject()->interpretedCodeBlock()->isAsync();
}

struct V8VMData : public gc {
    explicit V8VMData(V8Operations::InterruptHandler interruptHandler)
        : interruptHandler(interruptHandler)
    {
    }
    V8Operations::InterruptHandler interruptHandler;
    bool recordCode = false;
    Vector<ByteCodeBlock*, GCUtil::gc_malloc_allocator<ByteCodeBlock*>> pendingCode;
    struct WeakBuffer {
        Optional<ArrayBufferObject*> target;
        void* operator new(size_t size) { return GC_MALLOC_ATOMIC(size); }
    };
    Vector<WeakBuffer*, GCUtil::gc_malloc_allocator<WeakBuffer*>> buffers;
    GC_word bufferEpoch = 0;
    bool allowAtomicsWait = true;
    bool ownsRandomEngine = false;
    uint64_t randomSeed = 0;
    uint32_t randomSequence = 0;
    bool fixedRandomSeed = false;
    Optional<V8Operations::AsyncWaitCompletion> asyncWaitCompletion;
    Optional<V8Activity::Listener> listener;
    Optional<void*> listenerData;
    Optional<V8Operations::UseCounterCallback> useCounter;
    Optional<V8Operations::WaitCallback> waitCallback;
#if defined(ENABLE_THREADING)
    Optional<Global::WaiterItem*> activeWait; // Protected by Global::g_waiterMutex.
#endif
    Optional<V8Operations::SourcePolicy> policy;
#if defined(ENABLE_WASM)
    Optional<V8Operations::WasmPolicy> wasmPolicy;
    Optional<V8WasmActivity::Listener> wasmRecorder;
    Optional<V8Operations::WasmResolve> wasmResolve;
    Optional<V8Operations::WasmSources*> wasmSources;
    GC_word wasmEpoch = 0;

    Optional<V8Operations::WasmSource*> findWasmSource(const uint8_t* bytes, size_t length)
    {
        if (!wasmSources)
            return nullptr;
        auto& sources = *wasmSources.value();
        if (wasmEpoch != GC_get_gc_no()) {
            wasmEpoch = GC_get_gc_no();
            for (auto it = sources.begin(); it != sources.end();) {
                if (it->second.data.expired())
                    it = sources.erase(it);
                else
                    ++it;
            }
        }
        auto range = sources.equal_range(length);
        for (auto it = range.first; it != range.second; ++it) {
            auto existing = it->second.data.lock();
            if (existing && !memcmp(existing->bytes.data(), bytes, length))
                return &it->second;
        }
        return nullptr;
    }

    void rememberWasmModule(WASMModuleObject* module, const uint8_t* bytes, size_t length)
    {
        // Retain the first script URL for identical wire bytes. The index
        // owns neither the JS module nor the transferable source.
        auto cached = findWasmSource(bytes, length);
        if (cached) {
            if (auto existing = cached->data.lock())
                module->source = std::move(existing);
        }
        if (!module->source) {
            auto data = std::make_shared<WASMModuleData>();
            data->bytes.assign(bytes, bytes + length);
            module->source = std::move(data);
        }
        if (!wasmSources)
            return;
        if (!cached)
            cached = &wasmSources->emplace(length, V8Operations::WasmSource{})->second;
        cached->data = module->source;
        if (!cached->module.get()) {
            cached->module.reset(toRef(module));
            cached->module.setWeak();
        }
    }

    Optional<V8Operations::WasmConstructor> wasmModule;
    Optional<V8Operations::WasmConstructor> wasmInstance;
#endif
    Optional<V8Operations::CreateRealm> createRealm;
    Optional<V8Operations::BeginAllocationSection> beginAllocationSection;
    Optional<V8Operations::WrapperError> wrapperError;
    Optional<V8Operations::StackFormatter> formatter;
    bool formattingStack = false;
    HashSet<PointerValue*, std::hash<PointerValue*>, std::equal_to<PointerValue*>, GCUtil::gc_malloc_allocator<PointerValue*>> keptObjects;

    // Compact only after a collection. The collector clears the stable
    // slots without keeping the buffers or their backing stores alive.
    void pruneBuffers()
    {
        if (bufferEpoch == GC_get_gc_no())
            return;
        bufferEpoch = GC_get_gc_no();
        size_t count = 0;
        for (auto* slot : buffers) {
            if (slot->target)
                buffers[count++] = slot;
        }
        if (count != buffers.size()) {
            buffers.resize(count);
            if (count < buffers.capacity() / 4)
                buffers.shrinkToFit();
        }
    }
};

void V8Operations::setHostHooks(VMInstanceRef* vm, CreateRealm realm, WrapperError error, BeginAllocationSection beginSection)
{
    if (auto data = toImpl(vm)->v8Data()) {
        data->createRealm = realm;
        data->wrapperError = error;
        data->beginAllocationSection = beginSection;
    }
}

void V8Operations::setRandomSeed(VMInstanceRef* vm, uint64_t seed, bool fixed)
{
    if (auto data = toImpl(vm)->v8Data()) {
        data->ownsRandomEngine = true;
        data->randomSeed = seed;
        data->fixedRandomSeed = fixed;
    }
}

V8HostHooks::AllocationSection::AllocationSection(ExecutionState& state)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (data && data->beginAllocationSection)
        m_finish = data->beginAllocationSection.value()();
}

V8HostHooks::AllocationSection::~AllocationSection()
{
    if (m_finish)
        m_finish();
}

Context* V8HostHooks::createShadowRealm(ExecutionState& state)
{
    auto* vm = state.context()->vmInstance();
    auto data = vm->v8Data();
    if (!data || !data->createRealm)
        return new Context(vm);
    auto context = data->createRealm.value()(toRef(&state));
    if (!context || toImpl(context.value())->vmInstance() != vm || toImpl(context.value()) == state.context())
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Cannot create ShadowRealm context");
    return toImpl(context.value());
}

bool V8HostHooks::isWrapperError(ExecutionState& state, Object* object)
{
    auto data = state.context()->vmInstance()->v8Data();
    return data && data->wrapperError && data->wrapperError.value()(toRef(&state), toRef(object));
}

#if defined(ENABLE_WASM)
V8WasmActivity::V8WasmActivity(ExecutionState& state)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (data && data->wasmRecorder) {
        m_active = true;
        m_start = std::chrono::steady_clock::now();
    }
}

void V8WasmActivity::finish(ExecutionState& state, Kind operation, bool succeeded)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (data && data->wasmRecorder) {
        kind = operation;
        success = succeeded;
        duration = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - m_start).count();
        data->wasmRecorder.value()(toRef(&state), *this);
    }
}

void V8Operations::setWasmRecorder(VMInstanceRef* vm, V8WasmActivity::Listener recorder)
{
    if (auto data = toImpl(vm)->v8Data())
        data->wasmRecorder = recorder;
}

void V8Operations::setWasmHooks(VMInstanceRef* vm, WasmPolicy policy, WasmSources& sources)
{
    if (auto data = toImpl(vm)->v8Data()) {
        data->wasmPolicy = policy;
        data->wasmSources = &sources;
    }
}

void V8Operations::setWasmResolver(VMInstanceRef* vm, WasmResolve callback)
{
    if (auto data = toImpl(vm)->v8Data())
        data->wasmResolve = callback;
}

static Value resolveWasmResult(ExecutionState& state, Value, size_t argc, Value* argv, Optional<Object*>)
{
    auto* callee = state.resolveCallee()->asExtendedNativeFunctionObject();
    auto data = state.context()->vmInstance()->v8Data();
    if (data && data->wasmResolve) {
        auto* promise = callee->internalSlot(0).asObject()->asPromiseObject();
        if (data->wasmResolve.value()(toRef(&state), toRef(promise), toRef(argv[0]), callee->internalSlot(1).asBoolean()))
            return Value();
    }
    // The embedder may unregister the callback before the job runs.
    return Object::call(state, callee->internalSlot(2), Value(), argc, argv);
}

void V8HostHooks::wrapWasmResolvers(ExecutionState& state, PromiseReaction::Capability& capability)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (!data || !data->wasmResolve || !capability.m_promise->isPromiseObject())
        return;
    auto wrap = [&](Object* original, bool success) {
        auto* handler = new ExtendedNativeFunctionObjectImpl<3>(state, NativeFunctionInfo(AtomicString(), resolveWasmResult, 1, NativeFunctionInfo::Strict));
        handler->setInternalSlot(0, capability.m_promise);
        handler->setInternalSlot(1, Value(success));
        handler->setInternalSlot(2, original);
        return handler;
    };
    capability.m_resolveFunction = wrap(capability.m_resolveFunction, true);
    capability.m_rejectFunction = wrap(capability.m_rejectFunction, false);
}

void V8Operations::setWasmConstructor(VMInstanceRef* vm, bool module, WasmConstructor callback)
{
    if (auto data = toImpl(vm)->v8Data())
        (module ? data->wasmModule : data->wasmInstance) = callback;
}

bool V8HostHooks::interceptWasmConstructor(ExecutionState& state, bool module, const Value& receiver, size_t argc, Value* argv, Optional<Object*> newTarget, Value& result)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (!data)
        return false;
    auto callback = module ? data->wasmModule : data->wasmInstance;
    if (!callback)
        return false;
    ASSERT(argc == state.argc() && (!argc || argv == state.argv()));
    auto intercepted = callback.value()(toRef(&state), module, toRef(receiver), argc,
                                        newTarget ? OptionalRef<ObjectRef>(toRef(newTarget.value())) : OptionalRef<ObjectRef>());
    if (!intercepted.hasValue())
        return false;
    result = toImpl(intercepted.get());
    return true;
}

void V8HostHooks::checkWasmCodeGeneration(ExecutionState& state)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (data && data->wasmPolicy)
        data->wasmPolicy.value()(toRef(&state), true);
}

Optional<WASMModuleObject*> V8HostHooks::cachedWasmModule(ExecutionState& state, const uint8_t* bytes, size_t length)
{
    auto vm = state.context()->vmInstance()->v8Data();
    if (vm) {
        if (auto entry = vm->findWasmSource(bytes, length)) {
            if (Optional<ObjectRef*> object = entry->module.get())
                return toImpl(object.value())->asWASMModuleObject();
        }
    }
    return nullptr;
}

void V8HostHooks::retainWasmSource(ExecutionState& state, WASMModuleObject* module, const uint8_t* bytes, size_t length)
{
    if (auto vm = state.context()->vmInstance()->v8Data())
        vm->rememberWasmModule(module, bytes, length);
}

bool V8Operations::isWasmModule(ValueRef* value)
{
    return value->isObject() && toImpl(value->asObject())->isWASMModuleObject();
}

bool V8Operations::isWasmMemory(ValueRef* value)
{
    return value->isObject() && toImpl(value->asObject())->isWASMMemoryObject();
}

bool V8Operations::isWasmMemoryBuffer(ArrayBufferRef* value)
{
    return toImpl(value)->isWasmMemoryBuffer();
}

ValueRef* V8Operations::wasmBuffer(ValueRef* value)
{
    return toRef(Value(toImpl(value->asObject())->asWASMMemoryObject()->buffer()));
}

std::shared_ptr<const WASMModuleData> V8Operations::wasmModuleData(ValueRef* value)
{
    auto source = toImpl(value->asObject())->asWASMModuleObject()->source;
    if (source && source->customSectionsOnly)
        return {};
    return source;
}

ValueRef* V8Operations::compileWasm(ExecutionStateRef* state, const std::shared_ptr<const WASMModuleData>& data, bool streamed)
{
    auto& exec = *toImpl(state);
    // The index is isolate-local. Transfers carry only wire bytes, so they
    // can never share a native Walrus handle between stores.
    auto module = WASMOperations::createModule(exec, data->bytes.data(), data->bytes.size(),
                                               streamed ? WASMOperations::CompileMode::Streaming : WASMOperations::CompileMode::Sync);
    if (!module) {
        ErrorObject::throwBuiltinError(exec, ErrorCode::WASMCompileError, ErrorObject::Messages::WASM_CompileError);
        return ValueRef::createUndefined();
    }
    auto* object = new WASMModuleObject(exec, exec.context()->globalObject()->wasmModulePrototype(), module.value());
    auto vm = exec.context()->vmInstance()->v8Data();
    object->source = data;
    if (vm)
        vm->rememberWasmModule(object, data->bytes.data(), data->bytes.size());
    return toRef(Value(object));
}

ErrorObjectRef* V8Operations::wasmError(ExecutionStateRef* state, WasmError code, StringRef* message)
{
    ErrorCode kind = code == WasmError::Compile ? ErrorCode::WASMCompileError : (code == WasmError::Link ? ErrorCode::WASMLinkError : ErrorCode::WASMRuntimeError);
    return toRef(ErrorObject::createError(*toImpl(state), kind, toImpl(message)));
}
#endif

void V8Operations::exposeSharedArrayBuffer(ExecutionStateRef* state, bool enabled)
{
#if defined(ENABLE_THREADING)
    auto& exec = *toImpl(state);
    auto* global = exec.context()->globalObject();
    auto key = ObjectPropertyName(exec.context()->staticStrings().SharedArrayBuffer);
    // Keep the intrinsic available to the C++ API even in a realm that
    // omits the constructor from the global object.
    auto* constructor = global->sharedArrayBuffer();
    if (!enabled) {
        global->deleteOwnProperty(exec, key);
    } else if (!global->hasOwnProperty(exec, key)) {
        global->defineOwnProperty(exec, key, ObjectPropertyDescriptor(constructor, static_cast<ObjectPropertyDescriptor::PresentAttribute>(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    }
#endif
}

void V8Operations::setSourcePolicy(VMInstanceRef* vm, SourcePolicy policy)
{
    if (auto data = toImpl(vm)->v8Data())
        data->policy = policy;
}

bool V8SourcePolicy::isCodeLike(const Value& value)
{
    return value.isObject() && V8Operations::hasFlag(toRef(value.asObject()), V8Operations::TemplateFlag::CodeLike);
}

Value V8SourcePolicy::check(ExecutionState& state, const Value& input, bool function, bool codeLike)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (data && data->policy)
        return toImpl(data->policy.value()(toRef(&state), toRef(input), function, codeLike));
    return input;
}

void VMInstance::trackArrayBuffer(ArrayBufferObject* buffer)
{
    if (!m_v8Data)
        return;
    auto* data = m_v8Data.value();
    data->pruneBuffers();
    auto* slot = new V8VMData::WeakBuffer{ buffer };
    GC_GENERAL_REGISTER_DISAPPEARING_LINK_SAFE(reinterpret_cast<void**>(&slot->target), buffer);
    data->buffers.pushBack(slot);
}

size_t V8Operations::externalMemory(VMInstanceRef* vm)
{
    auto data = toImpl(vm)->v8Data();
    if (!data)
        return 0;
    data->pruneBuffers();
    size_t size = 0;
    for (auto* slot : data->buffers) {
        if (slot->target) {
            auto bytes = slot->target.value()->byteLength();
            if (bytes > SIZE_MAX - size)
                return SIZE_MAX;
            size += bytes;
        }
    }
    return size;
}

size_t V8Operations::bytecodeMemory(VMInstanceRef* vm)
{
    return toImpl(vm)->compiledByteCodeMemorySize();
}

void V8Operations::heapUsage(size_t& capacity, size_t& available)
{
    GC_word bytes, freeBytes;
    GC_get_heap_usage_safe(&bytes, &freeBytes, nullptr, nullptr, nullptr);
    capacity = bytes;
    available = freeBytes;
}

void VMInstance::keepDuringJob(PointerValue* value)
{
    if (m_v8Data)
        m_v8Data->keptObjects.insert(value);
}

void V8Operations::clearKeptObjects(VMInstanceRef* vm)
{
    auto data = toImpl(vm)->v8Data();
    if (data && !data->keptObjects.empty()) {
        // Drop the table itself: cleared buckets may still contain words
        // recognized as roots by the conservative collector.
        decltype(data->keptObjects)().swap(data->keptObjects);
    }
}

bool VMInstance::allowAtomicsWait() const
{
    return !m_v8Data || m_v8Data->allowAtomicsWait;
}

void V8Operations::setAllowAtomicsWait(VMInstanceRef* vm, bool allow)
{
    if (auto data = toImpl(vm)->v8Data())
        data->allowAtomicsWait = allow;
}

void V8Operations::finishIncrementalCollection()
{
    if (GC_is_incremental_mode() && !GC_is_disabled()) {
        while (GC_collect_a_little()) {}
        GC_invoke_finalizers();
    }
}

void V8Operations::collectWithoutStackForTesting()
{
    if (GC_is_disabled() || GC_get_mark_stack_func() || GC_get_push_other_roots() || GC_get_finalizer_notifier()) {
        Memory::gc();
        return;
    }

    // The detached embedder has no roots in registers or on the stack.
    // Defer finalizers until ordinary scanning is restored, since a
    // destructor can allocate and trigger another collection.
    int onDemand = GC_get_finalize_on_demand();
    GC_set_finalize_on_demand(1);
    GC_register_mark_stack_func([]() {});
    GC_gcollect_and_unmap();
    GC_register_mark_stack_func(nullptr);
    GC_set_finalize_on_demand(onDemand);
    if (!onDemand)
        GC_invoke_finalizers();
}

void V8Operations::accountEmbedderAllocation(VMInstanceRef* vm, size_t bytes)
{
    auto* instance = toImpl(vm);
    instance->collectGarbageForExternalAllocation(bytes);
    instance->accountExternalAllocation(bytes);
}

void V8Operations::setActivityListener(VMInstanceRef* vm, V8Activity::Listener listener, void* data)
{
    if (auto entry = toImpl(vm)->v8Data()) {
        entry->listener = listener;
        entry->listenerData = data;
    }
}

V8Activity::V8Activity(Context* context, Kind kind)
    : V8Activity(toRef(context->vmInstance()), kind)
{
}

V8Activity::V8Activity(VMInstanceRef* vm, Kind kind)
    : m_vm(vm)
    , m_kind(kind)
{
    auto data = toImpl(vm)->v8Data();
    if (data && data->listener && data->listenerData) {
        m_active = data->listener.value()(data->listenerData.value(), kind, true, 0);
        if (m_active)
            m_start = Clock::now();
    }
}

V8Activity::~V8Activity()
{
    if (!m_active)
        return;
    auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - m_start);
    auto data = toImpl(m_vm)->v8Data();
    if (data && data->listener && data->listenerData)
        data->listener.value()(data->listenerData.value(), m_kind, false, elapsed.count());
}

void V8Operations::setUseCounterCallback(VMInstanceRef* vm, UseCounterCallback callback)
{
    if (auto data = toImpl(vm)->v8Data())
        data->useCounter = callback;
}

void V8UseCounter::count(ExecutionState& state, Feature feature)
{
    auto* vm = state.context()->vmInstance();
    if (auto data = vm->v8Data()) {
        if (data->useCounter)
            data->useCounter.value()(toRef(vm), feature);
    }
}

void V8UseCounter::countParse(Context* context, InterpretedCodeBlock* block)
{
    auto* vm = context->vmInstance();
    auto data = vm->v8Data();
    if (!data || !data->useCounter || block->m_v8EagerFunction
        || block->isOneExpressionOnlyVirtualArrowFunctionExpression() || block->isFunctionBodyOnlyVirtualArrowFunctionExpression())
        return;

    // Report each language mode once per parse. Include the bodies V8
    // parses eagerly here. Escargot still compiles those bodies lazily.
    bool strict = block->isStrict();
    bool sloppy = (block->hasDynamicSourceCode() && !block->isClassConstructor()) || (!strict && block->isKindOfFunction());
    std::vector<InterpretedCodeBlock*> pending{ block };
    while (!pending.empty() && !(strict && sloppy)) {
        auto* current = pending.back();
        pending.pop_back();
        strict |= current->isStrict() || current->m_v8ContainsClass;
        if (!current->hasChildren())
            continue;
        for (size_t i = 0; i < current->children().size(); ++i) {
            auto* child = current->childBlockAt(i);
            if (child->m_v8EagerFunction)
                pending.push_back(child);
            if (!current->isStrict() && !child->isPrivateClassContext() && !child->isArrowFunctionExpression())
                sloppy = true;
        }
    }
    if (sloppy)
        data->useCounter.value()(toRef(vm), kSloppyMode);
    if (strict && data->useCounter)
        data->useCounter.value()(toRef(vm), kStrictMode);
    if (block == block->script()->topCodeBlock() && block->script()->hasCompileAllDirective() && data->useCounter)
        data->useCounter.value()(toRef(vm), kCompileHintsMagicAll);
}

void V8Operations::setWaitCallback(VMInstanceRef* vm, WaitCallback callback)
{
    if (auto data = toImpl(vm)->v8Data())
        data->waitCallback = callback;
}

void V8Operations::wakeWaiter(void* item)
{
#if defined(ENABLE_THREADING)
    auto* waiter = static_cast<Global::WaiterItem*>(item);
    std::lock_guard<std::mutex> lock(waiter->m_waiter->m_mutex);
    waiter->m_cancelled = true;
    waiter->m_conditionVariable.notify_one();
#endif
}

#if defined(ENABLE_THREADING)
namespace {
using WaitEvent = V8Operations::WaitEvent;

class ActiveWait {
public:
    ActiveWait(V8VMData* data, Global::WaiterItem* item)
        : m_data(data)
    {
        std::lock_guard<std::mutex> lock(Global::g_waiterMutex);
        m_previous = data->activeWait;
        data->activeWait = item;
    }
    ~ActiveWait()
    {
        std::lock_guard<std::mutex> lock(Global::g_waiterMutex);
        m_data->activeWait = m_previous;
    }

private:
    V8VMData* m_data;
    Optional<Global::WaiterItem*> m_previous;
};

WaitEvent suspendWaiter(ExecutionState& state, ArrayBuffer* buffer, size_t offset, TypedArrayType type,
                        int64_t expected, double timeout, const std::shared_ptr<Global::WaiterItem>& item)
{
    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::duration<double, std::milli>;
    auto* vm = state.context()->vmInstance();
    auto& list = *item->m_waiter;
    std::unique_lock<std::mutex> lock(list.m_mutex);
    auto actual = buffer->getValueFromBuffer(state, offset, type);
    if ((actual.isBigInt() ? actual.asBigInt()->toInt64() : actual.toInt32(state)) != expected)
        return WaitEvent::NotEqual;

    auto now = Clock::now();
    auto deadline = Clock::time_point::max();
    if (Milliseconds(timeout) < deadline - now)
        deadline = now + std::chrono::duration_cast<Clock::duration>(Milliseconds(timeout));
    list.m_waiterList.push_back(item);
    auto ready = [&] { return item->m_notified || item->m_cancelled || vm->interruptPending(); };
    WaitEvent result = WaitEvent::Timeout;
    while (true) {
        if (deadline == Clock::time_point::max())
            item->m_conditionVariable.wait(lock, ready);
        else if (!item->m_conditionVariable.wait_until(lock, deadline, ready))
            break;
        if (vm->interruptPending()) {
            // The interrupt callback may itself wake this waiter.
            lock.unlock();
            try {
                vm->handleInterrupt(state);
            } catch (const VMInstance::ExecutionTerminated&) {
                result = WaitEvent::Terminated;
            }
            lock.lock();
            if (result == WaitEvent::Terminated)
                break;
        }
        if (item->m_cancelled || item->m_notified) {
            result = item->m_cancelled ? WaitEvent::Stopped : WaitEvent::Woken;
            break;
        }
    }
    auto& waiters = list.m_waiterList;
    waiters.erase(std::remove(waiters.begin(), waiters.end(), item), waiters.end());
    return result;
}
} // namespace

Value V8HostHooks::atomicsWait(ExecutionState& state, V8VMData& data, ArrayBuffer* buffer, size_t offset, const Value& value, double timeout)
{
    auto item = std::make_shared<Global::WaiterItem>(state.context(), Global::waiter(buffer->data() + offset));
    int64_t expected = value.isBigInt() ? value.asBigInt()->toInt64() : value.toInt32(state);
    auto type = value.isBigInt() ? TypedArrayType::BigInt64 : TypedArrayType::Int32;
    auto notify = [&](WaitEvent event) -> std::shared_ptr<void> {
        if (!data.waitCallback)
            return {};
        return data.waitCallback.value()(toRef(&state), event, toRef(Value(buffer)), offset, expected, timeout, item.get());
    };
    // Neither callback runs under a waiter lock. The start callback may
    // signal the handle before the initial atomic comparison.
    auto handle = notify(WaitEvent::Start);
    WaitEvent event;
    {
        ActiveWait active(&data, item.get());
        event = suspendWaiter(state, buffer, offset, type, expected, timeout, item);
    }
    notify(event);
    if (event == WaitEvent::Terminated)
        throw VMInstance::ExecutionTerminated{};
    auto& strings = state.context()->staticStrings();
    if (event == WaitEvent::NotEqual)
        return Value(strings.lazyNotEqual().string());
    return Value(event == WaitEvent::Timeout ? strings.lazyTimedOut().string() : strings.lazyOk().string());
}
#endif

void V8Operations::setAsyncWaitCompletion(VMInstanceRef* vm, AsyncWaitCompletion completion)
{
    if (auto data = toImpl(vm)->v8Data())
        data->asyncWaitCompletion = completion;
}

std::function<void()> V8HostHooks::asyncWaitCompletion(ExecutionState& state)
{
    auto data = state.context()->vmInstance()->v8Data();
    if (data && data->asyncWaitCompletion)
        return data->asyncWaitCompletion.value()();
    return {};
}

void V8Operations::cancelAsyncWaiters(VMInstanceRef* vm)
{
#if defined(ENABLE_THREADING)
    toImpl(vm)->cancelAsyncWaiters();
#endif
}

void V8Operations::installInterruptHandler(VMInstanceRef* vm, InterruptHandler handler, void* data)
{
    toImpl(vm)->setV8Data(new V8VMData(handler));
    toImpl(vm)->installInterruptHandler([](void* data, ExecutionState& state) {
        auto hooks = state.context()->vmInstance()->v8Data();
        return hooks && hooks->interruptHandler(data, toRef(&state));
    },
                                        data);
}

void V8Operations::removeInterruptHandler(VMInstanceRef* vm)
{
    toImpl(vm)->removeInterruptHandler();
    toImpl(vm)->m_allocationSampler.reset();
    toImpl(vm)->setV8Data(nullptr);
}

void V8Operations::requestInterrupt(VMInstanceRef* vm, bool wakeWaiters)
{
    auto* native = toImpl(vm);
    native->requestInterrupt();
    if (!wakeWaiters)
        return;
#if defined(ENABLE_THREADING)
    // Serialize registration and lock the same mutex as the wait predicate
    // so an interrupt between the predicate and sleep cannot be lost.
    std::lock_guard<std::mutex> registration(Global::g_waiterMutex);
    auto data = native->v8Data();
    if (data && data->activeWait) {
        auto* item = data->activeWait.value();
        std::lock_guard<std::mutex> lock(item->m_waiter->m_mutex);
        item->m_conditionVariable.notify_one();
    }
#endif
}

void V8Operations::preserveErrorStack(VMInstanceRef* vm, bool preserve)
{
    toImpl(vm)->setPreserveErrorStack(preserve);
}

int V8Operations::nextStackTraceId()
{
    static std::atomic<int> next{ 1 };
    return next.fetch_add(1, std::memory_order_relaxed);
}

void V8Operations::setErrorCause(ExecutionStateRef* state, ErrorObjectRef* error, ValueRef* options)
{
    installErrorCause(*toImpl(state), toImpl(error), toImpl(options));
}

int V8Operations::stackTraceId(ErrorObjectRef* error)
{
    auto trace = toImpl(error)->stackTraceData();
    if (!trace)
        return 0;
    if (!trace->embedderTraceId)
        trace->embedderTraceId = nextStackTraceId();
    return trace->embedderTraceId;
}

GCManagedVector<Evaluator::StackTraceData> V8Operations::errorFrames(ContextRef* context, ErrorObjectRef* error, size_t limit)
{
    auto trace = toImpl(error)->stackTraceData();
    if (!trace || !limit)
        return {};
    size_t count = 0;
    for (size_t i = 0; i < trace->gcValues.size() && count < limit; ++i) {
        if (trace->nonGCValues[i].byteCodePosition != SIZE_MAX)
            ++count;
    }
    GCManagedVector<Evaluator::StackTraceData> result(count);
    size_t index = 0;
    for (size_t i = 0; i < trace->gcValues.size() && index < count; ++i) {
        size_t pc = trace->nonGCValues[i].byteCodePosition;
        if (pc == SIZE_MAX)
            continue;
        auto* block = trace->gcValues[i].byteCodeBlock;
        auto* code = block->codeBlock();
        ByteCodeLOCData data;
        auto loc = block->computeNodeLOCFromByteCode(toImpl(context), pc, code, &data);
        auto& frame = result[index++];
        frame.script = toRef(code->script());
        frame.srcName = toRef(code->script()->srcName());
        frame.functionName = toRef(code->functionName().string());
        frame.loc.index = loc.index;
        frame.loc.line = loc.line;
        frame.loc.column = loc.column;
        frame.isAssociatedWithJavaScriptCode = true;
        frame.isEval = code->isEvalCode();
    }
    return result;
}

void V8Operations::useV8SourcePositions(ContextRef* context)
{
    toImpl(context)->m_v8SourcePositions = true;
}

bool V8Operations::copyNumericArray(ContextRef* context, ObjectRef* source, void* destination, uint32_t maxLength, NumericBuffer type)
{
    auto* object = toImpl(source);
    if (!object->isArrayObject())
        return false;
    auto* array = object->asArrayObject();
    auto* ctx = toImpl(context);
    ExecutionState state(ctx);
    uint32_t length = static_cast<uint32_t>(array->length(state));
    if (!length)
        return true;
    if (length > maxLength || !destination || !array->isFastModeArray() || !array->isExtensible(state)
        || array->rawInternalPrototypeObject().unwrap() != ctx->globalObject()->arrayPrototype())
        return false;

    // Read own storage only. Neither prototype lookups nor numeric
    // coercion of objects can run here. Leave the buffer intact on failure.
    for (uint32_t i = 0; i < length; ++i) {
        if (!array->getFastModeValue(i).isNumber())
            return false;
    }
    for (uint32_t i = 0; i < length; ++i) {
        Value number = array->getFastModeValue(i);
        switch (type) {
        case NumericBuffer::Int32:
            static_cast<int32_t*>(destination)[i] = number.toInt32(state);
            break;
        case NumericBuffer::Uint32:
            static_cast<uint32_t*>(destination)[i] = number.toUint32(state);
            break;
        case NumericBuffer::Float:
            static_cast<float*>(destination)[i] = static_cast<float>(number.asNumber());
            break;
        case NumericBuffer::Double:
            static_cast<double*>(destination)[i] = number.asNumber();
            break;
        }
    }
    return true;
}

bool V8Operations::hasTemplateLiteralObject(ContextRef* context, ValueRef* value)
{
    Value candidate = toImpl(value);
    if (!candidate.isObject() || !candidate.asObject()->isArrayObject())
        return false;
    auto* array = candidate.asObject();
    // The template site array is frozen, so its original prototype identifies its realm.
    return array->hasRareData() && array->rareData()->m_isTemplateLiteral
        && array->rawInternalPrototypeObject().unwrap() == toImpl(context)->globalObject()->arrayPrototype();
}

bool V8Operations::isPackedArray(ObjectRef* object)
{
    auto* array = toImpl(object)->asArrayObject();
    if (!array->isFastModeArray())
        return false;
    for (uint32_t i = 0; i < array->fastModeArrayLength(); ++i) {
        if (array->getFastModeValue(i).isEmpty())
            return false;
    }
    return true;
}

bool V8Operations::isIteratorObject(ObjectRef* object)
{
    return toImpl(object)->isIteratorObject();
}

bool V8Operations::isGeneratorObject(ValueRef* value)
{
    auto v = toImpl(value);
    return v.isPointerValue() && (v.asPointerValue()->isGeneratorObject() || v.asPointerValue()->isAsyncGeneratorObject());
}

BigIntRef* V8Operations::toBigInt(ExecutionStateRef* state, ValueRef* value)
{
    return toRef(toImpl(value).toBigInt(*toImpl(state)));
}

StringRef* V8Operations::functionToString(ExecutionStateRef* state, ValueRef* function)
{
    return toRef(FunctionObject::functionToString(*toImpl(state), toImpl(function)).asString());
}

// Diagnostic formatting must not invoke getters, interceptors or proxy traps.
static Value dataProperty(ExecutionState& state, Object* object, const ObjectPropertyName& name)
{
    Optional<Object*> current = object;
    while (current && !current.value()->isProxyObject()) {
        auto* holder = current.value();
        auto result = holder->Object::getOwnProperty(state, name);
        if (result.hasValue()) {
            if (!result.isDataProperty() || result.isDataAccessorProperty()) {
                return Value();
            }
            return result.value(state, holder);
        }
        current = holder->rawInternalPrototypeObject();
    }
    return Value();
}

bool V8Operations::validCacheSource(const uint8_t* bytes, size_t length)
{
    return simdutf::validate_utf8(reinterpret_cast<const char*>(bytes), length);
}

bool V8Operations::decodeCacheSource(const uint8_t* bytes, size_t length, std::u16string& output)
{
    output.clear();
    auto* input = reinterpret_cast<const char*>(bytes);
    if (simdutf::validate_ascii(input, length))
        return true;
    output.resize(length);
    size_t written = simdutf::convert_utf8_to_utf16(input, length, &output[0]);
    output.resize(written);
    return written != 0;
}

void V8Operations::clearCaches(VMInstanceRef* vm)
{
    // Keep the global symbol registry and code cache alive across JS calls.
    auto* instance = toImpl(vm);
    instance->m_regexpCache->clear();
    instance->m_jsonStructureCache = nullptr;
}

std::string V8Operations::defaultLocale(VMInstanceRef* vm)
{
#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
    auto locale = toImpl(vm)->locale();
    std::replace(locale.begin(), locale.end(), '_', '-');
    return locale;
#else
    return {};
#endif
}

void V8Operations::refreshLocale(VMInstanceRef* vm)
{
#if defined(ENABLE_ICU)
    toImpl(vm)->setLocale(nullptr);
#endif
}

int V8Operations::stackTraceLimit(ExecutionStateRef* state)
{
    auto& exec = *toImpl(state);
    auto* error = exec.context()->globalObject()->error();
    Value limit = dataProperty(exec, error, ObjectPropertyName(exec, String::fromASCII("stackTraceLimit")));
    if (!limit.isNumber())
        return 10;
    double number = limit.asNumber();
    if (!(number > 0))
        return 0;
    return number >= INT_MAX ? INT_MAX : static_cast<int>(number);
}

static String* errorDetail(ExecutionState& state, Object* object)
{
    auto& names = state.context()->staticStrings();
    Value name = dataProperty(state, object, names.name);
    Value message = dataProperty(state, object, names.message);
    String* type = name.isString() ? name.asString() : String::fromASCII("Error");
    if (!message.isString() || !message.asString()->length()) {
        return type;
    }
    if (!type->length()) {
        return message.asString();
    }
    StringBuilder builder;
    builder.appendString(type);
    builder.appendString(": ");
    builder.appendString(message.asString());
    return builder.finalize(&state);
}

ValueRef* V8Operations::stackHeader(ExecutionStateRef* state, ObjectRef* object)
{
    return toRef(errorDetail(*toImpl(state), toImpl(object)));
}

struct V8StackDetails : public gc {
    struct Frame {
        Optional<FunctionObject*> function;
        Value receiver;
        bool constructor;
    };
    Vector<Frame, GCUtil::gc_malloc_allocator<Frame>> frames;
    Value formatted{ Value::EmptyValue };
    size_t start = 0;
    size_t count = 0;
};

void V8Operations::setStackFormatter(VMInstanceRef* vm, StackFormatter formatter)
{
    if (auto data = toImpl(vm)->v8Data())
        data->formatter = formatter;
}

static Optional<StackTraceData*> findCapturedStack(Value receiver, Optional<Object*>& owner)
{
    if (!receiver.isObject())
        return nullptr;
    owner = receiver.asObject();
    while (owner && !owner->isProxyObject()) {
        if (owner->isErrorObject())
            return owner->asErrorObject()->stackTraceData();
        if (owner->hasExtendedExtraData() && owner->ensureExtendedExtraData()->m_capturedStack)
            return owner->ensureExtendedExtraData()->m_capturedStack;
        owner = owner->rawInternalPrototypeObject();
    }
    return nullptr;
}

static Value setCapturedStack(ExecutionState&, Value receiver, size_t argc, Value* argv, Optional<Object*>)
{
    Optional<Object*> owner;
    auto trace = findCapturedStack(receiver, owner);
    if (trace && trace->v8Details) {
        auto* details = trace->v8Details.value();
        details->formatted = argc ? argv[0] : Value();
        details->frames.clear();
    }
    return Value();
}

OptionalRef<StringRef> V8Operations::stackMethodName(ObjectRef* receiver, FunctionObjectRef* callee, StringRef* functionName)
{
    OptionalRef<StringRef> found;
    Optional<Object*> current = toImpl(receiver);
    while (current && !current->isProxyObject()) {
        auto* holder = current.value();
        if (holder->isGlobalObjectProxyObject()) {
            current = holder->asGlobalObjectProxyObject()->target().unwrap();
            continue;
        }
        auto* shape = holder->structure();
        for (size_t i = 0; i < shape->propertyCount(); ++i) {
            if (shape->isIndexProperty(i) || !shape->propertyDescriptor(i).isPlainDataProperty()
                || Value(holder->m_values[i]) != Value(toImpl(callee)))
                continue;
            auto key = shape->nonIndexPropertyName(i).toValue();
            if (!key.isString())
                continue;
            if (key.asString()->equals(toImpl(functionName)))
                return functionName;
            if (!shape->propertyDescriptor(i).isEnumerable())
                continue;
            if (found)
                return nullptr;
            found = toRef(key.asString());
        }
        current = holder->rawInternalPrototypeObject();
    }
    return found;
}

static Value getCapturedStack(ExecutionState& state, Value receiver, size_t, Value*, Optional<Object*>)
{
    Optional<Object*> owner;
    auto trace = findCapturedStack(receiver, owner);
    if (!trace || !trace->v8Details || !owner)
        return Value();
    auto* details = trace->v8Details.value();
    if (!details->formatted.isEmpty())
        return details->formatted;
    auto* context = state.context();
    auto data = context->vmInstance()->v8Data();
    if (!data || !data->formatter)
        return errorDetail(state, owner.value());

    GCManagedVector<V8Operations::CallSite> sites(details->count);
    bool strict = false;
    size_t index = 0;
    for (size_t i = details->start; i < trace->gcValues.size() && index < sites.size(); ++i) {
        size_t pc = trace->nonGCValues[i].byteCodePosition;
        if (pc == SIZE_MAX)
            continue;
        auto* block = trace->gcValues[i].byteCodeBlock;
        auto* code = block->codeBlock();
        if (code->context() != context)
            continue;
        auto& saved = details->frames[i];
        auto& site = sites[index++];
        ByteCodeLOCData locData;
        auto loc = block->computeNodeLOCFromByteCode(context, pc, code, &locData);
        auto& frame = site.frame;
        frame.script = toRef(code->script());
        frame.srcName = toRef(code->script()->srcName());
        frame.functionName = toRef(code->functionName().string());
        frame.loc.index = loc.index;
        frame.loc.line = loc.line;
        frame.loc.column = loc.column;
        frame.isAssociatedWithJavaScriptCode = true;
        frame.isEval = code->isEvalCode();
        frame.isFunction = saved.function.hasValue();
        if (saved.function) {
            auto start = code->functionStart();
            site.enclosingLine = static_cast<int>(start.line);
            site.enclosingColumn = static_cast<int>(start.column) + 1;
        }
        frame.isConstructor = saved.constructor;
        if (saved.function) {
            auto* debugName = V8Operations::functionName(toRef(&state), toRef(saved.function.value()), V8Operations::FunctionName::Debug);
            if (debugName->isString())
                frame.functionName = debugName->asString();
        }
        if (saved.receiver.isObject()) {
            auto* object = saved.receiver.asObject();
            site.topLevel = !saved.constructor && (object->isGlobalObjectProxyObject() || object->isGlobalObject());
            if (!saved.constructor && !site.topLevel && !object->isProxyObject())
                site.typeName = toRef(object->constructorName(state, false));
            if (saved.function)
                site.methodName = V8Operations::stackMethodName(toRef(object), toRef(saved.function.value()), frame.functionName);
        } else {
            site.topLevel = saved.receiver.isUndefinedOrNull();
        }
        // A strict frame hides both itself and its callers from the
        // getFunction() and getThis() reflection APIs.
        strict |= code->isStrict();
        if (!strict) {
            if (saved.function)
                frame.callee = toRef(saved.function.value());
            site.receiver = toRef(saved.receiver);
        }
    }
    struct FormatScope {
        bool& active;
        bool previous;
        explicit FormatScope(bool& active)
            : active(active)
            , previous(active)
        {
            active = true;
        }
        ~FormatScope() { active = previous; }
    } scope(data->formattingStack);
    Value result = toImpl(data->formatter.value()(toRef(&state), toRef(owner.value()), toRef(context->globalObject()->error()), sites, scope.previous));
    if (!scope.previous) {
        details->formatted = result;
        details->frames.clear();
    }
    return result;
}

void V8ErrorStack::install(ExecutionState& state, Object* target, Optional<FunctionObject*> skip)
{
    auto* ctx = state.context();
    if (!target->isExtensible(state))
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Cannot define property stack, object is not extensible");
    auto name = ObjectPropertyName(ctx->staticStrings().stack);
    auto current = target->getOwnProperty(state, name);
    if (current.hasValue() && !current.isConfigurable())
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Cannot redefine property: stack");
    auto empty = AtomicString::fromLiteral(state, "");
    JSGetterSetter accessors(
        new NativeFunctionObject(state, NativeFunctionInfo(empty, getCapturedStack, 0, NativeFunctionInfo::Strict)),
        new NativeFunctionObject(state, NativeFunctionInfo(empty, setCapturedStack, 1, NativeFunctionInfo::Strict)));
    target->defineOwnPropertyThrowsException(state, name, ObjectPropertyDescriptor(accessors, static_cast<ObjectPropertyDescriptor::PresentAttribute>(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::NonEnumerablePresent)));

    StackTraceDataOnStackVector frames;
    SandBox::createStackTrace(frames, state);
    auto* trace = StackTraceData::create(frames);
    auto* details = new V8StackDetails();
    trace->v8Details = details;
    if (target->isErrorObject())
        target->asErrorObject()->setStackTraceData(trace);
    else
        target->ensureExtendedExtraData()->m_capturedStack = trace;

    auto limit = dataProperty(state, ctx->globalObject()->error(), ObjectPropertyName(state, String::fromASCII("stackTraceLimit")));
    if (!limit.isNumber()) {
        details->formatted = Value();
        return;
    }
    size_t maxFrames = static_cast<size_t>(V8Operations::stackTraceLimit(toRef(&state)));
    if (maxFrames != 10)
        V8UseCounter::count(state, V8UseCounter::kErrorStackTraceLimit);
    if (skip) {
        details->start = frames.size();
        for (size_t i = 0; i < frames.size(); ++i) {
            if (frames[i].callee.unwrap() == skip.value()) {
                details->start = i + 1;
                break;
            }
        }
    }
    for (size_t i = 0; i < frames.size() && details->count < maxFrames; ++i) {
        const auto& frame = frames[i];
        if (i < details->start || trace->nonGCValues[i].byteCodePosition == SIZE_MAX
            || trace->gcValues[i].byteCodeBlock->codeBlock()->context() != ctx) {
            details->frames.pushBack({ nullptr, Value(), false });
            continue;
        }
        ++details->count;
        details->frames.pushBack({ frame.callee, frame.receiver, frame.isConstructor });
    }
}

Value V8ErrorStack::capture(ExecutionState& state, Value, size_t argc, Value* argv, Optional<Object*>)
{
    ESCARGOT_COUNT_FEATURE(state, kErrorCaptureStackTrace);
    if (!argc || !argv[0].isObject())
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "invalid_argument");
    Optional<FunctionObject*> skip;
    if (argc > 1 && argv[1].isObject() && argv[1].asObject()->isFunctionObject())
        skip = argv[1].asObject()->asFunctionObject();
    install(state, argv[0].asObject(), skip);
    return Value();
}

void V8Operations::captureStack(ExecutionStateRef* state, ObjectRef* object)
{
    V8ErrorStack::install(*toImpl(state), toImpl(object));
}

static String* objectTag(ExecutionState& state, Object* object)
{
    Value tag = dataProperty(state, object, state.context()->vmInstance()->globalSymbols().toStringTag);
    if (tag.isString()) {
        return tag.asString();
    }
    if (object->isTypedArrayObject()) {
        return object->asTypedArrayObject()->typedArrayName(state);
    }
    if (object->isArgumentsObject()) {
        return String::fromASCII("Arguments");
    }
    if (object->isArrayObject()) {
        return String::fromASCII("Array");
    }
    if (object->isDateObject()) {
        return String::fromASCII("Date");
    }
    if (object->isRegExpObject()) {
        return String::fromASCII("RegExp");
    }
    if (object->isBooleanObject()) {
        return String::fromASCII("Boolean");
    }
    if (object->isNumberObject()) {
        return String::fromASCII("Number");
    }
    if (object->isStringObject()) {
        return String::fromASCII("String");
    }
    return String::fromASCII("Object");
}

StringRef* V8Operations::detailString(ExecutionStateRef* state, ValueRef* value)
{
    if (value->isSymbol()) {
        return value->asSymbol()->symbolDescriptiveString();
    }
    if (!value->isObject()) {
        return value->toString(state);
    }
    auto& exec = *toImpl(state);
    Object* object = toImpl(value).asObject();
    while (object->isProxyObject()) {
        auto* proxy = object->asProxyObject();
        if (!proxy->target()) {
            return toRef(String::fromASCII("null"));
        }
        object = proxy->target();
    }
    StringBuilder builder;
    if (object->isCallable()) {
        String* source = FunctionObject::functionToString(exec, object).asString();
        if (source->length() <= 128) {
            return toRef(source);
        }
        builder.appendString(source->substring(0, 111));
        builder.appendString("...<omitted>...");
        builder.appendString(source->substring(source->length() - 2, source->length()));
        return toRef(builder.finalize(&exec));
    }
    if (object->isErrorObject()) {
        return toRef(errorDetail(exec, object));
    }

    auto& names = exec.context()->staticStrings();
    Value method = dataProperty(exec, object, names.toString);
    // Escargot keeps a separate intrinsic for Object.prototype.toString.
    auto* intrinsic = exec.context()->globalObject()->objectPrototypeToString()->asNativeFunctionObject()->nativeCodeBlock();
    if (method.isFunctionObject() && method.asFunctionObject()->isNativeFunctionObject()
        && method.asFunctionObject()->asNativeFunctionObject()->nativeCodeBlock()->nativeFunction() == intrinsic->nativeFunction()) {
        Value ctor = dataProperty(exec, object, names.constructor);
        if (ctor.isFunctionObject()) {
            String* name = ctor.asFunctionObject()->codeBlock()->functionName().string();
            if (name->length()) {
                builder.appendString("#<");
                builder.appendString(name);
                builder.appendChar('>');
                return toRef(builder.finalize(&exec));
            }
        }
    }
    builder.appendString("[object ");
    builder.appendString(objectTag(exec, object));
    builder.appendChar(']');
    return toRef(builder.finalize(&exec));
}

BigIntRef* V8Operations::bigIntFromWords(ExecutionStateRef* state, int signBit, int wordCount, const uint64_t* words)
{
    if (wordCount < 0 || static_cast<uint32_t>(wordCount) > BigInt::maxBitLength / 64 || (wordCount && !words)) {
        ErrorObject::throwBuiltinError(*toImpl(state), ErrorCode::RangeError, ErrorObject::Messages::BigIntTooLarge);
    }
    while (wordCount && !words[wordCount - 1]) {
        --wordCount;
    }
    auto* value = new BigInt(uint64_t(0));
    if (!wordCount) {
        return toRef(value);
    }

    // V8 exposes little-endian 64-bit words. libbf uses a normalized
    // significand with 32- or 64-bit limbs independent of host byte order.
    auto* number = value->bf();
    constexpr int limbsPerWord = 64 / LIMB_BITS;
    if (bf_resize(number, wordCount * limbsPerWord) < 0) {
        BigInt::throwBFException(*toImpl(state), BF_ST_MEM_ERROR);
    }
    for (int i = 0; i < wordCount; ++i) {
        for (int j = 0; j < limbsPerWord; ++j) {
            number->tab[i * limbsPerWord + j] = static_cast<limb_t>(words[i] >> (j * LIMB_BITS));
        }
    }
    number->sign = signBit != 0;
    number->expn = wordCount * 64;
    int status = bf_normalize_and_round(number, BF_PREC_INF, BF_RNDZ);
    if (status) {
        BigInt::throwBFException(*toImpl(state), status);
    }
    return toRef(value);
}

int V8Operations::bigIntWordCount(BigIntRef* value)
{
    auto* number = toImpl(value)->bf();
    return bf_is_zero(number) ? 0 : static_cast<int>((number->expn + 63) / 64);
}

static limb_t readLimb(const bf_t* number, int64_t bit)
{
    // A power of two can have just one stored limb, even if its low
    // zero words occupy most of the exported integer.
    if (bit <= -LIMB_BITS) {
        return 0;
    }
    if (bit < 0) {
        return number->tab[0] << -bit;
    }
    size_t index = static_cast<size_t>(bit / LIMB_BITS);
    if (index >= number->len) {
        return 0;
    }
    int shift = static_cast<int>(bit % LIMB_BITS);
    limb_t result = number->tab[index] >> shift;
    if (shift && index + 1 < number->len) {
        result |= number->tab[index + 1] << (LIMB_BITS - shift);
    }
    return result;
}

void V8Operations::bigIntToWords(BigIntRef* value, int* signBit, int* wordCount, uint64_t* words)
{
    int capacity = *wordCount;
    *wordCount = bigIntWordCount(value);
    *signBit = *wordCount && toImpl(value)->isNegative();
    if (!*wordCount || !words) {
        return;
    }
    auto* number = toImpl(value)->bf();
    int64_t offset = static_cast<int64_t>(number->len) * LIMB_BITS - number->expn;
    for (int i = 0; i < *wordCount && i < capacity; ++i) {
        uint64_t word = 0;
        for (int j = 0; j < 64; j += LIMB_BITS) {
            word |= static_cast<uint64_t>(readLimb(number, offset + j)) << j;
        }
        words[i] = word;
        offset += 64;
    }
}

ArrayObjectRef* V8Operations::collectionEntries(ExecutionStateRef* state, ObjectRef* collection)
{
    auto* object = toImpl(collection);
    if (object->isSetObject()) {
        return toRef(SetObject::createDenseArrayCopy(*toImpl(state), object->asSetObject()));
    }
    auto* map = object->asMapObject();
    ValueVector entries;
    entries.reserve(map->size() * 2);
    const auto& storage = map->storage();
    for (size_t i = 0; i < storage.size(); ++i) {
        Value key = storage[i].first;
        if (!key.isEmpty()) {
            entries.pushBack(key);
            entries.pushBack(storage[i].second);
        }
    }
    return toRef(new ArrayObject(*toImpl(state), entries.data(), entries.size()));
}

void V8Operations::setBacktrackLimit(RegExpObjectRef* regexp, uint32_t limit)
{
    toImpl(regexp)->setBacktrackLimit(limit);
}

ValueRef* V8Operations::regExpExec(ExecutionStateRef* state, RegExpObjectRef* regexp, StringRef* subject)
{
    auto& exec = *toImpl(state);
    auto* receiver = toImpl(regexp);
    Value method = receiver->get(exec, exec.context()->staticStrings().exec).value(exec, receiver);
    if (!method.isCallable()) {
        method = exec.context()->globalObject()->regexpExecMethod();
    }
    Value arg = toImpl(subject);
    auto result = Object::call(exec, method, receiver, 1, &arg);
    if (!result.isObject() && !result.isNull()) {
        ErrorObject::throwBuiltinError(exec, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ThisNotObject);
    }
    return toRef(result);
}

StringRef* V8Operations::concat(StringRef* left, StringRef* right)
{
    return toRef(RopeString::createRopeString(toImpl(left), toImpl(right)));
}

bool V8Operations::canReplaceBuffer(StringRef* string)
{
    return toImpl(string)->canReplaceBuffer();
}

bool V8Operations::replaceBuffer(StringRef* string, const void* data, size_t size, bool oneByte)
{
    return toImpl(string)->replaceBuffer(data, size, oneByte);
}

uint32_t V8Operations::hash(ValueRef* value, uint64_t seed)
{
    if (value->isObject())
        toImpl(value).asObject()->retainApiWrapper();
    uint32_t hash = static_cast<uint32_t>(keyedCollectionHashMix(keyedCollectionHash(toImpl(value)) ^ seed)) & 0x3fffffff;
    return hash ? hash : 1;
}

bool V8Operations::canDropWrapper(ObjectRef* object)
{
    auto* wrapper = toImpl(object);
    if (!wrapper->hasRareData() || wrapper->structure()->propertyCount())
        return false;
    auto* data = wrapper->rareData();
    return !data->m_keepApiWrapper && data->m_isExtensible && !wrapper->isEverSetAsPrototypeObject();
}

bool V8Operations::canCheckEmbedderRoots()
{
    return !GC_is_disabled();
}

ValueRef* V8Operations::toPrimitive(ExecutionStateRef* state, ValueRef* value)
{
    return toRef(toImpl(value).toPrimitive(*toImpl(state)));
}

ValueRef* V8Operations::toNumeric(ExecutionStateRef* state, ValueRef* value)
{
    return toRef(toImpl(value).toNumeric(*toImpl(state)).first);
}

BackingStoreRef* V8Operations::resizableStore(size_t size, size_t maximum)
{
    return toRef(BackingStore::createDefaultResizableNonSharedBackingStore(size, maximum));
}

#if defined(ENABLE_THREADING)
BackingStoreRef* V8Operations::sharedStore(void* data, size_t size, BackingStoreRef::BackingStoreRefDeleterCallback deleter, void* owner)
{
    return toRef(BackingStore::createSharedBackingStore(new SharedDataBlockInfo(data, size, deleter, owner)));
}
#endif

size_t V8Operations::maxByteLength(BackingStoreRef* store)
{
    auto* backing = toImpl(store);
    return backing->isResizable() ? backing->maxByteLength() : backing->byteLength();
}

bool V8Operations::isResizable(BackingStoreRef* store)
{
    return toImpl(store)->isResizable();
}

size_t V8Operations::maxByteLength(ArrayBufferRef* buffer)
{
    return toImpl(buffer)->maxByteLengthForEmbedder();
}

bool V8Operations::isExternal(ArrayBufferRef* buffer)
{
    return toImpl(buffer)->isExternal();
}

void V8Operations::markExternal(ArrayBufferRef* buffer)
{
    toImpl(buffer)->markExternal();
}

void V8Operations::setDetachKey(ArrayBufferObjectRef* buffer, ValueRef* key)
{
    toImpl(buffer)->setDetachKey(toImpl(key));
}

void V8Operations::detach(ExecutionStateRef* state, ArrayBufferObjectRef* buffer, ValueRef* key)
{
    toImpl(buffer)->checkDetachKey(*toImpl(state), toImpl(key));
    toImpl(buffer)->detachArrayBuffer();
}

size_t V8Operations::viewOffset(ArrayBufferViewRef* view)
{
    auto* native = toImpl(view);
    return native->buffer()->isDetachedBuffer() ? 0 : native->originalByteOffset();
}

// Intrinsic properties share the ordinary template property layout, but
// resolve their values in the realm that is instantiating the template.
class V8IntrinsicTemplate final : public Template {
public:
    using Intrinsic = V8Operations::Intrinsic;
    explicit V8IntrinsicTemplate(Intrinsic value)
        : m_intrinsic(value)
    {
    }

    Object* instantiate(Context* ctx) override
    {
        auto* global = ctx->globalObject();
        switch (m_intrinsic) {
        case Intrinsic::ArrayProto_entries:
            return global->arrayPrototypeEntries();
        case Intrinsic::ArrayProto_forEach:
            return global->arrayPrototypeForEach();
        case Intrinsic::ArrayProto_keys:
            return global->arrayPrototypeKeys();
        case Intrinsic::ArrayProto_values:
            return global->arrayPrototypeValues();
        case Intrinsic::ArrayPrototype:
            return global->arrayPrototype();
        case Intrinsic::AsyncIteratorPrototype:
            return global->asyncIteratorPrototype();
        case Intrinsic::ErrorPrototype:
            return global->errorPrototype();
        case Intrinsic::IteratorPrototype:
            return global->iteratorPrototype();
        case Intrinsic::MapIteratorPrototype:
            return global->mapIteratorPrototype();
        case Intrinsic::ObjProto_valueOf:
            return global->objectPrototypeValueOf();
        case Intrinsic::SetIteratorPrototype:
            return global->setIteratorPrototype();
        }
        RELEASE_ASSERT_NOT_REACHED();
    }

private:
    Intrinsic m_intrinsic;
};

TemplateRef* V8Operations::intrinsicTemplate(Intrinsic value)
{
    return toRef(static_cast<Template*>(new V8IntrinsicTemplate(value)));
}

class V8PrivateProperties final : public Template::InstanceInitializer {
public:
    struct Property {
        Symbol* key;
        Value value;
        Optional<Template*> nested;
    };

    explicit V8PrivateProperties(V8Operations::InstallPrivate callback)
        : m_install(callback)
    {
    }

    void put(Property property)
    {
        for (auto& current : m_properties) {
            if (current.key == property.key) {
                current = property;
                return;
            }
        }
        m_properties.pushBack(property);
    }

    void initialize(Context* context, Object* receiver) override
    {
        ExecutionState state(context);
        for (auto& property : m_properties) {
            Value value = property.nested ? Value(property.nested->instantiate(context)) : property.value;
            m_install(toRef(&state), toRef(receiver), toRef(property.key), toRef(value));
        }
    }

private:
    V8Operations::InstallPrivate m_install;
    Vector<Property, GCUtil::gc_malloc_allocator<Property>> m_properties;
};

void V8Operations::setPrivate(TemplateRef* target, SymbolRef* key, OptionalRef<ValueRef> value,
                              OptionalRef<TemplateRef> nested, InstallPrivate install)
{
    auto& initializer = toImpl(target)->m_initializer;
    if (!initializer)
        initializer = new V8PrivateProperties(install);
    auto* slots = static_cast<V8PrivateProperties*>(initializer.value());
    slots->put({ toImpl(key), value ? toImpl(value.value()) : Value(),
                 nested ? Optional<Template*>(toImpl(nested.value())) : Optional<Template*>() });
}

class V8ObjectCallHandler final : public ObjectTemplateCallHandler {
public:
    V8ObjectCallHandler(V8Operations::ObjectCall callback, void* data)
        : m_callback(callback)
        , m_data(data)
    {
    }

    Value invoke(ExecutionState& state, Object* receiver, size_t argc, Value* argv, bool construct) override
    {
        auto** args = ALLOCA(sizeof(ValueRef*) * argc, ValueRef*);
        for (size_t i = 0; i < argc; ++i)
            args[i] = toRef(argv[i]);
        return toImpl(m_callback(toRef(&state), toRef(receiver), argc, args, construct, m_data));
    }

private:
    V8Operations::ObjectCall m_callback;
    void* m_data;
};

void V8Operations::setFrameCallback(FunctionTemplateRef* target, FrameCallback callback)
{
    toImpl(target)->m_frameCallback = callback;
}

ValueRef* V8Operations::callbackArgument(ExecutionStateRef* state, size_t index)
{
    auto* frame = toImpl(state);
    ASSERT(index < frame->argc());
    return toRef(frame->argv()[index]);
}

ObjectTemplateRef* V8Operations::newObjectTemplate(FunctionTemplateRef* constructor)
{
    return toRef(new ObjectTemplate(toImpl(constructor)));
}

void V8Operations::setInterceptor(ObjectTemplateRef* target, const ObjectTemplatePropertyHandlerConfiguration& data, bool indexed)
{
    toImpl(target)->setInterceptor(data, indexed);
}

void V8Operations::setObjectCallHandler(ObjectTemplateRef* target, ObjectCall callback, void* data)
{
    toImpl(target)->setCallHandler(new V8ObjectCallHandler(callback, data));
}

void V8Operations::setGetterCache(FunctionTemplateRef* target, SymbolRef* key, LookupPrivate lookup)
{
    auto* cache = new FunctionTemplate::GetterCache();
    cache->key = key;
    cache->lookup = lookup;
    toImpl(target)->m_getterCache = cache;
}

void V8Operations::setPrototypeProvider(FunctionTemplateRef* target, FunctionTemplateRef* provider)
{
    auto* function = toImpl(target);
    auto* source = toImpl(provider);
    if (function->m_prototypeTemplate || function->parent() || !source->isConstructor())
        return;
    for (Optional<FunctionTemplate*> cursor(source); cursor; cursor = cursor->m_prototypeProvider) {
        if (cursor.value() == function)
            return;
    }
    function->m_prototypeProvider = source;
}

void V8Operations::setTemplateFlag(ObjectTemplateRef* object, TemplateFlag flag)
{
    auto* native = toImpl(object);
    switch (flag) {
    case TemplateFlag::ImmutablePrototype:
        native->setImmutablePrototype();
        break;
    case TemplateFlag::Undetectable:
        native->markAsUndetectable();
        break;
    case TemplateFlag::CodeLike:
        native->setCodeLike();
        break;
    default:
        ASSERT_NOT_REACHED();
    }
}

bool V8Operations::hasTemplateFlag(ObjectTemplateRef* object, TemplateFlag flag)
{
    return flag == TemplateFlag::ImmutablePrototype ? toImpl(object)->isImmutablePrototype() : toImpl(object)->isCodeLike();
}

bool V8Operations::hasFlag(ObjectRef* object, TemplateFlag flag)
{
    auto* native = toImpl(object);
    if (!native->hasRareData()) {
        return false;
    }
    auto* flags = native->rareData();
    switch (flag) {
    case TemplateFlag::NamedInterceptor:
        return flags->m_hasNamedInterceptor;
    case TemplateFlag::IndexedInterceptor:
        return flags->m_hasIndexedInterceptor;
    case TemplateFlag::CodeLike:
        return flags->m_isCodeLike;
    case TemplateFlag::Undetectable:
        return flags->m_isHTMLDDA;
    case TemplateFlag::ImmutablePrototype:
        return flags->m_isImmutablePrototype;
    }
    return false;
}

StringRef* V8Operations::constructorName(ExecutionStateRef* state, ObjectRef* object)
{
    auto& exec = *toImpl(state);
    auto* native = toImpl(object);
    if (native->isGlobalObjectProxyObject() || native->isGlobalObject()) {
        return toRef(String::fromASCII("global"));
    }
    if (native->isProxyObject()) {
        return toRef(native->isCallable() ? String::fromASCII("Function") : String::fromASCII("Object"));
    }
    auto* name = native->constructorName(exec, false);
    if (!name->length() || name->equals("Object")) {
        return toRef(objectTag(exec, native));
    }
    return toRef(name);
}

StringRef* V8Operations::objectToString(ExecutionStateRef* state, ObjectRef* object)
{
    auto& exec = *toImpl(state);
    auto* intrinsic = exec.context()->globalObject()->objectPrototypeToString();
    return toRef(Object::call(exec, intrinsic, toImpl(object), 0, nullptr).asString());
}

ValueRef* V8Operations::getProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key, ObjectRef* receiver)
{
    auto& exec = *toImpl(state);
    ObjectPropertyName name(exec, toImpl(key));
    auto* target = toImpl(receiver);
    return toRef(toImpl(object)->get(exec, name, target).value(exec, target));
}

ValueRef* V8Operations::setProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key, ValueRef* value, ObjectRef* receiver)
{
    auto& exec = *toImpl(state);
    ObjectPropertyName name(exec, toImpl(key));
    toImpl(object)->set(exec, name, toImpl(value), toImpl(receiver));
    return ValueRef::createUndefined();
}

bool V8Operations::defineProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key, int attributes,
                                  OptionalRef<ValueRef> value, OptionalRef<ValueRef> get, OptionalRef<ValueRef> set)
{
    auto& exec = *toImpl(state);
    ObjectPropertyName name(exec, toImpl(key));
    auto flags = static_cast<ObjectPropertyDescriptor::PresentAttribute>(attributes);
    if (value.hasValue()) {
        return toImpl(object)->defineOwnProperty(exec, name, ObjectPropertyDescriptor(toImpl(value.value()), flags));
    }
    if (get.hasValue() || set.hasValue()) {
        JSGetterSetter accessor(get.hasValue() ? toImpl(get.value()) : Value(Value::EmptyValue),
                                set.hasValue() ? toImpl(set.value()) : Value(Value::EmptyValue));
        return toImpl(object)->defineOwnProperty(exec, name, ObjectPropertyDescriptor(accessor, flags));
    }
    // A generic descriptor has no value and no accessors. Passing false
    // here would install an empty accessor pair and lose an existing value.
    return toImpl(object)->defineOwnProperty(exec, name, ObjectPropertyDescriptor(flags, true));
}

ValueRef* V8Operations::realProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key,
                                     PropertySearch search, bool read, PropertyInfo& info)
{
    auto& exec = *toImpl(state);
    auto* receiver = toImpl(object);
    ObjectPropertyName name(exec, toImpl(key));
    Optional<Object*> current = receiver;
    checkAccess(state, object);
    if (receiver->isGlobalObjectProxyObject())
        current = receiver->asGlobalObjectProxyObject()->target().unwrap();
    if (search == PropertySearch::Prototype) {
        current = current->rawInternalPrototypeObject();
    }
    while (current) {
        auto* holder = current.value();
        if (holder->isProxyObject() && search == PropertySearch::Own) {
            break;
        }
        // Skip API interceptors, but retain exotic own-property rules for
        // arrays, typed arrays and other built-ins.
        bool intercepts = holder->hasRareData() && (holder->rareData()->m_hasNamedInterceptor || holder->rareData()->m_hasIndexedInterceptor);
        auto property = intercepts ? holder->Object::getOwnProperty(exec, name) : holder->getOwnProperty(exec, name);
        if (property.hasValue()) {
            info.present = true;
            info.callback = !property.isDataProperty() || property.isDataAccessorProperty();
            info.readOnly = property.isDataProperty() && !property.isWritable();
            info.dontEnum = !property.isEnumerable();
            info.dontDelete = !property.isConfigurable();
            if (read) {
                if (holder->isProxyObject()) {
                    return toRef(holder->get(exec, name, receiver).value(exec, receiver));
                }
                return toRef(property.value(exec, receiver));
            }
            break;
        }
        if (search == PropertySearch::Own) {
            break;
        }
        current = holder->rawInternalPrototypeObject();
    }
    return ValueRef::createUndefined();
}

void V8Operations::cacheLazyProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* name,
                                     ObjectRef::NativeDataAccessorPropertyData* expected, ValueRef* value)
{
    auto& exec = *toImpl(state);
    auto* holder = toImpl(object);
    // The getter may delete or redefine the property. Only replace the
    // accessor that actually initiated this read.
    auto found = holder->findPropertyInStructure(ObjectPropertyName(exec, toImpl(name)));
    if (found.first == SIZE_MAX || !found.second.hasValue() || !found.second->isNativeAccessorProperty()) {
        return;
    }
    if (holder->uncheckedGetOwnDataProperty(found.first).asOpaquePointer() == expected
        && found.second->nativeGetterSetterData()->m_replaceOnWrite) {
        holder->setOwnDataPropertyUtilForObjectInner(exec, found.first, *found.second.value(), toImpl(value), holder);
    }
}

StringRef* V8Operations::isoString(ExecutionStateRef* state, DateObjectRef* date)
{
    return toRef(toImpl(date)->toISOString(*toImpl(state)));
}

ArrayObjectRef* V8Operations::previewEntries(ExecutionStateRef* state, ObjectRef* collection, bool& pairs)
{
    auto& exec = *toImpl(state);
    auto* object = toImpl(collection);
    if (object->isSetObject() || object->isMapObject()) {
        pairs = object->isMapObject();
        return collectionEntries(state, collection);
    }

    ValueVector entries;
    if (object->isMapIteratorObject()) {
        auto* cursor = static_cast<MapIteratorObject*>(object);
        pairs = cursor->type() == MapIteratorObject::TypeKeyValue;
        if (cursor->map()) {
            const auto& data = cursor->map()->storage();
            for (size_t i = cursor->iteratorIndex(); i < data.size(); ++i) {
                Value key = data[i].first;
                if (key.isEmpty()) {
                    continue;
                }
                if (cursor->type() != MapIteratorObject::TypeValue) {
                    entries.pushBack(key);
                }
                if (cursor->type() != MapIteratorObject::TypeKey) {
                    entries.pushBack(data[i].second);
                }
            }
        }
    } else if (object->isSetIteratorObject()) {
        auto* cursor = static_cast<SetIteratorObject*>(object);
        pairs = cursor->type() == SetIteratorObject::TypeKeyValue;
        if (cursor->set()) {
            const auto& data = cursor->set()->storage();
            for (size_t i = cursor->iteratorIndex(); i < data.size(); ++i) {
                Value key = data[i];
                if (!key.isEmpty()) {
                    entries.pushBack(key);
                    if (pairs) {
                        entries.pushBack(key);
                    }
                }
            }
        }
    } else if (object->isWeakMapObject()) {
        pairs = true;
        for (auto* entry : object->asWeakMapObject()->storage()) {
            if (entry->key) {
                entries.pushBack(Value(entry->key.value()));
                entries.pushBack(entry->data);
            }
        }
    } else {
        pairs = false;
        for (auto* entry : object->asWeakSetObject()->storage()) {
            if (entry->key) {
                entries.pushBack(Value(entry->key.value()));
            }
        }
    }
    return toRef(new ArrayObject(exec, entries.data(), entries.size()));
}

OptionalRef<ValueVectorRef> V8Operations::interceptedKeys(ExecutionStateRef* state, ObjectRef* object, InterceptorKeyFilter filter)
{
    auto* source = toImpl(object);
    if (!source->hasPropertyInterceptors())
        return {};
    filter.keepNumbers = true;
    auto* result = ValueVectorRef::create();
    for (auto key : source->interceptorKeys(*toImpl(state), filter))
        result->pushBack(toRef(key));
    return result;
}

ObjectRef* V8Operations::cloneObject(ExecutionStateRef* state, ObjectRef* source)
{
    auto& exec = *toImpl(state);
    auto* object = toImpl(source);
    Object* copy = object->isArrayObject() ? static_cast<Object*>(new ArrayObject(exec)) : new Object(exec);
    auto proto = object->rawInternalPrototypeObject();
    copy->setPrototype(exec, proto ? Value(proto.value()) : Value(Value::Null));
    auto keys = object->ownPropertyKeys(exec);
    for (const auto& key : keys) {
        ObjectPropertyName name(exec, key);
        auto own = object->getOwnProperty(exec, name);
        if (!own.hasValue()) {
            continue;
        }
        if (own.isDataProperty() && own.isDataAccessorProperty()) {
            auto found = object->findPropertyInStructure(name);
            if (found.first != SIZE_MAX) {
                copy->defineNativeDataAccessorProperty(exec, name, own.nativeGetterSetterData(),
                                                       object->uncheckedGetOwnDataProperty(found.first));
            }
        } else {
            copy->defineOwnProperty(exec, name, own.convertToPropertyDescriptor(exec, object));
        }
    }
    if (!object->isExtensible(exec)) {
        copy->preventExtensions(exec);
    }
    return toRef(copy);
}

struct V8Compilation : public gc {
    using Positions = Vector<int, GCUtil::gc_malloc_atomic_allocator<int>>;
    Optional<Positions*> produced;
    Optional<V8CompileHintComment*> comments;
    bool compileAll = false;
    int implicitConstructor = -1;
};

struct V8ScriptMetadata : public gc {
    Optional<V8Compilation*> compilation;
    Optional<NativeFunctionObject*> callable;
    V8Operations::ScriptInfo info;
    Optional<V8Operations::SyntheticModuleData*> synthetic;
    Optional<V8Operations::ImportMetaInitializer> initializeImportMeta;
};

static Value callBoundScript(ExecutionState& state, Value, size_t, Value*, Optional<Object*>)
{
    auto* script = static_cast<Script*>(state.resolveCallee()->extraData());
    if (!script->isExecuted())
        return script->execute(state);

    // Normal top-level execution discards bytecode. Recreate it from
    // the bound source while keeping the same origin and compile hints.
    auto* fresh = script->context()->scriptParser().initializeScript(script->source(), script->srcName(), false).scriptThrowsExceptionIfParseError(state);
    V8Operations::setScriptInfo(toRef(fresh), V8Operations::scriptInfo(toRef(script)));
    V8Operations::inheritCompileHints(toRef(fresh), toRef(script));
    return fresh->execute(state);
}

static Optional<Script*> boundScript(Object* function)
{
    if (function->isNativeFunctionObject() && function->asNativeFunctionObject()->nativeCodeBlock()->nativeFunction() == callBoundScript)
        return static_cast<Script*>(function->extraData());
    return {};
}

Optional<String*> V8HostHooks::boundScriptSource(Object* function)
{
    auto script = boundScript(function);
    if (script)
        return script.value()->sourceCode();
    return {};
}

OptionalRef<ByteCodeBlock> V8Operations::scriptCode(ScriptRef* script)
{
    return toImpl(script)->topCodeBlock()->byteCodeBlock();
}

ValueRef* V8Operations::runScript(ExecutionStateRef* state, ScriptRef* script, ByteCodeBlock* code)
{
    // Script::execute normally detaches the program after a successful run.
    // Reattach it only for the duration of another call on this bound script.
    auto* top = toImpl(script)->topCodeBlock();
    ASSERT(code->codeBlock() == top);
    if (!top->byteCodeBlock())
        top->m_byteCodeBlock = code;
    return script->execute(state);
}

OptionalRef<ValueRef> V8Operations::scriptFunction(ScriptRef* script, bool create)
{
    auto* native = toImpl(script);
    if (!native->m_embedderMetadata) {
        if (!create)
            return {};
        setScriptInfo(script, {});
    }
    auto& cached = native->m_embedderMetadata->callable;
    if (!cached && create) {
        ExecutionState state(native->context());
        auto* fn = new NativeFunctionObject(state, NativeFunctionInfo(AtomicString(), callBoundScript, 0));
        fn->setExtraData(native);
        cached = fn;
    }
    if (!cached)
        return {};
    return toRef(static_cast<Object*>(cached.value()));
}

bool Script::hasEmbedderOrigin() const
{
    // A directive can also occur in a script parsed by a non-V8 host.
    // Only an attached origin opts a module into the adapter's loader.
    return m_embedderMetadata && m_embedderMetadata->info.id >= 0;
}

bool Script::hasCompileAllDirective() const
{
    return m_embedderMetadata && m_embedderMetadata->compilation && m_embedderMetadata->compilation->compileAll;
}

void Script::setCompileHintComments(V8CompileHintComment* comments, size_t firstToken)
{
    if (!m_embedderMetadata)
        m_embedderMetadata = new V8ScriptMetadata();
    auto* state = new V8Compilation();
    state->comments = comments;
    for (Optional<V8CompileHintComment*> comment = comments; comment; comment = comment->previous) {
        size_t name = comment->offset;
        if (name >= firstToken || source()->charAt(name) != 'a')
            continue;
        size_t end = name + sizeof("allFunctionsCalledOnLoad") - 1;
        if (end == source()->length() || EscargotLexer::isWhiteSpaceOrLineTerminator(source()->charAt(end))) {
            state->compileAll = true;
            break;
        }
    }
    m_embedderMetadata->compilation = state;
}

void Script::inheritClassCompileHints(Script* parent, ClassSourceText* source)
{
    // The default constructor has its own synthetic source. Keep only the
    // collector and class offset, never a reference to the parent script.
    if (!parent->m_embedderMetadata || !parent->m_embedderMetadata->compilation
        || !parent->m_embedderMetadata->compilation->produced)
        return;
    size_t start = source->m_range.start;
    if (!source->m_range.source) {
        auto* text = source->string();
        if (!text->isStringView())
            return;
        auto* view = static_cast<StringView*>(text);
        if (!view->hasUnderlyingString())
            return;
        start = view->start();
        auto* original = parent->sourceCode();
        if (original->isStringView())
            start -= static_cast<StringView*>(original)->start();
    }
    if (start > INT_MAX)
        return;
    auto* state = new V8Compilation();
    state->produced = parent->m_embedderMetadata->compilation->produced;
    state->implicitConstructor = static_cast<int>(start);
    if (!m_embedderMetadata)
        m_embedderMetadata = new V8ScriptMetadata();
    m_embedderMetadata->compilation = state;
}

void Script::inheritImportOptions(Script* source)
{
    auto origin = V8Operations::scriptInfo(toRef(source));
    if (!origin.dynamicImport.hasValue())
        return;
    // Do not retain the caller's source, bytecode or script identity.
    V8Operations::ScriptInfo info;
    info.dynamicImport = origin.dynamicImport;
    info.hostOptions = origin.hostOptions;
    info.resource = origin.resource;
    V8Operations::setScriptInfo(toRef(this), info);
}

void V8Operations::setScriptInfo(ScriptRef* script, const ScriptInfo& info)
{
    auto* native = toImpl(script);
    if (!native->m_embedderMetadata) {
        native->m_embedderMetadata = new V8ScriptMetadata();
    }
    if (native->isModule()) {
        // The host has already supplied this module. It does not require
        // a platform notification or registration in the shell's cache.
        native->moduleData()->m_didCallLoadedCallback = true;
    }
    auto& stored = native->m_embedderMetadata->info;
    stored = info;
    if (stored.id < 0) {
        static std::atomic<int> nextId{ 1 };
        stored.id = nextId.fetch_add(1, std::memory_order_relaxed);
    }
}

V8Operations::ScriptInfo V8Operations::scriptInfo(ScriptRef* script)
{
    auto* native = toImpl(script);
    if (!native->m_embedderMetadata) {
        ScriptInfo defaults;
        setScriptInfo(script, defaults);
    }
    return native->m_embedderMetadata->info;
}

// V8 records the opening parenthesis of a function's parameter list. A
// single-argument arrow instead starts at its parameter. Escargot retains
// the full source range, including the method name and leading keywords.
static ExtendedNodeLOC parameterStart(InterpretedCodeBlock* code)
{
    auto start = code->functionStart();
    if (code->hasRareData() && code->rareData()->m_paramsStartLOC.index != SIZE_MAX) {
        return code->rareData()->m_paramsStartLOC;
    }
    if (code->isArrowFunctionExpression()) {
        return start;
    }
    auto range = code->src();
    bool lineComment = false;
    bool blockComment = false;
    char16_t quote = 0;
    bool escaped = false;
    auto pos = start;
    for (size_t n = 0; n < range.length(); ++n) {
        char16_t c = range.charAt(n);
        if (EscargotLexer::isLineTerminator(c)) {
            lineComment = false;
            if (c != '\n' || !n || range.charAt(n - 1) != '\r') {
                ++pos.line;
            }
            pos.column = 0;
        } else {
            if (blockComment) {
                if (c == '/' && n && range.charAt(n - 1) == '*') {
                    blockComment = false;
                }
            } else if (quote) {
                if (!escaped && c == quote) {
                    quote = 0;
                }
                escaped = !escaped && c == '\\';
            } else if (!lineComment) {
                if (c == '(') {
                    return pos;
                }
                if (c == '/' && n + 1 < range.length()) {
                    lineComment = range.charAt(n + 1) == '/';
                    blockComment = range.charAt(n + 1) == '*';
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '{') {
                    break;
                }
            }
            ++pos.column;
        }
        ++pos.index;
    }
    return start;
}

// The compiler directive encodes signed deltas from the end of the
// comment as base64 VLQs. Drop the entire list on a malformed group.
static bool readCompileHintPositions(ScriptSource* source, size_t cursor, size_t end, std::vector<int>& positions)
{
    int64_t position = end;
    uint64_t encoded = 0;
    unsigned shift = 0;
    while (cursor < end) {
        char16_t c = source->charAt(cursor++);
        if (EscargotLexer::isWhiteSpace(c))
            break;
        unsigned digit;
        if (c >= 'A' && c <= 'Z')
            digit = c - 'A';
        else if (c >= 'a' && c <= 'z')
            digit = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            digit = c - '0' + 52;
        else if (c == '+' || c == '/')
            digit = c == '+' ? 62 : 63;
        else
            return false;
        encoded |= uint64_t(digit & 31) << shift;
        if (encoded > UINT32_MAX)
            return false;
        if (digit & 32) {
            shift += 5;
            if (shift > 30)
                return false;
            continue;
        }
        int64_t delta = encoded >> 1;
        position += (encoded & 1) ? -delta : delta;
        if (position < INT_MIN || position > INT_MAX)
            return false;
        positions.push_back(static_cast<int>(position));
        shift = 0;
        encoded = 0;
    }
    return shift == 0;
}

void Script::recordLazyCompilation(InterpretedCodeBlock* block)
{
    auto state = m_embedderMetadata->compilation;
    if (!state || !state->produced || block->m_v8EagerFunction
        || block->isOneExpressionOnlyVirtualArrowFunctionExpression()
        || block->isFunctionBodyOnlyVirtualArrowFunctionExpression())
        return;
    int position = state->implicitConstructor >= 0 ? state->implicitConstructor : static_cast<int>(parameterStart(block).index);
    auto& positions = *state->produced.value();
    if (std::find(positions.begin(), positions.end(), position) == positions.end())
        positions.pushBack(position);
}

std::vector<int> V8Operations::compileHints(ScriptRef* script)
{
    auto metadata = toImpl(script)->m_embedderMetadata;
    if (!metadata || !metadata->compilation || !metadata->compilation->produced)
        return {};
    auto& positions = *metadata->compilation->produced.value();
    if (!positions.size())
        return {};
    return { positions.begin(), positions.end() };
}

void V8Operations::inheritCompileHints(ScriptRef* script, ScriptRef* parent)
{
    auto metadata = toImpl(parent)->m_embedderMetadata;
    if (!metadata || !metadata->compilation || !metadata->compilation->produced)
        return;
    auto* native = toImpl(script);
    if (!native->m_embedderMetadata)
        native->m_embedderMetadata = new V8ScriptMetadata();
    native->m_embedderMetadata->compilation = metadata->compilation;
}

struct V8Directive {
    size_t start;
    std::vector<int> positions;

    bool matches(int position) const
    {
        // V8 allows the source line ending and the delimiter to be counted
        // differently by the producer.
        auto first = std::lower_bound(positions.begin(), positions.end(), position - 3);
        return first != positions.end() && *first <= int64_t(position) + 3;
    }
};

ValueRef* V8Operations::configureCompilation(ExecutionStateRef* state, ScriptRef* script, const CompileOptions* options)
{
    auto& exec = *toImpl(state);
    auto* native = toImpl(script);
    if (!native->m_embedderMetadata)
        native->m_embedderMetadata = new V8ScriptMetadata();
    auto& compilation = native->m_embedderMetadata->compilation;
    bool all = options->eager || (options->followAll && native->hasCompileAllDirective());
    std::vector<V8Directive> directives;
    if (!all && options->followPerFunction && compilation && compilation->comments) {
        auto* source = native->source();
        for (auto comment = compilation->comments; comment; comment = comment->previous) {
            size_t name = comment->offset;
            if (source->charAt(name) == 'a')
                continue;
            size_t cursor = name + sizeof("functionsCalledOnLoad=") - 1;
            while (cursor < source->length() && EscargotLexer::isWhiteSpace(source->charAt(cursor)))
                ++cursor;
            size_t end = cursor;
            while (end < source->length() && !EscargotLexer::isLineTerminator(source->charAt(end)))
                ++end;
            directives.push_back({ end, {} });
            auto& directive = directives.back();
            if (!readCompileHintPositions(source, cursor, end, directive.positions))
                directive.positions.clear();
            std::sort(directive.positions.begin(), directive.positions.end());
        }
        std::reverse(directives.begin(), directives.end());
    }

    if (all || options->consume || !directives.empty()) {
        // A skipped function hides its descendants until the lazy parse.
        // Visit children in source order and never retain the host callback.
        struct Pending {
            InterpretedCodeBlock* block;
            bool visitParameters;
        };
        std::vector<Pending> pending;
        // A parenthesized arrow head is first parsed as an expression.
        // Its default values can therefore appear in both scope trees.
        // Consult the host only once for a given source position.
        std::unordered_map<int, bool> decisions;
        auto enqueue = [&](InterpretedCodeBlock* parent) {
            if (parent->hasChildren()) {
                for (size_t i = parent->children().size(); i; --i)
                    if (!parent->childBlockAt(i - 1)->m_v8ArrowParameter)
                        pending.push_back({ parent->childBlockAt(i - 1), true });
            }
        };
        enqueue(native->topCodeBlock());
        while (!pending.empty()) {
            auto entry = pending.back();
            pending.pop_back();
            auto* block = entry.block;
            // Arrow parameters are parsed before the arrow is known. A
            // concise expression body also exposes its own nested functions.
            if (entry.visitParameters && block->isArrowFunctionExpression() && block->hasChildren()) {
                pending.push_back({ block, false });
                for (size_t i = block->children().size(); i; --i) {
                    auto* child = block->childBlockAt(i - 1);
                    if (child->m_v8ArrowParameter)
                        pending.push_back({ child, true });
                }
                continue;
            }
            bool eager = all || block->m_v8EagerFunction
                || block->isOneExpressionOnlyVirtualArrowFunctionExpression()
                || block->isFunctionBodyOnlyVirtualArrowFunctionExpression();
            if (!eager) {
                int position = static_cast<int>(parameterStart(block).index);
                auto directive = std::upper_bound(directives.begin(), directives.end(), static_cast<size_t>(position),
                                                  [](size_t p, const V8Directive& d) { return p < d.start; });
                eager = directive != directives.begin() && std::prev(directive)->matches(position);
                if (!eager && options->consume) {
                    auto decision = decisions.emplace(position, false);
                    if (decision.second)
                        decision.first->second = options->consume(position);
                    eager = decision.first->second;
                }
            }
            if (eager && !block->byteCodeBlock()) {
                block->m_v8EagerFunction = true;
                exec.context()->scriptParser().generateFunctionByteCode(exec, block);
            }
            if (eager || block->m_v8ArrowExpressionBody)
                enqueue(block);
        }
    }

    if (options->produce) {
        if (!compilation)
            compilation = new V8Compilation();
        compilation->produced = new V8Compilation::Positions();
    }
    return ValueRef::createUndefined();
}

bool V8Operations::isNopFunction(ExecutionStateRef* state, ValueRef* function)
{
    Value target = toImpl(function);
    if (!target.isObject() || !target.asObject()->isScriptFunctionObject())
        return false;
    auto* fn = target.asObject()->asScriptFunctionObject();
    auto* code = fn->interpretedCodeBlock();
    if (code->isGenerator() || code->isAsync() || code->hasParameterOtherThanIdentifier())
        return false;
    if (!code->byteCodeBlock())
        code->context()->scriptParser().generateFunctionByteCode(*toImpl(state), code);
    auto* block = code->byteCodeBlock();
    // Only accept side-effect-free instructions ending in a known undefined
    // return. In particular a parameter initializer can run arbitrary code.
    Optional<LoadLiteral*> last;
    for (size_t pos = 0; pos < block->currentCodeSize();) {
        auto* op = block->peekCode<ByteCode>(pos);
        if (op->hasOpcode(Opcode::LoadLiteralOpcode)) {
            last = static_cast<LoadLiteral*>(op);
            pos += sizeof(LoadLiteral);
        } else if (op->hasOpcode(Opcode::GetParameterOpcode)) {
            if (last && static_cast<GetParameter*>(op)->m_registerIndex == last->m_registerIndex)
                last = nullptr;
            pos += sizeof(GetParameter);
        } else {
            return op->hasOpcode(Opcode::EndOpcode) && last && last->m_value.isUndefined()
                && static_cast<End*>(op)->m_registerIndex == last->m_registerIndex;
        }
    }
    return false;
}

static V8Operations::FunctionInfo functionLocation(InterpretedCodeBlock* block, int bodyOffset)
{
    V8Operations::FunctionInfo info;
    auto start = parameterStart(block);
    info.script = toRef(block->script());
    info.position = static_cast<int>(start.index);
    info.line = static_cast<int>(start.line) - 1;
    info.column = static_cast<int>(start.column);
    if (bodyOffset) {
        // The host source starts after the wrapper's opening line.
        info.position = std::max(0, info.position - bodyOffset);
        if (info.line == 0)
            info.column = 0;
        else
            --info.line;
    }
    return info;
}

V8Operations::FunctionInfo V8Operations::functionInfo(ValueRef* function)
{
    FunctionInfo info;
    auto value = toImpl(function);
    if (value.isObject()) {
        if (auto script = boundScript(value.asObject())) {
            info.script = toRef(script.value());
            info.position = info.line = info.column = 0;
            return info;
        }
    }
    if (value.isObject() && value.asObject()->isScriptFunctionObject()) {
        auto* block = value.asObject()->asScriptFunctionObject()->interpretedCodeBlock();
        auto metadata = block->script()->m_embedderMetadata;
        return functionLocation(block, metadata ? metadata->info.functionBodyOffset : 0);
    }
    return info;
}

OptionalRef<ValueRef> V8Operations::unboundFunctionTarget(ValueRef* function)
{
    auto* object = toImpl(function).asObject();
    if (!object->isFunctionObject())
        return nullptr;
    if (object->isNativeFunctionObject())
        return function;
    if (!object->isScriptFunctionObject())
        return nullptr;
    auto* code = object->asScriptFunctionObject()->interpretedCodeBlock();
    // Capture source, not the live lexical environment. A method or a
    // class cannot be reconstructed without evaluating its enclosing code.
    if (code->isClassConstructor() || code->isClassMethod() || code->isClassStaticMethod() || code->isObjectMethod())
        return toRef(static_cast<String*>(String::emptyString()));
    StringBuilder source;
    if (code->isStrict())
        source.appendString("'use strict';");
    source.appendString("(");
    source.appendString(code->src().toString());
    source.appendString("\n)");
    return toRef(source.finalize());
}

ValueRef* V8Operations::boundFunction(ValueRef* function)
{
    auto value = toImpl(function);
    if (value.isObject() && value.asObject()->isBoundFunctionObject()) {
        return toRef(value.asObject()->asBoundFunctionObject()->targetFunction());
    }
    return ValueRef::createUndefined();
}

// Recover the assignment path lazily. This is debug metadata and must
// not affect the function's JavaScript name or add fields to every closure.
static String* inferredName(String* source, size_t pos, String* fallback)
{
    if (!pos || pos > source->length())
        return fallback;
    auto previous = [&]() -> char16_t {
        while (pos && EscargotLexer::isWhiteSpaceOrLineTerminator(source->charAt(pos - 1)))
            --pos;
        return pos ? source->charAt(pos - 1) : 0;
    };
    auto word = [&]() -> Optional<String*> {
        previous();
        auto end = pos;
        while (pos) {
            auto c = source->charAt(pos - 1);
            if (c < 128 ? !(EscargotLexer::g_asciiRangeCharMap[c] & EscargotLexer::LexerIsCharIdent) : EscargotLexer::isWhiteSpaceOrLineTerminator(c))
                break;
            --pos;
        }
        if (end == pos)
            return nullptr;
        return source->substring(pos, end);
    };
    Vector<String*, GCUtil::gc_malloc_allocator<String*>> names;
    auto readName = [&]() -> bool {
        auto c = previous();
        if (c == u']') {
            --pos;
            auto quote = previous();
            if (quote != u'\'' && quote != u'"') {
                if (!word() || previous() != u'[')
                    return false;
                --pos;
                return true;
            }
            auto end = --pos;
            while (pos && source->charAt(pos - 1) != quote)
                --pos;
            if (!pos)
                return false;
            names.pushBack(source->substring(pos, end));
            --pos;
            if (previous() != u'[')
                return false;
            --pos;
            return true;
        }
        if (auto name = word()) {
            if (names.empty() || !name->equals("prototype"))
                names.pushBack(name.value());
            return true;
        }
        return false;
    };
    // Walk over completed siblings in a literal without matching braces
    // inside quoted strings. Stop at the first unambiguous container.
    auto container = [&]() -> char16_t {
        int depth = 0;
        char16_t quote = 0;
        while (pos) {
            auto c = source->charAt(--pos);
            if (quote) {
                if (c == quote && (!pos || source->charAt(pos - 1) != u'\\'))
                    quote = 0;
            } else if (c == u'\'' || c == u'"' || c == u'`') {
                quote = c;
            } else if (c == u')' || c == u']' || c == u'}') {
                ++depth;
            } else if (c == u'(' || c == u'[' || c == u'{') {
                if (!depth)
                    return c;
                --depth;
            } else if (!depth && c == u';') {
                break;
            }
        }
        return 0;
    };
    while (previous() == u':') {
        --pos;
        if (!readName() || container() != u'{')
            break;
    }
    bool assignment = previous() == u'=';
    if (assignment || (previous() == u',' && container() == u'(')) {
        if (assignment)
            --pos;
        while (pos) {
            bool computed = previous() == u']';
            if (!readName())
                break;
            if (computed)
                continue;
            if (previous() != u'.')
                break;
            --pos;
        }
    }
    if (names.empty())
        return fallback;
    StringBuilder builder;
    for (size_t i = names.size(); i > 0; --i) {
        if (i < names.size())
            builder.appendString(".");
        builder.appendString(names[i - 1]);
    }
    return builder.finalize();
}

ValueRef* V8Operations::functionName(ExecutionStateRef* state, ValueRef* function, FunctionName kind)
{
    auto& exec = *toImpl(state);
    auto value = toImpl(function);
    if (!value.isObject()) {
        return ValueRef::createUndefined();
    }
    auto* object = value.asObject();
    if (object->isBoundFunctionObject()) {
        if (kind != FunctionName::Name) {
            return ValueRef::createUndefined();
        }
        StringBuilder builder;
        while (object->isBoundFunctionObject()) {
            builder.appendString("bound ");
            object = object->asBoundFunctionObject()->targetFunction().asObject();
        }
        Value name = dataProperty(exec, object, exec.context()->staticStrings().name);
        if (name.isString()) {
            builder.appendString(name.asString());
        }
        return toRef(builder.finalize(&exec));
    } else if (!object->isFunctionObject()) {
        return ValueRef::createUndefined();
    }
    if (kind == FunctionName::Display) {
        auto display = dataProperty(exec, object, AtomicString::fromLiteral(exec, "displayName"));
        return display.isString() && display.asString()->length() ? toRef(display) : ValueRef::createUndefined();
    }
    Value name = dataProperty(exec, object, exec.context()->staticStrings().name);
    if (kind == FunctionName::Inferred) {
        if (object->isScriptClassConstructorFunctionObject()) {
            auto* text = object->asScriptClassConstructorFunctionObject()->classSourceCode();
            if (text->isStringView()) {
                auto* view = static_cast<StringView*>(text);
                if (view->hasUnderlyingString())
                    return toRef(inferredName(view->underlyingString(), view->start(), String::emptyString()));
            }
        }
        if (object->isScriptFunctionObject()) {
            auto* code = object->asScriptFunctionObject()->interpretedCodeBlock();
            if (!code->isObjectMethod() && !code->isClassMethod() && !code->isClassStaticMethod() && !code->isClassConstructor()
                && (code->isArrowFunctionExpression() || code->isFunctionExpression())) {
                // A named function expression binds its own name in the
                // function environment. Inferred names have no such binding.
                if (!code->isArrowFunctionExpression()) {
                    for (const auto& binding : code->identifierInfos()) {
                        if (binding.m_name == code->functionName() && !binding.m_isExplicitlyDeclaredOrParameterName)
                            return toRef(String::emptyString());
                    }
                }
                return toRef(inferredName(code->script()->sourceCode(), code->functionStart().index, code->functionName().string()));
            }
        }
        return toRef(String::emptyString());
    }
    if (object->isScriptFunctionObject()) {
        auto* code = object->asScriptFunctionObject()->interpretedCodeBlock();
        // CompileFunction wraps a body in a synthetic anonymous function.
        // Nested closures have their own names and start after this prefix.
        auto metadata = code->script()->m_embedderMetadata;
        if (metadata && metadata->info.functionBodyOffset > 0 && code->functionStart().index < static_cast<size_t>(metadata->info.functionBodyOffset))
            return toRef(name.isString() ? name.asString() : String::emptyString());
        if (kind == FunctionName::Name && !code->isClassConstructor())
            return toRef(code->functionName().string());
        if (kind == FunctionName::Debug && (!name.isString() || !name.asString()->length())) {
            if (!code->isClassConstructor() && code->functionName().string()->length())
                return toRef(code->functionName().string());
            return functionName(state, function, FunctionName::Inferred);
        }
    }
    if (name.isString()) {
        return toRef(name);
    }
    if (object->isFunctionObject()) {
        return toRef(object->asFunctionObject()->codeBlock()->functionName().string());
    }
    return toRef(String::emptyString());
}

bool V8Operations::collectNativeDeclarations(ContextRef* context, StringRef* source, std::vector<NativeDeclaration>& declarations)
{
    std::vector<esprima::NativeDeclaration> ranges;
    if (!esprima::collectNativeDeclarations(toImpl(context), StringView(toImpl(source)), ranges))
        return false;
    declarations.reserve(ranges.size());
    for (const auto& item : ranges)
        declarations.push_back({ item.start, item.end, item.nameStart, item.nameEnd });
    return true;
}

ValueRef* V8Operations::runExtension(ExecutionStateRef* state, StringRef* code, StringRef* name, OptionalRef<ObjectRef> bindings)
{
    auto& exec = *toImpl(state);
    auto* source = ScriptSource::createFromString(toImpl(code));
    auto* script = exec.context()->scriptParser().initializeScript(nullptr, 0, source, toImpl(name), nullptr, false, false, false, bindings.hasValue()).scriptThrowsExceptionIfParseError(exec);
    scriptInfo(toRef(script));
    Optional<Object*> nativeBindings;
    if (bindings)
        nativeBindings = toImpl(bindings.value());
    return toRef(script->executeWithBindings(exec, false, false, nativeBindings));
}

bool V8Operations::isFunctionParameter(StringRef* name)
{
    return EscargotLexer::isIdentifierName(toImpl(name));
}

FunctionObjectRef* V8Operations::compileFunction(ExecutionStateRef* state, StringRef* name, StringRef* body,
                                                 size_t count, StringRef** arguments, size_t scopeCount, ObjectRef** scopes)
{
    auto& exec = *toImpl(state);
    auto* context = exec.context();
    // CompileFunction supplies names, not a snippet of parameter syntax.
    // The caller checked each name with isFunctionParameter, so commas
    // and spaces unambiguously delimit names in the generated prefix.
    StringBuilder wrapper;
    wrapper.appendString("(function (", &exec);
    for (size_t i = 0; i < count; ++i) {
        if (i)
            wrapper.appendString(", ", &exec);
        wrapper.appendString(toImpl(arguments[i]), &exec);
    }
    size_t parameterEnd = wrapper.contentLength();
    wrapper.appendString(") {\n", &exec);
    wrapper.appendString(toImpl(body), &exec);
    wrapper.appendString("\n})", &exec);
    auto* source = ScriptSource::createFromString(wrapper.finalize(&exec));
    source->m_hostParameterEnd = static_cast<uint32_t>(parameterEnd);
    auto* script = context->scriptParser().initializeScript(toImpl(body), 1, source, toImpl(name), nullptr,
                                                            false, false, false, scopeCount != 0, false, false, false, true, false)
                       .scriptThrowsExceptionIfParseError(exec);
    auto* top = script->topCodeBlock();
    if (!top->hasChildren() || top->children().size() != 1 || top->childBlockAt(0)->src().end + 1 != source->length()) {
        ErrorObject::throwBuiltinError(exec, ErrorCode::SyntaxError, "Invalid function body");
    }

    auto* global = new GlobalEnvironmentRecord(exec, top, context->globalObject(), context->globalDeclarativeRecord(), context->globalDeclarativeStorage());
    auto* outer = new LexicalEnvironment(global, nullptr);
    for (size_t i = 0; i < scopeCount; ++i) {
        outer = new LexicalEnvironment(new ObjectEnvironmentRecord(toImpl(scopes[i])), outer);
    }
    auto* function = new ScriptFunctionObject(exec, context->globalObject()->functionPrototype(), top->childBlockAt(0), outer, true, false);
    function->defineOwnProperty(exec, context->staticStrings().name, ObjectPropertyDescriptor(String::emptyString()));
    return toRef(static_cast<FunctionObject*>(function));
}

V8Operations::ModuleRequestInfo V8Operations::moduleRequest(ScriptRef* script, size_t index)
{
    auto& request = toImpl(script)->moduleData()->m_requestedModules[index];
    ModuleRequestInfo info;
    info.identity = &request;
    info.specifierOffset = request.m_specifierOffset;
    info.attributeOffset = request.m_attributeOffset;
    info.type = static_cast<PlatformRef::ModuleType>(request.m_type);
    if (request.m_resolvedModule)
        info.resolved = toRef(request.m_resolvedModule.value());
    return info;
}

void V8Operations::resolveModule(ScriptRef* script, size_t index, OptionalRef<ScriptRef> target)
{
    auto& request = toImpl(script)->moduleData()->m_requestedModules[index];
    request.m_resolvedModule = target.hasValue() ? toImpl(target.value()) : nullptr;
}

bool V8Operations::hasTopLevelAwait(ScriptRef* script)
{
    auto* native = toImpl(script);
    return native->topCodeBlock() && native->topCodeBlock()->isAsync();
}

Evaluator::LOC V8Operations::stalledAwait(ScriptRef* script)
{
    auto* native = toImpl(script);
    auto* data = native->moduleData();
    if (data->m_asyncEvaluating && data->m_awaitByteCodePosition != SIZE_MAX && hasTopLevelAwait(script)) {
        auto* code = native->topCodeBlock();
        Optional<ByteCodeBlock*> block = code->byteCodeBlock();
        if (block && data->m_awaitByteCodePosition < block->m_code.size()) {
            ByteCodeLOCData locations;
            auto loc = block->computeNodeLOCFromByteCode(code->context(), data->m_awaitByteCodePosition, code, &locations);
            return { loc.line, loc.column, loc.index };
        }
    }
    return { 0, 0, SIZE_MAX };
}

ValueRef* V8Operations::evaluateModule(ExecutionStateRef* state, ScriptRef* script)
{
    auto* native = toImpl(script);
    // ScriptRef::moduleEvaluate exposes the completion to synchronous
    // embedders. V8 returns the graph's promise even on a thrown value.
    native->moduleEvaluation(*toImpl(state));
    auto& capability = native->moduleData()->m_topLevelCapability;
    ASSERT(capability.hasValue());
    return toRef(capability.value().m_promise);
}

void V8Operations::setImportMetaInitializer(ScriptRef* script, ImportMetaInitializer callback)
{
    scriptInfo(script);
    toImpl(script)->m_embedderMetadata->initializeImportMeta = callback;
}

void Script::initializeEmbedderImportMeta(ExecutionState& state, Object* meta)
{
    auto callback = m_embedderMetadata->initializeImportMeta;
    if (callback)
        callback.value()(toRef(&state), toRef(this), toRef(meta));
}

ScriptRef* V8Operations::createSyntheticModule(ContextRef* context, StringRef* name, ValueVectorRef* exports, SyntheticModuleData* data)
{
    auto* native = toImpl(context);
    auto* module = new Script::ModuleData(Platform::ModuleES, native);
    for (size_t i = 0; i < exports->size(); ++i) {
        Script::ExportEntry entry;
        auto binding = AtomicString(native, toImpl(exports->at(i)->asString()));
        entry.m_exportName = binding;
        entry.m_localName = binding;
        module->m_localExportEntries.push_back(entry);
    }
    auto* script = new Script(toImpl(name), ScriptSource::createFromString(String::emptyString()), module, 0, false);
    ScriptInfo info;
    info.resource = name;
    setScriptInfo(toRef(script), info);
    script->m_embedderMetadata->synthetic = data;
    return toRef(script);
}

bool V8Operations::isSyntheticModule(ScriptRef* script)
{
    return !toImpl(script)->topCodeBlock();
}

Script::ModuleExecutionResult Script::evaluateSyntheticModule(ExecutionState& state)
{
    if (m_embedderMetadata && m_embedderMetadata->synthetic) {
        auto* data = m_embedderMetadata->synthetic.value();
        auto error = data->evaluate(data, toRef(&state), toRef(this));
        if (error.hasValue())
            return ModuleExecutionResult(true, toImpl(error.value()));
    }
    return ModuleExecutionResult(false, Value());
}

bool V8Operations::setSyntheticExport(ExecutionStateRef* state, ScriptRef* script, StringRef* name, ValueRef* value)
{
    auto* module = toImpl(script)->moduleData();
    auto& exec = *toImpl(state);
    AtomicString key(exec, toImpl(name));
    for (auto& entry : module->m_localExportEntries) {
        if (entry.m_exportName && entry.m_exportName.value() == key && entry.m_localName) {
            module->m_moduleRecord->setMutableBinding(exec, entry.m_localName.value(), toImpl(value));
            return true;
        }
    }
    ErrorObject::throwBuiltinError(exec, ErrorCode::ReferenceError, "Unknown synthetic module export");
    return false;
}

Optional<PromiseObject*> Script::importDynamically(ExecutionState& state, String* specifier, Platform::ModuleType type)
{
    if (m_embedderMetadata) {
        auto callback = m_embedderMetadata->info.dynamicImport;
        if (callback.hasValue())
            return toImpl(callback.value()(toRef(&state), toRef(this), toRef(specifier), static_cast<PlatformRef::ModuleType>(type)));
    }
    return nullptr;
}

bool V8Operations::promiseHasHandler(PromiseObjectRef* promise)
{
    return toImpl(promise)->hasHandler();
}

void V8Operations::markPromiseAsHandled(PromiseObjectRef* promise)
{
    toImpl(promise)->markAsHandled();
}

// JavaScript values belong to the context, so values referencing that
// same context can be collected with it. Native addresses are opaque.
struct V8ContextData : public gc {
    ValueVector slots;
    Vector<Optional<void*>, GCUtil::gc_malloc_atomic_allocator<Optional<void*>>> pointers;
    Optional<Object*> extras;
    Value promiseHooks[4];
    Value securityToken = Value(Value::EmptyValue);
    Optional<ObjectTemplateAccess*> access;

    Optional<std::mt19937*> randomEngine;

    static V8ContextData* ensure(Optional<V8ContextData*>& data)
    {
        if (!data)
            data = new V8ContextData();
        return data.value();
    }
};

std::mt19937& V8HostHooks::randomEngine(ExecutionState& state)
{
    auto* context = state.context();
    auto data = context->vmInstance()->v8Data();
    if (!data || !data->ownsRandomEngine)
        return ThreadLocal::randEngine();
    auto& engine = V8ContextData::ensure(context->m_embedderData)->randomEngine;
    if (!engine) {
        // Each realm has an independent sequence. A fixed seed intentionally
        // starts every realm at the same point for repeatable executions.
        uint64_t seed = data->randomSeed;
        uint32_t stream = data->fixedRandomSeed ? 0 : data->randomSequence++;
        std::seed_seq sequence{ static_cast<uint32_t>(seed), static_cast<uint32_t>(seed >> 32), stream };
        // Allocate the large non-pointer state lazily and keep it out of GC scans.
        static_assert(std::is_trivially_destructible<std::mt19937>::value, "GC-managed random engine");
        engine = new (GC_MALLOC_ATOMIC(sizeof(std::mt19937))) std::mt19937(sequence);
    }
    return *engine.value();
}

void V8Operations::setSecurityToken(ContextRef* context, OptionalRef<ValueRef> token)
{
    auto* data = V8ContextData::ensure(toImpl(context)->m_embedderData);
    data->securityToken = token ? toImpl(token.value()) : Value(Value::EmptyValue);
}

ValueRef* V8Operations::securityToken(ContextRef* context)
{
    auto* ctx = toImpl(context);
    auto data = ctx->m_embedderData;
    return data && !data->securityToken.isEmpty() ? toRef(data->securityToken) : toRef(ctx->globalObject());
}

class V8AccessPolicy final : public ObjectTemplateAccess {
public:
    V8AccessPolicy()
        : ObjectTemplateAccess({}, {})
    {
    }

    V8AccessPolicy(V8Operations::AccessCallback callback, void* data, const Handler& named, const Handler& indexed)
        : ObjectTemplateAccess(named, indexed)
        , m_callback(callback)
        , m_data(data)
    {
    }

    bool check(ExecutionState& state, Object* object) override
    {
        return m_callback && m_data && m_callback.value()(toRef(&state), toRef(object), false, m_data.value());
    }

    void reject(ExecutionState& state, Object* object) override
    {
        if (m_callback && m_data)
            m_callback.value()(toRef(&state), toRef(object), true, m_data.value());
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "no access");
    }

private:
    Optional<V8Operations::AccessCallback> m_callback;
    Optional<void*> m_data;
};

void V8Operations::setAccessCheck(ObjectTemplateRef* shape, AccessCallback callback, void* data,
                                  const ObjectTemplatePropertyHandlerConfiguration& named,
                                  const ObjectTemplatePropertyHandlerConfiguration& indexed)
{
    toImpl(shape)->setAccessCheck(new V8AccessPolicy(callback, data, named, indexed));
}

ValueRef* V8Operations::templatePrototype(ObjectRef* instance)
{
    auto prototype = toImpl(instance)->rawInternalPrototypeObject();
    return prototype ? toRef(prototype.value()) : ValueRef::createNull();
}

void V8Operations::checkAccess(ExecutionStateRef* state, ObjectRef* receiver)
{
    auto& exec = *toImpl(state);
    auto* object = toImpl(receiver);
    if (auto denied = object->deniedAccess(exec))
        denied->reject(exec, object);
}

void V8Operations::setScriptAbort(ContextRef* context, OptionalRef<ScriptAbort> callback)
{
    toImpl(context)->m_scriptAbortCallback = callback.get();
}

OptionalRef<ContextRef> V8Operations::incumbentContext(ExecutionStateRef* state)
{
    Optional<ExecutionState*> current = toImpl(state);
    while (current) {
        if (!current->isNativeFunctionObjectExecutionContext() && current->lexicalEnvironment())
            return toRef(current->context());
        current = current->parent();
    }
    return {};
}

bool V8Operations::shouldThrowOnError(ExecutionStateRef* state)
{
    return !toImpl(state)->isNativeFunctionObjectExecutionContext() && toImpl(state)->inStrictMode();
}

OptionalRef<ObjectTemplateAccess> V8Operations::deniedGlobalAccess(ExecutionStateRef* current, GlobalObjectProxyObjectRef* object)
{
    auto& state = *toImpl(current);
    auto* proxy = toImpl(object);
    static V8AccessPolicy deny;
    auto target = proxy->target();
    if (!target) {
        auto remote = proxy->remote();
        return remote ? remote->access : &deny;
    }
    auto* caller = state.context();
    if (caller->globalObject() == target.value())
        return {};
    auto* owner = target->object()->codeBlock()->context();
    if (securityToken(toRef(caller)) == securityToken(toRef(owner)))
        return {};
    auto data = owner->m_embedderData;
    if (!data || !data->access)
        return &deny;
    auto access = data->access;
    return access->check(state, proxy) ? OptionalRef<ObjectTemplateAccess>() : access.unwrap();
}

class V8GlobalProxyBase : public GlobalObjectProxyObject {
public:
    explicit V8GlobalProxyBase(ExecutionState& state)
        : GlobalObjectProxyObject(state, state.context()->globalObject(),
                                  [](ExecutionStateRef*, GlobalObjectProxyObjectRef*, GlobalObjectRef*,
                                     GlobalObjectProxyObjectRef::AccessOperationType, OptionalRef<AtomicStringRef>) {})
    {
    }

    Optional<ObjectTemplateAccess*> deniedAccess(ExecutionState& state) override
    {
        return V8Operations::deniedGlobalAccess(toRef(&state), toRef(static_cast<GlobalObjectProxyObject*>(this))).get();
    }
};

using V8GlobalProxy = AccessCheckedObject<V8GlobalProxyBase>;
static_assert(sizeof(V8GlobalProxy) == sizeof(GlobalObjectProxyObject), "Global proxy must use the native GC descriptor");

OptionalRef<ObjectRef> V8Operations::newRemote(ExecutionStateRef* state, ObjectTemplateRef* shape, bool global, OptionalRef<ObjectRef> reuse)
{
    auto& exec = *toImpl(state);
    auto* native = toImpl(shape);
    auto access = native->accessCheck();
    if (!access)
        return {};
    if (!global)
        return toRef(native->instantiateRemote(exec));

    Optional<GlobalObjectProxyObject*> proxy;
    if (reuse) {
        auto* object = toImpl(reuse.value());
        if (!object->isGlobalObjectProxyObject())
            return {};
        proxy = object->asGlobalObjectProxyObject();
    } else {
        proxy = new V8GlobalProxy(exec);
    }
    proxy->makeRemote(access.value(), new Object(exec, Object::PrototypeIsNull));
    return toRef(static_cast<Object*>(proxy.value()));
}

OptionalRef<ObjectRef> V8Operations::remotePrototype(ObjectRef* proxy)
{
    auto remote = toImpl(proxy)->asGlobalObjectProxyObject()->remote();
    return remote ? toRef(remote->prototype) : nullptr;
}

bool V8Operations::attachGlobal(ExecutionStateRef* state, OptionalRef<ObjectRef> reuse, OptionalRef<ObjectTemplateRef> shape)
{
    auto& exec = *toImpl(state);
    auto* ctx = exec.context();
    auto* global = ctx->globalObject();
    Optional<GlobalObjectProxyObject*> proxy;
    if (reuse) {
        auto* object = toImpl(reuse.value());
        if (!object->isGlobalObjectProxyObject() || object->asGlobalObjectProxyObject()->target())
            return false;
        proxy = object->asGlobalObjectProxyObject();
        proxy->setTarget(global);
    } else {
        proxy = new V8GlobalProxy(exec);
    }
    if (shape) {
        auto access = toImpl(shape.value())->accessCheck();
        if (access)
            V8ContextData::ensure(ctx->m_embedderData)->access = access;
    }
    ctx->setGlobalObjectProxy(proxy.value());
    return true;
}

bool V8Operations::isGlobalAttached(ContextRef* context)
{
    auto* ctx = toImpl(context);
    auto* proxy = ctx->globalObjectProxy();
    return !proxy->isGlobalObjectProxyObject() || proxy->asGlobalObjectProxyObject()->target().unwrap() == ctx->globalObject();
}

void V8Operations::detachGlobal(ContextRef* context)
{
    auto* proxy = toImpl(context)->globalObjectProxy();
    if (proxy->isGlobalObjectProxyObject() && isGlobalAttached(context)) {
        proxy->asGlobalObjectProxyObject()->detach();
    }
}

void V8Operations::setContextPromiseHooks(ContextRef* context, ValueRef* const (&hooks)[4])
{
    auto* data = V8ContextData::ensure(toImpl(context)->m_embedderData);
    for (size_t i = 0; i < 4; ++i)
        data->promiseHooks[i] = toImpl(hooks[i]);
}

OptionalRef<ValueRef> V8Operations::contextPromiseHook(ContextRef* context, VMInstanceRef::PromiseHookType type)
{
    auto data = toImpl(context)->m_embedderData;
    if (!data || data->promiseHooks[type].isUndefined())
        return {};
    return toRef(data->promiseHooks[type]);
}

uint32_t V8Operations::contextSlotCount(ContextRef* context)
{
    auto data = toImpl(context)->m_embedderData;
    return data ? static_cast<uint32_t>(data->slots.size()) : 0;
}

ValueRef* V8Operations::contextSlot(ContextRef* context, uint32_t index)
{
    auto data = toImpl(context)->m_embedderData;
    if (!data || index >= data->slots.size())
        return ValueRef::createUndefined();
    return toRef(data->slots[index]);
}

OptionalRef<void> V8Operations::contextPointer(ContextRef* context, uint32_t index)
{
    auto data = toImpl(context)->m_embedderData;
    if (!data || index >= data->pointers.size())
        return nullptr;
    return data->pointers[index].unwrap();
}

void V8Operations::setContextSlot(ContextRef* context, uint32_t index, ValueRef* value, OptionalRef<void> pointer)
{
    auto* data = V8ContextData::ensure(toImpl(context)->m_embedderData);
    if (index >= data->slots.size())
        data->slots.resize(index + 1);
    data->slots[index] = toImpl(value);
    if (pointer && index >= data->pointers.size())
        data->pointers.resize(index + 1);
    if (index < data->pointers.size())
        data->pointers[index] = pointer.get();
}

ObjectRef* V8Operations::extrasBindingObject(ExecutionStateRef* state)
{
    auto& exec = *toImpl(state);
    auto* data = V8ContextData::ensure(exec.context()->m_embedderData);
    if (!data->extras)
        data->extras = new Object(exec, Object::PrototypeIsNull);
    return toRef(data->extras.value());
}

struct V8ContinuationData : public gc {
    explicit V8ContinuationData(Value value)
        : value(value)
    {
    }
    Value value;
};

ValueRef* V8Operations::continuationData(VMInstanceRef* vm)
{
    auto data = toImpl(vm)->continuationData();
    return data ? toRef(data->value) : ValueRef::createUndefined();
}

void V8Operations::setContinuationData(VMInstanceRef* vm, ValueRef* value)
{
    auto* instance = toImpl(vm);
    if (value->isUndefined()) {
        instance->setContinuationData(nullptr);
    } else {
        instance->setContinuationData(new V8ContinuationData(toImpl(value)));
    }
}

std::string V8Operations::numberText(double value)
{
    if (std::isnan(value))
        return "NaN";
    if (std::isinf(value))
        return value < 0 ? "-Infinity" : "Infinity";
    return String::fromDouble(value)->toNonGCUTF8StringData();
}

static bool isHeapEdge(Value value, const V8Operations::HeapVisitor& visitor)
{
    return value.isPointerValue() || (visitor.exposeNumbers && value.isNumber());
}

void V8Operations::visitContextRoots(ContextRef* context, HeapVisitor& visitor)
{
    auto* ctx = toImpl(context);
    visitor.internal("global", toRef(ctx->globalObject()));
    auto& storage = *ctx->globalDeclarativeStorage();
    auto& record = *ctx->globalDeclarativeRecord();
    for (size_t i = 0; i < storage.size(); ++i) {
        Value value = storage[i];
        if (isHeapEdge(value, visitor)) {
            visitor.variable(toRef(record[i].m_name.string()), toRef(value));
        }
    }
    if (auto data = ctx->m_embedderData) {
        if (isHeapEdge(data->securityToken, visitor))
            visitor.internal("security token", toRef(data->securityToken));
        for (Value value : data->slots) {
            if (isHeapEdge(value, visitor)) {
                visitor.internal("embedder data", toRef(value));
            }
        }
        for (Value hook : data->promiseHooks) {
            if (hook.isObject())
                visitor.internal("promise hook", toRef(hook));
        }
        if (data->extras) {
            visitor.internal("extras", toRef(data->extras.value()));
        }
    }
}

class V8ShapeRef : public gc {
public:
    enum Kind { Unknown,
                Undefined,
                Null,
                Boolean,
                Number,
                String,
                BigInt,
                Symbol,
                Plain,
                Array };
    Kind kind = Unknown;
    Optional<ObjectStructure*> structure;
    Optional<Object*> prototype;
};

void V8Operations::readShape(V8ShapeRef& shape, ValueRef* value)
{
    auto v = toImpl(value);
    if (v.isUndefined())
        shape.kind = V8ShapeRef::Undefined;
    else if (v.isNull())
        shape.kind = V8ShapeRef::Null;
    else if (v.isBoolean())
        shape.kind = V8ShapeRef::Boolean;
    else if (v.isDouble())
        shape.kind = V8ShapeRef::Number;
    else if (v.isString())
        shape.kind = V8ShapeRef::String;
    else if (v.isSymbol())
        shape.kind = V8ShapeRef::Symbol;
    else if (v.isBigInt())
        shape.kind = V8ShapeRef::BigInt;
    else if (v.isObject()) {
        auto* object = v.asObject();
        // Structures alone do not encode the prototype or native class.
        // Decline exotic receivers and objects carrying embedder state.
        if (object->hasVTag(Object::g_objectTag) && !object->hasRareData())
            shape.kind = V8ShapeRef::Plain;
        else if (object->hasVTag(Object::g_arrayObjectTag) && !object->hasRareData() && object->asArrayObject()->isFastModeArray())
            shape.kind = V8ShapeRef::Array;
        else
            return;
        shape.structure = object->structure();
        shape.prototype = object->rawInternalPrototypeObject();
    }
}

V8ShapeRef* V8Operations::captureShape(ValueRef* value)
{
    auto* shape = new V8ShapeRef;
    readShape(*shape, value);
    // Protect a witnessed structure from in-place descriptor changes.
    if (shape->structure)
        shape->structure.value()->markReferencedByInlineCache();
    return shape;
}

bool V8Operations::matchesShape(V8ShapeRef* shape, ValueRef* value)
{
    V8ShapeRef candidate;
    readShape(candidate, value);
    return candidate.kind != V8ShapeRef::Unknown && candidate.kind == shape->kind
        && candidate.structure.unwrap() == shape->structure.unwrap()
        && candidate.prototype.unwrap() == shape->prototype.unwrap();
}

void V8HostHooks::byteCodeCompiled(ByteCodeBlock* block)
{
    // Generation and cache loading run with collection disabled. Deliver
    // events after the host script origin is attached and GC is enabled.
    auto data = block->codeBlock()->context()->vmInstance()->v8Data();
    if (UNLIKELY(data && data->recordCode))
        data->pendingCode.push_back(block);
}

void V8Operations::setCodeEventsEnabled(VMInstanceRef* vm, bool enabled)
{
    if (auto data = toImpl(vm)->v8Data()) {
        data->recordCode = enabled;
        if (!enabled)
            data->pendingCode.clear();
    }
}

std::vector<std::pair<size_t, size_t>> V8Operations::byteCodePositions(ByteCodeBlock* block)
{
    auto* code = block->codeBlock();
    auto metadata = code->script()->m_embedderMetadata;
    size_t prefix = metadata ? metadata->info.functionBodyOffset : 0;
    ByteCodeLOCData data;
    block->fillLOCData(code->context(), &data);
    std::vector<std::pair<size_t, size_t>> positions;
    for (const auto& location : data) {
        if (location.first < block->currentCodeSize() && location.second != SIZE_MAX && location.second >= prefix)
            positions.emplace_back(location.first, location.second - prefix);
    }
    std::sort(positions.begin(), positions.end());
    return positions;
}

void V8Operations::visitCode(VMInstanceRef* vm, OptionalRef<ContextRef> replayContext, const std::function<void(const CodeInfo&)>& visit)
{
    auto* instance = toImpl(vm);
    auto data = instance->v8Data();
    if (!data || !data->recordCode || GC_is_disabled())
        return;
    // Keep the instruction buffers alive if a subscriber runs JS or collects
    // while processing an event. Nested compilations go into the next batch.
    decltype(data->pendingCode) blocks;
    if (replayContext) {
        ExecutionState state(toImpl(replayContext.value()));
        std::vector<ByteCodeBlock*> live;
        iterateSpecificKindOfObject(state, HeapObjectKind::ByteCodeBlockKind, [&](ExecutionState&, void* cell) {
            auto* block = static_cast<ByteCodeBlock*>(cell);
            if (block->m_vm && block->m_vm.value() == instance && block->m_isAccounted)
                live.push_back(block);
        });
        if (live.empty())
            return;
        // The heap visitor must not allocate GC memory. Transfer its raw
        // results to traced storage before any allocation can collect them.
        GC_disable();
        blocks.assign(live.data(), live.data() + live.size());
        GC_enable();
        // A heap walk has no source order. Group each program with its
        // functions and report the outer code before nested declarations.
        auto order = [](ByteCodeBlock* block) {
            auto* code = block->codeBlock();
            auto metadata = code->script()->m_embedderMetadata;
            return std::make_tuple(metadata ? metadata->info.id : -1, code->isKindOfFunction(), code->functionStart().index);
        };
        std::sort(blocks.begin(), blocks.end(), [&](ByteCodeBlock* a, ByteCodeBlock* b) {
            return order(a) < order(b);
        });
    } else {
        blocks = std::move(data->pendingCode);
    }
    for (auto* block : blocks) {
        if (!data->recordCode)
            break;
        if (!block->currentCodeSize())
            continue;
        auto* code = block->codeBlock();
        auto* script = code->script();
        CodeInfo event;
        event.source = toRef(script);
        event.byteCode = block;
        event.address = reinterpret_cast<uintptr_t>(block->m_code.data());
        event.size = block->currentCodeSize();
        auto origin = script->m_embedderMetadata ? script->m_embedderMetadata->info : ScriptInfo();
        if (origin.resource && origin.resource->isString())
            event.script = origin.resource->asString()->toStdUTF8String();
        else if (!script->m_embedderMetadata)
            event.script = script->srcName()->toNonGCUTF8StringData();
        event.line = origin.lineOffset + 1;
        event.column = origin.columnOffset + 1;
        if (code->isKindOfFunction()) {
            event.kind = CodeInfo::Function;
            event.name = code->functionName().string()->toNonGCUTF8StringData();
            auto location = functionLocation(code, origin.functionBodyOffset);
            event.line += location.line;
            event.column = location.column + 1 + (location.line ? 0 : origin.columnOffset);
        } else {
            event.kind = code->isEvalCode() ? CodeInfo::Eval : CodeInfo::Script;
            if (replayContext) {
                event.name = std::move(event.script);
                event.script.clear();
                event.line = event.column = 0;
            }
        }
        visit(event);
    }
}

void V8Operations::setAllocationSampler(VMInstanceRef* vm, OptionalRef<V8AllocationSampler> sampler)
{
    toImpl(vm)->m_allocationSampler = sampler.get();
}

void VMInstance::sampleObjectAllocationSlow(ExecutionState& state, Object* object)
{
    // An object can be a stack temporary. Only collector allocations may be
    // the target of a sampled weak reference. No JS properties are consulted.
    const size_t bytes = V8Operations::shallowSize(toRef(Value(object)));
    if (!bytes)
        return;
    auto* sampler = m_allocationSampler.value();
    sampler->remaining -= bytes;
    if (sampler->remaining <= 0)
        sampler->record(toRef(&state), toRef(object), bytes, GC_get_gc_no());
}

std::vector<V8Operations::AllocationFrame> V8Operations::allocationStack(ExecutionStateRef* state, size_t depth)
{
    // Allocation sites need function starts, not the PC of each caller.
    // Avoid regenerating bytecode location tables while sampling the heap.
    StackTraceDataOnStackVector trace;
    SandBox::createStackTrace(trace, *toImpl(state));
    std::vector<AllocationFrame> result;
    const size_t count = std::min(depth, trace.size());
    for (size_t i = count; i > 0; --i) {
        auto& item = trace[i - 1];
        AllocationFrame frame;
        frame.name = item.functionName->toNonGCUTF8StringData();
        if (item.script) {
            auto info = scriptInfo(toRef(item.script.value()));
            auto start = item.callee ? functionInfo(toRef(item.callee.value())) : FunctionInfo();
            frame.scriptId = info.id;
            frame.scriptName = info.resource && info.resource->isString()
                ? info.resource->asString()->toStdUTF8String()
                : item.srcName->toNonGCUTF8StringData();
            frame.position = std::max(0, start.position);
            frame.line = std::max(0, start.line) + 1 + info.lineOffset;
            frame.column = std::max(0, start.column) + 1 + (start.line > 0 ? 0 : info.columnOffset);
        }
        result.push_back(std::move(frame));
    }
    if (result.empty()) {
        result.emplace_back();
        result.back().name = trace.size() ? "(JS)" : "(V8 API)";
    }
    return result;
}

OptionalRef<uint8_t> V8Operations::allocationBase(const void* address)
{
    OptionalRef<uint8_t> base = static_cast<uint8_t*>(GC_base(const_cast<void*>(address)));
#if defined(GC_DEBUG)
    // CppHeap records are keyed by the payload, past the debug header.
    if (base)
        return static_cast<uint8_t*>(GC_USR_PTR_FROM_BASE(base.value()));
#endif
    return base;
}

size_t V8Operations::allocationSize(const void* object)
{
#if defined(GC_DEBUG)
    // GC_size expects the allocation including its header.
    return GC_size(GC_base_C(object));
#else
    return GC_size(object);
#endif
}

size_t V8Operations::shallowSize(ValueRef* value)
{
    auto v = toImpl(value);
    if (!v.isPointerValue())
        return 0;
    Optional<void*> base = GC_base(v.asPointerValue());
    if (!base)
        return 0;
    size_t bytes = GC_size(base.value());
    if (v.isObject()) {
        auto* object = v.asObject();
        // Property and indexed buffers are owned by the cell, but are
        // separate allocations in Escargot. Do not count an inline buffer twice.
        auto account = [&](Optional<const ObjectPropertyValue*> values) {
            if (!values)
                return;
            Optional<void*> allocation = GC_base(const_cast<ObjectPropertyValue*>(values.value()));
            if (allocation && allocation.value() != base.value())
                bytes += GC_size(allocation.value());
        };
        account(object->m_values.data());
        if (object->isArrayObject() && object->asArrayObject()->isFastModeArray())
            account(object->asArrayObject()->storage());
    }
    return bytes;
}

void V8Operations::visitObjectEdges(ObjectRef* object, HeapVisitor& visitor)
{
    auto* obj = toImpl(object);
    // Read storage directly. Even asking for own keys or a prototype via
    // ordinary lookup can run a host interceptor or a proxy trap.
    if (auto prototype = obj->rawInternalPrototypeObject()) {
        visitor.internal("[[Prototype]]", toRef(prototype.value()));
    }
    if (obj->isScriptFunctionObject()) {
        auto* function = obj->asScriptFunctionObject();
        ExecutionState exec(function->codeBlock()->context());
        auto visit = [&](AtomicString name, bool isMutable, Value value) {
            auto* key = toRef(name.string());
            if (isMutable)
                visitor.mutableBinding(key);
            if (isHeapEdge(value, visitor))
                visitor.variable(key, toRef(value));
        };
        Optional<LexicalEnvironment*> current = function->outerEnvironment();
        while (current && visitor.enterEnvironment(current.value())) {
            auto* env = current->record();
            current = current->outerEnvironment();
            if (env->isGlobalEnvironmentRecord())
                break;
            if (env->isObjectEnvironmentRecord()) {
                visitor.internal("with", toRef(env->asObjectEnvironmentRecord()->bindingObject()));
                continue;
            }
            auto* declarative = env->asDeclarativeEnvironmentRecord();
            if (env->isModuleEnvironmentRecord()) {
                for (const auto& binding : env->asModuleEnvironmentRecord()->moduleBindings())
                    visit(binding.m_localName, binding.m_isMutable, binding.m_value);
            } else if (declarative->isFunctionEnvironmentRecord()) {
                auto* fn = declarative->asFunctionEnvironmentRecord();
                if (Optional<IdentifierRecordVector*> records = fn->getRecordVector()) {
                    for (size_t i = 0; i < records.value()->size(); ++i) {
                        const auto& item = (*records.value())[i];
                        visit(item.m_name, item.m_isMutable, fn->getHeapValueByIndex(exec, i));
                    }
                } else {
                    const auto& identifiers = fn->functionObject()->interpretedCodeBlock()->identifierInfos();
                    for (const auto& item : identifiers) {
                        if (!item.m_needToAllocateOnStack && item.m_indexForIndexedStorage != SIZE_MAX)
                            visit(item.m_name, item.m_isMutable, fn->getHeapValueByIndex(exec, item.m_indexForIndexedStorage));
                    }
                }
            } else if (declarative->isDeclarativeEnvironmentRecordIndexed()) {
                auto* block = declarative->asDeclarativeEnvironmentRecordIndexed();
                for (const auto& item : block->m_blockInfo->identifiers()) {
                    if (!item.m_needToAllocateOnStack && item.m_indexForIndexedStorage != SIZE_MAX)
                        visit(item.m_name, item.m_isMutable, block->m_heapStorage[item.m_indexForIndexedStorage]);
                }
            } else if (declarative->isDeclarativeEnvironmentRecordNotIndexed()) {
                auto* block = declarative->asDeclarativeEnvironmentRecordNotIndexed();
                for (size_t i = 0; i < block->m_recordVector.size(); ++i) {
                    auto& binding = block->m_recordVector[i];
                    visit(binding.m_name, binding.m_isMutable, block->m_heapStorage[i]);
                }
            }
        }
    }
    auto* structure = obj->structure();
    for (size_t i = 0; i < structure->propertyCount(); ++i) {
        if (structure->propertyDescriptor(i).isAccessorProperty()) {
            auto* pair = Value(obj->m_values[i]).asPointerValue()->asJSGetterSetter();
            if (pair->hasGetter())
                visitor.internal("get", toRef(pair->getter()));
            if (pair->hasSetter())
                visitor.internal("set", toRef(pair->setter()));
        }
        if (!structure->propertyDescriptor(i).isPlainDataProperty())
            continue;
        Value value = obj->m_values[i];
        if (!isHeapEdge(value, visitor))
            continue;
        if (structure->isIndexProperty(i)) {
            visitor.element(structure->indexPropertyName(i), toRef(value));
        } else {
            Value name = structure->nonIndexPropertyName(i).toValue();
            visitor.property(toRef(name.isSymbol() ? name.asSymbol()->symbolDescriptiveString() : name.asString()), toRef(value));
        }
    }
    if (obj->isArrayObject() && obj->asArrayObject()->isFastModeArray()) {
        auto* array = obj->asArrayObject();
        for (uint32_t i = 0; i < array->fastModeArrayLength(); ++i) {
            Value item = array->getFastModeValue(i);
            if (isHeapEdge(item, visitor))
                visitor.element(i, toRef(item));
        }
    }

    else if (obj->isBoundFunctionObject()) {
        visitor.internal("target", toRef(obj->asBoundFunctionObject()->targetFunction()));
    } else if (obj->isMapObject()) {
        for (const auto& entry : obj->asMapObject()->storage()) {
            Value key = entry.first;
            Value value = entry.second;
            if (isHeapEdge(key, visitor))
                visitor.internal("key", toRef(key));
            if (!key.isEmpty() && isHeapEdge(value, visitor))
                visitor.internal("value", toRef(value));
        }
    } else if (obj->isSetObject()) {
        for (Value entry : obj->asSetObject()->storage()) {
            if (isHeapEdge(entry, visitor))
                visitor.internal("value", toRef(entry));
        }
    } else if (obj->isArrayBufferView()) {
        Optional<ArrayBuffer*> buffer = obj->asArrayBufferView()->buffer();
        if (buffer)
            visitor.internal("buffer", toRef(buffer.value()));
    } else if (obj->isPromiseObject()) {
        auto* promise = obj->asPromiseObject();
        if (promise->state() != PromiseObject::Pending && isHeapEdge(promise->promiseResult(), visitor))
            visitor.internal("result", toRef(promise->promiseResult()));
    } else if (obj->isProxyObject()) {
        auto* proxy = obj->asProxyObject();
        Optional<Object*> target = proxy->target();
        Optional<Object*> handler = proxy->handler();
        if (target)
            visitor.internal("target", toRef(target.value()));
        if (handler)
            visitor.internal("handler", toRef(handler.value()));
    } else if (obj->isGlobalObjectProxyObject()) {
        auto* proxy = obj->asGlobalObjectProxyObject();
        if (auto target = proxy->target())
            visitor.internal("target", toRef(target.value()));
        else if (auto remote = proxy->remote())
            visitor.internal("remote prototype", toRef(remote->prototype));
    }
}

namespace {

class FreezeGraph final : public V8Operations::HeapVisitor {
public:
    explicit FreezeGraph(ExecutionState& state)
        : state(state)
    {
    }
    bool enterEnvironment(void* environment) override
    {
        return environments.insert(static_cast<LexicalEnvironment*>(environment)).second;
    }
    void mutableBinding(StringRef* name) override
    {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Cannot DeepFreeze non-const value %s", toImpl(name));
    }
    void property(StringRef*, ValueRef* value) override { add(toImpl(value)); }
    void element(uint32_t, ValueRef* value) override { add(toImpl(value)); }
    void variable(StringRef*, ValueRef* value) override { add(toImpl(value)); }
    void internal(const char*, ValueRef* value) override { add(toImpl(value)); }

    void add(Value value)
    {
        if (value.isObject()) {
            auto* object = value.asObject();
            if (seen.insert(object).second)
                objects.pushBack(object);
        }
    }

    ExecutionState& state;
    template <typename T>
    using Visited = HashSet<T*, std::hash<T*>, std::equal_to<T*>, GCUtil::gc_malloc_allocator<T*>>;
    Visited<Object> seen;
    Visited<LexicalEnvironment> environments;
    Vector<Object*, GCUtil::gc_malloc_allocator<Object*>> objects;
};

static Optional<String*> unsupportedFreezeType(ExecutionState& state, Object* object)
{
    if (object->isDateObject() || object->isTypedArrayObject()
        || (object->isRegExpObject() && !object->isRegExpPrototypeObject()))
        return objectTag(state, object);
    if (object->isErrorObject())
        return String::fromASCII("Error");
    if (object->isMapObject())
        return String::fromASCII("Map");
    if (object->isSetObject())
        return String::fromASCII("Set");
    if (object->isWeakMapObject())
        return String::fromASCII("WeakMap");
    if (object->isWeakSetObject())
        return String::fromASCII("WeakSet");
    if (object->isSharedArrayBufferObject())
        return String::fromASCII("SharedArrayBuffer");
    if (object->isArrayBufferObject())
        return String::fromASCII("ArrayBuffer");
    if (object->isBoundFunctionObject())
        return String::fromASCII("Function");
    if (object->isGeneratorObject() || object->isAsyncGeneratorObject())
        return String::fromASCII("Generator");
    if (object->isArgumentsObject())
        return String::fromASCII("Arguments");
    if (object->isArrayIteratorObject() || object->isSetIteratorObject() || object->isMapIteratorObject())
        return objectTag(state, object);
    if (object->isPromiseObject() || object->isArrayBufferView() || object->isIteratorObject()
        || object->isModuleNamespaceObject() || object->isWeakRefObject() || object->isFinalizationRegistryObject()
        || object->isShadowRealmObject() || object->isDisposableStackObject() || object->isAsyncDisposableStackObject())
        return String::fromASCII("Object");
#if defined(ENABLE_INTL)
    if (object->isIntlLocaleObject() || object->isIntlDateTimeFormatObject() || object->isIntlRelativeTimeFormatObject()
        || object->isIntlListFormatObject() || object->isIntlPluralRulesObject() || object->isIntlDisplayNamesObject()
        || object->isIntlDurationFormatObject() || object->isIntlSegmenterObject() || object->isIntlSegmentsObject()
        || (object->hasInternalSlot() && object->internalSlot()->hasOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyInitializedIntlObject()))))
        return String::fromASCII("Object");
#endif
    return nullptr;
}

} // namespace

void V8Operations::sealExternal(ObjectRef* object)
{
    // External values are empty and non-extensible even before a context
    // has been entered. Object::preventExtensions requires an execution state.
    auto* native = toImpl(object);
    native->markThisObjectDontNeedStructureTransitionTable();
    native->ensureRareData()->m_isExtensible = false;
}

void V8Operations::deepFreeze(ExecutionStateRef* state, FreezeEmbedder callback, void* opaque)
{
    auto& exec = *toImpl(state);
    auto* context = exec.context();
    FreezeGraph graph(exec);
    auto& record = *context->globalDeclarativeRecord();
    auto& storage = *context->globalDeclarativeStorage();
    for (size_t i = 0; i < storage.size(); ++i) {
        if (record[i].m_isMutable)
            graph.mutableBinding(toRef(record[i].m_name.string()));
        graph.add(storage[i]);
    }

    // Materialize intrinsics before changing their property attributes. An
    // installer may reference other built-ins which have not been read yet.
    auto* global = context->globalObject();
#define ADD_INTRINSIC(name, type, group) graph.add(Value(global->name()));
    GLOBALOBJECT_BUILTIN_ALL_LIST(ADD_INTRINSIC)
#undef ADD_INTRINSIC
    visitContextRoots(toRef(context), graph);

    // Validate the entire graph before freezing the first object. Walk
    // descriptors and captured bindings without evaluating JS getters.
    for (size_t i = 0; i < graph.objects.size(); ++i) {
        auto* obj = graph.objects[i];
        if (auto type = unsupportedFreezeType(exec, obj))
            ErrorObject::throwBuiltinError(exec, ErrorCode::TypeError, "Cannot DeepFreeze object of type %s", type.value());
        if (!callback(toRef(obj), graph, opaque))
            ErrorObject::throwBuiltinError(exec, ErrorCode::TypeError, "Cannot DeepFreeze object of type Object");
        auto* structure = obj->structure();
        for (size_t j = 0; j < structure->propertyCount(); ++j) {
            auto desc = structure->propertyDescriptor(j);
            if (desc.isNativeAccessorProperty() && desc.nativeGetterSetterData()->m_getter == VMInstance::functionPrototypeNativeGetter) {
                graph.add(obj->getOwnDataPropertyUtilForObject(exec, j, obj));
            }
        }
        visitObjectEdges(toRef(obj), graph);
    }

    for (auto* obj : graph.objects) {
        if (!obj->isGlobalObjectProxyObject() && !Object::setIntegrityLevel(exec, obj, false))
            ErrorObject::throwBuiltinError(exec, ErrorCode::TypeError, "Cannot DeepFreeze object of type Object");
    }
}


uintptr_t V8Operations::stackAddress()
{
    return reinterpret_cast<uintptr_t>(currentStackPointer());
}

uintptr_t V8Operations::stackLimit()
{
    return ThreadLocal::stackLimit();
}

void V8Operations::applyStackLimit(uintptr_t nativeLimit, uintptr_t requestedLimit)
{
    // Embedders may tighten the guard, but must leave the engine's native
    // emergency stack space available to report an overflow.
#ifdef STACK_GROWS_DOWN
    ThreadLocal::g_stackLimit = std::max(nativeLimit, requestedLimit);
#else
    ThreadLocal::g_stackLimit = requestedLimit ? std::min(nativeLimit, requestedLimit) : nativeLimit;
#endif
}


} // namespace Escargot
