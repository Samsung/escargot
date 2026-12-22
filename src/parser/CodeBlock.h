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

#ifndef __EscargotCodeBlock__
#define __EscargotCodeBlock__

#include "parser/ast/CommonASTData.h"
#include "parser/ScriptSource.h"
#include "runtime/AtomicString.h"

namespace Escargot {

class ByteCodeBlock;
class InterpretedCodeBlock;
class NativeCodeBlock;
class Script;
class Value;
class Object;
struct ASTScopeContext;
struct ByteCodeGenerateContext;

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
class CompressibleVariableMapIndex {
public:
    CompressibleVariableMapIndex(size_t index = 0)
    {
        // The cage cannot hold enough identifier records to exceed this bound.
        RELEASE_ASSERT(index <= (UINT32_MAX >> 1));
        m_index = (static_cast<uint32_t>(index) << 1) | 1;
    }

    operator size_t() const
    {
        return m_index >> 1;
    }

private:
    uint32_t m_index;
};

typedef HashMap<CompressibleAtomicString, CompressibleVariableMapIndex, std::hash<CompressibleAtomicString>, std::equal_to<CompressibleAtomicString>,
                CompressiblePointerAllocator<std::pair<const CompressibleAtomicString, CompressibleVariableMapIndex>>>
    FunctionContextVarMap;
static_assert(sizeof(tsl::detail_robin_hash::bucket_entry<std::pair<CompressibleAtomicString, CompressibleVariableMapIndex>, false>) == 12, "Variable-map buckets must keep four-byte keys and indexes");
#else
typedef HashMap<AtomicString, StorePositiveNumberAsOddNumber, std::hash<AtomicString>, std::equal_to<AtomicString>,
                GCUtil::gc_malloc_atomic_allocator<std::pair<AtomicString const, size_t>>>
    FunctionContextVarMap;
#endif

// length of argv is same with NativeFunctionInfo.m_argumentCount
// only in construct call, newTarget have Object*
typedef Value (*NativeFunctionPointer)(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget);

struct NativeFunctionInfo {
    enum Flags {
        Strict = 1,
        Constructor = 1 << 1,
    };

    bool m_isStrict : 1;
    bool m_isConstructor : 1;
    AtomicString m_name;
    NativeFunctionPointer m_nativeFunction;
    size_t m_argumentCount;

    NativeFunctionInfo(AtomicString name, NativeFunctionPointer fn, size_t argc, int flags = Flags::Strict | Flags::Constructor)
        : m_isStrict(flags & Strict)
        , m_isConstructor(flags & Constructor)
        , m_name(name)
        , m_nativeFunction(fn)
        , m_argumentCount(argc)
    {
    }
};


class CodeBlock : public gc {
public:
    void* operator new(size_t size) = delete;
    void* operator new[](size_t size) = delete;

    uint16_t functionLength() const;
    AtomicString functionName() const;
    void setFunctionName(AtomicString name);

    bool isNativeCodeBlock() const { return m_kind == Kind::Native; }
    bool isInterpretedCodeBlock() const { return m_kind != Kind::Native; }

    NativeCodeBlock* asNativeCodeBlock()
    {
        ASSERT(isNativeCodeBlock());
        return (NativeCodeBlock*)this;
    }

    InterpretedCodeBlock* asInterpretedCodeBlock()
    {
        ASSERT(isInterpretedCodeBlock());
        return (InterpretedCodeBlock*)this;
    }

    Context* context() const;

protected:
    // The three layouts have distinct allocation paths and GC descriptors.
    // An explicit kind avoids a native-width vtable pointer in every record.
    enum class Kind : uint8_t {
        Native,
        Interpreted,
        InterpretedWithRareData,
    };

    explicit CodeBlock(Kind kind)
        : m_kind(kind)
        , m_metadataShared(false)
        , m_hasParentScope(false)
#if defined(ESCARGOT_V8_COMPAT)
        , m_v8EagerFunction(false)
        , m_v8ContainsClass(false)
        , m_v8ArrowExpressionBody(false)
        , m_v8ArrowParameter(false)
#endif
        , m_constructedObjectPropertyCount(0)
        , m_pruningCount(0)
    {
    }

    Kind m_kind : 2;
    bool m_metadataShared : 1;
    bool m_hasParentScope : 1;
#if defined(ESCARGOT_V8_COMPAT)
    // API parse events and optional compile hints share the spare flag bits.
    friend class V8UseCounter;
    friend class V8Operations;
    friend class Script;
    bool m_v8EagerFunction : 1;
    bool m_v8ContainsClass : 1;
    bool m_v8ArrowExpressionBody : 1;
    bool m_v8ArrowParameter : 1;
#endif
    // The common header fits in four bytes. A top-level interpreted block
    // stores its Context in the slot used for the parent of nested functions.
    uint8_t m_constructedObjectPropertyCount;
    uint16_t m_pruningCount;
};

class NativeCodeBlock : public CodeBlock {
    friend int getValidValueInNativeCodeBlock(void* ptr, GC_mark_pair* arr);

public:
    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    NativeCodeBlock(Context* ctx, const NativeFunctionInfo& info)
        : CodeBlock(Kind::Native)
        , m_context(ctx)
        , m_isNativeConstructor(info.m_isConstructor)
        , m_isStrict(info.m_isStrict)
        , m_functionLength(info.m_argumentCount)
        , m_functionName(info.m_name)
        , m_nativeFunction(info.m_nativeFunction)
    {
    }

    uint16_t functionLength() const
    {
        return m_functionLength;
    }

    AtomicString functionName() const
    {
        return m_functionName;
    }

    void setFunctionName(AtomicString name)
    {
        m_functionName = name;
    }

    bool isNativeConstructor() const
    {
        return m_isNativeConstructor;
    }

    bool isStrict() const
    {
        return m_isStrict;
    }

    NativeFunctionPointer nativeFunction()
    {
        return m_nativeFunction;
    }

    Context* context() const { return m_context; }

private:
    CompressibleHeapPointer<Context> m_context;
    bool m_isNativeConstructor : 1;
    bool m_isStrict : 1;
    uint16_t m_functionLength;
    CompressibleAtomicString m_functionName;
    NativeFunctionPointer m_nativeFunction;
};

// Parsing still uses a hash map while declarations are inserted. A retained
// code block only needs name lookup and, occasionally, an added arguments
// binding. Keep those entries sorted without the hash map's spare buckets.
class FunctionContextNameIndex : public gc {
public:
    using Entry = std::pair<FunctionContextVarMap::key_type, FunctionContextVarMap::mapped_type>;
    using Entries = TightVector<Entry, GCUtil::gc_malloc_atomic_allocator<Entry>>;

    explicit FunctionContextNameIndex(const FunctionContextVarMap& map)
        : m_entries(map.size())
    {
        size_t i = 0;
        for (const auto& entry : map) {
            m_entries[i++] = entry;
        }
        if (m_entries.size() > 1) {
            std::sort(m_entries.begin(), m_entries.end(), [](const Entry& a, const Entry& b) {
                return reinterpret_cast<uintptr_t>(a.first.string()) < reinterpret_cast<uintptr_t>(b.first.string());
            });
        }
    }

    const Entries& entries() const { return m_entries; }
    size_t size() const { return m_entries.size(); }

    Optional<size_t> find(const AtomicString& name) const
    {
        size_t index = lowerBound(name);
        if (index < m_entries.size() && m_entries[index].first == name) {
            return static_cast<size_t>(m_entries[index].second);
        }
        return NullOption;
    }

    void insert(const AtomicString& name, size_t value)
    {
        size_t index = lowerBound(name);
        if (index == m_entries.size() || m_entries[index].first != name) {
            m_entries.insert(index, Entry(name, value));
        }
    }

private:
    size_t lowerBound(const AtomicString& name) const
    {
        const uintptr_t address = reinterpret_cast<uintptr_t>(name.string());
        size_t low = 0, high = m_entries.size();
        while (low < high) {
            size_t middle = low + (high - low) / 2;
            if (reinterpret_cast<uintptr_t>(m_entries[middle].first.string()) < address) {
                low = middle + 1;
            } else {
                high = middle;
            }
        }
        return low;
    }

    // Canonical names remain owned by AtomicStringMap, as in identifier arrays.
    Entries m_entries;
};
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
static_assert(sizeof(FunctionContextNameIndex::Entry) == 8, "Name lookup entries must retain compact keys and indexes");
#endif

struct InterpretedCodeBlockRareData : public gc {
    Optional<FunctionContextNameIndex*> m_identifierInfoMap;
    TightVector<Optional<ArrayObject*>, GCUtil::gc_malloc_allocator<Optional<ArrayObject*>>> m_taggedTemplateLiteralCache;
    Optional<AtomicStringTightVector*> m_classPrivateNames;
    // location of the parameter list of a method with a computed key (index is SIZE_MAX otherwise)
    ExtendedNodeLOC m_paramsStartLOC;
#ifdef ESCARGOT_DEBUGGER
    size_t m_debuggerLineStart;
#endif /* ESCARGOT_DEBUGGER */

    InterpretedCodeBlockRareData()
        : m_identifierInfoMap(nullptr)
        , m_classPrivateNames(nullptr)
        , m_paramsStartLOC(SIZE_MAX, SIZE_MAX, SIZE_MAX)
#ifdef ESCARGOT_DEBUGGER
        , m_debuggerLineStart(SIZE_MAX)
#endif /* ESCARGOT_DEBUGGER */
    {
    }

    InterpretedCodeBlockRareData(Optional<FunctionContextVarMap*> map, Optional<AtomicStringTightVector*> classPrivateNames)
        : m_identifierInfoMap(map ? new FunctionContextNameIndex(*map.value()) : nullptr)
        , m_classPrivateNames(classPrivateNames)
        , m_paramsStartLOC(SIZE_MAX, SIZE_MAX, SIZE_MAX)
#ifdef ESCARGOT_DEBUGGER
        , m_debuggerLineStart(SIZE_MAX)
#endif /* ESCARGOT_DEBUGGER */
    {
    }
};

// A function's children are fixed after parsing. Keep the count and child
// references in one GC allocation, without a separately allocated vector.
class InterpretedCodeBlockVector {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    using Storage = uint32_t;
#else
    using Storage = uintptr_t;
#endif
public:
    static InterpretedCodeBlockVector* create(size_t count);
    static size_t maximumSize() { return std::numeric_limits<Storage>::max() >> 1; }
    size_t size() const { return m_size >> 1; }
    const void* data() const { return slots(); }

    InterpretedCodeBlock* operator[](size_t index) const
    {
        ASSERT(index < size());
        const uintptr_t bits = slots()[index];
        ASSERT(bits && !(bits & 1));
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return reinterpret_cast<InterpretedCodeBlock*>((reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)) + bits);
#else
        return reinterpret_cast<InterpretedCodeBlock*>(bits);
#endif
    }
    void set(size_t index, InterpretedCodeBlock* child)
    {
        ASSERT(index < size());
        uintptr_t address = reinterpret_cast<uintptr_t>(child);
        ASSERT(address && !(address & 1));
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        ASSERT((address & ~uintptr_t(UINT32_MAX)) == (reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)));
#endif
        slots()[index] = static_cast<Storage>(address);
    }

    // Cache relocation indexes are not pointers. Tag them until the reader
    // resolves them, so even an intervening GC cannot trace an index as a child.
    void setSerializedIndex(size_t index, size_t childIndex)
    {
        ASSERT(index < size() && childIndex <= maximumSize());
        slots()[index] = (static_cast<Storage>(childIndex) << 1) | 1;
    }
    size_t serializedIndex(size_t index) const
    {
        ASSERT(index < size() && (slots()[index] & 1));
        return slots()[index] >> 1;
    }

private:
    explicit InterpretedCodeBlockVector(size_t count)
        : m_size((static_cast<Storage>(count) << 1) | 1)
    {
    }
    Storage* slots() { return reinterpret_cast<Storage*>(this + 1); }
    const Storage* slots() const { return reinterpret_cast<const Storage*>(this + 1); }
    Storage m_size;
};

class InterpretedCodeBlock : public CodeBlock {
    friend class CodeBlockScopeCache;
    friend class ScriptParser;
#if defined(ESCARGOT_V8_COMPAT)
    friend class V8Operations;
#endif
    friend int getValidValueInInterpretedCodeBlock(void* ptr, GC_mark_pair* arr);
    friend void initializeCustomAllocators();
#if defined(ENABLE_CODE_CACHE)
    friend class CodeCache;
    friend class CodeCacheWriter;
    friend class CodeCacheReader;
#endif

public:
    struct IndexedIdentifierInfo {
        bool m_isResultSaved : 1;
        bool m_isStackAllocated : 1;
        bool m_isMutable : 1;
        bool m_isUsing : 1;
        bool m_isGlobalLexicalVariable : 1;
        // the binding lives in the indexed heap storage of a FunctionEnvironmentRecordOnHeap
        bool m_isFunctionHeapStorage : 1;
        enum DeclarationType ENSURE_ENUM_UNSIGNED {
            VarDeclared,
            LexicallyDeclared,
        };

        DeclarationType m_type : 1;

        LexicalBlockIndex m_blockIndex : 16;

        size_t m_upperIndex;
        size_t m_index;

        IndexedIdentifierInfo()
            : m_isResultSaved(false)
            , m_isStackAllocated(false)
            , m_isMutable(false)
            , m_isUsing(false)
            , m_isGlobalLexicalVariable(false)
            , m_isFunctionHeapStorage(false)
            , m_type(VarDeclared)
            , m_blockIndex(LEXICAL_BLOCK_INDEX_MAX)
            , m_upperIndex(SIZE_MAX)
            , m_index(SIZE_MAX)
        {
        }
    };

    // These records are allocated atomically: AtomicStringMap owns their names.
    // Byte-aligned fields remove padding without narrowing indexes or assuming
    // that the target supports unaligned integer/pointer loads.
    class CompressibleIdentifierIndex {
    public:
        CompressibleIdentifierIndex()
        {
            *this = SIZE_MAX;
        }

        CompressibleIdentifierIndex& operator=(size_t index)
        {
            RELEASE_ASSERT(index == SIZE_MAX || index < UINT32_MAX);
            uint32_t value = index == SIZE_MAX ? UINT32_MAX : static_cast<uint32_t>(index);
            memcpy(m_index, &value, sizeof(value));
            return *this;
        }

        operator size_t() const
        {
            uint32_t value;
            memcpy(&value, m_index, sizeof(value));
            return value == UINT32_MAX ? SIZE_MAX : value;
        }

    private:
        unsigned char m_index[sizeof(uint32_t)];
    };

    COMPILE_ASSERT(sizeof(CompressibleIdentifierIndex) == sizeof(uint32_t), "");
    COMPILE_ASSERT(alignof(CompressibleIdentifierIndex) == 1, "");

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    class IdentifierName {
    public:
        IdentifierName()
        {
            *this = AtomicString();
        }

        IdentifierName& operator=(AtomicString name)
        {
            CompressibleAtomicString value(name);
            memcpy(m_name, &value, sizeof(value));
            return *this;
        }

        String* string() const
        {
            return get().string();
        }

        operator AtomicString() const
        {
            return get();
        }

        friend bool operator==(IdentifierName left, AtomicString right)
        {
            return left.get() == right;
        }

        friend bool operator==(IdentifierName left, CompressibleAtomicString right)
        {
            return left.get() == right;
        }

    private:
        CompressibleAtomicString get() const
        {
            CompressibleAtomicString value;
            memcpy(&value, m_name, sizeof(value));
            return value;
        }

        unsigned char m_name[sizeof(CompressibleAtomicString)];
    };
    COMPILE_ASSERT(sizeof(IdentifierName) == sizeof(uint32_t), "");
    COMPILE_ASSERT(alignof(IdentifierName) == 1, "");
    COMPILE_ASSERT(std::is_trivially_copyable<CompressibleAtomicString>::value, "");
#else
    using IdentifierName = CompressibleAtomicString;
#endif

    struct BlockIdentifierInfo {
        bool m_needToAllocateOnStack : 1;
        bool m_isMutable : 1;
        bool m_isUsing : 1;
        CompressibleIdentifierIndex m_indexForIndexedStorage;
        IdentifierName m_name;
    };

    typedef TightVector<BlockIdentifierInfo, GCUtil::gc_malloc_atomic_allocator<BlockIdentifierInfo>> BlockIdentifierInfoVector;

    class BlockInfo : public gc {
    public:
        BlockInfo(bool isGenericBlockInfo = false,
                  bool canAllocateEnvironmentOnStack = false,
                  bool shouldAllocateEnvironment = false,
                  bool fromCatchClauseNode = false,
                  LexicalBlockIndex parentBlockIndex = LEXICAL_BLOCK_INDEX_MAX,
                  LexicalBlockIndex blockIndex = LEXICAL_BLOCK_INDEX_MAX)
            : m_isGenericBlockInfo(isGenericBlockInfo)
            , m_isShared(false)
            , m_canAllocateEnvironmentOnStack(canAllocateEnvironmentOnStack)
            , m_shouldAllocateEnvironment(shouldAllocateEnvironment)
            , m_fromCatchClauseNode(fromCatchClauseNode)
            , m_parentBlockIndex(parentBlockIndex)
            , m_blockIndex(blockIndex)
        {
        }

        static size_t genericBlockInfoIndex(bool canAllocateEnvironmentOnStack, bool shouldAllocateEnvironment)
        {
            return (canAllocateEnvironmentOnStack ? 2 : 0) + (shouldAllocateEnvironment ? 1 : 0);
        }

        static BlockInfo* genericBlockInfo(bool canAllocateEnvironmentOnStack, bool shouldAllocateEnvironment)
        {
            static BlockInfo s_genericBlockInfo[4] = {
                BlockInfo(
                    true, false, false, false,
                    LEXICAL_BLOCK_INDEX_MAX, 0),
                BlockInfo(
                    true, false, true, false,
                    LEXICAL_BLOCK_INDEX_MAX, 0),
                BlockInfo(
                    true, true, false, false,
                    LEXICAL_BLOCK_INDEX_MAX, 0),
                BlockInfo(
                    true, true, true, false,
                    LEXICAL_BLOCK_INDEX_MAX, 0)
            };

            size_t idx = genericBlockInfoIndex(canAllocateEnvironmentOnStack, shouldAllocateEnvironment);
            return &s_genericBlockInfo[idx];
        }

        static BlockInfo** genericBlockInfoArray(bool canAllocateEnvironmentOnStack, bool shouldAllocateEnvironment)
        {
            static BlockInfo* s_genericBlockArray[4] = {
                genericBlockInfo(false, false),
                genericBlockInfo(false, true),
                genericBlockInfo(true, false),
                genericBlockInfo(true, true)
            };

            size_t idx = genericBlockInfoIndex(canAllocateEnvironmentOnStack, shouldAllocateEnvironment);
            return &s_genericBlockArray[idx];
        }

        static BlockInfo* create(bool canAllocateEnvironmentOnStack,
                                 bool shouldAllocateEnvironment,
                                 bool fromCatchClauseNode,
                                 LexicalBlockIndex parentBlockIndex,
                                 LexicalBlockIndex blockIndex,
                                 size_t identifierCount)
        {
            if (!fromCatchClauseNode && parentBlockIndex == LEXICAL_BLOCK_INDEX_MAX && blockIndex == 0 && identifierCount == 0) {
                return genericBlockInfo(canAllocateEnvironmentOnStack, shouldAllocateEnvironment);
            }
            return new BlockInfo(
                false, canAllocateEnvironmentOnStack, shouldAllocateEnvironment,
                fromCatchClauseNode, parentBlockIndex, blockIndex);
        }

        bool isGenericBlockInfo() const
        {
            return m_isGenericBlockInfo;
        }

        bool isShared() const { return m_isShared; }
        void markShared() { m_isShared = true; }
        BlockInfo* copyForWrite() const
        {
            ASSERT(!isGenericBlockInfo());
            auto* copy = new BlockInfo(false, m_canAllocateEnvironmentOnStack,
                                       m_shouldAllocateEnvironment, m_fromCatchClauseNode,
                                       m_parentBlockIndex, m_blockIndex);
            copy->m_identifiers = m_identifiers;
            return copy;
        }

        bool canAllocateEnvironmentOnStack() const
        {
            return m_canAllocateEnvironmentOnStack;
        }

        void setCanAllocateEnvironmentOnStack(bool b)
        {
            ASSERT(!isGenericBlockInfo());
            m_canAllocateEnvironmentOnStack = b;
        }

        bool shouldAllocateEnvironment() const
        {
            return m_shouldAllocateEnvironment;
        }

        void setShouldAllocateEnvironment(bool b)
        {
            ASSERT(!isGenericBlockInfo());
            m_shouldAllocateEnvironment = b;
        }

        bool fromCatchClauseNode() const
        {
            return m_fromCatchClauseNode;
        }

        LexicalBlockIndex parentBlockIndex() const
        {
            return m_parentBlockIndex;
        }

        void setParentBlockIndex(LexicalBlockIndex b)
        {
            ASSERT(!isGenericBlockInfo());
            m_parentBlockIndex = b;
        }

        LexicalBlockIndex blockIndex() const
        {
            return m_blockIndex;
        }

        void setBlockIndex(LexicalBlockIndex b)
        {
            ASSERT(!isGenericBlockInfo());
            m_blockIndex = b;
        }

        BlockIdentifierInfoVector& identifiers()
        {
            return m_identifiers;
        }

        const BlockIdentifierInfoVector& identifiers() const
        {
            return m_identifiers;
        }

    private:
        void* operator new(size_t size);
        void* operator new[](size_t size) = delete;

        bool m_isGenericBlockInfo : 1;
        bool m_isShared : 1;
        bool m_canAllocateEnvironmentOnStack : 1;
        bool m_shouldAllocateEnvironment : 1;
        bool m_fromCatchClauseNode : 1;
        LexicalBlockIndex m_parentBlockIndex;
        LexicalBlockIndex m_blockIndex;
        BlockIdentifierInfoVector m_identifiers;
    };

    // Four tagged values select the immutable generic block arrays. Other
    // values point to a GC allocation whose header holds the element count.
    // This keeps a native static address and a count out of every CodeBlock.
    class BlockInfoStorage {
        using Storage = CompressibleHeapPointer<BlockInfo>::StorageType;

    public:
        BlockInfoStorage()
            : m_bits(0)
        {
        }
        BlockInfoStorage(const BlockInfoStorage&) = delete;
        BlockInfoStorage& operator=(const BlockInfoStorage&) = delete;

        void setGeneric(bool canAllocateEnvironmentOnStack, bool shouldAllocateEnvironment)
        {
            m_bits = (BlockInfo::genericBlockInfoIndex(canAllocateEnvironmentOnStack, shouldAllocateEnvironment) << 1) | 1;
        }

        Optional<BlockInfo**> allocate(size_t count);

        Optional<size_t*> allocatedBuffer() const
        {
            if (!m_bits || (m_bits & 1)) {
                return nullptr;
            }
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            return reinterpret_cast<size_t*>((reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)) + m_bits);
#else
            return reinterpret_cast<size_t*>(m_bits);
#endif
        }

        Optional<BlockInfo**> data() const
        {
            if (m_bits & 1) {
                size_t index = m_bits >> 1;
                ASSERT(index < 4);
                return BlockInfo::genericBlockInfoArray(index & 2, index & 1);
            }
            auto buffer = allocatedBuffer();
            return buffer ? reinterpret_cast<BlockInfo**>(buffer.value() + 1) : Optional<BlockInfo**>(nullptr);
        }

        size_t size() const
        {
            if (m_bits & 1) {
                return 1;
            }
            auto buffer = allocatedBuffer();
            return buffer ? *buffer.value() >> 1 : 0;
        }

    private:
        Storage m_bits;
    };

    struct IdentifierInfo {
        bool m_needToAllocateOnStack : 1;
        bool m_isMutable : 1;
        bool m_isParameterName : 1;
        bool m_isExplicitlyDeclaredOrParameterName : 1;
        bool m_isVarDeclaration : 1;
        CompressibleIdentifierIndex m_indexForIndexedStorage;
        IdentifierName m_name;
    };

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    COMPILE_ASSERT(sizeof(BlockIdentifierInfo) == 9, "");
    COMPILE_ASSERT(sizeof(IdentifierInfo) == 9, "");
#endif

protected:
    struct Metadata {
        explicit Metadata(Context* context);
        size_t hash() const;
        bool equals(const Metadata& other) const;
        uint64_t flags() const;
        void* operator new(size_t size) { return GC_MALLOC_ATOMIC(size); }
#ifndef ESCARGOT_DEBUGGER
        uint16_t m_parameterUsed : 16; // 0xFFFF means all parameters are used or parameter is more than 16
#endif

        uint16_t m_functionLength : 16;
        uint16_t m_parameterCount : 16; // number of parameter elements

        uint16_t m_identifierOnStackCount : 16; // this member variable only count `var`
        uint16_t m_identifierOnHeapCount : 16; // this member variable only count `var`
        uint16_t m_lexicalBlockStackAllocatedIdentifierMaximumDepth : 16; // this member variable only count `let`

        LexicalBlockIndex m_functionBodyBlockIndex : 16;
        LexicalBlockIndex m_lexicalBlockIndexFunctionLocatedIn : 16;

        bool m_isFunctionNameUsedBySelf : 1;
        bool m_isFunctionNameSaveOnHeap : 1;
        bool m_isFunctionNameExplicitlyDeclared : 1;
        bool m_canUseIndexedVariableStorage : 1;
        bool m_canAllocateVariablesOnStack : 1;
        bool m_canAllocateEnvironmentOnStack : 1;
        bool m_hasDescendantUsesNonIndexedVariableStorage : 1;
        bool m_hasEval : 1;
        bool m_hasEvalInParameter : 1;
        bool m_hasWith : 1;
        bool m_isStrict : 1;
        bool m_inWith : 1;
        bool m_isEvalCode : 1;
        bool m_isEvalCodeInFunction : 1;
        bool m_isEvalCodeInParameterScope : 1;
        bool m_usesArgumentsObject : 1;
        bool m_isFunctionExpression : 1;
        bool m_isFunctionDeclaration : 1;
        bool m_copiesAnnexBFunctionBinding : 1;
        bool m_isArrowFunctionExpression : 1;
        // one expression only arrow function only contains one expression in body(no param, no placeholder, no brace)
        bool m_isOneExpressionOnlyVirtualArrowFunctionExpression : 1;
        // one function body only arrow function only contains one code block(no param, no placeholder, starts with brace)
        bool m_isFunctionBodyOnlyVirtualArrowFunctionExpression : 1;
        bool m_isClassConstructor : 1;
        bool m_isDerivedClassConstructor : 1;
        // The synthesized `constructor(...args) { super(...args); }` forwards the
        // incoming argument List directly. It must not observe Array iteration.
        bool m_isImplicitDerivedClassConstructor : 1;
        bool m_isObjectMethod : 1;
        bool m_isClassMethod : 1;
        bool m_isClassStaticMethod : 1;
        bool m_isGenerator : 1;
        bool m_isAsync : 1;
        bool m_needsVirtualIDOperation : 1;
        bool m_hasArrowParameterPlaceHolder : 1;
        bool m_hasParameterOtherThanIdentifier : 1;
        bool m_allowSuperCall : 1;
        bool m_allowSuperProperty : 1;
        bool m_allowArguments : 1;
        bool m_hasExplicitArgumentsDeclaration : 1;
        // represent if its source code is created dynamically by createDynamicFunctionScript
        bool m_hasDynamicSourceCode : 1;
#if defined(ENABLE_TCO)
        bool m_isTailRecursionDisabled : 1;
#endif
#ifdef ESCARGOT_DEBUGGER
        // mark that this InterpretedCodeBlock should generate debugging bytecode (breakpoint)
        bool m_markDebugging : 1;
#endif
    };

    const Metadata& metadata() const { return *m_metadata.value(); }
    Metadata& mutableMetadata();

public:
    // The parser disables GC while this temporary canonicalization table is
    // active. It owns no metadata after parsing completes.
    class MetadataSharingScope {
    public:
        MetadataSharingScope();
        ~MetadataSharingScope();
        MetadataSharingScope(const MetadataSharingScope&) = delete;
        MetadataSharingScope& operator=(const MetadataSharingScope&) = delete;

    private:
        friend class InterpretedCodeBlock;
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        static MAY_THREAD_LOCAL Optional<Impl*> s_current;
    };
    void shareMetadata();

    typedef CompressibleHeapTightVector<IdentifierInfo, GCUtil::gc_malloc_atomic_allocator<IdentifierInfo>, true> IdentifierInfoVector;
    typedef CompressibleHeapTightVector<CompressibleAtomicString, GCUtil::gc_malloc_atomic_allocator<CompressibleAtomicString>, true> ParameterNameVector;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    uint16_t functionLength() const
    {
        return metadata().m_functionLength;
    }

    AtomicString functionName() const
    {
        return m_functionName;
    }

    void setFunctionName(AtomicString name)
    {
        // set function name is allowed only for dynamically created function except class constructor
        ASSERT(metadata().m_hasDynamicSourceCode && !metadata().m_isClassConstructor);
        m_functionName = name;
    }

    bool hasRareData() const { return m_kind == Kind::InterpretedWithRareData; }
    InterpretedCodeBlockRareData* rareData() const;
    TightVector<Optional<ArrayObject*>, GCUtil::gc_malloc_allocator<Optional<ArrayObject*>>>& taggedTemplateLiteralCache();
    Optional<FunctionContextNameIndex*> identifierInfoMap();
    Optional<AtomicStringTightVector*> classPrivateNames();

    bool isKindOfFunction() const
    {
        return metadata().m_isFunctionDeclaration || metadata().m_isFunctionExpression || metadata().m_isArrowFunctionExpression || metadata().m_isClassConstructor || metadata().m_isObjectMethod || metadata().m_isClassMethod || metadata().m_isClassStaticMethod;
    }

    Script* script()
    {
        return m_script;
    }

    Context* context() const;

    // function source including parameters
    SourceRange src() const;

    ByteCodeBlock* byteCodeBlock()
    {
        return m_byteCodeBlock.get().unwrap();
    }

    ALWAYS_INLINE Optional<ByteCodeBlock*> byteCodeBlockWithBase(uintptr_t base) const
    {
        return m_byteCodeBlock.getWithBase(base);
    }

    void discardByteCode();

    uint32_t pruningCount() const
    {
        return m_pruningCount;
    }

    void incrementPruningCount()
    {
        m_pruningCount++;
    }

    InterpretedCodeBlock* parent()
    {
        return m_hasParentScope ? static_cast<InterpretedCodeBlock*>(m_parentOrContext.value()) : nullptr;
    }

    bool hasChildren() const
    {
        if (!!m_children) {
            ASSERT(m_children->size() > 0);
            return true;
        }
        return false;
    }

    InterpretedCodeBlockVector& children() const
    {
        ASSERT(!!m_children);
        return *m_children.value();
    }

    void setParent(Optional<InterpretedCodeBlock*> parentCodeBlock);

    void setChildren(InterpretedCodeBlockVector* codeBlockVector)
    {
        ASSERT(!m_children);
        m_children = codeBlockVector;
    }

    InterpretedCodeBlock* childBlockAt(size_t idx)
    {
        ASSERT(!!m_children && idx < m_children->size());
        return (*m_children.value())[idx];
    }

    void shareScopeLists();
    void packFunctionBodies();
    bool hasPackedBody() const { return m_bodyStorage & 1; }

    const ParameterNameVector& parameterNames() const
    {
        // return all parameter names vector including targets of patterns and rest element
        return body().m_parameterNames;
    }

#ifndef ESCARGOT_DEBUGGER
    uint16_t parameterUsed() const
    {
        return metadata().m_parameterUsed;
    }
#endif

    const IdentifierInfoVector& identifierInfos() const
    {
        return body().m_identifierInfos;
    }

    BlockInfo** blockInfos() const
    {
        return body().m_blockInfos.data().unwrap();
    }

    size_t blockInfosLength() const
    {
        return body().m_blockInfos.size();
    }

    ExtendedNodeLOC functionStart() const;

#if !(defined NDEBUG) || defined ESCARGOT_DEBUGGER
    ExtendedNodeLOC bodyEndLOC()
    {
        return m_bodyEndLOC;
    }
#endif

    size_t parameterNamesCount() const
    {
        // return the number of all parameter names including targets of patterns and rest element
        return body().m_parameterNames.size();
    }

    size_t parameterCount() const
    {
        // return the number of parameter elements
        return metadata().m_parameterCount;
    }

    size_t identifierOnStackCount() const // var
    {
        return metadata().m_identifierOnStackCount;
    }

    size_t identifierOnHeapCount() const // var
    {
        return metadata().m_identifierOnHeapCount;
    }

    size_t lexicalBlockStackAllocatedIdentifierMaximumDepth() const // let
    {
        return metadata().m_lexicalBlockStackAllocatedIdentifierMaximumDepth;
    }

    LexicalBlockIndex functionBodyBlockIndex() const
    {
        return metadata().m_functionBodyBlockIndex;
    }

    LexicalBlockIndex lexicalBlockIndexFunctionLocatedIn() const
    {
        return metadata().m_lexicalBlockIndexFunctionLocatedIn;
    }

    /*
    - variable access rule -
    type                                         | canUseIndexedVariableStorage  | canAllocateVariablesOnStack | canAllocateEnvironmentOnStack                      | when access variable
    normal codes                                 | true                          | true                        | true when there is no captured variable by closure | use variable information on CodeBlock. if there is no variable information self or ancestor, use {Load, Store}GlobalVariable bytecode
    codes has eval, with...                      | false                         | false                       | false                                              | every variable should use {Load, Store}ByName bytecode
    ancestors of !canUseIndexedVariableStorage   | true                          | false                       | false                                              | same as normal code
    descendants of !canUseIndexedVariableStorage | true                          | true                        | true when there is no captured variable by closure | use variable information on CodeBlock. if there is no variable information self or ancestor, use {Load, Store}ByName bytecode
                           -                     |  -                            |  -                          | && every usingnames resolved on compile time       |     -
    isEvalCode                                   | false                         | false                       | false                                              | every variable should use {Load, Store}ByName bytecode
    */

    void setHasEval()
    {
        mutableMetadata().m_hasEval = true;
        mutableMetadata().m_canUseIndexedVariableStorage = false;
    }

    void setAsClassConstructor()
    {
        mutableMetadata().m_isClassConstructor = true;
    }

    void setAsDerivedClassConstructor()
    {
        mutableMetadata().m_isDerivedClassConstructor = true;
    }

    void setAsImplicitDerivedClassConstructor()
    {
        mutableMetadata().m_isImplicitDerivedClassConstructor = true;
    }

    void setNeedsVirtualIDOperation()
    {
        ASSERT(isInterpretedCodeBlock());
        mutableMetadata().m_needsVirtualIDOperation = true;
    }

    bool shouldHaveMappedArguments() const
    {
        return !hasParameterOtherThanIdentifier() && !isStrict();
    }

    bool inWith()
    {
        return metadata().m_inWith;
    }

    bool hasEval() const
    {
        return metadata().m_hasEval;
    }

    bool hasEvalInParameter() const
    {
        return metadata().m_hasEvalInParameter;
    }

    bool hasWith() const
    {
        return metadata().m_hasWith;
    }

    bool isStrict() const
    {
        return metadata().m_isStrict;
    }

    bool canUseIndexedVariableStorage() const
    {
        return metadata().m_canUseIndexedVariableStorage;
    }

    bool canAllocateVariablesOnStack() const
    {
        return metadata().m_canAllocateVariablesOnStack;
    }

    bool canAllocateEnvironmentOnStack() const
    {
        return metadata().m_canAllocateEnvironmentOnStack;
    }

    bool isFunctionDeclaration() const
    {
        return metadata().m_isFunctionDeclaration;
    }

    bool copiesAnnexBFunctionBinding() const
    {
        return metadata().m_copiesAnnexBFunctionBinding;
    }

    bool isFunctionExpression() const
    {
        return metadata().m_isFunctionExpression;
    }

    bool isArrowFunctionExpression() const
    {
        return metadata().m_isArrowFunctionExpression;
    }

    bool isOneExpressionOnlyVirtualArrowFunctionExpression() const
    {
        return metadata().m_isOneExpressionOnlyVirtualArrowFunctionExpression;
    }

    bool needsClassFieldKey() const
    {
        // Only the class binding has a parameter name. Named evaluation uses
        // one additional, unnamed parameter for the evaluated property key.
        return isOneExpressionOnlyVirtualArrowFunctionExpression() && parameterCount() > parameterNamesCount();
    }

    bool isPrivateClassContext() const
    {
        return isClassMethod() || isClassStaticMethod() || isClassConstructor()
            || isOneExpressionOnlyVirtualArrowFunctionExpression() || isFunctionBodyOnlyVirtualArrowFunctionExpression();
    }

    bool isFunctionBodyOnlyVirtualArrowFunctionExpression() const
    {
        return metadata().m_isFunctionBodyOnlyVirtualArrowFunctionExpression;
    }

    bool isClassConstructor() const
    {
        return metadata().m_isClassConstructor;
    }

    bool isDerivedClassConstructor() const
    {
        return metadata().m_isDerivedClassConstructor;
    }

    bool isImplicitDerivedClassConstructor() const
    {
        return metadata().m_isImplicitDerivedClassConstructor;
    }

    bool isObjectMethod() const
    {
        return metadata().m_isObjectMethod;
    }

    bool isClassMethod() const
    {
        return metadata().m_isClassMethod;
    }

    bool isClassStaticMethod() const
    {
        return metadata().m_isClassStaticMethod;
    }

    bool isGenerator() const
    {
        return metadata().m_isGenerator;
    }

    bool isAsync() const
    {
        return metadata().m_isAsync;
    }

    bool isAsyncOrGenerator() const
    {
        return metadata().m_isGenerator || metadata().m_isAsync;
    }

    // for TCO
    bool isTailCallTarget(size_t argc) const
    {
        // global scope cannot create a return statement, neither tail call
        ASSERT(!isGlobalScope());

        if (argc > TCO_ARGUMENT_COUNT_LIMIT) {
            return false;
        }

        // skip arrow functions because arrow functions are rarely invoked in tail call
        return metadata().m_canAllocateVariablesOnStack && !metadata().m_isArrowFunctionExpression && !metadata().m_isClassConstructor && !metadata().m_isDerivedClassConstructor && !metadata().m_isClassMethod && !metadata().m_isClassStaticMethod && !metadata().m_isGenerator && !metadata().m_isAsync && !metadata().m_usesArgumentsObject;
    }

    bool usesArgumentsObject() const
    {
        return metadata().m_usesArgumentsObject;
    }

    bool hasArrowParameterPlaceHolder() const
    {
        return metadata().m_hasArrowParameterPlaceHolder;
    }

    bool hasParameterOtherThanIdentifier() const
    {
        return metadata().m_hasParameterOtherThanIdentifier;
    }

    bool allowSuperCall() const
    {
        return metadata().m_allowSuperCall;
    }

    bool allowSuperProperty() const
    {
        return metadata().m_allowSuperProperty;
    }

    bool allowArguments() const
    {
        return metadata().m_allowArguments;
    }

    bool hasExplicitArgumentsDeclaration() const
    {
        return metadata().m_hasExplicitArgumentsDeclaration;
    }

    bool hasDynamicSourceCode() const
    {
        return metadata().m_hasDynamicSourceCode;
    }

    void setDynamicSourceCode()
    {
        mutableMetadata().m_hasDynamicSourceCode = true;
    }

#if defined(ENABLE_TCO)
    bool isTailRecursionDisabled() const
    {
        return metadata().m_isTailRecursionDisabled;
    }

    void disableTailRecursion()
    {
        mutableMetadata().m_isTailRecursionDisabled = true;
    }
#endif

#ifdef ESCARGOT_DEBUGGER
    bool markDebugging() const
    {
        return metadata().m_markDebugging;
    }
#endif

    bool isFunctionNameUsedBySelf() const
    {
        return metadata().m_isFunctionNameUsedBySelf;
    }

    bool isFunctionNameSaveOnHeap() const
    {
        return metadata().m_isFunctionNameSaveOnHeap;
    }

    bool isFunctionNameExplicitlyDeclared() const
    {
        return metadata().m_isFunctionNameExplicitlyDeclared;
    }

    bool isEvalCode() const
    {
        return metadata().m_isEvalCode;
    }

    bool isEvalCodeInFunction() const
    {
        return metadata().m_isEvalCodeInFunction;
    }

    bool isEvalCodeInParameterScope() const
    {
        return metadata().m_isEvalCodeInParameterScope;
    }

    void setIsEvalCodeInParameterScope(bool isEvalCodeInParameterScope)
    {
        mutableMetadata().m_isEvalCodeInParameterScope = isEvalCodeInParameterScope;
    }

    // whether the code is in the parameters of an enclosing function, or in a function or eval located there
    bool isInParameterScope()
    {
        for (InterpretedCodeBlock* codeBlock = this; codeBlock->parent(); codeBlock = codeBlock->parent()) {
            if (codeBlock->isEvalCode() ? codeBlock->isEvalCodeInParameterScope() : codeBlock->lexicalBlockIndexFunctionLocatedIn() < codeBlock->parent()->functionBodyBlockIndex()) {
                return true;
            }
        }
        return false;
    }

    bool needsVirtualIDOperation()
    {
        return metadata().m_needsVirtualIDOperation;
    }

    // You can use this function on ScriptParser only
    void computeVariables();
    // You can use this function on ScriptParser only
    void captureArguments(bool needToAllocateOnStack);

    // You can use this function on ScriptParser only
    /* capture ok, block vector index(if not block variable, returns SIZE_MAX) */
    std::pair<bool, size_t> tryCaptureIdentifiersFromChildCodeBlock(LexicalBlockIndex blockIndex, AtomicString name);

    BlockInfo* blockInfo(LexicalBlockIndex blockIndex)
    {
        for (size_t i = 0; i < blockInfosLength(); i++) {
            if (blockInfos()[i]->blockIndex() == blockIndex) {
                return blockInfos()[i];
            }
        }
        ASSERT_NOT_REACHED();
        return nullptr;
    }

    size_t totalStackAllocatedVariableSize() const
    {
        return identifierOnStackCount() + lexicalBlockStackAllocatedIdentifierMaximumDepth();
    }


    bool needsToLoadThisBindingFromEnvironment();

    bool isGlobalCodeBlock() const
    {
        return !m_hasParentScope;
    }

    bool isGlobalScope() const
    {
        // For eval code which is not called inside a function
        // it is handled in the global scope
        return metadata().m_isEvalCode ? !metadata().m_isEvalCodeInFunction : isGlobalCodeBlock();
    }

    bool hasAncestorUsesNonIndexedVariableStorage()
    {
        Optional<InterpretedCodeBlock*> ptr = parent();

        while (ptr) {
            if (!ptr->canUseIndexedVariableStorage()) {
                return true;
            }
            ptr = ptr->parent();
        }

        return false;
    }

    IndexedIdentifierInfo indexedIdentifierInfo(const AtomicString& name, ByteCodeGenerateContext* context, bool skipLexicalBindings = false);

    size_t findVarName(const AtomicString& name);

    bool hasName(LexicalBlockIndex blockIndex, const AtomicString& name)
    {
        if (std::get<0>(findNameWithinBlock(blockIndex, name))) {
            return true;
        }

        if (blockIndex < metadata().m_functionBodyBlockIndex) {
            return isParameterName(name);
        }

        return findVarName(name) != SIZE_MAX;
    }

    // Like hasName(), but ignores the implicit bookkeeping slot that
    // captureArguments() unconditionally registers for "arguments" the moment
    // usesArgumentsObject() is set (that slot has m_isExplicitlyDeclaredOrParameterName
    // == false; it isn't a real declaration, just where the materialized ArgumentsObject
    // gets stored). A plain hasName() check for "arguments" is therefore true for every
    // ordinary use of the arguments object -- exactly the case callers of this function
    // need to distinguish from genuine shadowing (a parameter/var/let/const literally
    // named `arguments`) -- so LoadArgumentsElement's bytecode-gen fast-path guards use
    // this instead. (Defined out-of-line in CodeBlock.cpp: Context is only forward-declared
    // here.)
    bool hasExplicitArgumentsBinding(LexicalBlockIndex blockIndex);

    bool isParameterName(const AtomicString& name) const
    {
        for (size_t i = 0; i < parameterNamesCount(); i++) {
            if (parameterNames()[i] == name) {
                return true;
            }
        }
        return false;
    }

    // whether code in the parameter scope sees the variable of this name; it does not see the variables of the body
    bool isVarNameVisibleFromParameterScope(const AtomicString& name);

    void markHeapAllocatedEnvironmentFromHere(LexicalBlockIndex blockIndex = 0, InterpretedCodeBlock* to = nullptr);

    void setConstructedObjectPropertyCount(size_t s)
    {
        // overflow is ok.
        m_constructedObjectPropertyCount = s;
    }

    size_t constructedObjectPropertyCount() const
    {
        return m_constructedObjectPropertyCount;
    }

#ifndef NDEBUG
    ASTScopeContext* scopeContext()
    {
        ASSERT(!!m_scopeContext);
        return m_scopeContext;
    }
#endif

protected:
    CompressibleHeapPointer<Script> m_script;
    CompressibleHeapPointer<ByteCodeBlock> m_byteCodeBlock;
    // Always owns a parent CodeBlock or, for the root, its Context. Context
    // ownership follows the immutable scope tree even when a Script is rerun.
    CompressibleHeapPointer<void> m_parentOrContext;
    CompressibleHeapPointer<InterpretedCodeBlockVector> m_children;
    CompressibleHeapPointer<Metadata> m_metadata;

    // Compressed builds cap flat strings below 2^30 code units and raw UTF-8
    // sources at INT32_MAX bytes. Relative offsets, lines and columns therefore
    // fit in 32 bits. Script keeps any external origin-line offset separately.
    // Preserve SIZE_MAX for an uninitialized location without widening storage.
    class SourcePosition {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        using Storage = uint32_t;
#else
        using Storage = size_t;
#endif
    public:
        SourcePosition(size_t value)
        {
            *this = value;
        }

        static bool isRepresentable(size_t value)
        {
            return value == SIZE_MAX || value < std::numeric_limits<Storage>::max();
        }

        SourcePosition& operator=(size_t value)
        {
            RELEASE_ASSERT(isRepresentable(value));
            m_value = value == SIZE_MAX ? std::numeric_limits<Storage>::max() : static_cast<Storage>(value);
            return *this;
        }

        operator size_t() const
        {
            return m_value == std::numeric_limits<Storage>::max() ? SIZE_MAX : m_value;
        }

    private:
        Storage m_value;
    };

    struct Body : public gc {
        Body()
            : m_sourceStart(0)
            , m_sourceEnd(0)
            , m_functionStartLine(SIZE_MAX)
            , m_functionStartColumn(SIZE_MAX)
        {
        }
        void* operator new(size_t size);
        static int getPointers(void* pointer, GC_mark_pair* pairs);
        SourcePosition m_sourceStart;
        SourcePosition m_sourceEnd;
        SourcePosition m_functionStartLine;
        SourcePosition m_functionStartColumn;
        ParameterNameVector m_parameterNames;
        IdentifierInfoVector m_identifierInfos;
        BlockInfoStorage m_blockInfos;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        // Fits in the same 32-byte allocation as the seven compressed fields.
        // Zero indicates that this body has no reusable serialized form.
        uint32_t m_packedStorage{ 0 };
#endif
    };

    // Even values identify a materialized GC Body. Odd values encode an
    // offset into the immutable byte stream owned by this block's Script.
    mutable CompressibleHeapPointer<Body>::StorageType m_bodyStorage;
    Optional<Body*> materializedBody() const;
    Body& body() const;
    Body& mutableBody()
    {
        auto& data = body();
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        // A later capture can change how a binding is stored. The original
        // stream no longer describes this scope once it has been modified.
        data.m_packedStorage = 0;
#endif
        return data;
    }
    void setBody(Body* body) const;
    struct SourcePositions {
        size_t start, end, line, column;
    };
    SourcePositions sourcePositions() const;
    static constexpr size_t maxBlockInfosLength = ((1 << 24) - 1);
    CompressibleAtomicString m_functionName;

#if !(defined NDEBUG) || defined ESCARGOT_DEBUGGER
    ExtendedNodeLOC m_bodyEndLOC;
#endif

#ifndef NDEBUG
    ASTScopeContext* m_scopeContext;
#endif

    // init global CodeBlock
    InterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction);
    // init function CodeBlock
    InterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, InterpretedCodeBlock* parentBlock, bool isEvalCode, bool isEvalCodeInFunction);
    // empty CodeBlock (for CodeCache loading)
    InterpretedCodeBlock(Context* ctx, Script* script);

    static InterpretedCodeBlock* createInterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction);
    static InterpretedCodeBlock* createInterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, InterpretedCodeBlock* parentBlock, bool isEvalCode, bool isEvalCodeInFunction);
    static InterpretedCodeBlock* createInterpretedCodeBlock(Context* ctx, Script* script, bool needRareData = false);

    void recordGlobalParsingInfo(ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction);
    void recordFunctionParsingInfo(ASTScopeContext* scopeCtxm, bool isEvalCode, bool isEvalCodeInFunction);

    bool needsParameterEnvironment(LexicalBlockIndex blockIndex) const
    {
        return (metadata().m_hasEvalInParameter && isArrowFunctionExpression() && blockIndex == 0)
            || (hasEval() && functionBodyBlockIndex() && blockIndex == functionBodyBlockIndex());
    }

    void computeBlockVariables(LexicalBlockIndex currentBlockIndex, size_t currentStackAllocatedVariableIndex, size_t& maxStackAllocatedVariableDepth);
    BlockInfo* mutableBlockInfo(size_t index);
    void initBlockScopeInformation(ASTScopeContext* scopeCtx);

    // You can use this function on ScriptParser only
    std::tuple<bool, size_t, size_t> findNameWithinBlock(LexicalBlockIndex blockIndex, AtomicString name)
    {
        BlockInfo* b = nullptr;
        size_t blockVectorIndex = SIZE_MAX;
        size_t blockInfoSize = blockInfosLength();
        for (size_t i = 0; i < blockInfoSize; i++) {
            if (blockInfos()[i]->blockIndex() == blockIndex) {
                b = blockInfos()[i];
                blockVectorIndex = i;
                break;
            }
        }

        ASSERT(b != nullptr);
        while (true) {
            auto& v = b->identifiers();
            size_t idSize = v.size();
            for (size_t i = 0; i < idSize; i++) {
                if (v[i].m_name == name) {
                    return std::make_tuple(true, blockVectorIndex, i);
                }
            }

            if (b->parentBlockIndex() == LEXICAL_BLOCK_INDEX_MAX) {
                break;
            }

#ifndef NDEBUG
            bool finded = false;
#endif
            for (size_t i = 0; i < blockInfoSize; i++) {
                if (blockInfos()[i]->blockIndex() == b->parentBlockIndex()) {
                    b = blockInfos()[i];
                    blockVectorIndex = i;
#ifndef NDEBUG
                    finded = true;
#endif
                    break;
                }
            }
            ASSERT(finded);
        }

        return std::make_tuple(false, SIZE_MAX, SIZE_MAX);
    }
};

class InterpretedCodeBlockWithRareData : public InterpretedCodeBlock {
    friend class InterpretedCodeBlock;
    friend int getValidValueInInterpretedCodeBlockWithRareData(void* ptr, GC_mark_pair* arr);
    friend void initializeCustomAllocators();

public:
    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    InterpretedCodeBlockRareData* rareData() const
    {
        ASSERT(!!m_rareData);
        return m_rareData.value();
    }

private:
    InterpretedCodeBlockWithRareData(Context* ctx, Script* script, ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction);

    InterpretedCodeBlockWithRareData(Context* ctx, Script* script, ASTScopeContext* scopeCtx, InterpretedCodeBlock* parentBlock, bool isEvalCode, bool isEvalCodeInFunction);

    InterpretedCodeBlockWithRareData(Context* ctx, Script* script)
        : InterpretedCodeBlock(ctx, script)
        , m_rareData(new InterpretedCodeBlockRareData())
    {
        m_kind = Kind::InterpretedWithRareData;
    }

    CompressibleHeapPointer<InterpretedCodeBlockRareData> m_rareData;
};

inline uint16_t CodeBlock::functionLength() const
{
    return isNativeCodeBlock() ? static_cast<const NativeCodeBlock*>(this)->functionLength()
                               : static_cast<const InterpretedCodeBlock*>(this)->functionLength();
}

inline Context* CodeBlock::context() const
{
    return isNativeCodeBlock() ? static_cast<const NativeCodeBlock*>(this)->context()
                               : static_cast<const InterpretedCodeBlock*>(this)->context();
}

inline AtomicString CodeBlock::functionName() const
{
    return isNativeCodeBlock() ? static_cast<const NativeCodeBlock*>(this)->functionName()
                               : static_cast<const InterpretedCodeBlock*>(this)->functionName();
}

inline void CodeBlock::setFunctionName(AtomicString name)
{
    if (isNativeCodeBlock()) {
        static_cast<NativeCodeBlock*>(this)->setFunctionName(name);
    } else {
        static_cast<InterpretedCodeBlock*>(this)->setFunctionName(name);
    }
}

inline InterpretedCodeBlockRareData* InterpretedCodeBlock::rareData() const
{
    ASSERT(hasRareData());
    return static_cast<const InterpretedCodeBlockWithRareData*>(this)->rareData();
}

inline TightVector<Optional<ArrayObject*>, GCUtil::gc_malloc_allocator<Optional<ArrayObject*>>>& InterpretedCodeBlock::taggedTemplateLiteralCache()
{
    return rareData()->m_taggedTemplateLiteralCache;
}

inline Optional<FunctionContextNameIndex*> InterpretedCodeBlock::identifierInfoMap()
{
    return hasRareData() ? rareData()->m_identifierInfoMap : Optional<FunctionContextNameIndex*>(nullptr);
}

inline Optional<AtomicStringTightVector*> InterpretedCodeBlock::classPrivateNames()
{
    return hasRareData() ? rareData()->m_classPrivateNames : Optional<AtomicStringTightVector*>(nullptr);
}

static_assert(!std::is_polymorphic<CodeBlock>::value && !std::is_polymorphic<InterpretedCodeBlock>::value,
              "Code-block dispatch must not add a vtable pointer");
#if defined(ESCARGOT_USE_32BIT_IN_64BIT) && defined(NDEBUG) && !defined(ESCARGOT_DEBUGGER)
static_assert(sizeof(InterpretedCodeBlock) == 32, "Code-block metadata must retain its compact layout");
static_assert(sizeof(InterpretedCodeBlockWithRareData) == 36, "Rare-data code blocks add one compressed reference");
static_assert(sizeof(NativeCodeBlock) == 24, "Native code blocks must retain their compact layout");
#endif
} // namespace Escargot

#endif
