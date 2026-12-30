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

#ifndef __EscargotErrorObject__
#define __EscargotErrorObject__

#include "runtime/Object.h"

namespace Escargot {

class ByteCodeBlock;
struct StackTraceData;

enum class ErrorCode : uint8_t {
    None,
    ReferenceError,
    TypeError,
    SyntaxError,
    RangeError,
    URIError,
    EvalError,
    AggregateError,
    SuppressedError,
#if defined(ENABLE_WASM)
    WASMCompileError,
    WASMLinkError,
    WASMRuntimeError,
#endif
};


void installErrorCause(ExecutionState& state, Object* object, const Value& options);

class ErrorObject : public DerivedObject {
public:
    class Messages {
    public:
        static constexpr const char* NotImplemented = "Not implemented";
        static constexpr const char* IsNotDefined = "%s is not defined";
        static constexpr const char* IsNotInitialized = "Cannot access '%s' before initialization";
        static constexpr const char* DuplicatedIdentifier = "Identifier '%s' has already been declared";
        static constexpr const char* AssignmentToConstantVariable = "Assignment to constant variable '%s'";
        static constexpr const char* DefineProperty_Default = "Cannot define property '%s'";
        static constexpr const char* DefineProperty_LengthNotWritable = "Cannot modify property '%s': 'length' is not writable";
        static constexpr const char* DefineProperty_NotWritable = "Cannot modify non-writable property '%s'";
        static constexpr const char* DefineProperty_RedefineNotConfigurable = "Cannot redefine non-configurable property '%s'";
        // strict-mode assignment to a non-writable data property (V8 wording, distinct from
        // DefineProperty_NotWritable which is reserved for Object.defineProperty/TypedArray index sites)
        static constexpr const char* Assign_ToReadOnlyProperty = "Cannot assign to read only property '%s' of object '%s'";
        // strict-mode assignment to an accessor property that has a getter but no setter (V8 wording)
        static constexpr const char* Assign_ToGetterOnlyProperty = "Cannot set property %s of %s which has only a getter";
        static constexpr const char* DefineProperty_NotExtensible = "Cannot define property '%s': object is not extensible";
        static constexpr const char* DefineProperty_NotConfigurable = "Cannot delete property '%s': property is not configurable";
        static constexpr const char* ObjectToPrimitiveValue = "Cannot convert object to primitive value";
        static constexpr const char* NullToObject = "cannot convert null into object";
        static constexpr const char* UndefinedToObject = "cannot convert undefined into object";
        static constexpr const char* NOT_Callable = "Callee is not a function object";
        static constexpr const char* Not_Constructor = "Callee is not a constructor";
        static constexpr const char* Not_Constructor_Function = "%s is not a constructor";
        static constexpr const char* Not_Invoked_With_New = "%s must be invoked with \'new\'";
        static constexpr const char* Can_Not_Be_Destructed = "Right side of assignment cannot be destructured";
        static constexpr const char* Constructor_Return_Undefined = "constructor returns undefined";
        static constexpr const char* Get_FromUndefined = "Cannot get property '%s' of undefined";
        static constexpr const char* Get_FromNull = "Cannot get property '%s' of null";
        static constexpr const char* Set_ToUndefined = "Cannot set property '%s' of undefined";
        static constexpr const char* Set_ToNull = "Cannot set property '%s' of null";
        static constexpr const char* New_Target_Is_Undefined = "NewTarget is undefined";
        static constexpr const char* Class_Prototype_Is_Not_Object_Nor_Null = "Class extends object prototype property is not object nor null";
        static constexpr const char* Class_Extends_Value_Is_Not_Object_Nor_Null = "Class extends value is not object nor null";
        static constexpr const char* Initialized_This_Binding = "Super constructor may only be called once";
        static constexpr const char* UnInitialized_This_Binding = "Must call super constructor in derived class before accessing 'this' or returning from derived constructor";
        static constexpr const char* No_Super_Binding = "Invalid super binding";
        static constexpr const char* InvalidDerivedConstructorReturnValue = "Derived constructors may only return object or undefined";
        static constexpr const char* InvalidLHSInAssignment = "Invalid left-hand side in assignment";
        static constexpr const char* InstanceOf_NotFunction = "Invalid operand to 'instanceof': right expr is not a function object";
        static constexpr const char* InstanceOf_InvalidPrototypeProperty = "instanceof called on an object with an invalid prototype property";
        static constexpr const char* ArgumentsOrCaller_InStrictMode = "'caller' and 'arguments' are restricted function properties and cannot be accessed in this context.";
        static constexpr const char* FailedToLoadModule = "Failed to load module %s";
        static constexpr const char* CanNotMixBigIntWithOtherTypes = "Cannot mix BigInt and other types, use explicit conversions";
        static constexpr const char* CanNotConvertValueToIndex = "Cannot convert value to index";
        static constexpr const char* DivisionByZero = "Division by zero";
        static constexpr const char* Overflow = "overflow occurred";
        static constexpr const char* OutOfMemory = "out of memory";
        static constexpr const char* ExponentByNegative = "Exponent must be positive";
        static constexpr const char* BigIntTooLarge = "Maximum BigInt size exceeded";
        static constexpr const char* GlobalObject_ThisUndefinedOrNull = "%s: this value is undefined or null";
        static constexpr const char* GlobalObject_ThisNotObject = "%s: this value is not an object";
        static constexpr const char* GlobalObject_ThisNotRegExpObject = "%s: this value is not a RegExp object";
        static constexpr const char* GlobalObject_ThisNotConstructor = "%s: this value is not a Constructor";
        static constexpr const char* GlobalObject_ThisNotDateObject = "%s: this value is not a Date object";
        static constexpr const char* GlobalObject_ThisNotFunctionObject = "%s: this value is not a Function object";
        static constexpr const char* GlobalObject_ThisNotBoolean = "%s: this value is not Boolean nor Boolean object";
        static constexpr const char* GlobalObject_ThisNotNumber = "%s: this value is not Number nor Number object";
        static constexpr const char* GlobalObject_ThisNotString = "%s: this value is not String nor String object";
        static constexpr const char* GlobalObject_ThisNotTypedArrayObject = "%s: this value is not a Typed Array object";
        static constexpr const char* GlobalObject_ThisNotArrayBufferObject = "%s: this value is not an ArrayBuffer object";
        static constexpr const char* GlobalObject_ThisNotDataViewObject = "%s: this value is not a DataView object";
        static constexpr const char* GlobalObject_MalformedURI = "%s: malformed URI";
        static constexpr const char* GlobalObject_RangeError = "%s: invalid range";
        static constexpr const char* GlobalObject_FileNotExist = "%s: cannot load file";
        static constexpr const char* GlobalObject_NotExecutable = "%s: cannot run";
        static constexpr const char* GlobalObject_FirstArgumentNotObject = "%s: first argument is not an object";
        static constexpr const char* GlobalObject_SecondArgumentNotObject = "%s: second argument is not an object";
        static constexpr const char* GlobalObject_DescriptorNotObject = "%s: descriptor is not an object";
        static constexpr const char* GlobalObject_ToLocaleStringNotCallable = "%s: toLocaleString is not callable";
        static constexpr const char* GlobalObject_ToISOStringNotCallable = "%s: toISOString is not callable";
        static constexpr const char* GlobalObject_CallbackNotCallable = "%s: callback is not callable";
        static constexpr const char* GlobalObject_InvalidDate = "%s: Invalid Date";
        static constexpr const char* GlobalObject_JAError = "%s: JA error";
        static constexpr const char* GlobalObject_JOError = "%s: JO error";
        static constexpr const char* GlobalObject_RadixInvalidRange = "%s: radix is invalid range";
        static constexpr const char* GlobalObject_NotDefineable = "%s: cannot define property";
        static constexpr const char* GlobalObject_FirstArgumentNotObjectAndNotNull = "%s: first argument is not an object and not null";
        static constexpr const char* GlobalObject_ReduceError = "%s: reduce of empty array with no initial value";
        static constexpr const char* GlobalObject_FirstArgumentNotCallable = "%s: first argument is not callable";
        static constexpr const char* GlobalObject_FirstArgumentNotString = "%s: first argument is not a string";
        static constexpr const char* GlobalObject_FirstArgumentInvalidLength = "%s: first arugment is an invalid length value";
        static constexpr const char* GlobalObject_InvalidArrayBufferOffset = "%s: ArrayBuffer length minus the byteOffset is not a multiple of the element size";
        static constexpr const char* GlobalObject_InvalidArrayBufferSize = "%s: ArrayBuffer buffer allocation failed";
        static constexpr const char* GlobalObject_InvalidArrayLength = "Invalid array length";
        static constexpr const char* GlobalObject_DetachedBuffer = "%s: Detached buffer cannot be used here";
        static constexpr const char* GlobalObject_ConstructorRequiresNew = "Constructor requires 'new'";
        static constexpr const char* GlobalObject_CalledOnIncompatibleReceiver = "%s: called on incompatible receiver";
        static constexpr const char* GlobalObject_IllegalFirstArgument = "%s: illegal first argument";
        static constexpr const char* String_InvalidStringLength = "Invalid string length";
        static constexpr const char* CanNotReadPrivateMember = "Cannot read private member %s from an object whose class did not declare it";
        static constexpr const char* CanNotWritePrivateMember = "Cannot write private member %s from an object whose class did not declare it";
        static constexpr const char* CanNotRedefinePrivateMember = "Cannot add private field %s with same name twice";
#if defined(ENABLE_CODE_CACHE)
        static constexpr const char* CodeCache_Loaded_StaticError = "[CodeCache] Default Error Message of ThrowStaticError: %s";
#endif
#if defined(ENABLE_WASM)
        static constexpr const char* WASM_CompileError = "[WASM] Module compile error";
        static constexpr const char* WASM_FuncCallError = "[WASM] Function call error";
        static constexpr const char* WASM_ReadImportsError = "[WASM] Error while reading each import element of module with importObject";
        static constexpr const char* WASM_InstantiateModuleError = "[WASM] Instantiate WebAssembly module error";
        static constexpr const char* WASM_SetToGlobalConstValue = "%s: [WASM] Set to Global constant value";
#endif
    };

    static void throwBuiltinError(ExecutionState& state, ErrorCode code, const char* templateString)
    {
        throwBuiltinError(state, code, String::emptyString(), false, String::emptyString(), templateString);
    }

    static void throwBuiltinError(ExecutionState& state, ErrorCode code, const char* templateString, AtomicString templateDataString)
    {
        throwBuiltinError(state, code, templateDataString.string(), false, String::emptyString(), templateString);
    }

    static void throwBuiltinError(ExecutionState& state, ErrorCode code, const char* templateString, String* templateDataString)
    {
        throwBuiltinError(state, code, templateDataString, false, String::emptyString(), templateString);
    }

    // like throwBuiltinError above, but for templateStrings containing two '%s' placeholders,
    // substituted in order by templateDataString1 and templateDataString2 respectively.
    static void throwBuiltinError(ExecutionState& state, ErrorCode code, const char* templateString, String* templateDataString1, String* templateDataString2);

    static ErrorObject* createBuiltinError(ExecutionState& state, ErrorCode code, const char* templateString, bool fillStackInfo = true)
    {
        return createBuiltinError(state, code, String::emptyString(), false, String::emptyString(), templateString, fillStackInfo);
    }

    static ErrorObject* createError(ExecutionState& state, ErrorCode code, String* errorMessage, bool fillStackInfo = true);
    static ErrorObject* createBuiltinError(ExecutionState& state, ErrorCode code, String* objectName, bool prototype, String* functionName, const char* templateString, bool fillStackInfo = true);
    static void throwBuiltinError(ExecutionState& state, ErrorCode code, String* objectName, bool prototype, String* functionName, const char* templateString);
    static void throwBuiltinError(ExecutionState& state, ErrorCode code, String* errorMessage);

    ErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
    void updateStackTraceData(ExecutionState& state);

    virtual bool isErrorObject() const override
    {
        return true;
    }

    String* stackString(ExecutionState& state, bool includeException = true);

    Optional<StackTraceData*> stackTraceData()
    {
        return m_stackTraceData;
    }

    void setStackTraceData(StackTraceData* d)
    {
        m_stackTraceData = d;
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

private:
    CompressibleHeapPointer<StackTraceData> m_stackTraceData;
};

class ReferenceErrorObject : public ErrorObject {
public:
    ReferenceErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class TypeErrorObject : public ErrorObject {
public:
    TypeErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class SyntaxErrorObject : public ErrorObject {
public:
    SyntaxErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class RangeErrorObject : public ErrorObject {
public:
    RangeErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class URIErrorObject : public ErrorObject {
public:
    URIErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class EvalErrorObject : public ErrorObject {
public:
    EvalErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class AggregateErrorObject : public ErrorObject {
public:
    AggregateErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class SuppressedErrorObject : public ErrorObject {
public:
    SuppressedErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false, Value error = Value(), Value suppressed = Value());
};

#if defined(ENABLE_WASM)
class WASMCompileErrorObject : public ErrorObject {
public:
    WASMCompileErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class WASMLinkErrorObject : public ErrorObject {
public:
    WASMLinkErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};

class WASMRuntimeErrorObject : public ErrorObject {
public:
    WASMRuntimeErrorObject(ExecutionState& state, Object* proto, String* errorMessage, bool fillStackInfo = true, bool triggerCallback = false);
};
#endif
} // namespace Escargot

#endif
