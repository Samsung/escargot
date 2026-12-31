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

#include "Escargot.h"
#include "VMInstance.h"
#include "runtime/Global.h"
#include "runtime/ThreadLocal.h"
#include "runtime/Platform.h"
#include "runtime/ArrayObject.h"
#include "runtime/ArrayBufferObject.h"
#include "runtime/JSONStructureCache.h"
#include "runtime/StringObject.h"
#include "runtime/DateObject.h"
#include "runtime/JobQueue.h"
#include "runtime/CompressibleString.h"
#include "runtime/ReloadableString.h"
#include "parser/ScriptSource.h"
#include "intl/Intl.h"
#include "interpreter/ByteCode.h"
#include "heap/CustomAllocator.h"
#include "util/SpinLock.h"
#if defined(ENABLE_CODE_CACHE)
#include "codecache/CodeCache.h"
#endif

#include <mutex>
#include <time.h> // for tzname
#if defined(OS_WINDOWS)
#include <Windows.h>
#endif

namespace Escargot {

Value VMInstance::functionPrototypeNativeGetter(ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea)
{
    ASSERT(self->isFunctionObject());
    if (privateDataFromObjectPrivateArea.isEmpty()) {
        return self->asFunctionObject()->getFunctionPrototype(state);
    } else {
        return privateDataFromObjectPrivateArea;
    }
}

bool VMInstance::functionPrototypeNativeSetter(ExecutionState& state, Object* self, const Value& receiver, EncodedValue& privateDataFromObjectPrivateArea, const Value& setterInputData)
{
    ASSERT(self->isFunctionObject());
    privateDataFromObjectPrivateArea = setterInputData;
    return true;
}

static ObjectPropertyNativeGetterSetterData functionPrototypeNativeGetterSetterData(
    true, false, false, &VMInstance::functionPrototypeNativeGetter, &VMInstance::functionPrototypeNativeSetter);

static ObjectPropertyNativeGetterSetterData builtinFunctionPrototypeNativeGetterSetterData(
    false, false, false, &VMInstance::functionPrototypeNativeGetter, &VMInstance::functionPrototypeNativeSetter);

Value VMInstance::stringLengthNativeGetter(ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea)
{
    ASSERT(self->isStringObject());
    return Value(self->asStringObject()->primitiveValue()->length());
}

bool VMInstance::stringLengthNativeSetter(ExecutionState& state, Object* self, const Value& receiver, EncodedValue& privateDataFromObjectPrivateArea, const Value& setterInputData)
{
    return false;
}

static ObjectPropertyNativeGetterSetterData stringLengthGetterSetterData(
    false, false, false, &VMInstance::stringLengthNativeGetter, &VMInstance::stringLengthNativeSetter);

Value VMInstance::regexpLastIndexNativeGetter(ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea)
{
    if (!self->isRegExpObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "getter called on non-RegExp object");
    }
    return self->asRegExpObject()->lastIndex();
}

bool VMInstance::regexpLastIndexNativeSetter(ExecutionState& state, Object* self, const Value& receiver, EncodedValue& privateDataFromObjectPrivateArea, const Value& setterInputData)
{
    ASSERT(self->isRegExpObject());
    self->asRegExpObject()->setLastIndex(state, setterInputData);
    return true;
}

static ObjectPropertyNativeGetterSetterData regexpLastIndexGetterSetterData(
    true, false, false, &VMInstance::regexpLastIndexNativeGetter, &VMInstance::regexpLastIndexNativeSetter);

#if defined(ENABLE_COMPRESSIBLE_STRING)

#ifndef ESCARGOT_COMPRESSIBLE_COMPRESS_GC_CHECK_INTERVAL
#define ESCARGOT_COMPRESSIBLE_COMPRESS_GC_CHECK_INTERVAL 1000
#endif
#ifndef ESCARGOT_COMPRESSIBLE_COMPRESS_USED_BEFORE_INTERVAL
#define ESCARGOT_COMPRESSIBLE_COMPRESS_USED_BEFORE_INTERVAL 1000
#endif
#ifndef ESCARGOT_COMPRESSIBLE_COMPRESS_MIN_SIZE
#define ESCARGOT_COMPRESSIBLE_COMPRESS_MIN_SIZE 1024 * 128
#endif

void VMInstance::compressStringsIfNeeds(uint64_t currentTickCount)
{
    auto& currentAllocatedCompressibleStrings = compressibleStrings();
    const size_t& currentAllocatedCompressibleStringsCount = currentAllocatedCompressibleStrings.size();
    size_t mostBigIndex = SIZE_MAX;

    for (size_t i = 0; i < currentAllocatedCompressibleStringsCount; i++) {
        currentAllocatedCompressibleStrings[i]->compressColdChunks(currentTickCount, ESCARGOT_COMPRESSIBLE_COMPRESS_USED_BEFORE_INTERVAL);
        if (!currentAllocatedCompressibleStrings[i]->isCompressed()
            && currentTickCount - currentAllocatedCompressibleStrings[i]->m_lastUsedTickcount > ESCARGOT_COMPRESSIBLE_COMPRESS_USED_BEFORE_INTERVAL
            && currentAllocatedCompressibleStrings[i]->decomressedBufferSize() > ESCARGOT_COMPRESSIBLE_COMPRESS_MIN_SIZE) {
            if (mostBigIndex == SIZE_MAX) {
                mostBigIndex = i;
            } else if (currentAllocatedCompressibleStrings[i]->decomressedBufferSize() > currentAllocatedCompressibleStrings[mostBigIndex]->decomressedBufferSize()) {
                mostBigIndex = i;
            }
        }
    }

    if (mostBigIndex != SIZE_MAX) {
        currentAllocatedCompressibleStrings[mostBigIndex]->compress();
    }
}
#endif

static void markHashSet(GC_word* desc, size_t base)
{
#if defined(COMPILER_MSVC) || defined(COMPILER_CLANG_CL)
    GC_set_bit(desc, base + 2); // m_ht.m_buckets_data
    GC_set_bit(desc, base + 5); // m_ht.m_buckets
#else
    GC_set_bit(desc, base + 1); // m_ht.m_buckets_data
    GC_set_bit(desc, base + 4); // m_ht.m_buckets
#endif
}

void* VMInstance::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word desc[GC_BITMAP_SIZE(VMInstance)] = { 0 };
        markHashSet(desc, GC_WORD_OFFSET(VMInstance, m_atomicStringMap));
#define DECLARE_GLOBAL_SYMBOLS(name) GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_globalSymbols.name));
        DEFINE_GLOBAL_SYMBOLS(DECLARE_GLOBAL_SYMBOLS);
#undef DECLARE_GLOBAL_SYMBOLS

        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_globalSymbolRegistry));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_currentSandBox));

        // the pooled records are only reachable from here, so every slot has to
        // be in the descriptor; a missed slot lets the collector take a record
        // that is still waiting to be handed out again
        for (size_t i = 0; i < iteratorRecordPoolCapacity; i++) {
            GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_iteratorRecordPool) + i);
        }

        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_proxyObjectStructure));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_arrayObjectStructure));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForFunctionObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForNotConstructorFunctionObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForBuiltinFunctionObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForFunctionPrototypeObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForBoundFunctionObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForClassConstructorFunctionObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForClassConstructorFunctionObjectWithName));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForWrappedFunctionObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForStringObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForRegExpObject));
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_regexpResultStructure));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_regexpResultWithIndicesStructure));
#endif
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForMappedArgumentsObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultStructureForUnmappedArgumentsObject));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_defaultPrivateMemberStructure));
        markHashSet(desc, GC_WORD_OFFSET(VMInstance, m_rootedObjectStructure));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_jsonStructureCache));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_onVMInstanceDestroyData));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_toStringRecursionPreventer));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_regexpCache));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_regexpOptionStringCache));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_jobQueue));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_controlFlowRecordPool.m_head));
#if defined(ENABLE_INTL)
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_intlAvailableLocales));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_intlCollatorAvailableLocales));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_intlPluralRulesAvailableLocales));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_caseMappingAvailableLocales));
#endif
#if defined(ENABLE_THREADING)
        // Trace all std::vector bookkeeping words without assuming the STL's
        // layout. Its elements must be constructed/destructed for shared_ptr.
        for (size_t i = 0; i < sizeof(AsyncWaiterData) / sizeof(GC_word); ++i) {
            GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_asyncWaiterData) + i);
        }
#endif

        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_smallStringCache.m_objects));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_smallStringCache.m_metadata));

        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_atomicStringLookupCache.m_objects));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_atomicStringLookupCache.m_metadata));

        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_int32StringCacheObjects));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_int32StringCacheKeys));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_doubleStringCacheObjects));
        GC_set_bit(desc, GC_WORD_OFFSET(VMInstance, m_doubleStringCacheKeys));

        descr = GC_make_descriptor(desc, GC_WORD_LEN(VMInstance));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

void vmMarkStartCallback(void* data)
{
#if !defined(ESCARGOT_DEBUGGER)
    if (GC_is_incremental_mode() && !ThreadLocal::gcEventListenerSet().isFullGCFlag()) {
        return;
    }

    // in debugger mode, do not remove ByteCodeBlock
    VMInstance* self = (VMInstance*)data;

    self->m_lastGCMarkStartTickCount = fastTickCount();

    bool inIdleMode = self->inIdleMode();
    if (UNLIKELY(inIdleMode)) {
        // dropping everything when the app backgrounds is intended, unlike the
        // steady-state case below
        self->m_regexpCache->clear();
    } else if (self->m_regexpCache->size() > REGEXP_CACHE_SIZE_MAX) {
        // CLOCK sweep instead of a full clear(): entries a live RegExpObject still shares
        // aren't freed by clear() anyway (internalInit copies m_yarrPattern/m_bytecodePattern
        // into the object itself), so wiping the map only forces a duplicate recompile on next
        // use. The sweep only drops entries untouched since the previous sweep.
        self->m_regexpCache->pruneUnused();
    }

    if (!self->m_isPruningCompiledByteCodes
        && ((self->compiledByteCodeSize() > self->maxCompiledByteCodeSize() && (self->m_config & (size_t)VMInstance::ConfigFlag::PruneCompiledByteCodesWhileGC)) || UNLIKELY(inIdleMode && (self->m_config & (size_t)VMInstance::ConfigFlag::PruneCompiledByteCodesEnterIdle)))) {
        // NOTE
        // start a bytecode pruning cycle. while this flag is set, the mark procedure of
        // InterpretedCodeBlock does not trace m_byteCodeBlock references (see CustomAllocator.cpp),
        // so ByteCodeBlocks reachable only through their CodeBlock are collected at the end of
        // this GC cycle. references from the stack or from paused execution states (generators)
        // keep their blocks alive as usual, and the mutator always observes valid references:
        // dying blocks disconnect themselves from their CodeBlock in the disclaim callback
        // before their memory is reclaimed.
        // this works for both non-incremental GC (blocks are swept within the same collection)
        // and incremental GC (marking may be abandoned and resumed freely; blocks used while
        // the cycle is in progress survive via the stack rescan of the final mark pause).
        // MARK_START can be fired multiple times in one incremental cycle (each stopped-mark
        // attempt), so the flag guards against re-entering
        self->m_isPruningCompiledByteCodes = true;
        if (ThreadLocal::pruningCompiledByteCodesVMCount() == 0) {
            setInterpretedCodeBlockDescriptorToProc();
        }
        ThreadLocal::pruningCompiledByteCodesVMCount()++;
    }
#endif
}

void vmReclaimEndCallback(void* data)
{
    VMInstance* self = (VMInstance*)data;

    if (GC_is_incremental_mode() && !ThreadLocal::gcEventListenerSet().isFullGCFlag()) {
        return;
    }

    ThreadLocal::gcEpoch() = GC_get_gc_no();
    self->m_arrayBufferBytesSinceGC = 0;
#if defined(ENABLE_COMPRESSIBLE_STRING)
    auto currentTick = fastTickCount();
    if (currentTick - self->m_lastCompressibleStringsTestTime > ESCARGOT_COMPRESSIBLE_COMPRESS_GC_CHECK_INTERVAL) {
        if (self->m_config & (size_t)VMInstance::ConfigFlag::CompressCompressibleStringsWhileGC) {
            self->compressStringsIfNeeds(currentTick);
        }
        self->m_lastCompressibleStringsTestTime = currentTick;
    }
#endif

    if (self->m_isPruningCompiledByteCodes) {
        size_t remainingSize = self->compiledByteCodeSize();
        size_t newLimit = std::max((size_t)SCRIPT_FUNCTION_OBJECT_BYTECODE_SIZE_MAX, remainingSize + SCRIPT_FUNCTION_OBJECT_BYTECODE_SIZE_MAX);
        self->setMaxCompiledByteCodeSize(newLimit);
        // the pruning cycle started at MARK_START is finished.
        // dead ByteCodeBlocks already subtracted their registered size from
        // compiledByteCodeSize() through the disclaim callback (this kind is swept
        // eagerly through GC_new_kind_enumerable())
        self->m_isPruningCompiledByteCodes = false;
        ThreadLocal::pruningCompiledByteCodesVMCount()--;
        if (ThreadLocal::pruningCompiledByteCodesVMCount() == 0) {
            setInterpretedCodeBlockDescriptorToTyped();
        }
    }

    /*
    if (t == GC_EventType::GC_EVENT_RECLAIM_END) {
        printf("Done GC: HeapSize: [%f MB , %f MB]\n", GC_get_memory_use() / 1024.f / 1024.f, GC_get_heap_size() / 1024.f / 1024.f);
        printf("bytecode Size %f KiB\n", self->compiledByteCodeSize() / 1024.f);
        printf("regexp cache size %zu\n", self->regexpCache()->size());
    }
    */
}

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
unsigned* VMInstance::allocateRegExpMatchBuffer(size_t count)
{
    if (m_regexpMatchBuffer && m_regexpMatchBufferCapacity == count) {
        unsigned* result = m_regexpMatchBuffer.value();
        m_regexpMatchBuffer.reset();
        m_regexpMatchBufferCapacity = 0;
        return result;
    }
    return std::allocator<unsigned>().allocate(count);
}

void VMInstance::releaseRegExpMatchBuffer(unsigned* buffer, size_t count)
{
    // A growing vector can return its old bounded buffer while retaining
    // exclusive ownership of a larger one. Reentrant calls cannot borrow
    // storage still owned by another vector.
    constexpr size_t maximumCapacity = 8192 / sizeof(unsigned);
    if (count <= maximumCapacity && count > m_regexpMatchBufferCapacity) {
        if (m_regexpMatchBuffer) {
            std::allocator<unsigned>().deallocate(m_regexpMatchBuffer.value(), m_regexpMatchBufferCapacity);
        }
        m_regexpMatchBuffer = buffer;
        m_regexpMatchBufferCapacity = count;
        return;
    }
    std::allocator<unsigned>().deallocate(buffer, count);
}

ObjectStructure* VMInstance::regExpResultStructure(bool hasIndices)
{
    auto& cached = hasIndices ? m_regexpResultWithIndicesStructure : m_regexpResultStructure;
    if (!cached) {
        // Share only the immutable property layout, never result values or
        // prototypes. Create the layout on first use in this VM.
        auto descriptor = ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::AllPresent);
        ObjectStructure* structure = m_arrayObjectStructure->addProperty(m_staticStrings.index, descriptor);
        structure = structure->addProperty(m_staticStrings.input, descriptor);
        if (hasIndices) {
            structure = structure->addProperty(m_staticStrings.indices, descriptor);
        }
        cached = structure->addProperty(m_staticStrings.groups, descriptor);
        cached.value()->markReferencedByInlineCache();
    }
    return cached.value();
}

#endif
struct VMInstance::Termination {
    Termination()
        : m_stackLimitAddress(ThreadLocal::stackLimitAddress())
        , m_target(ByteCodeLOC(SIZE_MAX), 0)
    {
        m_target.assignOpcodeInAddress();
    }

    static void store(ByteCodeBlock* block, const LoopJump& jump, size_t target)
    {
        reinterpret_cast<std::atomic<size_t>*>(block->m_code.data() + jump.m_operandOffset)->store(target, std::memory_order_relaxed);
    }

    void redirect(ByteCodeBlock* block, const std::vector<LoopJump>& jumps)
    {
        for (const LoopJump& jump : jumps) {
            store(block, jump, reinterpret_cast<size_t>(&m_target));
        }
    }

    // of the thread which runs the VM
    size_t* m_stackLimitAddress;
    // Where redirected jumps go, see isTerminationTarget(). The register is unused.
    ThrowOperation m_target;
    // guards the members below, the jumps and the changes of m_isTerminationRequested
    SpinLock m_lock;
    std::unordered_map<ByteCodeBlock*, std::vector<LoopJump>> m_loopJumps;
};

VMInstance::~VMInstance()
{
#if defined(ENABLE_THREADING)
    cancelAsyncWaiters();
    if (ThreadLocal::isInited()) {
        auto& instances = ThreadLocal::asyncWaiterVMInstances();
        instances.erase(std::remove(instances.begin(), instances.end(), this), instances.end());
    }
#endif
    // set this first; the ByteCodeBlock disclaim callback reads it (through
    // CodeBlocks which outlive this VMInstance) to skip touching dead owners
    m_isFinalized = true;
    m_controlFlowRecordPool.clear();

#if defined(ENABLE_COMPRESSIBLE_STRING)
    {
        auto& v = compressibleStrings();
        for (size_t i = 0; i < v.size(); i++) {
            v[i]->m_isOwnerMayFreed = true;
        }
    }
#endif
#if defined(ENABLE_RELOADABLE_STRING)
    {
        auto& v = reloadableStrings();
        for (size_t i = 0; i < v.size(); i++) {
            v[i]->m_isOwnerMayFreed = true;
        }
        for (ReloadableSourceString* source : reloadableSourceStrings()) {
            source->m_isOwnerMayFreed = true;
        }
    }
#endif

    // the mark procedure may still read this flag through CodeBlocks
    // which outlive this VMInstance
    if (m_isPruningCompiledByteCodes) {
        m_isPruningCompiledByteCodes = false;
        // we cannot modify gc-decsriptor here since there is no guarantee this timing is safe
        ThreadLocal::pruningCompiledByteCodesVMCount()--;
    } else {
        m_isPruningCompiledByteCodes = false;
    }

    // remove gc event callback
    if (ThreadLocal::isInited()) {
        GCEventListenerSet& list = ThreadLocal::gcEventListenerSet();
        Optional<GCEventListenerSet::EventListenerVector*> msListeners = list.markStartListeners();
        if (msListeners) {
            auto iter = std::find(msListeners->begin(), msListeners->end(), std::make_pair(vmMarkStartCallback, static_cast<void*>(this)));
            // the pointer could pointer end
            // because ThreadLocal can be differ regard to multiple init-deinit
            if (iter != msListeners->end()) {
                msListeners->erase(iter);
            }
        }

        Optional<GCEventListenerSet::EventListenerVector*> reListeners = list.reclaimEndListeners();
        if (reListeners) {
            auto iter = std::find(reListeners->begin(), reListeners->end(), std::make_pair(vmReclaimEndCallback, static_cast<void*>(this)));
            // the pointer could pointer end
            // because ThreadLocal can be differ regard to multiple init-deinit
            if (iter != reListeners->end()) {
                reListeners->erase(iter);
            }
        }
    }

    if (m_onVMInstanceDestroy) {
        m_onVMInstanceDestroy(this, m_onVMInstanceDestroyData);
    }

    clearCachesRelatedWithContext();
#if defined(ENABLE_ICU)
    if (m_calendar) {
        ucal_close(m_calendar.value());
    }
#endif

    delete m_termination;
    m_termination = nullptr;

#if defined(ENABLE_CODE_CACHE)
    delete m_codeCache;
#endif
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    if (m_regexpMatchBuffer) {
        std::allocator<unsigned>().deallocate(m_regexpMatchBuffer.value(), m_regexpMatchBufferCapacity);
        m_regexpMatchBuffer.reset();
        m_regexpMatchBufferCapacity = 0;
    }
#endif
}

VMInstance::VMInstance(const char* locale, const char* timezone, const char* baseCacheDir)
    : m_staticStrings(&m_atomicStringMap)
    , m_currentSandBox(nullptr)
    , m_termination(nullptr)
    , m_isTerminationRequested(false)
    , m_isFinalized(false)
    , m_inIdleMode(false)
    , m_didSomePrototypeObjectDefineIndexedProperty(false)
    , m_config((size_t)ConfigFlag::Default)
    , m_iteratorRecordPoolSize(0)
    , m_lastGCMarkStartTickCount(fastTickCount())
    , m_compiledByteCodeSize(0)
    , m_maxCompiledByteCodeSize(SCRIPT_FUNCTION_OBJECT_BYTECODE_SIZE_MAX)
    , m_isPruningCompiledByteCodes(false)
#if defined(ENABLE_COMPRESSIBLE_STRING)
    , m_lastCompressibleStringsTestTime(0)
    , m_compressibleStringsUncomressedBufferSize(0)
#endif
    , m_onVMInstanceDestroy(nullptr)
    , m_onVMInstanceDestroyData(nullptr)
#if defined(ENABLE_EXTENDED_API)
    , m_errorCreationCallback(nullptr)
    , m_errorCreationCallbackPublic(nullptr)
    , m_errorThrowCallback(nullptr)
    , m_errorThrowCallbackPublic(nullptr)
#endif
    , m_promiseHook(nullptr)
    , m_promiseHookPublic(nullptr)
    , m_promiseRejectCallback(nullptr)
    , m_promiseRejectCallbackPublic(nullptr)
    , m_toStringRecursionPreventer(nullptr)
    , m_regexpCache(nullptr)
    , m_regexpOptionStringCache(nullptr)
#ifdef ENABLE_ICU
    , m_calendar(nullptr)
#endif
    , m_jobQueue(nullptr)
#if defined(ENABLE_CODE_CACHE)
    , m_codeCache(nullptr)
#endif
#if defined(ENABLE_THREADING)
    , m_pendingAsyncWaiterCount(0)
    , m_asyncWaitersStopping(false)
#endif
    , m_int32StringCacheObjects(nullptr)
    , m_int32StringCacheKeys(nullptr)
    , m_doubleStringCacheObjects(nullptr)
    , m_doubleStringCacheKeys(nullptr)
{
    GC_REGISTER_FINALIZER_NO_ORDER(this, [](void* obj, void*) {
        VMInstance* self = (VMInstance*)obj;
        self->~VMInstance(); }, nullptr, nullptr, nullptr);

#if defined(ENABLE_THREADING)
    ThreadLocal::asyncWaiterVMInstances().push_back(this);
#endif
    m_staticStrings.initStaticStrings();

    m_toStringRecursionPreventer = new ToStringRecursionPreventer();

    m_regexpCache = new (GC) RegExpCacheMap();
    m_regexpOptionStringCache = (ASCIIString**)GC_MALLOC(256 * sizeof(ASCIIString*));
    memset(m_regexpOptionStringCache, 0, 256 * sizeof(ASCIIString*));

    m_smallStringCache.init();
    m_atomicStringLookupCache.init();

    m_int32StringCacheObjects = (String**)GC_MALLOC(int32StringCacheSize * sizeof(String*));
    memset(m_int32StringCacheObjects, 0, int32StringCacheSize * sizeof(String*));

    m_int32StringCacheKeys = (int32_t*)GC_MALLOC_ATOMIC(int32StringCacheSize * sizeof(int32_t));
    memset(m_int32StringCacheKeys, 0, int32StringCacheSize * sizeof(int32_t));

    m_doubleStringCacheObjects = (String**)GC_MALLOC(doubleStringCacheSize * sizeof(String*));
    memset(m_doubleStringCacheObjects, 0, doubleStringCacheSize * sizeof(String*));

    m_doubleStringCacheKeys = (uint64_t*)GC_MALLOC_ATOMIC(doubleStringCacheSize * sizeof(uint64_t));
    memset(m_doubleStringCacheKeys, 0, doubleStringCacheSize * sizeof(uint64_t));

#if defined(ENABLE_ICU)
    m_calendar = nullptr;
    if (timezone) {
        m_timezoneID = timezone;
    } else if (getenv("TZ")) {
        m_timezoneID = getenv("TZ");
    } else {
        m_timezoneID = "";
    }

    if (locale) {
        m_locale = locale;
    } else if (getenv("LOCALE") && strlen(getenv("LOCALE"))) {
        m_locale = getenv("LOCALE");
    } else {
#if defined(ENABLE_RUNTIME_ICU_BINDER)
        m_locale = RuntimeICUBinder::ICU::findSystemLocale(false);
        m_localeNeedsICU = m_locale.empty();
#else
        m_locale = uloc_getDefault();
#endif
    }

    // remove posix postfix(A_POSIX -> A)
    if (m_locale.find("_POSIX") == m_locale.length() - 6) {
        m_locale = m_locale.substr(0, m_locale.length() - 6);
    }
#endif

    // add gc event callback
    GCEventListenerSet& list = ThreadLocal::gcEventListenerSet();
    list.ensureMarkStartListeners()->push_back(std::make_pair(vmMarkStartCallback, this));
    list.ensureReclaimEndListeners()->push_back(std::make_pair(vmReclaimEndCallback, this));

#define DECLARE_GLOBAL_SYMBOLS(name) m_globalSymbols.name = new Symbol(new ASCIIStringFromExternalMemory("Symbol." #name, sizeof("Symbol." #name) - 1));
    DEFINE_GLOBAL_SYMBOLS(DECLARE_GLOBAL_SYMBOLS);
#undef DECLARE_GLOBAL_SYMBOLS

    ExecutionState stateForInit;

    m_defaultStructureForObject = new ObjectStructureWithTransition(ObjectStructureItemTightVector(), false, false, false, false);
    // A Proxy can resolve a property through its target or a trap.
    // Give it a distinct shape so it cannot hit ordinary property caches.
    m_proxyObjectStructure = new ObjectStructureWithTransition(ObjectStructureItemTightVector(), false, false, false, false);
    // Arrays have a virtual own length. Keep them out of ordinary length caches.
    m_arrayObjectStructure = new ObjectStructureWithTransition(ObjectStructureItemTightVector(), false, false, false, false);

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    // Transition descriptors store cage offsets; static native accessor data
    // must enter the cage too. The default shapes retain these four copies.
    auto* functionPrototypeAccessor = new ObjectPropertyNativeGetterSetterData(functionPrototypeNativeGetterSetterData);
    auto* builtinFunctionPrototypeAccessor = new ObjectPropertyNativeGetterSetterData(builtinFunctionPrototypeNativeGetterSetterData);
    auto* stringLengthAccessor = new ObjectPropertyNativeGetterSetterData(stringLengthGetterSetterData);
    auto* regexpLastIndexAccessor = new ObjectPropertyNativeGetterSetterData(regexpLastIndexGetterSetterData);
#else
    auto* functionPrototypeAccessor = &functionPrototypeNativeGetterSetterData;
    auto* builtinFunctionPrototypeAccessor = &builtinFunctionPrototypeNativeGetterSetterData;
    auto* stringLengthAccessor = &stringLengthGetterSetterData;
    auto* regexpLastIndexAccessor = &regexpLastIndexGetterSetterData;
#endif

    m_defaultStructureForFunctionObject = m_defaultStructureForObject->addProperty(m_staticStrings.length,
                                                                                   ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));
    m_defaultStructureForFunctionObject = m_defaultStructureForFunctionObject->addProperty(m_staticStrings.name,
                                                                                           ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));
    m_defaultStructureForFunctionObject = m_defaultStructureForFunctionObject->addProperty(m_staticStrings.prototype,
                                                                                           ObjectStructurePropertyDescriptor::createDataButHasNativeGetterSetterDescriptor(functionPrototypeAccessor));

    m_defaultStructureForBuiltinFunctionObject = m_defaultStructureForObject->addProperty(m_staticStrings.length,
                                                                                          ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));
    m_defaultStructureForBuiltinFunctionObject = m_defaultStructureForBuiltinFunctionObject->addProperty(m_staticStrings.name,
                                                                                                         ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));
    m_defaultStructureForBuiltinFunctionObject = m_defaultStructureForBuiltinFunctionObject->addProperty(m_staticStrings.prototype,
                                                                                                         ObjectStructurePropertyDescriptor::createDataButHasNativeGetterSetterDescriptor(builtinFunctionPrototypeAccessor));

    m_defaultStructureForNotConstructorFunctionObject = m_defaultStructureForObject->addProperty(m_staticStrings.length,
                                                                                                 ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));


    m_defaultStructureForNotConstructorFunctionObject = m_defaultStructureForNotConstructorFunctionObject->addProperty(m_staticStrings.name,
                                                                                                                       ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));


    m_defaultStructureForBoundFunctionObject = m_defaultStructureForObject->addProperty(m_staticStrings.length,
                                                                                        ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));
    m_defaultStructureForBoundFunctionObject = m_defaultStructureForBoundFunctionObject->addProperty(m_staticStrings.name,
                                                                                                     ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));

    m_defaultStructureForFunctionPrototypeObject = m_defaultStructureForObject->addProperty(m_staticStrings.constructor,
                                                                                            ObjectStructurePropertyDescriptor::createDataDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)(ObjectStructurePropertyDescriptor::WritablePresent | ObjectStructurePropertyDescriptor::ConfigurablePresent)));

    m_defaultStructureForClassConstructorFunctionObject = m_defaultStructureForObject->addProperty(m_staticStrings.length,
                                                                                                   ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));

    m_defaultStructureForClassConstructorFunctionObject = m_defaultStructureForClassConstructorFunctionObject->addProperty(m_staticStrings.prototype,
                                                                                                                           ObjectStructurePropertyDescriptor::createDataButHasNativeGetterSetterDescriptor(builtinFunctionPrototypeAccessor));

    m_defaultStructureForClassConstructorFunctionObjectWithName = m_defaultStructureForObject->addProperty(m_staticStrings.length,
                                                                                                           ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));

    m_defaultStructureForClassConstructorFunctionObjectWithName = m_defaultStructureForClassConstructorFunctionObjectWithName->addProperty(m_staticStrings.name,
                                                                                                                                           ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));

    m_defaultStructureForClassConstructorFunctionObjectWithName = m_defaultStructureForClassConstructorFunctionObjectWithName->addProperty(m_staticStrings.prototype,
                                                                                                                                           ObjectStructurePropertyDescriptor::createDataButHasNativeGetterSetterDescriptor(builtinFunctionPrototypeAccessor));

    m_defaultStructureForWrappedFunctionObject = m_defaultStructureForObject->addProperty(m_staticStrings.length,
                                                                                          ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));
    m_defaultStructureForWrappedFunctionObject = m_defaultStructureForWrappedFunctionObject->addProperty(m_staticStrings.name,
                                                                                                         ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent));

    m_defaultStructureForStringObject = m_defaultStructureForObject->addProperty(m_staticStrings.length, ObjectStructurePropertyDescriptor::createDataButHasNativeGetterSetterDescriptor(stringLengthAccessor));

    m_defaultStructureForRegExpObject = m_defaultStructureForObject->addProperty(m_staticStrings.lastIndex,
                                                                                 ObjectStructurePropertyDescriptor::createDataButHasNativeGetterSetterDescriptor(regexpLastIndexAccessor));

    m_defaultStructureForMappedArgumentsObject = m_defaultStructureForObject->addProperty(m_staticStrings.length, ObjectStructurePropertyDescriptor::createDataDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)(ObjectStructurePropertyDescriptor::WritablePresent | ObjectStructurePropertyDescriptor::ConfigurablePresent)));
    m_defaultStructureForMappedArgumentsObject = m_defaultStructureForMappedArgumentsObject->addProperty(m_staticStrings.callee, ObjectStructurePropertyDescriptor::createDataDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)(ObjectStructurePropertyDescriptor::WritablePresent | ObjectStructurePropertyDescriptor::ConfigurablePresent)));
    m_defaultStructureForMappedArgumentsObject = m_defaultStructureForMappedArgumentsObject->addProperty(ObjectStructurePropertyName(stateForInit, globalSymbols().iterator), ObjectStructurePropertyDescriptor::createDataDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)(ObjectStructurePropertyDescriptor::WritablePresent | ObjectStructurePropertyDescriptor::ConfigurablePresent)));
    m_defaultStructureForMappedArgumentsObject->markReferencedByInlineCache();

    m_defaultStructureForUnmappedArgumentsObject = m_defaultStructureForObject->addProperty(m_staticStrings.length, ObjectStructurePropertyDescriptor::createDataDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)(ObjectStructurePropertyDescriptor::WritablePresent | ObjectStructurePropertyDescriptor::ConfigurablePresent)));
    m_defaultStructureForUnmappedArgumentsObject = m_defaultStructureForUnmappedArgumentsObject->addProperty(m_staticStrings.callee, ObjectStructurePropertyDescriptor::createAccessorDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)(ObjectStructurePropertyDescriptor::NotPresent)));
    m_defaultStructureForUnmappedArgumentsObject = m_defaultStructureForUnmappedArgumentsObject->addProperty(ObjectStructurePropertyName(stateForInit, globalSymbols().iterator), ObjectStructurePropertyDescriptor::createDataDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)(ObjectStructurePropertyDescriptor::WritablePresent | ObjectStructurePropertyDescriptor::ConfigurablePresent)));
    m_defaultStructureForUnmappedArgumentsObject->markReferencedByInlineCache();

    m_defaultPrivateMemberStructure = new ObjectPrivateMemberStructure();

    m_jobQueue = new JobQueue();

#if defined(ENABLE_CODE_CACHE)
    if (UNLIKELY(!baseCacheDir || strlen(baseCacheDir) == 0)) {
        const char* homeDir = getenv("HOME");
        baseCacheDir = (!homeDir || strlen(homeDir) == 0) ? "/tmp" : homeDir;
    }
    m_codeCache = new CodeCache(baseCacheDir);
#endif
}

void VMInstance::enableTermination()
{
    if (!m_termination) {
        m_termination = new Termination();
    }
}

void VMInstance::requestTermination()
{
    ASSERT(isTerminationEnabled());
    std::lock_guard<SpinLock> lock(m_termination->m_lock);
    // restoreStackLimit() looks at the flag after it restores the limit, so the
    // flag has to be there first.
    m_isTerminationRequested.store(true);
    ThreadLocal::interruptStack(m_termination->m_stackLimitAddress);
    for (const auto& item : m_termination->m_loopJumps) {
        m_termination->redirect(item.first, item.second);
    }
}

void VMInstance::cancelTermination()
{
    ASSERT(m_termination->m_stackLimitAddress == ThreadLocal::stackLimitAddress());
    std::lock_guard<SpinLock> lock(m_termination->m_lock);
    m_isTerminationRequested.store(false);
    ThreadLocal::restoreStackLimit();
    for (const auto& item : m_termination->m_loopJumps) {
        size_t code = reinterpret_cast<size_t>(item.first->m_code.data());
        for (const LoopJump& jump : item.second) {
            Termination::store(item.first, jump, code + jump.m_target);
        }
    }
}

bool VMInstance::isTerminationTarget(const ThrowOperation* code) const
{
    return m_termination && code == &m_termination->m_target;
}

void VMInstance::registerLoopJumps(ByteCodeBlock* block, std::vector<LoopJump>&& jumps)
{
    jumps.shrink_to_fit();
    std::lock_guard<SpinLock> lock(m_termination->m_lock);
    auto& registered = m_termination->m_loopJumps[block];
    registered = std::move(jumps);
    if (UNLIKELY(isTerminationRequested())) {
        m_termination->redirect(block, registered);
    }
}

void VMInstance::unregisterLoopJumps(ByteCodeBlock* block)
{
    std::lock_guard<SpinLock> lock(m_termination->m_lock);
    m_termination->m_loopJumps.erase(block);
}

void VMInstance::restoreStackLimit()
{
    ThreadLocal::restoreStackLimit();
    if (m_isTerminationRequested.load()) {
        ThreadLocal::interruptStack(ThreadLocal::stackLimitAddress());
    }
}

void VMInstance::handleStackLimit(ExecutionState& state)
{
    VMInstance* self = state.context()->vmInstance();
    // Another VM of this thread may have to terminate, which its SandBox sees to
    // when it runs again. Until then this one goes on.
    self->restoreStackLimit();
    if (self->isTerminationRequested()) {
        throw TerminateExecution();
    }

    if (ThreadLocal::isStackOverflow()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "Maximum call stack size exceeded");
    }
}

#if defined(ENABLE_ICU)

#if defined(ENABLE_RUNTIME_ICU_BINDER)
void VMInstance::ensureLocale()
{
    m_locale = uloc_getDefault();
    if (m_locale.length() >= 6 && m_locale.find("_POSIX") == m_locale.length() - 6) {
        m_locale.resize(m_locale.length() - 6);
    }
    m_localeNeedsICU = false;
}
#endif

#if defined(ENABLE_RUNTIME_ICU_BINDER)
static std::string findTimezone()
{
    return RuntimeICUBinder::ICU::findSystemTimezoneName();
}
#elif defined(OS_WINDOWS)
static std::string findTimezone()
{
    DYNAMIC_TIME_ZONE_INFORMATION tz;
    DWORD ret = GetDynamicTimeZoneInformation(&tz);
    UErrorCode status = U_ZERO_ERROR;
    UChar result[256];
    int32_t len = ucal_getTimeZoneIDForWindowsID(
        (const UChar*)tz.TimeZoneKeyName, -1,
        "en_US",
        result,
        sizeof(result) / sizeof(UChar),
        &status);

    RELEASE_ASSERT(status == U_ZERO_ERROR);
    return (new UTF16String(result, len))->toNonGCUTF8StringData();
}
#else
static std::string findTimezone()
{
    UChar result[256];
    UErrorCode status = U_ZERO_ERROR;
    int32_t len = ucal_getHostTimeZone(result, sizeof(result) / sizeof(UChar), &status);
    if (U_SUCCESS(status)) {
        std::string u8Result;
        for (int32_t i = 0; i < len; i++) {
            u8Result.push_back(result[i]);
        }
        return u8Result;
    }

    // fallback
    time_t t;
    tm lt;
    t = time(NULL);
    localtime_r(&t, &lt);
    return lt.tm_zone;
}
#endif


void VMInstance::ensureCalendar()
{
    ensureTimezoneID();
    auto u16 = utf8StringToUTF16String(timezoneID().data(), timezoneID().size());
    UErrorCode status = U_ZERO_ERROR;
    m_calendar = ucal_open(u16.data(), u16.length(), "en", UCAL_DEFAULT, &status);
    RELEASE_ASSERT(m_calendar);
}

void VMInstance::ensureTimezoneID()
{
    if (m_timezoneID == "") {
        m_timezoneID = findTimezone();
    }
}

void VMInstance::ensureTzname()
{
    if (m_tzname[0].size()) {
        return;
    }

    auto u16timezoneID = String::fromUTF8(timezoneID().data(), timezoneID().size())->toUTF16StringData();
    UErrorCode status = U_ZERO_ERROR;
    UCalendar* cal = ucal_open(u16timezoneID.data(), u16timezoneID.length(), "en", UCAL_DEFAULT, &status);
    if (U_SUCCESS(status)) {
        UChar name[128];
        int32_t nameLength = ucal_getTimeZoneDisplayName(cal, UCalendarDisplayNameType::UCAL_STANDARD, locale().data(), name, sizeof(name) / sizeof(UChar), &status);
        if (U_SUCCESS(status)) {
            m_tzname[0] = (new UTF16String(name, nameLength))->toNonGCUTF8StringData();
            nameLength = ucal_getTimeZoneDisplayName(cal, UCalendarDisplayNameType::UCAL_DST, locale().data(), name, sizeof(name) / sizeof(UChar), &status);
            if (U_SUCCESS(status)) {
                m_tzname[1] = (new UTF16String(name, nameLength))->toNonGCUTF8StringData();
            }
        }
        ucal_close(cal);
        if (m_tzname[0].size() && m_tzname[1].size()) {
            return;
        }
    }

    // Fallback route
#if defined(OS_WINDOWS)
    size_t s;
    char tznameResult[100];
    _get_tzname(&s, tznameResult, sizeof(tznameResult), 0);
    m_tzname[0] = tznameResult;
    _get_tzname(&s, tznameResult, sizeof(tznameResult), 1);
    m_tzname[1] = tznameResult;
#else
    // FIXME tzset function is MT-safe but changing TZ value and read tzname is not MT-safe
#if defined(ENABLE_THREADING)
    static std::mutex s_mutex;
    std::lock_guard<std::mutex> guard(s_mutex);
#endif
    char* oldTZ = getenv("TZ");
    setenv("TZ", timezoneID().data(), 1);
    tzset();
    m_tzname[0] = ::tzname[0];
    m_tzname[1] = ::tzname[1];
    if (oldTZ) {
        setenv("TZ", oldTZ, 1);
    } else {
        unsetenv("TZ");
    }
    tzset();
#endif
}

#else
void VMInstance::ensureTzname()
{
    if (m_tzname[0].size()) {
        return;
    }
#if defined(OS_BAREMETAL)
    // No ::tzset()/::tzname on these targets in general -- go through the
    // embedder-provided PlatformRef hook instead (see
    // docs/porting/RTOS_PORTING_GUIDE.md). A port whose libc genuinely has
    // a working ::tzset()/::tzname can just forward to it from its own
    // PlatformRef::tzName() implementation.
    m_tzname[0] = Global::platform()->tzName(0);
    m_tzname[1] = Global::platform()->tzName(1);
#else
    tzset();
#if defined(OS_WINDOWS)
    m_tzname[0] = ::_tzname[0];
    m_tzname[1] = ::_tzname[1];
#else
    m_tzname[0] = ::tzname[0];
    m_tzname[1] = ::tzname[1];
#endif
#endif
}
#endif

JSONStructureCache* VMInstance::jsonStructureCache()
{
    if (!m_jsonStructureCache) {
        m_jsonStructureCache = new JSONStructureCache();
    }
    return m_jsonStructureCache.value();
}

void VMInstance::addObjectStructureToRootSet(ObjectStructure* structure)
{
    ASSERT(m_rootedObjectStructure.find(structure) == m_rootedObjectStructure.end());
    m_rootedObjectStructure.insert(structure);
    // if non-tranition structure not marked by inlinecache,
    // properties can be disappear if modifying property function is called
    structure->markReferencedByInlineCache();
}

class TempObjectStructure : public ObjectStructure {
public:
    TempObjectStructure(ObjectStructureItem* properties, size_t propertyCount)
        : ObjectStructure(false, false, false)
        , m_properties(properties)
        , m_propertyCount(propertyCount)
    {
    }

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& s) override
    {
        return std::make_pair(0, nullptr);
    }

    virtual ObjectStructureFindResult findIndexProperty(uint32_t) override
    {
        return std::make_pair(SIZE_MAX, Optional<const ObjectStructurePropertyDescriptor*>());
    }

    virtual const ObjectStructurePropertyDescriptor& propertyDescriptor(size_t valueIndex) const override
    {
        return m_properties[valueIndex].m_descriptor;
    }

    virtual bool isIndexProperty(size_t) const override
    {
        return false;
    }

    virtual uint32_t indexPropertyName(size_t) const override
    {
        ASSERT_NOT_REACHED();
        return Value::InvalidIndexPropertyValue;
    }

    virtual ObjectStructurePropertyNameResult nonIndexPropertyName(size_t valueIndex) const override
    {
        return m_properties[valueIndex].m_propertyName;
    }

    virtual size_t propertyCount() const override
    {
        return m_propertyCount;
    }

    virtual size_t namedPropertyCount() const override
    {
        return m_propertyCount;
    }

    virtual ObjectStructure* addProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc) override
    {
        return nullptr;
    }

    virtual ObjectStructure* addIndexProperty(uint32_t, const ObjectStructurePropertyDescriptor&) override
    {
        return nullptr;
    }

    virtual ObjectStructure* removeProperty(size_t pIndex) override
    {
        return nullptr;
    }

    virtual ObjectStructure* replacePropertyDescriptor(size_t idx, const ObjectStructurePropertyDescriptor& newDesc) override
    {
        return nullptr;
    }

    virtual ObjectStructure* convertToNonTransitionStructure() override
    {
        return nullptr;
    }

    virtual bool inTransitionMode() override
    {
        return false;
    }

private:
    ObjectStructureItem* m_properties;
    size_t m_propertyCount;
};

Optional<ObjectStructure*> VMInstance::findRootedObjectStructure(ObjectStructureItem* properties, size_t propertyCount)
{
    TempObjectStructure temp(properties, propertyCount);
    auto iter = m_rootedObjectStructure.find(&temp);
    if (iter != m_rootedObjectStructure.end()) {
        return *iter;
    }
    return nullptr;
}

void VMInstance::clearCachesRelatedWithContext()
{
    m_regexpCache->clear();
    m_jsonStructureCache = nullptr;
    globalSymbolRegistry().clear();
#if defined(ENABLE_CODE_CACHE)
    // CodeCache should be cleared here because CodeCache holds a lock of cache directory
    // this lock should be released immediately (destructor may be called later)
    m_codeCache->clear();
#endif
    if (ThreadLocal::isInited()) {
        bf_clear_cache(ThreadLocal::bfContext());
    }
}

void VMInstance::collectGarbageForArrayBufferAllocation(size_t byteLength)
{
    if (!byteLength || GC_is_disabled() || GC_get_disable_automatic_collection()) {
        return;
    }

    // Unmapped pages remain reusable heap capacity. Returning them to the OS
    // must not lower the allocation budget and cause more collections.
    const size_t heapSize = GC_get_heap_size() + GC_get_unmapped_bytes();
    const size_t budget = std::max(heapSize / (size_t)GC_get_free_space_divisor(), (size_t)1);
    const GC_word gcNo = GC_get_gc_no();
    if (m_arrayBufferBytesSinceGC >= budget) {
        // Account for native storage independently of the managed heap. One
        // collection suffices; the next buffer's size does not justify repeats.
        GC_gcollect_and_unmap();
    } else if (GC_get_bytes_since_gc() >= budget) {
        // Let the collector decide whether managed allocation warrants GC,
        // preserving its adjusted allocation and incremental-work policies.
        GC_collect_a_little();
    }
    if (GC_get_gc_no() != gcNo) {
        GC_invoke_finalizers();
    }
}

void VMInstance::accountArrayBufferAllocation(size_t byteLength)
{
    m_arrayBufferBytesSinceGC += std::min(byteLength, std::numeric_limits<size_t>::max() - m_arrayBufferBytesSinceGC);
}

void VMInstance::enterIdleMode()
{
    m_inIdleMode = true;

    // user can call this function many times without many performance concern
    if (GC_get_bytes_since_gc() > 4096) {
        GC_gcollect_and_unmap();
        GC_gcollect_and_unmap();
        GC_gcollect_and_unmap();
    }

#if defined(ENABLE_COMPRESSIBLE_STRING)
    if (m_config & (size_t)VMInstance::ConfigFlag::CompressCompressibleStringsEnterIdle) {
        // ESCARGOT_LOG_INFO("compressibleStringsUncomressedBufferSize before %lfKB\n", m_compressibleStringsUncomressedBufferSize/1024.f);
        auto& currentAllocatedCompressibleStrings = compressibleStrings();
        const size_t& currentAllocatedCompressibleStringsCount = currentAllocatedCompressibleStrings.size();

        for (size_t i = 0; i < currentAllocatedCompressibleStringsCount; i++) {
            if (!currentAllocatedCompressibleStrings[i]->isCompressed()) {
                currentAllocatedCompressibleStrings[i]->compress();
            }
        }
        // ESCARGOT_LOG_INFO("compressibleStringsUncomressedBufferSize after %lfKB\n", m_compressibleStringsUncomressedBufferSize/1024.f);
    }
#endif

#if defined(ENABLE_RELOADABLE_STRING)
    if (m_config & (size_t)VMInstance::ConfigFlag::UnloadReloadableStringsEnterIdle) {
        auto& currentAllocatedReloadableStrings = reloadableStrings();
        const size_t& currentAllocatedReloadableStringsCount = currentAllocatedReloadableStrings.size();
        for (ReloadableSourceString* source : reloadableSourceStrings()) {
            source->unload();
        }

        for (size_t i = 0; i < currentAllocatedReloadableStringsCount; i++) {
            if (!currentAllocatedReloadableStrings[i]->isUnloaded()) {
                currentAllocatedReloadableStrings[i]->unload();
            }
        }
    }
#endif

    m_inIdleMode = false;
}

void VMInstance::somePrototypeObjectDefineIndexedProperty(ExecutionState& state, Object* dirtyPrototypeObject, bool mayHaveInheritingObjects)
{
    ASSERT(dirtyPrototypeObject->isEverSetAsPrototypeObject());
    m_didSomePrototypeObjectDefineIndexedProperty = true;
    dirtyPrototypeObject->ensureRareData()->m_isIndexedPropertyDirtyAsPrototype = true;

    // marking the object is enough when nothing inherits from it yet: no
    // existing array can hold it in its chain, and any array created later
    // consults the chain itself. only an object that was already a prototype
    // can have live fast-mode arrays under it, and that costs a heap walk
    if (mayHaveInheritingObjects) {
        convertArraysWithDirtyPrototypeChainIntoNonFastMode(state);
    }
}

void VMInstance::prototypeChainOfObjectBecameDirty(ExecutionState& state, Object* object)
{
    if (object->isArrayObject()) {
        object->asArrayObject()->convertIntoNonFastMode(state);
    }
    // whatever inherits through this object lost the invariant as well
    if (UNLIKELY(object->isEverSetAsPrototypeObject())) {
        convertArraysWithDirtyPrototypeChainIntoNonFastMode(state);
    }
}

void VMInstance::convertArraysWithDirtyPrototypeChainIntoNonFastMode(ExecutionState& state)
{
    // only the arrays that actually inherit from a dirty object lose fast mode;
    // one on a clean chain -- a null-prototype spread array, or anything below
    // an untouched Array.prototype -- keeps it
    std::vector<ArrayObject*> affectedArrays;
    Escargot::HeapObjectIteratorCallback callback =
        [&affectedArrays](Escargot::ExecutionState& state, void* obj) {
            Escargot::ArrayObject* arr = (Escargot::ArrayObject*)obj;
            if (arr->isFastModeArray() && Object::prototypeChainMayHaveIndexedProperty(arr->rawInternalPrototypeObject())) {
                affectedArrays.push_back(arr);
            }
        };
    Escargot::ArrayObject::iterateArrays(state, callback);

    GC_disable();
    Vector<ArrayObject*, GCUtil::gc_malloc_allocator<ArrayObject*>> affectedArraysRooted;
    affectedArraysRooted.assign(affectedArrays.data(), affectedArrays.data() + affectedArrays.size());
    GC_enable();

    for (size_t i = 0; i < affectedArraysRooted.size(); i++) {
        affectedArraysRooted[i]->convertIntoNonFastMode(state);
    }
}

void VMInstance::enqueueJob(Job* job)
{
    m_jobQueue->enqueueJob(job);
    Global::platform()->markJSJobEnqueued(job->relatedContext());
}

void VMInstance::enqueueFinalizationRegistryCleanupJob(FinalizationRegistryCleanupJob* job)
{
    m_jobQueue->enqueueJobFromFinalizer(job);
    Global::platform()->markFinalizationRegistryCleanupJobEnqueued(job->relatedContext());
}

bool VMInstance::hasPendingJob()
{
    return m_jobQueue->hasNextJob();
}

SandBox::SandBoxResult VMInstance::executePendingJob()
{
    return m_jobQueue->nextJob()->run();
}

bool VMInstance::hasPendingJobFromAnotherThread()
{
#if defined(ENABLE_THREADING)
    return m_asyncWaiterData.size();
#else
    return false;
#endif
}

bool VMInstance::hasCompletedJobFromAnotherThread()
{
#if defined(ENABLE_THREADING)
    std::unique_lock<std::mutex> ul(m_asyncWaiterDataMutex);
    return m_pendingAsyncWaiterCount != 0;
#else
    return false;
#endif
}

bool VMInstance::waitEventFromAnotherThread(unsigned timeoutInMillisecond)
{
#if defined(ENABLE_THREADING)
    std::unique_lock<std::mutex> ul(m_asyncWaiterDataMutex);
    if (m_pendingAsyncWaiterCount) {
        return true;
    }
    bool notified = true;
    if (timeoutInMillisecond) {
        notified = m_waitEventFromAnotherThreadConditionVariable.wait_for(ul, std::chrono::milliseconds((int64_t)timeoutInMillisecond)) == std::cv_status::no_timeout;
    } else {
        m_waitEventFromAnotherThreadConditionVariable.wait(ul);
    }
    return notified;
#else
    return false;
#endif
}

#if defined(ENABLE_THREADING)
void VMInstance::cancelAsyncWaiters()
{
    {
        std::lock_guard<std::mutex> lock(m_asyncWaiterDataMutex);
        m_asyncWaitersStopping = true;
    }
    // Only the owning JS thread modifies the vector. Workers update completion
    // fields under m_asyncWaiterDataMutex, and never erase entries.
    for (auto& item : m_asyncWaiterData) {
        auto waiterItem = std::get<2>(item);
        std::lock_guard<std::mutex> lock(waiterItem->m_waiter->m_mutex);
        waiterItem->m_cancelled = true;
        waiterItem->m_conditionVariable.notify_one();
    }
    // A worker may be publishing completion: join without either mutex held.
    for (auto& item : m_asyncWaiterData) {
        if (std::get<4>(item)->joinable()) {
            std::get<4>(item)->join();
        }
    }
    std::lock_guard<std::mutex> lock(m_asyncWaiterDataMutex);
    m_asyncWaiterData.clear();
    m_pendingAsyncWaiterCount = 0;
}
#endif

void VMInstance::executePendingJobFromAnotherThread()
{
#if defined(ENABLE_THREADING)
    AsyncWaiterData completed;
    {
        std::lock_guard<std::mutex> lock(m_asyncWaiterDataMutex);
        for (size_t i = 0; i < m_asyncWaiterData.size(); i++) {
            if (std::get<5>(m_asyncWaiterData[i])) {
                completed.push_back(std::move(m_asyncWaiterData[i]));
                m_asyncWaiterData.erase(m_asyncWaiterData.begin() + i--);
            }
        }
        m_pendingAsyncWaiterCount = 0;
    }
    for (auto& item : completed) {
        // A platform notification can query the VM. Join outside its mutex,
        // keeping context and promise rooted until the worker exits.
        std::get<4>(item)->join();
        Context* context = std::get<0>(item);
        SandBox sb(context);
        sb.run([](ExecutionState& state, void* d) -> Value {
            AsyncWaiterDataItem* data = reinterpret_cast<AsyncWaiterDataItem*>(d);
            PromiseObject* promise = std::get<1>(*data)->asPromiseObject();
            if (std::get<3>(*data)) {
                promise->fulfill(state, state.context()->staticStrings().lazyOk().string());
            } else {
                promise->fulfill(state, state.context()->staticStrings().lazyTimedOut().string());
            }
            return promise;
        },
               &item);
    }
#endif
}

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
// some locale have script value on it eg) zh_Hant_HK. so we need to remove it
static std::string icuLocaleToBCP47LanguageRegionPair(const char* l)
{
    std::string v = l;
    for (size_t i = 0; i < v.length(); i++) {
        if (v[i] == '_') {
            v[i] = '-';
        }
    }
    auto c = Intl::canonicalizeLanguageTag(v);
    if (c.region.length()) {
        return c.language + "-" + c.region;
    }
    return c.language;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlCollatorAvailableLocales()
{
    if (m_intlCollatorAvailableLocales.size() == 0) {
        auto count = ucol_countAvailable();

        // after removing script value from locale
        // we should consider duplication
        // eg) zh, zh_Hans
        std::set<std::string> duplicateRemover;
        for (int32_t i = 0; i < count; ++i) {
            auto s = icuLocaleToBCP47LanguageRegionPair(ucol_getAvailable(i));
            if (duplicateRemover.find(s) == duplicateRemover.end()) {
                duplicateRemover.insert(s);
                String* locale = String::fromASCII(s.data(), s.length());
                m_intlCollatorAvailableLocales.pushBack(locale);
            }
        }
    }
    return m_intlCollatorAvailableLocales;
}

void VMInstance::ensureIntlSupportedLocales()
{
    if (m_intlAvailableLocales.size() == 0) {
#if !defined(NDEBUG)
        ASSERT(uloc_countAvailable() == udat_countAvailable());
        ASSERT(uloc_countAvailable() == unum_countAvailable());
        for (int32_t i = 0; i < uloc_countAvailable(); ++i) {
            ASSERT(std::string(uloc_getAvailable(i)) == std::string(udat_getAvailable(i)));
            ASSERT(std::string(uloc_getAvailable(i)) == std::string(unum_getAvailable(i)));
        }
#endif
        // after removing script value from locale
        // we should consider duplication
        // eg) zh, zh_Hans
        std::set<std::string> duplicateRemover;

        auto count = uloc_countAvailable();
        for (int32_t i = 0; i < count; ++i) {
            auto s = icuLocaleToBCP47LanguageRegionPair(uloc_getAvailable(i));
            if (duplicateRemover.find(s) == duplicateRemover.end()) {
                duplicateRemover.insert(s);
                String* locale = String::fromASCII(s.data(), s.length());
                m_intlAvailableLocales.pushBack(locale);
            }
        }
    }
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlDateTimeFormatAvailableLocales()
{
    ensureIntlSupportedLocales();
    return m_intlAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlNumberFormatAvailableLocales()
{
    ensureIntlSupportedLocales();
    return m_intlAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlRelativeTimeFormatAvailableLocales()
{
    ensureIntlSupportedLocales();
    return m_intlAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlDisplayNamesAvailableLocales()
{
    ensureIntlSupportedLocales();
    return m_intlAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlListFormatAvailableLocales()
{
    ensureIntlSupportedLocales();
    return m_intlAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlDurationFormatAvailableLocales()
{
    ensureIntlSupportedLocales();
    return m_intlAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlSegmenterAvailableLocales()
{
    ensureIntlSupportedLocales();
    return m_intlAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::caseMappingAvailableLocales()
{
    if (m_caseMappingAvailableLocales.size() == 0) {
        m_caseMappingAvailableLocales.pushBack(String::fromASCII("tr"));
        m_caseMappingAvailableLocales.pushBack(String::fromASCII("el"));
        m_caseMappingAvailableLocales.pushBack(String::fromASCII("lt"));
        m_caseMappingAvailableLocales.pushBack(String::fromASCII("az"));
    }
    return m_caseMappingAvailableLocales;
}

const Vector<String*, GCUtil::gc_malloc_allocator<String*>>& VMInstance::intlPluralRulesAvailableLocales()
{
    if (m_intlPluralRulesAvailableLocales.size() == 0) {
        UErrorCode status = U_ZERO_ERROR;
        UResourceBundle* rb = ures_openDirect(nullptr, "plurals", &status);
        ASSERT(U_SUCCESS(status));
        UResourceBundle* locales = ures_getByKey(rb, "locales", nullptr, &status);
        ASSERT(U_SUCCESS(status));

        UResourceBundle* res = nullptr;

        std::set<std::string> duplicateRemover;

        while (true) {
            res = ures_getNextResource(locales, res, &status);
            if (res == nullptr || U_FAILURE(status)) {
                break;
            }
            auto s = icuLocaleToBCP47LanguageRegionPair(ures_getKey(res));
            if (duplicateRemover.find(s) == duplicateRemover.end()) {
                duplicateRemover.insert(s);
                String* locale = String::fromASCII(s.data(), s.length());
                m_intlPluralRulesAvailableLocales.pushBack(locale);
            }
        }

        ures_close(res);
        ures_close(locales);
        ures_close(rb);
    }
    return m_intlPluralRulesAvailableLocales;
}
#endif

} // namespace Escargot
