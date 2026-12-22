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
#include "ByteCode.h"
#include "heap/Heap.h"
#include "ByteCodeInterpreter.h"
#include "runtime/Context.h"
#include "runtime/VMInstance.h"
#if defined(ESCARGOT_V8_COMPAT)
#include "runtime/V8HostHooks.h"
#endif
#include "parser/Lexer.h"
#include "parser/ScriptParser.h"
#include "parser/ast/AST.h"
#include "parser/esprima_cpp/esprima.h"

namespace Escargot {

const char* typeofKindName(TypeofKind kind)
{
    static const char* const names[] = { "number", "string", "undefined", "object", "function", "boolean", "symbol", "bigint" };
    static_assert(sizeof(names) / sizeof(names[0]) == static_cast<size_t>(TypeofKind::Count), "missing typeof name");
    return names[static_cast<size_t>(kind)];
}

OpcodeTable g_opcodeTable;
#ifndef NDEBUG
// Represent start code position which is used for bytecode dump
static MAY_THREAD_LOCAL size_t g_dumpCodeStartPosition;
#endif

#ifndef NDEBUG
void ByteCode::dumpCode(const uint8_t* byteCodeStart, const size_t endPos)
{
    // set the start code position
    g_dumpCodeStartPosition = (size_t)byteCodeStart;

    size_t curPos = 0;
    while (curPos < endPos) {
        ByteCode* curCode = (ByteCode*)(byteCodeStart + curPos);

        printf("%zu\t\t", curPos);

        const char* opcodeName = nullptr;
        switch (curCode->m_orgOpcode) {
#define RETURN_BYTECODE_NAME(name)           \
    case name##Opcode:                       \
        static_cast<name*>(curCode)->dump(); \
        opcodeName = #name;                  \
        break;
            FOR_EACH_BYTECODE(RETURN_BYTECODE_NAME)
#undef RETURN_BYTECODE_NAME
        default:
            ASSERT_UNREACHABLE();
        }

        printf(" | %s ", opcodeName);
        printf("(line: %zu:%zu)\n", curCode->m_loc.line, curCode->m_loc.column);

        if (curCode->m_orgOpcode == ExecutionPauseOpcode) {
            if (static_cast<ExecutionPause*>(curCode)->m_reason == ExecutionPause::Yield) {
                curPos += static_cast<ExecutionPause*>(curCode)->m_yieldData.m_tailDataLength;
            } else if (static_cast<ExecutionPause*>(curCode)->m_reason == ExecutionPause::Await) {
                curPos += static_cast<ExecutionPause*>(curCode)->m_awaitData.m_tailDataLength;
            } else if (static_cast<ExecutionPause*>(curCode)->m_reason == ExecutionPause::GeneratorsInitialize) {
                curPos += static_cast<ExecutionPause*>(curCode)->m_asyncGeneratorInitializeData.m_tailDataLength;
            } else {
                ASSERT_NOT_REACHED();
            }
        } else if (curCode->m_orgOpcode == FinalizeDisposableOpcode) {
            curPos += static_cast<FinalizeDisposable*>(curCode)->m_tailDataLength;
        } else if (curCode->m_orgOpcode == SwitchOnInt32Opcode) {
            curPos += static_cast<SwitchOnInt32*>(curCode)->tailDataLength();
        } else if (curCode->m_orgOpcode == SwitchOnValueOpcode) {
            curPos += static_cast<SwitchOnValue*>(curCode)->tailDataLength();
        }

        curPos += byteCodeLengths[curCode->m_orgOpcode];
    }
}

size_t ByteCode::dumpJumpPosition(size_t pos)
{
    ASSERT(!!g_dumpCodeStartPosition && pos > g_dumpCodeStartPosition);
    return (pos - g_dumpCodeStartPosition);
}

void GetGlobalVariable::dump()
{
    printf("get global variable r%u <- global.%s", m_registerIndex, m_slot->m_propertyName.string()->toUTF8StringData().data());
}

void TypeofGlobalVariable::dump()
{
    printf("typeof global variable r%u <- typeof global.%s", m_registerIndex, m_slot->m_propertyName.string()->toUTF8StringData().data());
}

void SetGlobalVariable::dump()
{
    printf("set global variable global.%s <- r%u", m_slot->m_propertyName.string()->toUTF8StringData().data(), m_registerIndex);
}

void SwitchOnValue::dump()
{
    printf("switch on value r%u (%u slots, default %zu)", m_discriminantIndex, m_capacity, dumpJumpPosition(m_defaultPosition));
}
#endif

SwitchOnValue::KeyKind SwitchOnValue::classifyKey(Value& key)
{
    if (key.isInt32()) {
        return KeyKindInt32;
    }
    if (key.isNumber()) {
        const double d = key.asNumber();
        int32_t asInt32;
        // isInt32ConvertibleDouble rejects -0, which is still strict-equal to 0
        if (Value::isInt32ConvertibleDouble(d, asInt32) || (d == 0.0)) {
            key = Value(asInt32);
            return KeyKindInt32;
        }
        return KeyKindDouble;
    }
    if (key.isString()) {
        return KeyKindString;
    }
    if (key.isBoolean()) {
        return key.asBoolean() ? KeyKindTrue : KeyKindFalse;
    }
    if (key.isNull()) {
        return KeyKindNull;
    }
    if (key.isUndefined()) {
        return KeyKindUndefined;
    }
    return KeyKindUnsupported;
}

uint32_t SwitchOnValue::hashKey(KeyKind kind, const Value& key)
{
    switch (kind) {
    case KeyKindInt32: {
        // murmur3 finalizer
        uint32_t h = static_cast<uint32_t>(key.asInt32());
        h ^= h >> 16;
        h *= 0x85ebca6bu;
        h ^= h >> 13;
        return h;
    }
    case KeyKindDouble: {
        const uint64_t bits = bitwise_cast<uint64_t>(key.asNumber());
        return static_cast<uint32_t>(bits) ^ static_cast<uint32_t>(bits >> 32);
    }
    case KeyKindString:
        return static_cast<uint32_t>(key.asString()->hashValue());
    default:
        return static_cast<uint32_t>(kind) * 0x9e3779b9u;
    }
}

bool SwitchOnValue::keyEquals(KeyKind kind, const Value& a, const Value& b)
{
    switch (kind) {
    case KeyKindInt32:
        return a.asInt32() == b.asInt32();
    case KeyKindDouble:
        // NaN never reaches the table, so bit patterns and numeric equality agree
        return a.asNumber() == b.asNumber();
    case KeyKindString: {
        String* left = a.asString();
        String* right = b.asString();
        return (left == right) || left->equals(right);
    }
    default:
        // the kind alone identifies true, false, null and undefined
        return true;
    }
}

size_t SwitchOnValue::find(const Value& discriminant) const
{
    Value key = discriminant;
    const KeyKind kind = classifyKey(key);
    if (UNLIKELY(kind == KeyKindUnsupported)) {
        return SIZE_MAX;
    }

    const uint32_t mask = m_capacity - 1;
    uint32_t index = hashKey(kind, key) & mask;
    const SwitchOnValueEntry* entries = table();
    while (entries[index].m_keyKind != KeyKindEmpty) {
        if ((entries[index].m_keyKind == static_cast<uint32_t>(kind)) && keyEquals(kind, entries[index].m_key, key)) {
            return entries[index].m_position;
        }
        index = (index + 1) & mask;
    }
    return SIZE_MAX;
}

size_t SwitchOnValue::insert(KeyKind kind, const Value& key)
{
    ASSERT(kind != KeyKindEmpty && kind != KeyKindUnsupported);

    const uint32_t mask = m_capacity - 1;
    uint32_t index = hashKey(kind, key) & mask;
    SwitchOnValueEntry* entries = table();
    while (entries[index].m_keyKind != KeyKindEmpty) {
        if ((entries[index].m_keyKind == static_cast<uint32_t>(kind)) && keyEquals(kind, entries[index].m_key, key)) {
            return SIZE_MAX;
        }
        index = (index + 1) & mask;
    }

    entries[index].m_keyKind = kind;
    entries[index].m_key = key;
    entries[index].m_position = SIZE_MAX;
    return index;
}

ByteCodeBlock::ByteCodeBlock()
    : m_shouldClearStack(false)
    , m_isOwnerMayFreed(false)
    , m_needsExtendedExecutionState(false)
    , m_isAccounted(false)
    , m_isInParameterScope(false)
    , m_requiredOperandRegisterNumber(2)
    , m_requiredTotalRegisterNumber(0)
    , m_lastUsedGcEpoch(ThreadLocal::gcEpoch())
    , m_survivalCount(0)
    , m_parameterCodeEnd(0)
    , m_codeBlock(nullptr)
    , m_vm(nullptr)
    , m_locData(nullptr)
{
    // This constructor is used to allocate a ByteCodeBlock on the stack
}

// Returns the owner CodeBlock of a dying block if it may still be dereferenced, and
// nothing if it may not.
//
// m_codeBlock is a weak reference: the mark procedure of this kind stops tracing it
// as soon as the block becomes garbage (see getValidValueInByteCodeBlock), so the
// CodeBlock is no longer guaranteed to be alive here. It cannot have died *before* this
// block -- a marked block always marks its owner, so the owner survives every
// collection the block survives -- but both of them may be dying in the collection that
// is sweeping us right now, and the heap block holding the CodeBlock may already have
// been reclaimed as a whole by that same collection.
//
// The mark bits of the last collection are still valid while its sweep runs, so an
// unmarked CodeBlock means "already dead" (as does a CodeBlock whose heap block is
// gone, which GC_base() reports as not being a heap object any more). The remaining
// case -- a reclaimed slot that has been handed out again and marked since -- is ruled
// out by the back pointer comparison in the caller: nothing live can point at a block
// that is being reclaimed, so a foreign object cannot point back at us. Reading the
// back pointer of such an object stays inside its heap block, so it is harmless.
static Optional<InterpretedCodeBlock*> touchableOwnerCodeBlockOf(ByteCodeBlock* block)
{
    Optional<InterpretedCodeBlock*> codeBlock = block->codeBlock();
#ifdef ESCARGOT_DEBUGGER
    // in debugger builds this GC kind is not used at all (see operator new): the block
    // is a normally traced object and the cleanup runs as its finalizer, and the
    // collector keeps everything reachable from an object with a pending finalizer
    // alive for that cycle, so the owner is always valid here
    return codeBlock;
#else
    if (!codeBlock || !isMarkedHeapObject(codeBlock.value())) {
        return nullptr;
    }
    return codeBlock;
#endif
}

void ByteCodeBlock::clearByteCodeBlock(void* obj, void* cd)
{
    ByteCodeBlock* self = (ByteCodeBlock*)obj;

    // the VMInstance is taken from the cached back pointer instead of
    // m_codeBlock->context()->vmInstance(): the CodeBlock may already be gone (see
    // touchableOwnerCodeBlockOf), while the VMInstance outlives all of its bytecode.
    // m_vm is only empty for the stack allocated block used while generating bytecode,
    // which never reaches the GC
    Optional<VMInstance*> vm = self->m_vm;
    if (vm && !vm->isFinalized()) {
        Optional<InterpretedCodeBlock*> codeBlock = touchableOwnerCodeBlockOf(self);
        if (codeBlock) {
#ifdef ESCARGOT_DEBUGGER
            Optional<Debugger*> debugger = codeBlock->context()->debugger();
            if (debugger && codeBlock->markDebugging()) {
                debugger->byteCodeReleaseNotification(self);
            }
#endif
            // disconnect the reference from the owner CodeBlock: it is not traced from
            // this block any more (and not traced from the CodeBlock either while a
            // pruning cycle is in progress), so the mutator must never get to see a
            // pointer to the memory we are about to release.
            // the CodeBlock may already own a freshly compiled block, and it may not
            // even be our CodeBlock any more (see touchableOwnerCodeBlockOf), so only
            // clear the field if it really still points at us
            if (codeBlock->byteCodeBlock() == self) {
                codeBlock->incrementPruningCount();
                codeBlock->discardByteCode();
            }
        }

        const size_t accountedByteCodeSize = self->m_isAccounted ? self->m_code.size() : 0;
        ASSERT(vm->compiledByteCodeSize() >= accountedByteCodeSize);
        vm->compiledByteCodeSize() -= accountedByteCodeSize;
        const size_t accountedNativeSize = self->m_isAccounted ? self->nativeStorageSize() : 0;
        ASSERT(vm->compiledByteCodeMemorySize() >= accountedNativeSize);
        vm->compiledByteCodeMemorySize() -= accountedNativeSize;
    }

    if (self->m_locData) {
        delete self->m_locData.value();
        self->m_locData.reset();
    }

    self->m_code.clear();
    self->m_numeralLiteralData.clear();
    self->m_jumpFlowRecordData.clear();
}

int ByteCodeBlock::clearByteCodeBlockFromDisclaimGC(void* obj)
{
#ifdef GC_DEBUG
    obj = GC_USR_PTR_FROM_BASE(obj);
#endif
    ByteCodeBlock* self = (ByteCodeBlock*)obj;
    // m_vm also serves as the alive mark for this proc; see the comment on it in
    // ByteCode.h for why
    if (!self->m_vm) {
        // already freed
        return 0;
    }
    clearByteCodeBlock(obj, nullptr);
    return 0;
}

ByteCodeBlock::ByteCodeBlock(InterpretedCodeBlock* codeBlock)
    : m_shouldClearStack(false)
    , m_isOwnerMayFreed(false)
    , m_needsExtendedExecutionState(false)
    , m_isAccounted(false)
    , m_isInParameterScope(false)
    , m_requiredOperandRegisterNumber(2)
    , m_requiredTotalRegisterNumber(0)
    , m_lastUsedGcEpoch(ThreadLocal::gcEpoch())
    , m_survivalCount(0)
    , m_parameterCodeEnd(0)
    , m_codeBlock(codeBlock)
    , m_vm(codeBlock->context()->vmInstance())
{
#ifdef ESCARGOT_DEBUGGER
    GC_REGISTER_FINALIZER_NO_ORDER(this, clearByteCodeBlock, nullptr, nullptr, nullptr);
#endif
}

size_t ByteCodeBlock::nativeStorageSize() const
{
    size_t size = m_code.capacity()
        + m_numeralLiteralData.capacity() * sizeof(Value)
        + m_jumpFlowRecordData.capacity() * sizeof(JumpFlowRecord);
    if (m_locData) {
        size += sizeof(ByteCodeCompressedLOCData) + m_locData->deltas.capacity();
    }
    return size;
}

void ByteCodeBlock::accountCompiledByteCodeSize()
{
    ASSERT(!m_isAccounted);
    ASSERT(m_vm.hasValue() && m_vm.value() == m_codeBlock->context()->vmInstance());
    m_isAccounted = true;
    // use the cached back pointer, the same one clearByteCodeBlock() subtracts through
    auto& currentCodeSizeTotal = m_vm->compiledByteCodeSize();
    ASSERT(currentCodeSizeTotal < std::numeric_limits<size_t>::max() - m_code.size());
    currentCodeSizeTotal += m_code.size();
    const size_t nativeSize = nativeStorageSize();
    auto& currentNativeSizeTotal = m_vm->compiledByteCodeMemorySize();
    ASSERT(currentNativeSizeTotal <= std::numeric_limits<size_t>::max() - nativeSize);
    currentNativeSizeTotal += nativeSize;
    // Generation and cache loading disable GC while their AST and temporary
    // data are live. Charge native storage now; a later compilation or external
    // allocation can collect after these temporary references are released.
    if (m_vm->optimizeForSize()) {
        m_vm->accountExternalAllocation(nativeSize);
    }
#if defined(ESCARGOT_V8_COMPAT)
    V8HostHooks::byteCodeCompiled(this);
#endif
}

void* ByteCodeBlock::operator new(size_t size)
{
#ifdef ESCARGOT_DEBUGGER
    return GC_MALLOC(size);
#else
    return CustomAllocator<ByteCodeBlock>().allocate(1);
#endif
}

void ByteCodeBlock::fillLOCData(Context* context, ByteCodeLOCData* locData)
{
    ASSERT(!!locData && locData->size() == 0);

    if (m_codeBlock->src().length() == 0) {
        // prevent infinate fillLOCData if m_locData.size() == 0 in here
        locData->push_back(std::make_pair(SIZE_MAX, SIZE_MAX));
        return;
    }

    ByteCodeGenerator::collectByteCodeLOCData(context, m_codeBlock, locData);

    // prevent infinate fillLOCData if m_locData.size() == 0 in here
    locData->push_back(std::make_pair(SIZE_MAX, SIZE_MAX));
}

static inline void encodeULEB128(uint32_t value, std::vector<uint8_t>& dst)
{
    do {
        uint8_t byte = value & 0x7F;
        value >>= 7;
        if (value != 0) {
            byte |= 0x80;
        }
        dst.push_back(byte);
    } while (value != 0);
}

static inline void encodeSLEB128(int32_t value, std::vector<uint8_t>& dst)
{
    bool more = true;
    do {
        uint8_t byte = value & 0x7F;
        value >>= 7;
        if ((value == 0 && (byte & 0x40) == 0) || (value == -1 && (byte & 0x40) != 0)) {
            more = false;
        } else {
            byte |= 0x80;
        }
        dst.push_back(byte);
    } while (more);
}

static inline uint32_t decodeULEB128(const uint8_t*& ptr)
{
    uint32_t result = 0;
    uint32_t shift = 0;
    while (true) {
        uint8_t byte = *ptr++;
        result |= (byte & 0x7F) << shift;
        if ((byte & 0x80) == 0) {
            break;
        }
        shift += 7;
    }
    return result;
}

static inline int32_t decodeSLEB128(const uint8_t*& ptr)
{
    int32_t result = 0;
    uint32_t shift = 0;
    uint8_t byte;
    while (true) {
        byte = *ptr++;
        result |= (byte & 0x7F) << shift;
        shift += 7;
        if ((byte & 0x80) == 0) {
            break;
        }
    }
    if ((shift < 32) && (byte & 0x40)) {
        result |= static_cast<int32_t>(~0U << shift);
    }
    return result;
}

ExtendedNodeLOC ByteCodeBlock::computeNodeLOCFromByteCode(Context* c, size_t codePosition, InterpretedCodeBlock* cb, ByteCodeLOCData*)
{
    if (codePosition == SIZE_MAX) {
        return ExtendedNodeLOC(SIZE_MAX, SIZE_MAX, SIZE_MAX);
    }
    if (m_locData && m_locData->cachedCodePosition == codePosition) {
        return m_locData->cachedLocation;
    }

    if (!m_locData) {
        ByteCodeLOCData tempLocData;
        fillLOCData(c, &tempLocData);

        std::sort(tempLocData.begin(), tempLocData.end(), [](const std::pair<size_t, size_t>& a, const std::pair<size_t, size_t>& b) {
            return a.first < b.first;
        });

        ByteCodeCompressedLOCData* compressed = new ByteCodeCompressedLOCData();
        size_t lastBytecode = 0;
        size_t lastSource = 0;
        for (size_t i = 0; i < tempLocData.size(); i++) {
            size_t curBytecode = tempLocData[i].first;
            size_t curSource = tempLocData[i].second;

            if (curBytecode == SIZE_MAX || curSource == SIZE_MAX) {
                encodeULEB128(0xFFFFFFFF, compressed->deltas);
                continue;
            }

            size_t diffBytecode = curBytecode - lastBytecode;
            int32_t diffSource = static_cast<int32_t>(curSource) - static_cast<int32_t>(lastSource);

            encodeULEB128(static_cast<uint32_t>(diffBytecode), compressed->deltas);
            encodeSLEB128(diffSource, compressed->deltas);

            lastBytecode = curBytecode;
            lastSource = curSource;
        }
        m_locData = compressed;
        if (m_isAccounted) {
            const size_t locationSize = sizeof(ByteCodeCompressedLOCData) + compressed->deltas.capacity();
            ASSERT(m_vm && !m_vm->isFinalized());
            auto& currentNativeSizeTotal = m_vm->compiledByteCodeMemorySize();
            ASSERT(currentNativeSizeTotal <= std::numeric_limits<size_t>::max() - locationSize);
            currentNativeSizeTotal += locationSize;
            // Record pressure without collecting while the location is in use.
            if (m_vm->optimizeForSize()) {
                m_vm->accountExternalAllocation(locationSize);
            }
        }
    }

    size_t index = SIZE_MAX;
    size_t curBytecode = 0;
    size_t curSource = 0;
    size_t bestSource = SIZE_MAX;

    const uint8_t* ptr = m_locData.value()->deltas.data();
    const uint8_t* end = ptr + m_locData.value()->deltas.size();

    while (ptr < end) {
        uint32_t deltaBytecode = decodeULEB128(ptr);
        if (deltaBytecode == 0xFFFFFFFF) {
            continue;
        }
        int32_t deltaSource = decodeSLEB128(ptr);

        curBytecode += deltaBytecode;
        curSource += deltaSource;

        if (curBytecode == codePosition) {
            index = curSource;
            break;
        } else if (curBytecode < codePosition) {
            bestSource = curSource;
        } else {
            index = bestSource;
            break;
        }
    }
    if (index == SIZE_MAX && bestSource != SIZE_MAX) {
        index = bestSource;
    }

    if (index == SIZE_MAX) {
        if (m_locData.value()->deltas.empty()) {
            index = cb->functionStart().index;
        } else {
            return ExtendedNodeLOC(SIZE_MAX, SIZE_MAX, SIZE_MAX);
        }
    }

    size_t indexRelatedWithScript = 0;
    if (index == SIZE_MAX) {
        indexRelatedWithScript = cb->functionStart().index;
    } else {
        ASSERT(index >= cb->functionStart().index);
        indexRelatedWithScript = index;
    }
    index -= cb->functionStart().index;

    auto result = computeNodeLOC(cb->src(), cb->functionStart(), index);
    result.index = indexRelatedWithScript;
    m_locData->cachedCodePosition = codePosition;
    m_locData->cachedLocation = result;

    return result;
}

ExtendedNodeLOC ByteCodeBlock::computeNodeLOC(SourceRange src, ExtendedNodeLOC sourceElementStart, size_t index)
{
    size_t line = sourceElementStart.line;
    size_t column = sourceElementStart.column;
    size_t limit = std::min(index, src.length());
    constexpr size_t windowLength = 1024;
    char16_t buffer[windowLength];
    bool skipLineFeed = false;
    for (size_t offset = 0; offset < limit; offset += windowLength) {
        size_t count = std::min(windowLength, limit - offset);
        src.source->copyUTF16(src.start + offset, count, buffer);
        for (size_t i = 0; i < count; i++) {
            char16_t c = buffer[i];
            if (skipLineFeed && c == 10) {
                skipLineFeed = false;
                continue;
            }
            skipLineFeed = false;
            column++;
            if (EscargotLexer::isLineTerminator(c)) {
                skipLineFeed = c == 13;
                line++;
                column = 1;
            }
        }
    }

    // subtract `originSourceLineOffset` for line offset
    ASSERT(line > codeBlock()->script()->originSourceLineOffset());
    line -= codeBlock()->script()->originSourceLineOffset();

    return ExtendedNodeLOC(line, column, index);
}

void ByteCodeBlock::initFunctionDeclarationWithinBlock(ByteCodeGenerateContext* context, void* bi, Node* node)
{
    InterpretedCodeBlock* codeBlock = context->m_codeBlock;
    if (!codeBlock->hasChildren()) {
        return;
    }

    ASSERT(!!bi);
    InterpretedCodeBlock::BlockInfo* blockInfo = reinterpret_cast<InterpretedCodeBlock::BlockInfo*>(bi);
    InterpretedCodeBlockVector& childrenVector = codeBlock->children();
    for (size_t i = 0; i < childrenVector.size(); i++) {
        InterpretedCodeBlock* child = childrenVector[i];
        if (child->isFunctionDeclaration() && child->lexicalBlockIndexFunctionLocatedIn() == context->m_lexicalBlockIndex) {
            IdentifierNode* id = new (alloca(sizeof(IdentifierNode))) IdentifierNode(child->functionName());
            id->m_loc = node->m_loc;

            // add useless register for don't ruin script result
            // because script or eval result is final value of first register
            // eg) function foo() {} -> result should be `undefined` not `function foo`
            context->getRegister();

            auto dstIndex = id->getRegister(this, context);
            pushCode(CreateFunction(ByteCodeLOC(node->m_loc.index), dstIndex, SIZE_MAX, child), context, node->m_loc.index);

            // We would not use InitializeByName where `global + eval`
            // ex) eval("delete f; function f() {}")
            if (codeBlock->isStrict() || !codeBlock->isEvalCode() || codeBlock->isEvalCodeInFunction()) {
                context->m_isFunctionDeclarationBindingInitialization = true;
            }

            for (size_t i = 0; i < blockInfo->identifiers().size(); i++) {
                if (blockInfo->identifiers()[i].m_name == child->functionName()) {
                    context->m_isLexicallyDeclaredBindingInitialization = true;
                    break;
                }
            }

            id->generateStoreByteCode(this, context, dstIndex, true);
            context->giveUpRegister();

            context->giveUpRegister(); // give up useless register
        }
    }
}

static TryStatementNode::TryStatementByteCodeContext initUsingBlock(ByteCodeBlock* byteCodeBlock, ByteCodeGenerateContext* context, size_t loc, InterpretedCodeBlock::BlockInfo* bi, size_t reg)
{
    TryStatementNode::TryStatementByteCodeContext tryCtx;
    byteCodeBlock->pushCode(LoadLiteral(ByteCodeLOC(loc), reg, Value()), context, SIZE_MAX);
    BlockStatementNode fakeNode(nullptr);
    fakeNode.m_loc.index = loc;
    TryStatementNode::generateTryStatementStartByteCode(byteCodeBlock, context, &fakeNode, tryCtx);

    return tryCtx;
}

static void finalizeUsingBlock(ByteCodeBlock* byteCodeBlock, ByteCodeGenerateContext* context, size_t loc, InterpretedCodeBlock::BlockInfo* blockInfo, size_t reg, size_t tryStartPos)
{
    TryStatementNode::TryStatementByteCodeContext tryCtx;
    tryCtx.tryStartPosition = tryStartPos;
    BlockStatementNode fakeNode(nullptr);
    fakeNode.m_loc.index = loc;
    TryStatementNode::generateTryStatementBodyEndByteCode(byteCodeBlock, context, &fakeNode, tryCtx);
    TryStatementNode::generateTryFinalizerStatementStartByteCode(byteCodeBlock, context, &fakeNode, tryCtx, true);

    const auto& ids = blockInfo->identifiers();
    for (size_t i = 0; i < ids.size(); i++) {
        if (ids[i].m_isUsing) {
            size_t tailDataLength = context->m_recursiveStatementStack.size() * (sizeof(ByteCodeGenerateContext::RecursiveStatementKind) + sizeof(size_t));
            byteCodeBlock->pushCode(FinalizeDisposable(ByteCodeLOC(SIZE_MAX), reg, tailDataLength), context, SIZE_MAX);
            break;
        }
    }

    TryStatementNode::generateTryFinalizerStatementEndByteCode(byteCodeBlock, context, &fakeNode, tryCtx, true);

    context->giveUpRegister();
}


ByteCodeBlock::ByteCodeLexicalBlockContext ByteCodeBlock::pushLexicalBlock(ByteCodeGenerateContext* context, void* bi, Node* node, bool initFunctionDeclarationInside, bool initUsingBlockInside)
{
    ASSERT(!!bi);
    InterpretedCodeBlock::BlockInfo* blockInfo = reinterpret_cast<InterpretedCodeBlock::BlockInfo*>(bi);

    ByteCodeBlock::ByteCodeLexicalBlockContext ctx;
    ctx.loc = node->m_loc.index;
    ctx.blockInfo = bi;
#if defined(ENABLE_TCO)
    ctx.tcoDisabledBefore = context->m_tcoDisabled;
#endif
    ctx.lexicallyDeclaredNamesCount = context->m_lexicallyDeclaredNames->size();

    if (blockInfo->shouldAllocateEnvironment()) {
        ctx.lexicalBlockSetupStartPosition = currentCodeSize();
        context->m_recursiveStatementStack.push_back(std::make_pair(ByteCodeGenerateContext::Block, ctx.lexicalBlockSetupStartPosition));
        this->pushCode(BlockOperation(ByteCodeLOC(node->m_loc.index), blockInfo), context, SIZE_MAX);
        context->m_needsExtendedExecutionState = true;
    }

    if (initUsingBlockInside) {
        const auto& ids = blockInfo->identifiers();
        for (size_t i = 0; i < ids.size(); i++) {
            if (ids[i].m_isUsing) {
#if defined(ENABLE_TCO)
                // disable tco since meet using statement
                context->m_tcoDisabled = true;
#endif
                // don't use reg0 for Script result
                auto reg = context->getRegister();
                if (reg == 0) {
                    reg = context->getRegister();
                    context->pushRegister(0);
                }
                context->m_disposableRecordRegisterStack->push_back(reg);
                ctx.usingBlockTryStartPosition = initUsingBlock(this, context, ctx.loc, blockInfo, context->m_disposableRecordRegisterStack->back()).tryStartPosition;
                break;
            }
        }
    }

    if (initFunctionDeclarationInside) {
        initFunctionDeclarationWithinBlock(context, blockInfo, node);
    }
    ctx.lexicalBlockStartPosition = currentCodeSize();
    return ctx;
}

void ByteCodeBlock::finalizeLexicalBlock(ByteCodeGenerateContext* context, const ByteCodeBlock::ByteCodeLexicalBlockContext& ctx)
{
    InterpretedCodeBlock::BlockInfo* blockInfo = reinterpret_cast<InterpretedCodeBlock::BlockInfo*>(ctx.blockInfo);

#if defined(ENABLE_TCO)
    context->m_tcoDisabled = ctx.tcoDisabledBefore;
#endif
    context->m_lexicallyDeclaredNames->resize(ctx.lexicallyDeclaredNamesCount);

    if (ctx.usingBlockTryStartPosition != SIZE_MAX) {
        const auto& ids = blockInfo->identifiers();
        for (size_t i = 0; i < ids.size(); i++) {
            if (ids[i].m_isUsing) {
                finalizeUsingBlock(this, context, ctx.loc, blockInfo, context->m_disposableRecordRegisterStack->back(), ctx.usingBlockTryStartPosition);
                context->m_disposableRecordRegisterStack->pop_back();
                break;
            }
        }
    }

    if (ctx.lexicalBlockSetupStartPosition == SIZE_MAX) {
        return;
    }

    if (ctx.lexicalBlockStartPosition != SIZE_MAX) {
        context->registerJumpPositionsToComplexCase(ctx.lexicalBlockStartPosition);
    }

    this->pushCode(CloseLexicalEnvironment(ByteCodeLOC(SIZE_MAX)), context, SIZE_MAX);
    this->peekCode<BlockOperation>(ctx.lexicalBlockSetupStartPosition)->m_blockEndPosition = this->currentCodeSize();
    context->m_recursiveStatementStack.pop_back();
}

void ByteCodeBlock::pushPauseStatementExtraData(ByteCodeGenerateContext* context)
{
    if (context->m_recursiveStatementStack.size()) {
        size_t startSize = m_code.size();
        size_t tailDataLength = context->m_recursiveStatementStack.size() * (sizeof(ByteCodeGenerateContext::RecursiveStatementKind) + sizeof(size_t));
        m_code.resizeFitWithUninitializedValues(startSize + tailDataLength);

        auto* codeAddr = m_code.data();
        auto iter = context->m_recursiveStatementStack.begin();
        size_t pos = startSize;
        while (iter != context->m_recursiveStatementStack.end()) {
            new (codeAddr + pos) size_t(iter->first);
            pos += sizeof(ByteCodeGenerateContext::RecursiveStatementKind);
            new (codeAddr + pos) size_t(iter->second);
            pos += sizeof(size_t);
            iter++;
        }

        ASSERT(tailDataLength == (pos - startSize));
    }
}

void* GetObjectInlineCacheSimpleCaseData::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::GetObjectInlineCacheSimpleCaseData))) {
        GC_word bitmap[(sizeof(GetObjectInlineCacheSimpleCaseData) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        for (size_t i = 0; i < inlineBufferSize; i++) {
            GC_set_bit(bitmap, offsetof(GetObjectInlineCacheSimpleCaseData, m_cachedStructures) / 4 + i);
            GC_set_bit(bitmap, offsetof(GetObjectInlineCacheSimpleCaseData, m_cachedProtoStructures) / 4 + i);
        }
        GC_set_bit(bitmap, offsetof(GetObjectInlineCacheSimpleCaseData, m_propertyName) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::GetObjectInlineCacheSimpleCaseData, size, bitmap, sizeof(GetObjectInlineCacheSimpleCaseData) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::GetObjectInlineCacheSimpleCaseData, size);
#else
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(GetObjectInlineCacheSimpleCaseData)] = { 0 };
        for (size_t i = 0; i < inlineBufferSize; i++) {
            GC_set_bit(obj_bitmap, GC_WORD_OFFSET(GetObjectInlineCacheSimpleCaseData, m_cachedStructures) + i);
            GC_set_bit(obj_bitmap, GC_WORD_OFFSET(GetObjectInlineCacheSimpleCaseData, m_cachedProtoStructures) + i);
        }
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(GetObjectInlineCacheSimpleCaseData));
        typeInited = true;
    }

    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

void* GetObjectInlineCacheComplexCaseData::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(GetObjectInlineCacheComplexCaseData)] = { 0 };
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(GetObjectInlineCacheComplexCaseData, m_cache));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(GetObjectInlineCacheComplexCaseData));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

void* SetObjectInlineCache::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(SetObjectInlineCache)] = { 0 };
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(SetObjectInlineCache, m_cache));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(SetObjectInlineCache));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}
} // namespace Escargot
