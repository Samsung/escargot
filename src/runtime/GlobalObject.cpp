/*
 *  Copyright (C) 2016 Samsung Electronics Co., Ltd. All Rights Reserved
 *  Copyright (C) 1999-2002 Harri Porten (porten@kde.org)
 *  Copyright (C) 2001 Peter Kelly (pmk@post.com)
 *  Copyright (C) 2003, 2004, 2005, 2006, 2007, 2008, 2009, 2012 Apple Inc. All rights reserved.
 *  Copyright (C) 2007 Cameron Zwarich (cwzwarich@uwaterloo.ca)
 *  Copyright (C) 2007 Maks Orlovich
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Library General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Library General Public License for more details.
 *
 *  You should have received a copy of the GNU Library General Public License
 *  along with this library; see the file COPYING.LIB.  If not, write to
 *  the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 *  Boston, MA 02110-1301, USA.
 *
 */

#include "Escargot.h"
#include "runtime/GlobalObject.h"
#include "heap/Heap.h"
#include "runtime/Context.h"
#if defined(ESCARGOT_V8_COMPAT)
#include "runtime/V8SourcePolicy.h"
#endif
#include "runtime/ArrayObject.h"
#include "runtime/ErrorObject.h"
#include "runtime/StringObject.h"
#include "runtime/NumberObject.h"
#include "runtime/BooleanObject.h"
#include "runtime/SymbolObject.h"
#include "runtime/BigIntObject.h"
#include "runtime/DateObject.h"
#include "runtime/NativeFunctionObject.h"
#include "runtime/GlobalObject.h"
#include "runtime/DisposableObject.h"
#include "runtime/EnvironmentRecord.h"
#include "runtime/Environment.h"
#include "parser/Lexer.h"
#include "parser/Script.h"
#include "parser/ScriptParser.h"
#include "heap/LeakCheckerBridge.h"
#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
#include "intl/IntlCollator.h"
#endif
#include "util/PowerOfTwoInteger.h"
#include "double-conversion.h"

namespace Escargot {

void* GlobalObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::GlobalObject))) {
        GC_word bitmap[(sizeof(GlobalObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        Object::fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(GlobalObject, m_context) / 4);
        GC_set_bit(bitmap, offsetof(GlobalObject, m_regexpPrototypePristineStructure) / 4);
#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
        GC_set_bit(bitmap, offsetof(GlobalObject, m_intlLegacyConstructedSymbol) / 4);
        GC_set_bit(bitmap, offsetof(GlobalObject, m_defaultCollator) / 4);
        for (size_t i = 0; i < 3; ++i) {
            GC_set_bit(bitmap, offsetof(GlobalObject, m_defaultDateTimeFormat) / 4 + i);
        }
#endif
#if defined(ENABLE_ICU) && defined(ENABLE_INTL_NUMBERFORMAT)
        GC_set_bit(bitmap, offsetof(GlobalObject, m_defaultNumberFormat) / 4);
#endif
#define MARK_BUILTIN_VALUE(builtin, TYPE, objName) \
    GC_set_bit(bitmap, offsetof(GlobalObject, m_##builtin) / 4);
        GLOBALOBJECT_BUILTIN_ALL_LIST(MARK_BUILTIN_VALUE)
#undef MARK_BUILTIN_VALUE
        Heap::initializeCompressedType(Heap::CompressedType::GlobalObject, size, bitmap, sizeof(GlobalObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::GlobalObject, size);
#else
    return GC_MALLOC(size);
#endif
}

FunctionObject* Object::defineBuiltinFunction(ExecutionState& state, const AtomicString& name, NativeFunctionPointer fn, size_t argc)
{
    NativeFunctionObject* fnObject = new NativeFunctionObject(state, NativeFunctionInfo(name, fn, argc, NativeFunctionInfo::Strict));
    directDefineOwnProperty(state, ObjectPropertyName(name),
                            ObjectPropertyDescriptor(fnObject,
                                                     (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    return fnObject;
}

GlobalObject::GlobalObject(ExecutionState& state)
#if defined(ENABLE_MUTABLE_GLOBAL_PROTOTYPE)
    : PrototypeObject(state, Object::createBuiltinObjectPrototype(state))
#else
    : ImmutablePrototypeObject(state, Object::createBuiltinObjectPrototype(state))
#endif
    , m_context(state.context())
#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
    , m_intlLegacyConstructedSymbol(nullptr)
#endif
#define INIT_BUILTIN_VALUE(builtin, TYPE, objName) \
    , m_##builtin(nullptr)

          GLOBALOBJECT_BUILTIN_ALL_LIST(INIT_BUILTIN_VALUE)
#undef INIT_BUILTIN_VALUE
{
    // m_objectPrototype should be initialized ahead of any other builtins
    Object* prototype = m_prototype;
    m_objectPrototype = prototype;

    Object::setGlobalIntrinsicObject(state);
}

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
Object* GlobalObject::defaultCollator(ExecutionState& state)
{
    if (auto cached = m_defaultCollator.get()) {
        return cached.value();
    }
    Object* collator = IntlCollator::create(state, state.context(), Value(), Value());
    m_defaultCollator = collator;
    return collator;
}

Symbol* GlobalObject::intlLegacyConstructedSymbol()
{
    if (!m_intlLegacyConstructedSymbol) {
        m_intlLegacyConstructedSymbol = new Symbol(String::fromASCII("IntlLegacyConstructedSymbol"));
    }
    return m_intlLegacyConstructedSymbol;
}
#endif

void GlobalObject::initializeBuiltins(ExecutionState& state)
{
    // m_objectPrototype has been initialized ahead of any other builtins
    ASSERT(!!m_objectPrototype);

    /*
       initialize all global builtin properties by calling initialize##objName method
       Object, Function and other prerequisite builtins are installed ahead
    */
#define DECLARE_BUILTIN_INIT_FUNC(OBJNAME, objName, ARG) \
    initialize##objName(state);

    GLOBALOBJECT_BUILTIN_OBJECT_LIST(DECLARE_BUILTIN_INIT_FUNC, )
#undef DECLARE_BUILTIN_INIT_FUNC
}

Value builtinSpeciesGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    return thisValue;
}

#if defined(ESCARGOT_ENABLE_TEST)
static Value builtinIsFunctionAllocatedOnStack(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    bool result = false;

    Value arg = argv[0];
    if (arg.isObject() && arg.asObject()->isScriptFunctionObject()) {
        result = arg.asObject()->asScriptFunctionObject()->interpretedCodeBlock()->canAllocateEnvironmentOnStack();
    }

    return Value(result);
}

static Value builtinIsBlockAllocatedOnStack(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    bool result = false;

    Value arg = argv[0];
    auto blockIndex = argv[1].toInt32(state);
    if (arg.isObject() && arg.asObject()->isScriptFunctionObject()) {
        auto bi = arg.asObject()->asScriptFunctionObject()->interpretedCodeBlock()->blockInfo((uint16_t)blockIndex);
        if (bi) {
            result = bi->canAllocateEnvironmentOnStack();
        }
    }

    return Value(result);
}
#endif

static Value builtinEval(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    NativeFunctionObject* fn = (NativeFunctionObject*)state.resolveCallee();
    Context* realm = fn->codeBlock()->context();
    return realm->globalObject()->eval(state, argv[0]);
}

static Value builtinDisposableStackConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget.hasValue()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

    // Let disposableStack be ? OrdinaryCreateFromConstructor(NewTarget, "%DisposableStack.prototype%", « [[DisposableState]], [[DisposeCapability]] »).
    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* constructorRealm) -> Object* {
        return constructorRealm->globalObject()->disposableStackPrototype();
    });
    // Set disposableStack.[[DisposableState]] to pending.
    // Set disposableStack.[[DisposeCapability]] to NewDisposeCapability().
    // Return disposableStack.
    return new DisposableStackObject(state, proto);
}

#define RESOLVE_THIS_BINDING_TO_DISPOSABLE_STACK(NAME, OBJ, BUILT_IN_METHOD)                                                                                                                                                                           \
    if (!thisValue.isObject() || !thisValue.asObject()->isDisposableStackObject()) {                                                                                                                                                                   \
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().OBJ.string(), true, state.context()->staticStrings().BUILT_IN_METHOD.string(), ErrorObject::Messages::GlobalObject_CalledOnIncompatibleReceiver); \
    }                                                                                                                                                                                                                                                  \
    DisposableStackObject* NAME = thisValue.asObject()->asDisposableStackObject();

static Value builtinDisposableStackUse(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_STACK(s, DisposableStack, use);
    return s->use(state, argv[0]);
}

static Value builtinDisposableStackDispose(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_STACK(s, DisposableStack, dispose);
    s->dispose(state);
    return Value();
}

static Value builtinDisposableStackAdopt(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_STACK(s, DisposableStack, adopt);
    return s->adopt(state, argv[0], argv[1]);
}

static Value builtinDisposableStackDefer(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_STACK(s, DisposableStack, defer);
    s->defer(state, argv[0]);
    return Value();
}

static Value builtinDisposableStackMove(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_STACK(s, DisposableStack, move);
    return s->move(state);
}

static Value builtinDisposableStackGetDisposed(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_STACK(s, DisposableStack, disposed);
    return Value(s->disposed());
}

static Value builtinAsyncDisposableStackConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget.hasValue()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

    // Let asyncDisposableStack be ? OrdinaryCreateFromConstructor(NewTarget, "%AsyncDisposableStack.prototype%", « [[AsyncDisposableState]], [[DisposeCapability]] »).
    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* constructorRealm) -> Object* {
        return constructorRealm->globalObject()->asyncDisposableStackPrototype();
    });
    // Set asyncDisposableStack.[[AsyncDisposableState]] to pending.
    // Set asyncDisposableStack.[[DisposeCapability]] to NewDisposeCapability().
    // Return asyncDisposableStack.
    return new AsyncDisposableStackObject(state, proto);
}

#define RESOLVE_THIS_BINDING_TO_DISPOSABLE_ASYNC_STACK(NAME, OBJ, BUILT_IN_METHOD)                                                                                                                                                                     \
    if (!thisValue.isObject() || !thisValue.asObject()->isAsyncDisposableStackObject()) {                                                                                                                                                              \
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().OBJ.string(), true, state.context()->staticStrings().BUILT_IN_METHOD.string(), ErrorObject::Messages::GlobalObject_CalledOnIncompatibleReceiver); \
    }                                                                                                                                                                                                                                                  \
    AsyncDisposableStackObject* NAME = thisValue.asObject()->asAsyncDisposableStackObject();

static Value builtinAsyncDisposableStackUse(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_ASYNC_STACK(s, AsyncDisposableStack, use);
    return s->use(state, argv[0]);
}

static Value builtinAsyncDisposableStackAsyncDispose(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If asyncDisposableStack does not have an [[AsyncDisposableState]] internal slot, then
    if (!thisValue.isObject() || !thisValue.asObject()->isAsyncDisposableStackObject()) {
        // Perform ! Call(promiseCapability.[[Reject]], undefined, « a newly created TypeError object »).
        auto promiseCapability = PromiseObject::newPromiseCapability(state, state.context()->globalObject()->promise());
        Value argv(ErrorObject::createBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().AsyncDisposableStack.string(), true,
                                                   state.context()->staticStrings().asyncDispose.string(), ErrorObject::Messages::GlobalObject_CalledOnIncompatibleReceiver, true));
        Object::call(state, promiseCapability.m_rejectFunction, Value(), 1, &argv);
        // Return promiseCapability.[[Promise]].
        return promiseCapability.m_promise;
    }
    AsyncDisposableStackObject* s = thisValue.asObject()->asAsyncDisposableStackObject();
    return s->asyncDispose(state);
}

static Value builtinAsyncDisposableStackAdopt(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_ASYNC_STACK(s, AsyncDisposableStack, adopt);
    return s->adopt(state, argv[0], argv[1]);
}

static Value builtinAsyncDisposableStackDefer(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_ASYNC_STACK(s, AsyncDisposableStack, defer);
    s->defer(state, argv[0]);
    return Value();
}

static Value builtinAsyncDisposableStackMove(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_ASYNC_STACK(s, AsyncDisposableStack, move);
    return s->move(state);
}

static Value builtinAsyncDisposableStackGetDisposed(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    RESOLVE_THIS_BINDING_TO_DISPOSABLE_ASYNC_STACK(s, AsyncDisposableStack, disposed);
    return Value(s->disposed());
}

// Virtual identifiers (e.g. a browser's indexed and named window properties)
// belong to this global object's realm, so the callback runs in its context
// even when code of another realm accesses this object through a proxy.
static Value callVirtualIdentifierCallback(ExecutionState& state, Context* context, const Value& name)
{
    if (state.context() == context) {
        return context->virtualIdentifierCallback()(state, name);
    }
    ExecutionState newState(context);
    return context->virtualIdentifierCallback()(newState, name);
}

ObjectHasPropertyResult GlobalObject::hasProperty(ExecutionState& state, const ObjectPropertyName& P)
{
    ObjectHasPropertyResult hasResult = Object::hasProperty(state, P);
    if (!hasResult.hasProperty() && UNLIKELY((bool)m_context->virtualIdentifierCallback())) {
        Object* target = getPrototypeObject(state);
        while (target) {
            ObjectHasPropertyResult targetHasProperty = target->hasProperty(state, P);
            if (targetHasProperty.hasProperty()) {
                return hasResult;
            }
            target = target->getPrototypeObject(state);
        }
        Value virtialIdResult = callVirtualIdentifierCallback(state, m_context, P.toPlainValue());
        if (!virtialIdResult.isEmpty()) {
            return ObjectHasPropertyResult(ObjectGetResult(virtialIdResult, true, true, true));
        }
    }

    return hasResult;
}

ObjectGetResult GlobalObject::getOwnProperty(ExecutionState& state, const ObjectPropertyName& P)
{
#if defined(ENABLE_TEMPORAL) && defined(ENABLE_RUNTIME_ICU_BINDER)
    if (UNLIKELY(m_temporalAvailability == TemporalAvailability::Pending)
        && !P.isUIntType()
        && P.objectStructurePropertyName() == state.context()->staticStrings().lazyCapitalTemporal()) {
        ensureTemporalAvailability(state);
    }
#endif
    ObjectGetResult r = Object::getOwnProperty(state, P);
    if (!r.hasValue() && UNLIKELY((bool)m_context->virtualIdentifierCallback())) {
        Object* target = getPrototypeObject(state);
        while (target) {
            auto result = target->getOwnProperty(state, P);
            if (result.hasValue()) {
                return r;
            }
            target = target->getPrototypeObject(state);
        }
        Value virtialIdResult = callVirtualIdentifierCallback(state, m_context, P.toPlainValue());
        if (!virtialIdResult.isEmpty())
            return ObjectGetResult(virtialIdResult, true, true, true);
    }
    return r;
}

#if defined(ENABLE_TEMPORAL) && defined(ENABLE_RUNTIME_ICU_BINDER)
bool GlobalObject::defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc)
{
    if (UNLIKELY(m_temporalAvailability == TemporalAvailability::Pending)
        && !P.isUIntType()
        && P.objectStructurePropertyName() == state.context()->staticStrings().lazyCapitalTemporal()) {
        ensureTemporalAvailability(state);
    }
    return DerivedObject::defineOwnProperty(state, P, desc);
}

bool GlobalObject::deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& P)
{
    if (UNLIKELY(m_temporalAvailability == TemporalAvailability::Pending)
        && !P.isUIntType()
        && P.objectStructurePropertyName() == state.context()->staticStrings().lazyCapitalTemporal()) {
        // Deleting the configurable placeholder needs no ICU version check.
        m_temporalAvailability = TemporalAvailability::Unsupported;
        if (!Object::deleteOwnProperty(state, P)) {
            m_temporalAvailability = TemporalAvailability::Pending;
            return false;
        }
        return true;
    }
    return Object::deleteOwnProperty(state, P);
}

void GlobalObject::enumeration(ExecutionState& state, bool (*callback)(ExecutionState& state, Object* self, const ObjectPropertyName&, const ObjectStructurePropertyDescriptor& desc, void* data), void* data, bool shouldSkipSymbolKey)
{
    ensureTemporalAvailability(state);
    Object::enumeration(state, callback, data, shouldSkipSymbolKey);
}
#endif

Value GlobalObject::eval(ExecutionState& state, const Value& arg)
{
#if defined(ESCARGOT_V8_COMPAT)
    Value source = V8SourcePolicy::check(state, arg, false);
#else
    const Value& source = arg;
#endif
    if (source.isString()) {
        if (UNLIKELY((bool)state.context()->securityPolicyCheckCallback())) {
            Value checkMSG = state.context()->securityPolicyCheckCallback()(state, true);
            if (!checkMSG.isEmpty()) {
                ASSERT(checkMSG.isString());
                ErrorObject::throwBuiltinError(state, ErrorCode::EvalError, checkMSG.asString());
                return Value();
            }
        }
        ScriptParser parser(state.context());
        bool strictFromOutside = false;
        auto outer = state.resolveOuterScript();
        bool inherit = outer && outer->context() == m_context;
        auto* sourceName = inherit && outer->hostDefinedData() ? outer->srcName() : state.context()->staticStrings().lazyEvalCode().string();
        Script* script = parser.initializeScript(nullptr, 0, ScriptSource::createFromString(source.asString()), sourceName, nullptr, false, true, false, false, strictFromOutside, false, false, false, true).scriptThrowsExceptionIfParseError(state);
        if (inherit)
            script->inheritHostDefinedData(outer.value());
        // In case of indirect call, use global execution context
        ExtendedExecutionState stateForNewGlobal(m_context);
        return script->execute(stateForNewGlobal, true, script->topCodeBlock()->isStrict());
    }
    return source;
}

Value GlobalObject::evalLocal(ExecutionState& state, const Value& arg, Value thisValue,
                              InterpretedCodeBlock* parentCodeBlock, bool inWithOperation, bool isInParameterScope)
{
#if defined(ESCARGOT_V8_COMPAT)
    Value source = V8SourcePolicy::check(state, arg, false);
#else
    const Value& source = arg;
#endif
    if (source.isString()) {
        if (UNLIKELY((bool)state.context()->securityPolicyCheckCallback())) {
            Value checkMSG = state.context()->securityPolicyCheckCallback()(state, true);
            if (!checkMSG.isEmpty()) {
                ASSERT(checkMSG.isString());
                ErrorObject::throwBuiltinError(state, ErrorCode::EvalError, checkMSG.asString());
                return Value();
            }
        }
        ScriptParser parser(state.context());
        ExecutionState* current = &state;
        bool isRunningEvalOnFunction = state.resolveCallee();
        bool strictFromOutside = state.inStrictMode();
        while (current != nullptr) {
            if (current->lexicalEnvironment()->record()->isDeclarativeEnvironmentRecord()) {
                strictFromOutside = current->inStrictMode();
                break;
            } else if (current->lexicalEnvironment()->record()->isGlobalEnvironmentRecord()) {
                strictFromOutside = current->inStrictMode();
                break;
            }
            current = current->parent();
        }

        bool allowNewTarget = false;
        auto thisEnvironment = state.getThisEnvironment();
        if (thisEnvironment->isDeclarativeEnvironmentRecord() && thisEnvironment->asDeclarativeEnvironmentRecord()->isFunctionEnvironmentRecord()) {
            allowNewTarget = true;
        }

        Script* script = parser.initializeScript(nullptr, 0, ScriptSource::createFromString(source.asString()), state.context()->staticStrings().lazyEvalCode().string(), parentCodeBlock,
                                                 false, true, isRunningEvalOnFunction, inWithOperation, strictFromOutside, parentCodeBlock->allowSuperCall(),
                                                 parentCodeBlock->allowSuperProperty(), allowNewTarget, true)
                             .scriptThrowsExceptionIfParseError(state);
        return script->executeLocal(state, thisValue, parentCodeBlock, script->topCodeBlock()->isStrict(), isRunningEvalOnFunction, isInParameterScope);
    }
#if defined(ESCARGOT_V8_COMPAT)
    // A non-string result of direct eval falls back to the ordinary builtin.
    if (state.context()->vmInstance()->v8Data())
        return eval(state, source);
#endif
    return source;
}

// there is optimizer bug on arm64-gcc :(
#if defined(CPU_ARM64) && defined(COMPILER_GCC)
#define ATTRIBUTE_NO_OPTIMIZE_IF_ARM64_GCC ATTRIBUTE_NO_OPTIMIZE
#else
#define ATTRIBUTE_NO_OPTIMIZE_IF_ARM64_GCC
#endif

ATTRIBUTE_NO_OPTIMIZE_IF_ARM64_GCC static Value builtinParseInt(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value ret;

    // 1. Let inputString be ToString(string).
    Value input = argv[0];
    String* s = input.toString(state);

    // 2. Let S be a newly created substring of inputString consisting of the first character that is not a StrWhiteSpaceChar
    //    and all characters following that character. (In other words, remove leading white space.)
    unsigned p = 0;
    unsigned strLen = s->length();

    for (; p < strLen; p++) {
        if (!(EscargotLexer::isWhiteSpaceOrLineTerminator(s->charAt(p))))
            break;
    }

    // 3. Let sign be 1.
    // 4. If S is not empty and the first character of S is a minus sign -, let sign be −1.
    // 5. If S is not empty and the first character of S is a plus sign + or a minus sign -, then remove the first character from S.
    double sign = 1;
    if (p < strLen) {
        if (s->charAt(p) == '+') {
            p++;
        } else if (s->charAt(p) == '-') {
            sign = -1;
            p++;
        }
    }

    // 6. Let R = ToInt32(radix).
    // 7. Let stripPrefix be true.
    // 8. If R ≠ 0, then
    //    b. If R 16, let stripPrefix be false.
    // 9. Else, R = 0
    //    a. Let R = 10.
    // 10. If stripPrefix is true, then
    //     a. If the length of S is at least 2 and the first two characters of S are either “0x” or “0X”, then remove the first two characters from S and let R = 16.
    // 11. If S contains any character that is not a radix-R digit, then let Z be the substring of S consisting of all characters
    //     before the first such character; otherwise, let Z be S.
    int radix = 0;
    if (argc >= 2) {
        radix = argv[1].toInt32(state);
    }
    if ((radix == 0 || radix == 16) && strLen - p >= 2 && s->charAt(p) == '0' && (s->charAt(p + 1) == 'x' || s->charAt(p + 1) == 'X')) {
        radix = 16;
        p += 2;
    }
    if (radix == 0)
        radix = 10;

    // 8.a If R < 2 or R > 36, then return NaN.
    if (radix < 2 || radix > 36)
        return Value(Value::NanInit);

    // 13. Let mathInt be the mathematical integer value that is represented by Z in radix-R notation,
    //     using the letters AZ and az for digits with values 10 through 35. (However, if R is 10 and Z contains more than 20 significant digits,
    //     every significant digit after the 20th may be replaced by a 0 digit, at the option of the implementation;
    //     and if R is not 2, 4, 8, 10, 16, or 32, then mathInt may be an implementation-dependent approximation to the mathematical integer value
    //     that is represented by Z in radix-R notation.)
    // 14. Let number be the Number value for mathInt.
    bool sawDigit = false;
    unsigned digitStart = p;
    double number = 0.0;
    while (p < strLen) {
        int digit = parseDigit(s->charAt(p), radix);
        if (digit == -1)
            break;
        sawDigit = true;
        number *= radix;
        number += digit;
        p++;
    }

    // 12. If Z is empty, return NaN.
    if (!sawDigit)
        return Value(Value::NanInit);

    if (radix == 10 && p - digitStart > 15) {
        while (digitStart < p && s->charAt(digitStart) == '0') {
            digitStart++;
        }
    }
    if (radix == 10 && p - digitStart > 15) {
        // The per-digit double operations can round more than once. Convert
        // the complete decimal integer and round only at the end instead.
        auto digits = s->substring(digitStart, p)->toNonGCUTF8StringData();
        double_conversion::StringToDoubleConverter converter(double_conversion::StringToDoubleConverter::NO_FLAGS,
                                                             0.0, std::numeric_limits<double>::quiet_NaN(), nullptr, nullptr);
        int processedCharacters = 0;
        number = converter.StringToDouble(digits.data(), static_cast<int>(digits.size()), &processedCharacters);
    }

    if (radix != 10 && p - digitStart > 10) {
        unsigned bitsPerDigit = 0;
        switch (radix) {
        case 2:
            bitsPerDigit = 1;
            break;
        case 4:
            bitsPerDigit = 2;
            break;
        case 8:
            bitsPerDigit = 3;
            break;
        case 16:
            bitsPerDigit = 4;
            break;
        case 32:
            bitsPerDigit = 5;
            break;
        default:
            break;
        }
        if (bitsPerDigit && p - digitStart > 53 / bitsPerDigit) {
            // Power-of-two radices require correctly rounded mathematical integers.
            PowerOfTwoInteger integer;
            for (unsigned i = digitStart; i < p; ++i) {
                integer.append(parseDigit(s->charAt(i), radix), bitsPerDigit);
            }
            number = integer.toDouble();
        }
    }

    // 15. Return sign × number.
    return Value(Value::DoubleToIntConvertibleTestNeeds, sign * number);
}

static Value builtinParseFloat(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // 1. Let inputString be ToString(string).
    Value input = argv[0];
    String* s = input.toString(state);
    size_t strLen = s->length();

    if (strLen == 1) {
        if (s->charAt(0) >= '0' && s->charAt(0) <= '9')
            return Value(s->charAt(0) - '0');
        return Value(Value::NanInit);
    }

    // 2, Let trimmedString be a substring of inputString consisting of the leftmost character
    //    that is not a StrWhiteSpaceChar and all characters to the right of that character.
    //    (In other words, remove leading white space.)
    unsigned p = 0;
    unsigned len = s->length();

    for (; p < len; p++) {
        if (!(EscargotLexer::isWhiteSpaceOrLineTerminator(s->charAt(p))))
            break;
    }

    // empty string
    if (p == len)
        return Value(Value::NanInit);

    // 3. If neither trimmedString nor any prefix of trimmedString satisfies the syntax of
    //    a StrDecimalLiteral (see 9.3.1), return NaN.
    // 4. Let numberString be the longest prefix of trimmedString, which might be trimmedString itself,
    //    that satisfies the syntax of a StrDecimalLiteral.
    auto u8Str = s->substring(p, len)->toNonGCUTF8StringData();
    double_conversion::StringToDoubleConverter converter(double_conversion::StringToDoubleConverter::ALLOW_TRAILING_JUNK,
                                                         std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
                                                         "Infinity", nullptr);
    int processedCharacters = 0;
    double number = converter.StringToDouble(u8Str.data(), static_cast<int>(u8Str.size()), &processedCharacters);

    // 5. Return the Number value for the MV of numberString.
    return Value(Value::DoubleToIntConvertibleTestNeeds, number);
}

static Value builtinIsFinite(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    double num = argv[0].toNumber(state);
    if (std::isnan(num) || num == std::numeric_limits<double>::infinity() || num == -std::numeric_limits<double>::infinity())
        return Value(Value::False);
    else
        return Value(Value::True);
}

static Value builtinIsNaN(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    double num = argv[0].toNumber(state);
    if (std::isnan(num)) {
        return Value(Value::True);
    }
    return Value(Value::False);
}

/* ES5 15.1.3 URI Handling Functions */

// [uriReserved] ; / ? : @ & = + $ ,
inline static bool isURIReservedOrSharp(char16_t ch)
{
    return ch == ';' || ch == '/' || ch == '?' || ch == ':' || ch == '@' || ch == '&'
        || ch == '=' || ch == '+' || ch == '$' || ch == ',' || ch == '#';
}

inline static bool isURIAlpha(char16_t ch)
{
    return ('a' <= ch && ch <= 'z') || ('A' <= ch && ch <= 'Z');
}

inline static bool isURIMark(char16_t ch)
{
    return (ch == '-' || ch == '_' || ch == '.' || ch == '!' || ch == '~' || ch == '*'
            || ch == '\'' || ch == '(' || ch == ')');
}

inline static bool isDecimalDigit(char16_t ch)
{
    return ('0' <= ch && ch <= '9');
}

inline static bool isHexadecimalDigit(char16_t ch)
{
    return isDecimalDigit(ch) || ('A' <= ch && ch <= 'F') || ('a' <= ch && ch <= 'f');
}

inline static bool twocharToHexaDecimal(char16_t ch1, char16_t ch2, unsigned char* res)
{
    if (!isHexadecimalDigit(ch1) || !isHexadecimalDigit(ch2))
        return false;
    *res = (((ch1 & 0x10) ? (ch1 & 0xf) : ((ch1 & 0xf) + 9)) << 4)
        | ((ch2 & 0x10) ? (ch2 & 0xf) : ((ch2 & 0xf) + 9));
    return true;
}

inline static bool codeUnitToHexaDecimal(String* str, size_t start, unsigned char* res)
{
    ASSERT(str && str->length() > start + 2);
    if (str->charAt(start) != '%')
        return false;
    bool succeed = twocharToHexaDecimal(str->charAt(start + 1), str->charAt(start + 2), res);
    // The two most significant bits of res should be 10.
    return succeed && (*res & 0xC0) == 0x80;
}

static Value decode(ExecutionState& state, String* uriString, bool noComponent, String* funcName)
{
    String* globalObjectString = state.context()->staticStrings().GlobalObject.string();
    StringBuilder unescaped;
    size_t strLen = uriString->length();

    for (size_t i = 0; i < strLen; i++) {
        char16_t t = uriString->charAt(i);
        if (t != '%') {
            unescaped.appendChar(t, &state);
        } else {
            size_t start = i;
            if (i + 2 >= strLen)
                ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
            char16_t next = uriString->charAt(i + 1);
            char16_t nextnext = uriString->charAt(i + 2);

            // char to hex
            unsigned char b = 0;
            if (!twocharToHexaDecimal(next, nextnext, &b))
                ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
            i += 2;

            // most significant bit in b is 0
            if (!(b & 0x80)) {
                // let C be the character with code unit value B.
                // if C is not in reservedSet, then let S be the String containing only the character C.
                // else, C is in reservedSet, Let S be the substring of string from position start to position k included.
                const char16_t c = b & 0x7f;
                if (noComponent && isURIReservedOrSharp(c)) {
                    unescaped.appendSubString(uriString, start, start + 3, &state);
                } else {
                    unescaped.appendChar(c, &state);
                }
            } else { // most significant bit in b is 1
                unsigned char b_tmp = b;
                int n = 1;
                while (n < 5) {
                    b_tmp <<= 1;
                    if ((b_tmp & 0x80) == 0) {
                        break;
                    }
                    n++;
                }
                if (n == 1 || n == 5 || (i + (3 * (n - 1)) >= strLen)) {
                    ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
                }
                unsigned char octets[4];
                octets[0] = b;

                int j = 1;
                while (j < n) {
                    if (!codeUnitToHexaDecimal(uriString, ++i, &b)) // "%XY" type
                        ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
                    i += 2;
                    octets[j] = b;
                    j++;
                }
                ASSERT(n == 2 || n == 3 || n == 4);
                unsigned int v = 0;
                if (n == 2) {
                    v = (octets[0] & 0x1F) << 6 | (octets[1] & 0x3F);
                    if ((octets[0] == 0xC0) || (octets[0] == 0xC1)) {
                        ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
                    }
                } else if (n == 3) {
                    v = (octets[0] & 0x0F) << 12 | (octets[1] & 0x3F) << 6 | (octets[2] & 0x3F);
                    if ((0xD800 <= v && v <= 0xDFFF) || ((octets[0] == 0xE0) && ((octets[1] < 0xA0) || (octets[1] > 0xBF)))) {
                        ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
                    }
                } else if (n == 4) {
                    v = (octets[0] & 0x07) << 18 | (octets[1] & 0x3F) << 12 | (octets[2] & 0x3F) << 6 | (octets[3] & 0x3F);
                    if ((octets[0] == 0xF0) && ((octets[1] < 0x90) || (octets[1] > 0xBF))) {
                        ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
                    }
                }
                if (v > 0x10FFFF) {
                    ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
                } else if (v >= 0x10000) {
                    const char16_t l = (((v - 0x10000) & 0x3ff) + 0xdc00);
                    const char16_t h = ((((v - 0x10000) >> 10) & 0x3ff) + 0xd800);
                    unescaped.appendChar(h, &state);
                    unescaped.appendChar(l, &state);
                } else {
                    const char16_t l = v & 0xFFFF;
                    unescaped.appendChar(l, &state);
                }
            }
        }
    }
    return unescaped.finalize(&state);
}

static Value builtinDecodeURI(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (argc == 0)
        return Value();
    return decode(state, argv[0].toString(state), true, state.context()->staticStrings().decodeURI.string());
}

static Value builtinDecodeURIComponent(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (argc == 0)
        return Value();
    return decode(state, argv[0].toString(state), false, state.context()->staticStrings().decodeURIComponent.string());
}

// make three code unit "%XY" and append to string builder
using URIBuilderString = Vector<char, GCUtil::gc_malloc_atomic_allocator<char>, ComputeReservedCapacityFunctionWithLog2<>>;
static inline bool convertAndAppendCodeUnit(URIBuilderString* escaped, char16_t ch)
{
    unsigned char dig1 = (ch & 0xF0) >> 4;
    unsigned char dig2 = (ch & 0x0F);
    char ch1 = (dig1 <= 9) ? dig1 + '0' : dig1 - 10 + 'A';
    char ch2 = (dig2 <= 9) ? dig2 + '0' : dig2 - 10 + 'A';

    escaped->pushBack('%');
    escaped->pushBack(ch1);
    escaped->pushBack(ch2);
    return true;
}

static Value encode(ExecutionState& state, String* uriString, bool noComponent, String* funcName)
{
    String* globalObjectString = state.context()->staticStrings().GlobalObject.string();
    auto bad = uriString->bufferAccessData();

    URIBuilderString escaped;
    escaped.reserve(bad.length * 1.25);

    for (size_t i = 0; i < bad.length; i++) {
        char16_t t = bad.charAt(i);
        if (isDecimalDigit(t) || isURIAlpha(t) || isURIMark(t)
            || (noComponent && isURIReservedOrSharp(t))) {
            escaped.pushBack((char)t);
        } else if (t <= 0x007F) {
            convertAndAppendCodeUnit(&escaped, t);
        } else if (0x0080 <= t && t <= 0x07FF) {
            convertAndAppendCodeUnit(&escaped, 0x00C0 + (t & 0x07C0) / 0x0040);
            convertAndAppendCodeUnit(&escaped, 0x0080 + (t & 0x003F));
        } else if ((0x0800 <= t && t <= 0xD7FF)
                   || (0xE000 <= t /* && t <= 0xFFFF*/)) {
            convertAndAppendCodeUnit(&escaped, 0x00E0 + (t & 0xF000) / 0x1000);
            convertAndAppendCodeUnit(&escaped, 0x0080 + (t & 0x0FC0) / 0x0040);
            convertAndAppendCodeUnit(&escaped, 0x0080 + (t & 0x003F));
        } else if (0xD800 <= t && t <= 0xDBFF) {
            if (i + 1 < bad.length && 0xDC00 <= bad.charAt(i + 1) && bad.charAt(i + 1) <= 0xDFFF) {
                int index = (t - 0xD800) * 0x400 + (bad.charAt(i + 1) - 0xDC00) + 0x10000;
                convertAndAppendCodeUnit(&escaped, 0x00F0 + (index & 0x1C0000) / 0x40000);
                convertAndAppendCodeUnit(&escaped, 0x0080 + (index & 0x3F000) / 0x1000);
                convertAndAppendCodeUnit(&escaped, 0x0080 + (index & 0x0FC0) / 0x0040);
                convertAndAppendCodeUnit(&escaped, 0x0080 + (index & 0x003F));
                i++;
            } else {
                ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
            }
        } else if (0xDC00 <= t && t <= 0xDFFF) {
            ErrorObject::throwBuiltinError(state, ErrorCode::URIError, globalObjectString, false, funcName, ErrorObject::Messages::GlobalObject_MalformedURI);
        } else {
            ASSERT_UNREACHABLE();
        }
    }

    size_t newLen = escaped.size();
    auto ptr = escaped.takeBuffer();
    return new ASCIIString(ptr, newLen, ASCIIString::FromGCBufferTag);
}

static Value builtinEncodeURI(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (argc == 0)
        return Value();
    return encode(state, argv[0].toString(state), true, state.context()->staticStrings().encodeURI.string());
}

static Value builtinEncodeURIComponent(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (argc == 0)
        return Value();
    return encode(state, argv[0].toString(state), false, state.context()->staticStrings().encodeURIComponent.string());
}

static void char2hex(char dec, URIBuilderString& result)
{
    auto s = charToHexCode(dec, true);
    result.pushBack(s.first);
    result.pushBack(s.second);
}

static void char2hex4digit(char16_t dec, URIBuilderString& result)
{
    char dig[4];
    ASCIIStringDataNonGCStd r;
    for (int i = 0; i < 4; i++) {
        dig[i] = (dec & (0xF000 >> i * 4)) >> (12 - i * 4);
        if (dig[i] <= 9)
            dig[i] += 48; // 0, 48inascii
        if (10 <= dig[i] && dig[i] <= 15)
            dig[i] += 65 - 10; // a, 97inascii
        result.pushBack(dig[i]);
    }
}

static Value builtinEscape(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    String* str = argv[0].toString(state);
    auto bad = str->bufferAccessData();
    size_t length = bad.length;
    URIBuilderString R;

    size_t len = 0;
    for (size_t i = 0; i < length; i++) {
        char16_t t = bad.charAt(i);
        if ((48 <= t && t <= 57) // DecimalDigit
            || (65 <= t && t <= 90) // uriAlpha - upper case
            || (97 <= t && t <= 122) // uriAlpha - lower case
            || t == '@' || t == '*' || t == '_' || t == '+' || t == '-' || t == '.' || t == '/') {
            R.push_back(t);
            len += 1;
        } else if (t < 256) {
            // %xy
            R.pushBack('%');
            char2hex(t, R);

            len = R.size();
        } else {
            // %uwxyz
            R.pushBack('%');
            R.pushBack('u');
            char2hex4digit(t, R);

            len = R.size();
        }

        if (UNLIKELY(len > STRING_MAXIMUM_LENGTH)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, ErrorObject::Messages::String_InvalidStringLength);
        }
    }

    size_t newLen = R.size();
    auto ptr = R.takeBuffer();
    return new ASCIIString(ptr, newLen, ASCIIString::FromGCBufferTag);
}

char16_t hex2char(char16_t first, char16_t second)
{
    char16_t dig1 = first;
    char16_t dig2 = second;
    if (48 <= dig1 && dig1 <= 57)
        dig1 -= 48;
    if (65 <= dig1 && dig1 <= 70)
        dig1 -= 65 - 10;
    if (97 <= dig1 && dig1 <= 102)
        dig1 -= 97 - 10;
    if (48 <= dig2 && dig2 <= 57)
        dig2 -= 48;
    if (65 <= dig2 && dig2 <= 70)
        dig2 -= 65 - 10;
    if (97 <= dig2 && dig2 <= 102)
        dig2 -= 97 - 10;
    char16_t dec = dig1 << 4;
    dec |= dig2;
    return dec;
}
static Value builtinUnescape(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    String* str = argv[0].toString(state);
    size_t length = str->length();
    UTF16StringDataNonGCStd R;
    bool unescapeValue = false;
    bool gotNonASCIIString = false;

    for (size_t i = 0; i < length; i++) {
        char16_t first = str->charAt(i);
        if (first == '%') {
            if (length - i >= 6) {
                char16_t second = str->charAt(i + 1);
                char16_t third = str->charAt(i + 2);
                if (second == 'u') {
                    char16_t fourth = str->charAt(i + 3);
                    char16_t fifth = str->charAt(i + 4);
                    char16_t sixth = str->charAt(i + 5);
                    // hex dig check
                    if (((48 <= third && third <= 57) || (65 <= third && third <= 70) || (97 <= third && third <= 102))
                        && ((48 <= fourth && fourth <= 57) || (65 <= fourth && fourth <= 70) || (97 <= fourth && fourth <= 102))
                        && ((48 <= fifth && fifth <= 57) || (65 <= fifth && fifth <= 70) || (97 <= fifth && fifth <= 102))
                        && ((48 <= sixth && sixth <= 57) || (65 <= sixth && sixth <= 70) || (97 <= sixth && sixth <= 102))) {
                        char16_t l = hex2char(third, fourth) << 8;
                        l |= hex2char(fifth, sixth);
                        if (l > 128)
                            gotNonASCIIString = true;
                        R.append(&l, 1);
                        i += 5;
                        unescapeValue = true;
                    }
                } else if (((48 <= second && second <= 57) || (65 <= second && second <= 70) || (97 <= second && second <= 102))
                           && ((48 <= third && third <= 57) || (65 <= third && third <= 70) || (97 <= third && third <= 102))) {
                    char16_t l = hex2char(second, third);
                    if (l > 128)
                        gotNonASCIIString = true;
                    R.append(&l, 1);
                    i += 2;
                    unescapeValue = true;
                }
            } else if (length - i >= 3) {
                char16_t second = str->charAt(i + 1);
                char16_t third = str->charAt(i + 2);
                if (((48 <= second && second <= 57) || (65 <= second && second <= 70) || (97 <= second && second <= 102))
                    && ((48 <= third && third <= 57) || (65 <= third && third <= 70) || (97 <= third && third <= 102))) {
                    char16_t l = hex2char(second, third);
                    if (l > 128)
                        gotNonASCIIString = true;
                    R.append(&l, 1);
                    i += 2;
                    unescapeValue = true;
                }
            }
        }
        if (!unescapeValue) {
            char16_t l = str->charAt(i);
            if (l > 128)
                gotNonASCIIString = true;
            R.append(&l, 1);
        }
        unescapeValue = false;
    }

    if (gotNonASCIIString) {
        return new UTF16String(R.data(), R.length());
    } else {
        ASCIIStringData data;
        data.resizeWithUninitializedValues(R.length());
        for (size_t i = 0; i < data.length(); i++) {
            data[i] = R[i];
        }
        return new ASCIIString(std::move(data));
    }
}

static Value builtinArrayToString(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // this builtin function is shared both for Array and TypedArray (prototype.toString property)
    Object* thisObject = thisValue.toObject(state);
    Value toString = thisObject->get(state, state.context()->staticStrings().join).value(state, thisObject);
    if (!toString.isCallable()) {
        toString = state.context()->globalObject()->objectPrototypeToString();
    }
    return Object::call(state, toString, thisObject, 0, nullptr);
}

void GlobalObject::initializeOthers(ExecutionState& state)
{
    // Other prerequisite builtins should be installed at the start time
    installOthers(state);
}

void GlobalObject::installOthers(ExecutionState& state)
{
    const StaticStrings* strings = &state.context()->staticStrings();
    defineOwnProperty(state, strings->Infinity, ObjectPropertyDescriptor(Value(Value::PostiveInfinityInit), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ValuePresent)));
    defineOwnProperty(state, strings->NaN, ObjectPropertyDescriptor(Value(Value::NanInit), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ValuePresent)));
    defineOwnProperty(state, strings->undefined, ObjectPropertyDescriptor(Value(), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ValuePresent)));

    // $18.2.1 eval (x)
    m_eval = new NativeFunctionObject(state,
                                      NativeFunctionInfo(strings->eval, builtinEval, 1, NativeFunctionInfo::Strict));

    defineOwnProperty(state, ObjectPropertyName(strings->eval),
                      ObjectPropertyDescriptor(m_eval, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    // $18.2.2 isFinite(number)
    defineOwnProperty(state, ObjectPropertyName(strings->isFinite),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->isFinite, builtinIsFinite, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    // $18.2.3 isNaN(number)
    defineOwnProperty(state, ObjectPropertyName(strings->isNaN),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->isNaN, builtinIsNaN, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    defineOwnProperty(state, ObjectPropertyName(strings->encodeURI),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->encodeURI, builtinEncodeURI, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    defineOwnProperty(state, ObjectPropertyName(strings->decodeURI),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->decodeURI, builtinDecodeURI, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    defineOwnProperty(state, ObjectPropertyName(strings->encodeURIComponent),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->encodeURIComponent, builtinEncodeURIComponent, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    defineOwnProperty(state, ObjectPropertyName(strings->decodeURIComponent),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->decodeURIComponent, builtinDecodeURIComponent, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    defineOwnProperty(state, ObjectPropertyName(strings->escape),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->escape, builtinEscape, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    defineOwnProperty(state, ObjectPropertyName(strings->unescape),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->unescape, builtinUnescape, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_parseInt = new NativeFunctionObject(state, NativeFunctionInfo(strings->parseInt, builtinParseInt, 2, NativeFunctionInfo::Strict));
    defineOwnProperty(state, ObjectPropertyName(strings->parseInt),
                      ObjectPropertyDescriptor(m_parseInt,
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_parseFloat = new NativeFunctionObject(state, NativeFunctionInfo(strings->parseFloat, builtinParseFloat, 1, NativeFunctionInfo::Strict));
    defineOwnProperty(state, ObjectPropertyName(strings->parseFloat),
                      ObjectPropertyDescriptor(m_parseFloat,
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_arrayToString = new NativeFunctionObject(state, NativeFunctionInfo(strings->toString, builtinArrayToString, 0, NativeFunctionInfo::Strict));

#if defined(ESCARGOT_ENABLE_TEST)
    AtomicString isFunctionAllocatedOnStackFunctionName(state, "isFunctionAllocatedOnStack");
    defineOwnProperty(state, ObjectPropertyName(isFunctionAllocatedOnStackFunctionName),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->run, builtinIsFunctionAllocatedOnStack, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::AllPresent)));

    AtomicString isBlockAllocatedOnStackFunctionName(state, "isBlockAllocatedOnStack");
    defineOwnProperty(state, ObjectPropertyName(isBlockAllocatedOnStackFunctionName),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(strings->run, builtinIsBlockAllocatedOnStack, 2, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::AllPresent)));
#endif

#ifdef PROFILE_BDWGC
    AtomicString dumpBackTrace(state, "dumpBackTrace");
    defineOwnProperty(state, ObjectPropertyName(dumpBackTrace),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(dumpBackTrace, builtinDumpBackTrace, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::AllPresent)));
    AtomicString registerLeakCheck(state, "registerLeakCheck");
    defineOwnProperty(state, ObjectPropertyName(registerLeakCheck),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(registerLeakCheck, builtinRegisterLeakCheck, 2, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::AllPresent)));
    AtomicString setPhaseName(state, "setPhaseName");
    defineOwnProperty(state, ObjectPropertyName(setPhaseName),
                      ObjectPropertyDescriptor(new NativeFunctionObject(state,
                                                                        NativeFunctionInfo(setPhaseName, builtinSetGCPhaseName, 1, NativeFunctionInfo::Strict)),
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::AllPresent)));
#endif

    // https://tc39.es/ecma262/#sec-globalthis
    // The initial value of globalThis is the well-known intrinsic object %GlobalThisValue%.
    // This property has the attributes { [[Writable]]: true, [[Enumerable]]: false, [[Configurable]]: true }.
    defineOwnProperty(state, ObjectPropertyName(strings->globalThis),
                      ObjectPropertyDescriptor(this, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_disposableStack = new NativeFunctionObject(state, NativeFunctionInfo(strings->DisposableStack, builtinDisposableStackConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_disposableStack->setGlobalIntrinsicObject(state, true);
    m_disposableStackPrototype = new PrototypeObject(state);
    m_disposableStackPrototype->setGlobalIntrinsicObject(state, true);
    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->constructor),
                                                  ObjectPropertyDescriptor(m_disposableStack,
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    m_disposableStack->setFunctionPrototype(state, m_disposableStackPrototype);

    defineOwnProperty(state, ObjectPropertyName(strings->DisposableStack),
                      ObjectPropertyDescriptor(m_disposableStack,
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                  ObjectPropertyDescriptor(strings->DisposableStack.string(),
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    auto disposeFunction = new NativeFunctionObject(state, NativeFunctionInfo(strings->dispose, builtinDisposableStackDispose, 0, NativeFunctionInfo::Strict));
    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().dispose),
                                                  ObjectPropertyDescriptor(disposeFunction,
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->dispose),
                                                  ObjectPropertyDescriptor(disposeFunction,
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->use),
                                                  ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->use, builtinDisposableStackUse, 1, NativeFunctionInfo::Strict)),
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->adopt),
                                                  ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->adopt, builtinDisposableStackAdopt, 2, NativeFunctionInfo::Strict)),
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->defer),
                                                  ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->defer, builtinDisposableStackDefer, 1, NativeFunctionInfo::Strict)),
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_disposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->move),
                                                  ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->move, builtinDisposableStackMove, 0, NativeFunctionInfo::Strict)),
                                                                           (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->getdisposed, builtinDisposableStackGetDisposed, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_disposableStackPrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->disposed), desc);
    }

    m_asyncDisposableStack = new NativeFunctionObject(state, NativeFunctionInfo(strings->AsyncDisposableStack, builtinAsyncDisposableStackConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_asyncDisposableStack->setGlobalIntrinsicObject(state, true);
    m_asyncDisposableStackPrototype = new PrototypeObject(state);
    m_asyncDisposableStackPrototype->setGlobalIntrinsicObject(state, true);
    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->constructor),
                                                       ObjectPropertyDescriptor(m_asyncDisposableStack,
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    m_asyncDisposableStack->setFunctionPrototype(state, m_asyncDisposableStackPrototype);

    defineOwnProperty(state, ObjectPropertyName(strings->AsyncDisposableStack),
                      ObjectPropertyDescriptor(m_asyncDisposableStack,
                                               (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                       ObjectPropertyDescriptor(strings->AsyncDisposableStack.string(),
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    auto disposeAsyncFunction = new NativeFunctionObject(state, NativeFunctionInfo(strings->disposeAsync, builtinAsyncDisposableStackAsyncDispose, 0, NativeFunctionInfo::Strict));
    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().asyncDispose),
                                                       ObjectPropertyDescriptor(disposeAsyncFunction,
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->disposeAsync),
                                                       ObjectPropertyDescriptor(disposeAsyncFunction,
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->use),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->use, builtinAsyncDisposableStackUse, 1, NativeFunctionInfo::Strict)),
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->adopt),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->adopt, builtinAsyncDisposableStackAdopt, 2, NativeFunctionInfo::Strict)),
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->defer),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->defer, builtinAsyncDisposableStackDefer, 1, NativeFunctionInfo::Strict)),
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_asyncDisposableStackPrototype->defineOwnProperty(state, ObjectPropertyName(strings->move),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->move, builtinAsyncDisposableStackMove, 0, NativeFunctionInfo::Strict)),
                                                                                (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->getdisposed, builtinAsyncDisposableStackGetDisposed, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_asyncDisposableStackPrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->disposed), desc);
    }
}

} // namespace Escargot
