/*
 * Copyright (c) 2016-present Samsung Electronics Co., Ltd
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

#ifndef __EscargotVMInstance__
#define __EscargotVMInstance__

#include "runtime/SandBox.h"
#include "runtime/Global.h"
#include "runtime/AtomicString.h"
#include "runtime/StaticStrings.h"
#include "runtime/ToStringRecursionPreventer.h"
#include "runtime/SetAssociativeCache.h"
#include "runtime/ExecutionState.h"
#if defined(ESCARGOT_V8_COMPAT)
#include <atomic>
#endif

namespace Escargot {

class Context;
class CodeBlock;
class JobQueue;
#if defined(ESCARGOT_V8_COMPAT)
struct V8ContinuationData;
struct V8VMData;
class V8AllocationSampler;
#endif
class Job;
class FinalizationRegistryCleanupJob;
class Symbol;
class String;
class IteratorRecord;
class JSONStructureCache;
#if defined(ENABLE_COMPRESSIBLE_STRING)
class CompressibleString;
#endif
#if defined(ENABLE_RELOADABLE_STRING)
class ReloadableString;
class ReloadableSourceString;
#endif
#if defined(ENABLE_CODE_CACHE)
class CodeCache;
#endif

#define DEFINE_GLOBAL_SYMBOLS(F) \
    F(hasInstance)               \
    F(isConcatSpreadable)        \
    F(iterator)                  \
    F(asyncIterator)             \
    F(species)                   \
    F(split)                     \
    F(toPrimitive)               \
    F(toStringTag)               \
    F(unscopables)               \
    F(search)                    \
    F(match)                     \
    F(matchAll)                  \
    F(replace)                   \
    F(dispose)                   \
    F(asyncDispose)

struct GlobalSymbols {
#define DECLARE_GLOBAL_SYMBOLS(name) Symbol* name;
    DEFINE_GLOBAL_SYMBOLS(DECLARE_GLOBAL_SYMBOLS);
#undef DECLARE_GLOBAL_SYMBOLS
};

struct GlobalSymbolRegistryItem {
    String* key;
    Symbol* symbol;
};

typedef Vector<GlobalSymbolRegistryItem, GCUtil::gc_malloc_allocator<GlobalSymbolRegistryItem>> GlobalSymbolRegistryVector;

class VMInstance : public gc {
    friend class Context;
    friend class VMInstanceRef;
#if defined(ESCARGOT_V8_COMPAT)
    friend class V8Operations;
#endif
    friend class ScriptParser;
    friend class SandBox;
    friend class String;
    friend void vmMarkStartCallback(void* data);
    friend void vmReclaimEndCallback(void* data);

public:
    enum PromiseHookType {
        Init,
        Resolve,
        Before,
        After
    };

    enum PromiseRejectEvent {
        PromiseRejectWithNoHandler = 0,
        PromiseHandlerAddedAfterReject = 1,
        PromiseRejectAfterResolved = 2,
        PromiseResolveAfterResolved = 3,
    };

    enum class ConfigFlag {
        CompressCompressibleStringsWhileGC = 1,
        PruneCompiledByteCodesWhileGC = 1 << 1,

        CompressCompressibleStringsEnterIdle = 1 << 3,
        PruneCompiledByteCodesEnterIdle = 1 << 4,
        UnloadReloadableStringsEnterIdle = 1 << 5,
        OptimizeForSize = 1 << 6,

        Default = CompressCompressibleStringsWhileGC | PruneCompiledByteCodesWhileGC | CompressCompressibleStringsEnterIdle | PruneCompiledByteCodesEnterIdle | UnloadReloadableStringsEnterIdle
    };

    typedef void (*PromiseHook)(ExecutionState& state, PromiseHookType type, PromiseObject* promise, const Value& parent, void* hook);
    typedef void (*PromiseRejectCallback)(ExecutionState& state, PromiseObject* promise, const Value& value, PromiseRejectEvent event, void* callback);

    VMInstance(const char* locale = nullptr, const char* timezone = nullptr, const char* baseCacheDir = nullptr);
    ~VMInstance();

    ObjectStructure* arrayObjectStructure()
    {
        return m_arrayObjectStructure;
    }

    ObjectStructure* proxyObjectStructure()
    {
        return m_proxyObjectStructure;
    }

    ControlFlowRecordPool& controlFlowRecordPool()
    {
        return m_controlFlowRecordPool;
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    size_t config()
    {
        return m_config;
    }

    uint64_t lastGCMarkStartTickCount()
    {
        return m_lastGCMarkStartTickCount;
    }

    void setConfig(size_t s)
    {
        m_config = s;
    }

    bool optimizeForSize() const
    {
        return m_config & static_cast<size_t>(ConfigFlag::OptimizeForSize);
    }

    void enterIdleMode();
    void clearCachesRelatedWithContext();

    StaticStrings& staticStrings()
    {
        return m_staticStrings;
    }

    AtomicStringMap* atomicStringMap()
    {
        return &m_atomicStringMap;
    }

    const GlobalSymbols& globalSymbols()
    {
        return m_globalSymbols;
    }

    GlobalSymbolRegistryVector& globalSymbolRegistry()
    {
        return m_globalSymbolRegistry;
    }

#if defined(ENABLE_ICU)
    const std::string& locale()
    {
#if defined(ENABLE_RUNTIME_ICU_BINDER)
        if (UNLIKELY(m_localeNeedsICU)) {
            ensureLocale();
        }
#endif
        return m_locale;
    }

    UCalendar* calendar()
    {
        if (!m_calendar) {
            ensureCalendar();
        }
        return m_calendar.value();
    }

    const std::string& timezoneID()
    {
        ensureTimezoneID();
        return m_timezoneID;
    }
#endif

    const std::string& tzname(size_t i)
    {
        ensureTzname();
        return m_tzname[i];
    }

    // Cache for DateObject's getUTC* accessors. Holds only the resolved int fields for the last
    // requested UTC time value, not a whole DateObject, so nothing here needs GC tracing.
    struct CachedUTCDateTimeInfo {
        int64_t primitiveValueUTC = 0;
        int year = 0;
        int month = 0;
        int mday = 0;
        int hour = 0;
        int min = 0;
        int sec = 0;
        int millisec = 0;
        int wday = 0;
        int gmtoff = 0;
        bool valid = false;
    };

    CachedUTCDateTimeInfo& cachedUTCDateTimeInfo()
    {
        return m_cachedUTC;
    }

    // object
    // []

    // function
    // [name, length] or [prototype, name, length]
    static Value functionPrototypeNativeGetter(ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea);
    static bool functionPrototypeNativeSetter(ExecutionState& state, Object* self, const Value& receiver, EncodedValue& privateDataFromObjectPrivateArea, const Value& setterInputData);

    // string
    // [length]
    static Value stringLengthNativeGetter(ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea);
    static bool stringLengthNativeSetter(ExecutionState& state, Object* self, const Value& receiver, EncodedValue& privateDataFromObjectPrivateArea, const Value& setterInputData);

    // regexp
    // [lastIndex]
    static Value regexpLastIndexNativeGetter(ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea);
    static bool regexpLastIndexNativeSetter(ExecutionState& state, Object* self, const Value& receiver, EncodedValue& privateDataFromObjectPrivateArea, const Value& setterInputData);

    bool inIdleMode() const
    {
        return m_inIdleMode;
    }

    void collectGarbageForExternalAllocation(size_t byteLength);
    void accountExternalAllocation(size_t byteLength);

    // whether any object in the heap is dirty as a prototype. a pure
    // short-circuit: while it is false no prototype chain can answer an array
    // index, so chain walks can be skipped entirely. the fast-mode invariant
    // itself is per-array, see Object::prototypeChainMayHaveIndexedProperty
    bool didSomePrototypeObjectDefineIndexedProperty()
    {
        return m_didSomePrototypeObjectDefineIndexedProperty;
    }

    // recycles the IteratorRecord that a for-of or an array destructuring
    // allocates on every iteration. this engine is tuned for a small heap and
    // collects often, so a per-iteration allocation costs far more than its
    // size. only sites that can prove the record is dead hand it back; anything
    // else simply lets the collector take it, so a missed return is a missed
    // optimization rather than a dangling record
    Optional<IteratorRecord*> takePooledIteratorRecord()
    {
        if (LIKELY(m_iteratorRecordPoolSize > 0)) {
            return m_iteratorRecordPool[--m_iteratorRecordPoolSize];
        }
        return NullOption;
    }

    void returnPooledIteratorRecord(IteratorRecord* record)
    {
        if (LIKELY(m_iteratorRecordPoolSize < iteratorRecordPoolCapacity)) {
            m_iteratorRecordPool[m_iteratorRecordPoolSize++] = record;
        }
    }

    void addObjectStructureToRootSet(ObjectStructure* structure);
    Optional<ObjectStructure*> findRootedObjectStructure(ObjectStructureItem* properties, size_t propertyCount);
    JSONStructureCache* jsonStructureCache();

    // an object in a prototype chain can now answer an array index. marks it as
    // dirty and, when something may already inherit from it, drops every
    // fast-mode array that does
    void somePrototypeObjectDefineIndexedProperty(ExecutionState& state, Object* dirtyPrototypeObject, bool mayHaveInheritingObjects);

    // `object` was re-parented onto a chain that can answer an array index
    void prototypeChainOfObjectBecameDirty(ExecutionState& state, Object* object);

    // restores the fast-mode invariant after a prototype chain changed shape
    void convertArraysWithDirtyPrototypeChainIntoNonFastMode(ExecutionState& state);

    JobQueue* jobQueue()
    {
        return m_jobQueue;
    }
    JobQueue* jobQueueFor(Context* context);

#if defined(ESCARGOT_V8_COMPAT)
    struct ExecutionTerminated {};
    using InterruptHandler = bool (*)(void*, ExecutionState&);
    void installInterruptHandler(InterruptHandler handler, void* data)
    {
        m_interruptHandler = handler;
        m_interruptData = data;
    }
    void removeInterruptHandler()
    {
        m_interruptPending.store(false, std::memory_order_relaxed);
        m_interruptHandler = nullptr;
        m_interruptData = nullptr;
    }
    void requestInterrupt() { m_interruptPending.store(true, std::memory_order_release); }
    bool interruptPending() const { return m_interruptPending.load(std::memory_order_relaxed); }
    void handleInterrupt(ExecutionState& state);
    bool preserveErrorStack() const { return m_preserveErrorStack; }
    void setPreserveErrorStack(bool preserve) { m_preserveErrorStack = preserve; }
    Optional<V8ContinuationData*> continuationData() const { return m_continuationData; }
    void setContinuationData(Optional<V8ContinuationData*> data) { m_continuationData = data; }
    Optional<V8VMData*> v8Data() const { return m_v8Data; }
    void setV8Data(Optional<V8VMData*> data) { m_v8Data = data; }
    void trackArrayBuffer(ArrayBufferObject* buffer);
    ALWAYS_INLINE void sampleObjectAllocation(ExecutionState& state, Object* object)
    {
        if (UNLIKELY(m_allocationSampler))
            sampleObjectAllocationSlow(state, object);
    }
    void keepDuringJob(PointerValue* value);
    bool allowAtomicsWait() const;
#endif
    void enqueueJob(Job* job);
    // called from a GC finalizer: allocation-free; see JobQueue::enqueueJobFromFinalizer
    void enqueueFinalizationRegistryCleanupJob(FinalizationRegistryCleanupJob* job);
    bool hasPendingJob();
    SandBox::SandBoxResult executePendingJob();
    SandBox::SandBoxResult executePendingJob(JobQueue* queue);

    bool hasPendingJobFromAnotherThread();
    // Non-blocking: true if a job from another thread (e.g. an Atomics.wait/waitAsync
    // timeout or notify) has already completed and is ready to be picked up right now.
    // Unlike waitEventFromAnotherThread(), this never blocks -- use it to check for
    // already-ready cross-thread work while a same-thread job is being processed, so a
    // busy same-thread job queue can't starve an already-completed cross-thread event.
    bool hasCompletedJobFromAnotherThread();
    bool waitEventFromAnotherThread(unsigned timeoutInMillisecond = 0); // zero means infinity
    void executePendingJobFromAnotherThread();

    size_t& compiledByteCodeSize()
    {
        return m_compiledByteCodeSize;
    }

    // Native capacity retained by compiled code, including auxiliary arrays
    // and lazily generated source locations. GC-managed literals are separate.
    size_t& compiledByteCodeMemorySize()
    {
        return m_compiledByteCodeMemorySize;
    }

    bool isPruningCompiledByteCodes() const
    {
        return m_isPruningCompiledByteCodes;
    }

    bool isFinalized() const
    {
        return m_isFinalized;
    }

    size_t maxCompiledByteCodeSize()
    {
        return m_maxCompiledByteCodeSize;
    }

    void setMaxCompiledByteCodeSize(size_t s)
    {
        m_maxCompiledByteCodeSize = s;
    }

#if defined(ENABLE_COMPRESSIBLE_STRING)
    std::vector<CompressibleString*>& compressibleStrings()
    {
        return m_compressibleStrings;
    }

    size_t& compressibleStringsUncomressedBufferSize()
    {
        return m_compressibleStringsUncomressedBufferSize;
    }
#endif

#if defined(ENABLE_RELOADABLE_STRING)
    std::vector<ReloadableString*>& reloadableStrings()
    {
        return m_reloadableStrings;
    }
    std::vector<ReloadableSourceString*>& reloadableSourceStrings()
    {
        return m_reloadableSourceStrings;
    }
#endif

    SandBox* currentSandBox()
    {
        return m_currentSandBox;
    }

    ASCIIString** regexpOptionStringCache()
    {
        return m_regexpOptionStringCache;
    }

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    size_t regexpMatchBufferCapacity() const
    {
        return m_regexpMatchBufferCapacity;
    }

    unsigned* allocateRegExpMatchBuffer(size_t count);
    void releaseRegExpMatchBuffer(unsigned* buffer, size_t count);
    ObjectStructure* regExpResultStructure(bool hasIndices);

#endif
    void setOnDestroyCallback(void (*onVMInstanceDestroy)(VMInstance* instance, void* data), void* data)
    {
        m_onVMInstanceDestroy = onVMInstanceDestroy;
        m_onVMInstanceDestroyData = data;
    }

#if defined(ENABLE_EXTENDED_API)
    bool isErrorCreationCallbackRegistered()
    {
        return !!m_errorCreationCallback;
    }

    bool isErrorThrowCallbackRegistered()
    {
        return !!m_errorThrowCallback;
    }

    void registerErrorCreationCallback(void (*ErrorCallback)(ExecutionState& state, ErrorObject* err, void* cb), void* callbackPublic)
    {
        m_errorCreationCallback = ErrorCallback;
        m_errorCreationCallbackPublic = callbackPublic;
    }

    void registerErrorThrowCallback(void (*ErrorCallback)(ExecutionState& state, ErrorObject* err, void* cb), void* callbackPublic)
    {
        m_errorThrowCallback = ErrorCallback;
        m_errorThrowCallbackPublic = callbackPublic;
    }

    void unregisterErrorCreationCallback()
    {
        m_errorCreationCallback = nullptr;
        m_errorCreationCallbackPublic = nullptr;
    }

    void unregisterErrorThrowCallback()
    {
        m_errorThrowCallback = nullptr;
        m_errorThrowCallbackPublic = nullptr;
    }

    void triggerErrorCreationCallback(ExecutionState& state, ErrorObject* error)
    {
        ASSERT(!!m_errorCreationCallback);
        if (m_errorCreationCallbackPublic) {
            m_errorCreationCallback(state, error, m_errorCreationCallbackPublic);
        }
    }

    void triggerErrorThrowCallback(ExecutionState& state, ErrorObject* error)
    {
        ASSERT(!!m_errorThrowCallback);
        if (m_errorThrowCallbackPublic) {
            m_errorThrowCallback(state, error, m_errorThrowCallbackPublic);
        }
    }
#endif

    // PromiseHook is triggered for each Promise event
    // Third party app registers PromiseHook when it is necessary
    bool isPromiseHookRegistered()
    {
        return !!m_promiseHook;
    }

    void registerPromiseHook(PromiseHook promiseHook, void* promiseHookPublic)
    {
        m_promiseHook = promiseHook;
        m_promiseHookPublic = promiseHookPublic;
    }

    void unregisterPromiseHook()
    {
        m_promiseHook = nullptr;
        m_promiseHookPublic = nullptr;
    }

    void triggerPromiseHook(ExecutionState& state, PromiseHookType type, PromiseObject* promise, const Value& parent = Value())
    {
        ASSERT(!!m_promiseHook);
        if (m_promiseHookPublic) {
            m_promiseHook(state, type, promise, parent, m_promiseHookPublic);
        }
    }

    // trigger PromiseRejectCallback
    // Third party app registers PromiseRejectCallback when it is necessary
    bool isPromiseRejectCallbackRegistered()
    {
        return !!m_promiseRejectCallback;
    }

    void registerPromiseRejectCallback(PromiseRejectCallback promiseRejectCallback, void* promiseRejectCallbackPublic)
    {
        m_promiseRejectCallback = promiseRejectCallback;
        m_promiseRejectCallbackPublic = promiseRejectCallbackPublic;
    }

    void unregisterPromiseRejectCallback()
    {
        m_promiseRejectCallback = nullptr;
        m_promiseRejectCallbackPublic = nullptr;
    }

    void triggerPromiseRejectCallback(ExecutionState& state, PromiseObject* promise, const Value& value, PromiseRejectEvent event)
    {
        ASSERT(!!m_promiseRejectCallback);
        if (m_promiseRejectCallbackPublic) {
            m_promiseRejectCallback(state, promise, value, event, m_promiseRejectCallbackPublic);
        }
    }

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlCollatorAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlDateTimeFormatAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlNumberFormatAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlRelativeTimeFormatAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlDisplayNamesAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlListFormatAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlPluralRulesAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlDurationFormatAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& intlSegmenterAvailableLocales();
    const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& caseMappingAvailableLocales();
#endif

#if defined(ENABLE_CODE_CACHE)
    CodeCache* codeCache()
    {
        ASSERT(!!m_codeCache);
        return m_codeCache;
    }
#endif

#if defined(ENABLE_THREADING)
    void cancelAsyncWaiters();
    bool asyncWaitersStopping() const { return m_asyncWaitersStopping; } // Requires asyncWaiterDataMutex().
    typedef std::tuple<Context*, Object* /* Promise */, std::shared_ptr<Global::WaiterItem>, bool /* notified */, std::shared_ptr<std::thread>, bool /* completed */> AsyncWaiterDataItem;
    using AsyncWaiterData = std::vector<AsyncWaiterDataItem, GCUtil::gc_malloc_allocator<AsyncWaiterDataItem>>;
    AsyncWaiterData& asyncWaiterData()
    {
        return m_asyncWaiterData;
    }

    std::mutex& asyncWaiterDataMutex()
    {
        return m_asyncWaiterDataMutex;
    }

    std::atomic_size_t& pendingAsyncWaiterCount()
    {
        return m_pendingAsyncWaiterCount;
    }

    std::condition_variable& waitEventFromAnotherThreadConditionVariable()
    {
        return m_waitEventFromAnotherThreadConditionVariable;
    }
#endif

private:
    StaticStrings m_staticStrings;
    AtomicStringMap m_atomicStringMap;
    GlobalSymbols m_globalSymbols;
    GlobalSymbolRegistryVector m_globalSymbolRegistry;
    SandBox* m_currentSandBox;

    bool m_isFinalized;
    bool m_inIdleMode;
    // this flag should affect VM-wide array object
    bool m_didSomePrototypeObjectDefineIndexedProperty;

    size_t m_config;

    // see takePooledIteratorRecord. VMInstance is scanned conservatively, so the
    // pooled records stay reachable while they sit here
    static const size_t iteratorRecordPoolCapacity = 8;
    size_t m_iteratorRecordPoolSize;
    IteratorRecord* m_iteratorRecordPool[iteratorRecordPoolCapacity];

    uint64_t m_lastGCMarkStartTickCount;
    // Native backing stores do not contribute to BDWGC's allocation counter.
    size_t m_externalBytesSinceGC{ 0 };

    ObjectStructure* m_defaultStructureForObject;
    ObjectStructure* m_proxyObjectStructure;
    ObjectStructure* m_arrayObjectStructure;
    ObjectStructure* m_defaultStructureForFunctionObject;
    ObjectStructure* m_defaultStructureForNotConstructorFunctionObject;
    ObjectStructure* m_defaultStructureForBuiltinFunctionObject;
    ObjectStructure* m_defaultStructureForFunctionPrototypeObject;
    ObjectStructure* m_defaultStructureForBoundFunctionObject;
    ObjectStructure* m_defaultStructureForClassConstructorFunctionObject;
    ObjectStructure* m_defaultStructureForClassConstructorFunctionObjectWithName;
    ObjectStructure* m_defaultStructureForWrappedFunctionObject;
    ObjectStructure* m_defaultStructureForStringObject;
    ObjectStructure* m_defaultStructureForRegExpObject;
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    Optional<ObjectStructure*> m_regexpResultStructure;
    Optional<ObjectStructure*> m_regexpResultWithIndicesStructure;
#endif
    ObjectStructure* m_defaultStructureForMappedArgumentsObject;
    ObjectStructure* m_defaultStructureForUnmappedArgumentsObject;

    ObjectPrivateMemberStructure* m_defaultPrivateMemberStructure;

    HashSet<ObjectStructure*, ObjectStructureHash, ObjectStructureEqualTo, GCUtil::gc_malloc_allocator<ObjectStructure*>> m_rootedObjectStructure;
    Optional<JSONStructureCache*> m_jsonStructureCache;

    // sum of the sizes registered by ByteCodeBlock::accountCompiledByteCodeSize();
    // each block's registered amount is subtracted back in its disclaim callback
    size_t m_compiledByteCodeSize;
    size_t m_compiledByteCodeMemorySize;
    size_t m_maxCompiledByteCodeSize;
    // true while a bytecode pruning GC cycle is in progress.
    // the InterpretedCodeBlock mark procedure skips tracing m_byteCodeBlock
    // references of this VM while this flag is set
    bool m_isPruningCompiledByteCodes;

#if defined(ENABLE_COMPRESSIBLE_STRING)
    uint64_t m_lastCompressibleStringsTestTime;
    size_t m_compressibleStringsUncomressedBufferSize;
    std::vector<CompressibleString*> m_compressibleStrings;

    NEVER_INLINE void compressStringsIfNeeds(uint64_t currentTickCount = fastTickCount());
#endif
#if defined(ENABLE_RELOADABLE_STRING)
    std::vector<ReloadableString*> m_reloadableStrings;
    std::vector<ReloadableSourceString*> m_reloadableSourceStrings;
#endif

    static void gcEventCallback(GC_EventType t, void* data);
    void (*m_onVMInstanceDestroy)(VMInstance* instance, void* data);
    void* m_onVMInstanceDestroyData;

#if defined(ENABLE_EXTENDED_API)
    void (*m_errorCreationCallback)(ExecutionState& state, ErrorObject* err, void* cb);
    void* m_errorCreationCallbackPublic;
    void (*m_errorThrowCallback)(ExecutionState& state, ErrorObject* err, void* cb);
    void* m_errorThrowCallbackPublic;
#endif

    // PromiseHook is triggered for each Promise event
    // Third party app registers PromiseHook when it is necessary
    PromiseHook m_promiseHook;
    void* m_promiseHookPublic;

    // Third party app registers PromiseRejectCallback when it is necessary
    PromiseRejectCallback m_promiseRejectCallback;
    void* m_promiseRejectCallbackPublic;

    ToStringRecursionPreventer* m_toStringRecursionPreventer;

    // regexp object data
    RegExpCacheMap* m_regexpCache;
    ASCIIString** m_regexpOptionStringCache;

// date object data
#ifdef ENABLE_ICU
    std::string m_locale;
    void setLocale(Optional<const char*> locale);
#if defined(ENABLE_RUNTIME_ICU_BINDER)
    bool m_localeNeedsICU{ false };
    void ensureLocale();
#endif
    Optional<UCalendar*> m_calendar;
    std::string m_timezoneID;
    void ensureTimezoneID();
    void ensureCalendar();
#endif
    void ensureTzname();
    std::string m_tzname[2];
    CachedUTCDateTimeInfo m_cachedUTC;

    // job queue
    JobQueue* m_jobQueue;
#if defined(ESCARGOT_V8_COMPAT)
    std::atomic<bool> m_interruptPending{ false };
    Optional<InterruptHandler> m_interruptHandler;
    Optional<void*> m_interruptData;
    bool m_preserveErrorStack = false;
    Optional<V8ContinuationData*> m_continuationData;
    Optional<V8VMData*> m_v8Data;
    Optional<V8AllocationSampler*> m_allocationSampler;
    void sampleObjectAllocationSlow(ExecutionState& state, Object* object);
#endif

    ControlFlowRecordPool m_controlFlowRecordPool;

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
    void ensureIntlSupportedLocales();
    // we expect uloc_, udat_, unum_ returns same supported locales
    Vector<String*, GCUtil::gc_malloc_allocator<String*>> m_intlAvailableLocales;
    Vector<String*, GCUtil::gc_malloc_allocator<String*>> m_intlCollatorAvailableLocales;
    Vector<String*, GCUtil::gc_malloc_allocator<String*>> m_intlPluralRulesAvailableLocales;
    Vector<String*, GCUtil::gc_malloc_allocator<String*>> m_caseMappingAvailableLocales;
#endif

#if defined(ENABLE_CODE_CACHE)
    CodeCache* m_codeCache;
#endif

#if defined(ENABLE_THREADING)
    AsyncWaiterData m_asyncWaiterData;
    std::mutex m_asyncWaiterDataMutex;
    std::atomic_size_t m_pendingAsyncWaiterCount;
    bool m_asyncWaitersStopping;

    std::condition_variable m_waitEventFromAnotherThreadConditionVariable;
#endif

    static constexpr size_t smallStringCacheSets = 128;
    static constexpr size_t smallStringCacheStringLength = SLRUSetCache<smallStringCacheSets>::maxKeyLength;
    typedef SLRUSetCache<smallStringCacheSets> SmallStringCache;
    typedef SmallStringCache::Metadata SmallStringCacheMetadata;

    SmallStringCache m_smallStringCache;

    // content-keyed cache in front of AtomicStringMap: maps a short Latin1
    // buffer directly to its already-interned canonical String*, so a fresh
    // (never-tagged) String instance holding previously-seen content (e.g. a
    // computed property key rebuilt on every access) can skip the
    // AtomicStringMap (open-addressing hash set) probe entirely
    static constexpr size_t atomicStringLookupCacheSets = 128;
    typedef SLRUSetCache<atomicStringLookupCacheSets> AtomicStringLookupCache;

    AtomicStringLookupCache m_atomicStringLookupCache;

    static constexpr size_t int32StringCacheSets = 128;
    static constexpr size_t int32StringCacheSize = int32StringCacheSets * 2;

    static constexpr size_t doubleStringCacheSets = 128;
    static constexpr size_t doubleStringCacheSize = doubleStringCacheSets * 2;

    String** m_int32StringCacheObjects;
    int32_t* m_int32StringCacheKeys;

    String** m_doubleStringCacheObjects;
    uint64_t* m_doubleStringCacheKeys;

    inline size_t computeInt32StringCacheHash(int32_t v) const
    {
#if defined(__arm__) || defined(__i386__) || (defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4)
        return static_cast<size_t>(v);
#else
        uint32_t x = static_cast<uint32_t>(v);
        x ^= x >> 16;
        x *= 0x7feb352d;
        x ^= x >> 15;
        x *= 0x846ca68b;
        x ^= x >> 16;
        return x;
#endif
    }

    inline size_t computeDoubleStringCacheHash(uint64_t v) const
    {
#if defined(__arm__) || defined(__i386__) || (defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4)
        uint32_t low = static_cast<uint32_t>(v);
        uint32_t high = static_cast<uint32_t>(v >> 32);
        return static_cast<size_t>(low ^ high);
#else
        v ^= v >> 33;
        v *= 0xff51afd7ed558ccdULL;
        v ^= v >> 33;
        v *= 0xc4ceb9fe1a85ec53ULL;
        v ^= v >> 33;
        return static_cast<size_t>(v);
#endif
    }

public:
    inline Optional<String*> lookupInt32StringCache(int32_t v)
    {
        size_t hash = computeInt32StringCacheHash(v);
        size_t index = hash & (int32StringCacheSets - 1);
        size_t baseIdx = index * 2;

        // Check Way 0
        String* str0 = m_int32StringCacheObjects[baseIdx + 0];
        if (str0 && m_int32StringCacheKeys[baseIdx + 0] == v) {
            return str0;
        }

        // Check Way 1
        String* str1 = m_int32StringCacheObjects[baseIdx + 1];
        if (str1 && m_int32StringCacheKeys[baseIdx + 1] == v) {
            // Swap Way 0 and Way 1 (LRU promotion)
            String* tempStr = m_int32StringCacheObjects[baseIdx + 0];
            int32_t tempKey = m_int32StringCacheKeys[baseIdx + 0];

            m_int32StringCacheObjects[baseIdx + 0] = str1;
            m_int32StringCacheKeys[baseIdx + 0] = v;

            m_int32StringCacheObjects[baseIdx + 1] = tempStr;
            m_int32StringCacheKeys[baseIdx + 1] = tempKey;
            return str1;
        }

        return nullptr;
    }

    inline void insertInt32StringCache(int32_t v, String* resultString)
    {
        size_t hash = computeInt32StringCacheHash(v);
        size_t index = hash & (int32StringCacheSets - 1);
        size_t baseIdx = index * 2;

        // Evict Way 1 (LRU), move Way 0 to Way 1, and insert new item into Way 0
        m_int32StringCacheObjects[baseIdx + 1] = m_int32StringCacheObjects[baseIdx + 0];
        m_int32StringCacheKeys[baseIdx + 1] = m_int32StringCacheKeys[baseIdx + 0];

        m_int32StringCacheObjects[baseIdx + 0] = resultString;
        m_int32StringCacheKeys[baseIdx + 0] = v;
    }

    inline Optional<String*> lookupDoubleStringCache(double d)
    {
        uint64_t v;
        memcpy(&v, &d, sizeof(double));

        size_t hash = computeDoubleStringCacheHash(v);
        size_t index = hash & (doubleStringCacheSets - 1);
        size_t baseIdx = index * 2;

        // Check Way 0
        String* str0 = m_doubleStringCacheObjects[baseIdx + 0];
        if (str0 && m_doubleStringCacheKeys[baseIdx + 0] == v) {
            return str0;
        }

        // Check Way 1
        String* str1 = m_doubleStringCacheObjects[baseIdx + 1];
        if (str1 && m_doubleStringCacheKeys[baseIdx + 1] == v) {
            // Swap Way 0 and Way 1 (LRU promotion)
            String* tempStr = m_doubleStringCacheObjects[baseIdx + 0];
            uint64_t tempKey = m_doubleStringCacheKeys[baseIdx + 0];

            m_doubleStringCacheObjects[baseIdx + 0] = str1;
            m_doubleStringCacheKeys[baseIdx + 0] = v;

            m_doubleStringCacheObjects[baseIdx + 1] = tempStr;
            m_doubleStringCacheKeys[baseIdx + 1] = tempKey;
            return str1;
        }

        return nullptr;
    }

    inline void insertDoubleStringCache(double d, String* resultString)
    {
        uint64_t v;
        memcpy(&v, &d, sizeof(double));

        size_t hash = computeDoubleStringCacheHash(v);
        size_t index = hash & (doubleStringCacheSets - 1);
        size_t baseIdx = index * 2;

        // Evict Way 1 (LRU), move Way 0 to Way 1, and insert new item into Way 0
        m_doubleStringCacheObjects[baseIdx + 1] = m_doubleStringCacheObjects[baseIdx + 0];
        m_doubleStringCacheKeys[baseIdx + 1] = m_doubleStringCacheKeys[baseIdx + 0];

        m_doubleStringCacheObjects[baseIdx + 0] = resultString;
        m_doubleStringCacheKeys[baseIdx + 0] = v;
    }

    inline Optional<String*> lookupShortStringCache(const LChar* src, size_t len)
    {
        return m_smallStringCache.lookup(src, len);
    }

    inline Optional<String*> lookupShortStringCache(const LChar* src, size_t len, size_t hash)
    {
        return m_smallStringCache.lookup(src, len, hash);
    }

    inline void insertShortStringCache(const LChar* src, size_t len, String* resultString)
    {
        m_smallStringCache.insertMRU(src, len, resultString);
    }

    inline void insertShortStringCache(const LChar* src, size_t len, String* resultString, size_t hash)
    {
        m_smallStringCache.insertMRU(src, len, resultString, hash);
    }

    inline void insertShortStringCacheAsProbation(const LChar* src, size_t len, String* resultString)
    {
        m_smallStringCache.insertProbation(src, len, resultString);
    }

    inline void insertShortStringCacheAsProbation(const LChar* src, size_t len, String* resultString, size_t hash)
    {
        m_smallStringCache.insertProbation(src, len, resultString, hash);
    }

    inline Optional<String*> lookupAtomicStringCache(const LChar* src, size_t len)
    {
        return m_atomicStringLookupCache.lookup(src, len);
    }

    inline void insertAtomicStringCache(const LChar* src, size_t len, String* resultString)
    {
        // SLRU admission (see SLRUSetCache::insertProbation): content seen
        // just once (e.g. a one-shot computed key) can't evict an entry
        // another, actually-repeating, key relies on -- it only earns the
        // protected slot by being looked up a second time.
        m_atomicStringLookupCache.insertProbation(src, len, resultString);
    }

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
private:
    // Free native storage only: no strings or GC-managed objects are retained.
    Optional<unsigned*> m_regexpMatchBuffer;
    size_t m_regexpMatchBufferCapacity{ 0 };
#endif
};
} // namespace Escargot

#endif
