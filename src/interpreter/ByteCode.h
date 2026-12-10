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

#ifndef __EscargotByteCode__
#define __EscargotByteCode__

#include "interpreter/ByteCodeBlockData.h"
#include "interpreter/ByteCodeGenerator.h"
#include "runtime/ExecutionPauser.h"
#include "runtime/ObjectStructure.h"
#include "util/BloomFilter.h"

#ifndef NDEBUG
#include "parser/CodeBlock.h"
#endif

namespace Escargot {
class Node;
class ObjectStructure;
class VMInstance;
class ClassSourceText;
struct GlobalVariableAccessCacheItem;

/*
 *  Do NOT rearrange the order of opcodes in the FOR_EACH_BYTECODE_OP(F) macro lightly.
 *  Any reordering here directly and profoundly impacts physical machine code performance
 *  due to the following compiler and hardware-level mechanics:
 *
 *  1. How the Compiler Compiles C++ Switch-Case Statement:
 *     GCC and Clang compile the giant switch statement in ByteCodeInterpreter.cpp into an
 *     Indirect Jump Table (.rodata segment). Crucially, the compiler layouts the physical
 *     assembly instruction blocks for each "case" handler in the output binary (.text segment)
 *     STRICTLY sorted in the ascending order of their "enum class Opcode" constant values.
 *
 *  2. The Illusion of CPP-Only Shuffling (Why changing .cpp only is useless):
 *     If you physically cut-and-paste case blocks in ByteCodeInterpreter.cpp but do NOT
 *     change their declaration order in this header file:
 *     --> THE COMPILER WILL COMPLETELY IGNORE YOUR CPP-FILE PHYSICAL SHUFFLING!
 *     The compiler will automatically re-sort the machine-code handlers back to match the
 *     exact sequence of the enum values defined here. Thus, you must change this header file
 *     macro to actually force physical machine code layout adjustments.
 *
 *  3. L1 Instruction Cache (I-cache) & Spatial Grouping:
 *     - Relational families of opcodes (e.g., GetObject*IC family, SetObject*IC family, or
 *       async ExecutionPause/ExecutionResume next to GetParameter) MUST be physically contiguous
 *       in this macro. This ensures they fit within the same 64-byte L1 cache lines and memory
 *       pages during execution transitions, completely eliminating I-cache thrashing.
 *     - Shuffling standard opcodes indiscriminately changes indirect branch targets,
 *       triggering ARM Branch Target Buffer (BTB) prediction penalties and cache-line misalignments.
 *
 *  4. Critical Development Rule (Keep Header & CPP Aligned):
 *     ALWAYS ensure that the physical C++ case statement order in ByteCodeInterpreter.cpp and the
 *     declaration order of the FOR_EACH_BYTECODE_OP(F) macro in this header file are kept
 *     100% perfectly synchronized. Mismatching them can completely break the compiler's
 *     switch-case indirect jump table optimizations, causing GCC to fall back to slow binary
 *     search trees and leading to an instant 50% performance drop across all benchmarks!
 * ======================================================================================
 */

#define FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(F, ...) \
    F(Uint8, ##__VA_ARGS__)                          \
    F(Int32, ##__VA_ARGS__)                          \
    F(Float32, ##__VA_ARGS__)

#define SPECIALIZED_TYPEDARRAY_GET_BYTECODE_OP(name, F) F(Get##name##ArrayObject)
#define SPECIALIZED_TYPEDARRAY_SET_BYTECODE_OP(name, F) F(Set##name##ArrayObjectOperation)

// <OpcodeName, PushCount, PopCount>
#define FOR_EACH_BYTECODE_OP(F)                                                     \
    F(LoadLiteral)                                                                  \
    F(LoadByName)                                                                   \
    F(StoreByName)                                                                  \
    F(InitializeByName)                                                             \
    F(LoadByHeapIndex)                                                              \
    F(StoreByHeapIndex)                                                             \
    F(InitializeByHeapIndex)                                                        \
    F(NewOperation)                                                                 \
    F(NewOperationWithSpreadElement)                                                \
    F(BinaryPlus)                                                                   \
    F(BinaryPlusNumber)                                                             \
    F(BinaryPlusString)                                                             \
    F(BinaryMinus)                                                                  \
    F(BinaryMinusNumber)                                                            \
    F(BinaryMultiply)                                                               \
    F(BinaryMultiplyNumber)                                                         \
    F(BinaryDivision)                                                               \
    F(BinaryExponentiation)                                                         \
    F(BinaryMod)                                                                    \
    F(BinaryEqual)                                                                  \
    F(BinaryLessThan)                                                               \
    F(BinaryLessThanOrEqual)                                                        \
    F(BinaryGreaterThan)                                                            \
    F(BinaryGreaterThanOrEqual)                                                     \
    F(BinaryStrictEqual)                                                            \
    F(BinaryBitwiseAnd)                                                             \
    F(BinaryBitwiseOr)                                                              \
    F(BinaryBitwiseXor)                                                             \
    F(BinaryLeftShift)                                                              \
    F(BinarySignedRightShift)                                                       \
    F(BinaryUnsignedRightShift)                                                     \
    F(BinaryInOperation)                                                            \
    F(BinaryInstanceOfOperation)                                                    \
    F(BinaryInstanceOfOperationInlineCache)                                         \
    F(CreateObjectPrepare)                                                          \
    F(CreateObject)                                                                 \
    F(CreateOnlyKeyValueObject)                                                     \
    F(CreateArray)                                                                  \
    F(CreateSpreadArrayObject)                                                      \
    F(CreateArrayFromIterable)                                                      \
    F(ReleaseIteratorRecord)                                                        \
    F(CreateFunction)                                                               \
    F(InitializeClass)                                                              \
    F(CreateRestElement)                                                            \
    F(SuperReference)                                                               \
    F(ComplexSetObjectOperation)                                                    \
    F(ComplexGetObjectOperation)                                                    \
    F(LoadThisBinding)                                                              \
    F(ObjectDefineOwnPropertyOperation)                                             \
    F(ObjectDefineOwnPropertyWithNameOperation)                                     \
    F(ArrayDefineOwnPropertyOperation)                                              \
    F(ArrayDefineOwnPropertyBySpreadElementOperation)                               \
    F(GetObject)                                                                    \
    F(SetObjectOperation)                                                           \
    F(GetObjectPreComputedCase)                                                     \
    F(GetObjectPreComputedCaseSimpleInlineCache2)                                   \
    F(GetObjectPreComputedCaseSimpleInlineCache)                                    \
    F(GetObjectPreComputedCaseLength)                                               \
    F(GetObjectPreComputedCaseLengthArray)                                          \
    F(GetObjectPreComputedCaseLengthTypedArray)                                     \
    F(GetObjectPreComputedCaseLengthString)                                         \
    F(GetObjectPreComputedCaseComplexInlineCache)                                   \
    F(SetObjectPreComputedCase)                                                     \
    F(SetObjectPreComputedCaseSimpleInlineCache)                                    \
    F(SetObjectPreComputedCaseComplexInlineCache)                                   \
    F(GetGlobalVariable)                                                            \
    F(SetGlobalVariable)                                                            \
    F(InitializeGlobalVariable)                                                     \
    F(Move)                                                                         \
    F(Increment)                                                                    \
    F(Decrement)                                                                    \
    F(ToNumber)                                                                     \
    F(ToPropertyKey)                                                                \
    F(UnaryMinus)                                                                   \
    F(UnaryNot)                                                                     \
    F(UnaryBitwiseNot)                                                              \
    F(UnaryTypeof)                                                                  \
    F(UnaryDelete)                                                                  \
    F(TemplateOperation)                                                            \
    F(Jump)                                                                         \
    F(JumpComplexCase)                                                              \
    F(JumpIfBoolean)                                                                \
    F(JumpIfUndefinedOrNull)                                                        \
    F(JumpIfNotFulfilled)                                                           \
    F(JumpIfEqual)                                                                  \
    F(SwitchOnInt32)                                                                \
    F(SwitchOnValue)                                                                \
    F(Call)                                                                         \
    F(CallWithReceiver)                                                             \
    F(GetParameter)                                                                 \
    F(ExecutionResume)                                                              \
    F(ExecutionPause)                                                               \
    F(InitializeDisposable)                                                         \
    F(FinalizeDisposable)                                                           \
    F(SetExecutionStateInStrictMode)                                                \
    F(ReturnFunctionSlowCase)                                                       \
    F(TryOperation)                                                                 \
    F(CloseLexicalEnvironment)                                                      \
    F(ThrowOperation)                                                               \
    F(ThrowStaticErrorOperation)                                                    \
    F(CreateEnumerateObject)                                                        \
    F(GetEnumerateKey)                                                              \
    F(CheckLastEnumerateKey)                                                        \
    F(MarkEnumerateKey)                                                             \
    F(IteratorOperation)                                                            \
    F(IteratorNextValue)                                                            \
    F(IteratorBindValue)                                                            \
    F(GetMethod)                                                                    \
    F(LoadRegExp)                                                                   \
    F(OpenLexicalEnvironment)                                                       \
    F(ObjectDefineGetterSetter)                                                     \
    F(CallComplexCase)                                                              \
    F(BindingRestElement)                                                           \
    F(LoadByHeapIndexComplexCase)                                                   \
    F(MetaPropertyOperation)                                                        \
    F(BlockOperation)                                                               \
    F(ReplaceBlockLexicalEnvironmentOperation)                                      \
    F(TaggedTemplateOperation)                                                      \
    F(EnsureArgumentsObject)                                                        \
    F(LoadArgumentsElement)                                                         \
    F(BindingCalleeIntoRegister)                                                    \
    F(ResolveNameAddress)                                                           \
    F(StoreByNameWithAddress)                                                       \
    F(GetTypedArrayObject)                                                          \
    FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(SPECIALIZED_TYPEDARRAY_GET_BYTECODE_OP, F) \
    F(SetTypedArrayObjectOperation)                                                 \
    FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(SPECIALIZED_TYPEDARRAY_SET_BYTECODE_OP, F) \
    F(TypeofIs)                                                                     \
    F(JumpIfTypeof)                                                                 \
    F(TypeofGlobalVariable)                                                         \
    F(FillOpcodeTable)                                                              \
    F(End)

#if defined(ENABLE_TCO)
#define FOR_EACH_BYTECODE_TCO_OP(F) \
    F(CallReturn)                   \
    F(TailCall)                     \
    F(TailRecursion)                \
    F(TailRecursionInTry)
#else
#define FOR_EACH_BYTECODE_TCO_OP(F)
#endif

#ifdef ESCARGOT_DEBUGGER
#define FOR_EACH_BYTECODE_DEBUGGER_OP(F) \
    F(BreakpointDisabled)                \
    F(BreakpointEnabled)
#else
#define FOR_EACH_BYTECODE_DEBUGGER_OP(F)
#endif /* ESCARGOT_DEBUGGER */

#define FOR_EACH_BYTECODE(F)         \
    FOR_EACH_BYTECODE_TCO_OP(F)      \
    FOR_EACH_BYTECODE_DEBUGGER_OP(F) \
    FOR_EACH_BYTECODE_OP(F)

enum Opcode {
#define DECLARE_BYTECODE(name) name##Opcode,
    FOR_EACH_BYTECODE(DECLARE_BYTECODE)
#undef DECLARE_BYTECODE
        OpcodeKindEnd,
    // special opcode only used in interpreter
    GetObjectOpcodeSlowCaseOpcode,
    SetObjectOpcodeSlowCaseOpcode,
    SwitchOnInt32SlowCaseOpcode,
};

struct OpcodeTable {
    OpcodeTable();

    void* m_addressTable[OpcodeKindEnd];
#if defined(ENABLE_CODE_CACHE)
    HashMap<void*, size_t, std::hash<void*>, std::equal_to<void*>, std::allocator<std::pair<void* const, size_t>>> m_opcodeMap;
#endif
};

extern OpcodeTable g_opcodeTable;

struct ByteCodeLOC {
    size_t index;
#if !defined(NDEBUG) || defined(ESCARGOT_DEBUGGER)
    size_t line;
    size_t column;
#endif

    explicit ByteCodeLOC(size_t index)
        : index(index)
#if !defined(NDEBUG) || defined(ESCARGOT_DEBUGGER)
        , line(SIZE_MAX)
        , column(SIZE_MAX)
#endif
    {
    }
};

#if defined(NDEBUG) && defined(ESCARGOT_32) && !defined(OS_WINDOWS)
#define BYTECODE_SIZE_CHECK_IN_32BIT(codeName, size) COMPILE_ASSERT(sizeof(codeName) == size, "");
#else
#define BYTECODE_SIZE_CHECK_IN_32BIT(CodeName, Size)
#endif

/* Byte code is never instantiated on the heap, it is part of the byte code stream. */
class ByteCode {
public:
    ByteCode(Opcode code, const ByteCodeLOC& loc)
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
        : m_opcodeInAddress((void*)code)
#else
        : m_opcode(code)
#endif
#if !defined(NDEBUG) || defined(ESCARGOT_DEBUGGER)
        , m_loc(loc)
        , m_orgOpcode(code)
#endif
    {
    }

    void assignOpcodeInAddress()
    {
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
        m_opcodeInAddress = g_opcodeTable.m_addressTable[(Opcode)(size_t)m_opcodeInAddress];
#endif
    }

#if defined(ENABLE_CODE_CACHE)
    void assignAddressInOpcode()
    {
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
        ASSERT(g_opcodeTable.m_opcodeMap.find(m_opcodeInAddress) != g_opcodeTable.m_opcodeMap.end());
        m_opcodeInAddress = (void*)g_opcodeTable.m_opcodeMap.find(m_opcodeInAddress)->second;
#endif
    }
#endif

    bool hasOpcode(Opcode code) const
    {
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
        return m_opcodeInAddress == g_opcodeTable.m_addressTable[code];
#else
        return m_opcode == code;
#endif
    }

    void changeOpcode(Opcode code)
    {
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
        m_opcodeInAddress = g_opcodeTable.m_addressTable[code];
#else
        m_opcode = code;
#endif
    }

#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
    void* m_opcodeInAddress;
#else
    Opcode m_opcode;
#endif

#if !defined(NDEBUG) || defined(ESCARGOT_DEBUGGER)
    ByteCodeLOC m_loc;
    Opcode m_orgOpcode;
#endif

#ifndef NDEBUG
    static void dumpCode(const uint8_t* byteCodeStart, const size_t endPos);
    static size_t dumpJumpPosition(size_t pos);
#endif
};

class LoadLiteral : public ByteCode {
public:
    LoadLiteral(const ByteCodeLOC& loc, const size_t registerIndex, const Value& v)
        : ByteCode(Opcode::LoadLiteralOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_value(v)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    Value m_value;

#ifndef NDEBUG
    void dump()
    {
        printf("load r%u <- ", m_registerIndex);
        Value v = m_value;
        if (v.isNumber()) {
            printf("%lf", v.asNumber());
        } else if (v.isString()) {
            printf("\"%.32s\"", v.asString()->toUTF8StringData().data());
        } else if (v.isUndefined()) {
            printf("undefined");
        } else if (v.isNull()) {
            printf("null");
        } else if (v.isBoolean()) {
            printf("%s", v.asBoolean() ? "true" : "false");
        } else {
            printf("other value.. sorry");
        }
    }
#endif
};

class MetaPropertyOperation : public ByteCode {
public:
    enum Type ENSURE_ENUM_UNSIGNED {
        NewTarget,
        ImportMeta
    };

    MetaPropertyOperation(const ByteCodeLOC& loc, Type type, const size_t registerIndex)
        : ByteCode(Opcode::MetaPropertyOperationOpcode, loc)
        , m_type(type)
        , m_registerIndex(registerIndex)
    {
    }

    Type m_type : 1;
    ByteCodeRegisterIndex m_registerIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("r%u <- new.target", m_registerIndex);
    }
#endif
};

BYTECODE_SIZE_CHECK_IN_32BIT(MetaPropertyOperation, sizeof(size_t) * 2);

class LoadByName : public ByteCode {
public:
    LoadByName(const ByteCodeLOC& loc, const size_t registerIndex, const AtomicString& name, ByteCodeRegisterIndex receiverIndex = REGISTER_LIMIT)
        : ByteCode(Opcode::LoadByNameOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_receiverIndex(receiverIndex)
        , m_name(name)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_receiverIndex;
    AtomicString m_name;

#ifndef NDEBUG
    void dump()
    {
        printf("load r%u <- %s", m_registerIndex, m_name.string()->toUTF8StringData().data());
        if (m_receiverIndex != REGISTER_LIMIT) {
            printf(" (receiver r%u)", m_receiverIndex);
        }
    }
#endif
};

class StoreByName : public ByteCode {
public:
    StoreByName(const ByteCodeLOC& loc, const size_t registerIndex, const AtomicString& name)
        : ByteCode(Opcode::StoreByNameOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_name(name)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    AtomicString m_name;

#ifndef NDEBUG
    void dump()
    {
        printf("store %s <- r%u", m_name.string()->toUTF8StringData().data(), m_registerIndex);
    }
#endif
};

// only {let, const, function} declaration use this code
class InitializeByName : public ByteCode {
public:
    InitializeByName(const ByteCodeLOC& loc, const size_t registerIndex, const AtomicString& name, bool isLexicallyDeclaredName)
        : ByteCode(Opcode::InitializeByNameOpcode, loc)
        , m_isLexicallyDeclaredName(isLexicallyDeclaredName)
        , m_registerIndex(registerIndex)
        , m_name(name)
    {
    }
    bool m_isLexicallyDeclaredName : 1;
    ByteCodeRegisterIndex m_registerIndex : REGISTER_INDEX_IN_BIT;
    AtomicString m_name;

#ifndef NDEBUG
    void dump()
    {
        printf("initialize %s <- r%u", m_name.string()->toUTF8StringData().data(), m_registerIndex);
    }
#endif
};

BYTECODE_SIZE_CHECK_IN_32BIT(InitializeByName, sizeof(size_t) * 3);

// the target binding is known to live in the tail storage of a FunctionEnvironmentRecordOnHeap,
// so the interpreter reads it without going through EnvironmentRecord::getHeapValueByIndex
class LoadByHeapIndex : public ByteCode {
public:
    LoadByHeapIndex(const ByteCodeLOC& loc, const size_t registerIndex, const size_t upperIndex, const size_t index)
        : ByteCode(Opcode::LoadByHeapIndexOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_upperIndex(upperIndex)
        , m_index(index)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_upperIndex;
    ByteCodeRegisterIndex m_index;

#ifndef NDEBUG
    void dump()
    {
        printf("load r%u <- heap[%u][%u]", m_registerIndex, m_upperIndex, m_index);
    }
#endif
};

// every other environment record kind(block scope with TDZ check, module, ...) comes here
class LoadByHeapIndexComplexCase : public ByteCode {
public:
    LoadByHeapIndexComplexCase(const ByteCodeLOC& loc, const size_t registerIndex, const size_t upperIndex, const size_t index)
        : ByteCode(Opcode::LoadByHeapIndexComplexCaseOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_upperIndex(upperIndex)
        , m_index(index)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_upperIndex;
    ByteCodeRegisterIndex m_index;

#ifndef NDEBUG
    void dump()
    {
        printf("load r%u <- heap[%u][%u] (complex)", m_registerIndex, m_upperIndex, m_index);
    }
#endif
};

class StoreByHeapIndex : public ByteCode {
public:
    StoreByHeapIndex(const ByteCodeLOC& loc, const size_t registerIndex, const size_t upperIndex, const size_t index)
        : ByteCode(Opcode::StoreByHeapIndexOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_upperIndex(upperIndex)
        , m_index(index)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_upperIndex;
    ByteCodeRegisterIndex m_index;

#ifndef NDEBUG
    void dump()
    {
        printf("store heap[%u][%u] <- r%u", m_upperIndex, m_index, m_registerIndex);
    }
#endif
};

class InitializeByHeapIndex : public ByteCode {
public:
    InitializeByHeapIndex(const ByteCodeLOC& loc, const size_t registerIndex, const size_t index)
        : ByteCode(Opcode::InitializeByHeapIndexOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_index(index)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_index;

#ifndef NDEBUG
    void dump()
    {
        printf("initialize heap[0][%u] <- r%u", m_index, m_registerIndex);
    }
#endif
};

class CreateFunction : public ByteCode {
public:
    CreateFunction(const ByteCodeLOC& loc, const size_t registerIndex, const size_t homeObjectRegisterIndex, InterpretedCodeBlock* cb)
        : ByteCode(Opcode::CreateFunctionOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_homeObjectRegisterIndex(homeObjectRegisterIndex)
        , m_codeBlock(cb)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_homeObjectRegisterIndex;
    InterpretedCodeBlock* m_codeBlock;
#ifndef NDEBUG
    void dump()
    {
        printf("create ");
        if (m_codeBlock->isArrowFunctionExpression()) {
            printf("arrow");
        }
        printf("function %s -> r%u", m_codeBlock->functionName().string()->toUTF8StringData().data(), m_registerIndex);
    }
#endif
};

class InitializeClass : public ByteCode {
public:
    enum Stage ENSURE_ENUM_UNSIGNED {
        CreateClass,
        SetFieldSize,
        InitField,
        InitPrivateField,
        SetFieldData,
        SetPrivateFieldData,
        InitStaticField,
        InitStaticPrivateField,
        SetStaticFieldData,
        SetStaticPrivateFieldData,
        RunStaticInitializer,
        CleanupStaticData,
        SetFieldFunctionName,
    };

    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t classPrototypeRegisterIndex,
                    const size_t superClassRegisterIndex, InterpretedCodeBlock* cb, ClassSourceText* src, const Optional<AtomicString>& name)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::CreateClass)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_classPrototypeRegisterIndex(classPrototypeRegisterIndex)
        , m_superClassRegisterIndex(superClassRegisterIndex)
        , m_codeBlock(cb)
        , m_classSrc(src)
        , m_name(name ? name.value().string() : nullptr)
    {
    }

    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldSize, const size_t staticFieldSize)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::SetFieldSize)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_fieldSize(fieldSize)
        , m_staticFieldSize(staticFieldSize)
    {
    }

    enum InitFieldDataTag {
        InitFieldDataTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t propertyIndex, InitFieldDataTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::InitField)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_initFieldIndex(fieldIndex)
        , m_propertyInitRegisterIndex(propertyIndex)
    {
    }

    enum InitPrivateFieldTag {
        InitPrivateFieldTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t propertyIndex, const size_t type, InitPrivateFieldTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::InitPrivateField)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_initPrivateFieldIndex(fieldIndex)
        , m_privatePropertyInitRegisterIndex(propertyIndex)
        , m_initPrivateFieldType(type)
    {
    }

    enum SetFieldDataTag {
        SetFieldDataTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t propertyIndex, SetFieldDataTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::SetFieldData)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_setFieldIndex(fieldIndex)
        , m_propertySetRegisterIndex(propertyIndex)
    {
    }

    enum SetPrivateFieldDataTag {
        SetPrivateFieldDataTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t propertyIndex, const size_t type, SetPrivateFieldDataTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::SetPrivateFieldData)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_setPrivateFieldIndex(fieldIndex)
        , m_privatePropertySetRegisterIndex(propertyIndex)
        , m_setPrivateFieldType(type)
    {
    }

    enum InitStaticFieldDataTag {
        InitStaticFieldDataTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t propertyIndex, InitStaticFieldDataTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::InitStaticField)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_staticFieldInitIndex(fieldIndex)
        , m_staticPropertyInitRegisterIndex(propertyIndex)
    {
    }

    enum InitStaticPrivateFieldDataTag {
        InitStaticPrivateFieldDataTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t propertyIndex, InitStaticPrivateFieldDataTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::InitStaticPrivateField)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_staticPrivateFieldInitIndex(fieldIndex)
        , m_staticPrivatePropertyInitRegisterIndex(propertyIndex)
    {
    }

    enum SetStaticFieldDataTag {
        SetStaticFieldDataTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t valueIndex, SetStaticFieldDataTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::SetStaticFieldData)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_staticFieldSetIndex(fieldIndex)
        , m_staticPropertySetRegisterIndex(valueIndex)
    {
    }

    enum SetStaticPrivateFieldDataTag {
        SetStaticPrivateFieldDataTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t fieldIndex, const size_t valueIndex, const size_t type, SetStaticPrivateFieldDataTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::SetStaticPrivateFieldData)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_staticPrivateFieldSetIndex(fieldIndex)
        , m_staticPrivatePropertySetRegisterIndex(valueIndex)
        , m_setStaticPrivateFieldType(type)
    {
    }

    enum RunStaticInitializerTag {
        RunStaticInitializerTagValue
    };
    InitializeClass(const ByteCodeLOC& loc, const size_t classRegisterIndex, const size_t valueIndex, RunStaticInitializerTag)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(Stage::RunStaticInitializer)
        , m_classConstructorRegisterIndex(classRegisterIndex)
        , m_staticPropertySetRegisterIndex(valueIndex)
    {
    }

    InitializeClass(const ByteCodeLOC& loc, const size_t registerIndex, Stage stage = CleanupStaticData)
        : ByteCode(Opcode::InitializeClassOpcode, loc)
        , m_stage(stage)
        , m_classConstructorRegisterIndex(registerIndex)
    {
        ASSERT(stage == CleanupStaticData || stage == SetFieldFunctionName);
    }

    Stage m_stage : 4;
    ByteCodeRegisterIndex m_classConstructorRegisterIndex;
    union {
        struct {
            ByteCodeRegisterIndex m_classPrototypeRegisterIndex;
            ByteCodeRegisterIndex m_superClassRegisterIndex;
            InterpretedCodeBlock* m_codeBlock;
            ClassSourceText* m_classSrc;
            String* m_name;
        }; // CreateClass
        struct {
            uint16_t m_fieldSize;
            uint16_t m_staticFieldSize;
        }; // SetFieldSize
        struct {
            uint16_t m_initFieldIndex;
            ByteCodeRegisterIndex m_propertyInitRegisterIndex;
        }; // InitField
        struct {
            uint16_t m_initPrivateFieldIndex;
            ByteCodeRegisterIndex m_privatePropertyInitRegisterIndex;
            uint16_t m_initPrivateFieldType;
        }; // InitPrivateField
        struct {
            uint16_t m_setFieldIndex;
            ByteCodeRegisterIndex m_propertySetRegisterIndex;
        }; // SetFieldData
        struct {
            uint16_t m_setPrivateFieldIndex;
            ByteCodeRegisterIndex m_privatePropertySetRegisterIndex;
            uint16_t m_setPrivateFieldType;
        }; // SetPrivateFieldData
        struct {
            uint16_t m_staticFieldInitIndex;
            ByteCodeRegisterIndex m_staticPropertyInitRegisterIndex;
        }; // InitStaticField
        struct {
            uint16_t m_staticPrivateFieldInitIndex;
            ByteCodeRegisterIndex m_staticPrivatePropertyInitRegisterIndex;
        }; // InitPrivateStaticField
        struct {
            uint16_t m_staticFieldSetIndex;
            ByteCodeRegisterIndex m_staticPropertySetRegisterIndex;
        }; // SetStaticFieldData
        struct {
            uint16_t m_staticPrivateFieldSetIndex;
            ByteCodeRegisterIndex m_staticPrivatePropertySetRegisterIndex;
            uint16_t m_setStaticPrivateFieldType;
        }; // SetStaticPrivateFieldData
    };
#ifndef NDEBUG
    void dump()
    {
        if (m_stage == Stage::CreateClass) {
            if (m_superClassRegisterIndex == REGISTER_LIMIT) {
                printf("create class r%u { r%u }", m_classConstructorRegisterIndex, m_classPrototypeRegisterIndex);
            } else {
                printf("create class r%u : r%u { r%u }", m_classConstructorRegisterIndex, m_superClassRegisterIndex, m_classPrototypeRegisterIndex);
            }
        } else if (m_stage == Stage::SetFieldSize) {
            printf("set field size r%u -> %u,%u", m_classConstructorRegisterIndex, m_fieldSize, m_staticFieldSize);
        } else if (m_stage == Stage::InitField) {
            printf("init field r%u[%u, r%u]", m_classConstructorRegisterIndex, m_initFieldIndex, m_propertyInitRegisterIndex);
        } else if (m_stage == Stage::InitPrivateField) {
            printf("init private field r%u[%u, r%u] type %u", m_classConstructorRegisterIndex, m_initPrivateFieldIndex, m_privatePropertyInitRegisterIndex, m_initPrivateFieldType);
        } else if (m_stage == Stage::SetFieldData) {
            printf("set field data r%u[%u] = r%u", m_classConstructorRegisterIndex, m_setFieldIndex, m_propertySetRegisterIndex);
        } else if (m_stage == Stage::SetPrivateFieldData) {
            printf("set private field data r%u[%u] = r%u type %u", m_classConstructorRegisterIndex, m_setPrivateFieldIndex, m_privatePropertySetRegisterIndex, m_setPrivateFieldType);
        } else if (m_stage == Stage::InitStaticField) {
            printf("init static field r%u.r%u", m_classConstructorRegisterIndex, m_staticPropertyInitRegisterIndex);
        } else if (m_stage == Stage::InitStaticPrivateField) {
            printf("init private static field r%u.r%u", m_classConstructorRegisterIndex, m_staticPrivatePropertyInitRegisterIndex);
        } else if (m_stage == Stage::SetStaticFieldData) {
            printf("set static field r%u.? = r%u", m_classConstructorRegisterIndex, m_staticPropertySetRegisterIndex);
        } else if (m_stage == Stage::SetStaticPrivateFieldData) {
            printf("set static private field r%u.? = r%u(%u)", m_classConstructorRegisterIndex, m_staticPrivatePropertySetRegisterIndex, m_setStaticPrivateFieldType);
        } else if (m_stage == Stage::SetFieldFunctionName) {
            printf("set field function name r%u", m_classConstructorRegisterIndex);
        } else if (m_stage == Stage::RunStaticInitializer) {
            printf("run static initializer r%u(r%u)", m_classConstructorRegisterIndex, m_staticPropertySetRegisterIndex);
        } else {
            ASSERT(m_stage == Stage::CleanupStaticData);
            printf("cleanup static field data r%u", m_classConstructorRegisterIndex);
        }
    }
#endif
};

class CreateRestElement : public ByteCode {
public:
    CreateRestElement(const ByteCodeLOC& loc, const size_t registerIndex)
        : ByteCode(Opcode::CreateRestElementOpcode, loc)
        , m_registerIndex(registerIndex)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("Create RestElement -> r%u", m_registerIndex);
    }
#endif
};

class SuperReference : public ByteCode {
public:
    SuperReference(const ByteCodeLOC& loc, const size_t dstIndex, bool isCall)
        : ByteCode(Opcode::SuperReferenceOpcode, loc)
        , m_dstIndex(dstIndex)
        , m_isCall(isCall)
    {
    }

    ByteCodeRegisterIndex m_dstIndex : REGISTER_INDEX_IN_BIT;
    bool m_isCall : 1;
#ifndef NDEBUG
    void dump()
    {
        if (m_isCall) {
            printf("super constructor -> r%u", m_dstIndex);
        } else {
            printf("super property -> r%u", m_dstIndex);
        }
    }
#endif
};

BYTECODE_SIZE_CHECK_IN_32BIT(SuperReference, sizeof(size_t) * 2);

class ComplexSetObjectOperation : public ByteCode {
public:
    enum Type ENSURE_ENUM_UNSIGNED {
        Super,
        Private,
        PrivateWithoutOuterClass
    };

    ComplexSetObjectOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const size_t propertyNameIndex, const size_t loadRegisterIndex)
        : ByteCode(Opcode::ComplexSetObjectOperationOpcode, loc)
        , m_type(Super)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_loadRegisterIndex(loadRegisterIndex)
        , m_propertyNameIndex(propertyNameIndex)
    {
    }

    ComplexSetObjectOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, AtomicString s, const size_t loadRegisterIndex, bool shouldReferOuterClass = true)
        : ByteCode(Opcode::ComplexSetObjectOperationOpcode, loc)
        , m_type(shouldReferOuterClass ? Private : PrivateWithoutOuterClass)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_loadRegisterIndex(loadRegisterIndex)
        , m_propertyName(s)
    {
    }

    Type m_type : 2;
    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_loadRegisterIndex;
    union {
        ByteCodeRegisterIndex m_propertyNameIndex;
        AtomicString m_propertyName;
    };

#ifndef NDEBUG
    void dump()
    {
        if (m_type == Super) {
            printf("set object complex(r%u).r%u <- r%u", m_objectRegisterIndex, m_propertyNameIndex, m_loadRegisterIndex);
        } else {
            ASSERT(m_type == Private || m_type == PrivateWithoutOuterClass);
            printf("set object complex(r%u).#%s <- r%u %s", m_objectRegisterIndex,
                   m_propertyName.string()->toNonGCUTF8StringData().data(), m_loadRegisterIndex,
                   m_type == Private ? "refer outer class" : "");
        }
    }
#endif
};

class ComplexGetObjectOperation : public ByteCode {
public:
    enum Type ENSURE_ENUM_UNSIGNED {
        Super,
        Private,
        PrivateWithoutOuterClass
    };

    ComplexGetObjectOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const size_t storeRegisterIndex, const size_t propertyNameIndex)
        : ByteCode(Opcode::ComplexGetObjectOperationOpcode, loc)
        , m_type(Super)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_storeRegisterIndex(storeRegisterIndex)
        , m_propertyNameIndex(propertyNameIndex)
    {
    }

    ComplexGetObjectOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const size_t storeRegisterIndex, AtomicString propertyName, bool shouldReferOuterClass = true)
        : ByteCode(Opcode::ComplexGetObjectOperationOpcode, loc)
        , m_type(shouldReferOuterClass ? Private : PrivateWithoutOuterClass)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_storeRegisterIndex(storeRegisterIndex)
        , m_propertyName(propertyName)
    {
    }

    Type m_type : 2;
    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_storeRegisterIndex;
    union {
        ByteCodeRegisterIndex m_propertyNameIndex;
        AtomicString m_propertyName;
    };

#ifndef NDEBUG
    void dump()
    {
        if (m_type == Super) {
            printf("get object r%u <- complex(r%u).r%u", m_storeRegisterIndex, m_objectRegisterIndex, m_propertyNameIndex);
        } else {
            ASSERT(m_type == Private || m_type == PrivateWithoutOuterClass);
            printf("get object r%u <- complex(r%u).#%s %s", m_storeRegisterIndex, m_objectRegisterIndex,
                   m_propertyName.string()->toNonGCUTF8StringData().data(), m_type == Private ? "refer outer class" : "");
        }
    }
#endif
};

class LoadThisBinding : public ByteCode {
public:
    LoadThisBinding(const ByteCodeLOC& loc, const size_t dstIndex)
        : ByteCode(Opcode::LoadThisBindingOpcode, loc)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_dstIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("load this binding -> r%u", m_dstIndex);
    }
#endif
};

#ifdef NDEBUG
#define DEFINE_BINARY_OPERATION_DUMP(name)
#else
#define DEFINE_BINARY_OPERATION_DUMP(name)                                      \
    void dump()                                                                 \
    {                                                                           \
        printf(name " r%u <- r%u , r%u", m_dstIndex, m_srcIndex0, m_srcIndex1); \
    }
#endif

#define DEFINE_BINARY_OPERATION(CodeName, HumanName)                                                                                      \
    class Binary##CodeName : public ByteCode {                                                                                            \
    public:                                                                                                                               \
        Binary##CodeName(const ByteCodeLOC& loc, const size_t registerIndex0, const size_t registerIndex1, const size_t dstRegisterIndex, \
                         const size_t extraData = 0)                                                                                      \
            : ByteCode(Opcode::Binary##CodeName##Opcode, loc)                                                                             \
            , m_srcIndex0(registerIndex0)                                                                                                 \
            , m_srcIndex1(registerIndex1)                                                                                                 \
            , m_dstIndex(dstRegisterIndex)                                                                                                \
            , m_extraData(extraData)                                                                                                      \
        {                                                                                                                                 \
        }                                                                                                                                 \
        ByteCodeRegisterIndex m_srcIndex0;                                                                                                \
        ByteCodeRegisterIndex m_srcIndex1;                                                                                                \
        ByteCodeRegisterIndex m_dstIndex;                                                                                                 \
        ByteCodeRegisterIndex m_extraData;                                                                                                \
        DEFINE_BINARY_OPERATION_DUMP(HumanName)                                                                                           \
    };

DEFINE_BINARY_OPERATION(BitwiseAnd, "bitwise and");
DEFINE_BINARY_OPERATION(BitwiseOr, "bitwise or");
DEFINE_BINARY_OPERATION(BitwiseXor, "bitwise Xor");
DEFINE_BINARY_OPERATION(Division, "division");
DEFINE_BINARY_OPERATION(Equal, "equal");
DEFINE_BINARY_OPERATION(Exponentiation, "exponentiation operation");
DEFINE_BINARY_OPERATION(GreaterThan, "greaterthan");
DEFINE_BINARY_OPERATION(GreaterThanOrEqual, "greaterthan or equal");
DEFINE_BINARY_OPERATION(InOperation, "in operation");
class BinaryInstanceOfOperation : public ByteCode {
public:
    enum CacheState : uint8_t {
        Empty,
        Ready,
        Megamorphic,
    };

    static constexpr size_t MaxHasInstanceChainLength = 12;
    static constexpr size_t MinCacheFillCount = 2;

    BinaryInstanceOfOperation(const ByteCodeLOC& loc, const size_t registerIndex0, const size_t registerIndex1, const size_t dstRegisterIndex)
        : ByteCode(Opcode::BinaryInstanceOfOperationOpcode, loc)
        , m_srcIndex0(registerIndex0)
        , m_srcIndex1(registerIndex1)
        , m_dstIndex(dstRegisterIndex)
        , m_cachedPrototypeIndex(0)
        , m_cachedHasInstanceChainLength(0)
        , m_cacheMissCount(0)
        , m_cacheState(CacheState::Empty)
        , m_canReadPrototypeDirectly(false)
    {
    }

    // ByteCodeGenerator::relocateByteCode reinterprets binary operations as BinaryPlus while
    // relocating registers. Keep these three fields first and identically laid out.
    ByteCodeRegisterIndex m_srcIndex0;
    ByteCodeRegisterIndex m_srcIndex1;
    ByteCodeRegisterIndex m_dstIndex;

    // ByteCodeBlockData uses malloc and is not scanned by the GC. Non-transition structures
    // stored here are rooted once through ByteCodeBlock::m_otherLiteralData when the cache fills;
    // immutable transition nodes need no extra root.
    ObjectStructure* m_cachedHasInstanceChain[MaxHasInstanceChainLength]{};
    uint16_t m_cachedPrototypeIndex;
    uint32_t m_cachedHasInstanceChainLength : 8;
    uint32_t m_cacheMissCount : 8;
    uint32_t m_cacheState : 2;
    uint32_t m_canReadPrototypeDirectly : 1;

#ifndef NDEBUG
    void dump()
    {
        printf("instance of r%u <- r%u , r%u", m_dstIndex, m_srcIndex0, m_srcIndex1);
    }
#endif
};

class BinaryInstanceOfOperationInlineCache : public BinaryInstanceOfOperation {
public:
};

COMPILE_ASSERT(sizeof(BinaryInstanceOfOperationInlineCache) == sizeof(BinaryInstanceOfOperation), "");
DEFINE_BINARY_OPERATION(LeftShift, "left shift");
DEFINE_BINARY_OPERATION(LessThan, "lessthan");
DEFINE_BINARY_OPERATION(LessThanOrEqual, "lessthan or equal");
DEFINE_BINARY_OPERATION(Minus, "minus");
class BinaryMinusNumber : public BinaryMinus {};
COMPILE_ASSERT(sizeof(BinaryMinusNumber) == sizeof(BinaryMinus), "");
DEFINE_BINARY_OPERATION(Mod, "mod");
DEFINE_BINARY_OPERATION(Multiply, "multiply");
class BinaryMultiplyNumber : public BinaryMultiply {};
COMPILE_ASSERT(sizeof(BinaryMultiplyNumber) == sizeof(BinaryMultiply), "");
DEFINE_BINARY_OPERATION(Plus, "plus");
// Runtime specializations share the original operands and specialization counter.
class BinaryPlusNumber : public BinaryPlus {};
class BinaryPlusString : public BinaryPlus {};
COMPILE_ASSERT(sizeof(BinaryPlusNumber) == sizeof(BinaryPlus), "");
COMPILE_ASSERT(sizeof(BinaryPlusString) == sizeof(BinaryPlus), "");
DEFINE_BINARY_OPERATION(SignedRightShift, "signed right shift");
DEFINE_BINARY_OPERATION(StrictEqual, "strict equal");
DEFINE_BINARY_OPERATION(UnsignedRightShift, "unsigned right shift");

#ifdef ESCARGOT_DEBUGGER
class BreakpointDisabled : public ByteCode {
public:
    BreakpointDisabled(const ByteCodeLOC& loc)
        : ByteCode(Opcode::BreakpointDisabledOpcode, loc)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        printf("breakpointDisabled");
    }
#endif
};

class BreakpointEnabled : public ByteCode {
public:
    BreakpointEnabled(const ByteCodeLOC& loc)
        : ByteCode(Opcode::BreakpointDisabledOpcode, loc)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        printf("breakpointEnabled");
    }
#endif
};

COMPILE_ASSERT(sizeof(BreakpointDisabled) == sizeof(BreakpointEnabled), "");
#endif /* ESCARGOT_DEBUGGER */

class CreateObjectPrepare : public ByteCode {
public:
    enum Stage ENSURE_ENUM_UNSIGNED {
        Init,
        FillKeyValue,
        DefineGetterSetter,
        SetPrototype,
    };

    typedef BloomFilter<1024> CreateObjectPropertyFilter;
    typedef BloomFilter<1024 * 64> CreateObjectBigPropertyFilter;

    struct CreateObjectData : public gc {
        bool m_allPrecomputed : 1;
        bool m_wasStructureComputed : 1;
        bool m_canStoreStructureOnCode : 1;
        bool m_needsToUsePropertyFilterOnInterpreter : 1;
        bool m_needsToUseBigPropertyFilterOnInterpreter : 1;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        // Registers and async literal records are scanned as native words.
        // Keep packed keys in a separately traced buffer rather than inline.
        Vector<ObjectStructureItem, CompressiblePointerAllocator<ObjectStructureItem>> m_properties;
#else
        VectorWithInlineStorage<6, ObjectStructureItem, CompressiblePointerAllocator<ObjectStructureItem>> m_properties;
#endif
        EncodedValueVector m_values;
        Object* m_target;
        CreateObjectPrepare* m_initCode;
        union {
            Optional<CreateObjectPropertyFilter*> m_filter;
            Optional<CreateObjectBigPropertyFilter*> m_bigFilter;
        };
        CreateObjectData(bool allPrecomputed, bool wasStructureComputed, bool canStoreStructureOnCode,
                         bool needsToUsePropertyFilterOnInterpreter, bool needsToUseBigPropertyFilterOnInterpreter,
                         size_t reserveSize, Object* target, CreateObjectPrepare* initCode)
            : m_allPrecomputed(allPrecomputed)
            , m_wasStructureComputed(wasStructureComputed)
            , m_canStoreStructureOnCode(canStoreStructureOnCode)
            , m_needsToUsePropertyFilterOnInterpreter(needsToUsePropertyFilterOnInterpreter)
            , m_needsToUseBigPropertyFilterOnInterpreter(needsToUseBigPropertyFilterOnInterpreter)
            , m_target(target)
            , m_initCode(initCode)
        {
            if (!wasStructureComputed) {
                m_properties.reserve(reserveSize);
            }
            m_values.reserve(reserveSize);
        }
    };

    CreateObjectPrepare(const ByteCodeLOC& loc, const size_t dataRegisterIndex, const size_t objectIndex, bool needsToUseNameFilterOnIntepreter,
                        bool needsToUseBigPropertyFilterOnInterpreter)
        : ByteCode(Opcode::CreateObjectPrepareOpcode, loc)
        , m_stage(Stage::Init)
        , m_allPrecomputed(false)
        , m_needsToUsePropertyFilterOnInterpreter(needsToUseNameFilterOnIntepreter)
        , m_needsToUseBigPropertyFilterOnInterpreter(needsToUseBigPropertyFilterOnInterpreter)
        , m_hasPrecomputedKey(false)
        , m_needsToUpdateFunctionName(false)
        , m_isGetter(false)
        , m_dataRegisterIndex(dataRegisterIndex)
        , m_propertyReserveSize(0)
        , m_objectIndex(objectIndex)
    {
    }

    CreateObjectPrepare(const ByteCodeLOC& loc, const bool hasPreComputedKey, const size_t dataRegisterIndex, const size_t keyIndex, const size_t valueIndex, const bool needsToUpdateFunctionName, const bool isProtoSetter = false)
        : ByteCode(Opcode::CreateObjectPrepareOpcode, loc)
        , m_stage(isProtoSetter ? Stage::SetPrototype : Stage::FillKeyValue)
        , m_allPrecomputed(false)
        , m_needsToUsePropertyFilterOnInterpreter(false)
        , m_needsToUseBigPropertyFilterOnInterpreter(false)
        , m_hasPrecomputedKey(hasPreComputedKey)
        , m_needsToUpdateFunctionName(needsToUpdateFunctionName)
        , m_isGetter(false)
        , m_dataRegisterIndex(dataRegisterIndex)
        , m_keyIndex(keyIndex)
        , m_valueIndex(valueIndex)
    {
    }

    CreateObjectPrepare(const ByteCodeLOC& loc, const bool hasPreComputedKey, const bool isGetter, const size_t dataRegisterIndex, const size_t keyIndex, const size_t valueIndex)
        : ByteCode(Opcode::CreateObjectPrepareOpcode, loc)
        , m_stage(Stage::DefineGetterSetter)
        , m_allPrecomputed(false)
        , m_needsToUsePropertyFilterOnInterpreter(false)
        , m_needsToUseBigPropertyFilterOnInterpreter(false)
        , m_hasPrecomputedKey(hasPreComputedKey)
        , m_needsToUpdateFunctionName(false)
        , m_isGetter(isGetter)
        , m_dataRegisterIndex(dataRegisterIndex)
        , m_keyIndex(keyIndex)
        , m_valueIndex(valueIndex)
    {
    }

    Stage m_stage : 2;
    bool m_allPrecomputed : 1;
    bool m_needsToUsePropertyFilterOnInterpreter : 1;
    bool m_needsToUseBigPropertyFilterOnInterpreter : 1;
    bool m_hasPrecomputedKey : 1;
    bool m_needsToUpdateFunctionName : 1;
    bool m_isGetter : 1; // other case, this is setter
    ByteCodeRegisterIndex m_dataRegisterIndex : REGISTER_INDEX_IN_BIT;
    Optional<ObjectStructure*> m_cachedObjectStructure;

    union {
        struct {
            ByteCodeRegisterIndex m_propertyReserveSize : REGISTER_INDEX_IN_BIT;
            ByteCodeRegisterIndex m_objectIndex : REGISTER_INDEX_IN_BIT;
        };

        struct {
            ByteCodeRegisterIndex m_keyIndex : REGISTER_INDEX_IN_BIT;
            ByteCodeRegisterIndex m_valueIndex : REGISTER_INDEX_IN_BIT;
        };
    };

#ifndef NDEBUG
    void dump()
    {
        printf("createobjectprepare -> r%u stage: %d", m_dataRegisterIndex, m_stage);
    }
#endif
};

class CreateObject : public ByteCode {
public:
    CreateObject(const ByteCodeLOC& loc, const size_t registerIndex, const size_t dataRegisterIndex = SIZE_MAX)
        : ByteCode(Opcode::CreateObjectOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_dataRegisterIndex(dataRegisterIndex)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_dataRegisterIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("createobject -> r%u r%u", m_registerIndex, m_dataRegisterIndex);
    }
#endif
};
class CreateOnlyKeyValueObject : public ByteCode {
public:
    static constexpr size_t kMaxKeyCount = 16;

    CreateOnlyKeyValueObject(const ByteCodeLOC& loc, const size_t registerIndex, const size_t count, AtomicString* keys,
                             ByteCodeRegisterIndex* valueRegisterIndices)
        : ByteCode(Opcode::CreateOnlyKeyValueObjectOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_count(count)
    {
        memcpy(m_keys, keys, sizeof(AtomicString) * count);
        memcpy(m_valueRegisterIndices, valueRegisterIndices, sizeof(ByteCodeRegisterIndex) * count);
    }

    ByteCodeRegisterIndex m_registerIndex : 16;
    size_t m_count : 16;
    Optional<ObjectStructure*> m_cachedObjectStructure;
    AtomicString m_keys[kMaxKeyCount];
    ByteCodeRegisterIndex m_valueRegisterIndices[kMaxKeyCount];

#ifndef NDEBUG
    void dump()
    {
        printf("createonlykeyvalueobject -> r%u count: %zu", m_registerIndex, static_cast<size_t>(m_count));
    }
#endif
};

class CreateArray : public ByteCode {
public:
    CreateArray(const ByteCodeLOC& loc, const size_t registerIndex)
        : ByteCode(Opcode::CreateArrayOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_length(0)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    size_t m_length;

#ifndef NDEBUG
    void dump()
    {
        printf("createarray -> r%u", m_registerIndex);
    }
#endif
};

class CreateSpreadArrayObject : public ByteCode {
public:
    CreateSpreadArrayObject(const ByteCodeLOC& loc, const size_t registerIndex, const size_t argumentIndex)
        : ByteCode(Opcode::CreateSpreadArrayObjectOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_argumentIndex(argumentIndex)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_argumentIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("create spread array object(r%u) -> r%u", m_argumentIndex, m_registerIndex);
    }
#endif
};

// builds the array for `[...x]`, an array literal whose only element is a
// spread. the generic sequence snapshots the iterated values into a temporary
// spread array and copies them again into the literal, which doubles both the
// allocation and the copying for by far the most common shape of spread.
class CreateArrayFromIterable : public ByteCode {
public:
    CreateArrayFromIterable(const ByteCodeLOC& loc, const size_t registerIndex, const size_t argumentIndex)
        : ByteCode(Opcode::CreateArrayFromIterableOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_argumentIndex(argumentIndex)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_argumentIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("create array from iterable(r%u) -> r%u", m_argumentIndex, m_registerIndex);
    }
#endif
};

// hands a dead IteratorRecord back to the VMInstance pool. emitted only where
// the record provably cannot outlive the code that created it, so that the next
// turn of the same loop reuses it instead of allocating; see
// VMInstance::takePooledIteratorRecord
class ReleaseIteratorRecord : public ByteCode {
public:
    ReleaseIteratorRecord(const ByteCodeLOC& loc, const size_t registerIndex)
        : ByteCode(Opcode::ReleaseIteratorRecordOpcode, loc)
        , m_registerIndex(registerIndex)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("release iterator record r%u", m_registerIndex);
    }
#endif
};

class GetObject : public ByteCode {
public:
    GetObject(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const size_t propertyRegisterIndex, const size_t storeRegisterIndex)
        : ByteCode(Opcode::GetObjectOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_propertyRegisterIndex(propertyRegisterIndex)
        , m_storeRegisterIndex(storeRegisterIndex)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_propertyRegisterIndex;
    ByteCodeRegisterIndex m_storeRegisterIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("get object r%u <- r%u[r%u]", m_storeRegisterIndex, m_objectRegisterIndex, m_propertyRegisterIndex);
    }
#endif
};

class GetTypedArrayObject : public GetObject {
};
COMPILE_ASSERT(sizeof(GetTypedArrayObject) == sizeof(GetObject), "");

class SetObjectOperation : public ByteCode {
public:
    SetObjectOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const size_t propertyRegisterIndex, const size_t loadRegisterIndex)
        : ByteCode(Opcode::SetObjectOperationOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_propertyRegisterIndex(propertyRegisterIndex)
        , m_loadRegisterIndex(loadRegisterIndex)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_propertyRegisterIndex;
    ByteCodeRegisterIndex m_loadRegisterIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("set object r%u[r%u] <- r%u", m_objectRegisterIndex, m_propertyRegisterIndex, m_loadRegisterIndex);
    }
#endif
};

class SetTypedArrayObjectOperation : public SetObjectOperation {
};
COMPILE_ASSERT(sizeof(SetTypedArrayObjectOperation) == sizeof(SetObjectOperation), "");

#define DECLARE_SPECIALIZED_TYPEDARRAY_BYTECODE(name)                        \
    class Get##name##ArrayObject : public GetObject {                        \
    };                                                                       \
    COMPILE_ASSERT(sizeof(Get##name##ArrayObject) == sizeof(GetObject), ""); \
    class Set##name##ArrayObjectOperation : public SetObjectOperation {      \
    };                                                                       \
    COMPILE_ASSERT(sizeof(Set##name##ArrayObjectOperation) == sizeof(SetObjectOperation), "");

FOR_EACH_SPECIALIZED_TYPEDARRAY_TYPE(DECLARE_SPECIALIZED_TYPEDARRAY_BYTECODE)
#undef DECLARE_SPECIALIZED_TYPEDARRAY_BYTECODE

class ObjectDefineOwnPropertyOperation : public ByteCode {
public:
    ObjectDefineOwnPropertyOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const size_t propertyRegisterIndex, const size_t loadRegisterIndex, ObjectPropertyDescriptor::PresentAttribute presentAttribute, bool redefineFunctionOrClassName)
        : ByteCode(Opcode::ObjectDefineOwnPropertyOperationOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_propertyRegisterIndex(propertyRegisterIndex)
        , m_loadRegisterIndex(loadRegisterIndex)
        , m_presentAttribute(presentAttribute)
        , m_redefineFunctionOrClassName(redefineFunctionOrClassName)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_propertyRegisterIndex;
    ByteCodeRegisterIndex m_loadRegisterIndex;
    ObjectPropertyDescriptor::PresentAttribute m_presentAttribute : 8;
    bool m_redefineFunctionOrClassName : 1;
#ifndef NDEBUG

    void dump()
    {
        printf("object define own property r%u[r%u] <- r%u", m_objectRegisterIndex, m_propertyRegisterIndex, m_loadRegisterIndex);
    }
#endif
};

BYTECODE_SIZE_CHECK_IN_32BIT(ObjectDefineOwnPropertyOperation, sizeof(size_t) * 3);

class ObjectDefineOwnPropertyWithNameOperation : public ByteCode {
public:
    ObjectDefineOwnPropertyWithNameOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, AtomicString propertyName, const size_t loadRegisterIndex, ObjectPropertyDescriptor::PresentAttribute presentAttribute)
        : ByteCode(Opcode::ObjectDefineOwnPropertyWithNameOperationOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_loadRegisterIndex(loadRegisterIndex)
        , m_propertyName(propertyName)
        , m_presentAttribute(presentAttribute)
        , m_missCount(0)
        , m_inlineCachedStructureBefore(nullptr)
        , m_inlineCachedStructureAfter(nullptr)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex : REGISTER_INDEX_IN_BIT;
    ByteCodeRegisterIndex m_loadRegisterIndex : REGISTER_INDEX_IN_BIT;
    AtomicString m_propertyName;
    ObjectPropertyDescriptor::PresentAttribute m_presentAttribute : 8;
    size_t m_missCount : 4;
    ObjectStructure* m_inlineCachedStructureBefore;
    ObjectStructure* m_inlineCachedStructureAfter;

#ifndef NDEBUG
    void dump()
    {
        printf("object define own property with name r%u.%s <- r%u", m_objectRegisterIndex, m_propertyName.string()->toUTF8StringData().data(), m_loadRegisterIndex);
    }
#endif
};

BYTECODE_SIZE_CHECK_IN_32BIT(ObjectDefineOwnPropertyWithNameOperation, sizeof(size_t) * 6);

#define ARRAY_DEFINE_OPERATION_MERGE_COUNT 8

class ArrayDefineOwnPropertyOperation : public ByteCode {
public:
    ArrayDefineOwnPropertyOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const uint32_t baseIndex, uint8_t count)
        : ByteCode(Opcode::ArrayDefineOwnPropertyOperationOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_count(count)
        , m_baseIndex(baseIndex)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex : REGISTER_INDEX_IN_BIT;
    uint8_t m_count : 8;
    uint32_t m_baseIndex;
    ByteCodeRegisterIndex m_loadRegisterIndexs[ARRAY_DEFINE_OPERATION_MERGE_COUNT];

#ifndef NDEBUG
    void dump()
    {
        printf("array define own property r%u[%u - %u] <- ", m_objectRegisterIndex, m_baseIndex, (m_baseIndex + m_count));
        for (int i = 0; i < m_count; i++) {
            if (m_loadRegisterIndexs[i] == REGISTER_LIMIT) {
                printf(", ");
            } else {
                printf("r%u, ", m_loadRegisterIndexs[i]);
            }
        }
    }
#endif
};

class ArrayDefineOwnPropertyBySpreadElementOperation : public ByteCode {
public:
    ArrayDefineOwnPropertyBySpreadElementOperation(const ByteCodeLOC& loc, const size_t objectRegisterIndex, uint8_t count)
        : ByteCode(Opcode::ArrayDefineOwnPropertyBySpreadElementOperationOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_count(count)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex : REGISTER_INDEX_IN_BIT;
    uint8_t m_count : 8;
    ByteCodeRegisterIndex m_loadRegisterIndexs[ARRAY_DEFINE_OPERATION_MERGE_COUNT];

#ifndef NDEBUG
    void dump()
    {
        printf("array define own property by spread element r%u[ - ] <- ", m_objectRegisterIndex);
        for (int i = 0; i < m_count; i++) {
            if (m_loadRegisterIndexs[i] == REGISTER_LIMIT) {
                printf(", ");
            } else {
                printf("r%u, ", m_loadRegisterIndexs[i]);
            }
        }
    }
#endif
};

using GetObjectInlineCacheStructure = CompressiblePointer<ObjectStructure>;

struct GetObjectInlineCacheData {
    GetObjectInlineCacheData()
    {
        m_cachedhiddenClassChain = nullptr;
        m_alwaysOne = 1;
        m_cachedhiddenClassChainLength = 0;
        m_isPlainDataProperty = false;
        m_cachedIndex = 0;
    }

    static constexpr size_t CachedIndexMax = std::numeric_limits<uint16_t>::max();
    static constexpr size_t MaxCacheMissCount = 32;
    static constexpr size_t MinCacheFillCount = 2;
    static constexpr size_t MaxCacheCount = 24;

    CompressiblePointer<GetObjectInlineCacheStructure> m_cachedhiddenClassChain;
    uint32_t m_alwaysOne : 1;
    uint32_t m_isPlainDataProperty : 1;
    // 14bits of storage is enough (max value 16383)
    // inlineCacheProtoTraverseMaxCount (depth cap) is only 12
    uint32_t m_cachedhiddenClassChainLength : 14;
    uint32_t m_cachedIndex : 16;
};

typedef Vector<GetObjectInlineCacheData, CompressiblePointerAllocator<GetObjectInlineCacheData>, ComputeReservedCapacityFunctionWithLog2<>> GetObjectInlineCacheDataVector;

struct GetObjectInlineCacheComplexCaseData {
    void clear()
    {
        for (auto& item : m_cache) {
            GC_FREE(item.m_cachedhiddenClassChain.get().unwrap());
        }
        m_cache.clear();
    }

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    void clearWithBase(uintptr_t base)
    {
        for (auto& item : m_cache) {
            GC_FREE(item.m_cachedhiddenClassChain.getWithBase(base).unwrap());
        }
        m_cache.clear();
    }
#endif

    GetObjectInlineCacheComplexCaseData(ObjectStructurePropertyName propertyName)
        : m_propertyName(propertyName)
    {
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    GetObjectInlineCacheDataVector m_cache;

    ObjectStructurePropertyName m_propertyName;
};

struct GetObjectInlineCacheSimpleCaseData : public gc {
    GetObjectInlineCacheSimpleCaseData(ObjectStructurePropertyName propertyName)
        : m_propertyName(propertyName)
    {
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    static constexpr size_t inlineBufferSize = 8;

    GetObjectInlineCacheStructure m_cachedStructures[inlineBufferSize];
    GetObjectInlineCacheStructure m_cachedProtoStructures[inlineBufferSize];
    uint8_t m_cachedIndexes[inlineBufferSize];
    CompressibleObjectStructurePropertyName m_propertyName;
};

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
static_assert(sizeof(GetObjectInlineCacheData) == 8, "Complex get-cache entries must use four-byte slots");
static_assert(sizeof(GetObjectInlineCacheSimpleCaseData) == 76, "Simple get caches must keep compact structure arrays");
#endif

struct TypedArrayLengthInlineCache : public gc {
    ObjectStructure* m_receiverStructure;
    ObjectStructure* m_prototypeStructure;
    ObjectStructure* m_holderStructure;
    JSGetterSetter* m_accessor;
    size_t m_index;
};

class GetObjectPreComputedCase : public ByteCode {
public:
    // [object] -> [value]
    GetObjectPreComputedCase(const ByteCodeLOC& loc, const size_t objectRegisterIndex, const size_t storeRegisterIndex, ObjectStructurePropertyName propertyName)
        : ByteCode(Opcode::GetObjectPreComputedCaseOpcode, loc)
        , m_inlineCacheMode(None)
        , m_isLength(propertyName.plainString()->equals("length"))
        , m_inlineCacheProtoTraverseMaxIndex(0)
        , m_cacheMissCount(0)
        , m_propertyName(propertyName)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_storeRegisterIndex(storeRegisterIndex)
    {
    }

    bool hasInlineCache() const
    {
        return m_inlineCacheMode != None;
    }

    static constexpr size_t inlineCacheProtoTraverseMaxCount = 12;

    enum GetInlineCacheMode ENSURE_ENUM_UNSIGNED {
        None,
        Simple,
        Complex,
        TypedArrayLength
    };

    GetInlineCacheMode m_inlineCacheMode : 2;
    bool m_isLength : 1;
    unsigned char m_inlineCacheProtoTraverseMaxIndex : 8;
    size_t m_cacheMissCount : 16;
    union {
        GetObjectInlineCacheSimpleCaseData* m_simpleInlineCache;
        GetObjectInlineCacheComplexCaseData* m_complexInlineCache;
        TypedArrayLengthInlineCache* m_typedArrayLengthInlineCache;
        ObjectStructurePropertyName m_propertyName;
    };

    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_storeRegisterIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("get object r%u <- r%u.%s", m_storeRegisterIndex, m_objectRegisterIndex, m_propertyName.plainString()->toUTF8StringData().data());
    }
#endif
};

// Simple-tier dispatch tag for callsites with at most 2 live cache entries. Its handler probes
// slots 0 and 1 with compile-time-constant indices: no loop counter, no bound check, no
// per-iteration addressing (both structure arrays become immediate-offset loads), and a separate
// branch-predictor entry per slot instead of one shared loop-back branch. Entries fill
// m_cachedStructures[] in order (0, 1, 2, ...), so the live entry count is known whenever the
// slow path inserts one and it retags the callsite -- see the retag at the end of
// `InterpreterSlowPath::getObjectPrecomputedCaseOperation`'s Simple branch. One tag covers both
// live counts 1 and 2: a 1-entry site has nullptr in slot 1, which never matches a real
// structure, so probing it is a guaranteed miss rather than a separate opcode. Sites with more
// than 2 entries (and the full-buffer shift case) stay on the generic rolled-loop opcode below.
// Runtime-retagged only, same convention as Length/Complex -- same-size requirement applies,
// see COMPILE_ASSERT.
class GetObjectPreComputedCaseSimpleInlineCache2 : public GetObjectPreComputedCase {
public:
};

class GetObjectPreComputedCaseSimpleInlineCache : public GetObjectPreComputedCase {
public:
};

COMPILE_ASSERT(sizeof(GetObjectPreComputedCaseSimpleInlineCache) == sizeof(GetObjectPreComputedCase), "");
COMPILE_ASSERT(sizeof(GetObjectPreComputedCaseSimpleInlineCache2) == sizeof(GetObjectPreComputedCase), "");

// The specialized length handlers only retag existing property bytecode.
class GetObjectPreComputedCaseLength : public GetObjectPreComputedCase {
};
COMPILE_ASSERT(sizeof(GetObjectPreComputedCaseLength) == sizeof(GetObjectPreComputedCase), "");

class GetObjectPreComputedCaseLengthArray : public GetObjectPreComputedCase {
};
COMPILE_ASSERT(sizeof(GetObjectPreComputedCaseLengthArray) == sizeof(GetObjectPreComputedCase), "");

class GetObjectPreComputedCaseLengthTypedArray : public GetObjectPreComputedCase {
};
COMPILE_ASSERT(sizeof(GetObjectPreComputedCaseLengthTypedArray) == sizeof(GetObjectPreComputedCase), "");

class GetObjectPreComputedCaseLengthString : public GetObjectPreComputedCase {
};
COMPILE_ASSERT(sizeof(GetObjectPreComputedCaseLengthString) == sizeof(GetObjectPreComputedCase), "");

// Dedicated dispatch tag for Complex-tier callsites: lets the main interpreter loop check
// the Complex cache's MRU front entry (index 0 -- insertion is always at the front) directly,
// inline, without a function call into the slow path. Falls back to the slow path (which still
// does its full linear scan across all entries) on a front-entry miss. Runtime-retagged only,
// same convention as Simple/Length above.
class GetObjectPreComputedCaseComplexInlineCache : public GetObjectPreComputedCase {
public:
};

COMPILE_ASSERT(sizeof(GetObjectPreComputedCaseComplexInlineCache) == sizeof(GetObjectPreComputedCase), "");

struct SetObjectInlineCacheData {
    SetObjectInlineCacheData()
    {
        m_cachedHiddenClass = nullptr;
        m_alwaysOne = 1;
        m_cachedIndex = m_cachedhiddenClassChainLength = 0;
        m_isPlainDataProperty = true;
    }

    static constexpr size_t CachedIndexMax = std::numeric_limits<uint16_t>::max();
    static constexpr size_t MaxCacheMissCount = 32;
    static constexpr size_t MinCacheFillCount = 2;
    static constexpr size_t MaxCacheCount = 24;

    union {
        ObjectStructure** m_cachedHiddenClassChainData;
        ObjectStructure* m_cachedHiddenClass;
    };
    // false for a found-but-non-plain-data-or-non-writable own property (accessor, native
    // getter/setter data property, or readonly) -- cachedIndex is still a real index in that
    // case (this is always the "own property write" case, never a brand-new-property
    // transition), but the write must go through Object::setOwnPropertyThrowsExceptionWhenStrictMode
    // (which dispatches correctly by kind) instead of the direct m_values[] write.
    uint32_t m_alwaysOne : 1;
    uint32_t m_isPlainDataProperty : 1;
    // 14bits of storage is enough (max value 16383)
    // inlineCacheProtoTraverseMaxCount (depth cap) is only 12
    uint32_t m_cachedhiddenClassChainLength : 14;
    uint32_t m_cachedIndex : 16;
};

typedef Vector<SetObjectInlineCacheData, GCUtil::gc_malloc_allocator<SetObjectInlineCacheData>, ComputeReservedCapacityFunctionWithLog2<>> SetObjectInlineCacheDataVector;

struct SetObjectInlineCache {
    void clear(bool hasChainBuffers)
    {
        if (hasChainBuffers) {
            for (auto& item : m_cache) {
                GC_FREE(item.m_cachedHiddenClassChainData);
            }
        }
        m_cache.clear();
    }

    SetObjectInlineCache()
    {
    }

    SetObjectInlineCacheDataVector m_cache;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
};

class SetObjectPreComputedCase : public ByteCode {
public:
    SetObjectPreComputedCase(const ByteCodeLOC& loc, const size_t objectRegisterIndex, ObjectStructurePropertyName propertyName, const size_t loadRegisterIndex)
        : ByteCode(Opcode::SetObjectPreComputedCaseOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_loadRegisterIndex(loadRegisterIndex)
        , m_propertyName(propertyName)
        , m_inlineCache(nullptr)
        , m_isLength(propertyName.plainString()->equals("length"))
        , m_inlineCacheProtoTraverseMaxIndex(0)
        , m_missCount(0)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_loadRegisterIndex;
    ObjectStructurePropertyName m_propertyName;
    SetObjectInlineCache* m_inlineCache;

    static constexpr size_t inlineCacheProtoTraverseMaxCount = 12;

    bool m_isLength : 1;
    unsigned char m_inlineCacheProtoTraverseMaxIndex : 8;
    uint16_t m_missCount : 16;
#ifndef NDEBUG
    void dump()
    {
        printf("set object r%u.%s <- r%u", m_objectRegisterIndex, m_propertyName.plainString()->toUTF8StringData().data(), m_loadRegisterIndex);
    }
#endif
};

class SetObjectPreComputedCaseSimpleInlineCache : public SetObjectPreComputedCase {
public:
};

COMPILE_ASSERT(sizeof(SetObjectPreComputedCaseSimpleInlineCache) == sizeof(SetObjectPreComputedCase), "");

// Dedicated dispatch tag for Set callsites whose cache requires prototype-chain verification
// (own-property writes are covered by the Simple opcode above; this covers everything that
// needs `m_inlineCacheProtoTraverseMaxIndex > 0` -- both a data property found deeper than the
// receiver itself and, far more commonly, a brand-new own property transition, which walks the
// receiver's prototype chain just to confirm none of it changed shape, not to find where to
// write). Lets the main interpreter loop check the cache's MRU front entry (index 0 -- insertion
// is always at the front) directly, inline, without a function call into the slow path. A
// front-entry miss defers to the unchanged slow path, which still does its full linear scan.
// Runtime-retagged only, same convention as Get's Simple/Length/Complex opcodes above.
class SetObjectPreComputedCaseComplexInlineCache : public SetObjectPreComputedCase {
public:
};

COMPILE_ASSERT(sizeof(SetObjectPreComputedCaseComplexInlineCache) == sizeof(SetObjectPreComputedCase), "");

class GetGlobalVariable : public ByteCode {
public:
    GetGlobalVariable(const ByteCodeLOC& loc, const size_t registerIndex, GlobalVariableAccessCacheItem* slot, Opcode opcode = GetGlobalVariableOpcode)
        : ByteCode(opcode, loc)
        , m_registerIndex(registerIndex)
        , m_slot(slot)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    GlobalVariableAccessCacheItem* m_slot;

#ifndef NDEBUG
    void dump();
#endif
};

class TypeofGlobalVariable : public GetGlobalVariable {
public:
    TypeofGlobalVariable(const ByteCodeLOC& loc, const size_t registerIndex, GlobalVariableAccessCacheItem* slot)
        : GetGlobalVariable(loc, registerIndex, slot, TypeofGlobalVariableOpcode)
    {
    }

#ifndef NDEBUG
    void dump();
#endif
};

class SetGlobalVariable : public ByteCode {
public:
    SetGlobalVariable(const ByteCodeLOC& loc, const size_t registerIndex, GlobalVariableAccessCacheItem* slot)
        : ByteCode(Opcode::SetGlobalVariableOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_slot(slot)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    GlobalVariableAccessCacheItem* m_slot;

#ifndef NDEBUG
    void dump();
#endif
};

class InitializeGlobalVariable : public ByteCode {
public:
    InitializeGlobalVariable(const ByteCodeLOC& loc, const size_t registerIndex, AtomicString variableName)
        : ByteCode(Opcode::InitializeGlobalVariableOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_variableName(variableName)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    AtomicString m_variableName;

#ifndef NDEBUG
    void dump()
    {
        printf("initialize global variable %s <- r%u", m_variableName.string()->toUTF8StringData().data(), m_registerIndex);
    }
#endif
};

class Move : public ByteCode {
public:
    Move(const ByteCodeLOC& loc, const size_t registerIndex0, const size_t registerIndex1) // 1 <= 0
        : ByteCode(Opcode::MoveOpcode, loc)
        , m_registerIndex0(registerIndex0)
        , m_registerIndex1(registerIndex1)
    {
    }

    ByteCodeRegisterIndex m_registerIndex0;
    ByteCodeRegisterIndex m_registerIndex1;

#ifndef NDEBUG
    void dump()
    {
        printf("mov r%u <- r%u", m_registerIndex1, m_registerIndex0);
    }
#endif
};

class ToNumber : public ByteCode {
public:
    ToNumber(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex)
        : ByteCode(Opcode::ToNumberOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_dstIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("to number r%u <- r%u", m_dstIndex, m_srcIndex);
    }
#endif
};

class ToPropertyKey : public ByteCode {
public:
    ToPropertyKey(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex)
        : ByteCode(Opcode::ToPropertyKeyOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_dstIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("to property key r%u <- r%u", m_dstIndex, m_srcIndex);
    }
#endif
};

class Increment : public ByteCode {
public:
    // prefix (++i): storeIndex is REGISTER_LIMIT ("absent"), dstIndex gets the incremented value directly.
    // postfix (i++, was ToNumericIncrement): dstIndex gets the numeric-converted *original* value (the
    // expression's result), storeIndex gets the incremented value (to be stored back into the variable).
    Increment(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex)
        : ByteCode(Opcode::IncrementOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_storeIndex(REGISTER_LIMIT)
        , m_dstIndex(dstIndex)
    {
    }

    Increment(const ByteCodeLOC& loc, const size_t srcIndex, const size_t storeIndex, const size_t dstIndex)
        : ByteCode(Opcode::IncrementOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_storeIndex(storeIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_storeIndex;
    ByteCodeRegisterIndex m_dstIndex;

#ifndef NDEBUG
    void dump()
    {
        if (m_storeIndex == REGISTER_LIMIT) {
            printf("increment r%u <- r%u", m_dstIndex, m_srcIndex);
        } else {
            printf("to numeric increment(r%u) -> r%u, r%u", m_srcIndex, m_storeIndex, m_dstIndex);
        }
    }
#endif
};

class Decrement : public ByteCode {
public:
    // see Increment -- same prefix/postfix merge, REGISTER_LIMIT sentinel for "no postfix store".
    Decrement(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex)
        : ByteCode(Opcode::DecrementOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_storeIndex(REGISTER_LIMIT)
        , m_dstIndex(dstIndex)
    {
    }

    Decrement(const ByteCodeLOC& loc, const size_t srcIndex, const size_t storeIndex, const size_t dstIndex)
        : ByteCode(Opcode::DecrementOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_storeIndex(storeIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_storeIndex;
    ByteCodeRegisterIndex m_dstIndex;

#ifndef NDEBUG
    void dump()
    {
        if (m_storeIndex == REGISTER_LIMIT) {
            printf("decrement r%u <- r%u", m_dstIndex, m_srcIndex);
        } else {
            printf("to numeric decrement(r%u) -> r%u, r%u", m_srcIndex, m_storeIndex, m_dstIndex);
        }
    }
#endif
};

class UnaryMinus : public ByteCode {
public:
    UnaryMinus(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex)
        : ByteCode(Opcode::UnaryMinusOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_dstIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("unary minus r%u <- r%u", m_dstIndex, m_srcIndex);
    }
#endif
};

class UnaryNot : public ByteCode {
public:
    UnaryNot(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex)
        : ByteCode(Opcode::UnaryNotOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_dstIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("unary not r%u <- r%u", m_dstIndex, m_srcIndex);
    }
#endif
};

class UnaryBitwiseNot : public ByteCode {
public:
    UnaryBitwiseNot(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex)
        : ByteCode(Opcode::UnaryBitwiseNotOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_dstIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("unary bitwise not r%u <- r%u", m_dstIndex, m_srcIndex);
    }
#endif
};

enum class TypeofKind : uint8_t {
    Number,
    String,
    Undefined,
    Object,
    Function,
    Boolean,
    Symbol,
    BigInt,
    Count
};

const char* typeofKindName(TypeofKind kind);

class TypeofIs : public ByteCode {
public:
    TypeofIs(const ByteCodeLOC& loc, ByteCodeRegisterIndex src, ByteCodeRegisterIndex dst, TypeofKind kind, bool negate)
        : ByteCode(TypeofIsOpcode, loc)
        , m_srcIndex(src)
        , m_dstIndex(dst)
        , m_kind(kind)
        , m_negate(negate)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_dstIndex;
    TypeofKind m_kind;
    bool m_negate;

#ifndef NDEBUG
    void dump()
    {
        printf("r%u <- typeof r%u %s %s", m_dstIndex, m_srcIndex, m_negate ? "!=" : "==", typeofKindName(m_kind));
    }
#endif
};

class UnaryTypeof : public ByteCode {
public:
    UnaryTypeof(const ByteCodeLOC& loc, const size_t srcIndex, const size_t dstIndex, AtomicString name)
        : ByteCode(Opcode::UnaryTypeofOpcode, loc)
        , m_srcIndex(srcIndex)
        , m_dstIndex(dstIndex)
        , m_id(name)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    ByteCodeRegisterIndex m_dstIndex;
    AtomicString m_id;

#ifndef NDEBUG
    void dump()
    {
        printf("unary typeof r%u <- r%u", m_dstIndex, m_srcIndex);
    }
#endif
};

class UnaryDelete : public ByteCode {
public:
    UnaryDelete(const ByteCodeLOC& loc, const size_t srcIndex0, const size_t srcIndex1, const size_t dstIndex, AtomicString name, bool hasSuperExpression)
        : ByteCode(Opcode::UnaryDeleteOpcode, loc)
        , m_hasSuperExpression(hasSuperExpression)
        , m_srcIndex0(srcIndex0)
        , m_srcIndex1(srcIndex1)
        , m_dstIndex(dstIndex)
        , m_id(name)
    {
    }
    bool m_hasSuperExpression;
    ByteCodeRegisterIndex m_srcIndex0;
    ByteCodeRegisterIndex m_srcIndex1;
    ByteCodeRegisterIndex m_dstIndex;
    AtomicString m_id;

#ifndef NDEBUG
    void dump()
    {
        printf("unary delete r%u <- r%u r%u %s", m_dstIndex, m_srcIndex0, m_srcIndex1, m_id.string()->toUTF8StringData().data());
    }
#endif
};

class TemplateOperation : public ByteCode {
public:
    enum Stage ENSURE_ENUM_UNSIGNED {
        LegacyConcat,
        Finalize,
        PrepareSubstitution
    };

    static constexpr size_t kMaxTemplateRegisterCount = 8;

    TemplateOperation(const ByteCodeLOC& loc, const size_t substitutionIndex)
        : ByteCode(Opcode::TemplateOperationOpcode, loc)
        , m_stage(PrepareSubstitution)
        , m_substitutionIndex(substitutionIndex)
    {
    }

    TemplateOperation(const ByteCodeLOC& loc, const size_t src0Index, const size_t src1Index, const size_t dstIndex)
        : ByteCode(Opcode::TemplateOperationOpcode, loc)
        , m_stage(LegacyConcat)
        , m_src0Index(src0Index)
        , m_src1Index(src1Index)
        , m_dstIndex(dstIndex)
    {
    }

    TemplateOperation(const ByteCodeLOC& loc, const size_t srcStartRegisterIndex, const size_t count, const size_t dstRegisterIndex, Stage stage)
        : ByteCode(Opcode::TemplateOperationOpcode, loc)
        , m_stage(stage)
        , m_srcStartRegisterIndex(srcStartRegisterIndex)
        , m_count(count)
        , m_dstRegisterIndex(dstRegisterIndex)
    {
        ASSERT(stage == Finalize);
    }

    Stage m_stage;
    union {
        ByteCodeRegisterIndex m_substitutionIndex;
        struct {
            ByteCodeRegisterIndex m_src0Index;
            ByteCodeRegisterIndex m_src1Index;
            ByteCodeRegisterIndex m_dstIndex;
        };
        struct {
            ByteCodeRegisterIndex m_srcStartRegisterIndex;
            size_t m_count;
            ByteCodeRegisterIndex m_dstRegisterIndex;
        };
    };

#ifndef NDEBUG
    void dump()
    {
        if (m_stage == LegacyConcat) {
            printf("template operation(+) r%u <- r%u + r%u", m_dstIndex, m_src0Index, m_src1Index);
        } else if (m_stage == PrepareSubstitution) {
            printf("template operation(prepare substitution) r%u", m_substitutionIndex);
        } else {
            printf("template operation(finalize) r%u <- r%u count:%zu", m_dstRegisterIndex, m_srcStartRegisterIndex, m_count);
        }
    }
#endif
};

class Jump : public ByteCode {
public:
    Jump(const ByteCodeLOC& loc, size_t pos = SIZE_MAX)
        : ByteCode(Opcode::JumpOpcode, loc)
        , m_jumpPosition(pos)
    {
    }

    explicit Jump(Opcode code, const ByteCodeLOC& loc, size_t jumpPosition)
        : ByteCode(code, loc)
        , m_jumpPosition(jumpPosition)
    {
    }

    size_t m_jumpPosition;

#ifndef NDEBUG
    void dump()
    {
        printf("jump %zu", dumpJumpPosition(m_jumpPosition));
    }
#endif
};

// `switch` whose case tests are all int32 literals packed in a dense range.
// The jump target table is stored as tail data right behind the bytecode: the
// target for `m_min + i` sits at index i, and every slot no case claimed holds
// m_defaultPosition, so one bounds check is the whole dispatch.
class SwitchOnInt32 : public ByteCode {
public:
    SwitchOnInt32(const ByteCodeLOC& loc, const size_t discriminantIndex, int32_t min, uint32_t entryCount)
        : ByteCode(Opcode::SwitchOnInt32Opcode, loc)
        , m_discriminantIndex(discriminantIndex)
        , m_min(min)
        , m_entryCount(entryCount)
        , m_defaultPosition(SIZE_MAX)
    {
    }

    ByteCodeRegisterIndex m_discriminantIndex;
    int32_t m_min;
    uint32_t m_entryCount;
    size_t m_defaultPosition;

    size_t* table() { return reinterpret_cast<size_t*>(this + 1); }
    const size_t* table() const { return reinterpret_cast<const size_t*>(this + 1); }
    size_t tailDataLength() const { return m_entryCount * sizeof(size_t); }

#ifndef NDEBUG
    void dump()
    {
        printf("switch on int32 r%u in [%d, %d] (default %zu)", m_discriminantIndex, (int)m_min,
               (int)(m_min + (int64_t)m_entryCount - 1), dumpJumpPosition(m_defaultPosition));
    }
#endif
};

struct SwitchOnValueEntry {
    size_t m_position;
    Value m_key;
    // one of SwitchOnValue::KeyKind
    uint32_t m_keyKind;
};

// `switch` whose case tests are all literals but do not form a dense int32
// range - string cases, sparse or non-integral numbers, or a mix of those. The
// lookup table is an open addressed hash map stored as tail data; m_capacity is
// a power of two and always leaves at least one free slot, so probing ends.
class SwitchOnValue : public ByteCode {
public:
    enum KeyKind : uint32_t {
        KeyKindEmpty = 0,
        KeyKindInt32,
        KeyKindDouble,
        KeyKindString,
        KeyKindFalse,
        KeyKindTrue,
        KeyKindNull,
        KeyKindUndefined,
        // no literal case test can ever be strict-equal to such a discriminant
        KeyKindUnsupported,
    };

    SwitchOnValue(const ByteCodeLOC& loc, const size_t discriminantIndex, uint32_t capacity)
        : ByteCode(Opcode::SwitchOnValueOpcode, loc)
        , m_discriminantIndex(discriminantIndex)
        , m_capacity(capacity)
        , m_defaultPosition(SIZE_MAX)
    {
    }

    ByteCodeRegisterIndex m_discriminantIndex;
    uint32_t m_capacity;
    size_t m_defaultPosition;

    SwitchOnValueEntry* table() { return reinterpret_cast<SwitchOnValueEntry*>(this + 1); }
    const SwitchOnValueEntry* table() const { return reinterpret_cast<const SwitchOnValueEntry*>(this + 1); }
    size_t tailDataLength() const { return m_capacity * sizeof(SwitchOnValueEntry); }

    // rewrites `key` into the canonical form the generator and the interpreter
    // agree on: a double that is exactly an int32 - and -0, which is
    // strict-equal to 0 - becomes an int32
    static KeyKind classifyKey(Value& key);
    static uint32_t hashKey(KeyKind kind, const Value& key);
    static bool keyEquals(KeyKind kind, const Value& a, const Value& b);
    // SIZE_MAX when the discriminant matches no case
    size_t find(const Value& discriminant) const;
    // fills a free slot and returns its index, or SIZE_MAX when an equal key is
    // already present (a duplicate case test, which is unreachable)
    size_t insert(KeyKind kind, const Value& key);

#ifndef NDEBUG
    void dump();
#endif
};

class ControlFlowRecord {
    friend class InterpreterSlowPath;

public:
    enum ControlFlowReason {
        NeedsReturn,
        NeedsJump,
        NeedsThrow,
#if defined(ENABLE_TCO)
        NeedsRecursion,
#endif
    };

    ControlFlowRecord(const ControlFlowReason& reason = NeedsReturn, const Value& value = Value(), size_t count = 0, size_t outerLimitCount = SIZE_MAX)
        : m_reason(reason)
        , m_value(value)
        , m_count(count)
        , m_outerLimitCount(outerLimitCount)
    {
    }

    ControlFlowRecord(const ControlFlowReason& reason, const size_t value, size_t count = 0, size_t outerLimitCount = SIZE_MAX)
        : m_reason(reason)
        , m_value()
        , m_count(count)
        , m_outerLimitCount(outerLimitCount)
    {
        m_wordValue = value;
    }

    const ControlFlowReason& reason()
    {
        return m_reason;
    }

    const Value& value()
    {
        return m_value;
    }

    void setValue(const Value& value)
    {
        m_value = value;
    }

    const size_t& wordValue()
    {
        return m_wordValue;
    }

    void setWordValue(const size_t value)
    {
        m_wordValue = value;
    }

    size_t count()
    {
        return m_count;
    }

    size_t outerLimitCount()
    {
        return m_outerLimitCount;
    }

private:
    ControlFlowReason m_reason;
    union {
        Value m_value;
        size_t m_wordValue;
        size_t m_calleeIndex;
    };
    // m_count is for saving tryStatementScopeCount of the context which contains
    // the occurrence(departure point) of this controlflow (e.g. break;)
    size_t m_count;
    // m_outerLimitCount is for saving tryStatementScopeCount of the context which contains
    // the destination of this controlflow
    size_t m_outerLimitCount;
};

class JumpFlowRecord {
public:
    JumpFlowRecord(const size_t value, size_t count = 0, size_t outerLimitCount = SIZE_MAX)
        : m_wordValue(value)
        , m_count(count)
        , m_outerLimitCount(outerLimitCount)
    {
    }

    MAKE_STACK_ALLOCATED();

    ControlFlowRecord createControlFlowRecord()
    {
        return ControlFlowRecord(ControlFlowRecord::NeedsJump, m_wordValue, m_count, m_outerLimitCount);
    }

    size_t m_wordValue;
    size_t m_count;
    size_t m_outerLimitCount;
};

class JumpComplexCase : public ByteCode {
public:
    JumpComplexCase(size_t recordIndex)
        : ByteCode(Opcode::JumpComplexCaseOpcode, ByteCodeLOC(SIZE_MAX))
        , m_recordIndex(recordIndex)
    {
    }

    size_t m_recordIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("jump complex");
    }
#endif
};

COMPILE_ASSERT(sizeof(Jump) == sizeof(JumpComplexCase), "");

class JumpIfBoolean : public Jump {
public:
    // shouldNegate == false: jump if r(registerIndex).toBoolean() is true (was JumpIfTrue)
    // shouldNegate == true: jump if r(registerIndex).toBoolean() is false (was JumpIfFalse)
    JumpIfBoolean(const ByteCodeLOC& loc, bool shouldNegate, const size_t registerIndex)
        : Jump(Opcode::JumpIfBooleanOpcode, loc, SIZE_MAX)
        , m_shouldNegate(shouldNegate)
        , m_registerIndex(registerIndex)
    {
    }

    JumpIfBoolean(const ByteCodeLOC& loc, bool shouldNegate, const size_t registerIndex, size_t pos)
        : Jump(Opcode::JumpIfBooleanOpcode, loc, pos)
        , m_shouldNegate(shouldNegate)
        , m_registerIndex(registerIndex)
    {
    }

    bool m_shouldNegate;
    ByteCodeRegisterIndex m_registerIndex;

#ifndef NDEBUG
    void dump()
    {
        if (m_shouldNegate) {
            printf("jump if r%u is false -> %zu", m_registerIndex, dumpJumpPosition(m_jumpPosition));
        } else {
            printf("jump if r%u is true -> %zu", m_registerIndex, dumpJumpPosition(m_jumpPosition));
        }
    }
#endif
};

class JumpIfUndefinedOrNull : public Jump {
public:
    JumpIfUndefinedOrNull(const ByteCodeLOC& loc, bool shouldNegate, const size_t registerIndex)
        : Jump(Opcode::JumpIfUndefinedOrNullOpcode, loc, SIZE_MAX)
        , m_shouldNegate(shouldNegate)
        , m_registerIndex(registerIndex)
    {
    }

    JumpIfUndefinedOrNull(const ByteCodeLOC& loc, bool shouldNegate, const size_t registerIndex, size_t pos)
        : Jump(Opcode::JumpIfUndefinedOrNullOpcode, loc, pos)
        , m_shouldNegate(shouldNegate)
        , m_registerIndex(registerIndex)
    {
    }

    bool m_shouldNegate; // condition should meet NOT undefined NOR null
    ByteCodeRegisterIndex m_registerIndex;

#ifndef NDEBUG
    void dump()
    {
        if (m_shouldNegate) {
            printf("jump if r%u is not undefined nor null -> %zu", m_registerIndex, dumpJumpPosition(m_jumpPosition));
        } else {
            printf("jump if r%u is undefined or null -> %zu", m_registerIndex, dumpJumpPosition(m_jumpPosition));
        }
    }
#endif
};

class JumpIfNotFulfilled : public Jump {
public:
    // compare if left value is less than (or equal) right value
    JumpIfNotFulfilled(const ByteCodeLOC& loc, const size_t leftIndex, const size_t rightIndex, bool containEqual, bool switched)
        : Jump(Opcode::JumpIfNotFulfilledOpcode, loc, SIZE_MAX)
        , m_leftIndex(leftIndex)
        , m_rightIndex(rightIndex)
        , m_containEqual(containEqual)
        , m_switched(switched)
    {
    }

    ByteCodeRegisterIndex m_leftIndex;
    ByteCodeRegisterIndex m_rightIndex;
    bool m_containEqual; // include equal condition
    bool m_switched; // left and right operands are switched

#ifndef NDEBUG
    void dump()
    {
        char* op;
        if (m_switched) {
            if (m_containEqual) {
                op = (char*)"greater than or equal";
            } else {
                op = (char*)"greater than";
            }
        } else {
            if (m_containEqual) {
                op = (char*)"less than or equal";
            } else {
                op = (char*)"less than";
            }
        }
        printf("jump if r%u is not %s r%u -> %zu", m_leftIndex, op, m_rightIndex, dumpJumpPosition(m_jumpPosition));
    }
#endif
};

class JumpIfTypeof : public Jump {
public:
    JumpIfTypeof(const ByteCodeLOC& loc, ByteCodeRegisterIndex src, TypeofKind kind, bool jumpIfMatch)
        : Jump(JumpIfTypeofOpcode, loc, SIZE_MAX)
        , m_srcIndex(src)
        , m_kind(kind)
        , m_jumpIfMatch(jumpIfMatch)
    {
    }

    ByteCodeRegisterIndex m_srcIndex;
    TypeofKind m_kind;
    bool m_jumpIfMatch;

#ifndef NDEBUG
    void dump()
    {
        printf("jump if typeof r%u %s %s -> %zu", m_srcIndex, m_jumpIfMatch ? "==" : "!=", typeofKindName(m_kind), dumpJumpPosition(m_jumpPosition));
    }
#endif
};

class JumpIfEqual : public Jump {
public:
    JumpIfEqual(const ByteCodeLOC& loc, const size_t registerIndex0, const size_t registerIndex1, bool isStrict, bool shouldNegate)
        : Jump(Opcode::JumpIfEqualOpcode, loc, SIZE_MAX)
        , m_registerIndex0(registerIndex0)
        , m_registerIndex1(registerIndex1)
        , m_isStrict(isStrict)
        , m_shouldNegate(shouldNegate)
    {
    }

    ByteCodeRegisterIndex m_registerIndex0;
    ByteCodeRegisterIndex m_registerIndex1;
    bool m_isStrict;
    bool m_shouldNegate; // condition should meet NOT EQUAL

#ifndef NDEBUG
    void dump()
    {
        char* op;
        if (m_isStrict) {
            if (m_shouldNegate) {
                op = (char*)"not strict equal";
            } else {
                op = (char*)"strict equal";
            }
        } else {
            if (m_shouldNegate) {
                op = (char*)"not equal";
            } else {
                op = (char*)"equal";
            }
        }
        printf("jump if r%u is %s to r%u -> %zu", m_registerIndex0, op, m_registerIndex1, dumpJumpPosition(m_jumpPosition));
    }
#endif
};

class Call : public ByteCode {
public:
    Call(const ByteCodeLOC& loc, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t resultIndex, const size_t argumentCount)
        : ByteCode(Opcode::CallOpcode, loc)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_resultIndex(resultIndex)
        , m_argumentCount(argumentCount)
    {
    }
    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    ByteCodeRegisterIndex m_resultIndex;
    uint16_t m_argumentCount;

#ifndef NDEBUG
    void dump()
    {
        if (m_argumentCount) {
            printf("call r%u <- r%u(r%u-r%u)", m_resultIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
        } else {
            printf("call r%u <- r%u()", m_resultIndex, m_calleeIndex);
        }
    }
#endif
};

class CallWithReceiver : public ByteCode {
public:
    CallWithReceiver(const ByteCodeLOC& loc, const size_t receiverIndex, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t resultIndex, const size_t argumentCount)
        : ByteCode(Opcode::CallWithReceiverOpcode, loc)
        , m_receiverIndex(receiverIndex)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_resultIndex(resultIndex)
        , m_argumentCount(argumentCount)
    {
    }

    ByteCodeRegisterIndex m_receiverIndex;
    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    ByteCodeRegisterIndex m_resultIndex;
    uint16_t m_argumentCount;

#ifndef NDEBUG
    void dump()
    {
        if (m_argumentCount) {
            printf("call r%u <- r%u.r%u(r%u-r%u)", m_resultIndex, m_receiverIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
        } else {
            printf("call r%u <- r%u.r%u()", m_resultIndex, m_receiverIndex, m_calleeIndex);
        }
    }
#endif
};

#if defined(ENABLE_TCO)
class CallReturn : public ByteCode {
public:
    CallReturn(const ByteCodeLOC& loc, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount)
        : ByteCode(Opcode::CallReturnOpcode, loc)
        , m_receiverIndex(REGISTER_LIMIT)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
    {
        // call return without receiver
    }

    CallReturn(const ByteCodeLOC& loc, const size_t receiverIndex, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount)
        : ByteCode(Opcode::CallReturnOpcode, loc)
        , m_receiverIndex(receiverIndex)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
    {
        // call return with receiver
    }

    ByteCodeRegisterIndex m_receiverIndex;
    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    uint16_t m_argumentCount;

#ifndef NDEBUG
    void dump()
    {
        if (m_receiverIndex != REGISTER_LIMIT) {
            if (m_argumentCount) {
                printf("call return r%u.r%u(r%u-r%u)", m_receiverIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            } else {
                printf("call return r%u.r%u()", m_receiverIndex, m_calleeIndex);
            }
        } else {
            if (m_argumentCount) {
                printf("call return r%u(r%u-r%u)", m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            } else {
                printf("call return r%u()", m_calleeIndex);
            }
        }
    }
#endif
};

class TailCall : public ByteCode {
public:
    TailCall(const ByteCodeLOC& loc, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount)
        : ByteCode(Opcode::TailCallOpcode, loc)
        , m_receiverIndex(REGISTER_LIMIT)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
    {
        // tail call without receiver
    }

    TailCall(const ByteCodeLOC& loc, const size_t receiverIndex, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount)
        : ByteCode(Opcode::TailCallOpcode, loc)
        , m_receiverIndex(receiverIndex)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
    {
        // tail call with receiver
    }

    ByteCodeRegisterIndex m_receiverIndex;
    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    uint16_t m_argumentCount;

#ifndef NDEBUG
    void dump()
    {
        if (m_receiverIndex != REGISTER_LIMIT) {
            if (m_argumentCount) {
                printf("tail call r%u.r%u(r%u-r%u)", m_receiverIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            } else {
                printf("tail call r%u.r%u()", m_receiverIndex, m_calleeIndex);
            }
        } else {
            if (m_argumentCount) {
                printf("tail call r%u(r%u-r%u)", m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            } else {
                printf("tail call r%u()", m_calleeIndex);
            }
        }
    }
#endif
};

class TailRecursion : public ByteCode {
public:
    TailRecursion(const ByteCodeLOC& loc, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount)
        : ByteCode(Opcode::TailRecursionOpcode, loc)
        , m_receiverIndex(REGISTER_LIMIT)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
    {
        // tail recursion without receiver
    }

    TailRecursion(const ByteCodeLOC& loc, const size_t receiverIndex, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount)
        : ByteCode(Opcode::TailRecursionOpcode, loc)
        , m_receiverIndex(receiverIndex)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
    {
        // tail recursion with receiver
    }

    ByteCodeRegisterIndex m_receiverIndex;
    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    uint16_t m_argumentCount;

#ifndef NDEBUG
    void dump()
    {
        if (m_receiverIndex != REGISTER_LIMIT) {
            if (m_argumentCount) {
                printf("tail recursion r%u.r%u(r%u-r%u)", m_receiverIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            } else {
                printf("tail recursion r%u.r%u()", m_receiverIndex, m_calleeIndex);
            }
        } else {
            if (m_argumentCount) {
                printf("tail recursion r%u(r%u-r%u)", m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            } else {
                printf("tail recursion r%u()", m_calleeIndex);
            }
        }
    }
#endif
};

class TailRecursionInTry : public ByteCode {
public:
    TailRecursionInTry(const ByteCodeLOC& loc, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t resultIndex, const size_t argumentCount)
        : ByteCode(Opcode::TailRecursionInTryOpcode, loc)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_resultIndex(resultIndex)
        , m_argumentCount(argumentCount)
    {
    }
    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    ByteCodeRegisterIndex m_resultIndex;
    uint16_t m_argumentCount;

#ifndef NDEBUG
    void dump()
    {
        if (m_argumentCount) {
            printf("tail recursion in try r%u(r%u-r%u)", m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
        } else {
            printf("tail recursion in try r%u()", m_calleeIndex);
        }
    }
#endif
};

COMPILE_ASSERT(sizeof(CallReturn) == sizeof(TailCall), "");
COMPILE_ASSERT(sizeof(CallReturn) == sizeof(TailRecursion), "");
COMPILE_ASSERT(sizeof(Call) == sizeof(TailRecursionInTry), "");
#endif

class CallComplexCase : public ByteCode {
public:
    enum Kind ENSURE_ENUM_UNSIGNED {
        WithSpreadElement,
        // the call's entire argument list is a single bare spread (`f(...args)`) - there is
        // no other argument whose evaluation order needs preserving around it, so
        // m_argumentsStartIndex holds the raw iterable value directly instead of a
        // CreateSpreadArrayObject result waiting to be re-flattened
        SoleSpreadElement,
        MayBuiltinApply,
        MayBuiltinEval,
        InWithScope,
        Super,
        SuperSoleSpreadElement,
        Import
    };

    CallComplexCase(const ByteCodeLOC& loc, Kind kind,
                    bool inWithScope, bool hasSpreadElement, bool isOptional,
                    const size_t receiverIndex, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t resultIndex, const size_t argumentCount,
                    bool isDirectEvalInParameterScope = false)
        : ByteCode(Opcode::CallComplexCaseOpcode, loc)
        , m_kind(kind)
        , m_inWithScope(inWithScope)
        , m_hasSpreadElement(hasSpreadElement)
        , m_isOptional(isOptional)
        , m_isDirectEvalInParameterScope(isDirectEvalInParameterScope)
        , m_argumentCount(argumentCount)
        , m_receiverOrThisIndex(receiverIndex)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_resultIndex(resultIndex)
    {
        ASSERT(m_kind != InWithScope);
    }

    CallComplexCase(const ByteCodeLOC& loc, bool hasSpreadElement, bool isOptional,
                    AtomicString calleeName, const size_t argumentsStartIndex, const size_t resultIndex, const size_t argumentCount)
        : ByteCode(Opcode::CallComplexCaseOpcode, loc)
        , m_kind(InWithScope)
        , m_inWithScope(true)
        , m_hasSpreadElement(hasSpreadElement)
        , m_isOptional(isOptional)
        , m_isDirectEvalInParameterScope(false)
        , m_argumentCount(argumentCount)
        , m_calleeName(calleeName)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_resultIndex(resultIndex)
    {
    }

    Kind m_kind : 3;
    bool m_inWithScope : 1;
    bool m_hasSpreadElement : 1;
    bool m_isOptional : 1;
    bool m_isDirectEvalInParameterScope : 1;
    uint16_t m_argumentCount : 16;

    union {
        struct {
            ByteCodeRegisterIndex m_receiverOrThisIndex;
            ByteCodeRegisterIndex m_calleeIndex;
        };
        AtomicString m_calleeName; // used with InWithScope
    };
    ByteCodeRegisterIndex m_argumentsStartIndex;
    ByteCodeRegisterIndex m_resultIndex;

#ifndef NDEBUG
    void dump()
    {
        if (m_kind == Kind::InWithScope) {
            printf("call(complex inWith) r%u <- %s(r%u-r%u)", m_resultIndex, m_calleeName.string()->toNonGCUTF8StringData().data(), m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
        } else {
            if (m_receiverOrThisIndex != REGISTER_LIMIT) {
                printf("call(complex %u) r%u <- r%u,r%u(r%u-r%u)", m_kind, m_resultIndex, m_receiverOrThisIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            } else {
                printf("call(complex %u) r%u <- r%u(r%u-r%u)", m_kind, m_resultIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
            }
        }
    }
#endif
};

class ExecutionResume : public ByteCode {
public:
    ExecutionResume(const ByteCodeLOC& loc, ExecutionPauser* pauser)
        : ByteCode(Opcode::ExecutionResumeOpcode, loc)
        , m_needsReturn(false)
        , m_needsThrow(false)
        , m_pauser(pauser)
    {
    }

    bool m_needsReturn;
    bool m_needsThrow;
    ExecutionPauser* m_pauser;

#ifndef NDEBUG
    void dump()
    {
        printf("execution resume");
    }
#endif
};

class ExecutionPause : public ByteCode {
public:
    enum Reason ENSURE_ENUM_UNSIGNED {
        Yield,
        Await,
        GeneratorsInitialize
    };

    struct ExecutionPauseYieldData {
        bool m_needsToWrapYieldValueWithIterResultObject;
        ByteCodeRegisterIndex m_yieldIndex;
        ByteCodeRegisterIndex m_dstIndex;
        ByteCodeRegisterIndex m_dstStateIndex;
        size_t m_tailDataLength;
    };

    struct ExecutionPauseAwaitData {
        ByteCodeRegisterIndex m_awaitIndex;
        ByteCodeRegisterIndex m_dstIndex;
        ByteCodeRegisterIndex m_dstStateIndex;
        size_t m_tailDataLength;
    };

    struct ExecutionPauseGeneratorsInitializeData {
        size_t m_tailDataLength;
    };

    ExecutionPause(const ByteCodeLOC& loc, ExecutionPauseYieldData yieldData)
        : ByteCode(Opcode::ExecutionPauseOpcode, loc)
        , m_reason(Reason::Yield)
        , m_yieldData(yieldData)
    {
    }

    ExecutionPause(const ByteCodeLOC& loc, ExecutionPauseAwaitData awaitData)
        : ByteCode(Opcode::ExecutionPauseOpcode, loc)
        , m_reason(Reason::Await)
        , m_awaitData(awaitData)
    {
    }

    ExecutionPause(const ByteCodeLOC& loc, ExecutionPauseGeneratorsInitializeData data)
        : ByteCode(Opcode::ExecutionPauseOpcode, loc)
        , m_reason(Reason::GeneratorsInitialize)
        , m_asyncGeneratorInitializeData(data)
    {
    }

    Reason m_reason;
    union {
        ExecutionPauseYieldData m_yieldData;
        ExecutionPauseAwaitData m_awaitData;
        ExecutionPauseGeneratorsInitializeData m_asyncGeneratorInitializeData;
    };

#ifndef NDEBUG
    void dump()
    {
        printf("execution pause ");

        if (m_reason == Reason::Yield) {
            printf("yield r%u r%u r%u", m_yieldData.m_yieldIndex, m_yieldData.m_dstIndex, m_yieldData.m_dstStateIndex);
        } else if (m_reason == Reason::Await) {
            printf("await r%u r%u r%u", m_awaitData.m_awaitIndex, m_awaitData.m_dstIndex, m_awaitData.m_dstStateIndex);
        } else if (m_reason == Reason::GeneratorsInitialize) {
            printf("generators initialize ");
        }
    }
#endif
};

class NewOperation : public ByteCode {
public:
    NewOperation(const ByteCodeLOC& loc, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount, const size_t resultIndex)
        : ByteCode(Opcode::NewOperationOpcode, loc)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
        , m_resultIndex(resultIndex)
    {
    }

    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    uint16_t m_argumentCount;
    ByteCodeRegisterIndex m_resultIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("new r%u <- r%u(r%u-r%u)", m_resultIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
    }
#endif
};

class NewOperationWithSpreadElement : public ByteCode {
public:
    NewOperationWithSpreadElement(const ByteCodeLOC& loc, const size_t calleeIndex, const size_t argumentsStartIndex, const size_t argumentCount, const size_t resultIndex)
        : ByteCode(Opcode::NewOperationWithSpreadElementOpcode, loc)
        , m_calleeIndex(calleeIndex)
        , m_argumentsStartIndex(argumentsStartIndex)
        , m_argumentCount(argumentCount)
        , m_resultIndex(resultIndex)
    {
    }

    ByteCodeRegisterIndex m_calleeIndex;
    ByteCodeRegisterIndex m_argumentsStartIndex;
    uint16_t m_argumentCount;
    ByteCodeRegisterIndex m_resultIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("new(spread) r%u <- r%u(r%u-r%u)", m_resultIndex, m_calleeIndex, m_argumentsStartIndex, m_argumentsStartIndex + m_argumentCount);
    }
#endif
};

class GetParameter : public ByteCode {
public:
    explicit GetParameter(const ByteCodeLOC& loc, const size_t dstIndex, const size_t paramIndex)
        : ByteCode(Opcode::GetParameterOpcode, loc)
        , m_registerIndex(dstIndex)
        , m_paramIndex(paramIndex)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    uint16_t m_paramIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("get parameter r%u <- argv[%u]", m_registerIndex, m_paramIndex);
    }
#endif
};

class ReturnFunctionSlowCase : public ByteCode {
public:
    ReturnFunctionSlowCase(const ByteCodeLOC& loc, const size_t registerIndex)
        : ByteCode(Opcode::ReturnFunctionSlowCaseOpcode, loc)
        , m_registerIndex(registerIndex)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("return r%u", m_registerIndex);
    }
#endif
};

class TryOperation : public ByteCode {
public:
    explicit TryOperation(const ByteCodeLOC& loc)
        : ByteCode(Opcode::TryOperationOpcode, loc)
    {
        m_isTryResumeProcess = m_isCatchResumeProcess = m_isFinallyResumeProcess = m_hasCatch = m_hasFinalizer = false;
        m_finallyEndPosition = m_tryCatchEndPosition = m_catchPosition = SIZE_MAX;
        m_catchedValueRegisterIndex = REGISTER_LIMIT;
    }

    bool m_hasCatch : 1;
    bool m_hasFinalizer : 1;
    bool m_isTryResumeProcess : 1;
    bool m_isCatchResumeProcess : 1;
    bool m_isFinallyResumeProcess : 1;
    ByteCodeRegisterIndex m_catchedValueRegisterIndex;
    size_t m_catchPosition;
    size_t m_tryCatchEndPosition;
    size_t m_finallyEndPosition;
#ifndef NDEBUG
    void dump()
    {
        printf("try (hasCatch:%u, save catched value to:r%u, hasFinalizer:%u)", m_hasCatch, m_catchedValueRegisterIndex, m_hasFinalizer);
    }
#endif
};

class CloseLexicalEnvironment : public ByteCode {
public:
    explicit CloseLexicalEnvironment(const ByteCodeLOC& loc)
        : ByteCode(Opcode::CloseLexicalEnvironmentOpcode, loc)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        printf("close lexical environment");
    }
#endif
};

class ThrowOperation : public ByteCode {
public:
    ThrowOperation(const ByteCodeLOC& loc, const size_t registerIndex)
        : ByteCode(Opcode::ThrowOperationOpcode, loc)
        , m_registerIndex(registerIndex)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("throw r%u", m_registerIndex);
    }
#endif
};

class ThrowStaticErrorOperation : public ByteCode {
public:
    ThrowStaticErrorOperation(const ByteCodeLOC& loc, uint8_t errorKind, const char* errorMessage, AtomicString templateDataString = AtomicString())
        : ByteCode(Opcode::ThrowStaticErrorOperationOpcode, loc)
        , m_errorKind(errorKind)
        , m_errorMessage(errorMessage)
        , m_templateDataString(templateDataString)
    {
    }
    uint8_t m_errorKind;
    const char* m_errorMessage;
    AtomicString m_templateDataString;

#ifndef NDEBUG
    void dump()
    {
        printf("throw static error %s", m_errorMessage);
    }
#endif
};

class CreateEnumerateObject : public ByteCode {
public:
    explicit CreateEnumerateObject(const ByteCodeLOC& loc)
        : ByteCode(Opcode::CreateEnumerateObjectOpcode, loc)
        , m_objectRegisterIndex(REGISTER_LIMIT)
        , m_dataRegisterIndex(REGISTER_LIMIT)
        , m_isDestruction(false)
        , m_isObjectRest(false)
    {
    }

    explicit CreateEnumerateObject(const ByteCodeLOC& loc, size_t objIndex, size_t dataIndex, bool isDestruction, bool isObjectRest = false)
        : ByteCode(Opcode::CreateEnumerateObjectOpcode, loc)
        , m_objectRegisterIndex(objIndex)
        , m_dataRegisterIndex(dataIndex)
        , m_isDestruction(isDestruction)
        , m_isObjectRest(isObjectRest)
    {
        ASSERT(!isObjectRest || isDestruction);
    }

    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_dataRegisterIndex;
    bool m_isDestruction : 1;
    bool m_isObjectRest : 1; // object pattern with a rest element: keys are collected when the rest element is filled

#ifndef NDEBUG
    void dump()
    {
        printf("create enumerate object r%u <- r%u", m_dataRegisterIndex, m_objectRegisterIndex);
    }
#endif
};

class GetEnumerateKey : public ByteCode {
public:
    explicit GetEnumerateKey(const ByteCodeLOC& loc)
        : ByteCode(Opcode::GetEnumerateKeyOpcode, loc)
    {
        m_dataRegisterIndex = m_registerIndex = REGISTER_LIMIT;
    }
    explicit GetEnumerateKey(const ByteCodeLOC& loc, size_t dstIndex, size_t dataIndex)
        : ByteCode(Opcode::GetEnumerateKeyOpcode, loc)
        , m_registerIndex(dstIndex)
        , m_dataRegisterIndex(dataIndex)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    ByteCodeRegisterIndex m_dataRegisterIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("get enumerate key r%u r%u", m_registerIndex, m_dataRegisterIndex);
    }
#endif
};

class CheckLastEnumerateKey : public ByteCode {
public:
    explicit CheckLastEnumerateKey(const ByteCodeLOC& loc)
        : ByteCode(Opcode::CheckLastEnumerateKeyOpcode, loc)
        , m_registerIndex(REGISTER_LIMIT)
        , m_exitPosition(SIZE_MAX)
    {
    }
    ByteCodeRegisterIndex m_registerIndex;
    size_t m_exitPosition;
#ifndef NDEBUG
    void dump()
    {
        printf("check if key is last r%u -> exit %zu", m_registerIndex, m_exitPosition);
    }
#endif
};

class MarkEnumerateKey : public ByteCode {
public:
    explicit MarkEnumerateKey(const ByteCodeLOC& loc, size_t dataIndex, size_t keyIndex)
        : ByteCode(Opcode::MarkEnumerateKeyOpcode, loc)
        , m_dataRegisterIndex(dataIndex)
        , m_keyRegisterIndex(keyIndex)
    {
    }
    ByteCodeRegisterIndex m_dataRegisterIndex;
    ByteCodeRegisterIndex m_keyRegisterIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("mark enumerate key r%u to enumerate object r%u", m_keyRegisterIndex, m_dataRegisterIndex);
    }
#endif
};

class IteratorOperation : public ByteCode {
public:
    enum Operation ENSURE_ENUM_UNSIGNED {
        GetIterator,
        IteratorClose,
        IteratorBind,
        IteratorTestDone,
        IteratorNext,
        IteratorTestResultIsObject,
        IteratorValue,
        // https://www.ecma-international.org/ecma-262/10.0/#sec-asynciteratorclose (8)
        IteratorCheckOngoingExceptionOnAsyncIteratorClose
    };

    struct GetIteratorData {
        bool m_isSyncIterator;
        ByteCodeRegisterIndex m_srcObjectRegisterIndex;
        ByteCodeRegisterIndex m_dstIteratorRecordIndex;
        ByteCodeRegisterIndex m_dstIteratorObjectIndex;
    };

    struct IteratorStepData {
        ByteCodeRegisterIndex m_registerIndex;
        ByteCodeRegisterIndex m_iterRegisterIndex;
        size_t m_forOfEndPosition;
    };

    struct IteratorCloseData {
        ByteCodeRegisterIndex m_iterRegisterIndex;
        ByteCodeRegisterIndex m_execeptionRegisterIndexIfExists;
    };

    struct IteratorBindData {
        ByteCodeRegisterIndex m_registerIndex;
        ByteCodeRegisterIndex m_iterRegisterIndex;
    };

    struct IteratorTestDoneData {
        bool m_isIteratorRecord;
        ByteCodeRegisterIndex m_iteratorRecordOrObjectRegisterIndex;
        ByteCodeRegisterIndex m_dstRegisterIndex;
    };

    struct IteratorNextData {
        ByteCodeRegisterIndex m_iteratorRecordRegisterIndex;
        ByteCodeRegisterIndex m_valueRegisterIndex;
        ByteCodeRegisterIndex m_returnRegisterIndex;
    };

    struct IteratorTestResultIsObjectData {
        ByteCodeRegisterIndex m_valueRegisterIndex;
    };

    struct IteratorValueData {
        ByteCodeRegisterIndex m_srcRegisterIndex;
        ByteCodeRegisterIndex m_dstRegisterIndex;
    };

    struct IteratorCheckOngoingExceptionOnAsyncIteratorCloseData {
    };


    explicit IteratorOperation(const ByteCodeLOC& loc, const GetIteratorData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::GetIterator)
        , m_getIteratorData(data)
    {
    }

    explicit IteratorOperation(const ByteCodeLOC& loc, const IteratorCloseData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::IteratorClose)
        , m_iteratorCloseData(data)
    {
    }

    explicit IteratorOperation(const ByteCodeLOC& loc, const IteratorBindData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::IteratorBind)
        , m_iteratorBindData(data)
    {
    }

    explicit IteratorOperation(const ByteCodeLOC& loc, const IteratorTestDoneData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::IteratorTestDone)
        , m_iteratorTestDoneData(data)
    {
    }

    explicit IteratorOperation(const ByteCodeLOC& loc, const IteratorNextData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::IteratorNext)
        , m_iteratorNextData(data)
    {
    }

    explicit IteratorOperation(const ByteCodeLOC& loc, const IteratorTestResultIsObjectData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::IteratorTestResultIsObject)
        , m_iteratorTestResultIsObjectData(data)
    {
    }

    explicit IteratorOperation(const ByteCodeLOC& loc, const IteratorValueData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::IteratorValue)
        , m_iteratorValueData(data)
    {
    }

    explicit IteratorOperation(const ByteCodeLOC& loc, const IteratorCheckOngoingExceptionOnAsyncIteratorCloseData& data)
        : ByteCode(Opcode::IteratorOperationOpcode, loc)
        , m_operation(Operation::IteratorCheckOngoingExceptionOnAsyncIteratorClose)
        , m_iteratorCheckOngoingExceptionOnAsyncIteratorCloseData(data)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        if (m_operation == Operation::GetIterator) {
            printf("get iterator(r%u) -> r%u", m_getIteratorData.m_srcObjectRegisterIndex, m_getIteratorData.m_dstIteratorRecordIndex);
        } else if (m_operation == Operation::IteratorClose) {
            printf("iterator close(r%u, r%u)", m_iteratorCloseData.m_iterRegisterIndex, m_iteratorCloseData.m_execeptionRegisterIndexIfExists);
        } else if (m_operation == Operation::IteratorBind) {
            printf("iterator bind(r%u) -> r%u", m_iteratorBindData.m_iterRegisterIndex, m_iteratorBindData.m_registerIndex);
        } else if (m_operation == Operation::IteratorTestDone) {
            printf("iterator test done iteratorRecord(%u)->m_done -> r%u", m_iteratorTestDoneData.m_iteratorRecordOrObjectRegisterIndex,
                   m_iteratorTestDoneData.m_dstRegisterIndex);
        } else if (m_operation == Operation::IteratorNext) {
            printf("iterator next r%u.[[next]](r%u) -> r%u", m_iteratorNextData.m_iteratorRecordRegisterIndex,
                   m_iteratorNextData.m_valueRegisterIndex, m_iteratorNextData.m_returnRegisterIndex);
        } else if (m_operation == Operation::IteratorTestResultIsObject) {
            printf("iterator test result is object r%u", m_iteratorTestResultIsObjectData.m_valueRegisterIndex);
        } else if (m_operation == Operation::IteratorValue) {
            printf("iterator value r%u -> r%u", m_iteratorValueData.m_srcRegisterIndex, m_iteratorValueData.m_dstRegisterIndex);
        } else if (m_operation == Operation::IteratorCheckOngoingExceptionOnAsyncIteratorClose) {
            printf("iterator check ongoing exception");
        } else {
            ASSERT_NOT_REACHED();
        }
    }

#endif

    Operation m_operation;
    union {
        GetIteratorData m_getIteratorData;
        IteratorCloseData m_iteratorCloseData;
        IteratorBindData m_iteratorBindData;
        IteratorTestDoneData m_iteratorTestDoneData;
        IteratorNextData m_iteratorNextData;
        IteratorTestResultIsObjectData m_iteratorTestResultIsObjectData;
        IteratorValueData m_iteratorValueData;
        IteratorCheckOngoingExceptionOnAsyncIteratorCloseData m_iteratorCheckOngoingExceptionOnAsyncIteratorCloseData;
    };
};

// fuses IteratorNext + IteratorTestResultIsObject + IteratorComplete + IteratorValue,
// which sync for-of emits once per iteration. Stepping the iterator and reading the
// value in a single opcode lets a builtin iterator skip materializing the
// IteratorResult object and the two generic Gets that read it back.
class IteratorNextValue : public ByteCode {
public:
    explicit IteratorNextValue(const ByteCodeLOC& loc, ByteCodeRegisterIndex iteratorRecordRegisterIndex, ByteCodeRegisterIndex dstRegisterIndex, size_t jumpPosition)
        : ByteCode(Opcode::IteratorNextValueOpcode, loc)
        , m_iteratorRecordRegisterIndex(iteratorRecordRegisterIndex)
        , m_dstRegisterIndex(dstRegisterIndex)
        , m_jumpPosition(jumpPosition)
    {
    }

    ByteCodeRegisterIndex m_iteratorRecordRegisterIndex;
    ByteCodeRegisterIndex m_dstRegisterIndex;
    // taken when the iterator is done
    size_t m_jumpPosition;

#ifndef NDEBUG
    void dump()
    {
        printf("iterator next value r%u -> r%u, jump if done %zu", m_iteratorRecordRegisterIndex, m_dstRegisterIndex, dumpJumpPosition(m_jumpPosition));
    }
#endif
};

// binds one element of an array destructuring pattern. replaces the
// IteratorBind case of IteratorOperation, which reaches the iterator through
// the generic slow path; a builtin iterator can step without materializing the
// IteratorResult object and the two generic Gets that read it back.
class IteratorBindValue : public ByteCode {
public:
    explicit IteratorBindValue(const ByteCodeLOC& loc, ByteCodeRegisterIndex iteratorRecordRegisterIndex, ByteCodeRegisterIndex dstRegisterIndex)
        : ByteCode(Opcode::IteratorBindValueOpcode, loc)
        , m_iteratorRecordRegisterIndex(iteratorRecordRegisterIndex)
        , m_dstRegisterIndex(dstRegisterIndex)
    {
    }

    ByteCodeRegisterIndex m_iteratorRecordRegisterIndex;
    ByteCodeRegisterIndex m_dstRegisterIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("iterator bind value r%u -> r%u", m_iteratorRecordRegisterIndex, m_dstRegisterIndex);
    }
#endif
};

class GetMethod : public ByteCode {
public:
    explicit GetMethod(const ByteCodeLOC& loc, ByteCodeRegisterIndex objectRegisterIndex, ByteCodeRegisterIndex resultRegisterIndex, AtomicString propertyName)
        : ByteCode(Opcode::GetMethodOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_resultRegisterIndex(resultRegisterIndex)
        , m_propertyName(propertyName)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex;
    ByteCodeRegisterIndex m_resultRegisterIndex;
    AtomicString m_propertyName;

#ifndef NDEBUG
    void dump()
    {
        printf("get method r%u.%s -> r%u", m_objectRegisterIndex, m_propertyName.string()->toNonGCUTF8StringData().data(), m_resultRegisterIndex);
    }
#endif
};

class LoadRegExp : public ByteCode {
public:
    LoadRegExp(const ByteCodeLOC& loc, const size_t registerIndex, String* body, String* opt)
        : ByteCode(Opcode::LoadRegExpOpcode, loc)
        , m_registerIndex(registerIndex)
        , m_body(body)
        , m_option(opt)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
    String* m_body;
    String* m_option;
#ifndef NDEBUG
    void dump()
    {
        printf("load regexp %s -> r%u", m_body->toUTF8StringData().data(), m_registerIndex);
    }
#endif
};

class OpenLexicalEnvironment : public ByteCode {
public:
    enum Kind ENSURE_ENUM_UNSIGNED {
        WithStatement,
        ResumeExecution
    };
    OpenLexicalEnvironment(const ByteCodeLOC& loc, Kind kind, size_t registerIndex)
        : ByteCode(Opcode::OpenLexicalEnvironmentOpcode, loc)
        , m_kind(kind)
        , m_withOrThisRegisterIndex(registerIndex)
    {
        m_endPostion = SIZE_MAX;
    }

    Kind m_kind : 1;
    ByteCodeRegisterIndex m_withOrThisRegisterIndex : 16;
    size_t m_endPostion;
#ifndef NDEBUG
    void dump()
    {
        printf("open lexical env r%u(%u)", m_withOrThisRegisterIndex, m_kind);
    }
#endif
};

class ObjectDefineGetterSetter : public ByteCode {
public:
    ObjectDefineGetterSetter(const ByteCodeLOC& loc, size_t objectRegisterIndex, size_t objectPropertyNameRegisterIndex, size_t objectPropertyValueRegisterIndex, ObjectPropertyDescriptor::PresentAttribute presentAttribute, bool isGetter, bool isPrecomputed)
        : ByteCode(Opcode::ObjectDefineGetterSetterOpcode, loc)
        , m_objectRegisterIndex(objectRegisterIndex)
        , m_objectPropertyNameRegisterIndex(objectPropertyNameRegisterIndex)
        , m_objectPropertyValueRegisterIndex(objectPropertyValueRegisterIndex)
        , m_presentAttribute(presentAttribute)
        , m_isGetter(isGetter)
        , m_isPrecomputed(isPrecomputed)
        , m_missCount(0)
        , m_inlineCachedStructureBefore(nullptr)
        , m_inlineCachedStructureAfter(nullptr)
    {
    }

    ByteCodeRegisterIndex m_objectRegisterIndex : REGISTER_INDEX_IN_BIT;
    ByteCodeRegisterIndex m_objectPropertyNameRegisterIndex : REGISTER_INDEX_IN_BIT;
    ByteCodeRegisterIndex m_objectPropertyValueRegisterIndex : REGISTER_INDEX_IN_BIT;
    ObjectPropertyDescriptor::PresentAttribute m_presentAttribute : 8;
    bool m_isGetter : 1; // other case, this is setter
    bool m_isPrecomputed : 1;
    size_t m_missCount : 4;
    ObjectStructure* m_inlineCachedStructureBefore;
    ObjectStructure* m_inlineCachedStructureAfter;

#ifndef NDEBUG
    void dump()
    {
        if (m_isGetter) {
            printf("object define getter r%u[r%u] = r%u", m_objectRegisterIndex, m_objectPropertyNameRegisterIndex, m_objectPropertyValueRegisterIndex);
        } else {
            printf("object define setter r%u[r%u] = r%u", m_objectRegisterIndex, m_objectPropertyNameRegisterIndex, m_objectPropertyValueRegisterIndex);
        }
    }
#endif
};

BYTECODE_SIZE_CHECK_IN_32BIT(ObjectDefineGetterSetter, sizeof(size_t) * 5);

class BindingRestElement : public ByteCode {
public:
    BindingRestElement(const ByteCodeLOC& loc, size_t iterOrEnumIndex, size_t dstIndex)
        : ByteCode(Opcode::BindingRestElementOpcode, loc)
        , m_iterOrEnumIndex(iterOrEnumIndex)
        , m_dstIndex(dstIndex)
    {
    }

    ByteCodeRegisterIndex m_iterOrEnumIndex;
    ByteCodeRegisterIndex m_dstIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("binding rest element(r%u) -> r%u", m_iterOrEnumIndex, m_dstIndex);
    }
#endif
};

class BlockOperation : public ByteCode {
public:
    BlockOperation(const ByteCodeLOC& loc, void* bi)
        : ByteCode(Opcode::BlockOperationOpcode, loc)
        , m_blockEndPosition(SIZE_MAX)
        , m_blockInfo(bi)
    {
    }

    size_t m_blockEndPosition;
    void* m_blockInfo; // should be InterpretedCodeBlock::BlockInfo
#ifndef NDEBUG
    void dump()
    {
        printf("block operation (%p) -> end %zu", m_blockInfo, m_blockEndPosition);
    }
#endif
};

class ReplaceBlockLexicalEnvironmentOperation : public ByteCode {
public:
    ReplaceBlockLexicalEnvironmentOperation(const ByteCodeLOC& loc, void* bi)
        : ByteCode(Opcode::ReplaceBlockLexicalEnvironmentOperationOpcode, loc)
        , m_blockInfo(bi)
    {
    }

    void* m_blockInfo; // should be InterpretedCodeBlock::BlockInfo
#ifndef NDEBUG
    void dump()
    {
        printf("replace block lexical env operation (%p)", m_blockInfo);
    }
#endif
};

class TaggedTemplateOperation : public ByteCode {
public:
    enum Operation ENSURE_ENUM_UNSIGNED {
        TestCacheOperation,
        FillCacheOperation
    };
    struct TestCacheOperationData {
        size_t m_cacheIndex;
        size_t m_jumpPosition;
        ByteCodeRegisterIndex m_registerIndex;
    };

    struct FillCacheOperationData {
        size_t m_cacheIndex;
        ByteCodeRegisterIndex m_registerIndex;
    };

    TaggedTemplateOperation(const ByteCodeLOC& loc, const TestCacheOperationData& data)
        : ByteCode(Opcode::TaggedTemplateOperationOpcode, loc)
        , m_operaton(TestCacheOperation)
        , m_testCacheOperationData(data)
    {
    }

    TaggedTemplateOperation(const ByteCodeLOC& loc, const FillCacheOperationData& data)
        : ByteCode(Opcode::TaggedTemplateOperationOpcode, loc)
        , m_operaton(FillCacheOperation)
        , m_fillCacheOperationData(data)
    {
    }

    Operation m_operaton;
    union {
        TestCacheOperationData m_testCacheOperationData;
        FillCacheOperationData m_fillCacheOperationData;
    };

#ifndef NDEBUG
    void dump()
    {
        if (m_operaton == TestCacheOperation) {
            printf("tagged template operation operation (test cache %zu)", m_testCacheOperationData.m_cacheIndex);
        } else {
            printf("tagged template operation operation (fill cache %zu)", m_testCacheOperationData.m_cacheIndex);
        }
    }
#endif
};

class EnsureArgumentsObject : public ByteCode {
public:
    EnsureArgumentsObject(const ByteCodeLOC& loc)
        : ByteCode(Opcode::EnsureArgumentsObjectOpcode, loc)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        printf("ensure arguments object");
    }
#endif
};

// Load arguments.length OR arguments[index] without creating an ArgumentsObject.
// Merged into one opcode (previously two: LoadArgumentsLength + LoadArgumentsElement) since
// their dispatch sites were both thin wrappers around a NEVER_INLINE helper with near-identical
// shape -- one opcode enum entry + one dispatch case is strictly less code than two, with no
// new call overhead (unlike out-of-lining small inline bodies, which was tried and made things
// worse -- see the perf branch's session notes on interpret()'s icache sensitivity).
//
// m_indexRegisterIndex == REGISTER_LIMIT means "this is a .length query" (reads state.argc()
// once the object exists, or its length property if already materialized). Otherwise it's an
// arguments[index] query: only takes the fast path when the ArgumentsObject doesn't exist yet
// AND index is a non-negative integer with parameterCount <= index < argc -- i.e. strictly
// outside the range that could alias a (possibly reassigned) named parameter via mapped
// arguments, and strictly inside the range that's guaranteed to be an own data property with no
// need to consult the prototype chain. Any other case (already materialized, index <
// parameterCount, out of range, or a non-integer key) falls back to the normal
// EnsureArgumentsObject + GetObject path.
class LoadArgumentsElement : public ByteCode {
public:
    // .length query
    LoadArgumentsElement(const ByteCodeLOC& loc, const size_t dstRegisterIndex)
        : ByteCode(Opcode::LoadArgumentsElementOpcode, loc)
        , m_indexRegisterIndex(REGISTER_LIMIT)
        , m_dstRegisterIndex(dstRegisterIndex)
    {
    }

    // arguments[index] query
    LoadArgumentsElement(const ByteCodeLOC& loc, const size_t indexRegisterIndex, const size_t dstRegisterIndex)
        : ByteCode(Opcode::LoadArgumentsElementOpcode, loc)
        , m_indexRegisterIndex(indexRegisterIndex)
        , m_dstRegisterIndex(dstRegisterIndex)
    {
        ASSERT(indexRegisterIndex != REGISTER_LIMIT);
    }

    bool isLengthQuery() const
    {
        return m_indexRegisterIndex == REGISTER_LIMIT;
    }

    ByteCodeRegisterIndex m_indexRegisterIndex;
    ByteCodeRegisterIndex m_dstRegisterIndex;

#ifndef NDEBUG
    void dump()
    {
        if (isLengthQuery()) {
            printf("load arguments length r%u", m_dstRegisterIndex);
        } else {
            printf("load arguments element r%u[r%u]", m_dstRegisterIndex, m_indexRegisterIndex);
        }
    }
#endif
};

// A class definition is always strict mode code, including its heritage
// expression and computed property names, even when it appears inside
// non-strict code. This opcode temporarily forces the running execution state
// into strict mode while those parts are evaluated.
// When m_enter is true, the current strict flag is saved into m_savedStrictRegisterIndex
// and strict mode is turned on. When m_enter is false, the strict flag is restored
// from m_savedStrictRegisterIndex (so that nested classes restore correctly).
class SetExecutionStateInStrictMode : public ByteCode {
public:
    SetExecutionStateInStrictMode(const ByteCodeLOC& loc, bool enter, const size_t savedStrictRegisterIndex)
        : ByteCode(Opcode::SetExecutionStateInStrictModeOpcode, loc)
        , m_enter(enter)
        , m_savedStrictRegisterIndex(savedStrictRegisterIndex)
    {
    }

    bool m_enter;
    ByteCodeRegisterIndex m_savedStrictRegisterIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("set execution state in strict mode (%s) <-> r%u", m_enter ? "enter" : "exit", m_savedStrictRegisterIndex);
    }
#endif
};

class BindingCalleeIntoRegister : public ByteCode {
public:
    BindingCalleeIntoRegister(const ByteCodeLOC& loc)
        : ByteCode(Opcode::BindingCalleeIntoRegisterOpcode, loc)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        printf("binding callee into register");
    }
#endif
};

class ResolveNameAddress : public ByteCode {
public:
    ResolveNameAddress(const ByteCodeLOC& loc, AtomicString name, ByteCodeRegisterIndex registerIndex)
        : ByteCode(Opcode::ResolveNameAddressOpcode, loc)
        , m_name(name)
        , m_registerIndex(registerIndex)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        printf("r%u <- resolve name address (%s)", m_registerIndex, m_name.string()->toNonGCUTF8StringData().data());
    }
#endif

    AtomicString m_name;
    ByteCodeRegisterIndex m_registerIndex;
};

class StoreByNameWithAddress : public ByteCode {
public:
    StoreByNameWithAddress(const ByteCodeLOC& loc, const size_t addressRegisterIndex, const size_t valueRegisterIndex, const AtomicString& name)
        : ByteCode(Opcode::StoreByNameWithAddressOpcode, loc)
        , m_addressRegisterIndex(addressRegisterIndex)
        , m_valueRegisterIndex(valueRegisterIndex)
        , m_name(name)
    {
    }
    ByteCodeRegisterIndex m_addressRegisterIndex;
    ByteCodeRegisterIndex m_valueRegisterIndex;
    AtomicString m_name;

#ifndef NDEBUG
    void dump()
    {
        printf("store with address r%u, %s <- r%u", m_addressRegisterIndex, m_name.string()->toUTF8StringData().data(), m_valueRegisterIndex);
    }
#endif
};

class InitializeDisposable : public ByteCode {
public:
    InitializeDisposable(const ByteCodeLOC& loc, bool isAsyncDisposable, const size_t srcRegisterIndex, const size_t dstRegisterIndex)
        : ByteCode(Opcode::InitializeDisposableOpcode, loc)
        , m_isAsyncDisposable(isAsyncDisposable)
        , m_srcRegisterIndex(srcRegisterIndex)
        , m_dstRegisterIndex(dstRegisterIndex)
    {
    }
    bool m_isAsyncDisposable;
    ByteCodeRegisterIndex m_srcRegisterIndex;
    ByteCodeRegisterIndex m_dstRegisterIndex;

#ifndef NDEBUG
    void dump()
    {
        printf("initialize disposable r%u <- r%u", m_dstRegisterIndex, m_srcRegisterIndex);
    }
#endif
};

class FinalizeDisposable : public ByteCode {
public:
    FinalizeDisposable(const ByteCodeLOC& loc, const size_t dataRegisterIndex, const size_t tailDataLength)
        : ByteCode(Opcode::FinalizeDisposableOpcode, loc)
        , m_dataRegisterIndex(dataRegisterIndex)
        , m_tailDataLength(tailDataLength)
    {
    }
    ByteCodeRegisterIndex m_dataRegisterIndex;
    ByteCodeRegisterIndex m_tailDataLength;
#ifndef NDEBUG
    void dump()
    {
        printf("finalize disposable r%u", m_dataRegisterIndex);
    }
#endif
};

class FillOpcodeTable : public ByteCode {
public:
    explicit FillOpcodeTable(const ByteCodeLOC& loc)
        : ByteCode(Opcode::FillOpcodeTableOpcode, loc)
    {
    }

#ifndef NDEBUG
    void dump()
    {
        printf("fill opcode table");
    }
#endif
};

class End : public ByteCode {
public:
    explicit End(const ByteCodeLOC& loc, const size_t registerIndex)
        : ByteCode(Opcode::EndOpcode, loc)
        , m_registerIndex(registerIndex)
    {
    }

    ByteCodeRegisterIndex m_registerIndex;
#ifndef NDEBUG
    void dump()
    {
        printf("end(return with r%u)", m_registerIndex);
    }
#endif
};

typedef Vector<Value, std::allocator<Value>, VectorDefaultComputeReservedCapacityFunction, StorePositiveNumberAsOddNumber> ByteCodeNumeralLiteralData;
typedef Vector<JumpFlowRecord, std::allocator<JumpFlowRecord>, VectorDefaultComputeReservedCapacityFunction, StorePositiveNumberAsOddNumber> ByteCodeJumpFlowRecordData;

typedef Vector<String*, GCUtil::gc_malloc_allocator<String*>, VectorDefaultComputeReservedCapacityFunction, StorePositiveNumberAsOddNumber> ByteCodeStringLiteralData;
typedef Vector<void*, GCUtil::gc_malloc_allocator<void*>, VectorDefaultComputeReservedCapacityFunction, StorePositiveNumberAsOddNumber> ByteCodeOtherLiteralData;

typedef std::vector<std::pair<size_t, size_t>, std::allocator<std::pair<size_t, size_t>>> ByteCodeLOCData;
typedef HashMap<ByteCodeBlock*, ByteCodeLOCData*, std::hash<void*>, std::equal_to<void*>, std::allocator<std::pair<ByteCodeBlock* const, ByteCodeLOCData*>>> ByteCodeLOCDataMap;

struct ByteCodeCompressedLOCData {
    std::vector<uint8_t> deltas;
    size_t cachedCodePosition{ SIZE_MAX };
    ExtendedNodeLOC cachedLocation;
};

struct ByteCodeLOCDelta {
    uint16_t deltaBytecode;
    int16_t deltaSource;
};

template <typename T>
struct is_safe_instruction {
    static constexpr bool value = std::is_same<T, Move>::value || std::is_same<T, LoadLiteral>::value || std::is_same<T, End>::value || std::is_same<T, SetExecutionStateInStrictMode>::value || std::is_same<T, CloseLexicalEnvironment>::value || std::is_same<T, FillOpcodeTable>::value;
};

class ByteCodeBlock : public gc {
public:
    explicit ByteCodeBlock();
    explicit ByteCodeBlock(InterpretedCodeBlock* codeBlock);

    static int clearByteCodeBlockFromDisclaimGC(void* obj);
    static void clearByteCodeBlock(void* obj, void* cd);

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    template <typename CodeType>
    void pushCode(const CodeType& code, ByteCodeGenerateContext* context, size_t idx)
    {
#ifndef NDEBUG
        {
            CodeType& t = const_cast<CodeType&>(code);
            char* dumpByteCode = getenv("DUMP_BYTECODE");
            char* dumpCodeblockTree = getenv("DUMP_CODEBLOCK_TREE");
            if ((dumpByteCode && (strcmp(dumpByteCode, "1") == 0)) || (dumpCodeblockTree && (strcmp(dumpCodeblockTree, "1") == 0))) {
                if (idx != SIZE_MAX) {
                    auto loc = computeNodeLOC(m_codeBlock->src(), m_codeBlock->functionStart(), idx);
                    t.m_loc.line = loc.line;
                    t.m_loc.column = loc.column;
                }
            }
        }
#endif

        char* first = (char*)&code;
        size_t start = m_code.size();

        if (UNLIKELY(!!context->m_locData)) {
            if (!is_safe_instruction<CodeType>::value && !std::is_base_of<Jump, CodeType>::value) {
                context->m_locData->push_back(std::make_pair(start, idx));
            }
        }

#if !defined(NDEBUG) && defined(ESCARGOT_DEBUGGER)
        const auto loc = computeNodeLOC(m_codeBlock->src(), m_codeBlock->functionStart(), idx);
        ByteCodeLOC* bytecodeLoc = &reinterpret_cast<ByteCode*>(first)->m_loc;
        bytecodeLoc->index = loc.index;
        bytecodeLoc->line = loc.line;
        bytecodeLoc->column = loc.column;
#endif

        m_code.resizeWithUninitializedValues(m_code.size() + sizeof(CodeType));
        for (size_t i = 0; i < sizeof(CodeType); i++) {
            m_code[start++] = *first;
            first++;
        }
        m_requiredOperandRegisterNumber = std::max(m_requiredOperandRegisterNumber, (ByteCodeRegisterIndex)context->m_baseRegisterCount);

        // TODO throw exception
        RELEASE_ASSERT(m_requiredOperandRegisterNumber < REGISTER_LIMIT);

        if (std::is_same<CodeType, ExecutionPause>::value || std::is_same<CodeType, FinalizeDisposable>::value) {
            pushPauseStatementExtraData(context);
        }
    }

    struct ByteCodeLexicalBlockContext {
        size_t loc;
        size_t lexicalBlockSetupStartPosition;
        size_t lexicalBlockStartPosition;
        size_t lexicallyDeclaredNamesCount;
        size_t lexicallyDeclaredNamesCountBefore;
        size_t usingBlockTryStartPosition;
        void* blockInfo;
#if defined(ENABLE_TCO)
        bool tcoDisabledBefore;
#endif

        ByteCodeLexicalBlockContext()
            : loc(SIZE_MAX)
            , lexicalBlockSetupStartPosition(SIZE_MAX)
            , lexicalBlockStartPosition(SIZE_MAX)
            , lexicallyDeclaredNamesCount(SIZE_MAX)
            , lexicallyDeclaredNamesCountBefore(SIZE_MAX)
            , usingBlockTryStartPosition(SIZE_MAX)
            , blockInfo(nullptr)
#if defined(ENABLE_TCO)
            , tcoDisabledBefore(false)
#endif
        {
        }
    };

    ByteCodeLexicalBlockContext pushLexicalBlock(ByteCodeGenerateContext* context, void* bi, Node* node, bool initFunctionDeclarationInside = true, bool initUsingBlockInside = true);
    void finalizeLexicalBlock(ByteCodeGenerateContext* context, const ByteCodeBlock::ByteCodeLexicalBlockContext& ctx);
    void initFunctionDeclarationWithinBlock(ByteCodeGenerateContext* context, void* bi, Node* node);

    void pushPauseStatementExtraData(ByteCodeGenerateContext* context);

    // appends zero filled bytes right behind the bytecode that was pushed last;
    // used by the bytecodes carrying a variable length table in the code stream
    size_t pushTailData(size_t length)
    {
        size_t start = m_code.size();
        m_code.resizeWithUninitializedValues(start + length);
        memset(m_code.data() + start, 0, length);
        return start;
    }

    InterpretedCodeBlock* codeBlock() { return m_codeBlock; }
    template <typename CodeType>
    CodeType* peekCode(size_t position)
    {
        uint8_t* pos = m_code.data();
        pos = &pos[position];
        return (CodeType*)pos;
    }

    template <typename CodeType>
    size_t lastCodePosition()
    {
        return m_code.size() - sizeof(CodeType);
    }

    size_t currentCodeSize()
    {
        return m_code.size();
    }

    // adds m_code.size() to VMInstance::compiledByteCodeSize(); the disclaim
    // callback subtracts the same amount (m_code never changes after generation,
    // so nothing needs to be remembered). literal data and inline cache memory
    // are intentionally not counted — they can grow at runtime, which would
    // break the add/subtract symmetry
    void accountCompiledByteCodeSize();

    bool needsExtendedExecutionState() const
    {
        return m_needsExtendedExecutionState;
    }

    uint32_t survivalCount() const
    {
        return m_survivalCount;
    }

    void incrementSurvivalCount()
    {
        m_survivalCount++;
    }

    ExtendedNodeLOC computeNodeLOCFromByteCode(Context* c, size_t codePosition, InterpretedCodeBlock* cb, ByteCodeLOCData* locData);
    ExtendedNodeLOC computeNodeLOC(SourceRange src, ExtendedNodeLOC sourceElementStart, size_t index);
    void fillLOCData(Context* c, ByteCodeLOCData* locData);

    bool m_shouldClearStack : 1;
    bool m_isOwnerMayFreed : 1;
    bool m_needsExtendedExecutionState : 1;
    bool m_isAccounted : 1; // whether accountCompiledByteCodeSize() has run
    // number of bytecode registers used for bytecode operation like adding...moving...
    ByteCodeRegisterIndex m_requiredOperandRegisterNumber : REGISTER_INDEX_IN_BIT;
    // precomputed value of total register number which is "m_requiredTotalRegisterNumber + stack allocated variables size"
    ByteCodeRegisterIndex m_requiredTotalRegisterNumber : REGISTER_INDEX_IN_BIT;

    size_t m_lastUsedGcEpoch;
    uint32_t m_survivalCount;

    ByteCodeBlockData m_code;
    ByteCodeNumeralLiteralData m_numeralLiteralData;
    ByteCodeJumpFlowRecordData m_jumpFlowRecordData;

    // m_stringLiteralData only holds String addesses not to be deallocated by GC
    ByteCodeStringLiteralData m_stringLiteralData;
    // m_otherLiteralData only holds various typed addesses not to be deallocated by GC
    ByteCodeOtherLiteralData m_otherLiteralData;

    // the owner CodeBlock. this is a weak reference: the mark procedure of this kind
    // stops tracing it once the block becomes garbage (see getValidValueInByteCodeBlock),
    // so it must not be dereferenced from the disclaim callback without a liveness check.
    // while the block is in use the reference is traced as usual, so all mutator code
    // (codeBlock(), the interpreter, ...) can use it without any extra care
    InterpretedCodeBlock* m_codeBlock;
    // the VMInstance owning this block, reached through m_codeBlock at construction time
    // and cached here so that clearByteCodeBlock() can do its bookkeeping without walking
    // the (possibly already dead) CodeBlock. never traced -- the VMInstance outlives its
    // bytecode, and once it is gone isFinalized() stops us from touching it.
    // empty only for the stack allocated block used while generating bytecode (which never
    // reaches the GC), or once clearByteCodeBlockFromDisclaimGC has disposed of the block --
    // it is also the alive mark that proc checks, so it must not be assigned anywhere else.
    // it can double as that mark precisely because it is not word 0: GC_disclaim_and_reclaim
    // (GCutil reclaim.c) writes the free-list link into word 0 the moment the disclaim proc
    // first returns 0, then keeps re-invoking the proc on that same still-unreclaimed slot on
    // every later sweep; GC_clear_block() zeroes everything *except* word 0, so a sentinel
    // living there would read back that stale link -- not 0 -- on a revisit.
    Optional<VMInstance*> m_vm;
    Optional<ByteCodeCompressedLOCData*> m_locData;
};
} // namespace Escargot

#endif
