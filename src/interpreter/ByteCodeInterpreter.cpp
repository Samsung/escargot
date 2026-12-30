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
#include "ByteCodeInterpreter.h"
#include "runtime/Global.h"
#include "runtime/Platform.h"
#include "runtime/Environment.h"
#include "runtime/EnvironmentRecord.h"
#include "runtime/FunctionObject.h"
#include "runtime/Context.h"
#include "runtime/SandBox.h"
#include "runtime/GlobalObject.h"
#include "runtime/StringObject.h"
#include "runtime/NumberObject.h"
#include "runtime/BigIntObject.h"
#include "runtime/EnumerateObject.h"
#include "runtime/ErrorObject.h"
#include "runtime/ArrayObject.h"
#include "runtime/SetObject.h"
#include "runtime/TypedArrayObject.h"
#include "runtime/TypedArrayInlines.h"
#include "runtime/VMInstance.h"
#include "runtime/IteratorObject.h"
#include "runtime/GeneratorObject.h"
#include "runtime/ModuleNamespaceObject.h"
#include "runtime/ExtendedNativeFunctionObject.h"
#include "runtime/ScriptFunctionObject.h"
#include "runtime/ScriptArrowFunctionObject.h"
#include "runtime/ScriptVirtualArrowFunctionObject.h"
#include "runtime/ScriptClassConstructorFunctionObject.h"
#include "runtime/ScriptClassMethodFunctionObject.h"
#include "runtime/ScriptGeneratorFunctionObject.h"
#include "runtime/ScriptAsyncFunctionObject.h"
#include "runtime/ScriptAsyncGeneratorFunctionObject.h"
#include "runtime/DisposableObject.h"
#include "parser/Script.h"
#include "parser/ScriptParser.h"
#include "CheckedArithmetic.h"

#if defined(ENABLE_TCO)
#include "runtime/FunctionObjectInlines.h"
#endif

#if defined(ESCARGOT_ARM32_THUMB_DISPATCH)
#if !defined(COMPILER_GCC) || !defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER) || !defined(__thumb2__) || !defined(__ELF__) || !defined(__ARMEL__)
#error "ESCARGOT_ARM32_THUMB_DISPATCH requires little-endian GCC Thumb-2 ELF output"
#endif
// The compiler launcher verifies this marker before removing dispatch ORs.
// Keep markers out of the hot path: even an empty inline asm changes GCC's
// computed-goto duplication decisions.
asm(".pushsection .escargot.thumb_dispatch,\"\",%progbits\n"
    ".ascii \"ESCARGOT_THUMB_DISPATCH_V1\"\n"
    ".popsection\n");
#endif

#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER) && !defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER_INIT_WITH_NULL)
extern "C" void* escargotOpcodeTableBootstrap __attribute__((visibility("hidden")));
#endif

namespace Escargot {

class ControlFlowRecordStackUnwindGuard {
public:
    explicit ControlFlowRecordStackUnwindGuard(ControlFlowRecordStack* stack)
        : m_stack(stack)
        , m_depth(stack->size())
    {
    }

    ~ControlFlowRecordStackUnwindGuard()
    {
        // Suspended interpreters return normally and keep their active nodes.
        // An escaping exception abandons this scope and all scopes inside it.
#if __cplusplus >= 201703L
        if (std::uncaught_exceptions()) {
#else
        if (std::uncaught_exception()) {
#endif
            m_stack->clearToDepth(m_depth);
        }
    }

private:
    ControlFlowRecordStack* m_stack;
    size_t m_depth;
};

#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
// r15/x27 is callee-saved. Restore the caller's value on every return and
// exception path, while -ffixed-* keeps the interpreter compiler off it.
class CageBaseRegisterScope {
public:
    CageBaseRegisterScope()
    {
        const uintptr_t base = ThreadLocal::cageBase();
#if defined(CPU_X86_64)
        asm volatile("mov %%r15, %0" : "=r"(m_previous));
        asm volatile("mov %0, %%r15" : : "r"(base));
#elif defined(CPU_ARM64)
        asm volatile("mov %0, x27" : "=r"(m_previous));
        asm volatile("mov x27, %0" : : "r"(base));
#endif
    }

    ~CageBaseRegisterScope()
    {
#if defined(CPU_X86_64)
        asm volatile("mov %0, %%r15" : : "r"(m_previous));
#elif defined(CPU_ARM64)
        asm volatile("mov x27, %0" : : "r"(m_previous));
#endif
    }

private:
#if defined(CPU_ARM64)
    // volatile: otherwise GCC keeps the saved value in x24 for the whole of
    // interpret(), one callee-saved register fewer for the opcode handlers.
    // A stack slot costs one store at entry and one load per exit instead.
    // x86-64 already spills it, and forcing the slot there only reshuffles
    // the handlers' register allocation.
    volatile uintptr_t m_previous;
#else
    uintptr_t m_previous;
#endif
};

static ALWAYS_INLINE uintptr_t interpreterCageBase()
{
#if defined(CPU_X86_64)
    register uintptr_t base asm("r15");
#elif defined(CPU_ARM64)
    register uintptr_t base asm("x27");
#endif
    // Bind the operand to the reserved register so address calculations can
    // use it directly. Keep the read after CageBaseRegisterScope sets it.
    asm volatile("" : "=r"(base));
    return base;
}
#endif

// Inline-cache structures belong to the same cage as the receiver.
// Compare their offsets without reconstructing a full pointer.
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
using InterpreterStructureKey = uint32_t;
#else
using InterpreterStructureKey = const ObjectStructure*;
#endif

static ALWAYS_INLINE InterpreterStructureKey cachedStructureKey(const ObjectStructure* structure)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(structure));
#else
    return structure;
#endif
}

static ALWAYS_INLINE InterpreterStructureKey cachedCompactStructureKey(const GetObjectInlineCacheStructure& structure)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return structure.compressedPayload();
#else
    return structure.get().unwrap();
#endif
}

template <typename T>
static ALWAYS_INLINE Optional<T*> interpreterPointer(const CompressiblePointer<T>& pointer)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return pointer.getWithBase(interpreterCageBase());
#else
    return pointer.get();
#endif
}

static ALWAYS_INLINE ObjectStructurePropertyName interpreterPropertyName(const CompressibleObjectStructurePropertyName& name)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return name.getWithBase(interpreterCageBase());
#else
    return name.get();
#endif
}

static ALWAYS_INLINE InterpretedCodeBlock* interpreterCodeBlock(ScriptFunctionObject* function)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return function->interpretedCodeBlockWithBase(interpreterCageBase());
#else
    return function->interpretedCodeBlock();
#endif
}

static ALWAYS_INLINE Optional<ByteCodeBlock*> interpreterByteCodeBlock(InterpretedCodeBlock* block)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return block->byteCodeBlockWithBase(interpreterCageBase());
#else
    return block->byteCodeBlock();
#endif
}

template <typename Values>
static ALWAYS_INLINE auto interpreterPropertySlot(Values& values, size_t index) -> decltype(values[index])
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return values.atWithBase(index, interpreterCageBase());
#else
    return values[index];
#endif
}

#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
static ALWAYS_INLINE ObjectPropertyValue* interpreterArrayData(uint32_t offset)
{
    // Fast Array buffers have no tag bit. Offset one is their non-fast
    // sentinel; the caller also excludes empty buffers via the length check.
    ASSERT(offset > 1 && !(offset & 1));
    return reinterpret_cast<ObjectPropertyValue*>(interpreterCageBase() + offset);
}
#endif

static ALWAYS_INLINE void interpreterStore(ObjectPropertyValue& slot, const Value& value)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    if (LIKELY(value.isInt32())) {
        // Rebuild the known Int32 so the generic encoder's number/tag tests
        // fold away. Large Int32 values still use its boxed-number fallback.
        slot.assignWithBase(Value(value.asInt32()), interpreterCageBase());
    } else {
        slot.assignWithBase(value, interpreterCageBase());
    }
#else
    slot = value;
#endif
}

// IC chains are constructed using Object's ordinary internal prototype,
// after excluding objects with custom prototype behavior.
static ALWAYS_INLINE Optional<Object*> interpreterOrdinaryPrototype(ExecutionState& state, Object* object)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return object->rawInternalPrototypeObjectWithBase(interpreterCageBase());
#else
    return object->Object::getPrototypeObject(state);
#endif
}

static ALWAYS_INLINE Optional<Object*> interpreterPrototype(ExecutionState& state, Object* object)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    return object->getPrototypeObjectWithBase(state, interpreterCageBase());
#else
    return object->getPrototypeObject(state);
#endif
}

template <const bool shouldTreatEmptyAsUndefined = false, const bool checkEmpty = true>
static ALWAYS_INLINE Value interpreterValue(const ObjectPropertyValue& encoded)
{
    if (!checkEmpty) {
        ASSERT(!encoded.isEmpty());
    }
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    // Most inline-cache reads are SMIs. Touch the reserved base register only
    // for a slot that actually contains a heap offset.
    const int32_t raw = encoded.compressedPayload();
    if (LIKELY(raw & EncodedValueImpl::kSmiTag)) {
        return Value(raw >> 1);
    }
    if (UNLIKELY(static_cast<uint32_t>(raw) <= ValueLast)) {
        return encoded.toValueWithBase<shouldTreatEmptyAsUndefined, checkEmpty>(0);
    }
    return encoded.toValueWithBase<shouldTreatEmptyAsUndefined, checkEmpty>(interpreterCageBase());
#else
    return encoded.toValue<shouldTreatEmptyAsUndefined, checkEmpty>();
#endif
}

#define ADD_PROGRAM_COUNTER(CodeType) programCounter += sizeof(CodeType);

ALWAYS_INLINE size_t jumpTo(uint8_t* codeBuffer, const size_t jumpPosition)
{
    return (size_t)&codeBuffer[jumpPosition];
}

#if defined(ENABLE_EXTENDED_API)
template <typename T>
class ExecutionStateVariableChanger {
public:
    ExecutionStateVariableChanger(ExecutionState& state, T changer)
        : m_state(state)
        , m_changer(changer)
    {
        m_changer(m_state, true);
    }
    ~ExecutionStateVariableChanger()
    {
        m_changer(m_state, false);
    }

private:
    ExecutionState& m_state;
    T m_changer;
};
#endif


OpcodeTable::OpcodeTable()
{
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
    // Dummy bytecode execution to initialize the OpcodeTable.
    ExecutionState state;
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER_INIT_WITH_NULL)
    size_t dummyCode = 0;
#else
    size_t dummyCode = reinterpret_cast<size_t>(escargotOpcodeTableBootstrap);
#endif
    Interpreter::interpret(&state, nullptr, reinterpret_cast<size_t>(&dummyCode), nullptr);
#if defined(ESCARGOT_ARM32_THUMB_DISPATCH)
    // ByteCode::assignOpcodeInAddress() and changeOpcode() copy these entries
    // verbatim. Tag every target before the constructor returns, including the
    // reverse map used by the code cache. Keep this outside interpret() so its
    // dispatch layout is unchanged.
#if defined(ENABLE_CODE_CACHE)
    m_opcodeMap.clear();
#endif
    for (size_t i = 0; i < OpcodeKindEnd; ++i) {
        m_addressTable[i] = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(m_addressTable[i]) | 1);
#if defined(ENABLE_CODE_CACHE)
        m_opcodeMap.insert(std::make_pair(m_addressTable[i], i));
#endif
    }
#endif
#endif
}


static bool matchesTypeof(const Value& value, TypeofKind kind)
{
    switch (kind) {
    case TypeofKind::Number:
        return value.isNumber();
    case TypeofKind::String:
        return value.isString();
    case TypeofKind::Undefined:
        return value.isUndefined() || (value.isObject() && value.asObject()->isHTMLDDA());
    case TypeofKind::Object:
        return value.isNull() || (value.isObject() && !value.asObject()->isHTMLDDA() && !value.asObject()->isCallable());
    case TypeofKind::Function:
        return value.isObject() && !value.asObject()->isHTMLDDA() && value.asObject()->isCallable();
    case TypeofKind::Boolean:
        return value.isBoolean();
    case TypeofKind::Symbol:
        return value.isSymbol();
    case TypeofKind::BigInt:
        return value.isBigInt();
    default:
        ASSERT_NOT_REACHED();
        return false;
    }
}

class InterpreterSlowPath {
public:
    static ALWAYS_INLINE InterpreterStructureKey structureKey(const Object* object)
    {
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
        ASSERT(object->m_structure);
        return object->m_structure.compressedPayload();
#else
        return object->structure();
#endif
    }

    static ALWAYS_INLINE bool matchesSetCacheEntry(ExecutionState& state, Object* object, const SetObjectInlineCacheData& entry)
    {
        ASSERT(entry.m_cachedhiddenClassChainLength);
        if (structureKey(object) != cachedStructureKey(entry.m_cachedHiddenClassChainData[0])) {
            return false;
        }
        for (size_t i = 1; i < entry.m_cachedhiddenClassChainLength; i++) {
            auto prototype = interpreterOrdinaryPrototype(state, object);
            if (!prototype || structureKey(prototype.value()) != cachedStructureKey(entry.m_cachedHiddenClassChainData[i])) {
                return false;
            }
            object = prototype.value();
        }
        // An addition must match the chain through its null prototype.
        return !entry.m_isTransition || !interpreterOrdinaryPrototype(state, object);
    }

    static ALWAYS_INLINE void applySetCacheTransition(Object* object, const SetObjectInlineCacheData& entry, const Value& value)
    {
        ASSERT(entry.m_isTransition);
        ObjectStructure* previousStructure = object->m_structure;
        size_t previousPropertyCount = previousStructure->propertyCount();
        object->m_structure = entry.m_cachedHiddenClassChainData[entry.m_cachedhiddenClassChainLength];
        ASSERT(object->m_structure->propertyCount() == previousPropertyCount + 1);
        object->addValueForNewProperty(previousStructure, previousPropertyCount, entry.m_cachedIndex, value);
    }

    static ALWAYS_INLINE Optional<LexicalEnvironment*> outerEnvironment(ScriptFunctionObject* function)
    {
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
        return function->outerEnvironmentWithBase(interpreterCageBase());
#else
        return function->outerEnvironment();
#endif
    }

    // Records where `state` is executing. ExecutionState::m_programCounter has exactly one
    // reader, SandBox::createStackTrace, so it only has to be current when control is about
    // to leave the interpreter for something that can throw or run script. Interpreter::interpret
    // therefore keeps its program counter (and `state` itself) in registers and never hands out
    // their addresses -- that is what used to pin both to the stack and cost every opcode a
    // store plus a reload after every call. The copy is refreshed at the entry of each
    // out-of-line slow path instead, and in interpret() itself only before the few inline
    // operations that can throw or call out.
    static ALWAYS_INLINE void publishProgramCounter(ExecutionState& state, size_t programCounter)
    {
        state.m_programCounter = programCounter;
    }

    static ALWAYS_INLINE void publishProgramCounter(ExecutionState& state, const ByteCode* code)
    {
        state.m_programCounter = reinterpret_cast<size_t>(code);
    }

    // What a slow path that runs a nested Interpreter::interpret hands back. interpret() must
    // not expose its locals by reference (see publishProgramCounter), so the ExecutionState to
    // carry on with -- a different one once a paused generator or async body has been resumed --
    // and the program counter to carry on at come back by value, together with the value
    // interpret() has to return instead when it is not empty.
    struct Continuation {
        ExecutionState* state;
        size_t programCounter;
        Value value;

        static Continuation resumeAt(ExecutionState* state, size_t programCounter)
        {
            return Continuation{ state, programCounter, Value(Value::EmptyValue) };
        }

        static Continuation returnValue(ExecutionState* state, const Value& value)
        {
            ASSERT(!value.isEmpty());
            return Continuation{ state, 0, value };
        }
    };

#if defined(ENABLE_TCO)
    // Likewise for a tail call the fast path can take: the ExecutionState the callee runs in
    // (replaced only under ENABLE_TCO_DEBUG), the callee's ByteCodeBlock -- interpret()
    // continues at its first instruction -- and the callee's this value, empty when the call
    // has to take the slow path instead.
    struct TailCallPreparation {
        ExecutionState* state;
        ByteCodeBlock* byteCodeBlock;
        Value thisValue;
    };
#endif


    static Value loadByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, ByteCodeBlock* byteCodeBlock, size_t programCounter, bool throwException = true, Value* receiver = nullptr);
    static EnvironmentRecord* getBindedEnvironmentRecordByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, ByteCodeBlock* byteCodeBlock, size_t programCounter, Value& bindedValue);
    static void storeByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, const Value& value, ByteCodeBlock* byteCodeBlock, size_t programCounter);
    static void initializeByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, bool isLexicallyDeclaredName, const Value& value, size_t programCounter);
    static void resolveNameAddress(ExecutionState& state, ResolveNameAddress* code, Value* registerFile, ByteCodeBlock* byteCodeBlock);
    static void storeByNameWithAddress(ExecutionState& state, StoreByNameWithAddress* code, Value* registerFile);

    static Value plusSlowCase(ExecutionState& state, const Value& a, const Value& b, size_t programCounter);
    static ALWAYS_INLINE void updatePlusSpecialization(BinaryPlus* code, bool numbers, bool strings)
    {
        // Count non-int32 generic entries, including initial specialization.
        // Steady-state int32/number/string execution does not write profiling data.
        // Once the budget is exhausted, use the generic handler without retagging.
        constexpr ByteCodeRegisterIndex specializationLimit = 8;
        if (code->m_extraData < specializationLimit) {
            ++code->m_extraData;
            Opcode opcode = BinaryPlusOpcode;
            if (code->m_extraData < specializationLimit) {
                if (numbers) {
                    opcode = BinaryPlusNumberOpcode;
                } else if (strings) {
                    opcode = BinaryPlusStringOpcode;
                }
            }
            // Retag before any user code can recursively execute this site.
            code->changeOpcode(opcode);
        }
    }
    template <typename BinaryOperation>
    static ALWAYS_INLINE void updateArithmeticSpecialization(BinaryOperation* code, bool numbers, Opcode numberOpcode)
    {
        // Count non-int32 generic entries, including initial specialization.
        // Steady-state int32 and specialized number paths do not update the budget.
        constexpr ByteCodeRegisterIndex specializationLimit = 8;
        if (code->m_extraData < specializationLimit) {
            ++code->m_extraData;
            if (numbers && code->m_extraData < specializationLimit) {
                code->changeOpcode(numberOpcode);
            }
        }
    }

    static Value minusSlowCase(ExecutionState& state, const Value& a, const Value& b, size_t programCounter);
    static Value multiplySlowCase(ExecutionState& state, const Value& a, const Value& b, size_t programCounter);
    static Value divisionSlowCase(ExecutionState& state, const Value& a, const Value& b, size_t programCounter);
    static Value unaryMinusSlowCase(ExecutionState& state, const Value& a, size_t programCounter);
    static Value modOperation(ExecutionState& state, const Value& left, const Value& right, size_t programCounter);
    static Value exponentialOperation(ExecutionState& state, const Value& left, const Value& right, size_t programCounter);
    static void instanceOfOperation(ExecutionState& state, BinaryInstanceOfOperation* code, Value* registerFile, ByteCodeBlock* block);
    static bool tryInstanceOfInlineCache(ExecutionState& state, BinaryInstanceOfOperation* code, Object* C, const Value& lhs, bool& result);
    static void deleteOperation(ExecutionState& state, LexicalEnvironment* env, UnaryDelete* code, Value* registerFile, ByteCodeBlock* byteCodeBlock);
    static void templateOperation(ExecutionState& state, TemplateOperation* code, Value* registerFile);
    static Value bitwiseOperationSlowCase(ExecutionState& state, const Value& a, const Value& b, Interpreter::BitwiseOperationKind kind, size_t programCounter);
    static Value bitwiseNotOperationSlowCase(ExecutionState& state, const Value& a, size_t programCounter);
    static Value shiftOperationSlowCase(ExecutionState& state, const Value& a, const Value& b, Interpreter::ShiftOperationKind kind, size_t programCounter);

    // http://www.ecma-international.org/ecma-262/5.1/#sec-11.8.5
    static bool abstractLeftIsLessThanRight(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter);
    static bool abstractLeftIsLessThanEqualRight(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter);

    static void getObjectPrecomputedCaseOperation(ExecutionState& state, GetObjectPreComputedCase* code, Value* registerFile, ByteCodeBlock* block, unsigned firstCacheIndex);
    static void setObjectPreComputedCaseOperation(ExecutionState& state, const Value& willBeObject, const Value& value, SetObjectPreComputedCase* code, ByteCodeBlock* block);
    static bool cacheTypedArrayLength(ExecutionState& state, GetObjectPreComputedCase* code, Object* receiver, ByteCodeBlock* block);
    static bool tryGetCachedTypedArrayLength(ExecutionState& state, GetObjectPreComputedCase* code, const Value& receiver, Value& result);
    static void getLengthSlow(ExecutionState& state, GetObjectPreComputedCase* code, const Value& receiver, Value& result, ByteCodeBlock* block);

    static Object* fastToObject(ExecutionState& state, const Value& obj, size_t programCounter);

    template <bool canReturnUndefined>
    static Value getGlobalVariable(ExecutionState& state, GetGlobalVariable* code);
    template <bool canReturnUndefined>
    static Value getGlobalVariableSlowCase(ExecutionState& state, GlobalObject* globalObject, GlobalVariableAccessCacheItem* slot, const ByteCode* code);
    static void setGlobalVariableSlowCase(ExecutionState& state, Object* go, GlobalVariableAccessCacheItem* slot, const Value& value, ByteCodeBlock* block, size_t programCounter);
    static void initializeGlobalVariable(ExecutionState& state, InitializeGlobalVariable* code, const Value& value);

    static Continuation tryOperation(ExecutionState* state, size_t programCounter, ByteCodeBlock* byteCodeBlock, Value* registerFile);

    static void createObjectOperation(ExecutionState& state, CreateObject* createObject, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static void createObjectPrepareOperation(ExecutionState& state, CreateObjectPrepare* createObject, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static void createOnlyKeyValueObjectOperation(ExecutionState& state, CreateOnlyKeyValueObject* code, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static void createArrayOperation(ExecutionState& state, CreateArray* createArray, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static void createFunctionOperation(ExecutionState& state, CreateFunction* createFunction, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static ArrayObject* createRestElementOperation(ExecutionState& state, ByteCodeBlock* byteCodeBlock, size_t programCounter);
    static void initializeClassOperation(ExecutionState& state, InitializeClass* code, Value* registerFile, ByteCodeBlock* byteCodeBlock);
    static void superOperation(ExecutionState& state, SuperReference* code, Value* registerFile);
    static void complexSetObjectOperation(ExecutionState& state, ComplexSetObjectOperation* code, Value* registerFile, ByteCodeBlock* byteCodeBlock);
    static void complexGetObjectOperation(ExecutionState& state, ComplexGetObjectOperation* code, Value* registerFile, ByteCodeBlock* byteCodeBlock);
    static Continuation openLexicalEnvironment(ExecutionState* state, size_t programCounter, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static Continuation blockOperation(ExecutionState* state, BlockOperation* code, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static void replaceBlockLexicalEnvironmentOperation(ExecutionState& state, size_t programCounter, ByteCodeBlock* byteCodeBlock);
    static void binaryInOperation(ExecutionState& state, BinaryInOperation* code, Value* registerFile);
    static Value constructOperation(ExecutionState& state, const Value& constructor, const size_t argc, Value* argv, size_t programCounter);
    static void callFunctionComplexCase(ExecutionState& state, CallComplexCase* code, Value* registerFile, ByteCodeBlock* byteCodeBlock);
    static void spreadFunctionArguments(ExecutionState& state, const Value* argv, const size_t argc, ValueVector& argVector, size_t programCounter);
    static void spreadSoleIterableArgument(ExecutionState& state, const Value& source, ValueVector& argVector);

    static void createEnumerateObject(ExecutionState& state, CreateEnumerateObject* code, Value* registerFile);
    static size_t checkLastEnumerateKey(ExecutionState& state, CheckLastEnumerateKey* code, uint8_t* codeBuffer, size_t programCounter, Value* registerFile);
    static void markEnumerateKey(ExecutionState& state, MarkEnumerateKey* code, Value* registerFile);

    static void executionPauseOperation(ExecutionState& state, Value* registerFile, size_t programCounter, uint8_t* codeBuffer);
    static Continuation executionResumeOperation(ExecutionState* state, size_t programCounter, ByteCodeBlock* byteCodeBlock);

    static void metaPropertyOperation(ExecutionState& state, MetaPropertyOperation* code, ByteCodeBlock* byteCodeBlock, Value* registerFile);

    static void objectDefineOwnPropertyOperation(ExecutionState& state, ObjectDefineOwnPropertyOperation* code, Value* registerFile);
    static void objectDefineOwnPropertyWithNameOperation(ExecutionState& state, ObjectDefineOwnPropertyWithNameOperation* code, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static void arrayDefineOwnPropertyOperation(ExecutionState& state, ArrayDefineOwnPropertyOperation* code, Value* registerFile);
    static void arrayDefineOwnPropertyBySpreadElementOperation(ExecutionState& state, ArrayDefineOwnPropertyBySpreadElementOperation* code, Value* registerFile);
    static void createSpreadArrayObject(ExecutionState& state, CreateSpreadArrayObject* code, Value* registerFile);
    static void createArrayFromIterable(ExecutionState& state, CreateArrayFromIterable* code, Value* registerFile);
    static void defineObjectGetterSetter(ExecutionState& state, ObjectDefineGetterSetter* code, ByteCodeBlock* byteCodeBlock, Value* registerFile);
    static Value incrementOperation(ExecutionState& state, const Value& value, size_t programCounter);
    static Value decrementOperation(ExecutionState& state, const Value& value, size_t programCounter);

    static void getObjectOpcodeSlowCase(ExecutionState& state, GetObject* code, Value* registerFile);
    static void setObjectOpcodeSlowCase(ExecutionState& state, SetObjectOperation* code, Value* registerFile);

    static String* typeofValue(ExecutionState& state, const Value& val);
    static void unaryTypeof(ExecutionState& state, UnaryTypeof* code, Value* registerFile, ByteCodeBlock* byteCodeBlock);

    static void iteratorBindValueSlowCase(ExecutionState& state, IteratorBindValue* code, Value* registerFile);
    static size_t iteratorOperation(ExecutionState& state, size_t programCounter, Value* registerFile, uint8_t* codeBuffer);
    static void getMethodOperation(ExecutionState& state, size_t programCounter, Value* registerFile);
    static Object* restBindOperation(ExecutionState& state, IteratorRecord* iteratorRecord, size_t programCounter);

    static size_t taggedTemplateOperation(ExecutionState& state, size_t programCounter, Value* registerFile, uint8_t* codeBuffer, ByteCodeBlock* byteCodeBlock);

    static void ensureArgumentsObjectOperation(ExecutionState& state, ByteCodeBlock* byteCodeBlock, Value* registerFile, size_t programCounter);

    static void loadArgumentsElementOperation(ExecutionState& state, ByteCodeBlock* byteCodeBlock, LoadArgumentsElement* code, Value* registerFile);

    static int evaluateImportWithOperation(ExecutionState& state, const Value& options);

    static size_t initializeDisposable(ExecutionState& state, Value* registerFile, size_t programCounter);
    // Returns the program counter to continue at, or nothing once the function has been paused on an await.
    static Optional<size_t> finalizeDisposable(ExecutionState& state, Value* registerFile, size_t programCounter, ByteCodeBlock* byteCodeBlock);

    static size_t setExecutionStateInStrictModeOperation(ExecutionState& state, Value* registerFile, size_t programCounter);

#if defined(ENABLE_TCO)
    static Value tailRecursionSlowCase(ExecutionState& state, TailRecursion* code, ByteCodeBlock* byteCodeBlock, const Value& callee, Value* registerFile);
    static TailCallPreparation prepareTailCallOptimization(ExecutionState* state, TailCall* code, ScriptFunctionObject* callee, ByteCodeBlock* callerByteBlock, size_t programCounter, const Value* registerFile);
    static Value tailCallSlowCase(ExecutionState& state, TailCall* code, const Value& callee, Value* registerFile);
#if defined(ENABLE_TCO_DEBUG)
    static ExecutionState* createExecutionStateForTailCall(ExecutionState* state, ScriptFunctionObject* callee, ByteCodeBlock* callerByteBlock);
#endif
#endif

private:
    static bool abstractLeftIsLessThanRightSlowCase(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter);
    static bool abstractLeftIsLessThanEqualRightSlowCase(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter);
    static void setObjectPreComputedCaseOperationSlowCase(ExecutionState& state, Object* originalObject, const Value& value, SetObjectPreComputedCase* code, ByteCodeBlock* block);
    static void setObjectPreComputedCaseOperationCacheMiss(ExecutionState& state, Object* obj, const Value& willBeObject, const Value& value, SetObjectPreComputedCase* code, ByteCodeBlock* block);
    static void defineObjectGetterSetterOperation(ExecutionState& state, ObjectDefineGetterSetter* code, ByteCodeBlock* byteCodeBlock, Value* registerFile, Object* object);
    static void updateObjectGetterSetterFunctionName(ExecutionState& state, FunctionObject* fn, Value propertyName, bool isGetter);
    static Value incrementOperationSlowCase(ExecutionState& state, const Value& value, size_t programCounter);
    static Value decrementOperationSlowCase(ExecutionState& state, const Value& value, size_t programCounter);
    static FunctionEnvironmentRecord* findNearestFunctionEnvironmentRecord(ExecutionState& state, ExecutionState*& es);
};

ALWAYS_INLINE bool InterpreterSlowPath::tryInstanceOfInlineCache(ExecutionState& state, BinaryInstanceOfOperation* code, Object* C, const Value& lhs, bool& result)
{
    Object* cur = C;
    for (size_t i = 0; i < code->m_cachedHasInstanceChainLength; i++) {
        if (UNLIKELY(!cur || structureKey(cur) != cachedStructureKey(code->m_cachedHasInstanceChain[i]))) {
            return false;
        }
        cur = interpreterOrdinaryPrototype(state, cur).unwrap();
    }
    if (UNLIKELY(cur != state.context()->globalObject()->functionPrototype())) {
        return false;
    }

    if (!lhs.isObject()) {
        result = false;
        return true;
    }

    Value prototype;
    if (LIKELY(code->m_canReadPrototypeDirectly)) {
        prototype = interpreterValue(interpreterPropertySlot(C->m_values, code->m_cachedPrototypeIndex));
        if (UNLIKELY(prototype.isEmpty())) {
            state.m_programCounter = reinterpret_cast<size_t>(code);
            prototype = VMInstance::functionPrototypeNativeGetter(state, C, Value(C), interpreterPropertySlot(C->m_values, code->m_cachedPrototypeIndex));
        }
    } else {
        state.m_programCounter = reinterpret_cast<size_t>(code);
        prototype = C->getOwnNonPlainDataPropertyUtilForObject(state, code->m_cachedPrototypeIndex, Value(C));
    }
    if (UNLIKELY(!prototype.isObject())) {
        state.m_programCounter = reinterpret_cast<size_t>(code);
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::InstanceOf_InvalidPrototypeProperty);
    }

    Object* target = prototype.asObject();
    Object* chainObject = lhs.asObject();
    while (true) {
        if (UNLIKELY(chainObject->isProxyObject())) {
            state.m_programCounter = reinterpret_cast<size_t>(code);
        }
        Object* next = chainObject->getPrototypeObject(state);
        if (next == target) {
            result = true;
            return true;
        }
        if (!next) {
            result = false;
            return true;
        }
        chainObject = next;
    }
}

// The usual chain is the TypedArray, its concrete prototype, and the shared
// prototype that owns the getter. Each link and the getter can be replaced.
NEVER_INLINE bool InterpreterSlowPath::cacheTypedArrayLength(ExecutionState& state, GetObjectPreComputedCase* code, Object* obj, ByteCodeBlock* block)
{
    const ObjectStructurePropertyName name(state.context()->staticStrings().length);
    if (UNLIKELY(obj->structure()->findProperty(name).first != SIZE_MAX)) {
        return false;
    }
    auto prototype = interpreterOrdinaryPrototype(state, obj);
    if (UNLIKELY(!prototype || !prototype->isTypedArrayPrototypeObject()
                 || prototype->structure()->findProperty(name).first != SIZE_MAX)) {
        return false;
    }
    auto holder = interpreterOrdinaryPrototype(state, prototype.value());
    if (UNLIKELY(!holder || !holder->isInlineCacheable())) {
        return false;
    }
    const auto property = holder->structure()->findProperty(name);
    if (UNLIKELY(property.first == SIZE_MAX || !property.second->isAccessorProperty())) {
        return false;
    }
    const Value accessor = interpreterValue(interpreterPropertySlot(holder->m_values, property.first));
    auto* getterSetter = accessor.asPointerValue()->asJSGetterSetter();
    if (UNLIKELY(!getterSetter->hasGetter())) {
        return false;
    }
    const Value getter = getterSetter->getter();
    if (UNLIKELY(!getter.isObject() || !getter.asObject()->isNativeFunctionObject()
                 || getter.asObject()->asNativeFunctionObject()->nativeCodeBlock()->nativeFunction() != TypedArrayObject::builtinLengthGetter)) {
        return false;
    }

    TypedArrayLengthInlineCache* cache;
    if (code->m_inlineCacheMode == GetObjectPreComputedCase::TypedArrayLength) {
        cache = code->m_typedArrayLengthInlineCache;
    } else {
        cache = new TypedArrayLengthInlineCache();
        block->m_otherLiteralData.push_back(cache);
        code->m_typedArrayLengthInlineCache = cache;
        code->m_inlineCacheMode = GetObjectPreComputedCase::TypedArrayLength;
    }
    cache->m_receiverStructure = obj->structure();
    cache->m_prototypeStructure = prototype->structure();
    cache->m_holderStructure = holder->structure();
    cache->m_accessor = getterSetter;
    cache->m_index = property.first;
    cache->m_receiverStructure->markReferencedByInlineCache();
    cache->m_prototypeStructure->markReferencedByInlineCache();
    cache->m_holderStructure->markReferencedByInlineCache();
    return true;
}

ALWAYS_INLINE bool InterpreterSlowPath::tryGetCachedTypedArrayLength(ExecutionState& state, GetObjectPreComputedCase* code, const Value& receiver, Value& result)
{
    if (UNLIKELY(!receiver.isObject() || !receiver.asObject()->isTypedArrayObject())) {
        return false;
    }
    auto* obj = receiver.asObject();
    const auto* cache = code->m_typedArrayLengthInlineCache;
    if (UNLIKELY(obj->structure() != cache->m_receiverStructure)) {
        return false;
    }
    auto prototype = interpreterOrdinaryPrototype(state, obj);
    if (UNLIKELY(!prototype || prototype->structure() != cache->m_prototypeStructure)) {
        return false;
    }
    auto holder = interpreterOrdinaryPrototype(state, prototype.value());
    // Accessor values can change without a shape transition.
    if (UNLIKELY(!holder || holder->structure() != cache->m_holderStructure
                 || (interpreterValue<false, false>(interpreterPropertySlot(holder->m_values, cache->m_index)) != Value(cache->m_accessor)))) {
        return false;
    }
    auto* array = obj->asTypedArrayObject();
    result = UNLIKELY(array->buffer()->isDetachedBuffer()) ? Value(0) : Value(array->arrayLength());
    return true;
}

NEVER_INLINE void InterpreterSlowPath::getLengthSlow(ExecutionState& state, GetObjectPreComputedCase* code, const Value& receiver, Value& result, ByteCodeBlock* block)
{
    publishProgramCounter(state, code);
    Object* object = fastToObject(state, receiver, reinterpret_cast<size_t>(code));
    if (object->isTypedArrayObject() && cacheTypedArrayLength(state, code, object, block)) {
        auto* array = object->asTypedArrayObject();
        result = UNLIKELY(array->buffer()->isDetachedBuffer()) ? Value(0) : Value(array->arrayLength());
        return;
    }
    result = object->get(state, ObjectPropertyName(state.context()->staticStrings().length)).value(state, receiver);
}

/* Pick the indexed-access opcode specialized for `type`. Element types without one fall back to
   the generic tier, which calls out of line. Kept out of line because each site runs this exactly
   once, when it first sees a TypedArray receiver. */
NEVER_INLINE static Opcode specializedTypedArrayGetOpcode(TypedArrayType type)
{
    switch (type) {
#define RETURN_SPECIALIZED_GET_OPCODE(name) \
    case TypedArrayType::name:              \
        return Opcode::Get##name##ArrayObjectOpcode;
        FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(RETURN_SPECIALIZED_GET_OPCODE)
#undef RETURN_SPECIALIZED_GET_OPCODE
    default:
        return Opcode::GetTypedArrayObjectOpcode;
    }
}

NEVER_INLINE static Opcode specializedTypedArraySetOpcode(TypedArrayType type)
{
    switch (type) {
#define RETURN_SPECIALIZED_SET_OPCODE(name) \
    case TypedArrayType::name:              \
        return Opcode::Set##name##ArrayObjectOperationOpcode;
        FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(RETURN_SPECIALIZED_SET_OPCODE)
#undef RETURN_SPECIALIZED_SET_OPCODE
    default:
        return Opcode::SetTypedArrayObjectOperationOpcode;
    }
}

#if defined(__clang__) && defined(__arm__) && defined(__thumb2__) && defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
#define ESCARGOT_CLANG_THUMB_INTERPRETER
#endif
#if defined(ESCARGOT_ARM32_THUMB_DISPATCH) && defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
#define ESCARGOT_GCC_THUMB_INTERPRETER
#endif

// interpret()'s program counter, held as a pointer. With a size_t the dispatch
// cast `(ByteCode*)programCounter` is a second value that is live across the
// computed-goto edges together with the integer, and GCC cannot coalesce the
// two, so every handler copied the integer into a second register right before
// its indirect jump. The pointer form leaves a single value live there; the
// conversions below keep the handler bodies and the slow-path calls unchanged.
class InterpreterProgramCounter {
public:
    explicit InterpreterProgramCounter(size_t pc)
        : m_code(reinterpret_cast<ByteCode*>(pc))
    {
    }
    template <typename T>
    operator T*() const { return reinterpret_cast<T*>(m_code); }
    operator size_t() const { return reinterpret_cast<size_t>(m_code); }
    InterpreterProgramCounter& operator=(size_t pc)
    {
        m_code = reinterpret_cast<ByteCode*>(pc);
        return *this;
    }
    InterpreterProgramCounter& operator+=(size_t bytes)
    {
        m_code = reinterpret_cast<ByteCode*>(reinterpret_cast<uint8_t*>(m_code) + bytes);
        return *this;
    }
    ByteCode* code() const { return m_code; }

#if defined(ESCARGOT_CLANG_THUMB_INTERPRETER)
    void enterOpcode()
    {
        // Keep addresses used by individual handlers out of the shared
        // dispatch edges. This emits no instructions or memory barrier.
        asm("" : "+r"(m_code));
    }
#endif
#if defined(ESCARGOT_GCC_THUMB_INTERPRETER)
    void prepareNextOpcode()
    {
        // Hide the old literal address from GCC before the writeback load.
        // Otherwise it copies the PC to a temporary register and back.
        asm("" : "+r"(m_code));
    }
#endif
#if defined(ESCARGOT_CLANG_THUMB_INTERPRETER) || defined(ESCARGOT_GCC_THUMB_INTERPRETER)
    template <size_t step>
    void* advanceAndFetch()
    {
        static_assert(step <= 255, "Thumb pre-indexed load offset must fit");
        void* target;
        // Model the read through the next opcode without materializing its
        // address separately. The early clobber keeps target distinct from pc.
        asm("ldr %[target], [%[pc], #%c[step]]!"
            : [target] "=&r"(target), [pc] "+r"(m_code)
            : [step] "I"(step), "m"(*reinterpret_cast<const char (*)[step + sizeof(void*)]>(m_code)));
        return target;
    }
#endif

private:
    ByteCode* m_code;
};

template <bool canReturnUndefined>
ALWAYS_INLINE Value InterpreterSlowPath::getGlobalVariable(ExecutionState& state, GetGlobalVariable* code)
{
    Context* ctx = state.context();
    GlobalObject* globalObject = ctx->globalObject();
    auto* slot = code->m_slot;
    size_t idx = slot->m_lexicalIndexCache;
    if (LIKELY(idx != std::numeric_limits<size_t>::max())) {
        if (LIKELY(ctx->globalDeclarativeStorage()->size() == idx && structureKey(globalObject) == cachedStructureKey(slot->m_cachedStructure))) {
            ASSERT(globalObject->m_values.data() <= slot->m_cachedAddress);
            ASSERT(slot->m_cachedAddress < (globalObject->m_values.data() + globalObject->structure()->propertyCount()));
            return interpreterValue(*((ObjectPropertyValue*)slot->m_cachedAddress));
        }
        if (slot->m_cachedStructure == nullptr) {
            const EncodedValueVectorElement& val = ctx->globalDeclarativeStorage()->at(idx);
            if (UNLIKELY(val.isEmpty())) {
                publishProgramCounter(state, code);
                ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, ctx->globalDeclarativeRecord()->at(idx).m_name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotInitialized);
            }
            return interpreterValue(val);
        }
    }
    return getGlobalVariableSlowCase<canReturnUndefined>(state, globalObject, slot, code);
}

ATTRIBUTE_NO_JUMP_TABLES Value Interpreter::interpret(ExecutionState* state, ByteCodeBlock* byteCodeBlock, size_t entryProgramCounter, Value* registerFile)
{
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
    CageBaseRegisterScope cageBaseRegisterScope;
#endif
    InterpreterProgramCounter programCounter(entryProgramCounter);
// See InterpreterSlowPath::publishProgramCounter: used only in front of the inline operations
// below that can throw or call out; the out-of-line slow paths publish on their own entry.
#define PUBLISH_PROGRAM_COUNTER() InterpreterSlowPath::publishProgramCounter(*state, programCounter.code())

#if defined(ESCARGOT_V8_COMPAT)
#define CHECK_EXECUTION_INTERRUPT()                \
    do {                                           \
        auto* vm = state->context()->vmInstance(); \
        if (UNLIKELY(vm->interruptPending())) {    \
            PUBLISH_PROGRAM_COUNTER();             \
            vm->handleInterrupt(*state);           \
        }                                          \
    } while (0)
#define CHECK_LOOP_INTERRUPT(target)                         \
    do {                                                     \
        if ((target) <= static_cast<size_t>(programCounter)) \
            CHECK_EXECUTION_INTERRUPT();                     \
    } while (0)
    if (byteCodeBlock) {
        state->m_stackReceiver = registerFile + byteCodeBlock->m_requiredOperandRegisterNumber;
        CHECK_EXECUTION_INTERRUPT();
        Optional<SandBox*> entry = state->context()->vmInstance()->currentSandBox();
        if (UNLIKELY(entry && entry->blocksScriptEntry())) {
            PUBLISH_PROGRAM_COUNTER();
            entry->abortScriptEntry(*state);
        }
    }
#else
#define CHECK_EXECUTION_INTERRUPT() ((void)0)
#define CHECK_LOOP_INTERRUPT(target) ((void)0)
#endif
    PUBLISH_PROGRAM_COUNTER();
#ifdef ESCARGOT_DEBUGGER
    try {
#else /* ESCARGOT_DEBUGGER */
    {
#endif /* ESCARGOT_DEBUGGER */
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER_INIT_WITH_NULL)
        if (UNLIKELY((programCounter.code()->m_opcodeInAddress) == NULL)) {
            goto FillOpcodeTableOpcodeLbl;
        }
#endif

#if defined(ESCARGOT_CLANG_THUMB_INTERPRETER)
#define DEFINE_OPCODE(codeName)                         \
    codeName##OpcodeLbl : programCounter.enterOpcode(); \
    __attribute__((unused)) codeName##OpcodeBodyLbl
#else
#define DEFINE_OPCODE(codeName) codeName##OpcodeLbl
#endif
#define DEFINE_DEFAULT
#define NEXT_INSTRUCTION() goto NextInstruction;
#define JUMP_INSTRUCTION(opcode) \
    goto opcode##OpcodeLbl;

    NextInstruction:
        /* Execute first instruction. */
        // With ESCARGOT_ARM32_THUMB_DISPATCH every target already carries the Thumb state bit.
        // The build tool can remove GCC's redundant OR before BX and preserve
        // subsequent code addresses with unreachable space after the branch.
        goto*(programCounter.code()->m_opcodeInAddress);
#else

#define DEFINE_OPCODE(codeName) case codeName##Opcode
#define DEFINE_DEFAULT        \
    default:                  \
        ASSERT_UNREACHABLE(); \
        }
#define NEXT_INSTRUCTION() \
    goto NextInstruction;
#define JUMP_INSTRUCTION(opcode)    \
    currentOpcode = opcode##Opcode; \
    goto NextInstructionWithoutFetchOpcode;

    NextInstruction:
        Opcode currentOpcode = ((ByteCode*)programCounter)->m_opcode;

    NextInstructionWithoutFetchOpcode:
        switch (currentOpcode) {
#endif

// Keep the PC update and opcode fetch together on targets that otherwise
// leave a separate add in the dispatch tail.
#if defined(ESCARGOT_GCC_THUMB_INTERPRETER) || defined(ESCARGOT_CLANG_THUMB_INTERPRETER)
#define ADVANCE_AND_DISPATCH(CodeType)                            \
    do {                                                          \
        goto* programCounter.advanceAndFetch<sizeof(CodeType)>(); \
    } while (false)
#else
#define ADVANCE_AND_DISPATCH(CodeType) \
    do {                               \
        ADD_PROGRAM_COUNTER(CodeType); \
        NEXT_INSTRUCTION();            \
    } while (false)
#endif

        DEFINE_OPCODE(LoadLiteral)
            :
        {
            LoadLiteral* code = (LoadLiteral*)programCounter;
#if defined(ESCARGOT_CLANG_THUMB_INTERPRETER)
            Value* dst = &registerFile[code->m_registerIndex];
            // Prevent indexed stores from splitting the paired Value store.
            asm("" : "+r"(dst));
            *dst = code->m_value;
#else
                registerFile[code->m_registerIndex] = code->m_value;
#endif
#if defined(ESCARGOT_GCC_THUMB_INTERPRETER)
            programCounter.prepareNextOpcode();
#endif
#if defined(ESCARGOT_CLANG_THUMB_INTERPRETER) || defined(ESCARGOT_GCC_THUMB_INTERPRETER)
            goto* programCounter.advanceAndFetch<sizeof(LoadLiteral)>();
#else
                ADVANCE_AND_DISPATCH(LoadLiteral);
#endif
        }

        DEFINE_OPCODE(Move)
            :
        {
            Move* code = (Move*)programCounter;
            ASSERT(code->m_registerIndex1 < (byteCodeBlock->m_requiredOperandRegisterNumber + byteCodeBlock->m_codeBlock->totalStackAllocatedVariableSize() + 1));
            ASSERT(!registerFile[code->m_registerIndex0].isEmpty());
#if defined(ESCARGOT_CLANG_THUMB_INTERPRETER)
            Value* dst = &registerFile[code->m_registerIndex1];
            const Value* src = &registerFile[code->m_registerIndex0];
            // Materialize both addresses so the backend can pair the loads
            // and stores. Source and destination may still be the same slot.
            asm("" : "+r"(dst), "+r"(src));
            *dst = *src;
#else
                registerFile[code->m_registerIndex1] = registerFile[code->m_registerIndex0];
#endif
#if defined(ESCARGOT_CLANG_THUMB_INTERPRETER) || defined(ESCARGOT_GCC_THUMB_INTERPRETER)
            goto* programCounter.advanceAndFetch<sizeof(Move)>();
#else
                ADVANCE_AND_DISPATCH(Move);
#endif
        }

        DEFINE_OPCODE(GetGlobalVariable)
            :
        {
            GetGlobalVariable* code = (GetGlobalVariable*)programCounter;
            ASSERT(byteCodeBlock->m_codeBlock->context() == state->context());
            registerFile[code->m_registerIndex] = InterpreterSlowPath::getGlobalVariable<false>(*state, code);
            ADVANCE_AND_DISPATCH(GetGlobalVariable);
        }

        DEFINE_OPCODE(SetGlobalVariable)
            :
        {
            SetGlobalVariable* code = (SetGlobalVariable*)programCounter;
            ASSERT(byteCodeBlock->m_codeBlock->context() == state->context());
            Context* ctx = state->context();
            GlobalObject* globalObject = ctx->globalObject();
            auto slot = code->m_slot;
            auto idx = slot->m_lexicalIndexCache;

            bool isCacheWork = false;
            if (LIKELY(idx != std::numeric_limits<size_t>::max())) {
                if (LIKELY(ctx->globalDeclarativeStorage()->size() == slot->m_lexicalIndexCache && InterpreterSlowPath::structureKey(globalObject) == cachedStructureKey(slot->m_cachedStructure))) {
                    ASSERT(globalObject->m_values.data() <= slot->m_cachedAddress);
                    ASSERT(slot->m_cachedAddress < (globalObject->m_values.data() + globalObject->structure()->propertyCount()));
                    interpreterStore(*((ObjectPropertyValue*)slot->m_cachedAddress), registerFile[code->m_registerIndex]);
                    isCacheWork = true;
                } else if (slot->m_cachedStructure == nullptr) {
                    isCacheWork = true;
                    const auto& record = ctx->globalDeclarativeRecord()->at(idx);
                    auto& storage = ctx->globalDeclarativeStorage()->at(idx);
                    if (UNLIKELY(storage.isEmpty())) {
                        PUBLISH_PROGRAM_COUNTER();
                        ErrorObject::throwBuiltinError(*state, ErrorCode::ReferenceError, record.m_name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotInitialized);
                    }
                    if (UNLIKELY(!record.m_isMutable)) {
                        PUBLISH_PROGRAM_COUNTER();
                        ErrorObject::throwBuiltinError(*state, ErrorCode::TypeError, record.m_name.string(), false, String::emptyString(), ErrorObject::Messages::AssignmentToConstantVariable);
                    }
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
                    interpreterStore(storage, registerFile[code->m_registerIndex]);
#else
                        storage = registerFile[code->m_registerIndex];
#endif
                }
            }

            if (UNLIKELY(!isCacheWork)) {
                InterpreterSlowPath::setGlobalVariableSlowCase(*state, globalObject, slot, registerFile[code->m_registerIndex], byteCodeBlock, programCounter);
            }

            ADVANCE_AND_DISPATCH(SetGlobalVariable);
        }

        DEFINE_OPCODE(BinaryPlus)
            :
        {
        binaryPlusGeneric:
            BinaryPlus* code = (BinaryPlus*)programCounter;
            const Value& v0 = registerFile[code->m_srcIndex0];
            const Value& v1 = registerFile[code->m_srcIndex1];
            Value& ret = registerFile[code->m_dstIndex];
            if (v0.isInt32() && v1.isInt32()) {
                int32_t a = v0.asInt32();
                int32_t b = v1.asInt32();
                int32_t c;
                bool result = ArithmeticOperations<int32_t, int32_t, int32_t>::add(a, b, c);
                if (LIKELY(result)) {
                    ret = Value(c);
                } else {
                    ret = Value(Value::EncodeAsDouble, (double)a + (double)b);
                }
            } else if (v0.isNumber() && v1.isNumber()) {
                InterpreterSlowPath::updatePlusSpecialization(code, true, false);
                ret = Value(Value::EncodeAsDouble, v0.asNumber() + v1.asNumber());
            } else {
                InterpreterSlowPath::updatePlusSpecialization(code, false, v0.isString() && v1.isString());
                ret = InterpreterSlowPath::plusSlowCase(*state, v0, v1, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryPlus);
        }

        DEFINE_OPCODE(BinaryPlusNumber)
            :
        {
            BinaryPlus* code = (BinaryPlus*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (LIKELY(left.isNumber() && right.isNumber())) {
                registerFile[code->m_dstIndex] = Value(Value::EncodeAsDouble, left.asNumber() + right.asNumber());
            } else {
                code->changeOpcode(BinaryPlusOpcode);
                goto binaryPlusGeneric;
            }
            ADVANCE_AND_DISPATCH(BinaryPlus);
        }

        DEFINE_OPCODE(BinaryPlusString)
            :
        {
            BinaryPlus* code = (BinaryPlus*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (LIKELY(left.isString() && right.isString())) {
                // throws RangeError past STRING_MAXIMUM_LENGTH
                PUBLISH_PROGRAM_COUNTER();
                registerFile[code->m_dstIndex] = RopeString::createRopeString(left.asString(), right.asString(), state);
            } else {
                code->changeOpcode(BinaryPlusOpcode);
                goto binaryPlusGeneric;
            }
            ADVANCE_AND_DISPATCH(BinaryPlus);
        }

        DEFINE_OPCODE(BinaryMinus)
            :
        {
        binaryMinusGeneric:
            BinaryMinus* code = (BinaryMinus*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            Value& ret = registerFile[code->m_dstIndex];
            if (left.isInt32() && right.isInt32()) {
                int32_t a = left.asInt32();
                int32_t b = right.asInt32();
                int32_t c;
                bool result = ArithmeticOperations<int32_t, int32_t, int32_t>::sub(a, b, c);
                if (LIKELY(result)) {
                    ret = Value(c);
                } else {
                    ret = Value(Value::EncodeAsDouble, (double)a - (double)b);
                }
            } else if (LIKELY(left.isNumber() && right.isNumber())) {
                InterpreterSlowPath::updateArithmeticSpecialization(code, true, BinaryMinusNumberOpcode);
                ret = Value(Value::EncodeAsDouble, left.asNumber() - right.asNumber());
            } else {
                InterpreterSlowPath::updateArithmeticSpecialization(code, false, BinaryMinusNumberOpcode);
                ret = InterpreterSlowPath::minusSlowCase(*state, left, right, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryMinus);
        }

        DEFINE_OPCODE(BinaryMinusNumber)
            :
        {
            BinaryMinus* code = (BinaryMinus*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (LIKELY(left.isNumber() && right.isNumber())) {
                double leftNumber = UNLIKELY(left.isInt32()) ? left.asInt32() : left.asDouble();
                double rightNumber = UNLIKELY(right.isInt32()) ? right.asInt32() : right.asDouble();
                registerFile[code->m_dstIndex] = Value(Value::EncodeAsDouble, leftNumber - rightNumber);
            } else {
                code->changeOpcode(BinaryMinusOpcode);
                goto binaryMinusGeneric;
            }
            ADVANCE_AND_DISPATCH(BinaryMinus);
        }

        DEFINE_OPCODE(BinaryMultiply)
            :
        {
        binaryMultiplyGeneric:
            BinaryMultiply* code = (BinaryMultiply*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            Value& ret = registerFile[code->m_dstIndex];
            if (left.isInt32() && right.isInt32()) {
                int32_t a = left.asInt32();
                int32_t b = right.asInt32();
                if (UNLIKELY((!a || !b) && (a >> 31 || b >> 31))) { // -1 * 0 should be treated as -0, not +0
                    ret = Value(Value::DoubleToIntConvertibleTestNeeds, left.asNumber() * right.asNumber());
                } else {
                    int32_t c;
                    bool result = ArithmeticOperations<int32_t, int32_t, int32_t>::multiply(a, b, c);
                    if (LIKELY(result)) {
                        ret = Value(c);
                    } else {
                        ret = Value(Value::EncodeAsDouble, a * (double)b);
                    }
                }
            } else if (LIKELY(left.isNumber() && right.isNumber())) {
                InterpreterSlowPath::updateArithmeticSpecialization(code, true, BinaryMultiplyNumberOpcode);
                ret = Value(Value::EncodeAsDouble, left.asNumber() * right.asNumber());
            } else {
                InterpreterSlowPath::updateArithmeticSpecialization(code, false, BinaryMultiplyNumberOpcode);
                ret = InterpreterSlowPath::multiplySlowCase(*state, left, right, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryMultiply);
        }

        DEFINE_OPCODE(BinaryMultiplyNumber)
            :
        {
            BinaryMultiply* code = (BinaryMultiply*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (LIKELY(left.isNumber() && right.isNumber())) {
                double leftNumber = UNLIKELY(left.isInt32()) ? left.asInt32() : left.asDouble();
                double rightNumber = UNLIKELY(right.isInt32()) ? right.asInt32() : right.asDouble();
                registerFile[code->m_dstIndex] = Value(Value::EncodeAsDouble, leftNumber * rightNumber);
            } else {
                code->changeOpcode(BinaryMultiplyOpcode);
                goto binaryMultiplyGeneric;
            }
            ADVANCE_AND_DISPATCH(BinaryMultiply);
        }

        DEFINE_OPCODE(BinaryDivision)
            :
        {
            BinaryDivision* code = (BinaryDivision*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            Value& ret = registerFile[code->m_dstIndex];
            if (LIKELY(left.isNumber() && right.isNumber())) {
                // most cases are double
                ret = Value(Value::EncodeAsDouble, left.asNumber() / right.asNumber());
            } else {
                ret = InterpreterSlowPath::divisionSlowCase(*state, left, right, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryDivision);
        }

        DEFINE_OPCODE(BinaryEqual)
            :
        {
            BinaryEqual* code = (BinaryEqual*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            // loose equality can run ToPrimitive on an object operand
            PUBLISH_PROGRAM_COUNTER();
            registerFile[code->m_dstIndex] = Value(static_cast<bool>(left.abstractEqualsTo(*state, right) ^ code->m_extraData));
            ADVANCE_AND_DISPATCH(BinaryEqual);
        }

        DEFINE_OPCODE(BinaryStrictEqual)
            :
        {
            BinaryStrictEqual* code = (BinaryStrictEqual*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            registerFile[code->m_dstIndex] = Value(static_cast<bool>(left.equalsTo(*state, right) ^ code->m_extraData));
            ADVANCE_AND_DISPATCH(BinaryStrictEqual);
        }

        DEFINE_OPCODE(BinaryLessThan)
            :
        {
            BinaryLessThan* code = (BinaryLessThan*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            registerFile[code->m_dstIndex] = Value(InterpreterSlowPath::abstractLeftIsLessThanRight(*state, left, right, false, programCounter));
            ADVANCE_AND_DISPATCH(BinaryLessThan);
        }

        DEFINE_OPCODE(BinaryLessThanOrEqual)
            :
        {
            BinaryLessThanOrEqual* code = (BinaryLessThanOrEqual*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            registerFile[code->m_dstIndex] = Value(InterpreterSlowPath::abstractLeftIsLessThanEqualRight(*state, left, right, false, programCounter));
            ADVANCE_AND_DISPATCH(BinaryLessThanOrEqual);
        }

        DEFINE_OPCODE(BinaryGreaterThan)
            :
        {
            BinaryGreaterThan* code = (BinaryGreaterThan*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            registerFile[code->m_dstIndex] = Value(InterpreterSlowPath::abstractLeftIsLessThanRight(*state, right, left, true, programCounter));
            ADVANCE_AND_DISPATCH(BinaryGreaterThan);
        }

        DEFINE_OPCODE(BinaryGreaterThanOrEqual)
            :
        {
            BinaryGreaterThanOrEqual* code = (BinaryGreaterThanOrEqual*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            registerFile[code->m_dstIndex] = Value(InterpreterSlowPath::abstractLeftIsLessThanEqualRight(*state, right, left, true, programCounter));
            ADVANCE_AND_DISPATCH(BinaryGreaterThanOrEqual);
        }

        DEFINE_OPCODE(Increment)
            :
        {
            Increment* code = (Increment*)programCounter;
            if (code->m_storeIndex == REGISTER_LIMIT) {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::incrementOperation(*state, registerFile[code->m_srcIndex], programCounter);
            } else {
                // ToNumeric can run valueOf on an object operand
                PUBLISH_PROGRAM_COUNTER();
                registerFile[code->m_dstIndex] = Value(registerFile[code->m_srcIndex].toNumeric(*state).first);
                registerFile[code->m_storeIndex] = InterpreterSlowPath::incrementOperation(*state, registerFile[code->m_dstIndex], programCounter);
            }
            ADVANCE_AND_DISPATCH(Increment);
        }

        DEFINE_OPCODE(Decrement)
            :
        {
            Decrement* code = (Decrement*)programCounter;
            if (code->m_storeIndex == REGISTER_LIMIT) {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::decrementOperation(*state, registerFile[code->m_srcIndex], programCounter);
            } else {
                // ToNumeric can run valueOf on an object operand
                PUBLISH_PROGRAM_COUNTER();
                registerFile[code->m_dstIndex] = Value(registerFile[code->m_srcIndex].toNumeric(*state).first);
                registerFile[code->m_storeIndex] = InterpreterSlowPath::decrementOperation(*state, registerFile[code->m_dstIndex], programCounter);
            }
            ADVANCE_AND_DISPATCH(Decrement);
        }

        DEFINE_OPCODE(UnaryNot)
            :
        {
            UnaryNot* code = (UnaryNot*)programCounter;
            const Value& val = registerFile[code->m_srcIndex];
            registerFile[code->m_dstIndex] = Value(!val.toBoolean());
            ADVANCE_AND_DISPATCH(UnaryNot);
        }

        DEFINE_OPCODE(GetObject)
            :
        {
            GetObject* code = (GetObject*)programCounter;
            const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
            const Value& property = registerFile[code->m_propertyRegisterIndex];
            if (LIKELY(willBeObject.isObject())) {
                Object* obj = willBeObject.asObject();
                // Fast path: only handle UInt32 keys. Object keys must be excluded for correctness,
                // since converting them can call toString()/valueOf() and turn the array non-fast.
                // String keys are correct to handle here (tryToUseAsIndex32() is side-effect free)
                // but are left to the slow case on purpose, to keep interpret() small.
                if (LIKELY(obj->hasArrayObjectTag() && property.isUInt32())) {
                    auto arr = obj->asArrayObject();
                    uint32_t idx = property.asUInt32();
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
                    const uint32_t dataOffset = arr->m_fastModeData.compressedPayload();
                    const bool isFastMode = dataOffset != 1;
#else
                        const bool isFastMode = arr->isFastModeArray();
#endif
                    if (LIKELY(isFastMode && idx < arr->arrayLength(*state))) {
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
                        const auto& slot = interpreterArrayData(dataOffset)[idx];
#else
                            const auto& slot = arr->m_fastModeData[idx];
#endif
                        registerFile[code->m_storeRegisterIndex] = interpreterValue<true>(slot);
                        ADVANCE_AND_DISPATCH(GetObject);
                    }
                } else if (obj->hasTypedArrayObjectTag() && property.isUInt32()) {
                    // Only specialize on keys the specialized handler can actually serve.
                    code->changeOpcode(specializedTypedArrayGetOpcode(static_cast<TypedArrayObject*>(obj)->typedArrayType()));
                }
            }
            // For Object or other types, fall through to slow case to avoid side effects
            JUMP_INSTRUCTION(GetObjectOpcodeSlowCase);
        }

        DEFINE_OPCODE(SetObjectOperation)
            :
        {
            SetObjectOperation* code = (SetObjectOperation*)programCounter;
            const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
            const Value& property = registerFile[code->m_propertyRegisterIndex];
            if (LIKELY(willBeObject.isObject())) {
                Object* obj = willBeObject.asObject();
                // Fast path: only handle UInt32 keys. Object keys must be excluded for correctness,
                // since converting them can call toString()/valueOf() and turn the array non-fast.
                // String keys are correct to handle here (tryToUseAsIndex32() is side-effect free)
                // but are left to the slow case on purpose, to keep interpret() small.
                if (LIKELY(obj->hasArrayObjectTag() && property.isUInt32())) {
                    auto arr = obj->asArrayObject();
                    uint32_t idx = property.asUInt32();
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
                    const uint32_t dataOffset = arr->m_fastModeData.compressedPayload();
                    const bool isFastMode = dataOffset != 1;
#else
                        const bool isFastMode = arr->isFastModeArray();
#endif
                    if (LIKELY(isFastMode && idx < arr->arrayLength(*state))) {
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
                        auto& slot = interpreterArrayData(dataOffset)[idx];
#else
                            auto& slot = arr->m_fastModeData[idx];
#endif
                        interpreterStore(slot, registerFile[code->m_loadRegisterIndex]);
                        ADVANCE_AND_DISPATCH(SetObjectOperation);
                    }
                } else if (obj->hasTypedArrayObjectTag() && property.isUInt32()) {
                    TypedArrayType type = static_cast<TypedArrayObject*>(obj)->typedArrayType();
                    if (type < TypedArrayType::BigInt64) {
                        code->changeOpcode(specializedTypedArraySetOpcode(type));
                    }
                }
            }
            // For Object or other types, fall through to slow case to avoid side effects
            JUMP_INSTRUCTION(SetObjectOpcodeSlowCase);
        }

/* Shared body of the Simple-tier get handlers: resolve the receiver to an Object and load the
   cache base pointers + the receiver structure to compare against. */
#define GET_OBJECT_SIMPLE_IC_PROLOGUE()                                                \
    GetObjectPreComputedCase* code = (GetObjectPreComputedCase*)programCounter;        \
    Object* obj;                                                                       \
    {                                                                                  \
        const Value& receiver = registerFile[code->m_objectRegisterIndex];             \
        if (LIKELY(receiver.isObject())) {                                             \
            obj = receiver.asObject();                                                 \
        } else {                                                                       \
            obj = InterpreterSlowPath::fastToObject(*state, receiver, programCounter); \
        }                                                                              \
    }                                                                                  \
    GetObjectInlineCacheSimpleCaseData* const inlineCache = code->m_simpleInlineCache; \
    const auto objStructure = InterpreterSlowPath::structureKey(obj);

/* One probe against a compile-time-constant slot index. On a hit the value is stored and the
   interpreter moves on; a miss jumps to the label at the end of this expansion, so the probes
   below just chain, each one falling into the next.

   The LIKELY on the structure compare is load-bearing, not decoration: it is a pointer equality,
   which GCC statically predicts FALSE (PRED_POINTER), and without the hint the whole hit body --
   index load, value load, register store and dispatch -- gets moved out of interpret()'s entry
   trace, so an inline cache *hit* ends up paying a taken branch into a block several KB away.
   With the hint the first probe's hit is straight-line code and the later probe moves out
   instead, which is the right priority: slots fill in insertion order, so slot 0 holds the
   structure that made the callsite hot.

   Both the own-property and the prototype hit converge on a single store/dispatch tail via
   `holder`, instead of emitting that tail (and its dispatch site) twice per probe. */
#define GET_OBJECT_SIMPLE_IC_PROBE_SLOT(IDX)                                                                                                                     \
    if (LIKELY(cachedCompactStructureKey(inlineCache->m_cachedStructures[IDX]) == objStructure)) {                                                               \
        const auto protoStructure = cachedCompactStructureKey(inlineCache->m_cachedProtoStructures[IDX]);                                                        \
        Object* holder = obj;                                                                                                                                    \
        if (UNLIKELY(!!protoStructure)) {                                                                                                                        \
            Optional<Object*> protoObj = interpreterPrototype(*state, obj);                                                                                      \
            if (UNLIKELY(!protoObj || InterpreterSlowPath::structureKey(protoObj.value()) != protoStructure)) {                                                  \
                goto SimpleInlineCacheProbeMiss##IDX;                                                                                                            \
            }                                                                                                                                                    \
            holder = protoObj.value();                                                                                                                           \
        }                                                                                                                                                        \
        registerFile[code->m_storeRegisterIndex] = interpreterValue<false, false>(interpreterPropertySlot(holder->m_values, inlineCache->m_cachedIndexes[IDX])); \
        ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);                                                                                                          \
    }                                                                                                                                                            \
    SimpleInlineCacheProbeMiss##IDX:

        DEFINE_OPCODE(GetObjectPreComputedCaseSimpleInlineCache2)
            :
        {
            GET_OBJECT_SIMPLE_IC_PROLOGUE();
            GET_OBJECT_SIMPLE_IC_PROBE_SLOT(0);
            GET_OBJECT_SIMPLE_IC_PROBE_SLOT(1);
            JUMP_INSTRUCTION(GetObjectPreComputedCase);
        }

#undef GET_OBJECT_SIMPLE_IC_PROLOGUE
#undef GET_OBJECT_SIMPLE_IC_PROBE_SLOT

        DEFINE_OPCODE(GetObjectPreComputedCaseSimpleInlineCache)
            :
        {
            GetObjectPreComputedCase* code = (GetObjectPreComputedCase*)programCounter;
            Object* obj;
            {
                const Value& receiver = registerFile[code->m_objectRegisterIndex];
                if (LIKELY(receiver.isObject())) {
                    obj = receiver.asObject();
                } else {
                    obj = InterpreterSlowPath::fastToObject(*state, receiver, programCounter);
                }
            }

            auto cacheData = code->m_simpleInlineCache->m_cachedStructures;
            auto protoCacheData = code->m_simpleInlineCache->m_cachedProtoStructures;
            const auto objStructure = InterpreterSlowPath::structureKey(obj);
            for (unsigned currentCacheIndex = 0; currentCacheIndex < GetObjectInlineCacheSimpleCaseData::inlineBufferSize; currentCacheIndex++) {
                // LIKELY: a structure compare is a pointer equality, which GCC statically
                // predicts false, so without the hint this hit body -- index load, value load,
                // register store, dispatch -- is laid out far outside interpret()'s entry trace
                // and a cache *hit* pays a taken branch to reach it. The hint keeps the first
                // iteration's hit inline and moves the loop back edge out instead, which is the
                // right priority: slot 0 holds either the structure that made the callsite hot
                // or, once the buffer has wrapped, the most recently cached one.
                if (LIKELY(cachedCompactStructureKey(cacheData[currentCacheIndex]) == objStructure)) {
                    const auto protoStructure = cachedCompactStructureKey(protoCacheData[currentCacheIndex]);
                    if (LIKELY(!protoStructure)) {
                        registerFile[code->m_storeRegisterIndex] = interpreterValue<false, false>(interpreterPropertySlot(obj->m_values, code->m_simpleInlineCache->m_cachedIndexes[currentCacheIndex]));
                        ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
                    } else {
                        Optional<Object*> protoObj = interpreterPrototype(*state, obj);
                        if (LIKELY(protoObj && InterpreterSlowPath::structureKey(protoObj.value()) == protoStructure)) {
                            registerFile[code->m_storeRegisterIndex] = interpreterValue<false, false>(interpreterPropertySlot(protoObj->m_values, code->m_simpleInlineCache->m_cachedIndexes[currentCacheIndex]));
                            ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
                        }
                    }
                }
            }
        }

        DEFINE_OPCODE(GetObjectPreComputedCase)
            :
        {
            GetObjectPreComputedCase* code = (GetObjectPreComputedCase*)programCounter;
            InterpreterSlowPath::getObjectPrecomputedCaseOperation(*state, code, registerFile, byteCodeBlock, 0);
            ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
        }

        DEFINE_OPCODE(GetObjectPreComputedCaseLengthArray)
            :
        {
            auto* code = (GetObjectPreComputedCase*)programCounter;
            const Value& receiver = registerFile[code->m_objectRegisterIndex];
            if (LIKELY(receiver.isObject() && receiver.asObject()->hasArrayObjectTag())) {
                registerFile[code->m_storeRegisterIndex] = Value(receiver.asObject()->asArrayObject()->arrayLength(*state));
                ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
            }
            goto PromoteMixedLength;
        }

        DEFINE_OPCODE(GetObjectPreComputedCaseLengthTypedArray)
            :
        {
            auto* code = (GetObjectPreComputedCase*)programCounter;
            const Value& receiver = registerFile[code->m_objectRegisterIndex];
            if (LIKELY(InterpreterSlowPath::tryGetCachedTypedArrayLength(*state, code, receiver, registerFile[code->m_storeRegisterIndex]))) {
                ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
            }
            if (code->hasOpcode(Opcode::GetObjectPreComputedCaseLengthOpcode)) {
                goto LookupLength;
            }
            goto PromoteMixedLength;
        }

        DEFINE_OPCODE(GetObjectPreComputedCaseLengthString)
            :
        {
            auto* code = (GetObjectPreComputedCase*)programCounter;
            const Value& receiver = registerFile[code->m_objectRegisterIndex];
            if (LIKELY(receiver.isString())) {
                registerFile[code->m_storeRegisterIndex] = Value(receiver.asString()->length());
                ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
            }
            goto PromoteMixedLength;
        }

    PromoteMixedLength: {
        ((GetObjectPreComputedCase*)programCounter)->changeOpcode(Opcode::GetObjectPreComputedCaseLengthOpcode);
        JUMP_INSTRUCTION(GetObjectPreComputedCaseLength);
    }

        DEFINE_OPCODE(GetObjectPreComputedCaseLength)
            :
        {
            auto* code = (GetObjectPreComputedCase*)programCounter;
            const Value& receiver = registerFile[code->m_objectRegisterIndex];
            if (receiver.isObject()) {
                if (LIKELY(receiver.asObject()->hasArrayObjectTag())) {
                    JUMP_INSTRUCTION(GetObjectPreComputedCaseLengthArray);
                }
                if (code->m_inlineCacheMode == GetObjectPreComputedCase::TypedArrayLength && receiver.asObject()->isTypedArrayObject()) {
                    JUMP_INSTRUCTION(GetObjectPreComputedCaseLengthTypedArray);
                }
            } else if (receiver.isString()) {
                JUMP_INSTRUCTION(GetObjectPreComputedCaseLengthString);
            }
        }
    LookupLength: {
        auto* code = (GetObjectPreComputedCase*)programCounter;
        InterpreterSlowPath::getLengthSlow(*state, code, registerFile[code->m_objectRegisterIndex], registerFile[code->m_storeRegisterIndex], byteCodeBlock);
        ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
    }

        DEFINE_OPCODE(GetObjectPreComputedCaseComplexInlineCache)
            :
        {
            // Complex has no size-bounded/hashable structure to fast-path in general, but
            // insertion is always at the front (index 0 = most-recently-used entry) -- so
            // checking just that one entry inline covers both the monomorphic case (the only
            // entry there ever is) and the "same shape as last time" case within a polymorphic
            // callsite, without a function call. A front-entry miss defers to the unchanged
            // slow path, which checks the remaining entries.
            GetObjectPreComputedCase* code = (GetObjectPreComputedCase*)programCounter;
            const Value& receiver = registerFile[code->m_objectRegisterIndex];
            Object* obj;
            if (LIKELY(receiver.isObject())) {
                obj = receiver.asObject();
            } else {
                obj = InterpreterSlowPath::fastToObject(*state, receiver, programCounter);
            }

            GetObjectInlineCacheComplexCaseData* inlineCache = code->m_complexInlineCache;
            if (LIKELY(inlineCache->m_cache.size() > 0)) {
                GetObjectInlineCacheData& entry = inlineCache->m_cache[0];
                const size_t cSiz = entry.m_cachedhiddenClassChainLength;
                auto chain = interpreterPointer(entry.m_cachedhiddenClassChain);
                ASSERT(cSiz > 0 && chain);
                Object* cur = obj;
                bool ok = true;
                for (size_t i = 0; i < cSiz; i++) {
                    if (UNLIKELY(!cur || InterpreterSlowPath::structureKey(cur) != cachedCompactStructureKey(chain.value()[i]))) {
                        ok = false;
                        break;
                    }
                    if (i + 1 < cSiz) {
                        cur = interpreterOrdinaryPrototype(*state, cur).unwrap();
                    }
                }
                // A cached miss describes the whole chain, including its null end.
                if (LIKELY(ok) && (entry.m_cachedIndex != GetObjectInlineCacheData::CachedIndexMax || !interpreterOrdinaryPrototype(*state, cur))) {
                    const auto& cachedIndex = entry.m_cachedIndex;
                    if (LIKELY(cachedIndex != GetObjectInlineCacheData::CachedIndexMax)) {
                        if (LIKELY(entry.m_isPlainDataProperty)) {
                            registerFile[code->m_storeRegisterIndex] = interpreterValue<false, false>(interpreterPropertySlot(cur->m_values, cachedIndex));
                        } else {
                            // accessor: runs the getter
                            PUBLISH_PROGRAM_COUNTER();
                            registerFile[code->m_storeRegisterIndex] = cur->getOwnNonPlainDataPropertyUtilForObject(*state, cachedIndex, receiver);
                        }
                    } else {
                        registerFile[code->m_storeRegisterIndex] = Value();
                    }
                    ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
                }
            }

            InterpreterSlowPath::getObjectPrecomputedCaseOperation(*state, code, registerFile, byteCodeBlock, 1);
            ADVANCE_AND_DISPATCH(GetObjectPreComputedCase);
        }

        DEFINE_OPCODE(SetObjectPreComputedCaseSimpleInlineCache)
            :
        {
            SetObjectPreComputedCase* code = (SetObjectPreComputedCase*)programCounter;
            const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
            if (LIKELY(willBeObject.isObject())) {
                Object* obj = willBeObject.asObject();
                SetObjectInlineCache* const inlineCache = code->m_inlineCache;
                ASSERT(!!inlineCache && code->m_maxTransitionChainLength == 0);

                const auto testItem = InterpreterSlowPath::structureKey(obj);
                const size_t cacheFillCount = inlineCache->m_cache.size();
                // Squeezing optimization for register-starved architectures (like ARM32).
                // Unrolling the cache loop to explicit static checks for indices 0 and 1
                // completely eliminates loop variables, register increments, dynamic index scaling,
                // and bound check instructions, keeping the main interpreter loop lightning fast.
                if (LIKELY(cacheFillCount > 0)) {
                    const auto& item0 = inlineCache->m_cache[0];
                    // LIKELY for the same reason as the Get-IC probes: an unhinted pointer
                    // equality is predicted false, which exiles the whole store body from
                    // interpret()'s entry trace and makes a monomorphic store hit jump away.
                    if (LIKELY(cachedStructureKey(item0.m_cachedHiddenClass) == testItem)) {
                        ASSERT(!item0.m_isTransition);
                        if (LIKELY(item0.m_isPlainDataProperty)) {
                            interpreterStore(interpreterPropertySlot(obj->m_values, item0.m_cachedIndex), registerFile[code->m_loadRegisterIndex]);
                        } else {
                            // accessor / native getter-setter / non-writable own property --
                            // dispatches correctly by kind, no findProperty() needed since
                            // the index is already cached. Runs the setter, or throws.
                            PUBLISH_PROGRAM_COUNTER();
                            obj->setOwnPropertyThrowsExceptionWhenStrictMode(*state, item0.m_cachedIndex, registerFile[code->m_loadRegisterIndex], willBeObject);
                        }
                        ADVANCE_AND_DISPATCH(SetObjectPreComputedCase);
                    }
                    if (UNLIKELY(cacheFillCount > 1)) {
                        const auto& item1 = inlineCache->m_cache[1];
                        if (cachedStructureKey(item1.m_cachedHiddenClass) == testItem) {
                            ASSERT(!item1.m_isTransition);
                            if (LIKELY(item1.m_isPlainDataProperty)) {
                                interpreterStore(interpreterPropertySlot(obj->m_values, item1.m_cachedIndex), registerFile[code->m_loadRegisterIndex]);
                            } else {
                                PUBLISH_PROGRAM_COUNTER();
                                obj->setOwnPropertyThrowsExceptionWhenStrictMode(*state, item1.m_cachedIndex, registerFile[code->m_loadRegisterIndex], willBeObject);
                            }
                            ADVANCE_AND_DISPATCH(SetObjectPreComputedCase);
                        }
                    }
                }
            }
            // miss → slow path
            InterpreterSlowPath::setObjectPreComputedCaseOperation(*state, registerFile[code->m_objectRegisterIndex], registerFile[code->m_loadRegisterIndex], code, byteCodeBlock);
            ADVANCE_AND_DISPATCH(SetObjectPreComputedCase);
        }

        DEFINE_OPCODE(SetObjectPreComputedCaseComplexInlineCache)
            :
        {
            SetObjectPreComputedCase* code = (SetObjectPreComputedCase*)programCounter;
            const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
            if (LIKELY(willBeObject.isObject())) {
                Object* obj = willBeObject.asObject();
                SetObjectInlineCache* const inlineCache = code->m_inlineCache;
                ASSERT(!!inlineCache);
                const size_t checkCount = inlineCache->m_cache.size();
                // Squeezing optimization for register-starved architectures (like ARM32).
                // Explicitly check index 0 and 1 with loop-free static code to avoid
                // index scaling and loop comparison branch overheads in the interpreter loop.
                if (LIKELY(checkCount > 0)) {
                    // Check entry 0
                    const SetObjectInlineCacheData& entry0 = inlineCache->m_cache[0];
                    if (LIKELY(InterpreterSlowPath::matchesSetCacheEntry(*state, obj, entry0))) {
                        if (LIKELY(!entry0.m_isTransition)) {
                            if (LIKELY(entry0.m_isPlainDataProperty)) {
                                interpreterStore(interpreterPropertySlot(obj->m_values, entry0.m_cachedIndex), registerFile[code->m_loadRegisterIndex]);
                            } else {
                                PUBLISH_PROGRAM_COUNTER();
                                obj->setOwnPropertyThrowsExceptionWhenStrictMode(*state, entry0.m_cachedIndex, registerFile[code->m_loadRegisterIndex], willBeObject);
                            }
                        } else {
                            InterpreterSlowPath::applySetCacheTransition(obj, entry0, registerFile[code->m_loadRegisterIndex]);
                        }
                        ADVANCE_AND_DISPATCH(SetObjectPreComputedCase);
                    }

                    if (checkCount > 1) {
                        // Check entry 1
                        const SetObjectInlineCacheData& entry1 = inlineCache->m_cache[1];
                        if (LIKELY(InterpreterSlowPath::matchesSetCacheEntry(*state, obj, entry1))) {
                            if (LIKELY(!entry1.m_isTransition)) {
                                if (LIKELY(entry1.m_isPlainDataProperty)) {
                                    interpreterStore(interpreterPropertySlot(obj->m_values, entry1.m_cachedIndex), registerFile[code->m_loadRegisterIndex]);
                                } else {
                                    PUBLISH_PROGRAM_COUNTER();
                                    obj->setOwnPropertyThrowsExceptionWhenStrictMode(*state, entry1.m_cachedIndex, registerFile[code->m_loadRegisterIndex], willBeObject);
                                }
                            } else {
                                InterpreterSlowPath::applySetCacheTransition(obj, entry1, registerFile[code->m_loadRegisterIndex]);
                            }
                            ADVANCE_AND_DISPATCH(SetObjectPreComputedCase);
                        }
                    }
                }
            }
            // miss → slow path
            InterpreterSlowPath::setObjectPreComputedCaseOperation(*state, registerFile[code->m_objectRegisterIndex], registerFile[code->m_loadRegisterIndex], code, byteCodeBlock);
            ADVANCE_AND_DISPATCH(SetObjectPreComputedCase);
        }

        DEFINE_OPCODE(SetObjectPreComputedCase)
            :
        {
            SetObjectPreComputedCase* code = (SetObjectPreComputedCase*)programCounter;
            InterpreterSlowPath::setObjectPreComputedCaseOperation(*state, registerFile[code->m_objectRegisterIndex], registerFile[code->m_loadRegisterIndex], code, byteCodeBlock);
            ADVANCE_AND_DISPATCH(SetObjectPreComputedCase);
        }

        DEFINE_OPCODE(Jump)
            :
        {
            Jump* code = (Jump*)programCounter;
            ASSERT(code->m_jumpPosition != SIZE_MAX);
            CHECK_LOOP_INTERRUPT(code->m_jumpPosition);
            programCounter = code->m_jumpPosition;
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(SwitchOnInt32)
            :
        {
            SwitchOnInt32* code = (SwitchOnInt32*)programCounter;
            const Value& discriminant = registerFile[code->m_discriminantIndex];
            if (LIKELY(discriminant.isInt32())) {
                // one unsigned compare covers both ends of the table range
                const uint32_t index = static_cast<uint32_t>(discriminant.asInt32()) - static_cast<uint32_t>(code->m_min);
                programCounter = LIKELY(index < code->m_entryCount) ? code->table()[index] : code->m_defaultPosition;
                NEXT_INSTRUCTION();
            }
            JUMP_INSTRUCTION(SwitchOnInt32SlowCase);
        }

        DEFINE_OPCODE(JumpIfNotFulfilled)
            :
        {
            JumpIfNotFulfilled* code = (JumpIfNotFulfilled*)programCounter;
            ASSERT(code->m_jumpPosition != SIZE_MAX);
            const Value& left = registerFile[code->m_leftIndex];
            const Value& right = registerFile[code->m_rightIndex];
            bool result = code->m_containEqual ? InterpreterSlowPath::abstractLeftIsLessThanEqualRight(*state, left, right, code->m_switched, programCounter) : InterpreterSlowPath::abstractLeftIsLessThanRight(*state, left, right, code->m_switched, programCounter);

            // Jump if the condition is NOT fulfilled
            if (result) {
                ADD_PROGRAM_COUNTER(JumpIfNotFulfilled);
            } else {
                CHECK_LOOP_INTERRUPT(code->m_jumpPosition);
                programCounter = code->m_jumpPosition;
            }
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(JumpIfEqual)
            :
        {
            JumpIfEqual* code = (JumpIfEqual*)programCounter;
            ASSERT(code->m_jumpPosition != SIZE_MAX);
            const Value& left = registerFile[code->m_registerIndex0];
            const Value& right = registerFile[code->m_registerIndex1];
            bool result;
            if (code->m_isStrict) {
                result = left.equalsTo(*state, right);
            } else {
                // loose equality can run ToPrimitive on an object operand
                PUBLISH_PROGRAM_COUNTER();
                result = left.abstractEqualsTo(*state, right);
            }

            if (result ^ code->m_shouldNegate) {
                CHECK_LOOP_INTERRUPT(code->m_jumpPosition);
                programCounter = code->m_jumpPosition;
            } else {
                ADD_PROGRAM_COUNTER(JumpIfEqual);
            }
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(JumpIfBoolean)
            :
        {
            JumpIfBoolean* code = (JumpIfBoolean*)programCounter;
            ASSERT(code->m_jumpPosition != SIZE_MAX);
            bool result = registerFile[code->m_registerIndex].toBoolean();

            if (result ^ code->m_shouldNegate) {
                CHECK_LOOP_INTERRUPT(code->m_jumpPosition);
                programCounter = code->m_jumpPosition;
            } else {
                ADD_PROGRAM_COUNTER(JumpIfBoolean);
            }
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(JumpIfUndefinedOrNull)
            :
        {
            JumpIfUndefinedOrNull* code = (JumpIfUndefinedOrNull*)programCounter;
            ASSERT(code->m_jumpPosition != SIZE_MAX);
            bool result = registerFile[code->m_registerIndex].isUndefinedOrNull();

            if (result ^ code->m_shouldNegate) {
                CHECK_LOOP_INTERRUPT(code->m_jumpPosition);
                programCounter = code->m_jumpPosition;
            } else {
                ADD_PROGRAM_COUNTER(JumpIfUndefinedOrNull);
            }
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(Call)
            :
        {
            Call* code = (Call*)programCounter;
            const Value& callee = registerFile[code->m_calleeIndex];
            PUBLISH_PROGRAM_COUNTER();

            // if the callee Object is not callable, Object::call function throws builtin error
            // https://www.ecma-international.org/ecma-262/6.0/#sec-call
            // If IsCallable(F) is false, throw a TypeError exception.
            if (UNLIKELY(!callee.isObject())) {
                ErrorObject::throwBuiltinError(*state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
            }

            // Return F.[[Call]](V, argumentsList).
            registerFile[code->m_resultIndex] = callee.asObject()->call(*state, Value(), code->m_argumentCount, &registerFile[code->m_argumentsStartIndex]);

#ifdef ESCARGOT_DEBUGGER
            if (state->context()->debuggerEnabled()) {
                if (state->context()->debugger()->getRestart()) {
                    return Value(true);
                }
            }
#endif /* ESCARGOT_DEBUGGER */

            ADVANCE_AND_DISPATCH(Call);
        }

        DEFINE_OPCODE(CallWithReceiver)
            :
        {
            CallWithReceiver* code = (CallWithReceiver*)programCounter;
            const Value& callee = registerFile[code->m_calleeIndex];
            const Value& receiver = registerFile[code->m_receiverIndex];
            PUBLISH_PROGRAM_COUNTER();

            // if the callee Object is not callable, Object::call function throws builtin error
            // https://www.ecma-international.org/ecma-262/6.0/#sec-call
            // If IsCallable(F) is false, throw a TypeError exception.
            if (UNLIKELY(!callee.isObject())) {
                ErrorObject::throwBuiltinError(*state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
            }

            // Return F.[[Call]](V, argumentsList).
            registerFile[code->m_resultIndex] = callee.asObject()->call(*state, receiver, code->m_argumentCount, &registerFile[code->m_argumentsStartIndex]);

            ADVANCE_AND_DISPATCH(CallWithReceiver);
        }

        DEFINE_OPCODE(GetParameter)
            :
        {
            GetParameter* code = (GetParameter*)programCounter;
            if (code->m_paramIndex < state->argc()) {
                registerFile[code->m_registerIndex] = state->argv()[code->m_paramIndex];
            } else {
                registerFile[code->m_registerIndex] = Value();
            }
            ADVANCE_AND_DISPATCH(GetParameter);
        }

        DEFINE_OPCODE(LoadByHeapIndex)
            :
        {
            LoadByHeapIndex* code = (LoadByHeapIndex*)programCounter;
            ASSERT(code->m_upperIndex <= 2);
            LexicalEnvironment* upperEnv = state->lexicalEnvironment();
            switch (code->m_upperIndex) {
            case 2:
                upperEnv = upperEnv->outerEnvironment();
                FALLTHROUGH;
            case 1:
                upperEnv = upperEnv->outerEnvironment();
                FALLTHROUGH;
            default:
                break;
            }
            // the binding is known to live in the tail storage of a FunctionEnvironmentRecordOnHeap,
            // so it is read without the getHeapValueByIndex virtual call
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
            registerFile[code->m_registerIndex] = interpreterValue(upperEnv->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->heapStorageData()[code->m_index]);
#else
                registerFile[code->m_registerIndex] = upperEnv->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->heapStorageData()[code->m_index];
#endif
            ADVANCE_AND_DISPATCH(LoadByHeapIndex);
        }

        DEFINE_OPCODE(LoadByHeapIndexComplexCase)
            :
        {
            LoadByHeapIndexComplexCase* code = (LoadByHeapIndexComplexCase*)programCounter;
            LexicalEnvironment* upperEnv = state->lexicalEnvironment();
            for (size_t i = 0; i < code->m_upperIndex; i++) {
                upperEnv = upperEnv->outerEnvironment();
            }
            // throws on a binding still in its temporal dead zone
            PUBLISH_PROGRAM_COUNTER();
            registerFile[code->m_registerIndex] = upperEnv->record()->asDeclarativeEnvironmentRecord()->getHeapValueByIndex(*state, code->m_index);
            ADVANCE_AND_DISPATCH(LoadByHeapIndexComplexCase);
        }

        DEFINE_OPCODE(StoreByHeapIndex)
            :
        {
            StoreByHeapIndex* code = (StoreByHeapIndex*)programCounter;
            LexicalEnvironment* upperEnv = state->lexicalEnvironment();
            for (size_t i = 0; i < code->m_upperIndex; i++) {
                upperEnv = upperEnv->outerEnvironment();
            }
            // throws on a const binding or one still in its temporal dead zone
            PUBLISH_PROGRAM_COUNTER();
            upperEnv->record()->setMutableBindingByIndex(*state, code->m_index, registerFile[code->m_registerIndex]);
            ADVANCE_AND_DISPATCH(StoreByHeapIndex);
        }

        DEFINE_OPCODE(UnaryMinus)
            :
        {
            UnaryMinus* code = (UnaryMinus*)programCounter;
            const Value& val = registerFile[code->m_srcIndex];
            if (UNLIKELY(val.isPointerValue())) {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::unaryMinusSlowCase(*state, val, programCounter);
            } else {
                registerFile[code->m_dstIndex] = Value(Value::DoubleToIntConvertibleTestNeeds, -val.toNumber(*state));
            }
            ADVANCE_AND_DISPATCH(UnaryMinus);
        }

        DEFINE_OPCODE(BinaryMod)
            :
        {
            BinaryMod* code = (BinaryMod*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            registerFile[code->m_dstIndex] = InterpreterSlowPath::modOperation(*state, left, right, programCounter);
            ADVANCE_AND_DISPATCH(BinaryMod);
        }

        DEFINE_OPCODE(BinaryBitwiseAnd)
            :
        {
            BinaryBitwiseAnd* code = (BinaryBitwiseAnd*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (left.isInt32() && right.isInt32()) {
                registerFile[code->m_dstIndex] = Value(left.asInt32() & right.asInt32());
            } else {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::bitwiseOperationSlowCase(*state, left, right, BitwiseOperationKind::And, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryBitwiseAnd);
        }

        DEFINE_OPCODE(BinaryBitwiseOr)
            :
        {
            BinaryBitwiseOr* code = (BinaryBitwiseOr*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (left.isInt32() && right.isInt32()) {
                registerFile[code->m_dstIndex] = Value(left.asInt32() | right.asInt32());
            } else {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::bitwiseOperationSlowCase(*state, left, right, BitwiseOperationKind::Or, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryBitwiseOr);
        }

        DEFINE_OPCODE(BinaryBitwiseXor)
            :
        {
            BinaryBitwiseXor* code = (BinaryBitwiseXor*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (left.isInt32() && right.isInt32()) {
                registerFile[code->m_dstIndex] = Value(left.asInt32() ^ right.asInt32());
            } else {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::bitwiseOperationSlowCase(*state, left, right, BitwiseOperationKind::Xor, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryBitwiseXor);
        }

        DEFINE_OPCODE(BinaryLeftShift)
            :
        {
            BinaryLeftShift* code = (BinaryLeftShift*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (left.isInt32() && right.isInt32()) {
                // JS's "<<" wraps the 32-bit result regardless of sign; do the
                // shift itself in unsigned so an overflowing shift (e.g.
                // 49734321 << 12) isn't UB on a signed int32_t.
                uint32_t lnum = static_cast<uint32_t>(left.asInt32());
                int32_t rnum = right.asInt32();
                lnum <<= ((unsigned int)rnum) & 0x1F;
                registerFile[code->m_dstIndex] = Value(static_cast<int32_t>(lnum));
            } else {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::shiftOperationSlowCase(*state, left, right, ShiftOperationKind::Left, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryLeftShift);
        }

        DEFINE_OPCODE(BinarySignedRightShift)
            :
        {
            BinarySignedRightShift* code = (BinarySignedRightShift*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (left.isInt32() && right.isInt32()) {
                int32_t lnum = left.asInt32();
                int32_t rnum = right.asInt32();
                lnum >>= ((unsigned int)rnum) & 0x1F;
                registerFile[code->m_dstIndex] = Value(lnum);
            } else {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::shiftOperationSlowCase(*state, left, right, ShiftOperationKind::SignedRight, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinarySignedRightShift);
        }

        DEFINE_OPCODE(BinaryUnsignedRightShift)
            :
        {
            BinaryUnsignedRightShift* code = (BinaryUnsignedRightShift*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            if (left.isUInt32() && right.isUInt32()) {
                uint32_t lnum = left.asUInt32();
                uint32_t rnum = right.asUInt32();
                lnum = (lnum) >> ((rnum) & 0x1F);
                registerFile[code->m_dstIndex] = Value(lnum);
            } else {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::shiftOperationSlowCase(*state, left, right, ShiftOperationKind::UnsignedRight, programCounter);
            }
            ADVANCE_AND_DISPATCH(BinaryUnsignedRightShift);
        }

        DEFINE_OPCODE(BinaryExponentiation)
            :
        {
            BinaryExponentiation* code = (BinaryExponentiation*)programCounter;
            const Value& left = registerFile[code->m_srcIndex0];
            const Value& right = registerFile[code->m_srcIndex1];
            registerFile[code->m_dstIndex] = InterpreterSlowPath::exponentialOperation(*state, left, right, programCounter);
            ADVANCE_AND_DISPATCH(BinaryExponentiation);
        }

        DEFINE_OPCODE(UnaryBitwiseNot)
            :
        {
            UnaryBitwiseNot* code = (UnaryBitwiseNot*)programCounter;
            const Value& val = registerFile[code->m_srcIndex];
            if (val.isInt32()) {
                registerFile[code->m_dstIndex] = Value(~val.asInt32());
            } else {
                registerFile[code->m_dstIndex] = InterpreterSlowPath::bitwiseNotOperationSlowCase(*state, val, programCounter);
            }
            ADVANCE_AND_DISPATCH(UnaryBitwiseNot);
        }

        DEFINE_OPCODE(ExecutionResume)
            :
        {
            InterpreterSlowPath::Continuation next = InterpreterSlowPath::executionResumeOperation(state, programCounter, byteCodeBlock);
            if (!next.value.isEmpty()) {
                return next.value;
            }
            state = next.state;
            programCounter = next.programCounter;
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(ExecutionPause)
            :
        {
            ExecutionPause* code = (ExecutionPause*)programCounter;
            InterpreterSlowPath::executionPauseOperation(*state, registerFile, programCounter, byteCodeBlock->m_code.data());
            return Value();
        }

        DEFINE_OPCODE(InitializeDisposable)
            :
        {
            programCounter = InterpreterSlowPath::initializeDisposable(*state, registerFile, programCounter);
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(FinalizeDisposable)
            :
        {
            Optional<size_t> next = InterpreterSlowPath::finalizeDisposable(*state, registerFile, programCounter, byteCodeBlock);
            if (!next) {
                return Value();
            }
            programCounter = next.value();
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(SetExecutionStateInStrictMode)
            :
        {
            programCounter = InterpreterSlowPath::setExecutionStateInStrictModeOperation(*state, registerFile, programCounter);
            NEXT_INSTRUCTION();
        }


        DEFINE_OPCODE(End)
            :
        {
#ifdef ESCARGOT_DEBUGGER
            Debugger::updateStopState(state->context()->debugger(), state, ESCARGOT_DEBUGGER_ALWAYS_STOP);
#endif /* ESCARGOT_DEBUGGER */

            End* code = (End*)programCounter;
            return registerFile[code->m_registerIndex];
        }

        DEFINE_OPCODE(ToNumber)
            :
        {
            ToNumber* code = (ToNumber*)programCounter;
            const Value& val = registerFile[code->m_srcIndex];
            if (UNLIKELY(!val.isNumber())) {
                // ToNumber can run valueOf on an object operand
                PUBLISH_PROGRAM_COUNTER();
            }
            registerFile[code->m_dstIndex] = Value(Value::DoubleToIntConvertibleTestNeeds, val.toNumber(*state));
            ADVANCE_AND_DISPATCH(ToNumber);
        }

        DEFINE_OPCODE(ToPropertyKey)
            :
        {
            ToPropertyKey* code = (ToPropertyKey*)programCounter;
            const Value& val = registerFile[code->m_srcIndex];
            if (UNLIKELY(val.isObject())) {
                // ToPropertyKey runs ToPrimitive on an object operand
                PUBLISH_PROGRAM_COUNTER();
            }
            registerFile[code->m_dstIndex] = val.toPropertyKey(*state);
            ADVANCE_AND_DISPATCH(ToPropertyKey);
        }

        DEFINE_OPCODE(BindingCalleeIntoRegister)
            :
        {
            BindingCalleeIntoRegister* code = (BindingCalleeIntoRegister*)programCounter;
            registerFile[byteCodeBlock->m_requiredOperandRegisterNumber + 1] = state->lexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->functionObject();
            ADVANCE_AND_DISPATCH(BindingCalleeIntoRegister);
        }

        DEFINE_OPCODE(InitializeGlobalVariable)
            :
        {
            InitializeGlobalVariable* code = (InitializeGlobalVariable*)programCounter;
            ASSERT(byteCodeBlock->m_codeBlock->context() == state->context());
            InterpreterSlowPath::initializeGlobalVariable(*state, code, registerFile[code->m_registerIndex]);
            ADVANCE_AND_DISPATCH(InitializeGlobalVariable);
        }

        DEFINE_OPCODE(InitializeByHeapIndex)
            :
        {
            InitializeByHeapIndex* code = (InitializeByHeapIndex*)programCounter;
            state->lexicalEnvironment()->record()->initializeBindingByIndex(*state, code->m_index, registerFile[code->m_registerIndex]);
            ADVANCE_AND_DISPATCH(InitializeByHeapIndex);
        }

        DEFINE_OPCODE(ObjectDefineOwnPropertyOperation)
            :
        {
            ObjectDefineOwnPropertyOperation* code = (ObjectDefineOwnPropertyOperation*)programCounter;
            InterpreterSlowPath::objectDefineOwnPropertyOperation(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(ObjectDefineOwnPropertyOperation);
        }

        DEFINE_OPCODE(ObjectDefineOwnPropertyWithNameOperation)
            :
        {
            ObjectDefineOwnPropertyWithNameOperation* code = (ObjectDefineOwnPropertyWithNameOperation*)programCounter;
            InterpreterSlowPath::objectDefineOwnPropertyWithNameOperation(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(ObjectDefineOwnPropertyWithNameOperation);
        }

        DEFINE_OPCODE(ArrayDefineOwnPropertyOperation)
            :
        {
            ArrayDefineOwnPropertyOperation* code = (ArrayDefineOwnPropertyOperation*)programCounter;
            InterpreterSlowPath::arrayDefineOwnPropertyOperation(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(ArrayDefineOwnPropertyOperation);
        }

        DEFINE_OPCODE(ArrayDefineOwnPropertyBySpreadElementOperation)
            :
        {
            ArrayDefineOwnPropertyBySpreadElementOperation* code = (ArrayDefineOwnPropertyBySpreadElementOperation*)programCounter;
            InterpreterSlowPath::arrayDefineOwnPropertyBySpreadElementOperation(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(ArrayDefineOwnPropertyBySpreadElementOperation);
        }

        DEFINE_OPCODE(CreateSpreadArrayObject)
            :
        {
            CreateSpreadArrayObject* code = (CreateSpreadArrayObject*)programCounter;
            InterpreterSlowPath::createSpreadArrayObject(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(CreateSpreadArrayObject);
        }

        DEFINE_OPCODE(NewOperation)
            :
        {
            NewOperation* code = (NewOperation*)programCounter;
            registerFile[code->m_resultIndex] = InterpreterSlowPath::constructOperation(*state, registerFile[code->m_calleeIndex], code->m_argumentCount, &registerFile[code->m_argumentsStartIndex], programCounter);
            ADVANCE_AND_DISPATCH(NewOperation);
        }

        DEFINE_OPCODE(TypeofGlobalVariable)
            :
        {
            TypeofGlobalVariable* code = (TypeofGlobalVariable*)programCounter;
            ASSERT(byteCodeBlock->m_codeBlock->context() == state->context());
            Value val = InterpreterSlowPath::getGlobalVariable<true>(*state, code);
            registerFile[code->m_registerIndex] = InterpreterSlowPath::typeofValue(*state, val);
            ADVANCE_AND_DISPATCH(TypeofGlobalVariable);
        }

        DEFINE_OPCODE(UnaryTypeof)
            :
        {
            UnaryTypeof* code = (UnaryTypeof*)programCounter;
            InterpreterSlowPath::unaryTypeof(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(UnaryTypeof);
        }

#if defined(ENABLE_TCO)
        // return the result of call directly for tail call
        DEFINE_OPCODE(CallReturn)
            :
        {
            CallReturn* code = (CallReturn*)programCounter;
            const Value& callee = registerFile[code->m_calleeIndex];
            const Value& receiver = (code->m_receiverIndex == REGISTER_LIMIT) ? Value() : registerFile[code->m_receiverIndex];
            PUBLISH_PROGRAM_COUNTER();

            // if the callee Object is not callable, Object::call function throws builtin error
            // https://www.ecma-international.org/ecma-262/6.0/#sec-call
            // If IsCallable(F) is false, throw a TypeError exception.
            if (UNLIKELY(!callee.isObject())) {
                ErrorObject::throwBuiltinError(*state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
            }

            return callee.asObject()->call(*state, receiver, code->m_argumentCount, &registerFile[code->m_argumentsStartIndex]);
        }
#endif

        DEFINE_OPCODE(GetObjectOpcodeSlowCase)
            :
        {
            GetObject* code = (GetObject*)programCounter;
            InterpreterSlowPath::getObjectOpcodeSlowCase(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(GetObject);
        }

        DEFINE_OPCODE(SetObjectOpcodeSlowCase)
            :
        {
            SetObjectOperation* code = (SetObjectOperation*)programCounter;
            InterpreterSlowPath::setObjectOpcodeSlowCase(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(SetObjectOperation);
        }

        DEFINE_OPCODE(LoadByName)
            :
        {
            LoadByName* code = (LoadByName*)programCounter;
            Value* receiver = code->m_receiverIndex == REGISTER_LIMIT ? nullptr : &registerFile[code->m_receiverIndex];
            registerFile[code->m_registerIndex] = InterpreterSlowPath::loadByName(*state, state->lexicalEnvironment(), code->m_name, byteCodeBlock, programCounter, true, receiver);
            ADVANCE_AND_DISPATCH(LoadByName);
        }

        DEFINE_OPCODE(StoreByName)
            :
        {
            StoreByName* code = (StoreByName*)programCounter;
            InterpreterSlowPath::storeByName(*state, state->lexicalEnvironment(), code->m_name, registerFile[code->m_registerIndex], byteCodeBlock, programCounter);
            ADVANCE_AND_DISPATCH(StoreByName);
        }

        DEFINE_OPCODE(InitializeByName)
            :
        {
            InitializeByName* code = (InitializeByName*)programCounter;
            InterpreterSlowPath::initializeByName(*state, state->lexicalEnvironment(), code->m_name, code->m_isLexicallyDeclaredName, registerFile[code->m_registerIndex], programCounter);
            ADVANCE_AND_DISPATCH(InitializeByName);
        }

        DEFINE_OPCODE(CreateObject)
            :
        {
            CreateObject* code = (CreateObject*)programCounter;
            InterpreterSlowPath::createObjectOperation(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(CreateObject);
        }

        DEFINE_OPCODE(CreateObjectPrepare)
            :
        {
            CreateObjectPrepare* code = (CreateObjectPrepare*)programCounter;
            InterpreterSlowPath::createObjectPrepareOperation(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(CreateObjectPrepare);
        }

        DEFINE_OPCODE(CreateOnlyKeyValueObject)
            :
        {
            CreateOnlyKeyValueObject* code = (CreateOnlyKeyValueObject*)programCounter;
            InterpreterSlowPath::createOnlyKeyValueObjectOperation(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(CreateOnlyKeyValueObject);
        }

        DEFINE_OPCODE(CreateArray)
            :
        {
            CreateArray* code = (CreateArray*)programCounter;
            InterpreterSlowPath::createArrayOperation(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(CreateArray);
        }

        DEFINE_OPCODE(CreateFunction)
            :
        {
            CreateFunction* code = (CreateFunction*)programCounter;
            InterpreterSlowPath::createFunctionOperation(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(CreateFunction);
        }

        DEFINE_OPCODE(InitializeClass)
            :
        {
            InitializeClass* code = (InitializeClass*)programCounter;
            InterpreterSlowPath::initializeClassOperation(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(InitializeClass);
        }

        DEFINE_OPCODE(SuperReference)
            :
        {
            SuperReference* code = (SuperReference*)programCounter;
            InterpreterSlowPath::superOperation(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(SuperReference);
        }

        DEFINE_OPCODE(ComplexSetObjectOperation)
            :
        {
            ComplexSetObjectOperation* code = (ComplexSetObjectOperation*)programCounter;
            InterpreterSlowPath::complexSetObjectOperation(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(ComplexSetObjectOperation);
        }

        DEFINE_OPCODE(ComplexGetObjectOperation)
            :
        {
            ComplexGetObjectOperation* code = (ComplexGetObjectOperation*)programCounter;
            InterpreterSlowPath::complexGetObjectOperation(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(ComplexGetObjectOperation);
        }

        DEFINE_OPCODE(CreateRestElement)
            :
        {
            CreateRestElement* code = (CreateRestElement*)programCounter;
            registerFile[code->m_registerIndex] = InterpreterSlowPath::createRestElementOperation(*state, byteCodeBlock, programCounter);
            ADVANCE_AND_DISPATCH(CreateRestElement);
        }

        DEFINE_OPCODE(LoadThisBinding)
            :
        {
            LoadThisBinding* code = (LoadThisBinding*)programCounter;
            EnvironmentRecord* envRec = state->getThisEnvironment();
            ASSERT(envRec->isDeclarativeEnvironmentRecord() && envRec->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord());
            // throws in a derived constructor before super() has run
            PUBLISH_PROGRAM_COUNTER();
            registerFile[code->m_dstIndex] = envRec->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->getThisBinding(*state);
            ADVANCE_AND_DISPATCH(LoadThisBinding);
        }

        DEFINE_OPCODE(TryOperation)
            :
        {
            InterpreterSlowPath::Continuation next = InterpreterSlowPath::tryOperation(state, programCounter, byteCodeBlock, registerFile);
            if (!next.value.isEmpty()) {
                return next.value;
            }
            state = next.state;
            programCounter = next.programCounter;
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(CloseLexicalEnvironment)
            :
        {
            ASSERT(state->rareData()->controlFlowRecordStack()->size() > 0);
            state->rareData()->controlFlowRecordStack()->clearBack();
            return Value(Value::EmptyValue);
        }

        DEFINE_OPCODE(ThrowOperation)
            :
        {
            ThrowOperation* code = (ThrowOperation*)programCounter;
            PUBLISH_PROGRAM_COUNTER();
            state->context()->throwException(*state, registerFile[code->m_registerIndex]);
        }

        DEFINE_OPCODE(OpenLexicalEnvironment)
            :
        {
            InterpreterSlowPath::Continuation next = InterpreterSlowPath::openLexicalEnvironment(state, programCounter, byteCodeBlock, registerFile);
            if (!next.value.isEmpty()) {
                return next.value;
            }
            state = next.state;
            programCounter = next.programCounter;
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(JumpComplexCase)
            :
        {
            JumpComplexCase* code = (JumpComplexCase*)programCounter;
            state->rareData()->controlFlowRecordStack()->setBack(byteCodeBlock->m_jumpFlowRecordData[code->m_recordIndex].createControlFlowRecord());
            return Value(Value::EmptyValue);
        }

        DEFINE_OPCODE(CreateEnumerateObject)
            :
        {
            CreateEnumerateObject* code = (CreateEnumerateObject*)programCounter;
            InterpreterSlowPath::createEnumerateObject(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(CreateEnumerateObject);
        }

        DEFINE_OPCODE(CheckLastEnumerateKey)
            :
        {
            CheckLastEnumerateKey* code = (CheckLastEnumerateKey*)programCounter;
            programCounter = InterpreterSlowPath::checkLastEnumerateKey(*state, code, byteCodeBlock->m_code.data(), programCounter, registerFile);
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(GetEnumerateKey)
            :
        {
            GetEnumerateKey* code = (GetEnumerateKey*)programCounter;
            EnumerateObject* data = (EnumerateObject*)registerFile[code->m_dataRegisterIndex].asPointerValue();
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
            registerFile[code->m_registerIndex] = interpreterValue(data->m_keys[data->m_index++]);
#else
                registerFile[code->m_registerIndex] = Value(data->m_keys[data->m_index++]);
#endif
            ADVANCE_AND_DISPATCH(GetEnumerateKey);
        }

        DEFINE_OPCODE(MarkEnumerateKey)
            :
        {
            MarkEnumerateKey* code = (MarkEnumerateKey*)programCounter;
            InterpreterSlowPath::markEnumerateKey(*state, code, registerFile);

            ADVANCE_AND_DISPATCH(MarkEnumerateKey);
        }

        DEFINE_OPCODE(IteratorOperation)
            :
        {
            IteratorOperation* code = (IteratorOperation*)programCounter;
            programCounter = InterpreterSlowPath::iteratorOperation(*state, programCounter, registerFile, byteCodeBlock->m_code.data());
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(IteratorNextValue)
            :
        {
            IteratorNextValue* code = (IteratorNextValue*)programCounter;
            ASSERT(code->m_jumpPosition != SIZE_MAX);
            IteratorRecord* record = registerFile[code->m_iteratorRecordRegisterIndex].asPointerValue()->asIteratorRecord();
            // both arms can throw (a detached TypedArray even on the fast one) or run script
            PUBLISH_PROGRAM_COUNTER();
            bool done;
            if (LIKELY(record->m_isFastBuiltinIterator)) {
                // stepping a pristine builtin iterator through advance() is observably
                // identical to the protocol, and skips the IteratorResult object
                auto res = record->fastAdvance(*state);
                done = res.second;
                if (LIKELY(!done)) {
                    registerFile[code->m_dstRegisterIndex] = res.first;
                }
            } else {
                auto stepped = IteratorObject::iteratorStepValue(*state, record);
                done = !stepped.hasValue();
                if (LIKELY(!done)) {
                    registerFile[code->m_dstRegisterIndex] = stepped.value();
                }
            }
            if (UNLIKELY(done)) {
                record->m_done = true;
                CHECK_LOOP_INTERRUPT(code->m_jumpPosition);
                programCounter = code->m_jumpPosition;
            } else {
                ADD_PROGRAM_COUNTER(IteratorNextValue);
            }
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(IteratorBindValue)
            :
        {
            IteratorBindValue* code = (IteratorBindValue*)programCounter;
            IteratorRecord* record = registerFile[code->m_iteratorRecordRegisterIndex].asPointerValue()->asIteratorRecord();
            PUBLISH_PROGRAM_COUNTER();
            // a pristine builtin iterator steps without materializing the
            // IteratorResult object. m_done is set before the step and cleared
            // again only on success, so an abrupt step leaves the record done
            // exactly as the generic path's catch does - without a try block here
            if (LIKELY(!record->m_done && record->m_isFastBuiltinIterator)) {
                record->m_done = true;
                auto res = record->fastAdvance(*state);
                if (UNLIKELY(res.second)) {
                    registerFile[code->m_dstRegisterIndex] = Value();
                } else {
                    record->m_done = false;
                    registerFile[code->m_dstRegisterIndex] = res.first;
                }
            } else {
                InterpreterSlowPath::iteratorBindValueSlowCase(*state, code, registerFile);
            }
            ADVANCE_AND_DISPATCH(IteratorBindValue);
        }

        DEFINE_OPCODE(GetMethod)
            :
        {
            GetMethod* code = (GetMethod*)programCounter;
            InterpreterSlowPath::getMethodOperation(*state, programCounter, registerFile);
            ADVANCE_AND_DISPATCH(GetMethod);
        }

        DEFINE_OPCODE(LoadRegExp)
            :
        {
            LoadRegExp* code = (LoadRegExp*)programCounter;
            // throws SyntaxError on a pattern Yarr rejects
            PUBLISH_PROGRAM_COUNTER();
            registerFile[code->m_registerIndex] = new RegExpObject(*state, code->m_body, code->m_option);
            ADVANCE_AND_DISPATCH(LoadRegExp);
        }

        DEFINE_OPCODE(UnaryDelete)
            :
        {
            UnaryDelete* code = (UnaryDelete*)programCounter;
            InterpreterSlowPath::deleteOperation(*state, state->lexicalEnvironment(), code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(UnaryDelete);
        }

        DEFINE_OPCODE(TemplateOperation)
            :
        {
            TemplateOperation* code = (TemplateOperation*)programCounter;
            InterpreterSlowPath::templateOperation(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(TemplateOperation);
        }

        DEFINE_OPCODE(BinaryInOperation)
            :
        {
            BinaryInOperation* code = (BinaryInOperation*)programCounter;
            InterpreterSlowPath::binaryInOperation(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(BinaryInOperation);
        }

        DEFINE_OPCODE(BinaryInstanceOfOperationInlineCache)
            :
        {
            BinaryInstanceOfOperation* code = (BinaryInstanceOfOperation*)programCounter;
            const Value& rhs = registerFile[code->m_srcIndex1];
            if (LIKELY(rhs.isObject() && code->m_cacheState == BinaryInstanceOfOperation::CacheState::Ready)) {
                bool result;
                if (LIKELY(InterpreterSlowPath::tryInstanceOfInlineCache(*state, code, rhs.asObject(), registerFile[code->m_srcIndex0], result))) {
                    registerFile[code->m_dstIndex] = Value(result);
                    ADVANCE_AND_DISPATCH(BinaryInstanceOfOperation);
                }
            }
            InterpreterSlowPath::instanceOfOperation(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(BinaryInstanceOfOperation);
        }

        DEFINE_OPCODE(BinaryInstanceOfOperation)
            :
        {
            BinaryInstanceOfOperation* code = (BinaryInstanceOfOperation*)programCounter;
            InterpreterSlowPath::instanceOfOperation(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(BinaryInstanceOfOperation);
        }

        DEFINE_OPCODE(MetaPropertyOperation)
            :
        {
            MetaPropertyOperation* code = (MetaPropertyOperation*)programCounter;
            InterpreterSlowPath::metaPropertyOperation(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(MetaPropertyOperation);
        }

        DEFINE_OPCODE(ObjectDefineGetterSetter)
            :
        {
            ObjectDefineGetterSetter* code = (ObjectDefineGetterSetter*)programCounter;
            InterpreterSlowPath::defineObjectGetterSetter(*state, code, byteCodeBlock, registerFile);
            ADVANCE_AND_DISPATCH(ObjectDefineGetterSetter);
        }

        DEFINE_OPCODE(ReturnFunctionSlowCase)
            :
        {
            ReturnFunctionSlowCase* code = (ReturnFunctionSlowCase*)programCounter;
            if (UNLIKELY(state->rareData()->controlFlowRecordStack() && state->rareData()->controlFlowRecordStack()->size())) {
                state->rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsReturn, registerFile[code->m_registerIndex], state->rareData()->controlFlowRecordStack()->size()));
            }
            return Value(Value::EmptyValue);
        }

        DEFINE_OPCODE(CallComplexCase)
            :
        {
            CallComplexCase* code = (CallComplexCase*)programCounter;
            InterpreterSlowPath::callFunctionComplexCase(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(CallComplexCase);
        }

        DEFINE_OPCODE(ThrowStaticErrorOperation)
            :
        {
            ThrowStaticErrorOperation* code = (ThrowStaticErrorOperation*)programCounter;
            PUBLISH_PROGRAM_COUNTER();
            ErrorObject::throwBuiltinError(*state, (ErrorCode)code->m_errorKind, code->m_errorMessage, code->m_templateDataString);
        }

        DEFINE_OPCODE(NewOperationWithSpreadElement)
            :
        {
            NewOperationWithSpreadElement* code = (NewOperationWithSpreadElement*)programCounter;
            const Value& callee = registerFile[code->m_calleeIndex];

            {
                ValueVector spreadArgs;
                InterpreterSlowPath::spreadFunctionArguments(*state, &registerFile[code->m_argumentsStartIndex], code->m_argumentCount, spreadArgs, programCounter);
                registerFile[code->m_resultIndex] = InterpreterSlowPath::constructOperation(*state, registerFile[code->m_calleeIndex], spreadArgs.size(), spreadArgs.data(), programCounter);
            }

            ADVANCE_AND_DISPATCH(NewOperationWithSpreadElement);
        }

        DEFINE_OPCODE(CreateArrayFromIterable)
            :
        {
            CreateArrayFromIterable* code = (CreateArrayFromIterable*)programCounter;
            InterpreterSlowPath::createArrayFromIterable(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(CreateArrayFromIterable);
        }

        DEFINE_OPCODE(ReleaseIteratorRecord)
            :
        {
            ReleaseIteratorRecord* code = (ReleaseIteratorRecord*)programCounter;
            const Value& record = registerFile[code->m_registerIndex];
            if (LIKELY(record.isPointerValue() && record.asPointerValue()->isIteratorRecord())) {
                record.asPointerValue()->asIteratorRecord()->recycle(*state);
            }
            ADVANCE_AND_DISPATCH(ReleaseIteratorRecord);
        }

        DEFINE_OPCODE(SwitchOnInt32SlowCase)
            :
        {
            // a number that is not stored as an int32 still has to hit its case: 1.0 === 1
            SwitchOnInt32* code = (SwitchOnInt32*)programCounter;
            const Value& discriminant = registerFile[code->m_discriminantIndex];
            size_t target = code->m_defaultPosition;
            if (discriminant.isNumber()) {
                const double number = discriminant.asNumber();
                int32_t asInt32;
                // isInt32ConvertibleDouble rejects -0, which is still strict-equal to 0
                if (Value::isInt32ConvertibleDouble(number, asInt32) || (number == 0.0)) {
                    const uint32_t index = static_cast<uint32_t>(asInt32) - static_cast<uint32_t>(code->m_min);
                    if (index < code->m_entryCount) {
                        target = code->table()[index];
                    }
                }
            }
            programCounter = target;
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(SwitchOnValue)
            :
        {
            SwitchOnValue* code = (SwitchOnValue*)programCounter;
            const size_t target = code->find(registerFile[code->m_discriminantIndex]);
            programCounter = (target == SIZE_MAX) ? code->m_defaultPosition : target;
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(BindingRestElement)
            :
        {
            BindingRestElement* code = (BindingRestElement*)programCounter;

            Object* result;
            const Value& iterOrEnum = registerFile[code->m_iterOrEnumIndex];

            if (UNLIKELY(iterOrEnum.asPointerValue()->isEnumerateObject())) {
                ASSERT(iterOrEnum.asPointerValue()->isEnumerateObject());
                EnumerateObject* enumObj = (EnumerateObject*)iterOrEnum.asPointerValue();
                // copying the remaining properties runs their getters
                PUBLISH_PROGRAM_COUNTER();
                result = new Object(*state);
                enumObj->fillRestElement(*state, result);
                registerFile[code->m_iterOrEnumIndex] = Value();
                delete enumObj;
            } else {
                result = InterpreterSlowPath::restBindOperation(*state, iterOrEnum.asPointerValue()->asIteratorRecord(), programCounter);
            }

            registerFile[code->m_dstIndex] = result;
            ADVANCE_AND_DISPATCH(BindingRestElement);
        }

        DEFINE_OPCODE(BlockOperation)
            :
        {
            BlockOperation* code = (BlockOperation*)programCounter;
            InterpreterSlowPath::Continuation next = InterpreterSlowPath::blockOperation(state, code, byteCodeBlock, registerFile);
            if (!next.value.isEmpty()) {
                return next.value;
            }
            state = next.state;
            programCounter = next.programCounter;
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(ReplaceBlockLexicalEnvironmentOperation)
            :
        {
            InterpreterSlowPath::replaceBlockLexicalEnvironmentOperation(*state, programCounter, byteCodeBlock);
            ADVANCE_AND_DISPATCH(ReplaceBlockLexicalEnvironmentOperation);
        }

        DEFINE_OPCODE(EnsureArgumentsObject)
            :
        {
            InterpreterSlowPath::ensureArgumentsObjectOperation(*state, byteCodeBlock, registerFile, programCounter);
            ADVANCE_AND_DISPATCH(EnsureArgumentsObject);
        }

        DEFINE_OPCODE(LoadArgumentsElement)
            :
        {
            LoadArgumentsElement* code = (LoadArgumentsElement*)programCounter;
            InterpreterSlowPath::loadArgumentsElementOperation(*state, byteCodeBlock, code, registerFile);
            ADVANCE_AND_DISPATCH(LoadArgumentsElement);
        }

        DEFINE_OPCODE(TaggedTemplateOperation)
            :
        {
            programCounter = InterpreterSlowPath::taggedTemplateOperation(*state, programCounter, registerFile, byteCodeBlock->m_code.data(), byteCodeBlock);
            NEXT_INSTRUCTION();
        }

        DEFINE_OPCODE(ResolveNameAddress)
            :
        {
            ResolveNameAddress* code = (ResolveNameAddress*)programCounter;
            InterpreterSlowPath::resolveNameAddress(*state, code, registerFile, byteCodeBlock);
            ADVANCE_AND_DISPATCH(ResolveNameAddress);
        }

        DEFINE_OPCODE(StoreByNameWithAddress)
            :
        {
            StoreByNameWithAddress* code = (StoreByNameWithAddress*)programCounter;
            InterpreterSlowPath::storeByNameWithAddress(*state, code, registerFile);
            ADVANCE_AND_DISPATCH(StoreByNameWithAddress);
        }

        DEFINE_OPCODE(GetTypedArrayObject)
            :
        {
            GetTypedArrayObject* code = (GetTypedArrayObject*)programCounter;
            const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
            const Value& property = registerFile[code->m_propertyRegisterIndex];
            if (LIKELY(willBeObject.isObject())) {
                Object* obj = willBeObject.asObject();
                if (LIKELY(obj->hasTypedArrayObjectTag())) {
                    if (LIKELY(property.isUInt32())) {
                        TypedArrayObject* arr = static_cast<TypedArrayObject*>(obj);
                        uint32_t idx = property.asUInt32();
                        // Buffer updates clear the cached address on detach or out-of-bounds.
                        if (LIKELY(static_cast<size_t>(idx) < arr->arrayLength())) {
                            registerFile[code->m_storeRegisterIndex] = arr->getDirectTypedArrayElement(*state, idx);
                            ADVANCE_AND_DISPATCH(GetTypedArrayObject);
                        }
                    }
                } else {
                    // This site was specialized for TypedArray but is now seeing another receiver.
                    // Hand it back to the generic handler instead of demoting it to the slow case,
                    // so that a polymorphic site keeps the inline ArrayObject fast path. The opcode
                    // is left alone, so this never ping-pongs; GetObject and GetTypedArrayObject are
                    // the same size, so the generic handler advances the program counter correctly.
                    JUMP_INSTRUCTION(GetObject);
                }
            }
            JUMP_INSTRUCTION(GetObjectOpcodeSlowCase);
        }

#define DEFINE_SPECIALIZED_GET_TYPEDARRAY_OPCODE(name)                                                                                           \
    DEFINE_OPCODE(Get##name##ArrayObject)                                                                                                        \
        :                                                                                                                                        \
    {                                                                                                                                            \
        Get##name##ArrayObject* code = (Get##name##ArrayObject*)programCounter;                                                                  \
        const Value& willBeObject = registerFile[code->m_objectRegisterIndex];                                                                   \
        const Value& property = registerFile[code->m_propertyRegisterIndex];                                                                     \
        if (LIKELY(willBeObject.isObject())) {                                                                                                   \
            Object* obj = willBeObject.asObject();                                                                                               \
            if (LIKELY(obj->hasTypedArrayObjectTag())) {                                                                                         \
                TypedArrayObject* arr = static_cast<TypedArrayObject*>(obj);                                                                     \
                if (LIKELY(arr->typedArrayType() == TypedArrayType::name)) {                                                                     \
                    if (LIKELY(property.isUInt32())) {                                                                                           \
                        uint32_t idx = property.asUInt32();                                                                                      \
                        if (LIKELY(static_cast<size_t>(idx) < arr->arrayLength())) {                                                             \
                            registerFile[code->m_storeRegisterIndex] = arr->getDirectTypedArrayElementOfType<TypedArrayType::name>(*state, idx); \
                            ADD_PROGRAM_COUNTER(Get##name##ArrayObject);                                                                         \
                            NEXT_INSTRUCTION();                                                                                                  \
                        }                                                                                                                        \
                    }                                                                                                                            \
                } else {                                                                                                                         \
                    code->changeOpcode(Opcode::GetTypedArrayObjectOpcode);                                                                       \
                    JUMP_INSTRUCTION(GetTypedArrayObject);                                                                                       \
                }                                                                                                                                \
            } else {                                                                                                                             \
                JUMP_INSTRUCTION(GetObject);                                                                                                     \
            }                                                                                                                                    \
        }                                                                                                                                        \
        JUMP_INSTRUCTION(GetObjectOpcodeSlowCase);                                                                                               \
    }

        FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(DEFINE_SPECIALIZED_GET_TYPEDARRAY_OPCODE)
#undef DEFINE_SPECIALIZED_GET_TYPEDARRAY_OPCODE

        DEFINE_OPCODE(SetTypedArrayObjectOperation)
            :
        {
            SetTypedArrayObjectOperation* code = (SetTypedArrayObjectOperation*)programCounter;
            const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
            const Value& property = registerFile[code->m_propertyRegisterIndex];
            if (LIKELY(willBeObject.isObject())) {
                Object* obj = willBeObject.asObject();
                if (LIKELY(obj->hasTypedArrayObjectTag())) {
                    if (LIKELY(property.isUInt32())) {
                        TypedArrayObject* arr = static_cast<TypedArrayObject*>(obj);
                        uint32_t idx = property.asUInt32();
                        const Value& value = registerFile[code->m_loadRegisterIndex];
                        // Restricted to Numbers stored into a non-BigInt array: that conversion runs no
                        // user code and cannot throw. BigInt arrays take the slow case directly.
                        if (LIKELY(static_cast<size_t>(idx) < arr->arrayLength() && value.isNumber()
                                   && arr->typedArrayType() < TypedArrayType::BigInt64)) {
                            arr->setDirectTypedArrayElementNumeric(*state, idx, value);
                            ADVANCE_AND_DISPATCH(SetTypedArrayObjectOperation);
                        }
                    }
                } else {
                    // See the comment in GetTypedArrayObject: hand a now-polymorphic site back to the
                    // generic handler so it keeps the inline ArrayObject fast path.
                    JUMP_INSTRUCTION(SetObjectOperation);
                }
            }
            JUMP_INSTRUCTION(SetObjectOpcodeSlowCase);
        }

#define DEFINE_SPECIALIZED_SET_TYPEDARRAY_OPCODE(name)                                                   \
    DEFINE_OPCODE(Set##name##ArrayObjectOperation)                                                       \
        :                                                                                                \
    {                                                                                                    \
        Set##name##ArrayObjectOperation* code = (Set##name##ArrayObjectOperation*)programCounter;        \
        const Value& willBeObject = registerFile[code->m_objectRegisterIndex];                           \
        const Value& property = registerFile[code->m_propertyRegisterIndex];                             \
        if (LIKELY(willBeObject.isObject())) {                                                           \
            Object* obj = willBeObject.asObject();                                                       \
            if (LIKELY(obj->hasTypedArrayObjectTag())) {                                                 \
                TypedArrayObject* arr = static_cast<TypedArrayObject*>(obj);                             \
                if (LIKELY(arr->typedArrayType() == TypedArrayType::name)) {                             \
                    if (LIKELY(property.isUInt32())) {                                                   \
                        uint32_t idx = property.asUInt32();                                              \
                        const Value& value = registerFile[code->m_loadRegisterIndex];                    \
                        if (LIKELY(static_cast<size_t>(idx) < arr->arrayLength() && value.isNumber())) { \
                            arr->setDirectTypedArrayElementNumericOfType<TypedArrayType::name>(          \
                                *state, idx, value);                                                     \
                            ADD_PROGRAM_COUNTER(Set##name##ArrayObjectOperation);                        \
                            NEXT_INSTRUCTION();                                                          \
                        }                                                                                \
                    }                                                                                    \
                } else {                                                                                 \
                    code->changeOpcode(Opcode::SetTypedArrayObjectOperationOpcode);                      \
                    JUMP_INSTRUCTION(SetTypedArrayObjectOperation);                                      \
                }                                                                                        \
            } else {                                                                                     \
                JUMP_INSTRUCTION(SetObjectOperation);                                                    \
            }                                                                                            \
        }                                                                                                \
        JUMP_INSTRUCTION(SetObjectOpcodeSlowCase);                                                       \
    }

        FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(DEFINE_SPECIALIZED_SET_TYPEDARRAY_OPCODE)
#undef DEFINE_SPECIALIZED_SET_TYPEDARRAY_OPCODE

        DEFINE_OPCODE(TypeofIs)
            :
        {
            TypeofIs* code = (TypeofIs*)programCounter;
            registerFile[code->m_dstIndex] = Value(matchesTypeof(registerFile[code->m_srcIndex], code->m_kind) != code->m_negate);
            ADVANCE_AND_DISPATCH(TypeofIs);
        }

        DEFINE_OPCODE(JumpIfTypeof)
            :
        {
            JumpIfTypeof* code = (JumpIfTypeof*)programCounter;
            if (matchesTypeof(registerFile[code->m_srcIndex], code->m_kind) == code->m_jumpIfMatch) {
                CHECK_LOOP_INTERRUPT(code->m_jumpPosition);
                programCounter = code->m_jumpPosition;
                NEXT_INSTRUCTION();
            }
            ADVANCE_AND_DISPATCH(JumpIfTypeof);
        }

        // Rarely-used; see InterpreterSlowPath::setExecutionStateInStrictModeOperation.
#if defined(ENABLE_TCO)
        // Tail recursion
        DEFINE_OPCODE(TailRecursion)
            :
        {
            TailRecursion* code = (TailRecursion*)programCounter;
            const Value& callee = registerFile[code->m_calleeIndex];

            if (UNLIKELY(callee != Value(state->lexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->functionObject()))) {
                // goto slow path
                return InterpreterSlowPath::tailRecursionSlowCase(*state, code, byteCodeBlock, callee, registerFile);
            }

            if (UNLIKELY(!state->inTCO())) {
#if defined(ENABLE_TCO_DEBUG)
                ExecutionState* newState = InterpreterSlowPath::createExecutionStateForTailCall(state, callee.asPointerValue()->asScriptFunctionObject(), byteCodeBlock);
                // the caller's frame stays in the chain for debugging, so record where it was
                PUBLISH_PROGRAM_COUNTER();
                state = newState;
#endif
                // At the start of tail call, we need to allocate a buffer for arguments
                // because recursive tail call reuses this buffer
                state->initTCOWithBuffer(ThreadLocal::tcoBuffer());
            }
            state->m_argc = code->m_argumentCount;

            // fast tail recursion
            ASSERT(callee.isObject() && callee.asObject()->isScriptFunctionObject());
            ASSERT(callee.asObject()->asScriptFunctionObject()->codeBlock() == byteCodeBlock->codeBlock());
            ASSERT(state->inTCO() && (state->m_argc <= TCO_ARGUMENT_COUNT_LIMIT));
#ifndef NDEBUG
            // check this value
            if (code->m_receiverIndex == REGISTER_LIMIT) {
                if (state->inStrictMode()) {
                    ASSERT(registerFile[byteCodeBlock->m_requiredOperandRegisterNumber].isUndefined());
                } else {
                    ASSERT(registerFile[byteCodeBlock->m_requiredOperandRegisterNumber] == Value(state->context()->globalObjectProxy()));
                }
            }
#endif

            // its safe to overwrite arguments because old arguments are no longer necessary
            for (size_t i = 0; i < state->m_argc; i++) {
                state->m_argv[i] = registerFile[code->m_argumentsStartIndex + i];
            }

            if (code->m_receiverIndex != REGISTER_LIMIT) {
                const Value& receiver = registerFile[code->m_receiverIndex];
                if (state->inStrictMode()) {
                    registerFile[byteCodeBlock->m_requiredOperandRegisterNumber] = receiver;
                } else {
                    if (receiver.isUndefinedOrNull()) {
                        registerFile[byteCodeBlock->m_requiredOperandRegisterNumber] = state->context()->globalObjectProxy();
                    } else {
                        registerFile[byteCodeBlock->m_requiredOperandRegisterNumber] = receiver.toObject(*state);
                    }
                }
            }

            // set programCounter
            CHECK_EXECUTION_INTERRUPT();
            programCounter = reinterpret_cast<size_t>(byteCodeBlock->m_code.data());

            NEXT_INSTRUCTION();
        }

        // TCO : general tail call optimization
        DEFINE_OPCODE(TailCall)
            :
        {
            TailCall* code = (TailCall*)programCounter;
            ASSERT(state->lexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord());
            ASSERT(byteCodeBlock->m_codeBlock->isTailCallTarget(code->m_argumentCount));
            ASSERT(code->m_argumentCount <= TCO_ARGUMENT_COUNT_LIMIT);

            const Value& calleeValue = registerFile[code->m_calleeIndex];

            if (calleeValue.isObject() && calleeValue.asObject()->canBeTailCallTargetRuntime(code->m_argumentCount)) {
                InterpreterSlowPath::TailCallPreparation prepared = InterpreterSlowPath::prepareTailCallOptimization(state, code, calleeValue.asObject()->asScriptFunctionObject(), byteCodeBlock, programCounter, registerFile);
                if (!prepared.thisValue.isEmpty()) {
                    state = prepared.state;
                    byteCodeBlock = prepared.byteCodeBlock;
                    CHECK_EXECUTION_INTERRUPT();
                    programCounter = reinterpret_cast<size_t>(byteCodeBlock->m_code.data());
                    ASSERT(byteCodeBlock == calleeValue.asObject()->asScriptFunctionObject()->interpretedCodeBlock()->byteCodeBlock());

                    if (UNLIKELY(!state->lexicalEnvironment())) {
                        // should allocate environment stuctures on the stack
                        ScriptFunctionObject* callee = calleeValue.asObject()->asScriptFunctionObject();
                        FunctionEnvironmentRecord* record = new (alloca(sizeof(FunctionEnvironmentRecordOnStack<false, false>))) FunctionEnvironmentRecordOnStack<false, false>(callee);
                        LexicalEnvironment* lexEnv = new (alloca(sizeof(LexicalEnvironment))) LexicalEnvironment(record, InterpreterSlowPath::outerEnvironment(callee).unwrap()
#ifndef NDEBUG
                                                                                                                             ,
                                                                                                                 false
#endif
                        );
                        state->m_lexicalEnvironment = lexEnv;
                    }

                    // set this value
                    registerFile[byteCodeBlock->m_requiredOperandRegisterNumber] = prepared.thisValue;
#if defined(ESCARGOT_V8_COMPAT)
                    state->m_stackReceiver = registerFile + byteCodeBlock->m_requiredOperandRegisterNumber;
#endif

                    // directly jump to the first bytecode of callee
                    NEXT_INSTRUCTION();
                }
            }

            // goto slow path
            return InterpreterSlowPath::tailCallSlowCase(*state, code, calleeValue, registerFile);
        }

        // TCO : tail recursion case in catch or finally block
        DEFINE_OPCODE(TailRecursionInTry)
            :
        {
            TailRecursionInTry* code = (TailRecursionInTry*)programCounter;
            const Value& callee = registerFile[code->m_calleeIndex];

            if (UNLIKELY(callee != Value(state->resolveCallee()))) {
                // should call resolveCallee because try-catch-finally block is executed in a sub-interpreter
                // goto slow path
                code->changeOpcode(Opcode::CallOpcode);
                PUBLISH_PROGRAM_COUNTER();
                if (UNLIKELY(!callee.isObject())) {
                    ErrorObject::throwBuiltinError(*state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
                }

                // Return F.[[Call]](V, argumentsList).
                registerFile[code->m_resultIndex] = callee.asObject()->call(*state, Value(), code->m_argumentCount, &registerFile[code->m_argumentsStartIndex]);

                ADVANCE_AND_DISPATCH(Call);
            }

            ASSERT(callee.isObject() && callee.asObject()->isScriptFunctionObject());
            ASSERT(callee.asObject()->asScriptFunctionObject()->codeBlock() == byteCodeBlock->codeBlock());
            ASSERT(state->rareData()->controlFlowRecordStack() && state->rareData()->controlFlowRecordStack()->size());

            // postpone recursion call
            // because we need to close the current interpreter routine which is called inside try operation
            state->rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsRecursion, callee, code->m_argumentCount, code->m_argumentsStartIndex));
            return Value(Value::EmptyValue);
        }
#endif

#ifdef ESCARGOT_DEBUGGER
        DEFINE_OPCODE(BreakpointDisabled)
            :
        {
            if (state->context()->debuggerEnabled()) {
                PUBLISH_PROGRAM_COUNTER();
                bool restart = state->context()->debugger()->processDisabledBreakpoint(byteCodeBlock, (uint32_t)(programCounter - (size_t)byteCodeBlock->m_code.data()), state);
                if (restart) {
                    return Value(true);
                }
            }

            ADVANCE_AND_DISPATCH(BreakpointDisabled);
        }

        DEFINE_OPCODE(BreakpointEnabled)
            :
        {
            if (state->context()->debuggerEnabled()) {
                PUBLISH_PROGRAM_COUNTER();
                bool restart = state->context()->debugger()->stopAtBreakpoint(byteCodeBlock, (uint32_t)(programCounter - (size_t)byteCodeBlock->m_code.data()), state);
                if (restart) {
                    return Value(true);
                }
            }

            ADVANCE_AND_DISPATCH(BreakpointEnabled);
        }
#endif /* ESCARGOT_DEBUGGER */

        DEFINE_OPCODE(FillOpcodeTable)
            :
        {
#if defined(COMPILER_GCC) && __GNUC__ >= 9
            __attribute__((cold));
#endif
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
#if !defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER_INIT_WITH_NULL)
#if __SIZEOF_POINTER__ == 8
#define BOOTSTRAP_ADDRESS_DIRECTIVE ".balign 8\nescargotOpcodeTableBootstrap: .quad "
#else
#define BOOTSTRAP_ADDRESS_DIRECTIVE ".balign 4\nescargotOpcodeTableBootstrap: .long "
#endif
#if defined(__thumb__)
#define BOOTSTRAP_THUMB_BIT "+1"
#else
#define BOOTSTRAP_THUMB_BIT ""
#endif
            // Emit a data relocation to the compiler's label. The constructor
            // reads the relocated address before calling interpret(), including
            // when LTO assigns the final name and location of the label.
            asm volatile(".pushsection .data.rel.ro,\"aw\"\n"
                         ".globl escargotOpcodeTableBootstrap\n"
                         ".hidden escargotOpcodeTableBootstrap\n" BOOTSTRAP_ADDRESS_DIRECTIVE "%l0" BOOTSTRAP_THUMB_BIT "\n"
                         ".popsection\n" : : "X"(&&FillOpcodeTableOpcodeLbl));
#undef BOOTSTRAP_ADDRESS_DIRECTIVE
#undef BOOTSTRAP_THUMB_BIT
#endif

            // The label addresses must be computed here, in this cold block. Passing each
            // one through an empty asm makes it opaque to the optimizer; without that,
            // GCC's SLP vectorizer packs them into SSE constants and materializes the
            // whole table in interpret()'s entry block, so every JS call pays for it
            // (i686: 314 extra instructions per call) even though this runs once.
#define OPAQUE_LABEL_ADDRESS(dest, opcode) \
    void* dest = &&opcode##OpcodeLbl;      \
    asm volatile(""                        \
                 : "+r"(dest));

#if defined(ENABLE_CODE_CACHE)
#define REGISTER_TABLE(opcode)                                                                  \
    {                                                                                           \
        OPAQUE_LABEL_ADDRESS(labelAddress, opcode)                                              \
        g_opcodeTable.m_addressTable[opcode##Opcode] = labelAddress;                            \
        g_opcodeTable.m_opcodeMap.insert(std::make_pair(labelAddress, (size_t)opcode##Opcode)); \
    }
#else
#define REGISTER_TABLE(opcode)                                       \
    {                                                                \
        OPAQUE_LABEL_ADDRESS(labelAddress, opcode)                   \
        g_opcodeTable.m_addressTable[opcode##Opcode] = labelAddress; \
    }
#endif
            FOR_EACH_BYTECODE(REGISTER_TABLE);
#undef REGISTER_TABLE
#undef OPAQUE_LABEL_ADDRESS
#endif
            return Value();
        }

        DEFINE_DEFAULT

#ifdef ESCARGOT_DEBUGGER
    } catch (const Value& err) {
        if (state->context()->debuggerEnabled() && !state->context()->isStoppingOnExceptionInProgress()) {
            state->context()->setStoppingOnExceptionInProgress(true);
            const auto offset = static_cast<uint32_t>(programCounter - reinterpret_cast<size_t>(byteCodeBlock->m_code.data()));
            PUBLISH_PROGRAM_COUNTER();
            state->context()->debugger()->stopAtException(byteCodeBlock, offset, state, &err);
        }
        throw;
#endif /* ESCARGOT_DEBUGGER */
    }

    ASSERT_NOT_REACHED();

    return Value();
#undef CHECK_EXECUTION_INTERRUPT
#undef CHECK_LOOP_INTERRUPT
#undef PUBLISH_PROGRAM_COUNTER
#undef ADVANCE_AND_DISPATCH
}

// Whether code is in the parameters of a function, or in a function or eval located there
static ALWAYS_INLINE bool isInParameterScope(ByteCodeBlock* byteCodeBlock, size_t programCounter)
{
    return byteCodeBlock->m_isInParameterScope || programCounter - reinterpret_cast<size_t>(byteCodeBlock->m_code.data()) < byteCodeBlock->m_parameterCodeEnd;
}

// Code in the parameters of a function, closures and eval included, does not see the variables of its body, as in InterpretedCodeBlock::indexedIdentifierInfo()
static bool isHiddenFromParameterScope(ExecutionState& state, EnvironmentRecord* record, const AtomicString& name, ByteCodeBlock* byteCodeBlock, size_t programCounter)
{
    if (!record->isDeclarativeEnvironmentRecord() || !record->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord()) {
        return false;
    }
    FunctionEnvironmentRecord* functionRecord = record->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord();
    InterpretedCodeBlock* function = interpreterCodeBlock(functionRecord->functionObject());
    if (LIKELY(!function->functionBodyBlockIndex())) {
        return false;
    }

    InterpretedCodeBlock* origin = byteCodeBlock->m_codeBlock;
    bool inParameters;
    if (origin == function) {
        inParameters = programCounter - reinterpret_cast<size_t>(byteCodeBlock->m_code.data()) < byteCodeBlock->m_parameterCodeEnd;
    } else {
        while (origin && origin->parent() != function) {
            origin = origin->parent();
        }
        if (!origin) {
            return false;
        }
        inParameters = origin->isEvalCode() ? origin->isEvalCodeInParameterScope() : origin->lexicalBlockIndexFunctionLocatedIn() < function->functionBodyBlockIndex();
    }

    if (!inParameters || function->isVarNameVisibleFromParameterScope(name)) {
        return false;
    }
    return function->findVarName(name) != SIZE_MAX && !functionRecord->isDeclaredByEvalInParameterScope(state, name);
}

NEVER_INLINE EnvironmentRecord* InterpreterSlowPath::getBindedEnvironmentRecordByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, ByteCodeBlock* byteCodeBlock, size_t programCounter, Value& bindedValue)
{
    bool inParameterScope = isInParameterScope(byteCodeBlock, programCounter);
    while (env) {
        if (UNLIKELY(inParameterScope) && isHiddenFromParameterScope(state, env->record(), name, byteCodeBlock, programCounter)) {
            env = env->outerEnvironment();
            continue;
        }
        EnvironmentRecord::GetBindingValueResult result = env->record()->getBindingValue(state, name);
        if (result.m_hasBindingValue) {
            bindedValue = result.m_value;
            return env->record();
        }
        env = env->outerEnvironment();
    }

    ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
    return NULL;
}

template <bool inParameterScope>
static ALWAYS_INLINE Value loadByNameImpl(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, ByteCodeBlock* byteCodeBlock, size_t programCounter, bool throwException, Value* receiver)
{
    while (env) {
        if (inParameterScope && isHiddenFromParameterScope(state, env->record(), name, byteCodeBlock, programCounter)) {
            env = env->outerEnvironment();
            continue;
        }
        EnvironmentRecord::GetBindingValueResult result = env->record()->getBindingValue(state, name);
        if (result.m_hasBindingValue) {
            // EvaluateCall uses WithBaseObject from the same Reference as
            // the callee. Resolve both before argument evaluation, without
            // reading a with object's getter or @@unscopables a second time.
            if (receiver && env->record()->isObjectEnvironmentRecord()) {
                *receiver = Value(env->record()->asObjectEnvironmentRecord()->bindingObject());
            }
            return result.m_value;
        }
        env = env->outerEnvironment();
    }

    if (UNLIKELY((bool)state.context()->virtualIdentifierCallback())) {
        Value virtialIdResult = state.context()->virtualIdentifierCallback()(state, name.string());
        if (!virtialIdResult.isEmpty())
            return virtialIdResult;
    }

    if (throwException)
        ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);

    return Value();
}

NEVER_INLINE Value InterpreterSlowPath::loadByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, ByteCodeBlock* byteCodeBlock, size_t programCounter, bool throwException, Value* receiver)
{
    publishProgramCounter(state, programCounter);
    if (receiver) {
        *receiver = Value();
    }
    // Lookups outside parameter scopes, by far the most common, take the loop without the check
    if (UNLIKELY(isInParameterScope(byteCodeBlock, programCounter))) {
        return loadByNameImpl<true>(state, env, name, byteCodeBlock, programCounter, throwException, receiver);
    }
    return loadByNameImpl<false>(state, env, name, byteCodeBlock, programCounter, throwException, receiver);
}

template <bool inParameterScope>
static ALWAYS_INLINE void storeByNameImpl(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, const Value& value, ByteCodeBlock* byteCodeBlock, size_t programCounter)
{
    while (env) {
        if (inParameterScope && isHiddenFromParameterScope(state, env->record(), name, byteCodeBlock, programCounter)) {
            env = env->outerEnvironment();
            continue;
        }
        auto result = env->record()->hasBinding(state, name);
        if (result.m_index != SIZE_MAX) {
            env->record()->setMutableBindingByBindingSlot(state, result, name, value);
            return;
        }
        env = env->outerEnvironment();
    }
    if (state.inStrictMode()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
    }
    GlobalObject* o = state.context()->globalObject();
    o->setThrowsExceptionWhenStrictMode(state, name, value, o);
}

NEVER_INLINE void InterpreterSlowPath::storeByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, const Value& value, ByteCodeBlock* byteCodeBlock, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    if (UNLIKELY(isInParameterScope(byteCodeBlock, programCounter))) {
        storeByNameImpl<true>(state, env, name, value, byteCodeBlock, programCounter);
    } else {
        storeByNameImpl<false>(state, env, name, value, byteCodeBlock, programCounter);
    }
}

NEVER_INLINE void InterpreterSlowPath::initializeByName(ExecutionState& state, LexicalEnvironment* env, const AtomicString& name, bool isLexicallyDeclaredName, const Value& value, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    if (isLexicallyDeclaredName) {
        state.lexicalEnvironment()->record()->initializeBinding(state, name, value);
    } else {
        while (env) {
            if (env->record()->isVarDeclarationTarget()) {
                auto result = env->record()->hasBinding(state, name);
                if (result.m_index != SIZE_MAX) {
                    env->record()->initializeBinding(state, name, value);
                    return;
                }
            }
            env = env->outerEnvironment();
        }
        ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
    }
}

NEVER_INLINE void InterpreterSlowPath::resolveNameAddress(ExecutionState& state, ResolveNameAddress* code, Value* registerFile, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, code);
    LexicalEnvironment* env = state.lexicalEnvironment();
    int64_t count = 0;
    bool inParameterScope = isInParameterScope(byteCodeBlock, reinterpret_cast<size_t>(code));
    while (env) {
        if (UNLIKELY(inParameterScope) && isHiddenFromParameterScope(state, env->record(), code->m_name, byteCodeBlock, reinterpret_cast<size_t>(code))) {
            count++;
            env = env->outerEnvironment();
            continue;
        }
        auto result = env->record()->hasBinding(state, code->m_name);
        if (result.m_index != SIZE_MAX) {
            // NOTE checking unscopables on hasBinding is impossible.
            // because storeByNameWithAddress needs to call hasBinding also.
            // If envRec.[[IsWithEnvironment]] is false, return true. skipped
            // ObjectEnvironmentRecord is created only for with statement, so `IsWithEnvironment` is always true.
            bool foundUnscopables = false;
            if (env->record()->isObjectEnvironmentRecord()) {
                ObjectPropertyName propertyName(code->m_name);
                auto obj = env->record()->asObjectEnvironmentRecord()->bindingObject();
                Value unscopables = obj->get(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().unscopables)).value(state, obj);
                if (UNLIKELY(unscopables.isObject() && unscopables.asObject()->get(state, propertyName).value(state, unscopables).toBoolean())) {
                    foundUnscopables = true;
                }
            }
            if (!foundUnscopables) {
                registerFile[code->m_registerIndex] = Value(count);
                return;
            }
        }
        count++;
        env = env->outerEnvironment();
    }
    registerFile[code->m_registerIndex] = Value(-1);
}

NEVER_INLINE void InterpreterSlowPath::storeByNameWithAddress(ExecutionState& state, StoreByNameWithAddress* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    LexicalEnvironment* env = state.lexicalEnvironment();
    const Value& value = registerFile[code->m_valueRegisterIndex];
    int64_t count = registerFile[code->m_addressRegisterIndex].toNumber(state);
    if (count != -1) {
        int64_t idx = 0;
        while (env) {
            if (idx == count) {
                EnvironmentRecord::BindingSlot slot = env->record()->hasBinding(state, code->m_name);
                // If slot.m_index == SIZE_MAX, binding was deleted (e.g., delete in with statement)
                // For ObjectEnvironmentRecord (with statement), set to binding object instead of calling setMutableBindingByBindingSlot
                if (slot.m_index == SIZE_MAX) {
                    if (env->record()->isObjectEnvironmentRecord()) {
                        Object* bindingObj = env->record()->asObjectEnvironmentRecord()->bindingObject();
                        if (state.inStrictMode()) {
                            ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, code->m_name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
                        }
                        bindingObj->setThrowsExceptionWhenStrictMode(state, code->m_name, value, bindingObj);
                        return;
                    } else {
                        if (state.inStrictMode()) {
                            ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, code->m_name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
                        }
                        GlobalObject* o = state.context()->globalObject();
                        o->setThrowsExceptionWhenStrictMode(state, code->m_name, value, o);
                        return;
                    }
                }
                env->record()->setMutableBindingByBindingSlot(state, slot, code->m_name, value);
                return;
            }
            idx++;
            env = env->outerEnvironment();
        }
    }
    if (state.inStrictMode()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, code->m_name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
    }
    GlobalObject* o = state.context()->globalObject();
    o->setThrowsExceptionWhenStrictMode(state, code->m_name, value, o);
}

NEVER_INLINE Value InterpreterSlowPath::plusSlowCase(ExecutionState& state, const Value& left, const Value& right, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    Value ret(Value::ForceUninitialized);
    Value lval(Value::ForceUninitialized);
    Value rval(Value::ForceUninitialized);

    // https://www.ecma-international.org/ecma-262/#sec-addition-operator-plus
    // Let lref be the result of evaluating AdditiveExpression.
    // Let lval be ? GetValue(lref).
    // Let rref be the result of evaluating MultiplicativeExpression.
    // Let rval be ? GetValue(rref).
    // Let lprim be ? ToPrimitive(lval).
    // Let rprim be ? ToPrimitive(rval).
    lval = left.toPrimitive(state);
    rval = right.toPrimitive(state);

    // If Type(lprim) is String or Type(rprim) is String, then
    if (lval.isString() || rval.isString()) {
        // Let lstr be ? ToString(lprim).
        // Let rstr be ? ToString(rprim).
        // Return the string-concatenation of lstr and rstr.
        ret = RopeString::createRopeString(lval.toString(state), rval.toString(state), &state);
    } else {
        // Let lnum be ? ToNumeric(lprim).
        auto lnum = lval.toNumeric(state);
        // Let rnum be ? ToNumeric(rprim).
        auto rnum = rval.toNumeric(state);
        // If Type(lnum) is different from Type(rnum), throw a TypeError exception.
        if (UNLIKELY(lnum.second != rnum.second)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
        }
        // Let T be Type(lnum).
        // Return T::add(lnum, rnum).
        if (UNLIKELY(lnum.second)) {
            ret = Value(lnum.first.asBigInt()->addition(state, rnum.first.asBigInt()));
        } else {
            ret = Value(Value::DoubleToIntConvertibleTestNeeds, lnum.first.asNumber() + rnum.first.asNumber());
        }
    }

    return ret;
}

NEVER_INLINE Value InterpreterSlowPath::minusSlowCase(ExecutionState& state, const Value& left, const Value& right, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    // https://www.ecma-international.org/ecma-262/#sec-subtraction-operator-minus
    // Let lref be the result of evaluating AdditiveExpression.
    // Let lval be ? GetValue(lref).
    // Let rref be the result of evaluating MultiplicativeExpression.
    // Let rval be ? GetValue(rref).
    // Let lnum be ? ToNumeric(lval).
    // Let rnum be ? ToNumeric(rval).
    auto lnum = left.toNumeric(state);
    auto rnum = right.toNumeric(state);
    // If Type(lnum) is different from Type(rnum), throw a TypeError exception.
    if (UNLIKELY(lnum.second != rnum.second)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
    }
    // Let T be Type(lnum).
    // Return T::subtract(lnum, rnum).
    if (UNLIKELY(lnum.second)) {
        return Value(lnum.first.asBigInt()->subtraction(state, rnum.first.asBigInt()));
    } else {
        return Value(Value::DoubleToIntConvertibleTestNeeds, lnum.first.asNumber() - rnum.first.asNumber());
    }
}

NEVER_INLINE Value InterpreterSlowPath::multiplySlowCase(ExecutionState& state, const Value& left, const Value& right, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    auto lnum = left.toNumeric(state);
    auto rnum = right.toNumeric(state);
    if (UNLIKELY(lnum.second != rnum.second)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
    }
    if (UNLIKELY(lnum.second)) {
        return Value(lnum.first.asBigInt()->multiply(state, rnum.first.asBigInt()));
    } else {
        return Value(Value::DoubleToIntConvertibleTestNeeds, lnum.first.asNumber() * rnum.first.asNumber());
    }
}

NEVER_INLINE Value InterpreterSlowPath::divisionSlowCase(ExecutionState& state, const Value& left, const Value& right, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    auto lnum = left.toNumeric(state);
    auto rnum = right.toNumeric(state);
    if (UNLIKELY(lnum.second != rnum.second)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
    }
    if (UNLIKELY(lnum.second)) {
        if (UNLIKELY(rnum.first.asBigInt()->isZero())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, ErrorObject::Messages::DivisionByZero);
        }
        return Value(lnum.first.asBigInt()->division(state, rnum.first.asBigInt()));
    } else {
        return Value(Value::DoubleToIntConvertibleTestNeeds, lnum.first.asNumber() / rnum.first.asNumber());
    }
}

NEVER_INLINE Value InterpreterSlowPath::unaryMinusSlowCase(ExecutionState& state, const Value& src, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    auto r = src.toNumeric(state);
    if (r.second) {
        return r.first.asBigInt()->negativeValue(state);
    } else {
        return Value(Value::DoubleToIntConvertibleTestNeeds, -r.first.asNumber());
    }
}

NEVER_INLINE Value InterpreterSlowPath::modOperation(ExecutionState& state, const Value& left, const Value& right, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    Value ret(Value::ForceUninitialized);

    int32_t intLeft;
    int32_t intRight;
    if (left.isInt32() && ((intLeft = left.asInt32()) > 0) && right.isInt32() && (intRight = right.asInt32())) {
        ret = Value(intLeft % intRight);
    } else {
        auto lnum = left.toNumeric(state);
        auto rnum = right.toNumeric(state);
        if (UNLIKELY(lnum.second != rnum.second)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
        }
        if (UNLIKELY(lnum.second)) {
            if (UNLIKELY(rnum.first.asBigInt()->isZero())) {
                ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, ErrorObject::Messages::DivisionByZero);
            }
            return Value(lnum.first.asBigInt()->remainder(state, rnum.first.asBigInt()));
        }

        double lvalue = lnum.first.asNumber();
        double rvalue = rnum.first.asNumber();
        // http://www.ecma-international.org/ecma-262/5.1/#sec-11.5.3
        if (std::isnan(lvalue) || std::isnan(rvalue)) {
            ret = Value(Value::NanInit);
        } else if (std::isinf(lvalue) || rvalue == 0 || rvalue == -0.0) {
            ret = Value(Value::NanInit);
        } else if (std::isinf(rvalue)) {
            ret = Value(Value::DoubleToIntConvertibleTestNeeds, lvalue);
        } else if (lvalue == 0.0) {
            if (std::signbit(lvalue))
                ret = Value(Value::EncodeAsDouble, -0.0);
            else
                ret = Value(0);
        } else {
            bool isLNeg = lvalue < 0.0;
            lvalue = std::abs(lvalue);
            rvalue = std::abs(rvalue);
            double r = fmod(lvalue, rvalue);
            if (isLNeg)
                r = -r;
            ret = Value(Value::DoubleToIntConvertibleTestNeeds, r);
        }
    }

    return ret;
}

NEVER_INLINE Value InterpreterSlowPath::exponentialOperation(ExecutionState& state, const Value& left, const Value& right, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    Value ret(Value::ForceUninitialized);

    auto lnum = left.toNumeric(state);
    auto rnum = right.toNumeric(state);
    if (UNLIKELY(lnum.second != rnum.second)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
    }
    if (UNLIKELY(lnum.second)) {
        if (UNLIKELY(rnum.first.asBigInt()->isNegative())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, ErrorObject::Messages::ExponentByNegative);
        }
        return Value(lnum.first.asBigInt()->pow(state, rnum.first.asBigInt()));
    }

    double base = lnum.first.asNumber();
    double exp = rnum.first.asNumber();

    // The result of base ** exponent when base is 1 or -1 and exponent is +Infinity or -Infinity differs from IEEE 754-2008. The first edition of ECMAScript specified a result of NaN for this operation, whereas later versions of IEEE 754-2008 specified 1. The historical ECMAScript behaviour is preserved for compatibility reasons.
    if (std::isnan(exp) || ((base == -1 || base == 1) && std::isinf(exp))) {
        return Value(Value::NanInit);
    }

    return Value(Value::DoubleToIntConvertibleTestNeeds, pow(base, exp));
}

NEVER_INLINE void InterpreterSlowPath::instanceOfOperation(ExecutionState& state, BinaryInstanceOfOperation* code, Value* registerFile, ByteCodeBlock* block)
{
    publishProgramCounter(state, code);
    const Value& lhs = registerFile[code->m_srcIndex0];
    const Value& rhs = registerFile[code->m_srcIndex1];

    if (code->m_cacheState == BinaryInstanceOfOperation::CacheState::Megamorphic) {
        registerFile[code->m_dstIndex] = Value(lhs.instanceOf(state, rhs));
        return;
    }

    if (code->m_cacheState == BinaryInstanceOfOperation::CacheState::Ready) {
        bool result;
        if (rhs.isObject() && tryInstanceOfInlineCache(state, code, rhs.asObject(), lhs, result)) {
            registerFile[code->m_dstIndex] = Value(result);
            return;
        }
        code->m_cacheState = BinaryInstanceOfOperation::CacheState::Megamorphic;
        registerFile[code->m_dstIndex] = Value(lhs.instanceOf(state, rhs));
        return;
    }

    code->m_cacheMissCount++;
    if (code->m_cacheMissCount < BinaryInstanceOfOperation::MinCacheFillCount || !rhs.isObject()) {
        registerFile[code->m_dstIndex] = Value(lhs.instanceOf(state, rhs));
        return;
    }

    Object* C = rhs.asObject();
    bool cacheable = C->isCallable() && !C->isBoundFunctionObject();
    Object* globalFunctionPrototype = state.context()->globalObject()->functionPrototype();
    VectorWithInlineStorage<BinaryInstanceOfOperation::MaxHasInstanceChainLength, ObjectStructure*, std::allocator<ObjectStructure*> > newChain;
    Object* obj = C;
    while (cacheable && obj != globalFunctionPrototype) {
        if (UNLIKELY(!obj->isInlineCacheable()) || UNLIKELY(newChain.size() >= BinaryInstanceOfOperation::MaxHasInstanceChainLength)) {
            cacheable = false;
            break;
        }
        ObjectStructure* structure = obj->structure();
        if (UNLIKELY(structure->hasSymbolPropertyName()
                     && structure->findProperty(ObjectStructurePropertyName(state.context()->vmInstance()->globalSymbols().hasInstance)).first != SIZE_MAX)) {
            cacheable = false;
            break;
        }
        newChain.push_back(structure);
        obj = interpreterOrdinaryPrototype(state, obj).unwrap();
        if (!obj) {
            cacheable = false;
        }
    }

    if (cacheable && newChain.size()) {
        ObjectStructure* cStructure = newChain[0];
        auto property = cStructure->findProperty(ObjectStructurePropertyName(state.context()->staticStrings().prototype));
        if (property.first != SIZE_MAX && property.first <= std::numeric_limits<uint16_t>::max()
            && property.second->isDataProperty()) {
            for (size_t i = 0; i < newChain.size(); i++) {
                ObjectStructure* structure = newChain[i];
                code->m_cachedHasInstanceChain[i] = structure;
                if (!structure->inTransitionMode()) {
                    block->m_otherLiteralData.push_back(structure);
                    structure->markReferencedByInlineCache();
                }
            }
            code->m_cachedHasInstanceChainLength = newChain.size();
            code->m_cachedPrototypeIndex = property.first;
            bool isPlainDataProperty = property.second->isPlainDataProperty();
            code->m_canReadPrototypeDirectly = isPlainDataProperty
                || property.second->nativeGetterSetterData()->m_getter == VMInstance::functionPrototypeNativeGetter;
            code->m_cacheState = BinaryInstanceOfOperation::CacheState::Ready;
            code->changeOpcode(Opcode::BinaryInstanceOfOperationInlineCacheOpcode);

            bool result;
            bool hit = tryInstanceOfInlineCache(state, code, C, lhs, result);
            ASSERT(hit);
            registerFile[code->m_dstIndex] = Value(result);
            return;
        }
    }

    code->m_cacheState = BinaryInstanceOfOperation::CacheState::Megamorphic;
    registerFile[code->m_dstIndex] = Value(lhs.instanceOf(state, rhs));
}

static void appendValueToTemplateBuilder(StringBuilder& builder, const Value& val, ExecutionState& state)
{
    if (LIKELY(val.isNumber())) {
        if (val.isInt32()) {
            int32_t i = val.asInt32();
            if (UNLIKELY(i < 0 || i >= ESCARGOT_STRINGS_NUMBERS_MAX)) {
                builder.appendInt32(i, &state);
                return;
            }
        } else {
            double d = val.asNumber();
            if (LIKELY(!std::isnan(d) && !std::isinf(d)) && !state.context()->vmInstance()->lookupDoubleStringCache(d)) {
                builder.appendNumber(d, &state);
                return;
            }
        }
    }
    builder.appendString(val.toString(state));
}

NEVER_INLINE void InterpreterSlowPath::templateOperation(ExecutionState& state, TemplateOperation* code, Value* registerFile)
{
    if (code->m_stage == TemplateOperation::PrepareSubstitution) {
        // Primitive values other than symbols can be formatted by the builder.
        Value& substitution = registerFile[code->m_substitutionIndex];
        if (UNLIKELY(substitution.isObject() || substitution.isSymbol())) {
            publishProgramCounter(state, code);
            substitution = substitution.toString(state);
        }
        return;
    }

    publishProgramCounter(state, code);
    if (code->m_stage == TemplateOperation::LegacyConcat) {
        const Value& s1 = registerFile[code->m_src0Index];
        const Value& s2 = registerFile[code->m_src1Index];

        StringBuilder builder;
        builder.appendString(s1.toString(state));
        builder.appendString(s2.toString(state));
        registerFile[code->m_dstIndex] = Value(builder.finalize(&state));
    } else {
        ASSERT(code->m_stage == TemplateOperation::Finalize);
        StringBuilder builder;
        size_t start = code->m_srcStartRegisterIndex;
        size_t count = code->m_count;
        for (size_t i = 0; i < count; ++i) {
            const Value& val = registerFile[start + i];
            appendValueToTemplateBuilder(builder, val, state);
        }
        registerFile[code->m_dstRegisterIndex] = Value(builder.finalize(&state));
    }
}

NEVER_INLINE Value InterpreterSlowPath::bitwiseOperationSlowCase(ExecutionState& state, const Value& left, const Value& right, Interpreter::BitwiseOperationKind kind, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    auto lnum = left.toNumeric(state);
    auto rnum = right.toNumeric(state);
    if (UNLIKELY(lnum.second != rnum.second)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
    }
    if (UNLIKELY(lnum.second)) {
        switch (kind) {
        case Interpreter::BitwiseOperationKind::And:
            return lnum.first.asBigInt()->bitwiseAnd(state, rnum.first.asBigInt());
        case Interpreter::BitwiseOperationKind::Or:
            return lnum.first.asBigInt()->bitwiseOr(state, rnum.first.asBigInt());
        case Interpreter::BitwiseOperationKind::Xor:
            return lnum.first.asBigInt()->bitwiseXor(state, rnum.first.asBigInt());
        default:
            ASSERT_NOT_REACHED();
        }
    } else {
        switch (kind) {
        case Interpreter::BitwiseOperationKind::And:
            return Value(lnum.first.toInt32(state) & rnum.first.toInt32(state));
        case Interpreter::BitwiseOperationKind::Or:
            return Value(lnum.first.toInt32(state) | rnum.first.toInt32(state));
        case Interpreter::BitwiseOperationKind::Xor:
            return Value(lnum.first.toInt32(state) ^ rnum.first.toInt32(state));
        default:
            ASSERT_NOT_REACHED();
        }
    }

    ASSERT_NOT_REACHED();
    return Value();
}

NEVER_INLINE Value InterpreterSlowPath::bitwiseNotOperationSlowCase(ExecutionState& state, const Value& a, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    auto r = a.toNumeric(state);
    if (r.second) {
        return r.first.asBigInt()->bitwiseNot(state);
    } else {
        return Value(~r.first.toInt32(state));
    }
}

NEVER_INLINE Value InterpreterSlowPath::shiftOperationSlowCase(ExecutionState& state, const Value& left, const Value& right, Interpreter::ShiftOperationKind kind, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    auto lnum = left.toNumeric(state);
    auto rnum = right.toNumeric(state);
    if (UNLIKELY(lnum.second != rnum.second)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::CanNotMixBigIntWithOtherTypes);
    }
    if (UNLIKELY(lnum.second)) {
        switch (kind) {
        case Interpreter::ShiftOperationKind::Left:
            return lnum.first.asBigInt()->leftShift(state, rnum.first.asBigInt());
        case Interpreter::ShiftOperationKind::SignedRight:
            return lnum.first.asBigInt()->rightShift(state, rnum.first.asBigInt());
        case Interpreter::ShiftOperationKind::UnsignedRight:
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "BigInts have no unsigned right shift, use >> instead");
            break;
        default:
            ASSERT_NOT_REACHED();
        }
    } else {
        switch (kind) {
        case Interpreter::ShiftOperationKind::Left: {
            // See the comment on the fast-path BinaryLeftShift handler above --
            // same unsigned-shift fix for the same UB.
            uint32_t lnum32 = static_cast<uint32_t>(lnum.first.toInt32(state));
            int32_t rnum32 = rnum.first.toInt32(state);
            lnum32 <<= ((unsigned int)rnum32) & 0x1F;
            return Value(static_cast<int32_t>(lnum32));
        }
        case Interpreter::ShiftOperationKind::SignedRight: {
            int32_t lnum32 = lnum.first.toInt32(state);
            int32_t rnum32 = rnum.first.toInt32(state);
            lnum32 >>= ((unsigned int)rnum32) & 0x1F;
            return Value(lnum32);
        }
        case Interpreter::ShiftOperationKind::UnsignedRight: {
            uint32_t lnum32 = lnum.first.toUint32(state);
            uint32_t rnum32 = rnum.first.toUint32(state);
            lnum32 = (lnum32) >> ((rnum32) & 0x1F);
            return Value(lnum32);
        }
        default:
            ASSERT_NOT_REACHED();
        }
    }

    ASSERT_NOT_REACHED();
    return Value();
}

NEVER_INLINE void InterpreterSlowPath::deleteOperation(ExecutionState& state, LexicalEnvironment* env, UnaryDelete* code, Value* registerFile, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, code);
    if (code->m_id.string()->length()) {
        bool result;
        AtomicString arguments = state.context()->staticStrings().arguments;
        if (UNLIKELY(code->m_id == arguments && !env->record()->isGlobalEnvironmentRecord())) {
            if (UNLIKELY(env->record()->isObjectEnvironmentRecord() && env->record()->hasBinding(state, arguments).m_index != SIZE_MAX)) {
                result = env->record()->deleteBinding(state, code->m_id);
            } else {
                result = false;
            }
        } else {
            result = true;
            bool inParameterScope = isInParameterScope(byteCodeBlock, reinterpret_cast<size_t>(code));
            while (env) {
                if ((LIKELY(!inParameterScope) || !isHiddenFromParameterScope(state, env->record(), code->m_id, byteCodeBlock, reinterpret_cast<size_t>(code))) && env->record()->hasBinding(state, code->m_id).m_index != SIZE_MAX) {
                    result = env->record()->deleteBinding(state, code->m_id);
                    break;
                }
                env = env->outerEnvironment();
            }
        }
        registerFile[code->m_dstIndex] = Value(result);
    } else if (code->m_hasSuperExpression) {
        if (byteCodeBlock->m_codeBlock->needsToLoadThisBindingFromEnvironment()) {
            EnvironmentRecord* envRec = state.getThisEnvironment();
            ASSERT(envRec->isDeclarativeEnvironmentRecord() && envRec->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord());
            envRec->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->getThisBinding(state); // check thisbinding
        }
        const Value& p = registerFile[code->m_srcIndex1];
        auto name = ObjectPropertyName(state, p);

        const Value& o = state.makeSuperPropertyReference();
        Object* obj = o.toObject(state);

        ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.toObjectStructurePropertyName(state).toExceptionString(), false, String::emptyString(), "ReferenceError: Unsupported reference to 'super'");
    } else {
        const Value& o = registerFile[code->m_srcIndex0];
        const Value& p = registerFile[code->m_srcIndex1];

        auto name = ObjectPropertyName(state, p);
        Object* obj = o.toObject(state);

        bool result = obj->deleteOwnProperty(state, name);
        if (!result && state.inStrictMode())
            obj->throwCannotDeleteError(state, name.toObjectStructurePropertyName(state));
        registerFile[code->m_dstIndex] = Value(result);
    }
}

ALWAYS_INLINE bool InterpreterSlowPath::abstractLeftIsLessThanRight(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter)
{
    // consume very fast case
    if (LIKELY(left.isInt32() && right.isInt32())) {
        return left.asInt32() < right.asInt32();
    }

    if (LIKELY(left.isNumber() && right.isNumber())) {
        return left.asNumber() < right.asNumber();
    }

    return abstractLeftIsLessThanRightSlowCase(state, left, right, switched, programCounter);
}

ALWAYS_INLINE bool InterpreterSlowPath::abstractLeftIsLessThanEqualRight(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter)
{
    // consume very fast case
    if (LIKELY(left.isInt32() && right.isInt32())) {
        return left.asInt32() <= right.asInt32();
    }

    if (LIKELY(left.isNumber() && right.isNumber())) {
        return left.asNumber() <= right.asNumber();
    }

    return abstractLeftIsLessThanEqualRightSlowCase(state, left, right, switched, programCounter);
}

template <typename CompBigIntBigInt, typename CompBigIntBigIntData, typename CompBigIntDataBigInt, typename CompDoubleDouble>
ALWAYS_INLINE bool abstractLeftIsLessThanRightNumeric(ExecutionState& state, const Value& lval, const Value& rval,
                                                      CompBigIntBigInt compBigIntBigInt, CompBigIntBigIntData compBigIntBigIntData,
                                                      CompBigIntDataBigInt compBigIntDataBigInt, CompDoubleDouble compDoubleDouble)
{
    bool lvalIsBigInt = lval.isBigInt();
    bool rvalIsBigInt = rval.isBigInt();
    bool lvalIsString = lval.isString();
    bool rvalIsString = rval.isString();

    // If Type(px) is BigInt and Type(py) is String, then
    if (UNLIKELY(lvalIsBigInt && rvalIsString)) {
        // Let ny be StringToBigInt(py).
        BigIntData ny(rval.asString());
        // If ny is NaN, return undefined.
        if (ny.isNaN()) {
            return false;
        }
        // Return BigInt::...(px, ny).
        return compBigIntBigIntData(lval.asBigInt(), ny);
    }

    // If Type(px) is String and Type(py) is BigInt, then
    if (UNLIKELY(lvalIsString && rvalIsBigInt)) {
        // Let nx be StringToBigInt(px).
        BigIntData nx(lval.asString());
        // If nx is NaN, return undefined.
        if (nx.isNaN()) {
            return false;
        }
        // Return BigInt::...(nx, py).
        return compBigIntDataBigInt(nx, rval.asBigInt());
    }

    // Let nx be ? ToNumeric(px). NOTE: Because px and py are primitive values evaluation order is not important.
    auto nx = lval.toNumeric(state);
    // Let ny be ? ToNumeric(py).
    auto ny = rval.toNumeric(state);

    // If Type(nx) is the same as Type(ny), return Type(nx)::lessThan(nx, ny).
    // Assert: Type(nx) is BigInt and Type(ny) is Number, or Type(nx) is Number and Type(ny) is BigInt.
    // If nx or ny is NaN, return undefined.
    // If nx is -∞ or ny is +∞, return true.
    // If nx is +∞ or ny is -∞, return false.
    // If the mathematical value of nx is ... than the mathematical value of ny, return true, otherwise return false.

    if (UNLIKELY(nx.second)) {
        if (UNLIKELY(ny.second)) {
            return compBigIntBigInt(nx.first.asBigInt(), ny.first.asBigInt());
        } else {
            return compBigIntBigIntData(nx.first.asBigInt(), BigIntData(ny.first.asNumber()));
        }
    } else {
        if (UNLIKELY(ny.second)) {
            return compBigIntDataBigInt(BigIntData(nx.first.asNumber()), ny.first.asBigInt());
        } else {
            return compDoubleDouble(nx.first.asNumber(), ny.first.asNumber());
        }
    }
}

NEVER_INLINE bool InterpreterSlowPath::abstractLeftIsLessThanRightSlowCase(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    Value lval, rval;
    if (switched) {
        rval = right.toPrimitive(state, Value::PreferNumber);
        lval = left.toPrimitive(state, Value::PreferNumber);
    } else {
        lval = left.toPrimitive(state, Value::PreferNumber);
        rval = right.toPrimitive(state, Value::PreferNumber);
    }

    if (lval.isInt32() && rval.isInt32()) {
        return lval.asInt32() < rval.asInt32();
    } else if (lval.isString() && rval.isString()) {
        return *lval.asString() < *rval.asString();
    } else {
        return abstractLeftIsLessThanRightNumeric(state, lval, rval, [](BigInt* a, BigInt* b) -> bool { return a->lessThan(b); }, [](BigInt* a, const BigIntData& b) -> bool { return a->lessThan(b); }, [](const BigIntData& a, BigInt* b) -> bool { return a.lessThan(b); }, [](const double& a, const double& b) -> bool { return a < b; });
    }
}

NEVER_INLINE bool InterpreterSlowPath::abstractLeftIsLessThanEqualRightSlowCase(ExecutionState& state, const Value& left, const Value& right, bool switched, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    Value lval, rval;
    if (switched) {
        rval = right.toPrimitive(state, Value::PreferNumber);
        lval = left.toPrimitive(state, Value::PreferNumber);
    } else {
        lval = left.toPrimitive(state, Value::PreferNumber);
        rval = right.toPrimitive(state, Value::PreferNumber);
    }

    if (lval.isInt32() && rval.isInt32()) {
        return lval.asInt32() <= rval.asInt32();
    } else if (lval.isString() && rval.isString()) {
        return *lval.asString() <= *rval.asString();
    } else {
        return abstractLeftIsLessThanRightNumeric(state, lval, rval, [](BigInt* a, BigInt* b) -> bool { return a->lessThanEqual(b); }, [](BigInt* a, const BigIntData& b) -> bool { return a->lessThanEqual(b); }, [](const BigIntData& a, BigInt* b) -> bool { return a.lessThanEqual(b); }, [](const double& a, const double& b) -> bool { return a <= b; });
    }
}

NEVER_INLINE void InterpreterSlowPath::getObjectPrecomputedCaseOperation(ExecutionState& state, GetObjectPreComputedCase* code, Value* registerFile, ByteCodeBlock* block, unsigned firstCacheIndex)
{
    publishProgramCounter(state, code);
    const Value& receiver = registerFile[code->m_objectRegisterIndex];
    Object* orgObj;
    if (LIKELY(receiver.isObject())) {
        orgObj = receiver.asObject();
    } else {
        orgObj = fastToObject(state, receiver, reinterpret_cast<size_t>(code));
    }

    if (code->m_inlineCacheMode == GetObjectPreComputedCase::Complex) {
        Object* obj = orgObj;
        GetObjectInlineCacheComplexCaseData* const inlineCache = code->m_complexInlineCache;
        const size_t cacheFillCount = inlineCache->m_cache.size();
        GetObjectInlineCacheData* const cacheData = inlineCache->m_cache.data();
        Object* objChain[GetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount];
        decltype(InterpreterSlowPath::structureKey(orgObj)) objStructures[GetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount];
        const auto& maxIndex = code->m_inlineCacheProtoTraverseMaxIndex;
        ASSERT(maxIndex <= GetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount);
        size_t fillCount;
        for (fillCount = 0; fillCount <= maxIndex && obj; fillCount++) {
            objChain[fillCount] = obj;
            objStructures[fillCount] = InterpreterSlowPath::structureKey(obj);
            obj = interpreterOrdinaryPrototype(state, obj).unwrap();
        }

        for (unsigned currentCacheIndex = firstCacheIndex; currentCacheIndex < cacheFillCount; currentCacheIndex++) {
            const GetObjectInlineCacheData& data = cacheData[currentCacheIndex];
            const size_t& cSiz = data.m_cachedhiddenClassChainLength;
            ASSERT(cSiz > 0);
            if (LIKELY(cSiz <= fillCount)) {
                auto chain = interpreterPointer(data.m_cachedhiddenClassChain);
                ASSERT(chain);
                bool ok = true;
                for (size_t i = 0; i < cSiz; i++) {
                    if (objStructures[i] != cachedCompactStructureKey(chain.value()[i])) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    const auto& cachedIndex = data.m_cachedIndex;
                    if (LIKELY(cachedIndex != GetObjectInlineCacheData::CachedIndexMax)) {
                        ASSERT(objChain[cSiz - 1]->structure()->findProperty(code->m_complexInlineCache->m_propertyName).first == cachedIndex);
                        if (LIKELY(data.m_isPlainDataProperty)) {
                            registerFile[code->m_storeRegisterIndex] = interpreterValue(interpreterPropertySlot(objChain[cSiz - 1]->m_values, cachedIndex));
                        } else {
                            registerFile[code->m_storeRegisterIndex] = objChain[cSiz - 1]->getOwnNonPlainDataPropertyUtilForObject(state, cachedIndex, receiver);
                        }
                    } else {
                        if (cSiz != fillCount || obj) {
                            continue;
                        }
                        registerFile[code->m_storeRegisterIndex] = Value();
                    }
                    return;
                }
            }
        }
    }

    Object* obj = orgObj;
    if (code->m_isLength) {
        // Keep the current opcode on mixed sites instead of retagging on every miss.
        const bool specializeLength = code->hasOpcode(GetObjectPreComputedCaseOpcode);
        if (obj->hasArrayObjectTag()) {
            registerFile[code->m_storeRegisterIndex] = Value(obj->asArrayObject()->arrayLength(state));
            if (specializeLength) {
                code->changeOpcode(Opcode::GetObjectPreComputedCaseLengthArrayOpcode);
            }
            return;
        } else if (specializeLength && obj->isTypedArrayObject() && cacheTypedArrayLength(state, code, obj, block)) {
            code->changeOpcode(Opcode::GetObjectPreComputedCaseLengthTypedArrayOpcode);
            TypedArrayObject* ta = obj->asTypedArrayObject();
            registerFile[code->m_storeRegisterIndex] = UNLIKELY(ta->buffer()->isDetachedBuffer()) ? Value(0) : Value(ta->arrayLength());
            return;
        } else if (receiver.isString()) {
            registerFile[code->m_storeRegisterIndex] = Value(receiver.asString()->length());
            if (specializeLength) {
                code->changeOpcode(Opcode::GetObjectPreComputedCaseLengthStringOpcode);
            }
            return;
        }
#if !defined(ESCARGOT_SMALL_CONFIG)
        // A length cache can describe ordinary slots, but not an array's virtual
        // slot. Check for it only when this length site is about to fill its cache.
        if (code->m_cacheMissCount >= GetObjectInlineCacheData::MinCacheFillCount
            && code->m_cacheMissCount < GetObjectInlineCacheData::MaxCacheMissCount) {
            const ObjectStructurePropertyName length = state.context()->staticStrings().length;
            for (Object* holder = obj; holder && holder->isInlineCacheable(); holder = interpreterOrdinaryPrototype(state, holder).unwrap()) {
                if (holder->isArrayObject()) {
                    registerFile[code->m_storeRegisterIndex] = Value(holder->asArrayObject()->arrayLength(state));
                    return;
                }
                if (holder->structure()->findProperty(length).first != SIZE_MAX) {
                    break;
                }
            }
        }
#endif
    }

#if defined(ESCARGOT_SMALL_CONFIG)
    registerFile[code->m_storeRegisterIndex] = obj->get(state, ObjectPropertyName(state, code->m_propertyName)).value(state, receiver);
    return;
    // clang-format off
#else

    ObjectStructurePropertyName propertyName;
    if (code->m_inlineCacheMode == GetObjectPreComputedCase::None) {
        propertyName = code->m_propertyName;
    } else if (code->m_inlineCacheMode == GetObjectPreComputedCase::Simple) {
        propertyName = interpreterPropertyName(code->m_simpleInlineCache->m_propertyName);
    } else {
        propertyName = code->m_complexInlineCache->m_propertyName;
    }

    // no more inline caching
    ASSERT(code->m_cacheMissCount <= GetObjectInlineCacheData::MaxCacheMissCount);
    if (code->m_cacheMissCount == GetObjectInlineCacheData::MaxCacheMissCount) {
        registerFile[code->m_storeRegisterIndex] = obj->get(state, ObjectPropertyName(state, propertyName)).value(state, receiver);
        return;
    }

    // cache miss
    code->m_cacheMissCount++;
    if (code->m_cacheMissCount <= GetObjectInlineCacheData::MinCacheFillCount) {
        registerFile[code->m_storeRegisterIndex] = obj->get(state, ObjectPropertyName(state, propertyName)).value(state, receiver);
        return;
    }

    VectorWithInlineStorage<GetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount, ObjectStructure*, std::allocator<ObjectStructure*> > cachedhiddenClassChain;
    size_t cachedIndex = 0;
    bool isPlainDataProperty = 0;

    ASSERT(!!obj);
    while (true) {
        if (UNLIKELY(!obj->isInlineCacheable())) {
            goto GiveUp;
        }

        auto s = obj->structure();
        cachedhiddenClassChain.push_back(s);
        auto result = s->findProperty(propertyName);

        if (result.first != SIZE_MAX) {
            if (UNLIKELY(result.first >= GetObjectInlineCacheData::CachedIndexMax)) {
                goto GiveUp;
            }
            cachedIndex = result.first;
            isPlainDataProperty = result.second->isPlainDataProperty();
            break;
        }

        obj = interpreterOrdinaryPrototype(state, obj).unwrap();

        if (!obj) {
            // property not exist
            cachedIndex = GetObjectInlineCacheData::CachedIndexMax;
            break;
        }
    }

    if (UNLIKELY(cachedhiddenClassChain.size() > GetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount)) {
        goto GiveUp;
    }

    // this is possible. but super rare
    // so this case is not cached for performance
    if (UNLIKELY(cachedhiddenClassChain.size() == 1 && cachedIndex == GetObjectInlineCacheData::CachedIndexMax)) {
        goto GiveUp;
    }

    // Before adding inline caching data,
    // mark all cached hidden classes
    for (size_t i = 0; i < cachedhiddenClassChain.size(); i++) {
        cachedhiddenClassChain[i]->markReferencedByInlineCache();
    }

    if (isPlainDataProperty && (cachedhiddenClassChain.size() == 1 || cachedhiddenClassChain.size() == 2) && cachedIndex <= std::numeric_limits<uint8_t>::max()
        && code->m_inlineCacheMode <= GetObjectPreComputedCase::Simple) {
        if (code->m_inlineCacheMode != GetObjectPreComputedCase::Simple) {
            code->m_simpleInlineCache = new GetObjectInlineCacheSimpleCaseData(propertyName);
            code->m_inlineCacheMode = GetObjectPreComputedCase::Simple;
            block->m_otherLiteralData.push_back(code->m_simpleInlineCache);
        }

        auto inlineCache = code->m_simpleInlineCache;

        size_t targetIndex = 0;
        for (; targetIndex < GetObjectInlineCacheSimpleCaseData::inlineBufferSize; targetIndex++) {
            if (!inlineCache->m_cachedStructures[targetIndex]) {
                break;
            }
        }
        const bool bufferWasFull = (targetIndex == GetObjectInlineCacheSimpleCaseData::inlineBufferSize);
        if (bufferWasFull) {
            for (size_t i = GetObjectInlineCacheSimpleCaseData::inlineBufferSize - 1; i > 0; i--) {
                inlineCache->m_cachedStructures[i] = inlineCache->m_cachedStructures[i - 1];
                inlineCache->m_cachedProtoStructures[i] = inlineCache->m_cachedProtoStructures[i - 1];
                inlineCache->m_cachedIndexes[i] = inlineCache->m_cachedIndexes[i - 1];
            }
            targetIndex = 0;
        }
        inlineCache->m_cachedStructures[targetIndex] = cachedhiddenClassChain[0];
        inlineCache->m_cachedProtoStructures[targetIndex] = (cachedhiddenClassChain.size() == 2) ? cachedhiddenClassChain[1] : nullptr;
        inlineCache->m_cachedIndexes[targetIndex] = cachedIndex;

        // Retag to the unrolled 2-slot handler while the callsite still fits in it. Slots are
        // filled in order, so the entry just written at targetIndex makes the count
        // targetIndex + 1 -- except after the shift above, which keeps the buffer full (and puts
        // the newest entry in slot 0, so the generic handler's loop still probes MRU-first).
        code->changeOpcode((LIKELY(!bufferWasFull) && targetIndex <= 1)
                               ? Opcode::GetObjectPreComputedCaseSimpleInlineCache2Opcode
                               : Opcode::GetObjectPreComputedCaseSimpleInlineCacheOpcode);

        registerFile[code->m_storeRegisterIndex] = interpreterValue(interpreterPropertySlot(obj->m_values, cachedIndex));
    } else {
        if (code->m_inlineCacheMode == GetObjectPreComputedCase::Simple) {
            code->changeOpcode(Opcode::GetObjectPreComputedCaseComplexInlineCacheOpcode);
            // convert simple case to complex case
            GetObjectInlineCacheSimpleCaseData* old = code->m_simpleInlineCache;
            auto inlineCache = code->m_complexInlineCache = new GetObjectInlineCacheComplexCaseData(propertyName);
            block->m_otherLiteralData.push_back(code->m_complexInlineCache);
            code->m_inlineCacheMode = GetObjectPreComputedCase::Complex;
            for (size_t i = 0; i < GetObjectInlineCacheSimpleCaseData::inlineBufferSize && old->m_cachedStructures[i]; i++) {
                inlineCache->m_cache.pushBack(GetObjectInlineCacheData());

                auto& item = inlineCache->m_cache.back();
                if (old->m_cachedProtoStructures[i]) {
                    item.m_cachedhiddenClassChain = CompressiblePointerAllocator<GetObjectInlineCacheStructure>().allocate(2);
                    auto chain = interpreterPointer(item.m_cachedhiddenClassChain);
                    ASSERT(chain);
                    chain.value()[0] = old->m_cachedStructures[i];
                    chain.value()[1] = old->m_cachedProtoStructures[i];
                    item.m_cachedhiddenClassChainLength = 2;
                } else {
                    item.m_cachedhiddenClassChain = CompressiblePointerAllocator<GetObjectInlineCacheStructure>().allocate(1);
                    auto chain = interpreterPointer(item.m_cachedhiddenClassChain);
                    ASSERT(chain);
                    chain.value()[0] = old->m_cachedStructures[i];
                    item.m_cachedhiddenClassChainLength = 1;
                }
                item.m_cachedIndex = old->m_cachedIndexes[i];
                item.m_isPlainDataProperty = true;
            }
        } else if (code->m_inlineCacheMode == GetObjectPreComputedCase::None) {
            code->m_complexInlineCache = new GetObjectInlineCacheComplexCaseData(propertyName);
            block->m_otherLiteralData.push_back(code->m_complexInlineCache);
            code->m_inlineCacheMode = GetObjectPreComputedCase::Complex;
            code->changeOpcode(Opcode::GetObjectPreComputedCaseComplexInlineCacheOpcode);
        }

        auto inlineCache = code->m_complexInlineCache;
        Optional<GetObjectInlineCacheStructure*> evictedChain;
        if (inlineCache->m_cache.size() > GetObjectInlineCacheData::MaxCacheCount) {
            evictedChain = interpreterPointer(inlineCache->m_cache.back().m_cachedhiddenClassChain);
            for (size_t i = inlineCache->m_cache.size() - 1; i > 0; i--) {
                inlineCache->m_cache[i] = inlineCache->m_cache[i - 1];
            }
        } else {
            inlineCache->m_cache.insert(0, GetObjectInlineCacheData());
        }

        auto& newItem = inlineCache->m_cache[0];
        size_t newProtoTraverseIndex = std::min(cachedhiddenClassChain.size() - 1, GetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount - 1);
        code->m_inlineCacheProtoTraverseMaxIndex = std::max(newProtoTraverseIndex, (size_t)code->m_inlineCacheProtoTraverseMaxIndex);

        newItem.m_cachedhiddenClassChainLength = cachedhiddenClassChain.size();
        newItem.m_cachedhiddenClassChain = CompressiblePointerAllocator<GetObjectInlineCacheStructure>().allocate(cachedhiddenClassChain.size());
        auto chain = interpreterPointer(newItem.m_cachedhiddenClassChain);
        ASSERT(chain);
        for (size_t i = 0; i < cachedhiddenClassChain.size(); i++) {
            chain.value()[i] = cachedhiddenClassChain[i];
        }
        newItem.m_cachedIndex = cachedIndex;
        newItem.m_isPlainDataProperty = isPlainDataProperty;
        GC_FREE(evictedChain.unwrap());

        if (newItem.m_cachedIndex != GetObjectInlineCacheData::CachedIndexMax) {
            ASSERT(obj->structure() == cachedhiddenClassChain[cachedhiddenClassChain.size() - 1]);
            ASSERT(obj->structure()->findProperty(code->m_complexInlineCache->m_propertyName).first == cachedIndex);
            if (newItem.m_isPlainDataProperty) {
                registerFile[code->m_storeRegisterIndex] = interpreterValue(interpreterPropertySlot(obj->m_values, newItem.m_cachedIndex));
            } else {
                registerFile[code->m_storeRegisterIndex] = obj->getOwnNonPlainDataPropertyUtilForObject(state, newItem.m_cachedIndex, receiver);
            }
        } else {
            registerFile[code->m_storeRegisterIndex] = Value();
        }
    }

    return;

GiveUp:
    if (code->m_inlineCacheMode == GetObjectPreComputedCase::Complex) {
#if defined(ESCARGOT_INTERPRETER_CAGE_REGISTER)
        code->m_complexInlineCache->clearWithBase(interpreterCageBase());
#else
        code->m_complexInlineCache->clear();
#endif
    }
    code->changeOpcode(Opcode::GetObjectPreComputedCaseOpcode);
    code->m_inlineCacheMode = GetObjectPreComputedCase::None;
    code->m_propertyName = propertyName;
    code->m_cacheMissCount = GetObjectInlineCacheData::MaxCacheMissCount;
    registerFile[code->m_storeRegisterIndex] = orgObj->get(state, ObjectPropertyName(state, propertyName)).value(state, receiver);
#endif
    // clang-format on
}

// Squeezing and layout optimization: Split into an ALWAYS_INLINE helper and a NEVER_INLINE slow-path helper.
// Inlining the entire slow-path (which has multiple complex loops and prototype chain traversals)
// would massively bloat the main 'interpret()' computed-goto function, polluting the instruction cache
// (L1 i-cache overflow) and degrading performance.
// Keeping this fast-path entry ALWAYS_INLINE, while offloading the cold prototype-chain searches to
// a separate NEVER_INLINE slow-case function, maintains both small interpreter loop size and optimal branch predictability.
ALWAYS_INLINE void InterpreterSlowPath::setObjectPreComputedCaseOperation(ExecutionState& state, const Value& willBeObject, const Value& value, SetObjectPreComputedCase* code, ByteCodeBlock* block)
{
    if (UNLIKELY(!willBeObject.isObject())) {
        Object* obj = willBeObject.toObject(state);
        if (willBeObject.isPrimitive()) {
            obj->preventExtensions(state);
        }

        obj->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject);
        return;
    }

    Object* originalObject = willBeObject.asObject();
    if (LIKELY(!!code->m_inlineCache) && code->m_maxTransitionChainLength > 0) {
        setObjectPreComputedCaseOperationSlowCase(state, originalObject, value, code, block);
    } else {
        setObjectPreComputedCaseOperationCacheMiss(state, originalObject, willBeObject, value, code, block);
    }
}

NEVER_INLINE void InterpreterSlowPath::setObjectPreComputedCaseOperationSlowCase(ExecutionState& state, Object* originalObject, const Value& value, SetObjectPreComputedCase* code, ByteCodeBlock* block)
{
    publishProgramCounter(state, code);
    ASSERT(code->m_maxTransitionChainLength <= SetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount);
    Optional<Object*> obj = originalObject;
    InterpreterStructureKey objStructures[SetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount];
    size_t fillCount;
    for (fillCount = 0; fillCount < code->m_maxTransitionChainLength && obj; fillCount++) {
        objStructures[fillCount] = structureKey(obj.value());
        obj = interpreterOrdinaryPrototype(state, obj.value());
    }

    SetObjectInlineCache* const inlineCache = code->m_inlineCache;
    const size_t cacheFillCount = inlineCache->m_cache.size();
    SetObjectInlineCacheData* const cacheData = inlineCache->m_cache.data();
    for (unsigned currentCacheIndex = 0; currentCacheIndex < cacheFillCount; currentCacheIndex++) {
        const auto& item = cacheData[currentCacheIndex];
        const auto& cachedClassChainLength = item.m_cachedhiddenClassChainLength;
        ASSERT(cachedClassChainLength > 0 && cachedClassChainLength <= SetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount);

        if (cachedClassChainLength > fillCount
            || (item.m_isTransition && (cachedClassChainLength != fillCount || obj))) {
            continue;
        }
        bool ok = true;
        for (size_t i = 0; i < cachedClassChainLength; i++) {
            if (objStructures[i] != cachedStructureKey(item.m_cachedHiddenClassChainData[i])) {
                ok = false;
                break;
            }
        }
        if (ok) {
            if (!item.m_isTransition) {
                ASSERT(cachedClassChainLength == 1);
                ASSERT(item.m_cachedIndex < originalObject->m_structure->propertyCount());
                ASSERT(originalObject->structure()->findProperty(code->m_propertyName).first == item.m_cachedIndex);
                if (LIKELY(item.m_isPlainDataProperty)) {
                    interpreterStore(interpreterPropertySlot(originalObject->m_values, item.m_cachedIndex), value);
                } else {
                    originalObject->setOwnPropertyThrowsExceptionWhenStrictMode(state, item.m_cachedIndex, value, originalObject);
                }
            } else {
                ASSERT(item.m_cachedIndex == item.m_cachedHiddenClassChainData[cachedClassChainLength]->findProperty(code->m_propertyName).first);
                applySetCacheTransition(originalObject, item, value);
            }
            return;
        }
    }

    setObjectPreComputedCaseOperationCacheMiss(state, originalObject, originalObject, value, code, block);
}

NEVER_INLINE void InterpreterSlowPath::setObjectPreComputedCaseOperationCacheMiss(ExecutionState& state, Object* originalObject, const Value& willBeObject, const Value& value, SetObjectPreComputedCase* code, ByteCodeBlock* block)
{
    publishProgramCounter(state, code);
    if (code->m_isLength && originalObject->isArrayObject()) {
        if (LIKELY(originalObject->asArrayObject()->isFastModeArray())) {
            if (!originalObject->asArrayObject()->setArrayLength(state, value) && state.inStrictMode()) {
                Object::throwCannotWriteError(state, originalObject, code->m_propertyName);
            }
        } else {
            originalObject->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject);
        }
        return;
    }

#if defined(ESCARGOT_SMALL_CONFIG)
    originalObject->markThisObjectDontNeedStructureTransitionTable();
    originalObject->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject);
    return;
    // clang-format off
#else
    // cache miss
    if (code->m_missCount > SetObjectInlineCacheData::MaxCacheMissCount) {
        originalObject->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject);
        return;
    }

    if (code->m_missCount < SetObjectInlineCacheData::MinCacheFillCount) {
        code->m_missCount++;
        originalObject->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject);
        return;
    }

    if (UNLIKELY(!originalObject->isInlineCacheable())) {
        code->m_missCount = SetObjectInlineCacheData::MaxCacheMissCount + 1;
        originalObject->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject);
        return;
    }


    if (code->m_inlineCache == nullptr) {
        // create a new cache data
        code->m_inlineCache = new SetObjectInlineCache();
        block->m_otherLiteralData.push_back(code->m_inlineCache);
    }

    auto inlineCache = code->m_inlineCache;
    SetObjectInlineCacheData newItem;
    Optional<ObjectStructure**> evictedChain;

    auto findResult = originalObject->structure()->findProperty(code->m_propertyName);
    if (findResult.first != SIZE_MAX) {
        if (UNLIKELY(findResult.first > SetObjectInlineCacheData::CachedIndexMax)) {
            goto GiveUp;
        }
        // Accessor / native-getter-setter / non-writable own properties are cached too (not just
        // plain-data-and-writable) -- Object::setOwnPropertyThrowsExceptionWhenStrictMode()
        // already dispatches correctly by kind given just the index, so a cache hit on any of
        // these needs no findProperty() call, same as the plain-data case.
        const bool isPlainDataProperty = findResult.second->isPlainDataProperty() && findResult.second->isWritable();

        // set own property
        ObjectStructure* beforeStructure = originalObject->structure();

        originalObject->setOwnPropertyThrowsExceptionWhenStrictMode(state, findResult.first, value, willBeObject);

        // A setter can re-enter this site and discard its cache. Do not install
        // a fast opcode using the stale cache retained by this invocation.
        if (UNLIKELY(code->m_inlineCache != inlineCache)) {
            return;
        }

        if (UNLIKELY(!isPlainDataProperty && originalObject->structure() != beforeStructure)) {
            // Don't update the inline cache if the property was removed (or the receiver's shape
            // otherwise changed) by the setter's own side effects.
            /* example code
                var o = { set foo (a) { var a = delete o.foo } };
                o.foo = 0;
                */
            // The write above already took effect correctly -- just skip caching a now-stale index.
            return;
        }

#ifndef NDEBUG
        ASSERT(originalObject->structure() == beforeStructure); // ObjectStructure should not be changed
        ASSERT(originalObject->structure()->findProperty(code->m_propertyName).first == findResult.first);
        const auto& desc = originalObject->structure()->propertyDescriptor(findResult.first);
        ASSERT(!originalObject->structure()->isIndexProperty(findResult.first));
        ASSERT(originalObject->structure()->nonIndexPropertyName(findResult.first) == code->m_propertyName);
        ASSERT(isPlainDataProperty == (desc.isPlainDataProperty() && desc.isWritable()));
#endif

        if (code->m_maxTransitionChainLength == 0) {
            // simple case: caching only the current ObjectStructure
            newItem.m_cachedIndex = findResult.first;
            newItem.m_cachedhiddenClassChainLength = 1;
            newItem.m_cachedHiddenClass = originalObject->structure();
            newItem.m_isPlainDataProperty = isPlainDataProperty;
        } else {
            // complex case: caching the entire ObjectStructure chain if necessary
            // this case stores only the current ObjectStructure in m_cachedHiddenClassChainData
            newItem.m_cachedIndex = findResult.first;
            newItem.m_cachedhiddenClassChainLength = 1;
            newItem.m_isPlainDataProperty = isPlainDataProperty;
            newItem.m_cachedHiddenClassChainData = (ObjectStructure**)GC_MALLOC(sizeof(ObjectStructure*));
            newItem.m_cachedHiddenClassChainData[0] = originalObject->structure();
        }
    } else {
        // Object don't has the property (complex case)
        // Caching all ObjectStructure chain
        Object* obj = originalObject;

        if (UNLIKELY(!obj->structure()->inTransitionMode())) {
            // the current ObjectStructure should be ObjectStructureWithTransition to link the new ObjectStructure
            goto GiveUp;
        }

        VectorWithInlineStorage<24, ObjectStructure*, std::allocator<ObjectStructure*> > cachedhiddenClassChain;

        cachedhiddenClassChain.push_back(obj->structure());
        Value proto = obj->getPrototype(state);
        while (proto.isObject()) {
            obj = proto.asObject();

            // Bail if this prototype isn't safely inline-cacheable, OR if the chain has already
            // hit the depth cap -- these are two independent reasons to give up, not one combined
            // condition (a prior version of this line accidentally De Morgan'd them into
            // `!(A || B)`, which only bails when NEITHER reason applies and otherwise lets the
            // chain grow past inlineCacheProtoTraverseMaxCount unbounded).
            if (UNLIKELY(!obj->isInlineCacheable() || cachedhiddenClassChain.size() == (SetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount - 1))) {
                goto GiveUp;
            }

            // An inherited setter can create an own property as a side effect.
            // Such a write must keep calling the setter on subsequent receivers.
            auto inherited = obj->structure()->findProperty(code->m_propertyName);
            if (inherited.first != SIZE_MAX && !inherited.second->isPlainDataProperty()) {
                goto GiveUp;
            }
            cachedhiddenClassChain.push_back(obj->structure());
            proto = obj->getPrototype(state);
        }

        if (UNLIKELY(!originalObject->set(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject))) {
            // set a new property failed
            // giveup w/o set call
            if (code->m_inlineCache == inlineCache) {
                inlineCache->clear(code->m_maxTransitionChainLength > 0);
                code->m_inlineCache = nullptr;
                code->m_missCount = SetObjectInlineCacheData::MaxCacheMissCount + 1;
                code->m_maxTransitionChainLength = 0;
                code->changeOpcode(Opcode::SetObjectPreComputedCaseOpcode);
            }
            if (state.inStrictMode()) {
                // throw exception
                Object* tagObject = willBeObject.isObject() ? willBeObject.asObject() : originalObject;
                bool isGetterOnlyAccessor = Object::isGetterOnlyAccessorProperty(state, originalObject, ObjectPropertyName(state, code->m_propertyName));
                Object::throwCannotWriteError(state, tagObject, code->m_propertyName, isGetterOnlyAccessor);
            }
            return;
        }

        if (UNLIKELY(code->m_inlineCache != inlineCache)) {
            return;
        }

        // check invalid case
        auto propertyResult = originalObject->structure()->findProperty(code->m_propertyName);
        if (UNLIKELY(!originalObject->structure()->inTransitionMode() || propertyResult.first > SetObjectInlineCacheData::CachedIndexMax || !propertyResult.second->isWritable())) {
            // clear cache
            // giveup w/o set call
            inlineCache->clear(code->m_maxTransitionChainLength > 0);
            code->m_inlineCache = nullptr;
            code->m_missCount = SetObjectInlineCacheData::MaxCacheMissCount + 1;
            code->m_maxTransitionChainLength = 0;
            code->changeOpcode(Opcode::SetObjectPreComputedCaseOpcode);
            return;
        }

#ifndef NDEBUG
        auto findResult = originalObject->structure()->findProperty(code->m_propertyName);
        ASSERT(findResult.first == originalObject->structure()->stringPropertyCount() - 1);
        ASSERT(findResult.second->isPlainDataProperty() && findResult.second->isWritable());
#endif

        // set new cache item
        newItem.m_isTransition = true;
        newItem.m_cachedIndex = propertyResult.first;
        newItem.m_cachedhiddenClassChainLength = cachedhiddenClassChain.size();
        // +1 space for next object structure
        newItem.m_cachedHiddenClassChainData = (ObjectStructure**)GC_MALLOC(sizeof(ObjectStructure*) * (newItem.m_cachedhiddenClassChainLength + 1));
        memcpy(newItem.m_cachedHiddenClassChainData, cachedhiddenClassChain.data(), sizeof(ObjectStructure*) * newItem.m_cachedhiddenClassChainLength);
        // caching the newly generated ObjectStructure at the end of m_cachedHiddenClassChainData
        newItem.m_cachedHiddenClassChainData[newItem.m_cachedhiddenClassChainLength] = originalObject->structure();


        if (code->m_maxTransitionChainLength == 0) {
            // convert simple case to complex case
            for (size_t i = 0; i < inlineCache->m_cache.size(); i++) {

                // all previous cached data should be simple case
                ASSERT(inlineCache->m_cache[i].m_cachedhiddenClassChainLength == 1);
                auto oldClass = inlineCache->m_cache[i].m_cachedHiddenClass;
                inlineCache->m_cache[i].m_cachedHiddenClassChainData = (ObjectStructure**)GC_MALLOC(sizeof(ObjectStructure*));
                inlineCache->m_cache[i].m_cachedHiddenClassChainData[0] = oldClass;
            }
        }

        ASSERT(cachedhiddenClassChain.size() <= SetObjectPreComputedCase::inlineCacheProtoTraverseMaxCount);
        code->m_maxTransitionChainLength = std::max(cachedhiddenClassChain.size(), (size_t)code->m_maxTransitionChainLength);
    }

    // finally, insert a valid new cache item at the end
    // because an exception could occur ahead which makes insertion of cache item invalid
    if (inlineCache->m_cache.size() > SetObjectInlineCacheData::MaxCacheCount) {
        if (code->m_maxTransitionChainLength > 0) {
            evictedChain = inlineCache->m_cache.back().m_cachedHiddenClassChainData;
        }
        for (size_t i = inlineCache->m_cache.size() - 1; i > 0; i--) {
            inlineCache->m_cache[i] = inlineCache->m_cache[i - 1];
        }
    } else {
        inlineCache->m_cache.insert(0, SetObjectInlineCacheData());
    }

    inlineCache->m_cache[0] = newItem;
    GC_FREE(evictedChain.unwrap());

    // A cached addition requires prototype checks even on a receiver with a null prototype.
    if (code->m_maxTransitionChainLength == 0) {
        code->changeOpcode(Opcode::SetObjectPreComputedCaseSimpleInlineCacheOpcode);
    } else {
        code->changeOpcode(Opcode::SetObjectPreComputedCaseComplexInlineCacheOpcode);
    }
    return;

GiveUp:
    // clear cache and then set the property value
    inlineCache->clear(code->m_maxTransitionChainLength > 0);
    code->m_inlineCache = nullptr;
    code->m_missCount = SetObjectInlineCacheData::MaxCacheMissCount + 1;
    code->m_maxTransitionChainLength = 0;
    code->changeOpcode(Opcode::SetObjectPreComputedCaseOpcode);

    originalObject->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, code->m_propertyName), value, willBeObject);
#endif
    // clang-format on
}

NEVER_INLINE Object* InterpreterSlowPath::fastToObject(ExecutionState& state, const Value& obj, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    if (LIKELY(obj.isString())) {
        StringObject* o = state.context()->globalObject()->stringProxyObject();
        o->setPrimitiveValue(state, obj.asString());
        return o;
    } else if (obj.isNumber()) {
        NumberObject* o = state.context()->globalObject()->numberProxyObject();
        o->setPrimitiveValue(state, obj.asNumber());
        return o;
    }
    return obj.toObject(state);
}

template <bool canReturnUndefined>
NEVER_INLINE Value InterpreterSlowPath::getGlobalVariableSlowCase(ExecutionState& state, GlobalObject* go, GlobalVariableAccessCacheItem* slot, const ByteCode* code)
{
    publishProgramCounter(state, code);
    Context* ctx = state.context();
    auto& records = *ctx->globalDeclarativeRecord();
    AtomicString name = slot->m_propertyName;
    auto siz = records.size();

    for (size_t i = 0; i < siz; i++) {
        if (records[i].m_name == name) {
            slot->m_lexicalIndexCache = i;
            slot->m_cachedAddress = nullptr;
            slot->m_cachedStructure = nullptr;
            auto v = (*state.context()->globalDeclarativeStorage())[i];
            if (UNLIKELY(v.isEmpty())) {
                ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotInitialized);
            }
            return v;
        }
    }

    auto findResult = go->structure()->findProperty(slot->m_propertyName);
    // A native global such as Temporal can disappear during getOwnProperty.
    // Let ordinary lookup continue on the prototype chain in that case.
    if (UNLIKELY(findResult.first == SIZE_MAX)
        || (canReturnUndefined && UNLIKELY(findResult.second.value()->isNativeAccessorProperty()))) {
        ObjectGetResult res = go->get(state, ObjectPropertyName(state, slot->m_propertyName));
        if (res.hasValue()) {
            return res.value(state, go);
        } else {
            if (UNLIKELY((bool)state.context()->virtualIdentifierCallback())) {
                Value virtialIdResult = state.context()->virtualIdentifierCallback()(state, name.string());
                if (!virtialIdResult.isEmpty())
                    return virtialIdResult;
            }
            if (canReturnUndefined) {
                return Value();
            }
            ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
            ASSERT_NOT_REACHED();
            return Value(Value::EmptyValue);
        }
    } else {
        const ObjectStructurePropertyDescriptor* descriptor = findResult.second.value();
        if (!descriptor->isPlainDataProperty() || !descriptor->isWritable()) {
            slot->m_cachedStructure = nullptr;
            slot->m_cachedAddress = nullptr;
            slot->m_lexicalIndexCache = std::numeric_limits<size_t>::max();
            return go->getOwnPropertyUtilForObject(state, findResult.first, go);
        }

        slot->m_cachedAddress = &go->m_values.data()[findResult.first];
        slot->m_cachedStructure = go->structure();
        slot->m_lexicalIndexCache = siz;
        return interpreterValue(*((ObjectPropertyValue*)slot->m_cachedAddress));
    }
}

NEVER_INLINE void InterpreterSlowPath::setGlobalVariableSlowCase(ExecutionState& state, Object* go, GlobalVariableAccessCacheItem* slot, const Value& value, ByteCodeBlock* block, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    Context* ctx = state.context();
    auto& records = *ctx->globalDeclarativeRecord();
    AtomicString name = slot->m_propertyName;
    auto siz = records.size();
    for (size_t i = 0; i < siz; i++) {
        if (records[i].m_name == name) {
            slot->m_lexicalIndexCache = i;
            slot->m_cachedAddress = nullptr;
            slot->m_cachedStructure = nullptr;
            auto& place = (*ctx->globalDeclarativeStorage())[i];
            if (UNLIKELY(place.isEmpty())) {
                ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, name.string(), false, String::emptyString(), ErrorObject::Messages::IsNotInitialized);
            }
            if (UNLIKELY(!records[i].m_isMutable)) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::AssignmentToConstantVariable, name);
            }
            place = value;
            return;
        }
    }


    auto findResult = go->structure()->findProperty(slot->m_propertyName);
    if (UNLIKELY(findResult.first == SIZE_MAX)) {
        if (UNLIKELY(state.inStrictMode())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::ReferenceError, slot->m_propertyName.string(), false, String::emptyString(), ErrorObject::Messages::IsNotDefined);
        }
        VirtualIdDisabler d(state.context());
        go->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, slot->m_propertyName), value, go);
    } else {
        const ObjectStructurePropertyDescriptor* descriptor = findResult.second.value();
        if (!descriptor->isPlainDataProperty() || !descriptor->isWritable()) {
            slot->m_cachedStructure = nullptr;
            slot->m_cachedAddress = nullptr;
            slot->m_lexicalIndexCache = std::numeric_limits<size_t>::max();
            go->setThrowsExceptionWhenStrictMode(state, ObjectPropertyName(state, slot->m_propertyName), value, go);
            return;
        }

        slot->m_cachedAddress = &go->m_values.data()[findResult.first];
        slot->m_cachedStructure = go->structure();
        slot->m_lexicalIndexCache = siz;

        go->setOwnPropertyThrowsExceptionWhenStrictMode(state, findResult.first, value, go);
    }
}

NEVER_INLINE void InterpreterSlowPath::initializeGlobalVariable(ExecutionState& state, InitializeGlobalVariable* code, const Value& value)
{
    publishProgramCounter(state, code);
    Context* ctx = state.context();
    auto& records = *ctx->globalDeclarativeRecord();
    for (size_t i = 0; i < records.size(); i++) {
        if (records[i].m_name == code->m_variableName) {
            state.context()->globalDeclarativeStorage()->at(i) = value;
            return;
        }
    }
    ASSERT_NOT_REACHED();
}

NEVER_INLINE void InterpreterSlowPath::createObjectOperation(ExecutionState& state, CreateObject* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    if (code->m_dataRegisterIndex != REGISTER_LIMIT) {
        CreateObjectPrepare::CreateObjectData* data;
        bool isAsyncOrGenerator = byteCodeBlock->codeBlock()->isAsyncOrGenerator();
        if (isAsyncOrGenerator) {
            data = reinterpret_cast<CreateObjectPrepare::CreateObjectData*>(registerFile[code->m_dataRegisterIndex].asOpaquePointer());
        } else {
            data = reinterpret_cast<CreateObjectPrepare::CreateObjectData*>(&registerFile[code->m_dataRegisterIndex]);
        }

        Object* obj = registerFile[code->m_registerIndex].asObject();
        if (!data->m_wasStructureComputed) {
            size_t propertyCount = data->m_properties.size();
            Optional<ObjectStructure*> cache;
            if (data->m_allPrecomputed) {
                cache = state.context()->vmInstance()->findRootedObjectStructure(data->m_properties.data(), propertyCount);
            }
            if (cache) {
                obj->m_structure = cache.value();
            } else {
                obj->m_structure = ObjectStructure::create(state.context(),
                                                           ObjectStructureItemTightVector(data->m_properties.data(), data->m_properties.data() + propertyCount),
                                                           data->m_allPrecomputed);
                if (data->m_canStoreStructureOnCode) {
                    ObjectStructure* structure = obj->m_structure;
                    data->m_initCode->m_cachedObjectStructure = structure;
                    state.context()->vmInstance()->addObjectStructureToRootSet(structure);
                }
            }
        }
        if (!data->m_wasStructureComputed && obj->m_structure->hasPartitionedNonIndexProperties()) {
            size_t propertyCount = data->m_properties.size();
            EncodedValueVector reorderedValues;
            reorderedValues.resizeWithUninitializedValues(propertyCount);
            for (size_t i = 0; i < propertyCount; i++) {
                size_t valueIndex = obj->m_structure->findProperty(data->m_properties[i].m_propertyName).first;
                ASSERT(valueIndex != SIZE_MAX);
                reorderedValues[valueIndex] = data->m_values[i];
            }
            obj->m_values.reset(reorderedValues.takeBuffer());
        } else {
            obj->m_values.reset(data->m_values.takeBuffer());
        }

        if (UNLIKELY(data->m_needsToUseBigPropertyFilterOnInterpreter)) {
            if (data->m_bigFilter) {
                GC_FREE(data->m_bigFilter.value());
            }
        } else if (isAsyncOrGenerator && data->m_needsToUsePropertyFilterOnInterpreter) {
            // Synchronous small filters live in the register file. Pausers
            // allocate a separate, exclusively owned atomic filter instead.
            GC_FREE(data->m_filter.unwrap());
        }

        // Descriptors are copied into the structure, and values are transferred
        // or copied above. Release the remaining temporary GC buffers.
        data->~CreateObjectData();

        if (isAsyncOrGenerator) {
            GC_FREE(data);
        } else {
            // reset creation area prevent leak from stack
            memset(reinterpret_cast<void*>(data), 0, sizeof(CreateObjectPrepare::CreateObjectData));
        }
    } else {
        registerFile[code->m_registerIndex] = new Object(state);
#if defined(ESCARGOT_SMALL_CONFIG)
        registerFile[code->m_registerIndex].asObject()->markThisObjectDontNeedStructureTransitionTable();
#endif
    }
}

NEVER_INLINE void InterpreterSlowPath::createOnlyKeyValueObjectOperation(ExecutionState& state, CreateOnlyKeyValueObject* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    size_t keyCount = code->m_count;
    Object* obj = new Object(state);

    // Use cached structure if available, otherwise build and cache it
    if (code->m_cachedObjectStructure.hasValue()) {
        obj->m_structure = code->m_cachedObjectStructure.value();
    } else {
        // Try to find a rooted structure first
        ObjectStructureItemTightVector properties;
        for (size_t i = 0; i < keyCount; i++) {
            properties.pushBack(ObjectStructureItem(
                ObjectStructurePropertyName(code->m_keys[i]),
                ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::AllPresent)));
        }

        Optional<ObjectStructure*> cache = state.context()->vmInstance()->findRootedObjectStructure(properties.data(), keyCount);
        if (cache) {
            obj->m_structure = cache.value();
        } else {
            obj->m_structure = ObjectStructure::create(state.context(), std::move(properties), true);
            state.context()->vmInstance()->addObjectStructureToRootSet(obj->m_structure);
        }
        code->m_cachedObjectStructure = obj->m_structure;
    }

    // Set the values from registers directly into the object's property storage!
    obj->preparePropertyStorage(keyCount);
    for (size_t i = 0; i < keyCount; i++) {
        size_t valueIndex = i;
        if (obj->m_structure->hasPartitionedNonIndexProperties()) {
            valueIndex = obj->m_structure->findProperty(ObjectStructurePropertyName(code->m_keys[i])).first;
            ASSERT(valueIndex != SIZE_MAX);
        }
        obj->uncheckedSetOwnDataProperty(valueIndex, registerFile[code->m_valueRegisterIndices[i]]);
    }

    registerFile[code->m_registerIndex] = obj;
}

static Value createObjectPropertyFunctionName(ExecutionState& state, const Value& name, const char* prefix, size_t prefixLength)
{
    StringBuilder builder;
    if (name.isSymbol()) {
        builder.appendString(prefix, prefixLength);
        if (!name.asSymbol()->descriptionValue().isUndefined()) {
            builder.appendString("[", &state);
            builder.appendString(name.asSymbol()->descriptionString(), &state);
            builder.appendString("]", &state);
        }
    } else {
        builder.appendString(prefix, prefixLength);
        builder.appendString(name.toString(state));
    }
    return builder.finalize(&state);
}

NEVER_INLINE void InterpreterSlowPath::createObjectPrepareOperation(ExecutionState& state, CreateObjectPrepare* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    if (code->m_stage == CreateObjectPrepare::Init) {
        uint8_t* ptr;
        if (byteCodeBlock->codeBlock()->isAsyncOrGenerator()) {
            // async or generator uses ValueVector alloctor for allocating registerFile
            // ValueVector allocator cannot track CreateObjectData if there is CreateObjectData on registerFile
            ptr = reinterpret_cast<uint8_t*>(GC_MALLOC(sizeof(CreateObjectPrepare::CreateObjectData)));
            registerFile[code->m_dataRegisterIndex] = Value(Value::FromPayload, reinterpret_cast<intptr_t>(ptr));
        } else {
            ptr = reinterpret_cast<uint8_t*>(&registerFile[code->m_dataRegisterIndex]);
        }
        CreateObjectPrepare::CreateObjectData* data = new (ptr) CreateObjectPrepare::CreateObjectData(
            code->m_allPrecomputed, code->m_cachedObjectStructure.hasValue(), code->m_allPrecomputed,
            code->m_needsToUsePropertyFilterOnInterpreter, code->m_needsToUseBigPropertyFilterOnInterpreter,
            code->m_propertyReserveSize, new Object(state), code);
        registerFile[code->m_objectIndex] = data->m_target;
        if (data->m_wasStructureComputed) {
            data->m_target->m_structure = code->m_cachedObjectStructure.value();
            if (data->m_target->m_structure->hasPartitionedNonIndexProperties()) {
                data->m_values.resizeWithUninitializedValues(data->m_target->m_structure->propertyCount());
            }
        }
        if (UNLIKELY(data->m_needsToUsePropertyFilterOnInterpreter)) {
            if (byteCodeBlock->codeBlock()->isAsyncOrGenerator()) {
                data->m_filter = new (PointerFreeGC) CreateObjectPrepare::CreateObjectPropertyFilter();
            } else {
                size_t diff = sizeof(CreateObjectPrepare::CreateObjectData);
                if (diff % sizeof(Value)) {
                    diff += (sizeof(Value) - (diff % sizeof(Value)));
                }
                data->m_filter = new (reinterpret_cast<void*>(ptr + diff)) CreateObjectPrepare::CreateObjectPropertyFilter;
            }
        } else if (UNLIKELY(data->m_needsToUseBigPropertyFilterOnInterpreter)) {
            data->m_bigFilter = new (PointerFreeGC) CreateObjectPrepare::CreateObjectBigPropertyFilter();
        }
    } else {
        ASSERT(code->m_stage == CreateObjectPrepare::FillKeyValue || code->m_stage == CreateObjectPrepare::DefineGetterSetter || code->m_stage == CreateObjectPrepare::SetPrototype);
        CreateObjectPrepare::CreateObjectData* data;
        if (byteCodeBlock->codeBlock()->isAsyncOrGenerator()) {
            data = reinterpret_cast<CreateObjectPrepare::CreateObjectData*>(registerFile[code->m_dataRegisterIndex].asOpaquePointer());
        } else {
            data = reinterpret_cast<CreateObjectPrepare::CreateObjectData*>(&registerFile[code->m_dataRegisterIndex]);
        }

        if (UNLIKELY(code->m_stage == CreateObjectPrepare::SetPrototype)) {
            const Value& v = registerFile[code->m_valueIndex];
            if (v.isObject() || v.isNull()) {
                data->m_target->setPrototype(state, v);
            }
            return;
        }

        ObjectStructurePropertyName propertyName;
        if (code->m_hasPrecomputedKey) {
            propertyName = ObjectStructurePropertyName(AtomicString::fromPayload(registerFile[code->m_keyIndex].asString()));
        } else {
            propertyName = ObjectStructurePropertyName(state, registerFile[code->m_keyIndex]);
        }

        Value newValue = registerFile[code->m_valueIndex];
        if (UNLIKELY(code->m_needsToUpdateFunctionName)) {
            Value propertyStringOrSymbol(propertyName.isSymbol() ? Value(propertyName.symbol()) : Value(propertyName.toValue().toString(state)));
            Value fnName = createObjectPropertyFunctionName(state, propertyStringOrSymbol, "", 0);
            newValue.asFunctionObject()->defineOwnProperty(state, state.context()->staticStrings().name, ObjectPropertyDescriptor(fnName));
        }

        if (data->m_wasStructureComputed) {
            if (data->m_target->m_structure->hasPartitionedNonIndexProperties()) {
                size_t valueIndex = data->m_target->m_structure->findProperty(propertyName).first;
                ASSERT(valueIndex != SIZE_MAX);
                data->m_values[valueIndex] = newValue;
            } else {
                data->m_values.pushBack(newValue);
            }
            return;
        }

        bool needsPropertySearch = true;
        size_t lastPropertyCount = data->m_properties.size();
        size_t targetIndex = lastPropertyCount;
        bool updateProperty = false;

        if (UNLIKELY(data->m_needsToUsePropertyFilterOnInterpreter)) {
            auto newPropertyNameHash = propertyName.hashValue();
            if (!data->m_filter->mayContain(newPropertyNameHash)) {
                data->m_filter->add(newPropertyNameHash);
                needsPropertySearch = false;
            }
        } else if (UNLIKELY(data->m_needsToUseBigPropertyFilterOnInterpreter)) {
            auto newPropertyNameHash = propertyName.hashValue() * 13;
            if (!data->m_bigFilter->mayContain(newPropertyNameHash)) {
                data->m_bigFilter->add(newPropertyNameHash);
                needsPropertySearch = false;
            }
        }

        if (LIKELY(needsPropertySearch)) {
            for (size_t i = 0; i < lastPropertyCount; i++) {
                if (data->m_properties[i].m_propertyName == propertyName) {
                    targetIndex = i;
                    updateProperty = true;
                    data->m_canStoreStructureOnCode = false;
                    break;
                }
            }
        }

        ObjectStructurePropertyDescriptor newDesc;
        if (code->m_stage == CreateObjectPrepare::FillKeyValue) {
            newDesc = ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::AllPresent);
        } else {
            data->m_canStoreStructureOnCode = false;
            FunctionObject* fn = registerFile[code->m_valueIndex].asFunctionObject();
            updateObjectGetterSetterFunctionName(state, fn, registerFile[code->m_keyIndex], code->m_isGetter);
            int flag = ObjectStructurePropertyDescriptor::ConfigurablePresent | ObjectStructurePropertyDescriptor::EnumerablePresent;
            if (code->m_isGetter) {
                flag = flag | ObjectStructurePropertyDescriptor::HasJSGetter;
            } else {
                flag = flag | ObjectStructurePropertyDescriptor::HasJSSetter;
            }
            JSGetterSetter* gs;
            if (updateProperty) {
                const auto& oldDesc = data->m_properties[targetIndex].m_descriptor;
                if (oldDesc.isDataProperty()) {
                    gs = new JSGetterSetter(Value(Value::EmptyValue), Value(Value::EmptyValue));
                } else {
                    if (oldDesc.hasJSGetter()) {
                        flag = flag | ObjectStructurePropertyDescriptor::HasJSGetter;
                    } else {
                        flag = flag | ObjectStructurePropertyDescriptor::HasJSSetter;
                    }
                    gs = interpreterValue(data->m_values[targetIndex]).asPointerValue()->asJSGetterSetter();
                }
            } else {
                gs = new JSGetterSetter(Value(Value::EmptyValue), Value(Value::EmptyValue));
            }

            if (code->m_isGetter) {
                gs->setGetter(fn);
            } else {
                gs->setSetter(fn);
            }
            newValue = gs;
            newDesc = ObjectStructurePropertyDescriptor::createAccessorDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)flag);
        }

        if (updateProperty) {
            data->m_properties[targetIndex] = ObjectStructureItem(propertyName, newDesc);
            data->m_values[targetIndex] = newValue;
        } else {
            data->m_properties.pushBack(ObjectStructureItem(propertyName, newDesc));
            data->m_values.pushBack(newValue);
        }
    }
}

NEVER_INLINE void InterpreterSlowPath::createArrayOperation(ExecutionState& state, CreateArray* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    registerFile[code->m_registerIndex] = new ArrayObject(state, (uint64_t)code->m_length);
}

NEVER_INLINE void InterpreterSlowPath::createFunctionOperation(ExecutionState& state, CreateFunction* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    InterpretedCodeBlock* cb = code->m_codeBlock;

    LexicalEnvironment* outerLexicalEnvironment = state.mostNearestHeapAllocatedLexicalEnvironment().unwrap();

    bool isGenerator = cb->isGenerator();
    bool isAsync = cb->isAsync();
    Context* functionRealm = cb->context();
    Object* proto = functionRealm->globalObject()->functionPrototype();

    if (UNLIKELY(isGenerator && isAsync)) {
        proto = functionRealm->globalObject()->asyncGenerator();
        Value thisValue = cb->isArrowFunctionExpression() ? registerFile[byteCodeBlock->m_requiredOperandRegisterNumber] : Value(Value::EmptyValue);
        Object* homeObject = (cb->isObjectMethod() || cb->isClassMethod() || cb->isClassStaticMethod()) ? registerFile[code->m_homeObjectRegisterIndex].asObject() : nullptr;
        registerFile[code->m_registerIndex] = new ScriptAsyncGeneratorFunctionObject(state, proto, cb, outerLexicalEnvironment, thisValue, homeObject);
    } else if (UNLIKELY(isGenerator)) {
        proto = functionRealm->globalObject()->generator();
        ASSERT(!cb->isArrowFunctionExpression());
        Value thisValue(Value::EmptyValue);
        Object* homeObject = (cb->isObjectMethod() || cb->isClassMethod() || cb->isClassStaticMethod()) ? registerFile[code->m_homeObjectRegisterIndex].asObject() : nullptr;
        registerFile[code->m_registerIndex] = new ScriptGeneratorFunctionObject(state, proto, cb, outerLexicalEnvironment, thisValue, homeObject);
    } else if (UNLIKELY(isAsync)) {
        proto = functionRealm->globalObject()->asyncFunctionPrototype();
        Value thisValue = cb->isArrowFunctionExpression() ? registerFile[code->m_homeObjectRegisterIndex] : Value(Value::EmptyValue);
        Object* homeObject = (cb->isObjectMethod() || cb->isClassMethod() || cb->isClassStaticMethod()) ? registerFile[code->m_homeObjectRegisterIndex].asObject() : nullptr;
        registerFile[code->m_registerIndex] = new ScriptAsyncFunctionObject(state, proto, cb, outerLexicalEnvironment, thisValue, homeObject);
    } else if (cb->isArrowFunctionExpression()) {
        if (UNLIKELY(cb->isOneExpressionOnlyVirtualArrowFunctionExpression() || cb->isFunctionBodyOnlyVirtualArrowFunctionExpression())) {
            registerFile[code->m_registerIndex] = new ScriptVirtualArrowFunctionObject(state, proto, cb, outerLexicalEnvironment);
        } else {
            registerFile[code->m_registerIndex] = new ScriptArrowFunctionObject(state, proto, cb, outerLexicalEnvironment, registerFile[code->m_homeObjectRegisterIndex]);
        }
    } else if (cb->isObjectMethod() || cb->isClassMethod() || cb->isClassStaticMethod()) {
        registerFile[code->m_registerIndex] = new ScriptClassMethodFunctionObject(state, proto, cb, outerLexicalEnvironment, registerFile[code->m_homeObjectRegisterIndex].asObject());
    } else {
        registerFile[code->m_registerIndex] = new ScriptFunctionObject(state, proto, cb, outerLexicalEnvironment, true, false);
    }
}

NEVER_INLINE ArrayObject* InterpreterSlowPath::createRestElementOperation(ExecutionState& state, ByteCodeBlock* byteCodeBlock, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    ASSERT(state.resolveCallee());

    size_t parameterLen = (size_t)byteCodeBlock->m_codeBlock->parameterCount() - 1; // parameter length except the rest element
    size_t argc = state.argc();
    if (argc > parameterLen) {
        return new ArrayObject(state, state.argv() + parameterLen, argc - parameterLen);
    }

    return new ArrayObject(state);
}

NEVER_INLINE InterpreterSlowPath::Continuation InterpreterSlowPath::tryOperation(ExecutionState* state, size_t programCounter, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(*state, programCounter);
    ControlFlowRecordStackUnwindGuard unwindGuard(state->rareData()->ensureControlFlowRecordStack(state->context()->vmInstance()));
    uint8_t* codeBuffer = byteCodeBlock->m_code.data();
    TryOperation* code = (TryOperation*)programCounter;

    const bool inPauserScope = state->inPauserScope();
    const bool inPauserResumeProcess = code->m_isTryResumeProcess || code->m_isCatchResumeProcess || code->m_isFinallyResumeProcess;
    // NOTE in msvc 2019, taking value of isTryResumeProcess is required by compiler bug
    // the value of `code` is changed if programCounter is changed in release mode :(
    const bool isTryResumeProcess = code->m_isTryResumeProcess;
    const bool isCatchResumeProcess = code->m_isCatchResumeProcess;

    const bool shouldUseHeapAllocatedState = inPauserScope && !inPauserResumeProcess;
    ExtendedExecutionState* newState;

    if (UNLIKELY(shouldUseHeapAllocatedState)) {
        newState = new ExtendedExecutionState(state, state->lexicalEnvironment(), state->inStrictMode());
    } else {
        newState = new (alloca(sizeof(ExtendedExecutionState))) ExtendedExecutionState(state, state->lexicalEnvironment(), state->inStrictMode());
    }

#ifdef ESCARGOT_DEBUGGER
    Debugger::updateStopState(state->context()->debugger(), state, newState);
#endif /* ESCARGOT_DEBUGGER */

    if (LIKELY(!inPauserResumeProcess)) {
        state->rareData()->ensureControlFlowRecordStack(state->context()->vmInstance())->push();
        newState->rareData()->setControlFlowRecordStack(state->rareData()->controlFlowRecordStack());
    }

    // the trace of a caught exception, kept for the rethrow after the finally block, together with
    // the StackTraceData already built from it so the rethrow does not build another
    StackTraceDataOnStackVector stackTraceDataVector;
    Optional<StackTraceData*> stackTraceData;

    if (LIKELY(!code->m_isCatchResumeProcess && !code->m_isFinallyResumeProcess)) {
        auto interpretCatch = [&]() -> bool {
            try {
#if defined(ENABLE_EXTENDED_API)
                ExecutionStateVariableChanger<void (*)(ExecutionState&, bool)> changer(*state, [](ExecutionState& state, bool in) {
                    state.m_onCatch = in;
                });
#endif
#ifdef ESCARGOT_DEBUGGER
                newState->context()->setStoppingOnExceptionInProgress(false);
#endif /* ESCARGOT_DEBUGGER */
                Interpreter::interpret(newState, byteCodeBlock, (size_t)codeBuffer + code->m_catchPosition, registerFile);
                if (newState->inExecutionStopState()) {
                    return true;
                }
            } catch (const Value& val) {
                stackTraceDataVector = std::move(newState->context()->vmInstance()->currentSandBox()->stackTraceDataVector());
                stackTraceData = newState->context()->vmInstance()->currentSandBox()->materializedStackTraceData(val);
                newState->rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsThrow, val));
            }
            return false;
        };
#ifdef ASAN_ENABLED
        bool shouldInterpretCatch = false;
#endif
        try {
#if defined(ENABLE_EXTENDED_API)
            ExecutionStateVariableChanger<void (*)(ExecutionState&, bool)> changer(*state, [](ExecutionState& state, bool in) {
                state.m_onTry = in;
            });
#endif

            size_t newPc = programCounter + sizeof(TryOperation);
            Interpreter::interpret(newState, byteCodeBlock, newPc, registerFile);
            if (newState->inExecutionStopState()) {
                return Continuation::returnValue(state, Value());
            }
            if (UNLIKELY(isTryResumeProcess && newState->parent()->inExecutionStopState())) {
                return Continuation::returnValue(state, Value());
            }
            clearStack<512>();
            if (UNLIKELY(isTryResumeProcess)) {
#ifdef ESCARGOT_DEBUGGER
                Debugger::updateStopState(state->context()->debugger(), newState, ESCARGOT_DEBUGGER_ALWAYS_STOP);
#endif /* ESCARGOT_DEBUGGER */
                state = newState->parent();
                code = (TryOperation*)(byteCodeBlock->m_code.data() + newState->rareData()->m_programCounterWhenItStoppedByYield);
                publishProgramCounter(*state, code);
                newState = new ExtendedExecutionState(state, state->lexicalEnvironment(), state->inStrictMode()); //
                newState->rareData()->setControlFlowRecordStack(state->rareData()->controlFlowRecordStack());
            }
        } catch (const Value& val) {
            if (UNLIKELY(code->m_isTryResumeProcess)) {
#ifdef ESCARGOT_DEBUGGER
                Debugger::updateStopState(state->context()->debugger(), newState, ESCARGOT_DEBUGGER_ALWAYS_STOP);
#endif /* ESCARGOT_DEBUGGER */
                state = newState->parent();
                code = (TryOperation*)(byteCodeBlock->m_code.data() + newState->rareData()->m_programCounterWhenItStoppedByYield);
                publishProgramCounter(*state, code);
                newState = new ExtendedExecutionState(state, state->lexicalEnvironment(), state->inStrictMode());
                newState->rareData()->setControlFlowRecordStack(state->rareData()->controlFlowRecordStack());
            }

            newState->context()->vmInstance()->currentSandBox()->fillStackDataIntoErrorObject(val);

#ifndef NDEBUG
            char* dumpErrorInTryCatch = getenv("DUMP_ERROR_IN_TRY_CATCH");
            if (dumpErrorInTryCatch && (strcmp(dumpErrorInTryCatch, "1") == 0)) {
                StackTraceData* data = StackTraceData::create(newState->context()->vmInstance()->currentSandBox(), val);
                StringBuilder builder;
                builder.appendString("Caught error in try-catch block\n");
                data->buildStackTrace(newState->context(), builder);
                ESCARGOT_LOG_ERROR("%s\n", builder.finalize()->toUTF8StringData().data());
            }
#endif
            stackTraceDataVector = std::move(newState->context()->vmInstance()->currentSandBox()->stackTraceDataVector());
            stackTraceData = newState->context()->vmInstance()->currentSandBox()->materializedStackTraceData(val);
            if (!code->m_hasCatch) {
                newState->rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsThrow, val));
            } else {
                stackTraceDataVector.clear();
                stackTraceData = NullOption;
                registerFile[code->m_catchedValueRegisterIndex] = val;
#ifdef ASAN_ENABLED
                shouldInterpretCatch = true;
#else
                    if (interpretCatch()) {
                        return Continuation::returnValue(state, Value());
                    }
#endif
            }
        }
#ifdef ASAN_ENABLED
        // The caught value is rooted in registerFile. Leave the C++ handler
        // and release its GC pause before executing arbitrary JS catch code.
        if (shouldInterpretCatch && interpretCatch()) {
            return Continuation::returnValue(state, Value());
        }
#endif
    } else if (code->m_isCatchResumeProcess) {
        try {
#if defined(ENABLE_EXTENDED_API)
            ExecutionStateVariableChanger<void (*)(ExecutionState&, bool)> changer(*state, [](ExecutionState& state, bool in) {
                state.m_onCatch = in;
            });
#endif
            Interpreter::interpret(newState, byteCodeBlock, programCounter + sizeof(TryOperation), registerFile);
            if (UNLIKELY(newState->inExecutionStopState() || newState->parent()->inExecutionStopState())) {
                return Continuation::returnValue(state, Value());
            }
            state = newState->parent();
            code = (TryOperation*)(byteCodeBlock->m_code.data() + newState->rareData()->m_programCounterWhenItStoppedByYield);
            publishProgramCounter(*state, code);
        } catch (const Value& val) {
            state = newState->parent();
            code = (TryOperation*)(byteCodeBlock->m_code.data() + newState->rareData()->m_programCounterWhenItStoppedByYield);
            publishProgramCounter(*state, code);
            state->rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsThrow, val));
        }
    }

    if (code->m_isFinallyResumeProcess) {
#if defined(ENABLE_EXTENDED_API)
        ExecutionStateVariableChanger<void (*)(ExecutionState&, bool)> changer(*state, [](ExecutionState& state, bool in) {
            state.m_onFinally = in;
        });
#endif
        Interpreter::interpret(newState, byteCodeBlock, programCounter + sizeof(TryOperation), registerFile);
        if (newState->inExecutionStopState() || newState->parent()->inExecutionStopState()) {
            return Continuation::returnValue(state, Value());
        }
        state = newState->parent();
        code = (TryOperation*)(byteCodeBlock->m_code.data() + newState->rareData()->m_programCounterWhenItStoppedByYield);
        publishProgramCounter(*state, code);
    } else if (code->m_hasFinalizer) {
        if (UNLIKELY(isCatchResumeProcess)) {
#ifdef ESCARGOT_DEBUGGER
            Debugger::updateStopState(state->context()->debugger(), newState, ESCARGOT_DEBUGGER_ALWAYS_STOP);
#endif /* ESCARGOT_DEBUGGER */
            // The catch resume frame has finished. Run the finalizer in a state
            // that shares the original try's completions and can suspend again.
            newState = new ExtendedExecutionState(state, state->lexicalEnvironment(), state->inStrictMode());
            newState->rareData()->setControlFlowRecordStack(state->rareData()->controlFlowRecordStack());
        }
#if defined(ENABLE_EXTENDED_API)
        ExecutionStateVariableChanger<void (*)(ExecutionState&, bool)> changer(*state, [](ExecutionState& state, bool in) {
            state.m_onFinally = in;
        });
#endif
        Interpreter::interpret(newState, byteCodeBlock, (size_t)codeBuffer + code->m_tryCatchEndPosition, registerFile);
        if (newState->inExecutionStopState()) {
            return Continuation::returnValue(state, Value());
        }
    }

    clearStack<512>();

#ifdef ESCARGOT_DEBUGGER
    Debugger::updateStopState(state->context()->debugger(), newState, state);
#endif /* ESCARGOT_DEBUGGER */

    auto record = state->rareData()->controlFlowRecordStack()->takeBack();

    if (record) {
        if (record->reason() == ControlFlowRecord::NeedsJump) {
            size_t pos = record->wordValue();
            record->m_count--;
            if (record->count() && (record->outerLimitCount() < record->count())) {
                state->rareData()->controlFlowRecordStack()->setBack(record.value());
                return Continuation::returnValue(state, Value());
            } else {
                return Continuation::resumeAt(state, jumpTo(codeBuffer, pos));
            }
        } else if (record->reason() == ControlFlowRecord::NeedsThrow) {
            if (UNLIKELY(inPauserResumeProcess)) {
                state->m_programCounter = 0;
            }
            state->context()->vmInstance()->currentSandBox()->rethrowPreviouslyCaughtException(*state, record->value(), std::move(stackTraceDataVector), stackTraceData);
            ASSERT_NOT_REACHED();
            // never get here. but I add return statement for removing compile warning
            return Continuation::resumeAt(state, programCounter);
        } else if (record->reason() == ControlFlowRecord::NeedsReturn) {
            record->m_count--;
            if (record->count()) {
                state->rareData()->controlFlowRecordStack()->setBack(record.value());
            }
            return Continuation::returnValue(state, record->value());
        } else {
#if defined(ENABLE_TCO)
            // NeedsRecursion should be allocated in one of catch or finally block
            ASSERT(record->reason() == ControlFlowRecord::NeedsRecursion);
            ASSERT(!inPauserScope && !inPauserResumeProcess);
            ASSERT(code->m_hasCatch || code->m_hasFinalizer);
            ASSERT(record->m_value == state->resolveCallee());
#ifndef NDEBUG
            // check this value
            if (state->inStrictMode()) {
                ASSERT(registerFile[byteCodeBlock->m_requiredOperandRegisterNumber].isUndefined());
            } else {
                ASSERT(registerFile[byteCodeBlock->m_requiredOperandRegisterNumber] == Value(state->context()->globalObjectProxy()));
            }
#endif

            Value callee = record->m_value;
            size_t argCount = record->m_count;
            size_t argStartIndex = record->m_outerLimitCount;
            // At the start of tail call, we need to allocate a buffer for arguments
            // because recursive tail call reuses this buffer
            if (UNLIKELY(!state->inTCO())) {
                ASSERT(ThreadLocal::tcoBuffer());
                state->initTCOWithBuffer(ThreadLocal::tcoBuffer());
            }
            state->m_argc = argCount;

            // its safe to overwrite arguments because old arguments are no longer necessary
            ASSERT(state->m_argc == argCount);
            for (size_t i = 0; i < state->m_argc; i++) {
                state->m_argv[i] = registerFile[argStartIndex + i];
            }

            // continue at the first bytecode of the callee
            return Continuation::resumeAt(state, reinterpret_cast<size_t>(byteCodeBlock->m_code.data()));
#else
                ASSERT_UNREACHABLE();
#endif
        }
    } else {
        return Continuation::resumeAt(state, jumpTo(codeBuffer, code->m_finallyEndPosition));
    }
}

NEVER_INLINE void InterpreterSlowPath::initializeClassOperation(ExecutionState& state, InitializeClass* code, Value* registerFile, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, code);
    if (code->m_stage == InitializeClass::CreateClass) {
        Value protoParent;
        Value constructorParent;

        // http://www.ecma-international.org/ecma-262/6.0/#sec-runtime-semantics-classdefinitionevaluation

        bool heritagePresent = code->m_superClassRegisterIndex != REGISTER_LIMIT;

        // 5.
        if (!heritagePresent) {
            // 5.a
            protoParent = state.context()->globalObject()->objectPrototype();
            // 5.b
            constructorParent = state.context()->globalObject()->functionPrototype();

        } else {
            // 5.a-c
            const Value& superClass = registerFile[code->m_superClassRegisterIndex];

            if (superClass.isNull()) {
                protoParent = Value(Value::Null);
                constructorParent = state.context()->globalObject()->functionPrototype();
            } else if (!superClass.isConstructor()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::Class_Extends_Value_Is_Not_Object_Nor_Null);
            } else {
                if (superClass.isObject() && superClass.asObject()->isGeneratorObject()) {
                    ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::Class_Prototype_Is_Not_Object_Nor_Null);
                }

                protoParent = superClass.asObject()->get(state, ObjectPropertyName(state.context()->staticStrings().prototype)).value(state, Value());

                if (!protoParent.isObject() && !protoParent.isNull()) {
                    ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::Class_Prototype_Is_Not_Object_Nor_Null);
                }

                constructorParent = superClass;
            }
        }

        constructorParent.asObject()->markAsPrototypeObject(state);

        ScriptClassConstructorPrototypeObject* proto = new ScriptClassConstructorPrototypeObject(state);
        proto->setPrototype(state, protoParent);

        ScriptClassConstructorFunctionObject* constructor;

        Optional<AtomicString> name;
        if (code->m_name) {
            name = AtomicString(state, code->m_name);
        }

        auto outerClassConstructor = state.nearestPrivateMemberContextObject();

        if (code->m_codeBlock) {
            constructor = new ScriptClassConstructorFunctionObject(state, constructorParent.asObject(), code->m_codeBlock,
                                                                   state.mostNearestHeapAllocatedLexicalEnvironment().unwrap(), proto,
                                                                   outerClassConstructor, code->m_classSrc, name);
        } else {
            if (!heritagePresent) {
                Value argv[] = { String::emptyString(), String::emptyString() };
                auto functionSource = FunctionObject::createDynamicFunctionScript(state, state.context()->staticStrings().constructor, 1, &argv[0], argv[1], true, false, false, false, true);
                functionSource.codeBlock->setAsClassConstructor();
                constructor = new ScriptClassConstructorFunctionObject(state, constructorParent.asObject(),
                                                                       functionSource.codeBlock, functionSource.outerEnvironment, proto,
                                                                       outerClassConstructor, code->m_classSrc, name);
            } else {
                Value argv[] = { state.context()->staticStrings().lazyDotDotDotArgs().string(),
                                 state.context()->staticStrings().lazySuperDotDotDotArgs().string() };
                auto functionSource = FunctionObject::createDynamicFunctionScript(state, state.context()->staticStrings().constructor, 1, &argv[0], argv[1], true, false, false, true, true);
                functionSource.codeBlock->setAsClassConstructor();
                functionSource.codeBlock->setAsDerivedClassConstructor();
                functionSource.codeBlock->setAsImplicitDerivedClassConstructor();
                constructor = new ScriptClassConstructorFunctionObject(state, constructorParent.asObject(),
                                                                       functionSource.codeBlock, functionSource.outerEnvironment, proto,
                                                                       outerClassConstructor, code->m_classSrc, name);
            }
        }

#if defined(ESCARGOT_V8_COMPAT)
        if (!code->m_codeBlock) {
            constructor->interpretedCodeBlock()->script()->inheritClassCompileHints(byteCodeBlock->m_codeBlock->script(), code->m_classSrc);
        }
#endif
        constructor->asFunctionObject()->setFunctionPrototype(state, proto);

        // Perform CreateMethodProperty(proto, "constructor", F).
        // --> CreateMethodProperty: Let newDesc be the PropertyDescriptor{[[Value]]: V, [[Writable]]: true, [[Enumerable]]: false, [[Configurable]]: true}.
        proto->defineOwnProperty(state, state.context()->staticStrings().constructor, ObjectPropertyDescriptor(constructor, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::NonEnumerablePresent | ObjectPropertyDescriptor::ValuePresent)));

        registerFile[code->m_classConstructorRegisterIndex] = constructor;
        registerFile[code->m_classPrototypeRegisterIndex] = proto;
    } else if (code->m_stage == InitializeClass::SetFieldFunctionName) {
        ASSERT(state.argc());
        const Value& key = state.argv()[state.argc() - 1];
        Value name = key.isSymbol() ? createObjectPropertyFunctionName(state, key, "", 0) : key;
        registerFile[code->m_classConstructorRegisterIndex].asFunctionObject()->defineOwnProperty(state, state.context()->staticStrings().name, ObjectPropertyDescriptor(name, ObjectPropertyDescriptor::ConfigurablePresent));
    } else {
        auto classConstructor = registerFile[code->m_classConstructorRegisterIndex].asFunctionObject()->asScriptClassConstructorFunctionObject();
        if (code->m_stage == InitializeClass::SetFieldSize) {
            classConstructor->m_instanceFieldInitData.resize(code->m_fieldSize);
            classConstructor->m_staticFieldInitData.vector().resize(0, code->m_staticFieldSize);
        } else if (code->m_stage == InitializeClass::InitField) {
            registerFile[code->m_propertyInitRegisterIndex] = registerFile[code->m_propertyInitRegisterIndex].toPropertyKey(state);
            std::get<0>(classConstructor->m_instanceFieldInitData[code->m_initFieldIndex]) = registerFile[code->m_propertyInitRegisterIndex];
            std::get<2>(classConstructor->m_instanceFieldInitData[code->m_initFieldIndex]) = ScriptClassConstructorFunctionObject::NotPrivate;
        } else if (code->m_stage == InitializeClass::InitPrivateField) {
            registerFile[code->m_privatePropertyInitRegisterIndex] = registerFile[code->m_privatePropertyInitRegisterIndex].toPropertyKey(state);
            std::get<0>(classConstructor->m_instanceFieldInitData[code->m_initPrivateFieldIndex]) = registerFile[code->m_privatePropertyInitRegisterIndex];
            std::get<2>(classConstructor->m_instanceFieldInitData[code->m_initPrivateFieldIndex]) = code->m_initPrivateFieldType;
        } else if (code->m_stage == InitializeClass::SetFieldData) {
            std::get<1>(classConstructor->m_instanceFieldInitData[code->m_setFieldIndex]) = registerFile[code->m_propertySetRegisterIndex];
        } else if (code->m_stage == InitializeClass::SetPrivateFieldData) {
            std::get<1>(classConstructor->m_instanceFieldInitData[code->m_setPrivateFieldIndex]) = registerFile[code->m_privatePropertySetRegisterIndex];
        } else if (code->m_stage == InitializeClass::InitStaticField) {
            std::get<0>(classConstructor->m_staticFieldInitData[code->m_staticFieldInitIndex]) = registerFile[code->m_staticPropertyInitRegisterIndex].toPropertyKey(state);
        } else if (code->m_stage == InitializeClass::InitStaticPrivateField) {
            std::get<0>(classConstructor->m_staticFieldInitData[code->m_staticPrivateFieldInitIndex]) = registerFile[code->m_staticPrivatePropertyInitRegisterIndex];
            std::get<1>(classConstructor->m_staticFieldInitData[code->m_staticPrivateFieldInitIndex]) = ScriptClassConstructorFunctionObject::PrivateFieldValue;
        } else if (code->m_stage == InitializeClass::SetStaticFieldData) {
            Value key = std::get<0>(classConstructor->m_staticFieldInitData[code->m_staticFieldSetIndex]);
            Value v = registerFile[code->m_staticPropertySetRegisterIndex];
            if (!v.isUndefined()) {
                v = v.asPointerValue()->asScriptVirtualArrowFunctionObject()->callFieldInitializer(state, Value(classConstructor), classConstructor, key);
            }
            classConstructor->defineOwnPropertyThrowsException(state,
                                                               ObjectPropertyName(state, key),
                                                               ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent));
        } else if (code->m_stage == InitializeClass::SetStaticPrivateFieldData) {
            Value v = registerFile[code->m_staticPrivatePropertySetRegisterIndex];
            auto type = code->m_setStaticPrivateFieldType;
            if (type == ScriptClassConstructorFunctionObject::PrivateFieldValue && !v.isUndefined()) {
                v = v.asPointerValue()->asScriptVirtualArrowFunctionObject()->callInitializer(state, Value(classConstructor), classConstructor);
            }
            bool isGetter = type == ScriptClassConstructorFunctionObject::PrivateFieldGetter;
            bool isSetter = type == ScriptClassConstructorFunctionObject::PrivateFieldSetter;
            Object* contextObject = classConstructor->asScriptClassConstructorFunctionObject();

            if (isGetter || isSetter) {
                classConstructor->addPrivateAccessor(state, contextObject, AtomicString(state, Value(std::get<0>(classConstructor->m_staticFieldInitData[code->m_staticPrivateFieldSetIndex])).asString()), v.asFunctionObject(), isGetter, isSetter);
            } else if (type == ScriptClassConstructorFunctionObject::PrivateFieldMethod) {
                classConstructor->addPrivateMethod(state, contextObject, AtomicString(state, Value(std::get<0>(classConstructor->m_staticFieldInitData[code->m_staticPrivateFieldSetIndex])).asString()), v.asFunctionObject());
            } else {
                classConstructor->addPrivateField(state, contextObject, AtomicString(state, Value(std::get<0>(classConstructor->m_staticFieldInitData[code->m_staticPrivateFieldSetIndex])).asString()), v);
            }
        } else if (code->m_stage == InitializeClass::RunStaticInitializer) {
            Value v = registerFile[code->m_staticPropertySetRegisterIndex];
            v = v.asPointerValue()->asScriptVirtualArrowFunctionObject()->callInitializer(state, Value(classConstructor), classConstructor);
        } else {
            ASSERT(code->m_stage == InitializeClass::CleanupStaticData);
            classConstructor->m_staticFieldInitData.clear();
        }
    }
}

NEVER_INLINE void InterpreterSlowPath::superOperation(ExecutionState& state, SuperReference* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    if (code->m_isCall) {
        // Let newTarget be GetNewTarget().
        Object* newTarget = state.getNewTarget();
        // If newTarget is undefined, throw a ReferenceError exception.
        if (!newTarget) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::New_Target_Is_Undefined);
        }
        registerFile[code->m_dstIndex] = state.getSuperConstructor();
    } else {
        registerFile[code->m_dstIndex] = state.makeSuperPropertyReference();
    }
}

NEVER_INLINE void InterpreterSlowPath::complexSetObjectOperation(ExecutionState& state, ComplexSetObjectOperation* code, Value* registerFile, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, code);
    if (code->m_type == ComplexSetObjectOperation::Super) {
        // find `this` value for receiver
        Value thisValue(Value::ForceUninitialized);
        if (byteCodeBlock->m_codeBlock->needsToLoadThisBindingFromEnvironment()) {
            EnvironmentRecord* envRec = state.getThisEnvironment();
            ASSERT(envRec->isDeclarativeEnvironmentRecord() && envRec->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord());
            thisValue = envRec->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->getThisBinding(state);
        } else {
            thisValue = registerFile[byteCodeBlock->m_requiredOperandRegisterNumber];
        }

        const Value& object = registerFile[code->m_objectRegisterIndex];
        // PutValue
        // [...]
        // Else if IsPropertyReference(V) is true, then
        //    If HasPrimitiveBase(V) is true, then
        //    [...]
        //    Let succeeded be ? base.[[Set]](GetReferencedName(V), W, GetThisValue(V)).
        //    If succeeded is false and IsStrictReference(V) is true, throw a TypeError exception.
        Object* superBaseObject = object.toObject(state);
        ObjectPropertyName superPropertyName(state, registerFile[code->m_propertyNameIndex]);
        bool result = superBaseObject->set(state, superPropertyName, registerFile[code->m_loadRegisterIndex], thisValue);
        if (UNLIKELY(!result)) {
            // testing is strict mode || IsStrictReference(V)
            // IsStrictReference returns true if code is class method
            if (state.inStrictMode() || !state.resolveCallee()->codeBlock()->asInterpretedCodeBlock()->isObjectMethod()) {
                Object* tagObject = thisValue.isObject() ? thisValue.asObject() : superBaseObject;
                bool isGetterOnlyAccessor = Object::isGetterOnlyAccessorProperty(state, superBaseObject, superPropertyName);
                Object::throwCannotWriteError(state, tagObject, superPropertyName.toObjectStructurePropertyName(state), isGetterOnlyAccessor);
            }
        }
    } else {
        ASSERT(code->m_type == ComplexSetObjectOperation::Private || code->m_type == ComplexSetObjectOperation::PrivateWithoutOuterClass);
        const Value& object = registerFile[code->m_objectRegisterIndex];
        object.toObject(state)->setPrivateMember(state, state.findPrivateMemberContextObject(), code->m_propertyName, registerFile[code->m_loadRegisterIndex],
                                                 code->m_type == ComplexSetObjectOperation::Private);
    }
}

NEVER_INLINE void InterpreterSlowPath::complexGetObjectOperation(ExecutionState& state, ComplexGetObjectOperation* code, Value* registerFile, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, code);
    if (code->m_type == ComplexGetObjectOperation::Super) {
        // find `this` value for receiver
        Value thisValue(Value::ForceUninitialized);
        if (byteCodeBlock->m_codeBlock->needsToLoadThisBindingFromEnvironment()) {
            EnvironmentRecord* envRec = state.getThisEnvironment();
            ASSERT(envRec->isDeclarativeEnvironmentRecord() && envRec->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord());
            thisValue = envRec->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->getThisBinding(state);
        } else {
            thisValue = registerFile[byteCodeBlock->m_requiredOperandRegisterNumber];
        }

        Value object = registerFile[code->m_objectRegisterIndex];
        registerFile[code->m_storeRegisterIndex] = object.toObject(state)->get(state, ObjectPropertyName(state, registerFile[code->m_propertyNameIndex]), thisValue).value(state, thisValue);
    } else {
        ASSERT(code->m_type == ComplexGetObjectOperation::Private || code->m_type == ComplexGetObjectOperation::PrivateWithoutOuterClass);
        const Value& object = registerFile[code->m_objectRegisterIndex];
        registerFile[code->m_storeRegisterIndex] = object.toObject(state)->getPrivateMember(state, state.findPrivateMemberContextObject(), code->m_propertyName,
                                                                                            code->m_type == ComplexGetObjectOperation::Private);
    }
}

NEVER_INLINE InterpreterSlowPath::Continuation InterpreterSlowPath::openLexicalEnvironment(ExecutionState* state, size_t programCounter, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(*state, programCounter);
    ControlFlowRecordStackUnwindGuard unwindGuard(state->rareData()->ensureControlFlowRecordStack(state->context()->vmInstance()));
    OpenLexicalEnvironment* code = (OpenLexicalEnvironment*)programCounter;
    bool inWithStatement = code->m_kind == OpenLexicalEnvironment::WithStatement;

    ExtendedExecutionState* newState = nullptr;

    if (LIKELY(inWithStatement)) {
        // with statement case
        LexicalEnvironment* env = state->lexicalEnvironment();
        state->rareData()->ensureControlFlowRecordStack(state->context()->vmInstance())->push();
        size_t newPc = programCounter + sizeof(OpenLexicalEnvironment);
        uint8_t* codeBuffer = byteCodeBlock->m_code.data();

        // setup new env
        EnvironmentRecord* newRecord = new ObjectEnvironmentRecord(registerFile[code->m_withOrThisRegisterIndex].toObject(*state));
        LexicalEnvironment* newEnv = new LexicalEnvironment(newRecord, env);

        newState = new ExtendedExecutionState(state, newEnv, state->inStrictMode());
        newState->rareData()->setControlFlowRecordStack(state->rareData()->controlFlowRecordStack());
    } else {
        // resume execution case
        ASSERT(code->m_kind == OpenLexicalEnvironment::ResumeExecution);
        newState = new (alloca(sizeof(ExtendedExecutionState))) ExtendedExecutionState(state, nullptr, state->inStrictMode());
    }

#ifdef ESCARGOT_DEBUGGER
    Debugger::updateStopState(state->context()->debugger(), state, newState);
#endif /* ESCARGOT_DEBUGGER */

    size_t newPc = programCounter + sizeof(OpenLexicalEnvironment);
    uint8_t* codeBuffer = byteCodeBlock->m_code.data();

    Interpreter::interpret(newState, byteCodeBlock, newPc, registerFile);

    if (newState->inExecutionStopState() || (!inWithStatement && newState->parent()->inExecutionStopState())) {
        return Continuation::returnValue(state, Value());
    }

    if (UNLIKELY(!inWithStatement)) {
        state = newState->parent();
        code = (OpenLexicalEnvironment*)(byteCodeBlock->m_code.data() + newState->rareData()->m_programCounterWhenItStoppedByYield);
        publishProgramCounter(*state, code);
    }

#ifdef ESCARGOT_DEBUGGER
    Debugger::updateStopState(state->context()->debugger(), newState, state);
#endif /* ESCARGOT_DEBUGGER */

    auto record = state->rareData()->controlFlowRecordStack()->takeBack();

    if (record) {
        if (record->reason() == ControlFlowRecord::NeedsJump) {
            size_t pos = record->wordValue();
            record->m_count--;
            if (record->count() && (record->outerLimitCount() < record->count())) {
                state->rareData()->controlFlowRecordStack()->setBack(record.value());
                return Continuation::returnValue(state, Value());
            } else {
                return Continuation::resumeAt(state, jumpTo(codeBuffer, pos));
            }
        } else {
            ASSERT(record->reason() == ControlFlowRecord::NeedsReturn);
            record->m_count--;
            if (record->count()) {
                state->rareData()->controlFlowRecordStack()->setBack(record.value());
            }
            return Continuation::returnValue(state, record->value());
        }
    } else {
        return Continuation::resumeAt(state, jumpTo(codeBuffer, code->m_endPostion));
    }
}

NEVER_INLINE void InterpreterSlowPath::replaceBlockLexicalEnvironmentOperation(ExecutionState& state, size_t programCounter, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, programCounter);
    ReplaceBlockLexicalEnvironmentOperation* code = (ReplaceBlockLexicalEnvironmentOperation*)programCounter;
    // setup new env
    EnvironmentRecord* newRecord;
    LexicalEnvironment* newEnv;

    bool shouldUseIndexedStorage = byteCodeBlock->m_codeBlock->canUseIndexedVariableStorage();
    InterpretedCodeBlock::BlockInfo* blockInfo = reinterpret_cast<InterpretedCodeBlock::BlockInfo*>(code->m_blockInfo);
    ASSERT(blockInfo && blockInfo->shouldAllocateEnvironment());
    if (LIKELY(shouldUseIndexedStorage)) {
        if (byteCodeBlock->m_codeBlock->canAllocateEnvironmentOnStack()) {
            newRecord = new (alloca(sizeof(DeclarativeEnvironmentRecordIndexedOnStack))) DeclarativeEnvironmentRecordIndexedOnStack(state, blockInfo);
        } else {
            newRecord = new DeclarativeEnvironmentRecordIndexed(state, blockInfo);
        }
    } else {
        newRecord = new DeclarativeEnvironmentRecordNotIndexed(state);

        auto& iv = blockInfo->identifiers();
        auto siz = iv.size();
        for (size_t i = 0; i < siz; i++) {
            newRecord->createBinding(state, iv[i].m_name, false, iv[i].m_isMutable, false);
        }
    }
    newEnv = new LexicalEnvironment(newRecord, state.lexicalEnvironment()->outerEnvironment());
    ASSERT(newEnv->isAllocatedOnHeap());

    state.setLexicalEnvironment(newEnv, state.inStrictMode());
}

NEVER_INLINE InterpreterSlowPath::Continuation InterpreterSlowPath::blockOperation(ExecutionState* state, BlockOperation* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(*state, code);
    ControlFlowRecordStackUnwindGuard unwindGuard(state->rareData()->ensureControlFlowRecordStack(state->context()->vmInstance()));
    // Push an empty completion before sharing the stack with newState.
    state->rareData()->ensureControlFlowRecordStack(state->context()->vmInstance())->push();
    size_t newPc = reinterpret_cast<size_t>(code) + sizeof(BlockOperation);
    uint8_t* codeBuffer = byteCodeBlock->m_code.data();

    // setup new env
    EnvironmentRecord* newRecord;
    LexicalEnvironment* newEnv;
    bool inPauserResumeProcess = code->m_blockInfo == nullptr;
    bool shouldUseIndexedStorage = byteCodeBlock->m_codeBlock->canUseIndexedVariableStorage();
    bool inPauserScope = state->inPauserScope();

    if (LIKELY(!inPauserResumeProcess)) {
        InterpretedCodeBlock::BlockInfo* blockInfo = reinterpret_cast<InterpretedCodeBlock::BlockInfo*>(code->m_blockInfo);
        ASSERT(blockInfo->shouldAllocateEnvironment());
        if (LIKELY(shouldUseIndexedStorage)) {
            if (byteCodeBlock->m_codeBlock->canAllocateEnvironmentOnStack()) {
                newRecord = new (alloca(sizeof(DeclarativeEnvironmentRecordIndexedOnStack))) DeclarativeEnvironmentRecordIndexedOnStack(*state, blockInfo);
            } else {
                newRecord = new DeclarativeEnvironmentRecordIndexed(*state, blockInfo);
            }
        } else {
            bool isParameterBodyScope = byteCodeBlock->m_codeBlock->functionBodyBlockIndex()
                && blockInfo->blockIndex() == byteCodeBlock->m_codeBlock->functionBodyBlockIndex();
            newRecord = new DeclarativeEnvironmentRecordNotIndexed(*state, isParameterBodyScope, blockInfo->fromCatchClauseNode());

            auto& iv = blockInfo->identifiers();
            auto siz = iv.size();
            for (size_t i = 0; i < siz; i++) {
                bool isParameterCopy = isParameterBodyScope && byteCodeBlock->m_codeBlock->isParameterName(iv[i].m_name);
                bool isParameterEvalBodyArguments = isParameterBodyScope
                    && byteCodeBlock->m_codeBlock->hasEvalInParameter() && byteCodeBlock->m_codeBlock->isArrowFunctionExpression()
                    && iv[i].m_name == byteCodeBlock->m_codeBlock->context()->staticStrings().arguments;
                newRecord->createBinding(*state, iv[i].m_name, false, iv[i].m_isMutable, isParameterCopy || isParameterEvalBodyArguments);
            }
        }
        if (LIKELY(blockInfo->canAllocateEnvironmentOnStack())) {
            newEnv = new (alloca(sizeof(LexicalEnvironment))) LexicalEnvironment(newRecord, state->lexicalEnvironment()
#ifndef NDEBUG
                                                                                                ,
                                                                                 false
#endif
            );
        } else {
            newEnv = new LexicalEnvironment(newRecord, state->lexicalEnvironment());
            ASSERT(newEnv->isAllocatedOnHeap());
        }
    } else {
        newRecord = nullptr;
        newEnv = nullptr;
    }

    bool shouldUseHeapAllocatedState = inPauserScope && !inPauserResumeProcess;
    ExtendedExecutionState* newState;
    if (UNLIKELY(shouldUseHeapAllocatedState)) {
        newState = new ExtendedExecutionState(state, newEnv, state->inStrictMode());
    } else {
        newState = new (alloca(sizeof(ExtendedExecutionState))) ExtendedExecutionState(state, newEnv, state->inStrictMode());
    }

#ifdef ESCARGOT_DEBUGGER
    Debugger::updateStopState(state->context()->debugger(), state, newState);
#endif /* ESCARGOT_DEBUGGER */

    if (!LIKELY(inPauserResumeProcess)) {
        newState->rareData()->setControlFlowRecordStack(state->rareData()->controlFlowRecordStack());
    }

    // Track the byte offset of the first instruction in this block so we can
    // detect when a NeedsJump destination falls within our own block range.
    size_t blockStartOffset = newPc - (size_t)codeBuffer;
    size_t innerPc = newPc;

interpretBlock:
    Interpreter::interpret(newState, byteCodeBlock, innerPc, registerFile);

    if (newState->inExecutionStopState() || (inPauserResumeProcess && newState->parent()->inExecutionStopState())) {
        return Continuation::returnValue(state, Value());
    }

    if (UNLIKELY(inPauserResumeProcess)) {
        state = newState->parent();
        code = (BlockOperation*)(byteCodeBlock->m_code.data() + newState->rareData()->m_programCounterWhenItStoppedByYield);
        publishProgramCounter(*state, code);
    }

#ifdef ESCARGOT_DEBUGGER
    Debugger::updateStopState(state->context()->debugger(), newState, state);
#endif /* ESCARGOT_DEBUGGER */

    auto record = state->rareData()->controlFlowRecordStack()->takeBack();

    if (record) {
        if (record->reason() == ControlFlowRecord::NeedsJump) {
            size_t pos = record->wordValue();
            record->m_count--;
            // When the destination falls inside this block's range, handle it
            // locally by re-running the inner interpreter from that position.
            // This must be checked before the normal propagation/final-hop logic
            // because the destination may be within this block regardless of count.
            if (!inPauserResumeProcess && pos >= blockStartOffset && pos < code->m_blockEndPosition) {
                innerPc = jumpTo(codeBuffer, pos);
                state->rareData()->controlFlowRecordStack()->push();
                goto interpretBlock;
            }
            if (record->count() && (record->outerLimitCount() < record->count())) {
                state->rareData()->controlFlowRecordStack()->setBack(record.value());
                return Continuation::returnValue(state, Value());
            } else {
                return Continuation::resumeAt(state, jumpTo(codeBuffer, pos));
            }
        } else {
            ASSERT(record->reason() == ControlFlowRecord::NeedsReturn);
            record->m_count--;
            if (record->count()) {
                state->rareData()->controlFlowRecordStack()->setBack(record.value());
            }
            return Continuation::returnValue(state, record->value());
        }
    } else {
        return Continuation::resumeAt(state, jumpTo(codeBuffer, code->m_blockEndPosition));
    }
}

NEVER_INLINE void InterpreterSlowPath::binaryInOperation(ExecutionState& state, BinaryInOperation* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    const Value& left = registerFile[code->m_srcIndex0];
    const Value& right = registerFile[code->m_srcIndex1];
    if (!right.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "type of rvalue is not Object");
    }

    if (UNLIKELY(code->m_extraData)) {
        const AtomicString name(state, left.asString());
        // 1 searches enclosing classes for an unambiguous name. Larger values
        // select a single lexical class, where 2 denotes the innermost one.
        size_t lookup = code->m_extraData;
        bool present = false;
        for (Object* owner = state.findPrivateMemberContextObject(); owner;
             owner = owner->asScriptClassConstructorFunctionObject()->outerClassConstructor().unwrap()) {
            if (lookup > 2) {
                --lookup;
                continue;
            }
            present = right.asObject()->hasPrivateMember(state, owner, name, false);
            if (present || lookup == 2) {
                break;
            }
        }
        registerFile[code->m_dstIndex] = Value(present);
    } else {
        registerFile[code->m_dstIndex] = Value(right.toObject(state)->hasProperty(state, ObjectPropertyName(state, left)));
    }
}

NEVER_INLINE Value InterpreterSlowPath::constructOperation(ExecutionState& state, const Value& constructor, const size_t argc, Value* argv, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    if (!constructor.isConstructor()) {
        if (constructor.isFunctionObject()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::Not_Constructor_Function, constructor.asFunctionObject()->codeBlock()->functionName());
        }
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::Not_Constructor);
    }

    return constructor.asObject()->construct(state, argc, argv, constructor.asObject());
}

static Value callDynamicImportResolved(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ExtendedNativeFunctionObject* self = state.resolveCallee()->asExtendedNativeFunctionObject();
    Script::ModuleData::ModulePromiseObject* promise = self->internalSlotAsPointer<Script::ModuleData::ModulePromiseObject>(0);
    Script::ModuleData::ModulePromiseObject* outerPromise = (Script::ModuleData::ModulePromiseObject*)argv[0].asPointerValue()->asPromiseObject();

    SandBox sb(state.context());
    auto result = sb.run([](ExecutionState& state, void* data) -> Value {
        Script* s = (Script*)data;
        if (!s->isExecuted()) {
            s->execute(state);
        }
        if (s->wasThereErrorOnModuleEvaluation()) {
            state.throwException(s->moduleEvaluationError());
        }
        return Value(s->getModuleNamespace(state));
    },
                         outerPromise->m_loadedScript.value());

    if (result.error.isEmpty()) {
        if (outerPromise->m_loadedScript->moduleData()->m_asyncEvaluating) {
            outerPromise->m_loadedScript->moduleData()->m_asyncPendingPromises.pushBack(promise);
        } else {
            promise->fulfill(state, result.result);
        }
    } else {
        promise->reject(state, result.error);
    }

    return Value();
}

static Value callDynamicImportRejected(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ExtendedNativeFunctionObject* self = state.resolveCallee()->asExtendedNativeFunctionObject();
    Script::ModuleData::ModulePromiseObject* promise = self->internalSlotAsPointer<Script::ModuleData::ModulePromiseObject>(0);
    if (argv[0].isObject() && argv[0].asObject()->isPromiseObject()) {
        Script::ModuleData::ModulePromiseObject* outerPromise = (Script::ModuleData::ModulePromiseObject*)argv[0].asPointerValue()->asPromiseObject();
        promise->reject(state, outerPromise->m_value);
    } else {
        promise->reject(state, argv[0]);
    }
    return Value();
}

NEVER_INLINE void InterpreterSlowPath::callFunctionComplexCase(ExecutionState& state, CallComplexCase* code, Value* registerFile, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, code);
    switch (code->m_kind) {
    case CallComplexCase::InWithScope: {
        const AtomicString& calleeName = code->m_calleeName;
        Value callee;
        EnvironmentRecord* record = getBindedEnvironmentRecordByName(state, state.lexicalEnvironment(), calleeName, byteCodeBlock, reinterpret_cast<size_t>(code), callee);
        // WithBaseObject supplies a receiver only for a with binding.
        Value receiver;
        if (record->isObjectEnvironmentRecord()) {
            receiver = record->asObjectEnvironmentRecord()->bindingObject();
        }

        if (code->m_isOptional && callee.isUndefinedOrNull()) {
            registerFile[code->m_resultIndex] = Value();
        } else {
            if (code->m_hasSpreadElement) {
                ValueVector spreadArgs;
                spreadFunctionArguments(state, &registerFile[code->m_argumentsStartIndex], code->m_argumentCount, spreadArgs, reinterpret_cast<size_t>(code));
                registerFile[code->m_resultIndex] = Object::call(state, callee, receiver, spreadArgs.size(), spreadArgs.data());
            } else {
                registerFile[code->m_resultIndex] = Object::call(state, callee, receiver, code->m_argumentCount, &registerFile[code->m_argumentsStartIndex]);
            }
        }
        break;
    }
    case CallComplexCase::MayBuiltinApply: {
        ASSERT(!code->m_isOptional);
        const Value& callee = registerFile[code->m_calleeIndex];
        const Value& receiver = registerFile[code->m_receiverOrThisIndex];
        if (UNLIKELY(!callee.isObject() || !receiver.isObject())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
        }

        auto functionRecord = state.mostNearestFunctionLexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord();

        if (callee.asObject() == state.context()->globalObject()->functionApply()) {
            if (!functionRecord->argumentsObject()) {
                Value* v = ALLOCA(sizeof(Value) * state.argc(), Value);
                if (state.argc()) {
                    memcpy(v, state.argv(), sizeof(Value) * state.argc());
                }
                registerFile[code->m_resultIndex] = receiver.asObject()->call(state, registerFile[code->m_argumentsStartIndex], state.argc(), v);
                return;
            }
        }

        ensureArgumentsObjectOperation(state, byteCodeBlock, registerFile, reinterpret_cast<size_t>(code));

        const auto& idInfo = byteCodeBlock->m_codeBlock->identifierInfos();
        AtomicString argumentsAtomicString = state.context()->staticStrings().arguments;
        Value argumentsValue;
        for (size_t i = 0; i < idInfo.size(); i++) {
            if (idInfo[i].m_name == argumentsAtomicString) {
                if (idInfo[i].m_needToAllocateOnStack) {
                    argumentsValue = registerFile[idInfo[i].m_indexForIndexedStorage + byteCodeBlock->m_requiredOperandRegisterNumber];
                } else {
                    argumentsValue = functionRecord->getBindingValue(state, argumentsAtomicString).m_value;
                }
            }
        }
        Value argv[2] = { registerFile[code->m_argumentsStartIndex], argumentsValue };
        registerFile[code->m_resultIndex] = callee.asObject()->call(state, registerFile[code->m_receiverOrThisIndex], 2, argv);
        break;
    }
    case CallComplexCase::MayBuiltinEval: {
        size_t argc;
        Value* argv;
        ValueVector spreadArgs;

        if (code->m_hasSpreadElement) {
            spreadFunctionArguments(state, &registerFile[code->m_argumentsStartIndex], code->m_argumentCount, spreadArgs, reinterpret_cast<size_t>(code));
            argv = spreadArgs.data();
            argc = spreadArgs.size();
        } else {
            argc = code->m_argumentCount;
            argv = &registerFile[code->m_argumentsStartIndex];
        }

        Value eval = registerFile[code->m_calleeIndex];
        if (code->m_isOptional && eval.isUndefinedOrNull()) {
            registerFile[code->m_resultIndex] = Value();
        } else {
            if (eval.equalsTo(state, state.context()->globalObject()->eval())) {
                // do eval
                Value arg;
                if (argc) {
                    arg = argv[0];
                }

#if defined(ESCARGOT_V8_COMPAT)
                if (!argc && state.context()->vmInstance()->v8Data()) {
                    registerFile[code->m_resultIndex] = state.context()->globalObject()->eval(state, arg);
                    break;
                }
#endif
                registerFile[code->m_resultIndex] = state.context()->globalObject()->evalLocal(state, arg, registerFile[code->m_receiverOrThisIndex],
                                                                                               byteCodeBlock->m_codeBlock->asInterpretedCodeBlock(),
                                                                                               code->m_inWithScope, code->m_isDirectEvalInParameterScope);
            } else {
                Value thisValue;
                if (code->m_inWithScope) {
                    LexicalEnvironment* env = state.lexicalEnvironment();
                    bool inParameterScope = isInParameterScope(byteCodeBlock, reinterpret_cast<size_t>(code));
                    while (env) {
                        if (UNLIKELY(inParameterScope) && isHiddenFromParameterScope(state, env->record(), state.context()->staticStrings().eval, byteCodeBlock, reinterpret_cast<size_t>(code))) {
                            env = env->outerEnvironment();
                            continue;
                        }
                        EnvironmentRecord::GetBindingValueResult result = env->record()->getBindingValue(state, state.context()->staticStrings().eval);
                        if (result.m_hasBindingValue) {
                            break;
                        }
                        env = env->outerEnvironment();
                    }
                    if (env && env->record()->isObjectEnvironmentRecord()) {
                        thisValue = env->record()->asObjectEnvironmentRecord()->bindingObject();
                    }
                }
                registerFile[code->m_resultIndex] = Object::call(state, eval, thisValue, argc, argv);
            }
        }
        break;
    }
    case CallComplexCase::WithSpreadElement: {
        ASSERT(!code->m_isOptional);
        const Value& callee = registerFile[code->m_calleeIndex];
        const Value& receiver = code->m_receiverOrThisIndex == REGISTER_LIMIT ? Value() : registerFile[code->m_receiverOrThisIndex];

        // if the callee Object is not callable, Object::call function throws builtin error
        // https://www.ecma-international.org/ecma-262/6.0/#sec-call
        // If IsCallable(F) is false, throw a TypeError exception.
        if (UNLIKELY(!callee.isObject())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
        }

        {
            ValueVector spreadArgs;
            spreadFunctionArguments(state, &registerFile[code->m_argumentsStartIndex], code->m_argumentCount, spreadArgs, reinterpret_cast<size_t>(code));
            // Return F.[[Call]](V, argumentsList).
            registerFile[code->m_resultIndex] = callee.asObject()->call(state, receiver, spreadArgs.size(), spreadArgs.data());
        }
        break;
    }
    case CallComplexCase::SoleSpreadElement: {
        ASSERT(!code->m_isOptional);
        const Value& callee = registerFile[code->m_calleeIndex];
        const Value& receiver = code->m_receiverOrThisIndex == REGISTER_LIMIT ? Value() : registerFile[code->m_receiverOrThisIndex];

        // m_argumentsStartIndex holds the raw iterable directly (see CallExpressionNode's
        // isSoleSpreadElement codegen) - no CreateSpreadArrayObject was built for it
        ValueVector spreadArgs;
        spreadSoleIterableArgument(state, registerFile[code->m_argumentsStartIndex], spreadArgs);

        // ArgumentListEvaluation precedes the callable check (ECMA-262 EvaluateCall).
        // The iterator must run, and its exception takes precedence over TypeError.
        if (UNLIKELY(!callee.isObject())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
        }

        registerFile[code->m_resultIndex] = callee.asObject()->call(state, receiver, spreadArgs.size(), spreadArgs.data());
        break;
    }
    case CallComplexCase::Super:
    case CallComplexCase::SuperSoleSpreadElement: {
        ASSERT(!code->m_isOptional);
        // Let newTarget be GetNewTarget().
        Object* newTarget = state.getNewTarget();
        // If newTarget is undefined, throw a ReferenceError exception. <-- we checked this at superOperation

        // Let func be GetSuperConstructor(). <-- superOperation did this to calleeIndex

        // Let argList be ArgumentListEvaluation of Arguments.
        // ReturnIfAbrupt(argList).
        size_t argc;
        Value* argv;
        ValueVector spreadArgs;

        if (code->m_kind == CallComplexCase::SuperSoleSpreadElement) {
            const Value& source = registerFile[code->m_argumentsStartIndex];
            if (byteCodeBlock->m_codeBlock->isImplicitDerivedClassConstructor()
                && source.isObject() && source.asObject()->isArrayObject()) {
                // The synthesized constructor is specified in terms of the
                // invocation's argument List, not an observable array spread.
                ArrayObject* args = source.asObject()->asArrayObject();
                const uint32_t length = args->arrayLength(state);
                spreadArgs.reserve(length);
                for (uint32_t i = 0; i < length; ++i) {
                    spreadArgs.push_back(args->getOwnProperty(state, ObjectPropertyName(state, i)).value(state, args));
                }
            } else {
                spreadSoleIterableArgument(state, source, spreadArgs);
            }
            argv = spreadArgs.data();
            argc = spreadArgs.size();
        } else if (code->m_hasSpreadElement) {
            spreadFunctionArguments(state, &registerFile[code->m_argumentsStartIndex], code->m_argumentCount, spreadArgs, reinterpret_cast<size_t>(code));
            argv = spreadArgs.data();
            argc = spreadArgs.size();
        } else {
            argc = code->m_argumentCount;
            argv = &registerFile[code->m_argumentsStartIndex];
        }

        // Let result be Construct(func, argList, newTarget).
        Value result;
        Value* stackStorage = registerFile + byteCodeBlock->m_requiredOperandRegisterNumber;
        // below if-statement is not spec
        // using this value on stack is trick for callConstructor util
        if (stackStorage[0].isObject() && stackStorage[0].asObject()) {
            result = stackStorage[0].asObject();
            if (registerFile[code->m_calleeIndex].isObject() && registerFile[code->m_calleeIndex].asObject()->isScriptClassConstructorFunctionObject()) {
                Object::callConstructor(state, registerFile[code->m_calleeIndex], result.asObject(), argc, argv, newTarget);
            } else {
                Object* proto = Object::getPrototypeFromConstructor(state, newTarget, [](ExecutionState& state, Context* constructorRealm) -> Object* {
                    return constructorRealm->globalObject()->objectPrototype();
                });
                result.asObject()->setPrototype(state, proto);
            }
        } else {
            result = Object::construct(state, registerFile[code->m_calleeIndex], argc, argv, newTarget);
        }

        // Let thisER be GetThisEnvironment( ).
        // Return thisER.BindThisValue(result).
        EnvironmentRecord* thisER = state.getThisEnvironment();
        FunctionEnvironmentRecord* r = thisER->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord();
        r->bindThisValue(state, result);
        r->functionObject()->asScriptClassConstructorFunctionObject()->initInstanceFieldMembers(state, result.asObject());
        registerFile[code->m_resultIndex] = result;
        break;
    }
    case CallComplexCase::Import: {
        // https://www.ecma-international.org/ecma-262/#sec-import-calls
        // Let referencingScriptOrModule be ! GetActiveScriptOrModule().
        Script* sourceScript = byteCodeBlock->m_codeBlock->script();
        Optional<Script*> referencingScriptOrModule = sourceScript;
        while (sourceScript->topCodeBlock()->isEvalCode() || sourceScript->topCodeBlock()->isEvalCodeInFunction()) {
            Optional<InterpretedCodeBlock*> parent = sourceScript->topCodeBlock()->parent();
            if (!parent && sourceScript->hostDefinedData())
                break;
            if (!parent) {
                // Indirect eval has no platform referrer, but the generated
                // script may still carry the caller's host import options.
                referencingScriptOrModule = nullptr;
                break;
            }
            sourceScript = parent->script();
            referencingScriptOrModule = sourceScript;
        }

        // Let argRef be the result of evaluating AssignmentExpression.
        // Let specifier be ? GetValue(argRef).
        const Value& specifier = registerFile[code->m_argumentsStartIndex];
        Platform::ModuleType moduleType = Platform::ModuleES;
        // Let promiseCapability be ! NewPromiseCapability(%Promise%).
        auto promiseCapability = PromiseObject::newPromiseCapability(state, state.context()->globalObject()->promise());

        // Let specifierString be ToString(specifier).
        String* specifierString = String::emptyString();
        // IfAbruptRejectPromise(specifierString, promiseCapability).
        try {
            specifierString = specifier.toString(state);

            if (code->m_argumentCount == 2) {
                moduleType = static_cast<Platform::ModuleType>(evaluateImportWithOperation(state, registerFile[code->m_argumentsStartIndex + 1]));
            }
        } catch (const Value& v) {
            Value thrownValue = v;
            // If value is an abrupt completion,
            // Perform ? Call(capability.[[Reject]], undefined, « value.[[Value]] »).
            Object::call(state, promiseCapability.m_rejectFunction, Value(), 1, &thrownValue);
            // Return capability.[[Promise]].
            registerFile[code->m_resultIndex] = promiseCapability.m_promise;
            break;
        }

#if defined(ESCARGOT_V8_COMPAT)
        // A V8 host resolves the import itself and supplies the resulting
        // promise. Other platforms load a script for Escargot to evaluate.
        auto imported = sourceScript->importDynamically(state, specifierString, moduleType);
        if (imported) {
            registerFile[code->m_resultIndex] = imported.value();
            break;
        }
#endif

        // Perform ! HostImportModuleDynamically(referencingScriptOrModule, specifierString, promiseCapability).
        // + https://tc39.es/proposal-top-level-await/#sec-finishdynamicimport
        // Let stepsFulfilled be the steps of a CallDynamicImportResolved function as specified below.
        // Let onFulfilled be CreateBuiltinFunction(stepsFulfilled, « »).
        // Let stepsRejected be the steps of a CallDynamicImportRejected function as specified below.
        // Let onRejected be CreateBuiltinFunction(stepsRejected, « »).
        // Perform ! PerformPromiseThen(innerPromise.[[Promise]], onFulfilled, onRejected).
        auto newModuleInnerPromise = new Script::ModuleData::ModulePromiseObject(state, state.context()->globalObject()->promisePrototype());
        auto innerPromiseCapability = newModuleInnerPromise->createResolvingFunctions(state);

        ExtendedNativeFunctionObject* onFulfilled = new ExtendedNativeFunctionObjectImpl<1>(state, NativeFunctionInfo(AtomicString(), callDynamicImportResolved, 1));
        onFulfilled->setInternalSlotAsPointer(0, promiseCapability.m_promise);
        ExtendedNativeFunctionObject* onRejected = new ExtendedNativeFunctionObjectImpl<1>(state, NativeFunctionInfo(AtomicString(), callDynamicImportRejected, 1));
        onRejected->setInternalSlotAsPointer(0, promiseCapability.m_promise);
        // Perform ! PerformPromiseThen(capability.[[Promise]], onFulfilled, onRejected).
        innerPromiseCapability.m_promise->asPromiseObject()->then(state, onFulfilled, onRejected);

        Global::platform()->hostImportModuleDynamically(byteCodeBlock->m_codeBlock->context(),
                                                        referencingScriptOrModule.unwrap(), specifierString, moduleType, innerPromiseCapability.m_promise->asPromiseObject());

        // Return promiseCapability.[[Promise]].
        registerFile[code->m_resultIndex] = promiseCapability.m_promise;
        break;
    }
    default:
        ASSERT_UNREACHABLE();
    }
}

NEVER_INLINE void InterpreterSlowPath::spreadFunctionArguments(ExecutionState& state, const Value* argv, const size_t argc, ValueVector& argVector, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    for (size_t i = 0; i < argc; i++) {
        Value arg = argv[i];
        if (arg.isObject() && arg.asObject()->isSpreadArray()) {
            ArrayObject* spreadArray = arg.asObject()->asArrayObject();
            if (spreadArray->isFastModeArray()) {
                for (size_t i = 0; i < spreadArray->arrayLength(state); i++) {
                    argVector.push_back(interpreterValue(spreadArray->m_fastModeData[i]));
                }
            } else {
                for (size_t i = 0; i < spreadArray->arrayLength(state); i++) {
                    argVector.push_back(spreadArray->getOwnProperty(state, ObjectPropertyName(state, i)).value(state, spreadArray));
                }
            }
        } else {
            argVector.push_back(arg);
        }
    }
}

NEVER_INLINE void InterpreterSlowPath::spreadSoleIterableArgument(ExecutionState& state, const Value& source, ValueVector& argVector)
{
    // `f(...args)` with nothing else in the argument list: unlike spreadFunctionArguments
    // (which re-flattens an already-built spread ArrayObject), there is no
    // CreateSpreadArrayObject here to unwrap - source is the raw iterable itself, so it can
    // be scanned directly with the same fast-mode-array/Set bulk-copy checks the array/Set
    // literal spread paths already use (IteratorObject::tryFastArrayIterationSource /
    // tryFastSetIterationSource), falling back to the generic iterator protocol otherwise
    Optional<ArrayObject*> fastArray = IteratorObject::tryFastArrayIterationSource(state, source);
    if (LIKELY(fastArray)) {
        ArrayObject* arr = fastArray.value();
        uint32_t len = arr->arrayLength(state);
        argVector.reserve(len);
        for (uint32_t i = 0; i < len; i++) {
            Value v = interpreterValue(arr->m_fastModeData[i]);
            // a hole reads as undefined (indexed-prototype protector already checked)
            argVector.push_back(LIKELY(!v.isEmpty()) ? v : Value());
        }
        return;
    }

    Optional<SetObject*> fastSet = IteratorObject::tryFastSetIterationSource(state, source);
    if (LIKELY(fastSet)) {
        const SetObject::SetObjectData& storage = fastSet.value()->storage();
        argVector.reserve(storage.size());
        for (size_t i = 0; i < storage.size(); i++) {
            Value v = storage[i];
            // deleted entries are tombstones left in place, not physically removed
            if (LIKELY(!v.isEmpty())) {
                argVector.push_back(v);
            }
        }
        return;
    }

    IteratorRecord* iteratorRecord = IteratorObject::getIterator(state, source);
    while (true) {
        auto next = IteratorObject::iteratorStepValue(state, iteratorRecord);
        if (!next.hasValue()) {
            break;
        }
        argVector.push_back(next.value());
    }
}

NEVER_INLINE void InterpreterSlowPath::createEnumerateObject(ExecutionState& state, CreateEnumerateObject* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    Object* obj = registerFile[code->m_objectRegisterIndex].toObject(state);
    bool isDestruction = code->m_isDestruction;

    EnumerateObject* enumObj;
    if (isDestruction) {
        enumObj = new EnumerateObjectWithDestruction(state, obj, code->m_isObjectRest);
    } else {
        enumObj = EnumerateObjectWithIteration::create(state, obj);
    }
    registerFile[code->m_dataRegisterIndex] = Value(enumObj);
}

NEVER_INLINE size_t InterpreterSlowPath::checkLastEnumerateKey(ExecutionState& state, CheckLastEnumerateKey* code, uint8_t* codeBuffer, size_t programCounter, Value* registerFile)
{
    publishProgramCounter(state, code);
    EnumerateObject* data = (EnumerateObject*)registerFile[code->m_registerIndex].asPointerValue();
    auto* next = data->prepareNextKey(state);
    if (LIKELY(next == data)) {
        return programCounter + sizeof(CheckLastEnumerateKey);
    }
    registerFile[code->m_registerIndex] = next ? Value(next) : Value();
    delete data;
    if (next) {
        return programCounter + sizeof(CheckLastEnumerateKey);
    }
    return jumpTo(codeBuffer, code->m_exitPosition);
}

NEVER_INLINE void InterpreterSlowPath::markEnumerateKey(ExecutionState& state, MarkEnumerateKey* code, Value* registerFile)
{
    // record a key excluded from the rest element of an object pattern
    EnumerateObjectWithDestruction* data = (EnumerateObjectWithDestruction*)registerFile[code->m_dataRegisterIndex].asPointerValue();
    data->addExcludedKey(registerFile[code->m_keyRegisterIndex]);
}

NEVER_INLINE void InterpreterSlowPath::executionPauseOperation(ExecutionState& state, Value* registerFile, size_t programCounter, uint8_t* codeBuffer)
{
    publishProgramCounter(state, programCounter);
    ExecutionPause* code = (ExecutionPause*)programCounter;
    if (code->m_reason == ExecutionPause::Yield) {
        // http://www.ecma-international.org/ecma-262/6.0/#sec-generator-function-definitions-runtime-semantics-evaluation
        auto yieldIndex = code->m_yieldData.m_yieldIndex;
        Value ret = yieldIndex == REGISTER_LIMIT ? Value() : registerFile[yieldIndex];

        if (code->m_yieldData.m_needsToWrapYieldValueWithIterResultObject) {
            ret = IteratorObject::createIterResultObject(state, ret, false);
        }

        size_t nextProgramCounter = programCounter - (size_t)codeBuffer + sizeof(ExecutionPause) + code->m_yieldData.m_tailDataLength;

        Optional<Value*> dstStore;
        Optional<Value*> dstStateStore;
        if (code->m_yieldData.m_dstIndex != REGISTER_LIMIT) {
            dstStore = &registerFile[code->m_yieldData.m_dstIndex];
        }
        if (code->m_yieldData.m_dstStateIndex != REGISTER_LIMIT) {
            dstStateStore = &registerFile[code->m_yieldData.m_dstStateIndex];
        }
        ExecutionPauser::pause(state, ret, programCounter + sizeof(ExecutionPause), code->m_yieldData.m_tailDataLength, nextProgramCounter,
                               dstStore, dstStateStore, ExecutionPauser::PauseReason::Yield);
    } else if (code->m_reason == ExecutionPause::Await) {
        ExecutionPauser* executionPauser = state.executionPauser();
        const Value& awaitValue = registerFile[code->m_awaitData.m_awaitIndex];
        size_t nextProgramCounter = programCounter - (size_t)codeBuffer + sizeof(ExecutionPause) + code->m_awaitData.m_tailDataLength;
        size_t tailDataPosition = programCounter + sizeof(ExecutionPause);
        size_t tailDataLength = code->m_awaitData.m_tailDataLength;
        Optional<Value*> dstStore;
        Optional<Value*> dstStateStore;
        if (code->m_awaitData.m_dstIndex != REGISTER_LIMIT) {
            dstStore = &registerFile[code->m_awaitData.m_dstIndex];
        }
        if (code->m_awaitData.m_dstStateIndex != REGISTER_LIMIT) {
            dstStateStore = &registerFile[code->m_awaitData.m_dstStateIndex];
        }

        // The GC scans the whole register file while the function is suspended.
        // Drop stale references without touching live operands or loop state.
        if (code->m_firstUnusedOperand < code->m_operandEnd) {
            ASSERT(code->m_operandEnd <= executionPauser->m_byteCodeBlock->m_requiredOperandRegisterNumber);
            ASSERT(code->m_awaitData.m_awaitIndex < code->m_firstUnusedOperand || code->m_awaitData.m_awaitIndex >= code->m_operandEnd);
            std::fill(registerFile + code->m_firstUnusedOperand, registerFile + code->m_operandEnd, Value());
        }
        ScriptAsyncFunctionObject::awaitOperationBeforePause(state, executionPauser, awaitValue, executionPauser->sourceObject());
        ExecutionPauser::pause(state, awaitValue, tailDataPosition, tailDataLength, nextProgramCounter,
                               dstStore, dstStateStore, ExecutionPauser::PauseReason::Await);
    } else if (code->m_reason == ExecutionPause::GeneratorsInitialize) {
        ExecutionPauser* executionPauser = state.executionPauser();
        size_t tailDataPosition = programCounter + sizeof(ExecutionPause);
        size_t nextProgramCounter = programCounter - (size_t)codeBuffer + sizeof(ExecutionPause) + code->m_asyncGeneratorInitializeData.m_tailDataLength;
        ExecutionPauser::pause(state, Value(), tailDataPosition, code->m_asyncGeneratorInitializeData.m_tailDataLength, nextProgramCounter, nullptr, nullptr, ExecutionPauser::PauseReason::GeneratorsInitialize);
    }
}

NEVER_INLINE InterpreterSlowPath::Continuation InterpreterSlowPath::executionResumeOperation(ExecutionState* state, size_t programCounter, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(*state, programCounter);
    ExecutionResume* code = (ExecutionResume*)programCounter;

    bool needsReturn = code->m_needsReturn;
    bool needsThrow = code->m_needsThrow;

    // update old parent
    auto data = code->m_pauser;
    ExecutionState* orgTreePointer = data->m_executionState;
    orgTreePointer->m_inExecutionStopState = false;
    ExecutionState* tmpTreePointer = state;

    size_t pos = programCounter + sizeof(ExecutionResume);
    size_t recursiveStatementCodeStackSize = *((size_t*)pos);
    pos += sizeof(size_t) + sizeof(size_t) * recursiveStatementCodeStackSize;

    for (size_t i = 0; i < recursiveStatementCodeStackSize; i++) {
        pos -= sizeof(size_t);
        size_t codePos = *((size_t*)pos);

#ifndef NDEBUG
        if (orgTreePointer->hasRareData() && orgTreePointer->pauseSource()) {
            // this ExecutuionState must be allocated by generatorResume function;
            ASSERT(tmpTreePointer->lexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->functionObject()->interpretedCodeBlock()->isGenerator());
        }
#endif
        auto tmpTreePointerSave = tmpTreePointer;
        auto orgTreePointerSave = orgTreePointer;
        orgTreePointer = orgTreePointer->parent();
        tmpTreePointer = tmpTreePointer->parent();

        orgTreePointer->m_inExecutionStopState = false;
        tmpTreePointerSave->setParent(orgTreePointerSave->parent());
        tmpTreePointerSave->rareData()->m_programCounterWhenItStoppedByYield = codePos;
    }

    // sync ExecutionState
    state = data->m_executionState;

    // update program counter
    programCounter = data->m_byteCodePosition + (size_t)byteCodeBlock->m_code.data();
    publishProgramCounter(*state, programCounter);

    if (data->m_registerFile == nullptr) { // released generator. return now.
        return Continuation::returnValue(state, Value());
    }

    if (!state->executionPauser()->m_resumeStateStore) {
        if (needsReturn) {
            if (state->rareData()->controlFlowRecordStack() && state->rareData()->controlFlowRecordStack()->size()) {
                state->rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsReturn, data->m_resumeValue, state->rareData()->controlFlowRecordStack()->size()));
            }
            return Continuation::returnValue(state, data->m_resumeValue);
        } else if (needsThrow) {
            state->throwException(data->m_resumeValue);
        }

        return Continuation::resumeAt(state, programCounter);
    } else {
        return Continuation::resumeAt(state, programCounter);
    }
}

NEVER_INLINE void InterpreterSlowPath::metaPropertyOperation(ExecutionState& state, MetaPropertyOperation* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    if (code->m_type == MetaPropertyOperation::NewTarget) {
        auto newTarget = state.getNewTarget();
        if (newTarget) {
            registerFile[code->m_registerIndex] = state.getNewTarget();
        } else {
            registerFile[code->m_registerIndex] = Value();
        }
    } else {
        ASSERT(code->m_type == MetaPropertyOperation::ImportMeta);
        ASSERT(byteCodeBlock->m_codeBlock->script()->isModule());

        registerFile[code->m_registerIndex] = byteCodeBlock->m_codeBlock->script()->importMetaProperty(state);
    }
}

NEVER_INLINE void InterpreterSlowPath::objectDefineOwnPropertyOperation(ExecutionState& state, ObjectDefineOwnPropertyOperation* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
    const Value& property = registerFile[code->m_propertyRegisterIndex];
    const Value& value = registerFile[code->m_loadRegisterIndex];

    Value propertyStringOrSymbol = property.isSymbol() ? property : property.toString(state);

    if (code->m_redefineFunctionOrClassName) {
        ASSERT(value.isFunctionObject());
        Value fnName = createObjectPropertyFunctionName(state, propertyStringOrSymbol, "", 0);
        value.asFunctionObject()->defineOwnProperty(state, state.context()->staticStrings().name, ObjectPropertyDescriptor(fnName));
    }

    willBeObject.asObject()->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, propertyStringOrSymbol), ObjectPropertyDescriptor(value, code->m_presentAttribute));
}

NEVER_INLINE void InterpreterSlowPath::objectDefineOwnPropertyWithNameOperation(ExecutionState& state, ObjectDefineOwnPropertyWithNameOperation* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    Object* object = registerFile[code->m_objectRegisterIndex].asObject();
    const Value& v = registerFile[code->m_loadRegisterIndex];
    const size_t minCacheFillCount = 2;
    if (object->structure() == code->m_inlineCachedStructureBefore) {
        ObjectStructure* previousStructure = object->m_structure;
        size_t previousPropertyCount = previousStructure->propertyCount();
        object->m_structure = code->m_inlineCachedStructureAfter;
        size_t newPropertyIndex = object->m_structure->findProperty(code->m_propertyName).first;
        ASSERT(newPropertyIndex != SIZE_MAX);
        object->addValueForNewProperty(previousStructure, previousPropertyCount, newPropertyIndex, v);
    } else if (code->m_missCount > minCacheFillCount) {
        // cache miss
        object->defineOwnProperty(state, ObjectPropertyName(code->m_propertyName), ObjectPropertyDescriptor(v, code->m_presentAttribute));
    } else {
        code->m_missCount++;
        // should we fill cache?
        if (minCacheFillCount == code->m_missCount) {
            // try to fill cache
            auto oldStructure = object->structure();
            object->defineOwnProperty(state, ObjectPropertyName(code->m_propertyName), ObjectPropertyDescriptor(v, code->m_presentAttribute));
            auto newStructure = object->structure();
            if (object->isInlineCacheable() && oldStructure != newStructure) {
                byteCodeBlock->m_otherLiteralData.push_back(oldStructure);
                byteCodeBlock->m_otherLiteralData.push_back(newStructure);
                code->m_inlineCachedStructureBefore = oldStructure;
                code->m_inlineCachedStructureAfter = newStructure;
                oldStructure->markReferencedByInlineCache();
                newStructure->markReferencedByInlineCache();
            } else {
                // failed to cache
            }
        } else {
            object->defineOwnProperty(state, ObjectPropertyName(code->m_propertyName), ObjectPropertyDescriptor(v, code->m_presentAttribute));
        }
    }
}

NEVER_INLINE void InterpreterSlowPath::arrayDefineOwnPropertyOperation(ExecutionState& state, ArrayDefineOwnPropertyOperation* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    ArrayObject* arr = registerFile[code->m_objectRegisterIndex].asObject()->asArrayObject();
    if (LIKELY(arr->isFastModeArray())) {
        for (size_t i = 0; i < code->m_count; i++) {
            if (LIKELY(code->m_loadRegisterIndexs[i] != REGISTER_LIMIT)) {
                arr->m_fastModeData[i + code->m_baseIndex] = registerFile[code->m_loadRegisterIndexs[i]];
            }
        }
    } else {
        for (size_t i = 0; i < code->m_count; i++) {
            if (LIKELY(code->m_loadRegisterIndexs[i] != REGISTER_LIMIT)) {
                const Value& element = registerFile[code->m_loadRegisterIndexs[i]];
                arr->defineOwnProperty(state, ObjectPropertyName(state, i + code->m_baseIndex), ObjectPropertyDescriptor(element, ObjectPropertyDescriptor::AllPresent));
            }
        }
    }
}

NEVER_INLINE void InterpreterSlowPath::arrayDefineOwnPropertyBySpreadElementOperation(ExecutionState& state, ArrayDefineOwnPropertyBySpreadElementOperation* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    ArrayObject* arr = registerFile[code->m_objectRegisterIndex].asObject()->asArrayObject();

    if (LIKELY(arr->isFastModeArray())) {
        size_t baseIndex = arr->arrayLength(state);
        size_t elementLength = code->m_count;
        for (size_t i = 0; i < code->m_count; i++) {
            if (code->m_loadRegisterIndexs[i] != REGISTER_LIMIT) {
                Value element = registerFile[code->m_loadRegisterIndexs[i]];
                if (element.isObject() && element.asObject()->isSpreadArray()) {
                    elementLength = elementLength + element.asObject()->asArrayObject()->arrayLength(state) - 1;
                }
            }
        }

        size_t newLength = baseIndex + elementLength;
        arr->setArrayLength(state, newLength);

        // Check if the array is still in fast mode after setArrayLength
        // setArrayLength can convert the array to non-fast mode when length exceeds thresholds
        if (UNLIKELY(!arr->isFastModeArray())) {
            // Array was converted to non-fast mode, use slow path
            size_t elementIndex = 0;
            for (size_t i = 0; i < code->m_count; i++) {
                if (LIKELY(code->m_loadRegisterIndexs[i] != REGISTER_LIMIT)) {
                    Value element = registerFile[code->m_loadRegisterIndexs[i]];
                    if (element.isObject() && element.asObject()->isSpreadArray()) {
                        ArrayObject* spreadArray = element.asObject()->asArrayObject();
                        ASSERT(spreadArray->isFastModeArray());
                        Value spreadElement;
                        for (size_t spreadIndex = 0; spreadIndex < spreadArray->arrayLength(state); spreadIndex++) {
                            spreadElement = interpreterValue(spreadArray->m_fastModeData[spreadIndex]);
                            arr->defineOwnProperty(state, ObjectPropertyName(state, baseIndex + elementIndex), ObjectPropertyDescriptor(spreadElement, ObjectPropertyDescriptor::AllPresent));
                            elementIndex++;
                        }
                    } else {
                        arr->defineOwnProperty(state, ObjectPropertyName(state, baseIndex + elementIndex), ObjectPropertyDescriptor(element, ObjectPropertyDescriptor::AllPresent));
                        elementIndex++;
                    }
                } else {
                    elementIndex++;
                }
            }
            return;
        }

        size_t elementIndex = 0;
        for (size_t i = 0; i < code->m_count; i++) {
            if (LIKELY(code->m_loadRegisterIndexs[i] != REGISTER_LIMIT)) {
                Value element = registerFile[code->m_loadRegisterIndexs[i]];
                if (element.isObject() && element.asObject()->isSpreadArray()) {
                    ArrayObject* spreadArray = element.asObject()->asArrayObject();
                    ASSERT(spreadArray->isFastModeArray());
                    for (size_t spreadIndex = 0; spreadIndex < spreadArray->arrayLength(state); spreadIndex++) {
                        arr->m_fastModeData[baseIndex + elementIndex] = spreadArray->m_fastModeData[spreadIndex];
                        elementIndex++;
                    }
                } else {
                    arr->m_fastModeData[baseIndex + elementIndex] = element;
                    elementIndex++;
                }
            } else {
                elementIndex++;
            }
        }

        ASSERT(elementIndex == elementLength);

    } else {
        ByteCodeRegisterIndex objectRegisterIndex = code->m_objectRegisterIndex;
        size_t count = code->m_count;
        ByteCodeRegisterIndex* loadRegisterIndexs = code->m_loadRegisterIndexs;
        ArrayObject* arr = registerFile[objectRegisterIndex].asObject()->asArrayObject();
        ASSERT(!arr->isFastModeArray());

        size_t baseIndex = arr->arrayLength(state);
        size_t elementIndex = 0;

        for (size_t i = 0; i < count; i++) {
            if (LIKELY(loadRegisterIndexs[i] != REGISTER_LIMIT)) {
                Value element = registerFile[loadRegisterIndexs[i]];
                if (element.isObject() && element.asObject()->isSpreadArray()) {
                    ArrayObject* spreadArray = element.asObject()->asArrayObject();
                    Value spreadElement;
                    for (size_t spreadIndex = 0; spreadIndex < spreadArray->arrayLength(state); spreadIndex++) {
                        spreadElement = spreadArray->getOwnProperty(state, ObjectPropertyName(state, spreadIndex)).value(state, spreadArray);
                        arr->defineOwnProperty(state, ObjectPropertyName(state, baseIndex + elementIndex), ObjectPropertyDescriptor(spreadElement, ObjectPropertyDescriptor::AllPresent));
                        elementIndex++;
                    }
                } else {
                    arr->defineOwnProperty(state, ObjectPropertyName(state, baseIndex + elementIndex), ObjectPropertyDescriptor(element, ObjectPropertyDescriptor::AllPresent));
                    elementIndex++;
                }
            } else {
                elementIndex++;
            }
        }
    }
}

NEVER_INLINE void InterpreterSlowPath::createArrayFromIterable(ExecutionState& state, CreateArrayFromIterable* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    const Value& source = registerFile[code->m_argumentIndex];
    Optional<ArrayObject*> fastSource = IteratorObject::tryFastArrayIterationSource(state, source);
    if (LIKELY(fastSource)) {
        registerFile[code->m_registerIndex] = ArrayObject::createDenseCopy(state, fastSource.value());
        return;
    }
    Optional<SetObject*> fastSet = IteratorObject::tryFastSetIterationSource(state, source);
    if (LIKELY(fastSet)) {
        registerFile[code->m_registerIndex] = SetObject::createDenseArrayCopy(state, fastSet.value());
        return;
    }

    // the array being built is not reachable from user code until it is stored,
    // so the values can be collected first and installed in one bulk store
    ValueVector buffer;
    IteratorRecord* iteratorRecord = IteratorObject::getIterator(state, source);
    while (true) {
        auto next = IteratorObject::iteratorStepValue(state, iteratorRecord);
        if (!next.hasValue()) {
            break;
        }
        buffer.pushBack(next.value());
    }
    registerFile[code->m_registerIndex] = new ArrayObject(state, buffer.data(), buffer.size());
}

NEVER_INLINE void InterpreterSlowPath::createSpreadArrayObject(ExecutionState& state, CreateSpreadArrayObject* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    ArrayObject* spreadArray = ArrayObject::createSpreadArray(state);
    ASSERT(spreadArray->isFastModeArray());

    const Value& source = registerFile[code->m_argumentIndex];
    Optional<ArrayObject*> fastSource = IteratorObject::tryFastArrayIterationSource(state, source);
    if (LIKELY(fastSource)) {
        uint32_t len = fastSource.value()->arrayLength(state);
        spreadArray->setArrayLength(state, len, true, false);
        if (LIKELY(spreadArray->isFastModeArray())) {
            for (uint32_t i = 0; i < len; i++) {
                Value v = interpreterValue(fastSource.value()->m_fastModeData[i]);
                // a hole reads as undefined (indexed-prototype protector already checked)
                spreadArray->defineOwnIndexedPropertyWithoutExpanding(state, i, LIKELY(!v.isEmpty()) ? v : Value());
            }
            registerFile[code->m_registerIndex] = spreadArray;
            return;
        }
    }

    IteratorRecord* iteratorRecord = IteratorObject::getIterator(state, source);
    size_t i = 0;
    while (true) {
        auto next = IteratorObject::iteratorStepValue(state, iteratorRecord);
        if (!next.hasValue()) {
            break;
        }
        spreadArray->setIndexedProperty(state, Value(i++), next.value(), spreadArray);
    }
    registerFile[code->m_registerIndex] = spreadArray;
}

NEVER_INLINE void InterpreterSlowPath::updateObjectGetterSetterFunctionName(ExecutionState& state, FunctionObject* fn, Value propertyName, bool isGetter)
{
    Value fnName;
    if (isGetter) {
        fnName = createObjectPropertyFunctionName(state, propertyName, "get ", 4);
    } else {
        fnName = createObjectPropertyFunctionName(state, propertyName, "set ", 4);
    }
    fn->defineOwnProperty(state, state.context()->staticStrings().name, ObjectPropertyDescriptor(fnName));
}

NEVER_INLINE void InterpreterSlowPath::defineObjectGetterSetterOperation(ExecutionState& state, ObjectDefineGetterSetter* code, ByteCodeBlock* byteCodeBlock, Value* registerFile, Object* object)
{
    FunctionObject* fn = registerFile[code->m_objectPropertyValueRegisterIndex].asFunctionObject();
    Value pName = code->m_objectPropertyNameRegisterIndex == REGISTER_LIMIT ? fn->codeBlock()->functionName().string() : registerFile[code->m_objectPropertyNameRegisterIndex];
    updateObjectGetterSetterFunctionName(state, fn, pName, code->m_isGetter);
    JSGetterSetter* gs;
    if (code->m_isGetter) {
        gs = new (alloca(sizeof(JSGetterSetter))) JSGetterSetter(registerFile[code->m_objectPropertyValueRegisterIndex].asFunctionObject(), Value(Value::EmptyValue));
    } else {
        gs = new (alloca(sizeof(JSGetterSetter))) JSGetterSetter(Value(Value::EmptyValue), registerFile[code->m_objectPropertyValueRegisterIndex].asFunctionObject());
    }
    ObjectPropertyDescriptor desc(*gs, code->m_presentAttribute);
    object->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, pName), desc);
}

NEVER_INLINE void InterpreterSlowPath::defineObjectGetterSetter(ExecutionState& state, ObjectDefineGetterSetter* code, ByteCodeBlock* byteCodeBlock, Value* registerFile)
{
    publishProgramCounter(state, code);
    Object* object = registerFile[code->m_objectRegisterIndex].toObject(state);
    const size_t minCacheFillCount = 2;
    if (object->structure() == code->m_inlineCachedStructureBefore) {
        FunctionObject* fn = registerFile[code->m_objectPropertyValueRegisterIndex].asFunctionObject();
        updateObjectGetterSetterFunctionName(state, fn,
                                             code->m_objectPropertyNameRegisterIndex == REGISTER_LIMIT ? fn->codeBlock()->functionName().string() : registerFile[code->m_objectPropertyNameRegisterIndex], code->m_isGetter);
        JSGetterSetter* gs;
        if (code->m_isGetter) {
            gs = new JSGetterSetter(fn, Value(Value::EmptyValue));
        } else {
            gs = new JSGetterSetter(Value(Value::EmptyValue), fn);
        }
        ObjectStructure* previousStructure = object->m_structure;
        size_t previousPropertyCount = previousStructure->propertyCount();
        object->m_structure = code->m_inlineCachedStructureAfter;
        Value propertyName = code->m_objectPropertyNameRegisterIndex == REGISTER_LIMIT ? fn->codeBlock()->functionName().string() : registerFile[code->m_objectPropertyNameRegisterIndex];
        size_t newPropertyIndex = object->m_structure->findProperty(ObjectStructurePropertyName(state, propertyName)).first;
        ASSERT(newPropertyIndex != SIZE_MAX);
        object->addValueForNewProperty(previousStructure, previousPropertyCount, newPropertyIndex, Value(gs));
    } else if (code->m_missCount > minCacheFillCount) {
        // cache miss
        defineObjectGetterSetterOperation(state, code, byteCodeBlock, registerFile, object);
    } else {
        code->m_missCount++;
        // should we fill cache?
        if (minCacheFillCount == code->m_missCount && code->m_isPrecomputed) {
            // try to fill cache
            auto oldStructure = object->structure();
            defineObjectGetterSetterOperation(state, code, byteCodeBlock, registerFile, object);
            auto newStructure = object->structure();
            if (object->isInlineCacheable() && oldStructure != newStructure) {
                byteCodeBlock->m_otherLiteralData.push_back(oldStructure);
                byteCodeBlock->m_otherLiteralData.push_back(newStructure);
                code->m_inlineCachedStructureBefore = oldStructure;
                code->m_inlineCachedStructureAfter = newStructure;
            } else {
                // failed to cache
            }
        } else {
            defineObjectGetterSetterOperation(state, code, byteCodeBlock, registerFile, object);
        }
    }
}

ALWAYS_INLINE Value InterpreterSlowPath::incrementOperation(ExecutionState& state, const Value& value, size_t programCounter)
{
    if (LIKELY(value.isInt32())) {
        int32_t a = value.asInt32();
        int32_t b = 1;
        int32_t c;
        bool result = ArithmeticOperations<int32_t, int32_t, int32_t>::add(a, b, c);
        if (LIKELY(result)) {
            return Value(c);
        } else {
            return Value(Value::EncodeAsDouble, (double)a + (double)b);
        }
    } else {
        return incrementOperationSlowCase(state, value, programCounter);
    }
}

NEVER_INLINE Value InterpreterSlowPath::incrementOperationSlowCase(ExecutionState& state, const Value& value, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    // https://www.ecma-international.org/ecma-262/#sec-postfix-increment-operator
    // https://www.ecma-international.org/ecma-262/#sec-prefix-increment-operator
    auto newVal = value.toNumeric(state);
    if (UNLIKELY(newVal.second)) {
        return Value(newVal.first.asBigInt()->increment(state));
    } else {
        return Value(Value::DoubleToIntConvertibleTestNeeds, newVal.first.asNumber() + 1);
    }
}

ALWAYS_INLINE Value InterpreterSlowPath::decrementOperation(ExecutionState& state, const Value& value, size_t programCounter)
{
    if (LIKELY(value.isInt32())) {
        int32_t a = value.asInt32();
        int32_t b = 1;
        int32_t c;
        bool result = ArithmeticOperations<int32_t, int32_t, int32_t>::sub(a, b, c);
        if (LIKELY(result)) {
            return Value(c);
        } else {
            return Value(Value::EncodeAsDouble, (double)a - (double)b);
        }
    } else {
        return decrementOperationSlowCase(state, value, programCounter);
    }
}

NEVER_INLINE Value InterpreterSlowPath::decrementOperationSlowCase(ExecutionState& state, const Value& value, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    // https://www.ecma-international.org/ecma-262/#sec-postfix-decrement-operator
    // https://www.ecma-international.org/ecma-262/#sec-prefix-decrement-operator
    auto newVal = value.toNumeric(state);
    if (UNLIKELY(newVal.second)) {
        return Value(newVal.first.asBigInt()->decrement(state));
    } else {
        return Value(Value::DoubleToIntConvertibleTestNeeds, newVal.first.asNumber() - 1);
    }
}

NEVER_INLINE size_t InterpreterSlowPath::initializeDisposable(ExecutionState& state, Value* registerFile, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    InitializeDisposable* code = (InitializeDisposable*)programCounter;

    if (registerFile[code->m_dstRegisterIndex].isUndefined()) {
        registerFile[code->m_dstRegisterIndex] = new DisposableResourceRecord;
    }
    DisposableResourceRecord* record = registerFile[code->m_dstRegisterIndex].asPointerValue()->asDisposableResourceRecord();
    record->m_records.pushBack(createDisposableResource(state, registerFile[code->m_srcRegisterIndex], code->m_isAsyncDisposable, NullOption));
    return programCounter + sizeof(InitializeDisposable);
}

// A class definition is always strict mode code. This rarely-used opcode forces
// the running execution state into strict mode while a class's heritage expression
// and computed property names are evaluated, then restores the previous strict flag.
// Kept out-of-line (and away from the hot opcodes) on purpose to keep it out of the
// interpreter's hot path.
NEVER_INLINE size_t InterpreterSlowPath::setExecutionStateInStrictModeOperation(ExecutionState& state, Value* registerFile, size_t programCounter)
{
    SetExecutionStateInStrictMode* code = (SetExecutionStateInStrictMode*)programCounter;
    if (code->m_enter) {
        registerFile[code->m_savedStrictRegisterIndex] = Value(state.inStrictMode());
        state.setInStrictMode(true);
    } else {
        state.setInStrictMode(registerFile[code->m_savedStrictRegisterIndex].asBoolean());
    }
    return programCounter + sizeof(SetExecutionStateInStrictMode);
}

static void finalizeDisposableAwaitOperation(ExecutionState& state, ByteCodeBlock* byteCodeBlock, DisposableResourceRecord* data,
                                             const Value& awaitValue, size_t programCounter, FinalizeDisposable* code, size_t nextStage)
{
    data->m_awaitResumeStage = nextStage;
    ExecutionPauser* executionPauser = state.executionPauser();
    size_t tailDataPosition = programCounter + sizeof(FinalizeDisposable);
    size_t tailDataLength = code->m_tailDataLength;
    size_t nextProgramCounter = programCounter - (size_t)byteCodeBlock->m_code.data();

    ScriptAsyncFunctionObject::awaitOperationBeforePause(state, executionPauser, awaitValue, executionPauser->sourceObject());
    ExecutionPauser::pause(state, awaitValue, tailDataPosition, tailDataLength, nextProgramCounter,
                           &data->m_awaitResumeValueSlot, &data->m_awaitResumeStateSlot, ExecutionPauser::PauseReason::Await);
}

NEVER_INLINE Optional<size_t> InterpreterSlowPath::finalizeDisposable(ExecutionState& state, Value* registerFile, size_t programCounter, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, programCounter);
    FinalizeDisposable* code = (FinalizeDisposable*)programCounter;
    const Value& dataRegisterValue = registerFile[code->m_dataRegisterIndex];
    // The data register can, in principle, hold something other than a DisposableResourceRecord
    // if bytecode generation ever lets an unrelated value alias this register (register reuse
    // bug, see issue #1617). Guard the cast so such a value is treated as "nothing to dispose"
    // instead of being blindly reinterpreted as a DisposableResourceRecord.
    if (!dataRegisterValue.isUndefined() && dataRegisterValue.isPointerValue() && dataRegisterValue.asPointerValue()->isDisposableResourceRecord()) {
        DisposableResourceRecord* data = dataRegisterValue.asPointerValue()->asDisposableResourceRecord();
        Value result;
        bool resultIsError = false;
        // Let needsAwait be false.
        // Let hasAwaited be false.
        // For each element resource of disposeCapability.[[DisposableResourceStack]], in reverse list order, do
        while (data->m_records.size()) {
            DisposableResourceRecord::Record record = data->m_records.back();
            data->m_records.pop_back();
            // Let value be resource.[[ResourceValue]].
            Value value = record.m_resourceValue;
            // Let hint be resource.[[Hint]].
            // Let method be resource.[[DisposeMethod]].
            Value method = record.m_disposbleMethod;

            if (data->m_awaitResumeStage == 1) {
                data->m_awaitResumeStage = 0;
                goto FinalizeDisposableAwaitResumeStage1;
            } else if (data->m_awaitResumeStage == 2) {
                data->m_awaitResumeStage = 0;
                goto FinalizeDisposableAwaitResumeStage2;
            } else if (data->m_awaitResumeStage == 3) {
                data->m_awaitResumeStage = 0;
                goto FinalizeDisposableAwaitResumeStage3;
            }


            // If hint is sync-dispose and needsAwait is true and hasAwaited is false, then
            if (!record.m_isAsyncDisposableResource && data->m_needsAwait) {
                // Perform ! Await(undefined).
                data->m_records.pushBack(record);
                finalizeDisposableAwaitOperation(state, byteCodeBlock, data, Value(), programCounter, code, 1);
                return NullOption;
            FinalizeDisposableAwaitResumeStage1:
                // Set needsAwait to false.
                data->m_needsAwait = false;
            }
            // If method is not undefined, thenS
            if (!method.isUndefined()) {
                // Let result be Completion(Call(method, value)).
                try {
                    resultIsError = false;
                    result = Object::call(state, method, value, 0, nullptr);
                } catch (const Value& error) {
                    result = error;
                    resultIsError = true;
                }

                // If result is a normal completion and hint is async-dispose, then
                if (!resultIsError && record.m_isAsyncDisposableResource) {
                    // Set result to Completion(Await(result.[[Value]])).
                    data->m_records.pushBack(record);
                    finalizeDisposableAwaitOperation(state, byteCodeBlock, data, result, programCounter, code, 2);
                    return NullOption;
                    // Set hasAwaited to true.
                FinalizeDisposableAwaitResumeStage2:
                    result = data->m_awaitResumeValueSlot;
                    resultIsError = data->m_awaitResumeStateSlot == Value(ExecutionPauser::ResumeState::Throw);
                    data->m_hasAwaited = true;
                }

                // If result is a throw completion, then
                if (resultIsError) {
                    // If completion is a throw completion, then
                    ASSERT(state.hasRareData());
                    if (state.rareData()->controlFlowRecordStack()->back()
                        && state.rareData()->controlFlowRecordStack()->back()->reason() == ControlFlowRecord::NeedsThrow) {
                        // Set result to result.[[Value]].
                        // Let suppressed be completion.[[Value]].
                        // Let error be a newly created SuppressedError object.
                        // Perform CreateNonEnumerableDataPropertyOrThrow(error, "error", result).
                        // Perform CreateNonEnumerableDataPropertyOrThrow(error, "suppressed", suppressed).
                        auto supressedError = new SuppressedErrorObject(state, state.context()->globalObject()->suppressedErrorPrototype(),
                                                                        new ASCIIStringFromExternalMemory("An error was suppressed during disposal"),
                                                                        true, true, result, state.rareData()->controlFlowRecordStack()->back()->value());
                        // Set completion to ThrowCompletion(error).
                        state.rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsThrow, supressedError));
                    } else {
                        // Else,
                        // Set completion to result.
                        state.rareData()->controlFlowRecordStack()->setBack(ControlFlowRecord(ControlFlowRecord::NeedsThrow, result));
                    }
                }
            } else if (record.m_isAsyncDisposableResource) {
                // Else,
                // NOTE below assert could be wrong since method can be null
                // so I added condition to this statement "record.m_isAsyncDisposableResource"
                // Assert: hint is async-dispose.
                ASSERT(record.m_isAsyncDisposableResource);
                // Set needsAwait to true.
                data->m_needsAwait = true;
                // NOTE: This can only indicate a case where either null or undefined was the initialized value of an await using declaration.
            }
        }
        // If needsAwait is true and hasAwaited is false, then
        if (data->m_needsAwait && !data->m_hasAwaited) {
            data->m_needsAwait = false;
            // Perform ! Await(undefined).
            finalizeDisposableAwaitOperation(state, byteCodeBlock, data, Value(), programCounter, code, 3);
            return NullOption;
        }
    }
// NOTE: After disposeCapability has been disposed, it will never be used again. The contents of disposeCapability.[[DisposableResourceStack]] can be discarded in implementations, such as by garbage collection, at this point.
// Set disposeCapability.[[DisposableResourceStack]] to a new empty List.
// Return ? completion.
FinalizeDisposableAwaitResumeStage3:
    return programCounter + sizeof(FinalizeDisposable) + code->m_tailDataLength;
}

NEVER_INLINE void InterpreterSlowPath::unaryTypeof(ExecutionState& state, UnaryTypeof* code, Value* registerFile, ByteCodeBlock* byteCodeBlock)
{
    publishProgramCounter(state, code);
    Value val;
    if (code->m_id.string()->length()) {
        val = loadByName(state, state.lexicalEnvironment(), code->m_id, byteCodeBlock, reinterpret_cast<size_t>(code), false);
    } else {
        val = registerFile[code->m_srcIndex];
    }
    registerFile[code->m_dstIndex] = typeofValue(state, val);
}

String* InterpreterSlowPath::typeofValue(ExecutionState& state, const Value& val)
{
    if (val.isUndefined()) {
        return state.context()->staticStrings().undefined.string();
    } else if (val.isNull()) {
        return state.context()->staticStrings().object.string();
    } else if (val.isBoolean()) {
        return state.context()->staticStrings().boolean.string();
    } else if (val.isNumber()) {
        return state.context()->staticStrings().number.string();
    } else if (val.isString()) {
        return state.context()->staticStrings().string.string();
    } else {
        ASSERT(val.isPointerValue());
        PointerValue* p = val.asPointerValue();
        if (p->isSymbol()) {
            return state.context()->staticStrings().symbol.string();
        } else if (p->isBigInt()) {
            return state.context()->staticStrings().bigint.string();
        } else {
            ASSERT(p->isObject());
            Object* object = p->asObject();
            if (UNLIKELY(object->isHTMLDDA())) {
                return state.context()->staticStrings().undefined.string();
            } else if (object->isCallable()) {
                return state.context()->staticStrings().function.string();
            } else {
                return state.context()->staticStrings().object.string();
            }
        }
    }
}

NEVER_INLINE void InterpreterSlowPath::iteratorBindValueSlowCase(ExecutionState& state, IteratorBindValue* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    Value value;
    IteratorRecord* iteratorRecord = registerFile[code->m_iteratorRecordRegisterIndex].asPointerValue()->asIteratorRecord();

    if (!iteratorRecord->m_done) {
        try {
            auto stepped = IteratorObject::iteratorStepValue(state, iteratorRecord);
            if (!stepped.hasValue()) {
                iteratorRecord->m_done = true;
            } else {
                value = stepped.value();
            }
        } catch (const Value& e) {
            Value exceptionValue = e;
            iteratorRecord->m_done = true;
            state.throwException(exceptionValue);
        }
    }

    registerFile[code->m_dstRegisterIndex] = value;
}

NEVER_INLINE size_t InterpreterSlowPath::iteratorOperation(ExecutionState& state, size_t programCounter, Value* registerFile, uint8_t* codeBuffer)
{
    publishProgramCounter(state, programCounter);
    IteratorOperation* code = (IteratorOperation*)programCounter;
    if (code->m_operation == IteratorOperation::Operation::GetIterator) {
        const Value& obj = registerFile[code->m_getIteratorData.m_srcObjectRegisterIndex];
        registerFile[code->m_getIteratorData.m_dstIteratorRecordIndex] = IteratorObject::getIterator(state, obj, code->m_getIteratorData.m_isSyncIterator);
        if (code->m_getIteratorData.m_dstIteratorObjectIndex != REGISTER_LIMIT) {
            registerFile[code->m_getIteratorData.m_dstIteratorObjectIndex] = registerFile[code->m_getIteratorData.m_dstIteratorRecordIndex].asPointerValue()->asIteratorRecord()->iterator(state);
        }
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else if (code->m_operation == IteratorOperation::Operation::IteratorClose) {
        if (code->m_iteratorCloseData.m_execeptionRegisterIndexIfExists != REGISTER_LIMIT) {
            IteratorRecord* iteratorRecord = registerFile[code->m_iteratorCloseData.m_iterRegisterIndex].asPointerValue()->asIteratorRecord();
            IteratorObject::iteratorClose(state, iteratorRecord, registerFile[code->m_iteratorCloseData.m_execeptionRegisterIndexIfExists], true);
        } else {
            auto controlFlowRecordStack = state.rareData()->controlFlowRecordStack();
            bool exceptionWasThrown = controlFlowRecordStack && controlFlowRecordStack->size()
                && controlFlowRecordStack->back() && controlFlowRecordStack->back()->reason() == ControlFlowRecord::NeedsThrow;
            IteratorRecord* iteratorRecord = registerFile[code->m_iteratorCloseData.m_iterRegisterIndex].asPointerValue()->asIteratorRecord();
            if (LIKELY(IteratorObject::directArrayIterationClosesWithoutReturn(state, iteratorRecord))) {
                ADD_PROGRAM_COUNTER(IteratorOperation);
                return programCounter;
            }
            Object* iterator = iteratorRecord->iterator(state);
            Value returnFunction;
            Value innerResult;
            bool innerResultHasException = false;
            try {
                returnFunction = iterator->get(state, ObjectPropertyName(state.context()->staticStrings().stringReturn)).value(state, iterator);
            } catch (const Value& e) {
                innerResult = e;
                innerResultHasException = true;
            }

            if (!innerResultHasException && returnFunction.isUndefinedOrNull()) {
                ADD_PROGRAM_COUNTER(IteratorOperation);
                return programCounter;
            }

            if (!innerResultHasException) {
                try {
                    innerResult = Object::call(state, returnFunction, iterator, 0, nullptr);
                } catch (const Value& e) {
                    innerResult = e;
                    innerResultHasException = true;
                }
            }

            if (exceptionWasThrown) {
                ADD_PROGRAM_COUNTER(IteratorOperation);
                return programCounter;
            }

            if (innerResultHasException) {
                state.throwException(innerResult);
            }

            if (!innerResult.isObject()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator close result is not an object");
            }
        }
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else if (code->m_operation == IteratorOperation::Operation::IteratorBind) {
        auto strings = &state.context()->staticStrings();

        Value value;
        IteratorRecord* iteratorRecord = registerFile[code->m_iteratorBindData.m_iterRegisterIndex].asPointerValue()->asIteratorRecord();

        if (!iteratorRecord->m_done) {
            try {
                auto stepped = IteratorObject::iteratorStepValue(state, iteratorRecord);
                if (!stepped.hasValue()) {
                    iteratorRecord->m_done = true;
                } else {
                    value = stepped.value();
                }
            } catch (const Value& e) {
                Value exceptionValue = e;
                iteratorRecord->m_done = true;
                state.throwException(exceptionValue);
            }
        }

        registerFile[code->m_iteratorBindData.m_registerIndex] = value;
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else if (code->m_operation == IteratorOperation::Operation::IteratorTestDone) {
        if (code->m_iteratorTestDoneData.m_isIteratorRecord) {
            registerFile[code->m_iteratorTestDoneData.m_dstRegisterIndex] = Value(
                registerFile[code->m_iteratorTestDoneData.m_iteratorRecordOrObjectRegisterIndex].asPointerValue()->asIteratorRecord()->m_done);
        } else {
            registerFile[code->m_iteratorTestDoneData.m_dstRegisterIndex] = Value(
                registerFile[code->m_iteratorTestDoneData.m_iteratorRecordOrObjectRegisterIndex].asObject()->get(state, state.context()->staticStrings().done).value(state, registerFile[code->m_iteratorTestDoneData.m_iteratorRecordOrObjectRegisterIndex]).toBoolean());
        }
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else if (code->m_operation == IteratorOperation::Operation::IteratorNext) {
        auto record = registerFile[code->m_iteratorNextData.m_iteratorRecordRegisterIndex].asPointerValue()->asIteratorRecord();
        if (code->m_iteratorNextData.m_valueRegisterIndex == REGISTER_LIMIT) {
            if (LIKELY(record->m_isFastBuiltinIterator)) {
                // the builtin next takes no argument; stepping via advance()
                // skips the call frame while producing the same result object
                auto res = record->fastAdvance(state);
                registerFile[code->m_iteratorNextData.m_returnRegisterIndex] = IteratorObject::createIterResultObject(state, res.first, res.second);
            } else {
                registerFile[code->m_iteratorNextData.m_returnRegisterIndex] = Object::call(state, record->nextMethod(), record->iterator(state), 0, nullptr);
            }
        } else {
            registerFile[code->m_iteratorNextData.m_returnRegisterIndex] = Object::call(state, record->nextMethod(), record->iterator(state), 1, &registerFile[code->m_iteratorNextData.m_valueRegisterIndex]);
        }
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else if (code->m_operation == IteratorOperation::Operation::IteratorTestResultIsObject) {
        if (!registerFile[code->m_iteratorTestResultIsObjectData.m_valueRegisterIndex].isObject()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "IteratorResult is not an object");
        }
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else if (code->m_operation == IteratorOperation::Operation::IteratorValue) {
        registerFile[code->m_iteratorValueData.m_dstRegisterIndex] = IteratorObject::iteratorValue(state, registerFile[code->m_iteratorValueData.m_srcRegisterIndex].asObject());
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else if (code->m_operation == IteratorOperation::Operation::IteratorCheckOngoingExceptionOnAsyncIteratorClose) {
        auto record = state.rareData()->controlFlowRecordStack()->back();
        if (record && record->reason() == ControlFlowRecord::NeedsThrow) {
            state.context()->throwException(state, record->value());
        }
        ADD_PROGRAM_COUNTER(IteratorOperation);
    } else {
        ASSERT_NOT_REACHED();
    }
    return programCounter;
}

NEVER_INLINE void InterpreterSlowPath::getMethodOperation(ExecutionState& state, size_t programCounter, Value* registerFile)
{
    publishProgramCounter(state, programCounter);
    GetMethod* code = (GetMethod*)programCounter;
    registerFile[code->m_resultRegisterIndex] = Object::getMethod(state, registerFile[code->m_objectRegisterIndex], code->m_propertyName);
}

NEVER_INLINE Object* InterpreterSlowPath::restBindOperation(ExecutionState& state, IteratorRecord* iteratorRecord, size_t programCounter)
{
    publishProgramCounter(state, programCounter);

    auto* result = new ArrayObject(state);
    Optional<Object*> nextResult;
    Value value;
    size_t index = 0;

    while (true) {
        if (!iteratorRecord->m_done) {
            try {
                nextResult = IteratorObject::iteratorStep(state, iteratorRecord);
            } catch (const Value& e) {
                Value exceptionValue = e;
                iteratorRecord->m_done = true;
                state.throwException(exceptionValue);
            }

            if (!nextResult.hasValue()) {
                iteratorRecord->m_done = true;
            }
        }

        if (iteratorRecord->m_done) {
            break;
        }

        try {
            value = IteratorObject::iteratorValue(state, nextResult.value());
        } catch (const Value& e) {
            Value exceptionValue = e;
            iteratorRecord->m_done = true;
            state.throwException(exceptionValue);
        }

        result->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, index++), ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
    }

    return result;
}

NEVER_INLINE size_t InterpreterSlowPath::taggedTemplateOperation(ExecutionState& state, size_t programCounter, Value* registerFile, uint8_t* codeBuffer, ByteCodeBlock* byteCodeBlock)
{
    TaggedTemplateOperation* code = (TaggedTemplateOperation*)programCounter;
    InterpretedCodeBlock* cb = byteCodeBlock->m_codeBlock;
    auto& cache = cb->taggedTemplateLiteralCache();

    if (code->m_operaton == TaggedTemplateOperation::TestCacheOperation) {
        if (cache.size() > code->m_testCacheOperationData.m_cacheIndex && cache[code->m_testCacheOperationData.m_cacheIndex]) {
            registerFile[code->m_testCacheOperationData.m_registerIndex] = cache[code->m_testCacheOperationData.m_cacheIndex].value();
            return code->m_testCacheOperationData.m_jumpPosition;
        }
        return programCounter + sizeof(TaggedTemplateOperation);
    } else {
        ASSERT(code->m_operaton == TaggedTemplateOperation::FillCacheOperation);
        if (cache.size() <= code->m_fillCacheOperationData.m_cacheIndex) {
            cache.resize(code->m_fillCacheOperationData.m_cacheIndex + 1);
        }
        auto* site = registerFile[code->m_fillCacheOperationData.m_registerIndex].asPointerValue()->asArrayObject();
#if defined(ESCARGOT_V8_COMPAT)
        site->ensureRareData()->m_isTemplateLiteral = true;
#endif
        cache[code->m_fillCacheOperationData.m_cacheIndex] = site;
        return programCounter + sizeof(TaggedTemplateOperation);
    }
}

NEVER_INLINE void InterpreterSlowPath::getObjectOpcodeSlowCase(ExecutionState& state, GetObject* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
    const Value& property = registerFile[code->m_propertyRegisterIndex];
    // Key conversion can run JavaScript, so do it before reusing a primitive wrapper.
    Value key = UNLIKELY(property.isObject() && !willBeObject.isUndefinedOrNull()) ? property.toPropertyKey(state) : property;
    Object* obj;
    if (LIKELY(willBeObject.isObject())) {
        obj = willBeObject.asObject();
    } else {
        obj = fastToObject(state, willBeObject, reinterpret_cast<size_t>(code));
    }
    registerFile[code->m_storeRegisterIndex] = obj->getIndexedPropertyValue(state, key, willBeObject);
}

NEVER_INLINE void InterpreterSlowPath::setObjectOpcodeSlowCase(ExecutionState& state, SetObjectOperation* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    const Value& willBeObject = registerFile[code->m_objectRegisterIndex];
    const Value& property = registerFile[code->m_propertyRegisterIndex];
    Object* obj = willBeObject.toObject(state);
    if (willBeObject.isPrimitive()) {
        obj->preventExtensions(state);
    } else if (!property.isString() && !property.isSymbol()) {
        // String and symbol keys can both reuse structure transitions.
        obj->markThisObjectDontNeedStructureTransitionTable();
    }
    Value key = UNLIKELY(property.isObject()) ? property.toPropertyKey(state) : property;
    bool result = obj->setIndexedProperty(state, key, registerFile[code->m_loadRegisterIndex], willBeObject);

    if (UNLIKELY(!result) && state.inStrictMode()) {
        ObjectPropertyName name(state, key);
        bool isGetterOnlyAccessor = Object::isGetterOnlyAccessorProperty(state, obj, name);
        Object::throwCannotWriteError(state, obj, name.toObjectStructurePropertyName(state), isGetterOnlyAccessor);
    }
}

NEVER_INLINE FunctionEnvironmentRecord* InterpreterSlowPath::findNearestFunctionEnvironmentRecord(ExecutionState& state, ExecutionState*& es)
{
    es = &state;
    while (es) {
        EnvironmentRecord* record = es->lexicalEnvironment()->record();
        if (record->isDeclarativeEnvironmentRecord() && record->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord() && !record->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->functionObject()->isScriptArrowFunctionObject()) {
            return record->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord();
        }
        es = es->parent();
    }
    return nullptr;
}

NEVER_INLINE void InterpreterSlowPath::ensureArgumentsObjectOperation(ExecutionState& state, ByteCodeBlock* byteCodeBlock, Value* registerFile, size_t programCounter)
{
    publishProgramCounter(state, programCounter);
    ExecutionState* es;
    FunctionEnvironmentRecord* funcRecord = findNearestFunctionEnvironmentRecord(state, es);

    ASSERT(!!funcRecord);
    ScriptFunctionObject* funcObject = funcRecord->functionObject()->asScriptFunctionObject();
    bool isMapped = interpreterCodeBlock(funcObject)->shouldHaveMappedArguments();
    funcObject->generateArgumentsObject(state, es->argc(), es->argv(), funcRecord, registerFile + byteCodeBlock->m_requiredOperandRegisterNumber, isMapped);
}

NEVER_INLINE void InterpreterSlowPath::loadArgumentsElementOperation(ExecutionState& state, ByteCodeBlock* byteCodeBlock, LoadArgumentsElement* code, Value* registerFile)
{
    publishProgramCounter(state, code);
    ExecutionState* es;
    FunctionEnvironmentRecord* funcRecord = findNearestFunctionEnvironmentRecord(state, es);
    ASSERT(!!funcRecord);

    auto argumentsObjectOpt = funcRecord->argumentsObject();

    if (code->isLengthQuery()) {
        // If ArgumentsObject has already been created, read length from it
        // (the user may have overwritten arguments.length)
        if (argumentsObjectOpt) {
            ArgumentsObject* argsObj = argumentsObjectOpt.value();
            registerFile[code->m_dstRegisterIndex] = argsObj->get(state, ObjectPropertyName(state.context()->staticStrings().length)).value(state, argsObj);
        } else {
            // ArgumentsObject has not been created yet; return argc directly
            registerFile[code->m_dstRegisterIndex] = Value((int)es->argc());
        }
        return;
    }

    const Value& indexValue = registerFile[code->m_indexRegisterIndex];

    // Fast path: before the ArgumentsObject exists, arguments[index] for
    // parameterCount <= index < argc can never alias a (possibly reassigned) named
    // parameter via mapped arguments, and is guaranteed to be an own data property
    // with no prototype-chain lookup needed -- see the comment on LoadArgumentsElement.
    if (!argumentsObjectOpt && indexValue.isUInt32()) {
        uint32_t index = indexValue.asUInt32();
        if (index >= byteCodeBlock->m_codeBlock->parameterCount() && index < es->argc()) {
            registerFile[code->m_dstRegisterIndex] = es->argv()[index];
            return;
        }
    }

    // Slow path: every other case (already materialized, mapped-argument range,
    // out of range, non-integer key, deleted/redefined index) falls back to
    // materializing (if needed) and doing a real indexed get, so it stays fully
    // spec-correct.
    ensureArgumentsObjectOperation(state, byteCodeBlock, registerFile, reinterpret_cast<size_t>(code));
    ArgumentsObject* argsObj = funcRecord->argumentsObject().value();
    registerFile[code->m_dstRegisterIndex] = argsObj->get(state, ObjectPropertyName(state, indexValue)).value(state, argsObj);
}

NEVER_INLINE int InterpreterSlowPath::evaluateImportWithOperation(ExecutionState& state, const Value& options)
{
    Platform::ModuleType moduleType = Platform::ModuleES;
    // Let attributes be a new empty List.
    // If options is not undefined, then
    if (!options.isUndefined()) {
        // If options is not an Object, then
        if (!options.isObject()) {
            // i. Perform ! Call(promiseCapability.[[Reject]], undefined, « a newly created TypeError object »).
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "import options is not Object");
        }
        // b. Let attributesObj be Completion(Get(options, "with")).
        // c. IfAbruptRejectPromise(attributesObj, promiseCapability).
        Value attributesObj = options.asObject()->get(state, ObjectPropertyName(state.context()->staticStrings().with)).value(state, options.asObject());

        // d. If attributesObj is not undefined, then
        if (!attributesObj.isUndefined()) {
            // i. If attributesObj is not an Object, then
            if (!attributesObj.isObject()) {
                // 1. Perform ! Call(promiseCapability.[[Reject]], undefined, « a newly created TypeError object »).
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "import options.with is not Object");
            }
            // ii. Let entries be Completion(EnumerableOwnProperties(attributesObj, key+value)).
            ValueVectorWithInlineStorage entries = Object::enumerableOwnProperties(state, attributesObj.asObject(), EnumerableOwnPropertiesType::KeyAndValue);

            //  iv. For each element entry of entries, do
            for (const auto& entry : entries) {
                //  1. Let key be ! Get(entry, "0").
                Value key = entry.asObject()->get(state, ObjectPropertyName(state, uint32_t(0))).value(state, entry);
                //  2. Let value be ! Get(entry, "1").
                Value value = entry.asObject()->get(state, ObjectPropertyName(state, uint32_t(1))).value(state, entry);
                //  3. If key is a String, then
                if (key.isString()) {
                    //  a. If value is not a String, then
                    if (!value.isString()) {
                        //  i. Perform ! Call(promiseCapability.[[Reject]], undefined, « a newly created TypeError object »).
                        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "key and value of import options.with are not String");
                    }
                    //  b. Append the ImportAttribute Record { [[Key]]: key, [[Value]]: value } to attributes.
                    if (!key.asString()->equals("type")) {
                        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Unsupported import attribute");
                    }
                    if (value.asString()->equals("json")) {
                        moduleType = Platform::ModuleJSON;
                    } else if (value.asString()->equals("text")) {
                        moduleType = Platform::ModuleText;
                    } else {
                        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Unsupported import type");
                    }
                }
            }
        }
    }
    return moduleType;
}

#if defined(ENABLE_TCO)
NEVER_INLINE Value InterpreterSlowPath::tailRecursionSlowCase(ExecutionState& state, TailRecursion* code, ByteCodeBlock* byteCodeBlock, const Value& callee, Value* registerFile)
{
    publishProgramCounter(state, code);
    // fail to tail recursion
    // fix the caller's call site to TailCall
    code->changeOpcode(Opcode::TailCallOpcode);
    byteCodeBlock->codeBlock()->disableTailRecursion();

    // if the callee Object is not callable, Object::call function throws builtin error
    // https://www.ecma-international.org/ecma-262/6.0/#sec-call
    // If IsCallable(F) is false, throw a TypeError exception.
    if (UNLIKELY(!callee.isObject())) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
    }

    const Value& receiver = (code->m_receiverIndex == REGISTER_LIMIT) ? Value() : registerFile[code->m_receiverIndex];
    return callee.asObject()->call(state, receiver, code->m_argumentCount, &registerFile[code->m_argumentsStartIndex]);
}

NEVER_INLINE InterpreterSlowPath::TailCallPreparation InterpreterSlowPath::prepareTailCallOptimization(ExecutionState* state, TailCall* code, ScriptFunctionObject* callee, ByteCodeBlock* callerByteBlock, size_t programCounter, const Value* registerFile)
{
    ASSERT(!callee->isScriptArrowFunctionObject() && !!callerByteBlock);
    publishProgramCounter(*state, programCounter);
    ASSERT(ThreadLocal::tcoBuffer());
    ASSERT(code->m_argumentCount <= TCO_ARGUMENT_COUNT_LIMIT);

    InterpretedCodeBlock* calleeBlock = interpreterCodeBlock(callee);
    auto byteCode = interpreterByteCodeBlock(calleeBlock);
    if (!byteCode) {
        // if callee doesn't have ByteCode yet, generate it
        callee->generateByteCodeBlock(*state);
        byteCode = interpreterByteCodeBlock(calleeBlock);
    }
    ASSERT(byteCode);
    ByteCodeBlock* calleeByteBlock = byteCode.value();
    if (!calleeByteBlock->needsExtendedExecutionState() && (callerByteBlock->m_requiredTotalRegisterNumber >= calleeByteBlock->m_requiredTotalRegisterNumber)) {
        // Note) any element of registerFile should not be modified in this function

        const Value& receiver = (code->m_receiverIndex == REGISTER_LIMIT) ? Value() : registerFile[code->m_receiverIndex];
        Context* context = calleeBlock->context();
        bool isStrict = calleeBlock->isStrict();
        bool isTailRecursion = (calleeByteBlock == callerByteBlock) && (!callerByteBlock->codeBlock()->isTailRecursionDisabled());

#if defined(ENABLE_TCO_DEBUG)
        // allocate a new ExecutionState for debugging purpose
        ExecutionState* newState = createExecutionStateForTailCall(state, callee, callerByteBlock);

        // the caller's frame stays in the chain for debugging; its program counter is already published
        state = newState;

        if (isTailRecursion) {
            // convert to fast tail recursion
            code->changeOpcode(Opcode::TailRecursionOpcode);
        }
#else
        // tail recursion reuses environment structures
        if (isTailRecursion) {
            // convert to fast tail recursion
            code->changeOpcode(Opcode::TailRecursionOpcode);
        } else {
            FunctionEnvironmentRecord* record = nullptr;
            LexicalEnvironment* lexEnv = nullptr;
            if (!calleeBlock->canAllocateEnvironmentOnStack()) {
                // cannot reuse environment structures
                // should create new environments
                ASSERT(!callee->isScriptSimpleFunctionObject());
                record = FunctionObjectProcessCallGenerator::createFunctionEnvironmentRecord<ScriptFunctionObject, false, false>(*state, callee, calleeBlock);
                lexEnv = new LexicalEnvironment(record, InterpreterSlowPath::outerEnvironment(callee).unwrap());
            } else if (callerByteBlock->codeBlock()->canAllocateEnvironmentOnStack()) {
                // reuse caller's environment structures
                ASSERT(state->lexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->isFunctionEnvironmentRecordOnStack());
                record = new (state->lexicalEnvironment()->record()) FunctionEnvironmentRecordOnStack<false, false>(callee);
                lexEnv = new (state->lexicalEnvironment()) LexicalEnvironment(record, InterpreterSlowPath::outerEnvironment(callee).unwrap()
#ifndef NDEBUG
                                                                                          ,
                                                                              false
#endif
                );
            }
            // other case, environment structures need to be newly allocated on the stack using alloca method
            // this will be handled right after this slow path

            ExecutionState* newState = new (state) ExecutionState(context, state->parent(), lexEnv, 0, nullptr, isStrict);
            ASSERT(state == newState);
        }
#endif

        if (!state->inTCO()) {
            // At the start of tail call, we need to set a buffer for arguments
            // because tail call reuses this buffer
            state->initTCOWithBuffer(ThreadLocal::tcoBuffer());
        }
        state->m_argc = code->m_argumentCount;

        // rewrite arguments info on ExecutionState
        for (size_t i = 0; i < code->m_argumentCount; i++) {
            state->m_argv[i] = registerFile[code->m_argumentsStartIndex + i];
        }

        // get this value
        Value thisValue;
        if (code->m_receiverIndex == REGISTER_LIMIT) {
            thisValue = isStrict ? Value() : context->globalObjectProxy();
        } else {
            thisValue = isStrict ? receiver : (receiver.isUndefinedOrNull() ? context->globalObjectProxy() : receiver.toObject(*state));
        }

        // interpret() carries on at the first bytecode of the callee
        return TailCallPreparation{ state, calleeByteBlock, thisValue };
    }

    // empty value represents invalid tail call
    return TailCallPreparation{ state, callerByteBlock, Value(Value::EmptyValue) };
}

NEVER_INLINE Value InterpreterSlowPath::tailCallSlowCase(ExecutionState& state, TailCall* code, const Value& callee, Value* registerFile)
{
    publishProgramCounter(state, code);
    // fail to tail Call
    // convert to CallReturn
    code->changeOpcode(Opcode::CallReturnOpcode);

    // if the callee Object is not callable, Object::call function throws builtin error
    // https://www.ecma-international.org/ecma-262/6.0/#sec-call
    // If IsCallable(F) is false, throw a TypeError exception.
    if (UNLIKELY(!callee.isObject())) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
    }

    const Value& receiver = (code->m_receiverIndex == REGISTER_LIMIT) ? Value() : registerFile[code->m_receiverIndex];
    return callee.asObject()->call(state, receiver, code->m_argumentCount, &registerFile[code->m_argumentsStartIndex]);
}

#if defined(ENABLE_TCO_DEBUG)
ExecutionState* InterpreterSlowPath::createExecutionStateForTailCall(ExecutionState* state, ScriptFunctionObject* callee, ByteCodeBlock* callerByteBlock)
{
    ASSERT(!callee->isScriptArrowFunctionObject());

    InterpretedCodeBlock* calleeBlock = interpreterCodeBlock(callee);
    FunctionEnvironmentRecord* record = nullptr;
    LexicalEnvironment* lexEnv = nullptr;
    if (!calleeBlock->canAllocateEnvironmentOnStack()) {
        ASSERT(!callee->isScriptSimpleFunctionObject());
        record = FunctionObjectProcessCallGenerator::createFunctionEnvironmentRecord<ScriptFunctionObject, false, false>(*state, callee, calleeBlock);
        lexEnv = new LexicalEnvironment(record, InterpreterSlowPath::outerEnvironment(callee).unwrap());
    } else if (callerByteBlock->codeBlock()->canAllocateEnvironmentOnStack()) {
        ASSERT(state->lexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord()->isFunctionEnvironmentRecordOnStack());
        record = new FunctionEnvironmentRecordOnStack<false, false>(callee);
        lexEnv = new LexicalEnvironment(record, InterpreterSlowPath::outerEnvironment(callee).unwrap(), false);
    }

    return new ExecutionState(calleeBlock->context(), state, lexEnv, 0, nullptr, calleeBlock->isStrict());
}
#endif
#endif
} // namespace Escargot
