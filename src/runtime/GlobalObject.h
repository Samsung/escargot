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

#ifndef __EscargotObjectGlobalObject__
#define __EscargotObjectGlobalObject__

#include "runtime/Object.h"
#include "runtime/FunctionObject.h"
#include "runtime/PrototypeObject.h"

namespace Escargot {

class FunctionObject;
enum class TypedArrayType : unsigned;

#define GLOBALOBJECT_BUILTIN_ARRAYBUFFER(F, objName) \
    F(arrayBuffer, FunctionObject, objName)          \
    F(arrayBufferPrototype, Object, objName)
#if defined(ESCARGOT_V8_COMPAT)
#define GLOBALOBJECT_V8_ARRAY_METHODS(F, objName)     \
    F(arrayPrototypeEntries, FunctionObject, objName) \
    F(arrayPrototypeKeys, FunctionObject, objName)    \
    F(arrayPrototypeForEach, FunctionObject, objName)
#define GLOBALOBJECT_V8_OBJECT_METHODS(F, objName) F(objectPrototypeValueOf, FunctionObject, objName)
#else
#define GLOBALOBJECT_V8_ARRAY_METHODS(F, objName)
#define GLOBALOBJECT_V8_OBJECT_METHODS(F, objName)
#endif
#define GLOBALOBJECT_BUILTIN_ARRAY(F, objName)             \
    F(array, FunctionObject, objName)                      \
    F(arrayPrototype, Object, objName)                     \
    F(arrayIteratorPrototype, Object, objName)             \
    F(arrayIteratorPrototypeNext, FunctionObject, objName) \
    F(arrayPrototypeValues, FunctionObject, objName)       \
    GLOBALOBJECT_V8_ARRAY_METHODS(F, objName)
#define GLOBALOBJECT_BUILTIN_ASYNCFROMSYNCITERATOR(F, objName) \
    F(asyncFromSyncIteratorPrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_ASYNCFUNCTION(F, objName) \
    F(asyncFunction, FunctionObject, objName)          \
    F(asyncFunctionPrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_ASYNCGENERATOR(F, objName) \
    F(asyncGenerator, Object, objName)                  \
    F(asyncGeneratorPrototype, Object, objName)         \
    F(asyncGeneratorFunction, FunctionObject, objName)
#define GLOBALOBJECT_BUILTIN_BOOLEAN(F, objName) \
    F(boolean, FunctionObject, objName)          \
    F(booleanPrototype, Object, objName)         \
    F(booleanProxyObject, BooleanObject, objName)
#define GLOBALOBJECT_BUILTIN_DATAVIEW(F, objName) \
    F(dataView, FunctionObject, objName)          \
    F(dataViewPrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_DATE(F, objName) \
    F(date, FunctionObject, objName)          \
    F(datePrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_ERROR(F, objName)   \
    F(error, FunctionObject, objName)            \
    F(errorPrototype, Object, objName)           \
    F(referenceError, FunctionObject, objName)   \
    F(referenceErrorPrototype, Object, objName)  \
    F(typeError, FunctionObject, objName)        \
    F(typeErrorPrototype, Object, objName)       \
    F(rangeError, FunctionObject, objName)       \
    F(rangeErrorPrototype, Object, objName)      \
    F(syntaxError, FunctionObject, objName)      \
    F(syntaxErrorPrototype, Object, objName)     \
    F(uriError, FunctionObject, objName)         \
    F(uriErrorPrototype, Object, objName)        \
    F(evalError, FunctionObject, objName)        \
    F(evalErrorPrototype, Object, objName)       \
    F(aggregateError, FunctionObject, objName)   \
    F(aggregateErrorPrototype, Object, objName)  \
    F(suppressedError, FunctionObject, objName)  \
    F(suppressedErrorPrototype, Object, objName) \
    F(throwTypeError, FunctionObject, objName)   \
    F(throwerGetterSetterData, JSGetterSetter, objName)
#define GLOBALOBJECT_BUILTIN_FUNCTION(F, objName) \
    F(function, FunctionObject, objName)          \
    F(functionPrototype, FunctionObject, objName) \
    F(functionApply, FunctionObject, objName)     \
    F(callerAndArgumentsGetterSetter, FunctionObject, objName)
#define GLOBALOBJECT_BUILTIN_GENERATOR(F, objName) \
    F(generatorFunction, FunctionObject, objName)  \
    F(generator, Object, objName)                  \
    F(generatorPrototype, Object, objName)
// INTL
#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
#if defined(ENABLE_INTL_DISPLAYNAMES)
#define GLOBALOBJECT_BUILTIN_INTL_DISPLAYNAMES(F, objName) \
    F(intlDisplayNames, FunctionObject, objName)           \
    F(intlDisplayNamesPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL_DISPLAYNAMES(F, objName)
#endif
#if defined(ENABLE_INTL_NUMBERFORMAT)
#define GLOBALOBJECT_BUILTIN_INTL_NUMBERFORMAT(F, objName) \
    F(intlNumberFormat, FunctionObject, objName)           \
    F(intlNumberFormatPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL_NUMBERFORMAT(F, objName)
#endif
#if defined(ENABLE_INTL_PLURALRULES)
#define GLOBALOBJECT_BUILTIN_INTL_PLURALRULES(F, objName) \
    F(intlPluralRules, FunctionObject, objName)           \
    F(intlPluralRulesPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL_PLURALRULES(F, objName)
#endif
#if defined(ENABLE_INTL_RELATIVETIMEFORMAT)
#define GLOBALOBJECT_BUILTIN_INTL_RELATIVETIMEFORMAT(F, objName) \
    F(intlRelativeTimeFormat, FunctionObject, objName)           \
    F(intlRelativeTimeFormatPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL_RELATIVETIMEFORMAT(F, objName)
#endif
#if defined(ENABLE_INTL_LISTFORMAT)
#define GLOBALOBJECT_BUILTIN_INTL_LISTFORMAT(F, objName) \
    F(intlListFormat, FunctionObject, objName)           \
    F(intlListFormatPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL_LISTFORMAT(F, objName)
#endif
#if defined(ENABLE_INTL_DURATIONFORMAT)
#define GLOBALOBJECT_BUILTIN_INTL_DURATIONFORMAT(F, objName) \
    F(intlDurationFormat, FunctionObject, objName)           \
    F(intlDurationFormatPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL_DURATIONFORMAT(F, objName)
#endif
#if defined(ENABLE_INTL_SEGMENTER)
#define GLOBALOBJECT_BUILTIN_INTL_SEGMENTER(F, objName) \
    F(intlSegmenter, FunctionObject, objName)           \
    F(intlSegmenterPrototype, Object, objName)          \
    F(intlSegmentsPrototype, Object, objName)           \
    F(intlSegmentsIteratorPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL_SEGMENTER(F, objName)
#endif
#define GLOBALOBJECT_BUILTIN_INTL(F, objName)                \
    F(intl, Object, objName)                                 \
    F(intlCollator, FunctionObject, objName)                 \
    F(intlDateTimeFormat, FunctionObject, objName)           \
    F(intlDateTimeFormatPrototype, Object, objName)          \
    F(intlLocale, FunctionObject, objName)                   \
    F(intlLocalePrototype, Object, objName)                  \
    GLOBALOBJECT_BUILTIN_INTL_DISPLAYNAMES(F, objName)       \
    GLOBALOBJECT_BUILTIN_INTL_NUMBERFORMAT(F, objName)       \
    GLOBALOBJECT_BUILTIN_INTL_PLURALRULES(F, objName)        \
    GLOBALOBJECT_BUILTIN_INTL_RELATIVETIMEFORMAT(F, objName) \
    GLOBALOBJECT_BUILTIN_INTL_LISTFORMAT(F, objName)         \
    GLOBALOBJECT_BUILTIN_INTL_DURATIONFORMAT(F, objName)     \
    GLOBALOBJECT_BUILTIN_INTL_SEGMENTER(F, objName)
#else
#define GLOBALOBJECT_BUILTIN_INTL(F, objName)
#endif
#define GLOBALOBJECT_BUILTIN_JSON(F, objName) \
    F(json, Object, objName)                  \
    F(jsonStringify, FunctionObject, objName) \
    F(jsonParse, FunctionObject, objName)
#define GLOBALOBJECT_BUILTIN_MAP(F, objName) \
    F(map, FunctionObject, objName)          \
    F(mapPrototype, Object, objName)         \
    F(mapIteratorPrototype, Object, objName) \
    F(mapIteratorPrototypeNext, FunctionObject, objName)
#define GLOBALOBJECT_BUILTIN_MATH(F, objName) \
    F(math, Object, objName)
#define GLOBALOBJECT_BUILTIN_NUMBER(F, objName) \
    F(number, FunctionObject, objName)          \
    F(numberPrototype, Object, objName)         \
    F(numberProxyObject, NumberObject, objName)
#define GLOBALOBJECT_BUILTIN_OBJECT(F, objName)         \
    F(object, FunctionObject, objName)                  \
    F(objectCreate, FunctionObject, objName)            \
    F(objectFreeze, FunctionObject, objName)            \
    F(objectPrototype, Object, objName)                 \
    F(objectPrototypeToString, FunctionObject, objName) \
    GLOBALOBJECT_V8_OBJECT_METHODS(F, objName)
#define GLOBALOBJECT_BUILTIN_OTHERS(F, objName)      \
    F(eval, FunctionObject, objName)                 \
    F(parseInt, FunctionObject, objName)             \
    F(parseFloat, FunctionObject, objName)           \
    F(arrayToString, FunctionObject, objName)        \
    F(asyncIteratorPrototype, Object, objName)       \
    F(iteratorPrototype, Object, objName)            \
    F(genericIteratorPrototype, Object, objName)     \
    F(disposableStack, FunctionObject, objName)      \
    F(disposableStackPrototype, Object, objName)     \
    F(asyncDisposableStack, FunctionObject, objName) \
    F(asyncDisposableStackPrototype, Object, objName)

#define GLOBALOBJECT_BUILTIN_PROMISE(F, objName)  \
    F(promise, FunctionObject, objName)           \
    F(promisePrototype, Object, objName)          \
    F(promiseAll, FunctionObject, objName)        \
    F(promiseAllSettled, FunctionObject, objName) \
    F(promiseAny, FunctionObject, objName)        \
    F(promiseRace, FunctionObject, objName)       \
    F(promiseReject, FunctionObject, objName)     \
    F(promiseResolve, FunctionObject, objName)

#define GLOBALOBJECT_BUILTIN_PROXY(F, objName) \
    F(proxy, FunctionObject, objName)
#define GLOBALOBJECT_BUILTIN_REFLECT(F, objName) \
    F(reflect, Object, objName)
#define GLOBALOBJECT_BUILTIN_REGEXP(F, objName)       \
    F(regexp, FunctionObject, objName)                \
    F(regexpExecMethod, FunctionObject, objName)      \
    F(regexpPrototype, Object, objName)               \
    F(regexpMatchMethod, FunctionObject, objName)     \
    F(regexpMatchAllMethod, FunctionObject, objName)  \
    F(regexpReplaceMethod, FunctionObject, objName)   \
    F(regexpSearchMethod, FunctionObject, objName)    \
    F(regexpStringIteratorPrototype, Object, objName) \
    F(regexpSplitMethod, FunctionObject, objName)
#define GLOBALOBJECT_BUILTIN_SET(F, objName)       \
    F(set, FunctionObject, objName)                \
    F(setPrototypeObject, Object, objName)         \
    F(setPrototypeValues, FunctionObject, objName) \
    F(setIteratorPrototype, Object, objName)       \
    F(setIteratorPrototypeNext, FunctionObject, objName)

#if defined(ENABLE_SHADOWREALM)
#define GLOBALOBJECT_BUILTIN_SHADOWREALM(F, objName) \
    F(shadowRealm, FunctionObject, objName)          \
    F(shadowRealmPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_SHADOWREALM(F, objName)
#endif

#define GLOBALOBJECT_BUILTIN_STRING(F, objName)             \
    F(string, FunctionObject, objName)                      \
    F(stringPrototype, Object, objName)                     \
    F(stringIteratorPrototype, Object, objName)             \
    F(stringIteratorPrototypeNext, FunctionObject, objName) \
    F(stringProxyObject, StringObject, objName)
#define GLOBALOBJECT_BUILTIN_SYMBOL(F, objName) \
    F(symbol, FunctionObject, objName)          \
    F(symbolPrototype, Object, objName)         \
    F(symbolProxyObject, SymbolObject, objName)
#define GLOBALOBJECT_BUILTIN_BIGINT(F, objName) \
    F(bigInt, FunctionObject, objName)          \
    F(bigIntPrototype, Object, objName)         \
    F(bigIntProxyObject, BigIntObject, objName)
#define GLOBALOBJECT_BUILTIN_TYPEDARRAY(F, objName) \
    F(typedArray, FunctionObject, objName)          \
    F(typedArrayPrototype, Object, objName)         \
    F(int8Array, FunctionObject, objName)           \
    F(int8ArrayPrototype, Object, objName)          \
    F(uint8Array, FunctionObject, objName)          \
    F(uint8ArrayPrototype, Object, objName)         \
    F(uint8ClampedArray, FunctionObject, objName)   \
    F(uint8ClampedArrayPrototype, Object, objName)  \
    F(int16Array, FunctionObject, objName)          \
    F(int16ArrayPrototype, Object, objName)         \
    F(uint16Array, FunctionObject, objName)         \
    F(uint16ArrayPrototype, Object, objName)        \
    F(int32Array, FunctionObject, objName)          \
    F(int32ArrayPrototype, Object, objName)         \
    F(uint32Array, FunctionObject, objName)         \
    F(uint32ArrayPrototype, Object, objName)        \
    F(float16Array, FunctionObject, objName)        \
    F(float16ArrayPrototype, Object, objName)       \
    F(float32Array, FunctionObject, objName)        \
    F(float32ArrayPrototype, Object, objName)       \
    F(float64Array, FunctionObject, objName)        \
    F(float64ArrayPrototype, Object, objName)       \
    F(bigInt64Array, FunctionObject, objName)       \
    F(bigInt64ArrayPrototype, Object, objName)      \
    F(bigUint64Array, FunctionObject, objName)      \
    F(bigUint64ArrayPrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_WEAKMAP(F, objName) \
    F(weakMap, FunctionObject, objName)          \
    F(weakMapPrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_WEAKSET(F, objName) \
    F(weakSet, FunctionObject, objName)          \
    F(weakSetPrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_WEAKREF(F, objName) \
    F(weakRef, FunctionObject, objName)          \
    F(weakRefPrototype, Object, objName)
#define GLOBALOBJECT_BUILTIN_FINALIZATIONREGISTRY(F, objName) \
    F(finalizationRegistry, FunctionObject, objName)          \
    F(finalizationRegistryPrototype, Object, objName)

#if defined(ENABLE_TEMPORAL)
#define GLOBALOBJECT_BUILTIN_TEMPORAL(F, objName)       \
    F(temporal, Object, objName)                        \
    F(temporalNow, Object, objName)                     \
    F(temporalDuration, FunctionObject, objName)        \
    F(temporalDurationPrototype, Object, objName)       \
    F(temporalInstant, FunctionObject, objName)         \
    F(temporalInstantPrototype, Object, objName)        \
    F(temporalPlainTime, FunctionObject, objName)       \
    F(temporalPlainTimePrototype, Object, objName)      \
    F(temporalPlainDate, FunctionObject, objName)       \
    F(temporalPlainDatePrototype, Object, objName)      \
    F(temporalPlainDateTime, FunctionObject, objName)   \
    F(temporalPlainDateTimePrototype, Object, objName)  \
    F(temporalPlainMonthDay, FunctionObject, objName)   \
    F(temporalPlainMonthDayPrototype, Object, objName)  \
    F(temporalPlainYearMonth, FunctionObject, objName)  \
    F(temporalPlainYearMonthPrototype, Object, objName) \
    F(temporalZonedDateTime, FunctionObject, objName)   \
    F(temporalZonedDateTimePrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_TEMPORAL(F, objName)
#endif

#define GLOBALOBJECT_BUILTIN_ITERATOR(F, objName)     \
    F(iterator, FunctionObject, objName)              \
    F(wrapForValidIteratorPrototype, Object, objName) \
    F(iteratorHelperPrototype, Object, objName)

#if defined(ENABLE_THREADING)
#define GLOBALOBJECT_BUILTIN_ATOMICS(F, objName) \
    F(atomics, Object, objName)
#define GLOBALOBJECT_BUILTIN_SHAREDARRAYBUFFER(F, objName) \
    F(sharedArrayBuffer, FunctionObject, objName)          \
    F(sharedArrayBufferPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_ATOMICS(F, objName)
#define GLOBALOBJECT_BUILTIN_SHAREDARRAYBUFFER(F, objName)
#endif

// WebAssembly
#if defined(ENABLE_WASM)
#define GLOBALOBJECT_BUILTIN_WASM(F, objName)     \
    F(wasm, Object, objName)                      \
    F(wasmModulePrototype, Object, objName)       \
    F(wasmInstancePrototype, Object, objName)     \
    F(wasmMemoryPrototype, Object, objName)       \
    F(wasmTablePrototype, Object, objName)        \
    F(wasmTagPrototype, Object, objName)          \
    F(wasmGlobalPrototype, Object, objName)       \
    F(wasmCompileErrorPrototype, Object, objName) \
    F(wasmLinkErrorPrototype, Object, objName)    \
    F(wasmRuntimeErrorPrototype, Object, objName)
#else
#define GLOBALOBJECT_BUILTIN_WASM(F, objName)
#endif


#define GLOBALOBJECT_BUILTIN_OBJECT_LIST(F, ARG)         \
    F(ARRAYBUFFER, ArrayBuffer, ARG)                     \
    F(ARRAY, Array, ARG)                                 \
    F(ASYNCFROMSYNCITERATOR, AsyncFromSyncIterator, ARG) \
    F(ASYNCFUNCTION, AsyncFunction, ARG)                 \
    F(ASYNCGENERATOR, AsyncGenerator, ARG)               \
    F(ATOMICS, Atomics, ARG)                             \
    F(BOOLEAN, Boolean, ARG)                             \
    F(DATAVIEW, DataView, ARG)                           \
    F(DATE, Date, ARG)                                   \
    F(ERROR, Error, ARG)                                 \
    F(FINALIZATIONREGISTRY, FinalizationRegistry, ARG)   \
    F(FUNCTION, Function, ARG)                           \
    F(GENERATOR, Generator, ARG)                         \
    F(INTL, Intl, ARG)                                   \
    F(ITERATOR, Iterator, ARG)                           \
    F(JSON, JSON, ARG)                                   \
    F(MAP, Map, ARG)                                     \
    F(MATH, Math, ARG)                                   \
    F(NUMBER, Number, ARG)                               \
    F(OBJECT, Object, ARG)                               \
    F(OTHERS, Others, ARG)                               \
    F(PROMISE, Promise, ARG)                             \
    F(PROXY, Proxy, ARG)                                 \
    F(REFLECT, Reflect, ARG)                             \
    F(REGEXP, RegExp, ARG)                               \
    F(SET, Set, ARG)                                     \
    F(SHADOWREALM, ShadowRealm, ARG)                     \
    F(SHAREDARRAYBUFFER, SharedArrayBuffer, ARG)         \
    F(STRING, String, ARG)                               \
    F(SYMBOL, Symbol, ARG)                               \
    F(BIGINT, BigInt, ARG)                               \
    F(TEMPORAL, Temporal, ARG)                           \
    F(TYPEDARRAY, TypedArray, ARG)                       \
    F(WEAKMAP, WeakMap, ARG)                             \
    F(WEAKSET, WeakSet, ARG)                             \
    F(WEAKREF, WeakRef, ARG)                             \
    F(WASM, WebAssembly, ARG)

#define DECLARE_BUILTIN_ALL_LIST(OBJNAME, objName, ARG) \
    GLOBALOBJECT_BUILTIN_##OBJNAME(ARG, objName)

#define GLOBALOBJECT_BUILTIN_ALL_LIST(F) \
    GLOBALOBJECT_BUILTIN_OBJECT_LIST(DECLARE_BUILTIN_ALL_LIST, F)


Value builtinSpeciesGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget);

class IntlDateTimeFormatObject;
class Symbol;

#if defined(ENABLE_MUTABLE_GLOBAL_PROTOTYPE)
// Embedders can explicitly allow changes to the global object's prototype.
class GlobalObject : public PrototypeObject {
#else
class GlobalObject : public ImmutablePrototypeObject {
#endif
public:
    friend class GlobalEnvironmentRecord;

    explicit GlobalObject(ExecutionState& state);

    virtual bool isGlobalObject() const override
    {
        return true;
    }

    virtual bool isInlineCacheable() override
    {
        return false;
    }

    virtual ObjectHasPropertyResult hasProperty(ExecutionState& state, const ObjectPropertyName& P) override;
    virtual ObjectGetResult getOwnProperty(ExecutionState& state, const ObjectPropertyName& P) override;

#if defined(ENABLE_TEMPORAL) && defined(ENABLE_RUNTIME_ICU_BINDER)
    virtual bool defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc) override;
    virtual bool deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& P) override;
    virtual bool hasOwnEnumeration() const override
    {
        return m_temporalAvailability == TemporalAvailability::Pending;
    }
    virtual void enumeration(ExecutionState& state, bool (*callback)(ExecutionState& state, Object* self, const ObjectPropertyName&, const ObjectStructurePropertyDescriptor& desc, void* data), void* data, bool shouldSkipSymbolKey = true) override;
#endif

    // deliberately no hasIndexedPropertyOutsideStructure() override here: every
    // own property of the global object lives in its ObjectStructure. the one
    // other source it answers from is the embedder's virtual identifier
    // callback, which by contract is asked about *identifiers* only - the three
    // callers that are not this class pass a bytecode AtomicString, and an
    // identifier can never be an array index. an override returning true would
    // be ruinous: `Object.create(globalThis)` is ordinary code (Octane's
    // pdfjs.js does it at load time) and would cost every array its fast mode

    /*
       Global builtin property getter method
       If builtin property is not yet installed (m_##builtin is null), call install#objName method to install it
       Installation is executed only once for each builtin object
    */
#define DECLARE_BUILTIN_GETTER_FUNC(builtin, TYPE, objName) \
    TYPE* builtin()                                         \
    {                                                       \
        if (UNLIKELY(!m_##builtin)) {                       \
            ExecutionState tempState(m_context);            \
            install##objName(tempState);                    \
        }                                                   \
        ASSERT(!!m_##builtin);                              \
        return m_##builtin;                                 \
    }

    GLOBALOBJECT_BUILTIN_ALL_LIST(DECLARE_BUILTIN_GETTER_FUNC)
#undef DECLARE_BUILTIN_GETTER_FUNC

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
    Symbol* intlLegacyConstructedSymbol();
    Object* defaultCollator(ExecutionState& state);

    // cache for argument-less Date.prototype.toLocale{,Date,Time}String():
    // building an Intl formatter per call dominates those calls otherwise
    enum DefaultDateTimeFormatKind : uint8_t {
        DefaultDateTimeFormatAny = 0,
        DefaultDateTimeFormatDate = 1,
        DefaultDateTimeFormatTime = 2
    };
    Optional<IntlDateTimeFormatObject*> defaultDateTimeFormat(DefaultDateTimeFormatKind kind)
    {
        return m_defaultDateTimeFormat[kind];
    }
    void setDefaultDateTimeFormat(DefaultDateTimeFormatKind kind, IntlDateTimeFormatObject* format)
    {
        m_defaultDateTimeFormat[kind] = format;
    }
#endif
#if defined(ENABLE_ICU) && defined(ENABLE_INTL_NUMBERFORMAT)
    // same, for argument-less Number.prototype.toLocaleString()
    Optional<Object*> defaultNumberFormat()
    {
        return m_defaultNumberFormat;
    }
    void setDefaultNumberFormat(Object* format)
    {
        m_defaultNumberFormat = format;
    }
#endif

    void initializeBuiltins(ExecutionState& state);

    Value eval(ExecutionState& state, const Value& arg);
    // we get isInWithOperation as parameter because this affects bytecode
    Value evalLocal(ExecutionState& state, const Value& arg, Value thisValue, InterpretedCodeBlock* parentCodeBlock, bool inWithOperation, bool isInParameterScope = false);

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    // Slot indexes of the builtin methods inside %RegExp.prototype%'s structure
    // as installed. Valid while the prototype still has that exact structure;
    // see RegExpObject::hasPristineBuiltinMethod().
    struct RegExpPrototypeMethodSlots {
        uint32_t exec;
        uint32_t match;
        uint32_t matchAll;
        uint32_t replace;
        uint32_t search;
        uint32_t split;
    };
    // The structure %RegExp.prototype% had right after installation. Only
    // compared by identity: every property addition, removal or attribute
    // change gives the object a different structure.
    ObjectStructure* regexpPrototypePristineStructure()
    {
        ASSERT(!!m_regexpPrototype);
        return m_regexpPrototypePristineStructure;
    }
    const RegExpPrototypeMethodSlots& regexpPrototypeMethodSlots() const
    {
        ASSERT(!!m_regexpPrototype);
        return m_regexpPrototypeMethodSlots;
    }

private:
    CompressibleHeapPointer<ObjectStructure> m_regexpPrototypePristineStructure;
    RegExpPrototypeMethodSlots m_regexpPrototypeMethodSlots{};
#if defined(ENABLE_TEMPORAL) && defined(ENABLE_RUNTIME_ICU_BINDER)
    enum class TemporalAvailability : uint8_t { Pending,
                                                Supported,
                                                Unsupported };
    TemporalAvailability m_temporalAvailability{ TemporalAvailability::Supported };
    bool ensureTemporalAvailability(ExecutionState& state);
#endif
    CompressibleHeapPointer<Context> m_context;

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
    CompressibleHeapPointer<Symbol> m_intlLegacyConstructedSymbol;
    CompressibleHeapPointer<IntlDateTimeFormatObject> m_defaultDateTimeFormat[3];

#endif
#if defined(ENABLE_ICU) && defined(ENABLE_INTL_NUMBERFORMAT)
    CompressibleHeapPointer<Object> m_defaultNumberFormat;

#endif

#define DECLARE_BUILTIN_MEMBER_VALUE(builtin, TYPE, objName) \
    CompressibleHeapPointer<TYPE> m_##builtin;

    GLOBALOBJECT_BUILTIN_ALL_LIST(DECLARE_BUILTIN_MEMBER_VALUE)
#undef DECLARE_BUILTIN_MEMBER_VALUE

#define DECLARE_BUILTIN_MEMBER_FUNC(OBJNAME, objName, ARG) \
    void initialize##objName(ExecutionState& state);       \
    void install##objName(ExecutionState& state);

    GLOBALOBJECT_BUILTIN_OBJECT_LIST(DECLARE_BUILTIN_MEMBER_FUNC, )
#undef DECLARE_BUILTIN_MEMBER_FUNC

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
    CompressibleHeapPointer<Object> m_defaultCollator;
#endif

    template <TypedArrayType type, int elementSize>
    FunctionObject* installTypedArray(ExecutionState& state, AtomicString taName, CompressibleHeapPointer<Object>* proto, FunctionObject* typedArrayFunction);
};
} // namespace Escargot

#endif
