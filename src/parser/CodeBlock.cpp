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
#include "CodeBlock.h"
#include "parser/Script.h"
#include "parser/ASTAllocator.h"
#include "parser/ast/ASTContext.h"
#include "parser/esprima_cpp/esprima.h"
#include "interpreter/ByteCode.h"
#include "runtime/Context.h"
#include "runtime/VMInstance.h"
#include "runtime/CompressibleString.h"

namespace Escargot {

InterpretedCodeBlock::Metadata::Metadata(Context* context)
{
#ifndef ESCARGOT_DEBUGGER
    m_parameterUsed = 0xFFFF;
#endif
    m_functionLength = 0;
    m_parameterCount = 0;
    m_identifierOnStackCount = 0;
    m_identifierOnHeapCount = 0;
    m_lexicalBlockStackAllocatedIdentifierMaximumDepth = 0;
    m_functionBodyBlockIndex = 0;
    m_lexicalBlockIndexFunctionLocatedIn = 0;
    m_isFunctionNameUsedBySelf = false;
    m_isFunctionNameSaveOnHeap = false;
    m_isFunctionNameExplicitlyDeclared = false;
    m_canUseIndexedVariableStorage = false;
    m_canAllocateVariablesOnStack = false;
    m_canAllocateEnvironmentOnStack = false;
    m_hasDescendantUsesNonIndexedVariableStorage = false;
    m_hasEval = false;
    m_hasEvalInParameter = false;
    m_hasWith = false;
    m_isStrict = false;
    m_inWith = false;
    m_isEvalCode = false;
    m_isEvalCodeInFunction = false;
    m_usesArgumentsObject = false;
    m_isFunctionExpression = false;
    m_isFunctionDeclaration = false;
    m_isArrowFunctionExpression = false;
    m_isOneExpressionOnlyVirtualArrowFunctionExpression = false;
    m_isFunctionBodyOnlyVirtualArrowFunctionExpression = false;
    m_isClassConstructor = false;
    m_isDerivedClassConstructor = false;
    m_isImplicitDerivedClassConstructor = false;
    m_isObjectMethod = false;
    m_isClassMethod = false;
    m_isClassStaticMethod = false;
    m_isGenerator = false;
    m_isAsync = false;
    m_needsVirtualIDOperation = false;
    m_hasArrowParameterPlaceHolder = false;
    m_hasParameterOtherThanIdentifier = false;
    m_allowSuperCall = false;
    m_allowSuperProperty = false;
    m_allowArguments = false;
    m_hasExplicitArgumentsDeclaration = false;
    m_copiesAnnexBFunctionBinding = false;
    m_isEvalCodeInParameterScope = false;
    m_hasDynamicSourceCode = false;
#if defined(ENABLE_TCO)
    m_isTailRecursionDisabled = false;
#endif
#ifdef ESCARGOT_DEBUGGER
    m_markDebugging = context->inDebuggingCodeMode();
#endif
}

uint64_t InterpretedCodeBlock::Metadata::flags() const
{
    uint64_t value = 0;
    value |= uint64_t(m_isFunctionNameUsedBySelf) << 0;
    value |= uint64_t(m_isFunctionNameSaveOnHeap) << 1;
    value |= uint64_t(m_isFunctionNameExplicitlyDeclared) << 2;
    value |= uint64_t(m_canUseIndexedVariableStorage) << 3;
    value |= uint64_t(m_canAllocateVariablesOnStack) << 4;
    value |= uint64_t(m_canAllocateEnvironmentOnStack) << 5;
    value |= uint64_t(m_hasDescendantUsesNonIndexedVariableStorage) << 6;
    value |= uint64_t(m_hasEval) << 7;
    value |= uint64_t(m_hasEvalInParameter) << 8;
    value |= uint64_t(m_hasWith) << 9;
    value |= uint64_t(m_isStrict) << 10;
    value |= uint64_t(m_inWith) << 11;
    value |= uint64_t(m_isEvalCode) << 12;
    value |= uint64_t(m_isEvalCodeInFunction) << 13;
    value |= uint64_t(m_usesArgumentsObject) << 14;
    value |= uint64_t(m_isFunctionExpression) << 15;
    value |= uint64_t(m_isFunctionDeclaration) << 16;
    value |= uint64_t(m_isArrowFunctionExpression) << 17;
    value |= uint64_t(m_isOneExpressionOnlyVirtualArrowFunctionExpression) << 18;
    value |= uint64_t(m_isFunctionBodyOnlyVirtualArrowFunctionExpression) << 19;
    value |= uint64_t(m_isClassConstructor) << 20;
    value |= uint64_t(m_isDerivedClassConstructor) << 21;
    value |= uint64_t(m_isImplicitDerivedClassConstructor) << 22;
    value |= uint64_t(m_isObjectMethod) << 23;
    value |= uint64_t(m_isClassMethod) << 24;
    value |= uint64_t(m_isClassStaticMethod) << 25;
    value |= uint64_t(m_isGenerator) << 26;
    value |= uint64_t(m_isAsync) << 27;
    value |= uint64_t(m_needsVirtualIDOperation) << 28;
    value |= uint64_t(m_hasArrowParameterPlaceHolder) << 29;
    value |= uint64_t(m_hasParameterOtherThanIdentifier) << 30;
    value |= uint64_t(m_allowSuperCall) << 31;
    value |= uint64_t(m_allowSuperProperty) << 32;
    value |= uint64_t(m_allowArguments) << 33;
    value |= uint64_t(m_hasExplicitArgumentsDeclaration) << 34;
    value |= uint64_t(m_hasDynamicSourceCode) << 35;
#if defined(ENABLE_TCO)
    value |= uint64_t(m_isTailRecursionDisabled) << 36;
#endif
#ifdef ESCARGOT_DEBUGGER
    value |= uint64_t(m_markDebugging) << 37;
#endif
    value |= uint64_t(m_copiesAnnexBFunctionBinding) << 38;
    value |= uint64_t(m_isEvalCodeInParameterScope) << 39;
    return value;
}

size_t InterpretedCodeBlock::Metadata::hash() const
{
    const uint64_t bits = flags();
    size_t value = static_cast<size_t>(bits ^ (bits >> 32));
#ifndef ESCARGOT_DEBUGGER
    value = value * 131 + m_parameterUsed;
#endif
    value = value * 131 + m_functionLength;
    value = value * 131 + m_parameterCount;
    value = value * 131 + m_identifierOnStackCount;
    value = value * 131 + m_identifierOnHeapCount;
    value = value * 131 + m_lexicalBlockStackAllocatedIdentifierMaximumDepth;
    value = value * 131 + m_functionBodyBlockIndex;
    value = value * 131 + m_lexicalBlockIndexFunctionLocatedIn;
    return value;
}

bool InterpretedCodeBlock::Metadata::equals(const Metadata& other) const
{
    return flags() == other.flags()
#ifndef ESCARGOT_DEBUGGER
        && m_parameterUsed == other.m_parameterUsed
#endif
        && m_functionLength == other.m_functionLength
        && m_parameterCount == other.m_parameterCount
        && m_identifierOnStackCount == other.m_identifierOnStackCount
        && m_identifierOnHeapCount == other.m_identifierOnHeapCount
        && m_lexicalBlockStackAllocatedIdentifierMaximumDepth == other.m_lexicalBlockStackAllocatedIdentifierMaximumDepth
        && m_functionBodyBlockIndex == other.m_functionBodyBlockIndex
        && m_lexicalBlockIndexFunctionLocatedIn == other.m_lexicalBlockIndexFunctionLocatedIn;
}

struct InterpretedCodeBlock::MetadataSharingScope::Impl {
    struct Hash {
        size_t operator()(const Metadata* value) const { return value->hash(); }
    };
    struct Equal {
        bool operator()(const Metadata* a, const Metadata* b) const { return a->equals(*b); }
    };
    std::unordered_set<Metadata*, Hash, Equal> entries;
    Optional<Impl*> previous;
};
MAY_THREAD_LOCAL Optional<InterpretedCodeBlock::MetadataSharingScope::Impl*> InterpretedCodeBlock::MetadataSharingScope::s_current;

InterpretedCodeBlock::MetadataSharingScope::MetadataSharingScope()
    : m_impl(new Impl())
{
    ASSERT(GC_is_disabled());
    m_impl->previous = s_current;
    s_current = m_impl.get();
}

InterpretedCodeBlock::MetadataSharingScope::~MetadataSharingScope()
{
    ASSERT(s_current == m_impl.get());
    s_current = m_impl->previous;
}

InterpretedCodeBlock::Metadata& InterpretedCodeBlock::mutableMetadata()
{
    if (m_metadataShared) {
        m_metadata = new Metadata(*m_metadata.value());
        m_metadataShared = false;
    }
    return *m_metadata.value();
}

void InterpretedCodeBlock::shareMetadata()
{
    auto scope = MetadataSharingScope::s_current;
    if (!scope || m_metadataShared) {
        return;
    }
    ASSERT(GC_is_disabled());
    auto entry = scope->entries.insert(m_metadata.value());
    if (!entry.second) {
        GC_FREE(m_metadata.value());
        m_metadata = *entry.first;
    }
    m_metadataShared = true;
}

InterpretedCodeBlockVector* InterpretedCodeBlockVector::create(size_t count)
{
    RELEASE_ASSERT(count && count <= maximumSize());
    RELEASE_ASSERT(count <= (SIZE_MAX - sizeof(InterpretedCodeBlockVector)) / sizeof(Storage));
    const size_t bytes = sizeof(InterpretedCodeBlockVector) + count * sizeof(Storage);
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    void* memory = allocateCompressedPointerBuffer(bytes);
#else
    void* memory = GC_MALLOC(bytes);
#endif
    auto* vector = ::new (memory) InterpretedCodeBlockVector(count);
    ::new (vector->slots()) Storage[count]();
    return vector;
}

Optional<InterpretedCodeBlock::BlockInfo**> InterpretedCodeBlock::BlockInfoStorage::allocate(size_t count)
{
    RELEASE_ASSERT(count <= maxBlockInfosLength);
    if (!count) {
        m_bits = 0;
        return nullptr;
    }
    const size_t bytes = sizeof(size_t) + count * sizeof(BlockInfo*);
    auto* buffer = static_cast<size_t*>(GC_MALLOC(bytes));
    ::new (buffer) size_t((count << 1) | 1);
    auto* entries = reinterpret_cast<BlockInfo**>(buffer + 1);
    ::new (entries) BlockInfo*[count]();
    const uintptr_t address = reinterpret_cast<uintptr_t>(buffer);
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    ASSERT((address & ~uintptr_t(UINT32_MAX)) == (reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)));
#endif
    ASSERT(address && !(address & 1));
    m_bits = static_cast<Storage>(address);
    return entries;
}

Context* InterpretedCodeBlock::context() const
{
    const InterpretedCodeBlock* root = this;
    while (root->m_hasParentScope) {
        root = static_cast<InterpretedCodeBlock*>(root->m_parentOrContext.value());
    }
    return static_cast<Context*>(root->m_parentOrContext.value());
}

void InterpretedCodeBlock::setParent(Optional<InterpretedCodeBlock*> parentCodeBlock)
{
    // Cache loading initially constructs every record with its Context. Keep
    // that owner until a parent index has been resolved to a real CodeBlock.
    if (parentCodeBlock) {
        ASSERT(context() == parentCodeBlock->context());
        m_parentOrContext = parentCodeBlock.value();
        m_hasParentScope = true;
    } else {
        m_parentOrContext = context();
        m_hasParentScope = false;
    }
}

SourceRange InterpretedCodeBlock::src() const
{
    auto positions = sourcePositions();
    return m_script->source()->range(positions.start, positions.end);
}

namespace {
// This is an in-process representation, never a code-cache format. Canonical
// names remain owned by AtomicStringMap, as in the atomic identifier vectors.
// No other GC reference is stored in the byte stream.
struct PackedFunctionReader {
    const unsigned char* current;
    const unsigned char* end;

    unsigned char byte()
    {
        RELEASE_ASSERT(current < end);
        return *current++;
    }

    size_t size()
    {
        size_t value = 0;
        unsigned shift = 0;
        unsigned char next;
        do {
            RELEASE_ASSERT(shift < sizeof(size_t) * 8);
            next = byte();
            value |= size_t(next & 127) << shift;
            shift += 7;
        } while (next & 128);
        return value ? value - 1 : SIZE_MAX;
    }

    CompressibleAtomicString name()
    {
        CompressibleAtomicString result;
        RELEASE_ASSERT(size_t(end - current) >= sizeof(result));
        memcpy(&result, current, sizeof(result));
        current += sizeof(result);
        return result;
    }
};

struct PackedFunctionWriter {
    std::vector<unsigned char> bytes;

    void size(size_t value)
    {
        value = value == SIZE_MAX ? 0 : value + 1;
        while (value >= 128) {
            bytes.push_back((value & 127) | 128);
            value >>= 7;
        }
        bytes.push_back(value);
    }

    void name(AtomicString value)
    {
        CompressibleAtomicString encoded(value);
        const auto* start = reinterpret_cast<const unsigned char*>(&encoded);
        bytes.insert(bytes.end(), start, start + sizeof(encoded));
    }
};

StringBufferAccessData packedFunctionAccess(String* storage, size_t offset)
{
    uint32_t length;
    {
        RELEASE_ASSERT(offset <= storage->length() && storage->length() - offset >= sizeof(length));
        auto header = storage->bufferAccessDataForRange(offset, sizeof(length));
        memcpy(&length, header.bufferAs8Bit + offset, sizeof(length));
    }
    RELEASE_ASSERT(length >= sizeof(length) && length <= storage->length() - offset);
    return storage->bufferAccessDataForRange(offset, length);
}

PackedFunctionReader packedFunctionReader(const StringBufferAccessData& data, size_t offset)
{
    const auto* start = reinterpret_cast<const unsigned char*>(data.bufferAs8Bit) + offset;
    uint32_t length;
    memcpy(&length, start, sizeof(length));
    return { start + sizeof(length), start + length };
}
} // namespace

Optional<InterpretedCodeBlock::Body*> InterpretedCodeBlock::materializedBody() const
{
    if (!m_bodyStorage || hasPackedBody())
        return nullptr;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    return reinterpret_cast<Body*>((reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)) + m_bodyStorage);
#else
    return reinterpret_cast<Body*>(m_bodyStorage);
#endif
}

void InterpretedCodeBlock::setBody(Body* data) const
{
    uintptr_t address = reinterpret_cast<uintptr_t>(data);
    ASSERT(!(address & 1));
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    ASSERT((address & ~uintptr_t(UINT32_MAX)) == (reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)));
#endif
    m_bodyStorage = static_cast<decltype(m_bodyStorage)>(address);
}

InterpretedCodeBlock::SourcePositions InterpretedCodeBlock::sourcePositions() const
{
    auto data = materializedBody();
    if (data) {
        return { data->m_sourceStart, data->m_sourceEnd, data->m_functionStartLine, data->m_functionStartColumn };
    }
    ASSERT(hasPackedBody() && m_script->m_packedFunctionBodies);
    size_t offset = m_bodyStorage >> 1;
    auto buffer = packedFunctionAccess(m_script->m_packedFunctionBodies.value(), offset);
    auto reader = packedFunctionReader(buffer, offset);
    SourcePositions result;
    result.start = reader.size();
    result.end = reader.size();
    result.line = reader.size();
    result.column = reader.size();
    return result;
}

ExtendedNodeLOC InterpretedCodeBlock::functionStart() const
{
    auto positions = sourcePositions();
    return ExtendedNodeLOC(positions.line, positions.column, positions.start);
}

namespace {
namespace ScopeListSharing {
using IdentifierInfo = InterpretedCodeBlock::IdentifierInfo;
using IdentifierInfoVector = InterpretedCodeBlock::IdentifierInfoVector;
using ParameterNameVector = InterpretedCodeBlock::ParameterNameVector;
using BlockInfo = InterpretedCodeBlock::BlockInfo;
using BlockIdentifierInfo = InterpretedCodeBlock::BlockIdentifierInfo;
static auto identifierFlags = [](const IdentifierInfo& info) -> unsigned {
    return info.m_needToAllocateOnStack | (info.m_isMutable << 1)
        | (info.m_isParameterName << 2) | (info.m_isExplicitlyDeclaredOrParameterName << 3)
        | (info.m_isVarDeclaration << 4);
};
static auto mix = [](size_t hash, size_t value) {
    return hash ^ (value + size_t(0x9e3779b9) + (hash << 6) + (hash >> 2));
};
static auto identifierHash = [](const IdentifierInfoVector* list) {
    size_t hash = list->size();
    for (const auto& info : *list) {
        hash = mix(hash, reinterpret_cast<uintptr_t>(info.m_name.string()));
        hash = mix(hash, info.m_indexForIndexedStorage);
        hash = mix(hash, identifierFlags(info));
    }
    return hash;
};
static auto identifierEqual = [](const IdentifierInfoVector* left, const IdentifierInfoVector* right) {
    if (left->size() != right->size())
        return false;
    for (size_t i = 0; i < left->size(); ++i) {
        const auto& a = (*left)[i];
        const auto& b = (*right)[i];
        if (a.m_name.string() != b.m_name.string()
            || size_t(a.m_indexForIndexedStorage) != size_t(b.m_indexForIndexedStorage)
            || identifierFlags(a) != identifierFlags(b))
            return false;
    }
    return true;
};
static auto parameterHash = [](const ParameterNameVector* list) {
    size_t hash = list->size();
    for (const auto& name : *list)
        hash = mix(hash, reinterpret_cast<uintptr_t>(name.string()));
    return hash;
};
static auto parameterEqual = [](const ParameterNameVector* left, const ParameterNameVector* right) {
    return left->size() == right->size() && std::equal(left->begin(), left->end(), right->begin());
};
static auto blockFlags = [](const BlockInfo* info) -> unsigned {
    return info->canAllocateEnvironmentOnStack()
        | (info->shouldAllocateEnvironment() << 1) | (info->fromCatchClauseNode() << 2);
};
static auto blockIdentifierFlags = [](const BlockIdentifierInfo& info) -> unsigned {
    return info.m_needToAllocateOnStack | (info.m_isMutable << 1) | (info.m_isUsing << 2);
};
static auto blockHash = [](const BlockInfo* info) {
    size_t hash = mix(blockFlags(info), info->blockIndex());
    hash = mix(hash, info->parentBlockIndex());
    for (const auto& id : info->identifiers()) {
        hash = mix(hash, reinterpret_cast<uintptr_t>(id.m_name.string()));
        hash = mix(hash, id.m_indexForIndexedStorage);
        hash = mix(hash, blockIdentifierFlags(id));
    }
    return hash;
};
static auto blockEqual = [](const BlockInfo* left, const BlockInfo* right) {
    if (blockFlags(left) != blockFlags(right)
        || left->blockIndex() != right->blockIndex()
        || left->parentBlockIndex() != right->parentBlockIndex()
        || left->identifiers().size() != right->identifiers().size())
        return false;
    for (size_t i = 0; i < left->identifiers().size(); ++i) {
        const auto& a = left->identifiers()[i];
        const auto& b = right->identifiers()[i];
        if (a.m_name.string() != b.m_name.string()
            || size_t(a.m_indexForIndexedStorage) != size_t(b.m_indexForIndexedStorage)
            || blockIdentifierFlags(a) != blockIdentifierFlags(b))
            return false;
    }
    return true;
};
} // namespace ScopeListSharing
} // namespace

// Only newly restored lists are replaced. Existing code and environments may
// still have borrowed references into their lists. A bounded weak cache can
// reuse those lists without changing them or keeping their owners alive.
class CodeBlockScopeCache : public gc {
    using Body = InterpretedCodeBlock::Body;
    static constexpr size_t bucketCount = 64;

    struct Entry {
        CompressibleHeapPointer<void> owner;
        uint32_t hash;
        Entry()
            : hash(0)
        {
        }

        void replace(void* value, uint32_t key)
        {
            if (owner) {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
                GC_unregister_disappearing_link_compressed(&owner);
#else
                GC_unregister_disappearing_link(reinterpret_cast<void**>(&owner));
#endif
            }
            owner = value;
            hash = key;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            GC_GENERAL_REGISTER_DISAPPEARING_LINK_COMPRESSED_SAFE(&owner, value);
#else
            GC_GENERAL_REGISTER_DISAPPEARING_LINK_SAFE(reinterpret_cast<void**>(&owner), value);
#endif
        }
    };

    static uint32_t key(size_t hash)
    {
        uint32_t value = static_cast<uint32_t>(hash) ^ static_cast<uint32_t>(uint64_t(hash) >> 32);
        value ^= value >> 16;
        value *= 0x7feb352d;
        value ^= value >> 15;
        value *= 0x846ca68b;
        return value ^ (value >> 16);
    }

public:
    void* operator new(size_t size) { return GC_MALLOC_ATOMIC(size); }

    void reuse(Body* restored)
    {
        using namespace ScopeListSharing;
        if (restored->m_identifierInfos.size()) {
            uint32_t hash = key(identifierHash(&restored->m_identifierInfos));
            auto& entry = m_identifiers[hash % bucketCount];
            auto owner = entry.owner.get();
            if (owner && entry.hash == hash
                && identifierEqual(&static_cast<Body*>(owner.value())->m_identifierInfos, &restored->m_identifierInfos)) {
                restored->m_identifierInfos.shareBufferWith(static_cast<Body*>(owner.value())->m_identifierInfos);
            } else {
                entry.replace(restored, hash);
            }
        }
        if (restored->m_parameterNames.size()) {
            uint32_t hash = key(parameterHash(&restored->m_parameterNames));
            auto& entry = m_parameters[hash % bucketCount];
            auto owner = entry.owner.get();
            if (owner && entry.hash == hash
                && parameterEqual(&static_cast<Body*>(owner.value())->m_parameterNames, &restored->m_parameterNames)) {
                restored->m_parameterNames.shareBufferWith(static_cast<Body*>(owner.value())->m_parameterNames);
            } else {
                entry.replace(restored, hash);
            }
        }
        for (size_t i = 0; i < restored->m_blockInfos.size(); ++i) {
            auto* info = restored->m_blockInfos.data().value()[i];
            if (info->isGenericBlockInfo())
                continue;
            uint32_t hash = key(blockHash(info));
            auto& entry = m_blocks[hash % bucketCount];
            auto owner = entry.owner.get();
            if (owner && entry.hash == hash && blockEqual(static_cast<BlockInfo*>(owner.value()), info)) {
                auto* shared = static_cast<BlockInfo*>(owner.value());
                shared->markShared();
                restored->m_blockInfos.data().value()[i] = shared;
            } else {
                entry.replace(info, hash);
            }
        }
    }

private:
    Entry m_identifiers[bucketCount];
    Entry m_parameters[bucketCount];
    Entry m_blocks[bucketCount];
};

InterpretedCodeBlock::Body& InterpretedCodeBlock::body() const
{
    auto data = materializedBody();
    if (LIKELY(data))
        return *data.value();
    ASSERT(hasPackedBody() && m_script->m_packedFunctionBodies);
    size_t offset = m_bodyStorage >> 1;
    auto buffer = packedFunctionAccess(m_script->m_packedFunctionBodies.value(), offset);
    auto reader = packedFunctionReader(buffer, offset);
    auto* restored = new Body();
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (context()->vmInstance()->optimizeForSize()) {
        restored->m_packedStorage = m_bodyStorage;
    }
#endif
    restored->m_sourceStart = reader.size();
    restored->m_sourceEnd = reader.size();
    restored->m_functionStartLine = reader.size();
    restored->m_functionStartColumn = reader.size();
    size_t count = reader.size();
    restored->m_parameterNames.resizeWithUninitializedValues(count);
    for (size_t i = 0; i < count; ++i)
        restored->m_parameterNames[i] = reader.name();
    count = reader.size();
    restored->m_identifierInfos.resizeWithUninitializedValues(count);
    for (size_t i = 0; i < count; ++i) {
        IdentifierInfo info;
        unsigned flags = reader.byte();
        info.m_needToAllocateOnStack = flags & 1;
        info.m_isMutable = flags & 2;
        info.m_isParameterName = flags & 4;
        info.m_isExplicitlyDeclaredOrParameterName = flags & 8;
        info.m_isVarDeclaration = flags & 16;
        info.m_indexForIndexedStorage = reader.size();
        info.m_name = reader.name();
        restored->m_identifierInfos[i] = info;
    }
    count = reader.size();
    if (count)
        restored->m_blockInfos.allocate(count);
    for (size_t i = 0; i < count; ++i) {
        unsigned flags = reader.byte();
        LexicalBlockIndex parent = reader.size();
        LexicalBlockIndex index = reader.size();
        size_t identifiers = reader.size();
        auto* block = BlockInfo::create(flags & 1, flags & 2, flags & 4, parent, index, identifiers);
        restored->m_blockInfos.data().value()[i] = block;
        if (block->isGenericBlockInfo()) {
            if (count == 1)
                restored->m_blockInfos.setGeneric(flags & 1, flags & 2);
            continue;
        }
        block->identifiers().resizeWithUninitializedValues(identifiers);
        for (size_t j = 0; j < identifiers; ++j) {
            BlockIdentifierInfo info;
            flags = reader.byte();
            info.m_needToAllocateOnStack = flags & 1;
            info.m_isMutable = flags & 2;
            info.m_isUsing = flags & 4;
            info.m_indexForIndexedStorage = reader.size();
            info.m_name = reader.name();
            block->identifiers()[j] = info;
        }
    }
    ASSERT(reader.current == reader.end);
    setBody(restored);
    if (!m_script->m_scopeSharingCache) {
        m_script->m_scopeSharingCache = new CodeBlockScopeCache();
    }
    m_script->m_scopeSharingCache->reuse(restored);
    return *restored;
}

void InterpretedCodeBlock::discardByteCode()
{
    m_byteCodeBlock = nullptr;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    // This runs during sweep. Only restore the tag for an unchanged body,
    // without allocating or reading the compressed stream.
    auto data = materializedBody();
    if (data && data->m_packedStorage) {
        m_bodyStorage = data->m_packedStorage;
    }
#endif
}

void InterpretedCodeBlock::packFunctionBodies()
{
    if (!context()->vmInstance()->optimizeForSize()) {
        return;
    }
    ASSERT(GC_is_disabled());
    if (m_script->m_packedFunctionBodies)
        return;
    std::vector<InterpretedCodeBlock*> pending{ this }, candidates;
    while (!pending.empty()) {
        auto* block = pending.back();
        pending.pop_back();
        ASSERT(block->m_script.value() == m_script.value());
        if (block != this && !block->byteCodeBlock())
            candidates.push_back(block);
        if (block->hasChildren()) {
            for (size_t i = 0; i < block->children().size(); ++i)
                pending.push_back(block->childBlockAt(i));
        }
    }
    // A shared stream amortizes its header and compression metadata over a
    // function tree. Small scripts keep their directly accessible bodies.
    if (candidates.size() < 64)
        return;
    PackedFunctionWriter writer;
    std::vector<uint32_t> offsets;
    for (auto* block : candidates) {
        if (writer.bytes.size() > UINT32_MAX / 2)
            return;
        size_t start = writer.bytes.size();
        offsets.push_back(start);
        writer.bytes.resize(start + sizeof(uint32_t));
        const auto& data = block->body();
        writer.size(data.m_sourceStart);
        writer.size(data.m_sourceEnd);
        writer.size(data.m_functionStartLine);
        writer.size(data.m_functionStartColumn);
        writer.size(data.m_parameterNames.size());
        for (const auto& name : data.m_parameterNames)
            writer.name(name);
        writer.size(data.m_identifierInfos.size());
        for (const auto& info : data.m_identifierInfos) {
            writer.bytes.push_back(info.m_needToAllocateOnStack | (info.m_isMutable << 1)
                                   | (info.m_isParameterName << 2) | (info.m_isExplicitlyDeclaredOrParameterName << 3)
                                   | (info.m_isVarDeclaration << 4));
            writer.size(info.m_indexForIndexedStorage);
            writer.name(info.m_name);
        }
        writer.size(data.m_blockInfos.size());
        for (size_t i = 0; i < data.m_blockInfos.size(); ++i) {
            auto* info = data.m_blockInfos.data().value()[i];
            writer.bytes.push_back(info->canAllocateEnvironmentOnStack()
                                   | (info->shouldAllocateEnvironment() << 1) | (info->fromCatchClauseNode() << 2));
            writer.size(info->parentBlockIndex());
            writer.size(info->blockIndex());
            writer.size(info->identifiers().size());
            for (const auto& identifier : info->identifiers()) {
                writer.bytes.push_back(identifier.m_needToAllocateOnStack
                                       | (identifier.m_isMutable << 1) | (identifier.m_isUsing << 2));
                writer.size(identifier.m_indexForIndexedStorage);
                writer.name(identifier.m_name);
            }
        }
        size_t length = writer.bytes.size() - start;
        if (length > UINT32_MAX)
            return;
        uint32_t encodedLength = length;
        memcpy(writer.bytes.data() + start, &encodedLength, sizeof(encodedLength));
    }
    if (writer.bytes.size() > STRING_MAXIMUM_LENGTH)
        return;
#if defined(ENABLE_COMPRESSIBLE_STRING)
    auto* storage = new CompressibleString(context()->vmInstance(), writer.bytes.data(), writer.bytes.size());
    storage->compress();
#else
    auto* storage = String::fromLatin1(writer.bytes.data(), writer.bytes.size());
#endif
    m_script->m_packedFunctionBodies = storage;
    for (size_t i = 0; i < candidates.size(); ++i) {
        candidates[i]->m_bodyStorage = (static_cast<decltype(m_bodyStorage)>(offsets[i]) << 1) | 1;
    }
}

void* NativeCodeBlock::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::NativeCodeBlock))) {
        GC_word bitmap[(sizeof(NativeCodeBlock) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        GC_set_bit(bitmap, offsetof(NativeCodeBlock, m_context) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::NativeCodeBlock, size, bitmap, sizeof(NativeCodeBlock) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::NativeCodeBlock, size);
#else
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(NativeCodeBlock)] = { 0 };
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(NativeCodeBlock, m_context));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(NativeCodeBlock));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

void* InterpretedCodeBlock::operator new(size_t size)
{
    // uses a custom GC kind (not a static typed descriptor) so that the mark procedure
    // can skip tracing m_byteCodeBlock while a bytecode pruning cycle is in progress
    return CustomAllocator<InterpretedCodeBlock>().allocate(1);
}

InterpretedCodeBlockWithRareData::InterpretedCodeBlockWithRareData(Context* ctx, Script* script, ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction)
    : InterpretedCodeBlock(ctx, script, scopeCtx, isEvalCode, isEvalCodeInFunction)
    , m_rareData(new InterpretedCodeBlockRareData(scopeCtx->m_varNamesMap, scopeCtx->m_classPrivateNames))
{
    m_kind = Kind::InterpretedWithRareData;
    ASSERT(scopeCtx->m_needRareData);
    m_rareData->m_paramsStartLOC = scopeCtx->m_paramsStartLOC;
#ifdef ESCARGOT_DEBUGGER
    m_rareData->m_debuggerLineStart = scopeCtx->m_debuggerLineStart;
#endif /* ESCARGOT_DEBUGGER */
}

InterpretedCodeBlockWithRareData::InterpretedCodeBlockWithRareData(Context* ctx, Script* script, ASTScopeContext* scopeCtx, InterpretedCodeBlock* parentBlock, bool isEvalCode, bool isEvalCodeInFunction)
    : InterpretedCodeBlock(ctx, script, scopeCtx, parentBlock, isEvalCode, isEvalCodeInFunction)
    , m_rareData(new InterpretedCodeBlockRareData(scopeCtx->m_varNamesMap, scopeCtx->m_classPrivateNames))
{
    m_kind = Kind::InterpretedWithRareData;
    ASSERT(scopeCtx->m_needRareData);
    m_rareData->m_paramsStartLOC = scopeCtx->m_paramsStartLOC;
#ifdef ESCARGOT_DEBUGGER
    m_rareData->m_debuggerLineStart = scopeCtx->m_debuggerLineStart;
#endif /* ESCARGOT_DEBUGGER */
}

void* InterpretedCodeBlockWithRareData::operator new(size_t size)
{
    // uses a custom GC kind (not a static typed descriptor) so that the mark procedure
    // can skip tracing m_byteCodeBlock while a bytecode pruning cycle is in progress
    return CustomAllocator<InterpretedCodeBlockWithRareData>().allocate(1);
}

void* InterpretedCodeBlock::BlockInfo::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(InterpretedCodeBlock::BlockInfo)] = { 0 };
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(InterpretedCodeBlock::BlockInfo, m_identifiers));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(InterpretedCodeBlock::BlockInfo));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

void InterpretedCodeBlock::initBlockScopeInformation(ASTScopeContext* scopeCtx)
{
    const ASTBlockContextVector& blockScopes = scopeCtx->m_childBlockScopes;
    if (blockScopes.size() == 1) {
        auto& b = blockScopes[0];
        if (b->m_nodeType != ASTNodeType::CatchClause
            && b->m_names.size() == 0) {
            bool everyVariablesShouldUseHeapStorage = b->m_nodeType == ASTNodeType::SwitchStatement;
            mutableMetadata().m_canAllocateEnvironmentOnStack = metadata().m_canAllocateEnvironmentOnStack && !everyVariablesShouldUseHeapStorage;

            ASSERT(BlockInfo::create(
                       metadata().m_canAllocateEnvironmentOnStack,
                       false,
                       b->m_nodeType == ASTNodeType::CatchClause,
                       b->m_parentBlockIndex,
                       b->m_blockIndex,
                       b->m_names.size())
                       ->isGenericBlockInfo());
            body().m_blockInfos.setGeneric(metadata().m_canAllocateEnvironmentOnStack, false);
            return;
        }
    }

    if (UNLIKELY(blockScopes.size() > maxBlockInfosLength)) {
        auto err = new esprima::Error(new ASCIIStringFromExternalMemory("block limit exceeded"));
        throw err;
    }
    body().m_blockInfos.allocate(blockScopes.size());
    for (size_t i = 0; i < blockInfosLength(); i++) {
        // if block comes from switch statement, we should allocate variables on heap.
        // because our we can track only heap variables are initialized by user
        // we can track that {let, const} variables are initialized by user only if variables are allocated in heap
        bool everyVariablesShouldUseHeapStorage = blockScopes[i]->m_nodeType == ASTNodeType::SwitchStatement;
        mutableMetadata().m_canAllocateEnvironmentOnStack = metadata().m_canAllocateEnvironmentOnStack && !everyVariablesShouldUseHeapStorage;

        BlockInfo* info = BlockInfo::create(
            metadata().m_canAllocateEnvironmentOnStack,
            false,
            blockScopes[i]->m_nodeType == ASTNodeType::CatchClause,
            blockScopes[i]->m_parentBlockIndex,
            blockScopes[i]->m_blockIndex,
            blockScopes[i]->m_names.size());

        if (blockScopes[i]->m_names.size()) {
            ASSERT(!info->isGenericBlockInfo());
            info->identifiers().resizeWithUninitializedValues(blockScopes[i]->m_names.size());
            for (size_t j = 0; j < blockScopes[i]->m_names.size(); j++) {
                BlockIdentifierInfo idInfo;
                idInfo.m_needToAllocateOnStack = metadata().m_canUseIndexedVariableStorage && !everyVariablesShouldUseHeapStorage;
                idInfo.m_isMutable = !blockScopes[i]->m_names[j].isConstBinding();
                idInfo.m_isUsing = blockScopes[i]->m_names[j].isUsingBinding();
                idInfo.m_indexForIndexedStorage = SIZE_MAX;
                idInfo.m_name = blockScopes[i]->m_names[j].name();
                info->identifiers()[j] = idInfo;
            }
        }

        blockInfos()[i] = info;
    }
}

InterpretedCodeBlock* InterpretedCodeBlock::createInterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction)
{
    if (UNLIKELY(scopeCtx->m_needRareData)) {
        return new InterpretedCodeBlockWithRareData(ctx, script, scopeCtx, isEvalCode, isEvalCodeInFunction);
    }

    return new InterpretedCodeBlock(ctx, script, scopeCtx, isEvalCode, isEvalCodeInFunction);
}

InterpretedCodeBlock* InterpretedCodeBlock::createInterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, InterpretedCodeBlock* parentBlock, bool isEvalCode, bool isEvalCodeInFunction)
{
    if (UNLIKELY(scopeCtx->m_needRareData)) {
        return new InterpretedCodeBlockWithRareData(ctx, script, scopeCtx, parentBlock, isEvalCode, isEvalCodeInFunction);
    }

    return new InterpretedCodeBlock(ctx, script, scopeCtx, parentBlock, isEvalCode, isEvalCodeInFunction);
}

// create an empty InterpretedCodeBlock
InterpretedCodeBlock* InterpretedCodeBlock::createInterpretedCodeBlock(Context* ctx, Script* script, bool needRareData)
{
    if (UNLIKELY(needRareData)) {
        return new InterpretedCodeBlockWithRareData(ctx, script);
    }

    return new InterpretedCodeBlock(ctx, script);
}

InterpretedCodeBlock::InterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction)
    : InterpretedCodeBlock(ctx, script)
{
    body().m_sourceStart = 0;
    body().m_sourceEnd = script->source()->length();
    body().m_functionStartLine = 1;
    body().m_functionStartColumn = 1;
#ifndef NDEBUG
    m_scopeContext = scopeCtx;
#endif
    recordGlobalParsingInfo(scopeCtx, isEvalCode, isEvalCodeInFunction);
}

InterpretedCodeBlock::InterpretedCodeBlock(Context* ctx, Script* script, ASTScopeContext* scopeCtx, InterpretedCodeBlock* parentBlock, bool isEvalCode, bool isEvalCodeInFunction)
    : InterpretedCodeBlock(ctx, script)
{
    body().m_sourceStart = scopeCtx->m_functionStartLOC.index;
    body().m_sourceEnd = scopeCtx->m_bodyEndLOC.index;
    setParent(parentBlock);
    m_functionName = scopeCtx->m_functionName;
    body().m_functionStartLine = scopeCtx->m_functionStartLOC.line;
    body().m_functionStartColumn = scopeCtx->m_functionStartLOC.column;
    mutableMetadata().m_functionLength = scopeCtx->m_functionLength;
    mutableMetadata().m_parameterCount = scopeCtx->m_parameterCount;
    mutableMetadata().m_lexicalBlockIndexFunctionLocatedIn = scopeCtx->m_lexicalBlockIndexFunctionLocatedIn;
#ifndef NDEBUG
    m_scopeContext = scopeCtx;
#endif
    recordFunctionParsingInfo(scopeCtx, isEvalCode, isEvalCodeInFunction);
}

InterpretedCodeBlock::InterpretedCodeBlock(Context* ctx, Script* script)
    : CodeBlock(Kind::Interpreted)
    , m_script(script)
    , m_byteCodeBlock(nullptr)
    , m_parentOrContext(ctx)
    , m_children(nullptr)
    , m_metadata(new Metadata(ctx))
    , m_bodyStorage(0)
    , m_functionName()
#if !(defined NDEBUG) || defined ESCARGOT_DEBUGGER
    , m_bodyEndLOC(SIZE_MAX, SIZE_MAX, SIZE_MAX)
#endif
#ifndef NDEBUG
    , m_scopeContext(nullptr)
#endif
{
    setBody(new Body());
    ASSERT(ctx == context());
}

void InterpretedCodeBlock::recordGlobalParsingInfo(ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction)
{
    mutableMetadata().m_isStrict = scopeCtx->m_isStrict;
#if defined(ESCARGOT_V8_COMPAT)
    m_v8EagerFunction = scopeCtx->m_v8EagerFunction;
    m_v8ContainsClass = scopeCtx->m_v8ContainsClass;
    m_v8ArrowExpressionBody = scopeCtx->m_v8ArrowExpressionBody;
    m_v8ArrowParameter = scopeCtx->m_v8ArrowParameter;
#endif
    mutableMetadata().m_isClassConstructor = scopeCtx->m_isClassConstructor;
    mutableMetadata().m_isDerivedClassConstructor = scopeCtx->m_isDerivedClassConstructor;
    mutableMetadata().m_isObjectMethod = scopeCtx->m_isObjectMethod;
    mutableMetadata().m_isClassMethod = scopeCtx->m_isClassMethod;
    mutableMetadata().m_isClassStaticMethod = scopeCtx->m_isClassStaticMethod;
    mutableMetadata().m_isGenerator = scopeCtx->m_isGenerator;
    mutableMetadata().m_isAsync = scopeCtx->m_isAsync;

    mutableMetadata().m_hasEval = scopeCtx->m_hasEval;
    mutableMetadata().m_hasEvalInParameter = scopeCtx->m_hasEvalInParameter;
    mutableMetadata().m_hasWith = scopeCtx->m_hasWith;
    mutableMetadata().m_inWith = scopeCtx->m_inWith;

    mutableMetadata().m_isEvalCode = isEvalCode;
    mutableMetadata().m_isEvalCodeInFunction = isEvalCodeInFunction;

    mutableMetadata().m_canUseIndexedVariableStorage = !metadata().m_hasEval && !metadata().m_isEvalCode && !metadata().m_hasWith;
    mutableMetadata().m_canAllocateEnvironmentOnStack = metadata().m_canUseIndexedVariableStorage;
    mutableMetadata().m_canAllocateVariablesOnStack = metadata().m_canAllocateEnvironmentOnStack;

    mutableMetadata().m_allowSuperCall = scopeCtx->m_allowSuperCall;
    mutableMetadata().m_allowSuperProperty = scopeCtx->m_allowSuperProperty;
    mutableMetadata().m_allowArguments = scopeCtx->m_allowArguments;
    mutableMetadata().m_hasExplicitArgumentsDeclaration = scopeCtx->m_hasExplicitArgumentsDeclaration;

    const ASTScopeContextNameInfoVector& innerIdentifiers = scopeCtx->m_varNames;
    body().m_identifierInfos.resize(innerIdentifiers.size());

    for (size_t i = 0; i < innerIdentifiers.size(); i++) {
        IdentifierInfo info;
        info.m_needToAllocateOnStack = false;
        info.m_isMutable = true;
        info.m_isParameterName = innerIdentifiers[i].isParameterName();
        info.m_isExplicitlyDeclaredOrParameterName = innerIdentifiers[i].isExplicitlyDeclaredOrParameterName();
        info.m_isVarDeclaration = innerIdentifiers[i].isVarDeclaration();
        info.m_indexForIndexedStorage = SIZE_MAX;
        info.m_name = innerIdentifiers[i].name();
        body().m_identifierInfos[i] = info;
    }

    initBlockScopeInformation(scopeCtx);
}

void InterpretedCodeBlock::recordFunctionParsingInfo(ASTScopeContext* scopeCtx, bool isEvalCode, bool isEvalCodeInFunction)
{
    mutableMetadata().m_isStrict = scopeCtx->m_isStrict;
#if defined(ESCARGOT_V8_COMPAT)
    m_v8EagerFunction = scopeCtx->m_v8EagerFunction;
    m_v8ContainsClass = scopeCtx->m_v8ContainsClass;
    m_v8ArrowExpressionBody = scopeCtx->m_v8ArrowExpressionBody;
    m_v8ArrowParameter = scopeCtx->m_v8ArrowParameter;
#endif
    mutableMetadata().m_hasEval = scopeCtx->m_hasEval;
    mutableMetadata().m_hasEvalInParameter = scopeCtx->m_hasEvalInParameter;
    mutableMetadata().m_hasWith = scopeCtx->m_hasWith;
    mutableMetadata().m_inWith = scopeCtx->m_inWith;
    mutableMetadata().m_hasArrowParameterPlaceHolder = scopeCtx->m_hasArrowParameterPlaceHolder;
    mutableMetadata().m_hasParameterOtherThanIdentifier = scopeCtx->m_hasParameterOtherThanIdentifier;
    mutableMetadata().m_functionBodyBlockIndex = scopeCtx->m_functionBodyBlockIndex;

    mutableMetadata().m_isEvalCode = isEvalCode;
    mutableMetadata().m_isEvalCodeInFunction = isEvalCodeInFunction;

    bool isFE = scopeCtx->m_nodeType == FunctionExpression || scopeCtx->m_nodeType == ArrowFunctionExpression;
    bool isFD = scopeCtx->m_nodeType == FunctionDeclaration;
    mutableMetadata().m_isFunctionDeclaration = isFD;
    mutableMetadata().m_copiesAnnexBFunctionBinding = scopeCtx->m_copiesAnnexBFunctionBinding;
    mutableMetadata().m_isFunctionExpression = isFE;

    mutableMetadata().m_isArrowFunctionExpression = scopeCtx->m_isArrowFunctionExpression;
    mutableMetadata().m_isOneExpressionOnlyVirtualArrowFunctionExpression = scopeCtx->m_isOneExpressionOnlyVirtualArrowFunctionExpression;
    mutableMetadata().m_isFunctionBodyOnlyVirtualArrowFunctionExpression = scopeCtx->m_isFunctionBodyOnlyVirtualArrowFunctionExpression;
    mutableMetadata().m_isClassConstructor = scopeCtx->m_isClassConstructor;
    mutableMetadata().m_isDerivedClassConstructor = scopeCtx->m_isDerivedClassConstructor;
    mutableMetadata().m_isObjectMethod = scopeCtx->m_isObjectMethod;
    mutableMetadata().m_isClassMethod = scopeCtx->m_isClassMethod;
    mutableMetadata().m_isClassStaticMethod = scopeCtx->m_isClassStaticMethod;
    mutableMetadata().m_isGenerator = scopeCtx->m_isGenerator;
    mutableMetadata().m_isAsync = scopeCtx->m_isAsync;

    mutableMetadata().m_allowSuperCall = scopeCtx->m_allowSuperCall;
    mutableMetadata().m_allowSuperProperty = scopeCtx->m_allowSuperProperty;
    mutableMetadata().m_allowArguments = scopeCtx->m_allowArguments;
    mutableMetadata().m_hasExplicitArgumentsDeclaration = scopeCtx->m_hasExplicitArgumentsDeclaration;

    const AtomicStringTightVector& parameterNames = scopeCtx->m_parameters;
    if (parameterNames.size() > 0) {
        size_t parameterNamesCount = parameterNames.size();
        body().m_parameterNames.resizeWithUninitializedValues(parameterNamesCount);
        for (size_t i = 0; i < parameterNamesCount; i++) {
            body().m_parameterNames[i] = parameterNames[i];
        }
    }

#ifndef ESCARGOT_DEBUGGER
    mutableMetadata().m_parameterUsed = scopeCtx->m_parameterUsed;
#endif

    mutableMetadata().m_canUseIndexedVariableStorage = !metadata().m_hasEval && !metadata().m_isEvalCode && !metadata().m_hasWith;
    mutableMetadata().m_canAllocateEnvironmentOnStack = metadata().m_canUseIndexedVariableStorage && !metadata().m_isGenerator && !metadata().m_isAsync;
    mutableMetadata().m_canAllocateVariablesOnStack = true;
    mutableMetadata().m_hasDescendantUsesNonIndexedVariableStorage = false;

    const ASTScopeContextNameInfoVector& innerIdentifiers = scopeCtx->m_varNames;
    body().m_identifierInfos.resizeWithUninitializedValues(innerIdentifiers.size());
    for (size_t i = 0; i < innerIdentifiers.size(); i++) {
        IdentifierInfo info;
        info.m_needToAllocateOnStack = metadata().m_canUseIndexedVariableStorage;
        info.m_isMutable = true;
        info.m_isParameterName = innerIdentifiers[i].isParameterName();
        info.m_isExplicitlyDeclaredOrParameterName = innerIdentifiers[i].isExplicitlyDeclaredOrParameterName();
        info.m_isVarDeclaration = innerIdentifiers[i].isVarDeclaration();
        info.m_indexForIndexedStorage = SIZE_MAX;
        info.m_name = innerIdentifiers[i].name();
        body().m_identifierInfos[i] = info;
    }

    initBlockScopeInformation(scopeCtx);
}

void InterpretedCodeBlock::captureArguments(bool needToAllocateOnStack)
{
    auto& data = mutableBody();
    AtomicString arguments = context()->staticStrings().arguments;
    ASSERT(!isParameterName(arguments));
    ASSERT(!isGlobalCodeBlock() && !isArrowFunctionExpression() && isKindOfFunction());

    if (metadata().m_usesArgumentsObject) {
        size_t idx = findVarName(arguments);
        ASSERT(idx != SIZE_MAX);
        data.m_identifierInfos[idx].m_needToAllocateOnStack &= needToAllocateOnStack;
        return;
    }

    mutableMetadata().m_usesArgumentsObject = true;
    if (findVarName(arguments) == SIZE_MAX) {
        IdentifierInfo info;
        info.m_needToAllocateOnStack = needToAllocateOnStack;
        info.m_isMutable = true;
        info.m_isParameterName = false;
        info.m_isExplicitlyDeclaredOrParameterName = false;
        info.m_isVarDeclaration = false;
        info.m_indexForIndexedStorage = SIZE_MAX;
        info.m_name = arguments;
        data.m_identifierInfos.pushBack(info);

        auto idMap = identifierInfoMap();
        if (idMap) {
            idMap->insert(arguments, data.m_identifierInfos.size() - 1);
        }
    }
    if (metadata().m_functionLength && shouldHaveMappedArguments()) {
        ASSERT(metadata().m_functionLength == data.m_parameterNames.size());
        // Unmapped arguments object doesn't connect arguments object property with arguments variable
        mutableMetadata().m_canAllocateEnvironmentOnStack = false;
        for (size_t j = 0; j < data.m_parameterNames.size(); j++) {
            for (size_t k = 0; k < data.m_identifierInfos.size(); k++) {
                if (data.m_identifierInfos[k].m_name == parameterNames()[j]) {
                    data.m_identifierInfos[k].m_needToAllocateOnStack = false;
                    break;
                }
            }
        }
    }
}

std::pair<bool, size_t> InterpretedCodeBlock::tryCaptureIdentifiersFromChildCodeBlock(LexicalBlockIndex blockIndex, AtomicString name)
{
    auto r = findNameWithinBlock(blockIndex, name);

    if (std::get<0>(r)) {
        auto& id = mutableBlockInfo(std::get<1>(r))->identifiers()[std::get<2>(r)];
        ASSERT(id.m_name == name);
        id.m_needToAllocateOnStack = false;
        return std::make_pair(true, std::get<1>(r));
    }


    if (UNLIKELY(blockIndex < metadata().m_functionBodyBlockIndex)) {
        // case for functions located in parameters
        if (!isParameterName(name) && name != context()->staticStrings().arguments) {
            // it's possible to access parameter or arguments object of upper function
            return std::make_pair(false, SIZE_MAX);
        }
    }

    size_t idx = findVarName(name);
    if (idx != SIZE_MAX) {
        mutableBody().m_identifierInfos[idx].m_needToAllocateOnStack = false;
        return std::make_pair(true, SIZE_MAX);
    }
    return std::make_pair(false, SIZE_MAX);
}

void InterpretedCodeBlock::markHeapAllocatedEnvironmentFromHere(LexicalBlockIndex blockIndex, InterpretedCodeBlock* to)
{
    InterpretedCodeBlock* c = this;

    while (c) {
        size_t blockArrayIndex = SIZE_MAX;
        InterpretedCodeBlock::BlockInfo* bi = nullptr;
        for (size_t i = 0; i < c->blockInfosLength(); i++) {
            if (c->blockInfos()[i]->blockIndex() == blockIndex) {
                bi = c->blockInfos()[i];
                blockArrayIndex = i;
                break;
            }
        }

        while (bi && bi->canAllocateEnvironmentOnStack()) {
            if (bi->isGenericBlockInfo()) {
                auto& data = c->mutableBody();
                if (c->blockInfosLength() == 1) {
                    data.m_blockInfos.setGeneric(false, bi->shouldAllocateEnvironment());
                    bi = c->blockInfos()[0];
                } else {
                    bi = BlockInfo::genericBlockInfo(false, bi->shouldAllocateEnvironment());
                    c->blockInfos()[blockArrayIndex] = bi;
                }
            } else {
                bi = c->mutableBlockInfo(blockArrayIndex);
                bi->setCanAllocateEnvironmentOnStack(false);
            }

            if (bi->parentBlockIndex() == LEXICAL_BLOCK_INDEX_MAX) {
                break;
            }

            for (size_t i = 0; i < c->blockInfosLength(); i++) {
                if (c->blockInfos()[i]->blockIndex() == bi->parentBlockIndex()) {
                    bi = c->blockInfos()[i];
                    blockArrayIndex = i;
                    break;
                }
            }
        }

        c->mutableMetadata().m_canAllocateEnvironmentOnStack = false;
        blockIndex = c->lexicalBlockIndexFunctionLocatedIn();

        if (c == to) {
            return;
        }

        c = c->parent();
    }
}

void InterpretedCodeBlock::computeBlockVariables(LexicalBlockIndex currentBlockIndex, size_t currentStackAllocatedVariableIndex, size_t& maxStackAllocatedVariableDepth)
{
    InterpretedCodeBlock::BlockInfo* bi = nullptr;
    size_t arrayIndex = SIZE_MAX;
    for (size_t i = 0; i < blockInfosLength(); i++) {
        if (blockInfos()[i]->blockIndex() == currentBlockIndex) {
            bi = blockInfos()[i];
            arrayIndex = i;
            break;
        }
    }

    ASSERT(bi != nullptr);

    size_t heapIndex = 0;
    for (size_t i = 0; i < bi->identifiers().size(); i++) {
        if (!metadata().m_canAllocateVariablesOnStack) {
            bi->identifiers()[i].m_needToAllocateOnStack = false;
        }

        if (bi->identifiers()[i].m_needToAllocateOnStack) {
            bi->identifiers()[i].m_indexForIndexedStorage = currentStackAllocatedVariableIndex;
            currentStackAllocatedVariableIndex++;
            maxStackAllocatedVariableDepth = std::max(maxStackAllocatedVariableDepth, currentStackAllocatedVariableIndex);
        } else {
            bi->identifiers()[i].m_indexForIndexedStorage = heapIndex++;
            bi->setCanAllocateEnvironmentOnStack(false);
        }
    }

    bool isThereHeapVariable = false;
    for (size_t i = 0; i < bi->identifiers().size(); i++) {
        if (!bi->identifiers()[i].m_needToAllocateOnStack) {
            isThereHeapVariable = true;
        }
    }

    if (metadata().m_hasEvalInParameter && isArrowFunctionExpression() && currentBlockIndex == 0) {
        isThereHeapVariable = true;
    }

    if (bi->isGenericBlockInfo()) {
        if (blockInfosLength() == 1) {
            body().m_blockInfos.setGeneric(bi->canAllocateEnvironmentOnStack(), isThereHeapVariable);
        } else {
            bi = BlockInfo::genericBlockInfo(bi->canAllocateEnvironmentOnStack(), isThereHeapVariable);
            blockInfos()[arrayIndex] = bi;
        }
    } else {
        bi->setShouldAllocateEnvironment(isThereHeapVariable);
    }

    for (size_t i = 0; i < blockInfosLength(); i++) {
        if (blockInfos()[i]->parentBlockIndex() == currentBlockIndex) {
            computeBlockVariables(blockInfos()[i]->blockIndex(), currentStackAllocatedVariableIndex, maxStackAllocatedVariableDepth);
        }
    }
}

// the variable counters are stored in 16-bit fields
// saturate them above VARIABLE_LIMIT so that the limit check never sees a wrapped count
static uint16_t saturateVariableCount(size_t count)
{
    return static_cast<uint16_t>(std::min(count, static_cast<size_t>(VARIABLE_LIMIT) + 1));
}

// global block id map
// [this, ..]
// function block id map
// [this, functionName, arg0, arg1...]

void InterpretedCodeBlock::computeVariables()
{
    mutableBody();
    // Layout assignment can follow a later capture analysis. A finalized
    // scope shared with another function must retain its original layout.
    for (size_t i = 0; i < blockInfosLength(); ++i) {
        mutableBlockInfo(i);
    }
    // we should check metadata().m_inWith
    // because CallInWithScope needs LoadByName
    mutableMetadata().m_canAllocateVariablesOnStack = !metadata().m_isEvalCode && !metadata().m_hasDescendantUsesNonIndexedVariableStorage && metadata().m_canUseIndexedVariableStorage && !metadata().m_inWith;

    if (metadata().m_canAllocateEnvironmentOnStack) {
        // we should check metadata().m_inWith
        // because CallInWithScope needs LoadByName
        mutableMetadata().m_canAllocateEnvironmentOnStack = !metadata().m_isEvalCode && !metadata().m_hasDescendantUsesNonIndexedVariableStorage && metadata().m_canUseIndexedVariableStorage && !metadata().m_inWith;
    }

    if (m_functionName.string()->length()) {
        if (metadata().m_isFunctionExpression) {
            // name of function expression is immutable
            for (size_t i = 0; i < body().m_identifierInfos.size(); i++) {
                if (body().m_identifierInfos[i].m_name == m_functionName && !body().m_identifierInfos[i].m_isExplicitlyDeclaredOrParameterName) {
                    body().m_identifierInfos[i].m_isMutable = false;
                    break;
                }
            }
        }
    }

    if (canUseIndexedVariableStorage() && !isGlobalCodeBlock()) {
        size_t s = isGlobalCodeBlock() ? 1 : 2;
        size_t h = 0;

        for (size_t i = 0; i < body().m_identifierInfos.size(); i++) {
            if (!metadata().m_canAllocateVariablesOnStack) {
                body().m_identifierInfos[i].m_needToAllocateOnStack = false;
            }
            if (body().m_identifierInfos[i].m_name == m_functionName) {
                if (body().m_identifierInfos[i].m_isExplicitlyDeclaredOrParameterName) {
                    mutableMetadata().m_isFunctionNameExplicitlyDeclared = true;
                }

                if (!body().m_identifierInfos[i].m_needToAllocateOnStack) {
                    mutableMetadata().m_isFunctionNameSaveOnHeap = true;
                    body().m_identifierInfos[i].m_indexForIndexedStorage = h;
                    h++;
                } else {
                    if (metadata().m_isFunctionNameExplicitlyDeclared) {
                        s++;
                    }
                    body().m_identifierInfos[i].m_indexForIndexedStorage = 1;
                }
                continue;
            }
            if (body().m_identifierInfos[i].m_needToAllocateOnStack) {
                body().m_identifierInfos[i].m_indexForIndexedStorage = s;
                s++;
            } else {
                body().m_identifierInfos[i].m_indexForIndexedStorage = h;
                h++;
            }
        }

        size_t currentStackAllocatedVariableIndex = 0;
        size_t maxStackAllocatedVariableDepth = 0;
        computeBlockVariables(0, currentStackAllocatedVariableIndex, maxStackAllocatedVariableDepth);
        mutableMetadata().m_lexicalBlockStackAllocatedIdentifierMaximumDepth = saturateVariableCount(maxStackAllocatedVariableDepth);

        mutableMetadata().m_identifierOnStackCount = saturateVariableCount(s);
        mutableMetadata().m_identifierOnHeapCount = saturateVariableCount(h);
    } else if (isGlobalCodeBlock() && script()->isModule()) {
        size_t s = 1;
        size_t h = 0;
        for (size_t i = 0; i < body().m_identifierInfos.size(); i++) {
            body().m_identifierInfos[i].m_needToAllocateOnStack = false;
            body().m_identifierInfos[i].m_indexForIndexedStorage = h;
            h++;
        }

        mutableMetadata().m_identifierOnStackCount = s;
        mutableMetadata().m_identifierOnHeapCount = saturateVariableCount(h);

        mutableMetadata().m_lexicalBlockStackAllocatedIdentifierMaximumDepth = 0;

        if (!canUseIndexedVariableStorage()) {
            for (size_t i = 0; i < blockInfosLength(); i++) {
                if (blockInfos()[i]->isGenericBlockInfo()) {
                    if (blockInfosLength() == 1) {
                        body().m_blockInfos.setGeneric(false, blockInfos()[i]->identifiers().size());
                    } else {
                        blockInfos()[i] = BlockInfo::genericBlockInfo(false, blockInfos()[i]->identifiers().size() || needsParameterEnvironment(blockInfos()[i]->blockIndex()));
                    }
                    ASSERT(!blockInfos()[i]->identifiers().size());
                } else {
                    blockInfos()[i]->setCanAllocateEnvironmentOnStack(false);
                    blockInfos()[i]->setShouldAllocateEnvironment(blockInfos()[i]->identifiers().size() || needsParameterEnvironment(blockInfos()[i]->blockIndex()));
                    for (size_t j = 0; j < blockInfos()[i]->identifiers().size(); j++) {
                        blockInfos()[i]->identifiers()[j].m_indexForIndexedStorage = SIZE_MAX;
                        blockInfos()[i]->identifiers()[j].m_needToAllocateOnStack = false;
                    }
                }
            }
        } else {
            ASSERT(isGlobalCodeBlock());

            size_t currentStackAllocatedVariableIndex = 0;
            size_t maxStackAllocatedVariableDepth = 0;
            computeBlockVariables(0, currentStackAllocatedVariableIndex, maxStackAllocatedVariableDepth);
            mutableMetadata().m_lexicalBlockStackAllocatedIdentifierMaximumDepth = saturateVariableCount(maxStackAllocatedVariableDepth);
        }

        InterpretedCodeBlock::BlockInfo* bi = nullptr;
        size_t arrayIndex = SIZE_MAX;
        for (size_t i = 0; i < blockInfosLength(); i++) {
            if (blockInfos()[i]->blockIndex() == 0) {
                bi = blockInfos()[i];
                arrayIndex = i;
                break;
            }
        }
        ASSERT(!!bi);

        // global {let, const} declaration should be processed on ModuleEnvironmentRecord
        for (size_t i = 0; i < bi->identifiers().size(); i++) {
            bi->identifiers()[i].m_indexForIndexedStorage = i + identifierInfos().size();
            bi->identifiers()[i].m_needToAllocateOnStack = false;
        }

        if (bi->isGenericBlockInfo()) {
            if (blockInfosLength() == 1) {
                body().m_blockInfos.setGeneric(bi->canAllocateEnvironmentOnStack(), false);
            } else {
                blockInfos()[arrayIndex] = BlockInfo::genericBlockInfo(bi->canAllocateEnvironmentOnStack(), false);
            }
        } else {
            bi->setShouldAllocateEnvironment(false);
        }
    } else {
        if (metadata().m_isEvalCodeInFunction) {
            AtomicString arguments = context()->staticStrings().arguments;
            for (size_t i = 0; i < body().m_identifierInfos.size(); i++) {
                if (body().m_identifierInfos[i].m_name == arguments) {
                    body().m_identifierInfos.erase(i);
                    break;
                }
            }
        }

        size_t s = isGlobalCodeBlock() ? 1 : 2;
        size_t h = 0;
        for (size_t i = 0; i < body().m_identifierInfos.size(); i++) {
            body().m_identifierInfos[i].m_needToAllocateOnStack = false;

            if (body().m_identifierInfos[i].m_name == m_functionName) {
                if (body().m_identifierInfos[i].m_isExplicitlyDeclaredOrParameterName) {
                    mutableMetadata().m_isFunctionNameExplicitlyDeclared = true;
                }
                mutableMetadata().m_isFunctionNameSaveOnHeap = true;
                body().m_identifierInfos[i].m_indexForIndexedStorage = h;
                h++;
                continue;
            }
            body().m_identifierInfos[i].m_indexForIndexedStorage = h;
            h++;
        }

        mutableMetadata().m_identifierOnStackCount = s;
        mutableMetadata().m_identifierOnHeapCount = saturateVariableCount(h);

        mutableMetadata().m_lexicalBlockStackAllocatedIdentifierMaximumDepth = 0;

        if (!canUseIndexedVariableStorage()) {
            for (size_t i = 0; i < blockInfosLength(); i++) {
                if (blockInfos()[i]->isGenericBlockInfo()) {
                    if (blockInfosLength() == 1) {
                        body().m_blockInfos.setGeneric(false, blockInfos()[i]->identifiers().size());
                    } else {
                        blockInfos()[i] = BlockInfo::genericBlockInfo(false, blockInfos()[i]->identifiers().size() || needsParameterEnvironment(blockInfos()[i]->blockIndex()));
                    }
                    ASSERT(!blockInfos()[i]->identifiers().size());
                } else {
                    blockInfos()[i]->setCanAllocateEnvironmentOnStack(false);
                    blockInfos()[i]->setShouldAllocateEnvironment(blockInfos()[i]->identifiers().size() || needsParameterEnvironment(blockInfos()[i]->blockIndex()));
                    for (size_t j = 0; j < blockInfos()[i]->identifiers().size(); j++) {
                        blockInfos()[i]->identifiers()[j].m_indexForIndexedStorage = SIZE_MAX;
                        blockInfos()[i]->identifiers()[j].m_needToAllocateOnStack = false;
                    }
                }
            }
        } else {
            ASSERT(isGlobalCodeBlock());

            size_t currentStackAllocatedVariableIndex = 0;
            size_t maxStackAllocatedVariableDepth = 0;
            computeBlockVariables(0, currentStackAllocatedVariableIndex, maxStackAllocatedVariableDepth);
            mutableMetadata().m_lexicalBlockStackAllocatedIdentifierMaximumDepth = saturateVariableCount(maxStackAllocatedVariableDepth);
        }

        if (isGlobalCodeBlock()) {
            InterpretedCodeBlock::BlockInfo* bi = nullptr;
            size_t arrayIndex = SIZE_MAX;
            for (size_t i = 0; i < blockInfosLength(); i++) {
                if (blockInfos()[i]->blockIndex() == 0) {
                    bi = blockInfos()[i];
                    arrayIndex = i;
                    break;
                }
            }
            ASSERT(!!bi);

            // global {let, const} declaration should be processed on GlobalEnvironmentRecord
            for (size_t i = 0; i < bi->identifiers().size(); i++) {
                bi->identifiers()[i].m_indexForIndexedStorage = SIZE_MAX;
                bi->identifiers()[i].m_needToAllocateOnStack = false;
            }

            if (bi->isGenericBlockInfo()) {
                if (blockInfosLength() == 1) {
                    body().m_blockInfos.setGeneric(bi->canAllocateEnvironmentOnStack(), false);
                    bi = blockInfos()[0];
                } else {
                    bi = BlockInfo::genericBlockInfo(bi->canAllocateEnvironmentOnStack(), false);
                    blockInfos()[arrayIndex] = bi;
                }
            } else {
                bi->setShouldAllocateEnvironment(false);
            }
        }
    }
}

bool InterpretedCodeBlock::needsToLoadThisBindingFromEnvironment()
{
    // Class field initializers and static blocks are represented as virtual
    // arrows, but bind their own this instead of inheriting the constructor's.
    if (isOneExpressionOnlyVirtualArrowFunctionExpression() || isFunctionBodyOnlyVirtualArrowFunctionExpression()) {
        return false;
    }
    if (isClassConstructor()) {
        return true;
    }
    if (isArrowFunctionExpression()) {
        Optional<InterpretedCodeBlock*> cb = parent();
        while (cb) {
            if (cb->isOneExpressionOnlyVirtualArrowFunctionExpression() || cb->isFunctionBodyOnlyVirtualArrowFunctionExpression()) {
                break;
            }
            if (cb->isArrowFunctionExpression() || cb->isEvalCode()) {
                // pass through
            } else if (cb->isClassConstructor()) {
                return true;
            } else {
                break;
            }

            cb = cb->parent();
        }
        return false;
    }
    return false;
}

InterpretedCodeBlock::IndexedIdentifierInfo InterpretedCodeBlock::indexedIdentifierInfo(const AtomicString& name, ByteCodeGenerateContext* generatorContext, bool skipLexicalBindings)
{
    size_t upperIndex = 0;
    IndexedIdentifierInfo info;
    InterpretedCodeBlock* blk = this;
    LexicalBlockIndex blockIndex = generatorContext->m_lexicalBlockIndex;
    LexicalBlockIndex startBlockIndex = blockIndex;
    while (blk && blk->canUseIndexedVariableStorage()) {
        // search block first.
        while (true) {
            InterpretedCodeBlock::BlockInfo* bi = nullptr;
            for (size_t i = 0; i < blk->blockInfosLength(); i++) {
                if (blk->blockInfos()[i]->blockIndex() == blockIndex) {
                    bi = blk->blockInfos()[i];
                    break;
                }
            }

            ASSERT(bi);

            for (size_t i = 0; !skipLexicalBindings && i < bi->identifiers().size(); i++) {
                if (bi->identifiers()[i].m_name == name) {
                    info.m_isResultSaved = true;
                    info.m_isStackAllocated = bi->identifiers()[i].m_needToAllocateOnStack;
                    info.m_index = bi->identifiers()[i].m_indexForIndexedStorage;
                    if (info.m_isStackAllocated) {
                        info.m_index += identifierOnStackCount();
                    }
                    info.m_upperIndex = upperIndex;
                    info.m_isMutable = bi->identifiers()[i].m_isMutable;
                    info.m_isUsing = bi->identifiers()[i].m_isUsing;
                    info.m_type = IndexedIdentifierInfo::DeclarationType::LexicallyDeclared;
                    info.m_blockIndex = bi->blockIndex();

                    if (blk->isGlobalCodeBlock() && !blk->script()->isModule() && bi->parentBlockIndex() == LEXICAL_BLOCK_INDEX_MAX) {
                        info.m_isGlobalLexicalVariable = true;
                    } else {
                        info.m_isGlobalLexicalVariable = false;
                        ASSERT(info.m_index != SIZE_MAX);
                    }
                    return info;
                }
            }

            if (bi->shouldAllocateEnvironment()) {
                upperIndex++;
            }

            if (bi->parentBlockIndex() == LEXICAL_BLOCK_INDEX_MAX) {
                break;
            }
            blockIndex = bi->parentBlockIndex();
        }

        if (blk->isGlobalCodeBlock() && !blk->script()->isModule()) {
            break;
        }

        bool canUseVarName;
        if (startBlockIndex < blk->functionBodyBlockIndex()) {
            canUseVarName = blk->isVarNameVisibleFromParameterScope(name);
        } else {
            canUseVarName = true;
        }

        if (canUseVarName) {
            size_t index = blk->findVarName(name);
            if (index != SIZE_MAX) {
                ASSERT(blk->identifierInfos()[index].m_indexForIndexedStorage != SIZE_MAX);
                info.m_isResultSaved = true;
                info.m_isGlobalLexicalVariable = false;
                info.m_isStackAllocated = blk->identifierInfos()[index].m_needToAllocateOnStack;
                info.m_upperIndex = upperIndex;
                info.m_isMutable = blk->identifierInfos()[index].m_isMutable;
                info.m_index = blk->identifierInfos()[index].m_indexForIndexedStorage;
                info.m_type = IndexedIdentifierInfo::DeclarationType::VarDeclared;
                // a module keeps its top level bindings in a ModuleEnvironmentRecord instead
                info.m_isFunctionHeapStorage = !blk->isGlobalCodeBlock();
                return info;
            }
        }

        if (blk == this) {
            upperIndex += 1;
        } else {
            upperIndex += !blk->canAllocateEnvironmentOnStack();
        }

        startBlockIndex = blockIndex = blk->lexicalBlockIndexFunctionLocatedIn();
        blk = blk->parent();
    }

    return info;
}

bool InterpretedCodeBlock::isVarNameVisibleFromParameterScope(const AtomicString& name)
{
    return isParameterName(name) || name == functionName() || name == context()->staticStrings().arguments;
}

InterpretedCodeBlock::BlockInfo* InterpretedCodeBlock::mutableBlockInfo(size_t index)
{
    mutableBody();
    ASSERT(index < blockInfosLength());
    auto* info = blockInfos()[index];
    if (info->isShared()) {
        info = info->copyForWrite();
        blockInfos()[index] = info;
    }
    return info;
}

void InterpretedCodeBlock::shareScopeLists()
{
    if (!context()->vmInstance()->optimizeForSize()) {
        return;
    }
    ASSERT(GC_is_disabled());
    // The parser has finished capture analysis and storage assignment for the
    // whole tree. These tables exist only for this pass, so sharing cannot
    // retain metadata after its last code block becomes unreachable.
    using namespace ScopeListSharing;
    std::unordered_set<IdentifierInfoVector*, decltype(identifierHash), decltype(identifierEqual)> identifiers(0, identifierHash, identifierEqual);
    std::unordered_set<ParameterNameVector*, decltype(parameterHash), decltype(parameterEqual)> parameters(0, parameterHash, parameterEqual);
    std::unordered_set<BlockInfo*, decltype(blockHash), decltype(blockEqual)> scopes(0, blockHash, blockEqual);
    std::vector<InterpretedCodeBlock*> pending{ this };
    while (!pending.empty()) {
        auto* block = pending.back();
        pending.pop_back();
        if (block->body().m_identifierInfos.size()) {
            auto entry = identifiers.insert(&block->body().m_identifierInfos);
            if (!entry.second)
                block->body().m_identifierInfos.shareBufferWith(**entry.first);
        }
        if (block->body().m_parameterNames.size()) {
            auto entry = parameters.insert(&block->body().m_parameterNames);
            if (!entry.second)
                block->body().m_parameterNames.shareBufferWith(**entry.first);
        }
        for (size_t i = 0; i < block->blockInfosLength(); ++i) {
            auto* info = block->blockInfos()[i];
            if (info->isGenericBlockInfo())
                continue;
            auto entry = scopes.insert(info);
            if (!entry.second && *entry.first != info) {
                (*entry.first)->markShared();
                block->blockInfos()[i] = *entry.first;
            }
        }
        if (block->hasChildren()) {
            for (size_t i = 0; i < block->children().size(); ++i)
                pending.push_back(block->childBlockAt(i));
        }
    }
}

size_t InterpretedCodeBlock::findVarName(const AtomicString& name)
{
    auto map = identifierInfoMap();
    if (UNLIKELY(map)) {
        auto index = map->find(name);
        return index.valueOr(SIZE_MAX);
    }

    const auto& v = this->body().m_identifierInfos;
    size_t size = v.size();

    if (LIKELY(size <= 12)) {
        size_t idx = SIZE_MAX;
        switch (size) {
        case 12:
            if (v[11].m_name == name) {
                idx = 11;
            }
            FALLTHROUGH;
#define TEST_ONCE(n)                                      \
    case n:                                               \
        if (idx == SIZE_MAX && v[n - 1].m_name == name) { \
            idx = n - 1;                                  \
        }                                                 \
        FALLTHROUGH;
            TEST_ONCE(11)
            TEST_ONCE(10)
            TEST_ONCE(9)
            TEST_ONCE(8)
            TEST_ONCE(7)
            TEST_ONCE(6)
            TEST_ONCE(5)
            TEST_ONCE(4)
            TEST_ONCE(3)
            TEST_ONCE(2)
            TEST_ONCE(1)
#undef TEST_ONCE
        case 0:
            break;
        default:
            ASSERT_NOT_REACHED();
        }

        return idx;
    } else {
        for (size_t i = 0; i < size; i++) {
            if (v[i].m_name == name) {
                return i;
            }
        }
        return SIZE_MAX;
    }
}

bool InterpretedCodeBlock::hasExplicitArgumentsBinding(LexicalBlockIndex blockIndex)
{
    AtomicString name = context()->staticStrings().arguments;
    if (std::get<0>(findNameWithinBlock(blockIndex, name))) {
        return true;
    }

    if (blockIndex < metadata().m_functionBodyBlockIndex) {
        return isParameterName(name);
    }

    size_t idx = findVarName(name);
    return idx != SIZE_MAX && identifierInfos()[idx].m_isExplicitlyDeclaredOrParameterName;
}

} // namespace Escargot
