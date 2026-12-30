/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_OPERATIONS_H
#define ESCARGOT_V8_OPERATIONS_H

#include <EscargotPublic.h>
#include "V8Activity.h"
#include "V8PropertyFilter.h"
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Escargot {

class ByteCodeBlock;
class ObjectTemplateAccess;
class V8ShapeRef;
struct WASMModuleData;

class V8AllocationSampler {
public:
    double remaining;
    virtual void record(ExecutionStateRef* state, ObjectRef* object, size_t size, uint64_t epoch) = 0;

protected:
    ~V8AllocationSampler() = default;
};

// Adapter-only operations that need runtime types. No runtime or V8 objects
// cross this boundary. Both sides use the same public Ref representation.
class ESCARGOT_EXPORT V8Operations {
public:
    static uintptr_t stackAddress();
    static uintptr_t stackLimit();
    static void applyStackLimit(uintptr_t nativeLimit, uintptr_t requestedLimit);


    class HeapVisitor {
    public:
        bool exposeNumbers = false;
        virtual void property(StringRef* name, ValueRef* target) = 0;
        virtual void element(uint32_t index, ValueRef* target) = 0;
        virtual void internal(const char* name, ValueRef* target) = 0;
        virtual bool enterEnvironment(void*) { return true; }
        virtual void mutableBinding(StringRef*) {}
        virtual void variable(StringRef* name, ValueRef* target) = 0;
    };
    static void sealExternal(ObjectRef* object);
    using FreezeEmbedder = bool(ObjectRef*, HeapVisitor&, void*);
    static void deepFreeze(ExecutionStateRef* state, FreezeEmbedder callback, void* data);
    static void visitContextRoots(ContextRef* context, HeapVisitor& visitor);
    static void visitObjectEdges(ObjectRef* object, HeapVisitor& visitor);
    static size_t shallowSize(ValueRef* value);
    static OptionalRef<uint8_t> allocationBase(const void* address);
    static size_t allocationSize(const void* object);
    static void setAllocationSampler(VMInstanceRef* vm, OptionalRef<V8AllocationSampler> sampler);
    struct AllocationFrame {
        std::string name;
        std::string scriptName;
        int scriptId = 0;
        int position = 0;
        int line = 0;
        int column = 0;
    };
    static std::vector<AllocationFrame> allocationStack(ExecutionStateRef* state, size_t depth);
    struct CodeInfo {
        enum Kind { Script,
                    Function,
                    Eval };
        Kind kind;
        ScriptRef* source;
        ByteCodeBlock* byteCode;
        uintptr_t address;
        size_t size;
        std::string name;
        std::string script;
        int line;
        int column;
    };
    static void setCodeEventsEnabled(VMInstanceRef* vm, bool enabled);
    static std::vector<std::pair<size_t, size_t>> byteCodePositions(ByteCodeBlock* block);
    static void visitCode(VMInstanceRef* vm, OptionalRef<ContextRef> replayContext, const std::function<void(const CodeInfo&)>& visit);
    static std::string numberText(double value);
    static V8ShapeRef* captureShape(ValueRef* value);
    static bool matchesShape(V8ShapeRef* shape, ValueRef* value);

    using DynamicImport = PromiseObjectRef*(ExecutionStateRef*, ScriptRef*, StringRef*, PlatformRef::ModuleType);
    struct ScriptInfo {
        int id = -1;
        int lineOffset = 0;
        int columnOffset = 0;
        int options = 0;
        int functionBodyOffset = 0;
        OptionalRef<DynamicImport> dynamicImport;
        OptionalRef<ValueRef> resource;
        OptionalRef<ValueRef> sourceMap;
        OptionalRef<ValueVectorRef> hostOptions;
    };
    static OptionalRef<ByteCodeBlock> scriptCode(ScriptRef* script);
    static ValueRef* runScript(ExecutionStateRef* state, ScriptRef* script, ByteCodeBlock* code);
    static OptionalRef<ValueRef> scriptFunction(ScriptRef* script, bool create);
    static ScriptInfo scriptInfo(ScriptRef* script);
    static void setScriptInfo(ScriptRef* script, const ScriptInfo& info);
    struct CompileOptions {
        bool produce;
        bool eager;
        bool followAll;
        bool followPerFunction;
        std::function<bool(int)> consume;
    };
    static ValueRef* configureCompilation(ExecutionStateRef* state, ScriptRef* script, const CompileOptions* options);
    static std::vector<int> compileHints(ScriptRef* script);
    static void inheritCompileHints(ScriptRef* script, ScriptRef* parent);
    struct SyntheticModuleData {
        using Evaluate = OptionalRef<ValueRef> (*)(SyntheticModuleData*, ExecutionStateRef*, ScriptRef*);
        explicit SyntheticModuleData(Evaluate callback)
            : evaluate(callback)
        {
        }
        Evaluate evaluate;
    };
    using ImportMetaInitializer = void (*)(ExecutionStateRef*, ScriptRef*, ObjectRef*);
    static void setImportMetaInitializer(ScriptRef* script, ImportMetaInitializer callback);
    static ScriptRef* createSyntheticModule(ContextRef* context, StringRef* name, ValueVectorRef* exports, SyntheticModuleData* data);
    static bool setSyntheticExport(ExecutionStateRef* state, ScriptRef* script, StringRef* name, ValueRef* value);
    static bool isSyntheticModule(ScriptRef* script);
    struct ModuleRequestInfo {
        PlatformRef::ModuleType type;
        const void* identity;
        int specifierOffset;
        int attributeOffset;
        OptionalRef<ScriptRef> resolved;
    };
    static ModuleRequestInfo moduleRequest(ScriptRef* script, size_t index);
    static void resolveModule(ScriptRef* script, size_t index, OptionalRef<ScriptRef> target);
    static bool hasTopLevelAwait(ScriptRef* script);
    static Evaluator::LOC stalledAwait(ScriptRef* script);
    static ValueRef* evaluateModule(ExecutionStateRef* state, ScriptRef* script);
    static ValueRef* continuationData(VMInstanceRef* vm);
    static void setContinuationData(VMInstanceRef* vm, ValueRef* value);
    static void setContextPromiseHooks(ContextRef* context, ValueRef* const (&hooks)[4]);
    static OptionalRef<ValueRef> contextPromiseHook(ContextRef* context, VMInstanceRef::PromiseHookType type);
    static uint32_t contextSlotCount(ContextRef* context);
    static void setSecurityToken(ContextRef* context, OptionalRef<ValueRef> token);
    static ValueRef* securityToken(ContextRef* context);
    using AccessCallback = bool (*)(ExecutionStateRef*, ObjectRef*, bool, void*);
    static void setAccessCheck(ObjectTemplateRef* shape, AccessCallback callback, void* data,
                               const ObjectTemplatePropertyHandlerConfiguration& named,
                               const ObjectTemplatePropertyHandlerConfiguration& indexed);
    static ValueRef* templatePrototype(ObjectRef* instance);
    static void checkAccess(ExecutionStateRef* state, ObjectRef* receiver);
    using ScriptAbort = void(ContextRef*);
    static void setScriptAbort(ContextRef* context, OptionalRef<ScriptAbort> callback);
    static OptionalRef<ContextRef> incumbentContext(ExecutionStateRef* state);
    static bool shouldThrowOnError(ExecutionStateRef* state);
    static OptionalRef<ObjectTemplateAccess> deniedGlobalAccess(ExecutionStateRef* state, GlobalObjectProxyObjectRef* proxy);
    static OptionalRef<ObjectRef> newRemote(ExecutionStateRef* state, ObjectTemplateRef* shape, bool global, OptionalRef<ObjectRef> reuse);
    static OptionalRef<ObjectRef> remotePrototype(ObjectRef* proxy);
    static bool attachGlobal(ExecutionStateRef* state, OptionalRef<ObjectRef> reuse, OptionalRef<ObjectTemplateRef> shape);
    static bool isGlobalAttached(ContextRef* context);
    static void detachGlobal(ContextRef* context);
    static ValueRef* contextSlot(ContextRef* context, uint32_t index);
    static OptionalRef<void> contextPointer(ContextRef* context, uint32_t index);
    static void setContextSlot(ContextRef* context, uint32_t index, ValueRef* value, OptionalRef<void> pointer);
    static ObjectRef* extrasBindingObject(ExecutionStateRef* state);
    static bool promiseHasHandler(PromiseObjectRef* promise);
    static void markPromiseAsHandled(PromiseObjectRef* promise);
    struct FunctionInfo {
        OptionalRef<ScriptRef> script;
        int line = -1;
        int column = -1;
        int position = -1;
    };
    struct NativeDeclaration {
        size_t start;
        size_t end;
        size_t nameStart;
        size_t nameEnd;
    };
    static bool collectNativeDeclarations(ContextRef* context, StringRef* source, std::vector<NativeDeclaration>& declarations);
    static ValueRef* runExtension(ExecutionStateRef* state, StringRef* code, StringRef* name, OptionalRef<ObjectRef> bindings);
    static bool isFunctionParameter(StringRef* name);
    static FunctionObjectRef* compileFunction(ExecutionStateRef* state, StringRef* name, StringRef* body,
                                              size_t count, StringRef** arguments, size_t scopeCount, ObjectRef** scopes);
    static OptionalRef<ValueRef> unboundFunctionTarget(ValueRef* function);
    static bool isNopFunction(ExecutionStateRef* state, ValueRef* function);
    static FunctionInfo functionInfo(ValueRef* function);
    enum class FunctionName { Name,
                              Inferred,
                              Debug,
                              Display };
    static ValueRef* functionName(ExecutionStateRef* state, ValueRef* function, FunctionName kind);
    static ValueRef* boundFunction(ValueRef* function);
    static StringRef* isoString(ExecutionStateRef* state, DateObjectRef* date);
    static void cacheLazyProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* name,
                                  ObjectRef::NativeDataAccessorPropertyData* expected, ValueRef* value);
    enum class Intrinsic { ArrayProto_entries,
                           ArrayProto_forEach,
                           ArrayProto_keys,
                           ArrayProto_values,
                           ArrayPrototype,
                           AsyncIteratorPrototype,
                           ErrorPrototype,
                           IteratorPrototype,
                           MapIteratorPrototype,
                           ObjProto_valueOf,
                           SetIteratorPrototype };
    static TemplateRef* intrinsicTemplate(Intrinsic value);
    using InstallPrivate = void (*)(ExecutionStateRef* state, ObjectRef* receiver, SymbolRef* key, ValueRef* value);
    static void setPrivate(TemplateRef* target, SymbolRef* key, OptionalRef<ValueRef> value, OptionalRef<TemplateRef> nested, InstallPrivate install);

    enum class TemplateFlag { ImmutablePrototype,
                              Undetectable,
                              CodeLike,
                              NamedInterceptor,
                              IndexedInterceptor };
    using FrameCallback = ValueRef* (*)(ExecutionStateRef*, ValueRef*, size_t, void*);
    static void setFrameCallback(FunctionTemplateRef* target, FrameCallback callback);
    static ValueRef* callbackArgument(ExecutionStateRef* state, size_t index);
    static ObjectTemplateRef* newObjectTemplate(FunctionTemplateRef* constructor);
    using ObjectCall = ValueRef* (*)(ExecutionStateRef*, ObjectRef*, size_t, ValueRef**, bool, void*);
    static void setInterceptor(ObjectTemplateRef* target, const ObjectTemplatePropertyHandlerConfiguration& data, bool indexed);
    static void setObjectCallHandler(ObjectTemplateRef* target, ObjectCall callback, void* data);
    using LookupPrivate = OptionalRef<ValueRef> (*)(ExecutionStateRef*, ObjectRef*, SymbolRef*);
    static void setGetterCache(FunctionTemplateRef* target, SymbolRef* key, LookupPrivate lookup);
    static void setPrototypeProvider(FunctionTemplateRef* target, FunctionTemplateRef* provider);
    static void setTemplateFlag(ObjectTemplateRef* object, TemplateFlag flag);
    static bool hasTemplateFlag(ObjectTemplateRef* object, TemplateFlag flag);
    static bool hasFlag(ObjectRef* object, TemplateFlag flag);
    static StringRef* constructorName(ExecutionStateRef* state, ObjectRef* object);
    static StringRef* objectToString(ExecutionStateRef* state, ObjectRef* object);
    static ValueRef* getProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key, ObjectRef* receiver);
    static ValueRef* setProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key, ValueRef* value, ObjectRef* receiver);
    static bool defineProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key, int attributes,
                               OptionalRef<ValueRef> value, OptionalRef<ValueRef> get, OptionalRef<ValueRef> set);
    enum class PropertySearch { Own,
                                Prototype,
                                Chain };
    struct PropertyInfo {
        bool present = false;
        bool callback = false;
        bool readOnly = false;
        bool dontEnum = false;
        bool dontDelete = false;
    };
    static ValueRef* realProperty(ExecutionStateRef* state, ObjectRef* object, ValueRef* key,
                                  PropertySearch search, bool read, PropertyInfo& info);
    static BackingStoreRef* resizableStore(size_t size, size_t maximum);
    static BackingStoreRef* sharedStore(void* data, size_t size, BackingStoreRef::BackingStoreRefDeleterCallback deleter, void* owner);
    static size_t maxByteLength(BackingStoreRef* store);
    static bool isResizable(BackingStoreRef* store);
    static size_t maxByteLength(ArrayBufferRef* buffer);
    static bool isExternal(ArrayBufferRef* buffer);
    static void markExternal(ArrayBufferRef* buffer);
    static void setDetachKey(ArrayBufferObjectRef* buffer, ValueRef* key);
    static void detach(ExecutionStateRef* state, ArrayBufferObjectRef* buffer, ValueRef* key);
    static size_t viewOffset(ArrayBufferViewRef* view);
    static bool canReplaceBuffer(StringRef* string);
    static bool replaceBuffer(StringRef* string, const void* data, size_t size, bool oneByte);
    static StringRef* concat(StringRef* left, StringRef* right);
    static OptionalRef<ValueVectorRef> interceptedKeys(ExecutionStateRef* state, ObjectRef* object, InterceptorKeyFilter filter);
    static ObjectRef* cloneObject(ExecutionStateRef* state, ObjectRef* source);
    static ArrayObjectRef* previewEntries(ExecutionStateRef* state, ObjectRef* collection, bool& isKeyValue);
    static ArrayObjectRef* collectionEntries(ExecutionStateRef* state, ObjectRef* collection);
    static void setBacktrackLimit(RegExpObjectRef* regexp, uint32_t limit);
    static ValueRef* regExpExec(ExecutionStateRef* state, RegExpObjectRef* regexp, StringRef* subject);
    static void setRandomSeed(VMInstanceRef* vm, uint64_t seed, bool fixed);
    static uint32_t hash(ValueRef* value, uint64_t seed);
    static bool canDropWrapper(ObjectRef* object);
    static bool canCheckEmbedderRoots();
    static ValueRef* toPrimitive(ExecutionStateRef* state, ValueRef* value);
    static ValueRef* toNumeric(ExecutionStateRef* state, ValueRef* value);
    static StringRef* detailString(ExecutionStateRef* state, ValueRef* value);
    static StringRef* functionToString(ExecutionStateRef* state, ValueRef* function);
    enum class WrapperKind : uint8_t {
        Int32,
        Uint32,
        Number,
        Boolean,
        String,
        Symbol,
        BigInt,
        Primitive,
        Proxy,
        Function,
        Array,
        PlainObject,
        OtherObject,
    };
    static WrapperKind wrapperKind(ValueRef* value);
    static bool isAsyncFunction(ValueRef* value);
    using InterruptHandler = bool (*)(void*, ExecutionStateRef*);
    static void heapUsage(size_t& capacity, size_t& available);
    static size_t externalMemory(VMInstanceRef* vm);
    static size_t bytecodeMemory(VMInstanceRef* vm);
    static void setAllowAtomicsWait(VMInstanceRef* vm, bool allow);
    enum class WaitEvent { Start,
                           Woken,
                           Timeout,
                           Terminated,
                           Stopped,
                           NotEqual };
    static void finishIncrementalCollection();
    static void collectWithoutStackForTesting();
    static void accountEmbedderAllocation(VMInstanceRef* vm, size_t bytes);
    static void setActivityListener(VMInstanceRef* vm, V8Activity::Listener listener, void* data);
    using UseCounterCallback = void (*)(VMInstanceRef*, unsigned);
    static void setUseCounterCallback(VMInstanceRef* vm, UseCounterCallback callback);
    using WaitCallback = std::shared_ptr<void> (*)(ExecutionStateRef*, WaitEvent, ValueRef*, size_t, int64_t, double, void*);
    static void setWaitCallback(VMInstanceRef* vm, WaitCallback callback);
    static void wakeWaiter(void* item);
    using AsyncWaitCompletion = std::function<void()> (*)();
    static void setAsyncWaitCompletion(VMInstanceRef* vm, AsyncWaitCompletion completion);
    static void cancelAsyncWaiters(VMInstanceRef* vm);
    static void clearKeptObjects(VMInstanceRef* vm);
    using SourcePolicy = ValueRef* (*)(ExecutionStateRef*, ValueRef*, bool, bool);
    static void setSourcePolicy(VMInstanceRef* vm, SourcePolicy policy);

#if defined(ENABLE_WASM)
    using WasmPolicy = bool (*)(ExecutionStateRef*, bool);
    using WasmResolve = bool (*)(ExecutionStateRef*, PromiseObjectRef*, ValueRef*, bool);
    static void setWasmResolver(VMInstanceRef* vm, WasmResolve callback);
    using WasmConstructor = OptionalRef<ValueRef> (*)(ExecutionStateRef*, bool, ValueRef*, size_t, OptionalRef<ObjectRef>);
    static void setWasmConstructor(VMInstanceRef* vm, bool module, WasmConstructor callback);
    enum class WasmError { Compile,
                           Link,
                           Runtime };
    struct WasmSource {
        std::weak_ptr<const WASMModuleData> data;
        PersistentRefHolder<ObjectRef> module;
    };
    using WasmSources = std::unordered_multimap<size_t, WasmSource>;
    static void setWasmHooks(VMInstanceRef* vm, WasmPolicy policy, WasmSources& sources);
    static void setWasmRecorder(VMInstanceRef* vm, V8WasmActivity::Listener recorder);
    static bool isWasmModule(ValueRef* value);
    static bool isWasmMemory(ValueRef* value);
    static bool isWasmMemoryBuffer(ArrayBufferRef* value);
    static ValueRef* wasmBuffer(ValueRef* value);
    static std::shared_ptr<const WASMModuleData> wasmModuleData(ValueRef* value);
    static ValueRef* compileWasm(ExecutionStateRef* state, const std::shared_ptr<const WASMModuleData>& data, bool streamed = false);
    static ErrorObjectRef* wasmError(ExecutionStateRef* state, WasmError code, StringRef* message);
#endif
    using CreateRealm = OptionalRef<ContextRef> (*)(ExecutionStateRef*);
    using BeginAllocationSection = std::function<void()> (*)();
    using WrapperError = bool (*)(ExecutionStateRef*, ObjectRef*);
    static void setHostHooks(VMInstanceRef* vm, CreateRealm realm, WrapperError error, BeginAllocationSection beginSection);
    static void exposeSharedArrayBuffer(ExecutionStateRef* state, bool enabled);
    struct CallSite {
        Evaluator::StackTraceData frame;
        ValueRef* receiver = ValueRef::createUndefined();
        OptionalRef<StringRef> typeName;
        OptionalRef<StringRef> methodName;
        bool topLevel = true;
        int enclosingLine = 1;
        int enclosingColumn = 1;
    };
    using StackFormatter = ValueRef* (*)(ExecutionStateRef*, ObjectRef*, ObjectRef*, const GCManagedVector<CallSite>&, bool);
    static void setStackFormatter(VMInstanceRef* vm, StackFormatter formatter);
    static OptionalRef<StringRef> stackMethodName(ObjectRef* receiver, FunctionObjectRef* callee, StringRef* functionName);
    static void captureStack(ExecutionStateRef* state, ObjectRef* object);
    static ValueRef* stackHeader(ExecutionStateRef* state, ObjectRef* object);
    static void installInterruptHandler(VMInstanceRef* vm, InterruptHandler handler, void* data);
    static void removeInterruptHandler(VMInstanceRef* vm);
    static void requestInterrupt(VMInstanceRef* vm, bool wakeWaiters = true);
    static void preserveErrorStack(VMInstanceRef* vm, bool preserve);
    static int nextStackTraceId();
    static int stackTraceLimit(ExecutionStateRef* state);
    static bool validCacheSource(const uint8_t* bytes, size_t length);
    static bool decodeCacheSource(const uint8_t* bytes, size_t length, std::u16string& output);
    static std::string defaultLocale(VMInstanceRef* vm);
    static void refreshLocale(VMInstanceRef* vm);
    static void clearCaches(VMInstanceRef* vm);
    static void setErrorCause(ExecutionStateRef* state, ErrorObjectRef* error, ValueRef* options);
    static int stackTraceId(ErrorObjectRef* error);
    static GCManagedVector<Evaluator::StackTraceData> errorFrames(ContextRef* context, ErrorObjectRef* error, size_t limit);
    static void useV8SourcePositions(ContextRef* context);
    enum class NumericBuffer { Int32,
                               Uint32,
                               Float,
                               Double };
    static bool copyNumericArray(ContextRef* context, ObjectRef* source, void* destination, uint32_t maxLength, NumericBuffer type);
    static bool hasTemplateLiteralObject(ContextRef* context, ValueRef* value);
    static bool isPackedArray(ObjectRef* object);
    static bool isIteratorObject(ObjectRef* object);
    static bool isGeneratorObject(ValueRef* value);
    static BigIntRef* bigIntFromWords(ExecutionStateRef* state, int signBit, int wordCount, const uint64_t* words);
    static int bigIntWordCount(BigIntRef* value);
    static void bigIntToWords(BigIntRef* value, int* signBit, int* wordCount, uint64_t* words);
    static BigIntRef* toBigInt(ExecutionStateRef* state, ValueRef* value);

private:
    static void readShape(V8ShapeRef& shape, ValueRef* value);
};

} // namespace Escargot
#endif
