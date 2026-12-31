/*
 * Copyright (c) 2021-present Samsung Electronics Co., Ltd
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

#ifndef __EscargotThreadLocalRecord__
#define __EscargotThreadLocalRecord__

namespace WTF {
class BumpPointerAllocator;
}

#if defined(ENABLE_WASM)
struct wasm_engine_t;
struct wasm_store_t;
struct WASMContext {
    wasm_engine_t* engine;
    wasm_store_t* store;
    uint64_t lastGCCheckTime;
};
#endif

#include <atomic>

struct GC_ms_entry;
namespace Escargot {

class ASTAllocator;
class VMInstance;
class String;
class Value;

class GCEventListenerSet {
public:
    typedef void (*OnEventListener)(void* data);
    // Listener data is not traced by BDWGC. A listener that stores a GC heap
    // pointer there must remove itself before that object can be reclaimed.
    typedef GC_ms_entry* (*OnMarkStackEmptyListener)(GC_ms_entry* markStackTop, GC_ms_entry* markStackLimit, void* data);
    typedef std::vector<std::pair<OnEventListener, void*>> EventListenerVector;

    GCEventListenerSet()
        : m_isFullGC(false)
    {
    }
    ~GCEventListenerSet()
    {
        reset();
    }

    EventListenerVector* ensureMarkStartListeners();
    EventListenerVector* ensureMarkEndListeners();
    EventListenerVector* ensureReclaimStartListeners();
    EventListenerVector* ensureReclaimEndListeners();
    typedef std::vector<std::pair<OnMarkStackEmptyListener, void*>> MarkStackEmptyListenerVector;
    MarkStackEmptyListenerVector* ensureMarkStackEmptyListeners();
    bool hasMarkStackEmptyListener(OnMarkStackEmptyListener listener, void* data) const;
    bool addMarkStackEmptyListener(OnMarkStackEmptyListener listener, void* data);
    bool removeMarkStackEmptyListener(OnMarkStackEmptyListener listener, void* data);

    Optional<EventListenerVector*> markStartListeners() const
    {
        return m_markStartListeners;
    }

    Optional<EventListenerVector*> markEndListeners() const
    {
        return m_markEndListeners;
    }

    Optional<EventListenerVector*> reclaimStartListeners() const
    {
        return m_reclaimStartListeners;
    }

    Optional<MarkStackEmptyListenerVector*> markStackEmptyListeners() const
    {
        return m_markStackEmptyListeners;
    }

    Optional<EventListenerVector*> reclaimEndListeners() const
    {
        return m_reclaimEndListeners;
    }

    // set by the bdwgc start callback (GC_set_start_callback), which bdwgc invokes
    // only right before a full GC; cleared once by the event dispatcher after
    // all RECLAIM_END listeners of that cycle have run (see genericGCEventListener)
    void markFullGC()
    {
        m_isFullGC = true;
    }

    bool isFullGCFlag() const
    {
        return m_isFullGC;
    }

    void clearFullGCFlag()
    {
        m_isFullGC = false;
    }

    void reset();

private:
    Optional<EventListenerVector*> m_markStartListeners;
    Optional<EventListenerVector*> m_markEndListeners;
    Optional<EventListenerVector*> m_reclaimStartListeners;
    Optional<EventListenerVector*> m_reclaimEndListeners;
    Optional<MarkStackEmptyListenerVector*> m_markStackEmptyListeners;
    bool m_isFullGC;
};

// ThreadLocal has thread-local values
// ThreadLocal should be created for each thread
// ThreadLocal is a non-GC global object which means that users who want to customize it should manage memory by themselves
class ThreadLocal {
    friend class String;
    friend class StackOverflowDisabler;
    static MAY_THREAD_LOCAL bool inited;
#if defined(ENABLE_TLS_ACCESS_BY_ADDRESS)
    static size_t g_stackLimitTlsOffset;

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    static size_t g_cageBaseTlsOffset;
    static size_t g_emptyStringTlsOffset;
#endif
    static size_t g_gcEpochTlsOffset;

#elif defined(ENABLE_TLS_ACCESS_BY_PTHREAD_KEY)
    // signed: on glibc TLS_DTV_AT_TP targets (arm, aarch64, riscv) the key slot
    // lies below the thread pointer, see checkPthreadKey() in ThreadLocal.cpp
    static ptrdiff_t g_stackLimitKeyOffset;
    static pthread_key_t g_stackLimitKey;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    static ptrdiff_t g_cageBaseKeyOffset;
    static pthread_key_t g_cageBaseKey;
    // the empty string needs a key (and thus a slot) of its own: the word next
    // to another key's slot belongs to that key's neighbor in libc's key array,
    // not to us
    static ptrdiff_t g_emptyStringKeyOffset;
    static pthread_key_t g_emptyStringKey;
#endif
    static ptrdiff_t g_gcEpochKeyOffset;
    static pthread_key_t g_gcEpochKey;
    static void initializeTlsKeySlotOffsets();
#endif

    // Global data per thread
    // Another thread may write this one, see interruptStack().
    static MAY_THREAD_LOCAL size_t g_stackLimit;
    // The limit that the stack really has.
    static MAY_THREAD_LOCAL size_t g_nativeStackLimit;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    static MAY_THREAD_LOCAL uintptr_t g_cageBase;
    static MAY_THREAD_LOCAL String* g_emptyStringInstance;
#else
    static String* g_emptyStringInstance;
#endif
    static MAY_THREAD_LOCAL std::mt19937* g_randEngine;
    static MAY_THREAD_LOCAL bf_context_t g_bfContext;
#if defined(ENABLE_WASM)
    static MAY_THREAD_LOCAL WASMContext g_wasmContext;
#endif
    static MAY_THREAD_LOCAL GCEventListenerSet* g_gcEventListenerSet;
    static MAY_THREAD_LOCAL ASTAllocator* g_astAllocator;
    static MAY_THREAD_LOCAL WTF::BumpPointerAllocator* g_bumpPointerAllocator;
#if defined(ENABLE_TCO)
    static MAY_THREAD_LOCAL Value* g_tcoBuffer;
#endif
    // custom data allocated by user through Platform::allocateThreadLocalCustomData
    static MAY_THREAD_LOCAL void* g_customData;
#if defined(ENABLE_THREADING)
    // Native storage intentionally does not root VMs in the GC heap.
    static MAY_THREAD_LOCAL std::vector<VMInstance*>* g_asyncWaiterVMInstances;
#endif
    static MAY_THREAD_LOCAL int g_pruningCompiledByteCodesVMCount;
    static MAY_THREAD_LOCAL size_t g_gcEpoch;

#if defined(ENABLE_TLS_ACCESS_BY_ADDRESS) || defined(ENABLE_TLS_ACCESS_BY_PTHREAD_KEY)
    static ALWAYS_INLINE char* tlsBaseAddress()
    {
#if defined(CPU_X86_64)
        char* fs;
        asm inline("mov %%fs:0, %0"
                   : "=r"(fs));
        return fs;
#elif defined(CPU_X86)
        char* gs;
        asm inline("movl %%gs:0, %0"
                   : "=r"(gs));
        return gs;
#elif defined(CPU_ARM32)
        char* result;
        asm inline("mrc p15, 0, %0, c13, c0, 3"
                   : "=r"(result));
        return result;
#elif defined(CPU_ARM64)
        char* result;
        asm inline("mrs %0, tpidr_el0"
                   : "=r"(result));
        return result;
#elif defined(CPU_RISCV32) || defined(CPU_RISCV64)
        char* result;
        asm inline("mv %0, tp"
                   : "=r"(result));
        return result;
#else
        return reinterpret_cast<char*>(__builtin_thread_pointer());
#endif
    }
#endif

#if defined(ENABLE_TLS_ACCESS_BY_ADDRESS)
    static ALWAYS_INLINE char* tlsValueAddress(size_t offset)
    {
        // On x86-64/x86 Linux, static TLS variables sit *below* the thread
        // pointer (TLS "Variant II"), so `offset` here is really a wrapped
        // negative ptrdiff_t. `base + offset` as pointer arithmetic leaves
        // the bounds of the object `base` points to, which is UB per the
        // standard even though it lands on the correct address on every
        // real target (mod 2^64 wraparound) -- do the add as an integer
        // instead, where unsigned overflow is well-defined. Same codegen
        // (single `lea`), just not flagged by UBSan's pointer-overflow check.
        return reinterpret_cast<char*>(reinterpret_cast<uintptr_t>(tlsBaseAddress()) + offset);
    }

    static ALWAYS_INLINE size_t readTlsValue(size_t offset)
    {
#if defined(CPU_X86_64)
        size_t value;
        asm inline("mov %%fs:(%1), %0"
                   : "=r"(value)
                   : "r"(offset));
        return value;
#elif defined(CPU_X86)
        size_t value;
        asm inline("movl %%gs:(%1), %0"
                   : "=r"(value)
                   : "r"(offset));
        return value;
#elif defined(CPU_ARM32) || defined(CPU_ARM64) || defined(CPU_RISCV32) || defined(CPU_RISCV64)
        // Same plain offset-from-thread-pointer read as ARM: RISC-V Linux uses
        // the standard ELF "Variant I" TLS ABI (thread pointer in `tp`, TLS
        // block reached via a fixed offset from it) just like ARM, with no
        // special addressing-mode instruction needed once tlsBaseAddress()
        // has resolved the base (see its CPU_RISCV32/CPU_RISCV64 case above).
        // This case was previously missing here (only tlsBaseAddress() had a
        // RISC-V branch, not readTlsValue()), so falling through with no
        // return statement produced undefined behavior whenever
        // ENABLE_TLS_ACCESS_BY_ADDRESS was compiled in for riscv32/riscv64
        // (observed as a SIGSEGV in CI once ESCARGOT_TLS_ACCESS_BY_ADDRESS
        // started defaulting ON for riscv64 too).
        return *(reinterpret_cast<size_t*>(tlsValueAddress(offset)));
#endif
    }

    // For a value that another thread may write with an atomic store.
    static ALWAYS_INLINE size_t readTlsValueAtomic(size_t offset)
    {
#if defined(CPU_X86_64)
        // This is the instruction of a relaxed atomic load, but std::atomic can't
        // address it by %fs. Without volatile the compiler could reuse an old value.
        size_t value;
        asm volatile("mov %%fs:(%1), %0"
                     : "=r"(value)
                     : "r"(offset));
        return value;
#elif defined(CPU_X86)
        size_t value;
        asm volatile("movl %%gs:(%1), %0"
                     : "=r"(value)
                     : "r"(offset));
        return value;
#else
        return reinterpret_cast<const std::atomic<size_t>*>(tlsValueAddress(offset))->load(std::memory_order_relaxed);
#endif
    }

#endif

public:
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    static ALWAYS_INLINE uintptr_t cageBase()
    {
#if defined(ENABLE_TLS_ACCESS_BY_ADDRESS)
        return readTlsValue(g_cageBaseTlsOffset);
#elif defined(ENABLE_TLS_ACCESS_BY_PTHREAD_KEY)
        auto base = tlsBaseAddress();
        void** slot = reinterpret_cast<void**>(base + g_cageBaseKeyOffset);
        return reinterpret_cast<uintptr_t>(*slot);
#else
        return g_cageBase;
#endif
    }
#endif
#if defined(ENABLE_THREADING)
    static std::vector<VMInstance*>& asyncWaiterVMInstances()
    {
        ASSERT(inited);
        return *g_asyncWaiterVMInstances;
    }
#endif
    static void initialize(uint32_t optionFromGlobal = 0);
    static void finalize();
    static void destroyRuntimeForSharedLibraryUnload();
    static bool isInited()
    {
        return inited;
    }

    static ALWAYS_INLINE String* emptyString()
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)

#if defined(ENABLE_TLS_ACCESS_BY_ADDRESS)
        return reinterpret_cast<String*>(readTlsValue(g_emptyStringTlsOffset));
#elif defined(ENABLE_TLS_ACCESS_BY_PTHREAD_KEY)
        auto base = tlsBaseAddress();
        String*** ptr = reinterpret_cast<String***>(base + g_emptyStringKeyOffset);
        return **ptr;
#else
        return g_emptyStringInstance;
#endif

#else
        return g_emptyStringInstance;
#endif
    }

    // Global data getter
    static ALWAYS_INLINE size_t stackLimit()
    {
        ASSERT(inited);
#if defined(ENABLE_TLS_ACCESS_BY_ADDRESS)
        return readTlsValueAtomic(g_stackLimitTlsOffset);
#elif defined(ENABLE_TLS_ACCESS_BY_PTHREAD_KEY)
        auto base = tlsBaseAddress();
        std::atomic<size_t>** ptr = reinterpret_cast<std::atomic<size_t>**>(base + g_stackLimitKeyOffset);
        return (*ptr)->load(std::memory_order_relaxed);
#else
        return reinterpret_cast<const std::atomic<size_t>*>(&g_stackLimit)->load(std::memory_order_relaxed);
#endif
    }

    // stackLimit() may be passed only because of interruptStack(). This tells
    // whether the stack is really exhausted.
    static bool isStackOverflow()
    {
#ifdef STACK_GROWS_DOWN
        return g_nativeStackLimit > (size_t)currentStackPointer();
#else
        return g_nativeStackLimit < (size_t)currentStackPointer();
#endif
    }

    static size_t* stackLimitAddress()
    {
        return &g_stackLimit;
    }

    // Makes the next CHECK_STACK_OVERFLOW() of the thread that owns `limit`
    // take its slow path. Any thread can call this while that one lives: the
    // limit is one aligned word, which is only compared with.
    static void interruptStack(size_t* limit)
    {
#ifdef STACK_GROWS_DOWN
        reinterpret_cast<std::atomic<size_t>*>(limit)->store(SIZE_MAX, std::memory_order_relaxed);
#else
        reinterpret_cast<std::atomic<size_t>*>(limit)->store(0, std::memory_order_relaxed);
#endif
    }

    static void restoreStackLimit()
    {
        reinterpret_cast<std::atomic<size_t>*>(&g_stackLimit)->store(g_nativeStackLimit, std::memory_order_relaxed);
        // An interruption that this overwrites has set its flag before, which
        // the caller has to look at now.
        std::atomic_thread_fence(std::memory_order_seq_cst);
    }

    // Use this limit if you want to use more stack
    static size_t extendedStackLimit()
    {
#ifdef STACK_GROWS_DOWN
        return g_nativeStackLimit + STACK_FREESPACE_FROM_LIMIT / 2;
#else
        return g_nativeStackLimit - STACK_FREESPACE_FROM_LIMIT / 2;
#endif
    }

    static std::mt19937& randEngine()
    {
        ASSERT(inited && !!g_randEngine);
        return *g_randEngine;
    }

    static bf_context_t* bfContext()
    {
        ASSERT(inited && !!g_bfContext.realloc_func);
        return &g_bfContext;
    }

#if defined(ENABLE_WASM)
    static wasm_store_t* wasmStore()
    {
        ASSERT(inited && !!g_wasmContext.store);
        return g_wasmContext.store;
    }
#endif

    static GCEventListenerSet& gcEventListenerSet()
    {
        ASSERT(inited && !!g_gcEventListenerSet);
        return *g_gcEventListenerSet;
    }

    static ALWAYS_INLINE int& pruningCompiledByteCodesVMCount()
    {
        return g_pruningCompiledByteCodesVMCount;
    }

    static ALWAYS_INLINE size_t& gcEpoch()
    {
        ASSERT(inited);
#if defined(ENABLE_TLS_ACCESS_BY_ADDRESS)
        ASSERT(g_gcEpoch == *reinterpret_cast<size_t*>(tlsValueAddress(g_gcEpochTlsOffset)));
        return *reinterpret_cast<size_t*>(tlsValueAddress(g_gcEpochTlsOffset));
#elif defined(ENABLE_TLS_ACCESS_BY_PTHREAD_KEY)
        auto base = tlsBaseAddress();
        size_t** ptr = reinterpret_cast<size_t**>(base + g_gcEpochKeyOffset);
        return **ptr;
#else
        return g_gcEpoch;
#endif
    }

    static ASTAllocator* astAllocator()
    {
        ASSERT(inited && !!g_astAllocator);
        return g_astAllocator;
    }

    static WTF::BumpPointerAllocator* bumpPointerAllocator()
    {
        ASSERT(inited && !!g_bumpPointerAllocator);
        return g_bumpPointerAllocator;
    }

#if defined(ENABLE_TCO)
    static Value* tcoBuffer()
    {
        ASSERT(inited && !!g_tcoBuffer);
        return g_tcoBuffer;
    }
#endif

    static void* customData()
    {
        ASSERT(inited && !!g_customData);
        return g_customData;
    }
};

} // namespace Escargot

#endif
