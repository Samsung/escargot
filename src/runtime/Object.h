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

#ifndef __EscargotObject__
#define __EscargotObject__

#include "runtime/PointerValue.h"
#include "runtime/ObjectStructure.h"
#include "runtime/ObjectPrivateMemberStructure.h"
#include "runtime/CompressibleHeapPointer.h"
#include "util/Vector.h"
#include "util/TightVector.h"
#if defined(ESCARGOT_V8_COMPAT)
#include "../../compat/v8/V8PropertyFilter.h"
#endif

namespace Escargot {

class Object;
class FunctionObject;
class RegExpObject;
class ErrorObject;
class ArgumentsObject;
class ArrayBufferObject;
class ArrayBufferView;
class DataViewObject;
class ExecutionPauser;

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
// The usual ObjectPropertyValueVector also lives on the stack during object
// creation.  Only this heap-resident view may derive a cage base from `this`.
class CompressedObjectPropertyValueVector {
public:
    CompressedObjectPropertyValueVector() = default;
    CompressedObjectPropertyValueVector(ObjectPropertyValueVector&& values)
        : m_buffer(values.takeBuffer())
    {
    }

    CompressedObjectPropertyValueVector(const CompressedObjectPropertyValueVector&) = delete;
    CompressedObjectPropertyValueVector& operator=(const CompressedObjectPropertyValueVector&) = delete;

    ~CompressedObjectPropertyValueVector()
    {
        if (m_buffer) {
            GC_FREE(m_buffer.raw());
        }
    }

    void operator=(ObjectPropertyValueVector&& values)
    {
        if (m_buffer) {
            GC_FREE(m_buffer.raw());
        }
        m_buffer = values.takeBuffer();
    }

    bool isNonFastMode() const { return m_buffer.isTaggedEmpty(); }
    void setNonFastMode() { m_buffer.setTaggedEmpty(); }
    void setFastMode() { m_buffer.clearTag(); }
    // The property buffer's alignment bit also stores Object's rare-data
    // state. Pointer updates retain it, and the typed GC masks it out.
    bool hasRareDataTag() const { return m_buffer.hasTag(); }
    void setRareDataTag() { m_buffer.setTag(); }

    ObjectPropertyValue& operator[](size_t index) { return m_buffer.value()[index]; }
    const ObjectPropertyValue& operator[](size_t index) const { return m_buffer.value()[index]; }
    ALWAYS_INLINE ObjectPropertyValue& atWithBase(size_t index, uintptr_t base)
    {
        return m_buffer.valueWithBase(base)[index];
    }
    ALWAYS_INLINE const ObjectPropertyValue& atWithBase(size_t index, uintptr_t base) const
    {
        return m_buffer.valueWithBase(base)[index];
    }
    uint32_t compressedPayload() const { return m_buffer.compressedPayload(); }
    ObjectPropertyValue* data() { return m_buffer.raw(); }
    const ObjectPropertyValue* data() const { return m_buffer.raw(); }

    void reset(ObjectPropertyValue* buffer)
    {
        ASSERT(!m_buffer);
        m_buffer = buffer;
    }

    ObjectPropertyValue* takeBuffer()
    {
        ObjectPropertyValue* buffer = m_buffer.raw();
        m_buffer = nullptr;
        return buffer;
    }

    void expandBuffer(size_t size)
    {
        withVector([size](ObjectPropertyValueVector& values) { values.expandBuffer(size); });
    }
    void resizeWithUninitializedValues(size_t oldSize, size_t newSize)
    {
        withVector([oldSize, newSize](ObjectPropertyValueVector& values) { values.resizeWithUninitializedValues(oldSize, newSize); });
    }
    void resizeWithRealloc(size_t newSize);
    void pushBack(const ObjectPropertyValue& value, size_t newSize)
    {
        withVector([&](ObjectPropertyValueVector& values) { values.pushBack(value, newSize); });
    }
    void insert(size_t position, const ObjectPropertyValue& value, size_t currentSize)
    {
        withVector([&](ObjectPropertyValueVector& values) { values.insert(position, value, currentSize); });
    }
    void erase(size_t position, size_t currentSize)
    {
        withVector([&](ObjectPropertyValueVector& values) { values.erase(position, currentSize); });
    }

private:
    template <typename F>
    void withVector(F&& operation)
    {
        ObjectPropertyValueVector values;
        values.reset(m_buffer.raw());
        m_buffer = nullptr;
        operation(values);
        m_buffer = values.takeBuffer();
    }

    CompressibleHeapPointer<ObjectPropertyValue, true> m_buffer;
};
static_assert(sizeof(CompressedObjectPropertyValueVector) == 4, "object property storage should be one compressed pointer");
#endif

#define OBJECT_PROPERTY_NAME_UINT32_VIAS 2
#define MAXIMUM_UINT_FOR_32BIT_PROPERTY_NAME (std::numeric_limits<uint32_t>::max() >> OBJECT_PROPERTY_NAME_UINT32_VIAS)

typedef TightVectorWithNoSizeUseGCRealloc<EncodedValue, GCUtil::gc_malloc_allocator<EncodedValue>> ObjectPrivateFieldValueVector;

struct ObjectPrivateMemberDataChain : public gc {
    Object* m_contextObject;
    ObjectPrivateMemberStructure* m_privateMemberStructure;
    ObjectPrivateFieldValueVector m_privateMemberValues;
    Optional<ObjectPrivateMemberDataChain*> m_nextPiece;

    ObjectPrivateMemberDataChain(Object* contextObject, ObjectPrivateMemberStructure* privateMemberStructure)
        : m_contextObject(contextObject)
        , m_privateMemberStructure(privateMemberStructure)
    {
    }
};

struct ObjectExtendedExtraData : public gc {
    Optional<void*> m_extraData;
    size_t m_removedFinalizerCount;
    TightVector<std::pair<FinalizerFunction, void*>, GCUtil::gc_malloc_allocator<std::pair<FinalizerFunction, void*>>> m_finalizer;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    Optional<GC_finalization_proc> m_nativeFinalizer;
    Optional<void*> m_nativeFinalizerData;
#endif
    Optional<ObjectPrivateMemberDataChain*> m_privateMemberChain;
    Optional<FunctionObject*> m_meaningfulConstructor;
#if defined(ESCARGOT_V8_COMPAT)
    Value m_arrayBufferDetachKey;
    Optional<struct StackTraceData*> m_capturedStack;
    size_t m_detachedMaxByteLength = 0;
    bool m_isExternalArrayBuffer = false;
#if defined(ENABLE_WASM)
    bool m_isWasmMemoryBuffer = false;
#endif
#endif
    ObjectExtendedExtraData(Optional<void*> e)
        : m_extraData(e)
        , m_removedFinalizerCount(0)
    {
    }
};

struct ObjectRareData : public PointerValue {
    bool m_isExtensible : 1;
    bool m_isEverSetAsPrototypeObject : 1;
    bool m_isIndexedPropertyDirtyAsPrototype : 1;
    bool m_isArrayObjectLengthWritable : 1;
    bool m_isSpreadArrayObject : 1;
    bool m_isFinalizerRegistered : 1;
    bool m_isInlineCacheable : 1;
    bool m_hasExtendedExtraData : 1;
    bool m_isHTMLDDA : 1;
#if defined(ESCARGOT_V8_COMPAT)
    bool m_isImmutablePrototype : 1;
    bool m_isCodeLike : 1;
    bool m_hasNamedInterceptor : 1;
    bool m_hasIndexedInterceptor : 1;
    bool m_isTemplateLiteral : 1;
    bool m_keepApiWrapper : 1;
#endif
    uint8_t m_arrayObjectFastModeBufferExpandCount : 8;
    union {
        Optional<void*> m_extraData;
        Optional<ObjectExtendedExtraData*> m_extendedExtraData;
    };
    Optional<Object*> m_prototype;
    union {
        Optional<Object*> m_internalSlot;
        StorePositiveNumberAsOddNumber m_arrayObjectFastModeBufferCapacity;
    };
    explicit ObjectRareData(Optional<Object*> obj);

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
};

class ObjectPropertyName {
public:
    ObjectPropertyName(ExecutionState& state, const Value& v)
    {
        if (v.isUInt32()) {
            uint32_t value = v.asUInt32();
            if (LIKELY(value <= MAXIMUM_UINT_FOR_32BIT_PROPERTY_NAME)) {
                setUIntValue(value);
                return;
            }
        }
        setNameValue(state, v);
    }

    explicit ObjectPropertyName(ExecutionState& state, const int64_t& v)
    {
        if (v >= 0 && v <= MAXIMUM_UINT_FOR_32BIT_PROPERTY_NAME) {
            setUIntValue((uint32_t)v);
        } else {
            setNameValue(state, Value(v));
        }
    }

#if defined(OS_DARWIN) || defined(OS_BAREMETAL)
    // Darwin/bare-metal: size_t is a distinct type from uint32_t/uint64_t, needs explicit overload
    explicit ObjectPropertyName(ExecutionState& state, const size_t& v)
    {
        if (v <= MAXIMUM_UINT_FOR_32BIT_PROPERTY_NAME) {
            setUIntValue((uint32_t)v);
        } else {
            setNameValue(state, Value(v));
        }
    }
#endif

    explicit ObjectPropertyName(ExecutionState& state, const uint64_t& v)
    {
        if (v <= MAXIMUM_UINT_FOR_32BIT_PROPERTY_NAME) {
            setUIntValue((uint32_t)v);
        } else {
            setNameValue(state, Value(v));
        }
    }

    explicit ObjectPropertyName(ExecutionState& state, const uint32_t& v)
    {
        if (v <= MAXIMUM_UINT_FOR_32BIT_PROPERTY_NAME) {
            setUIntValue(v);
        } else {
            setNameValue(state, Value(v));
        }
    }

    ObjectPropertyName(Symbol* symbol)
    {
        m_name = ObjectStructurePropertyName(symbol);
        ASSERT(!isUIntType());
    }

    ObjectPropertyName(const AtomicString& v)
    {
        m_name = v;
        ASSERT(!isUIntType());
    }

    ObjectPropertyName(ExecutionState&, const ObjectStructurePropertyName& v)
    {
        m_name = v;
        ASSERT(!isUIntType());
    }

    ObjectPropertyName(const ObjectStructurePropertyName& v)
    {
        m_name = v;
        ASSERT(!isUIntType());
    }

    inline bool isUIntType() const
    {
        return m_uintData & OBJECT_PROPERTY_NAME_UINT32_VIAS;
    }

    inline bool isStringType() const
    {
        if (LIKELY(isUIntType() || objectStructurePropertyName().isPlainString())) {
            return true;
        }
        return false;
    }

    inline uint32_t uintValue() const
    {
        ASSERT(isUIntType());
        return m_uintData >> OBJECT_PROPERTY_NAME_UINT32_VIAS;
    }

    const ObjectStructurePropertyName& objectStructurePropertyName() const
    {
        ASSERT(!isUIntType());
        return m_name;
    }

    bool isIndexString() const
    {
        if (isUIntType()) {
            return true;
        } else {
            return objectStructurePropertyName().isIndexString();
        }
    }

    ALWAYS_INLINE ObjectStructurePropertyName toObjectStructurePropertyName(ExecutionState& state) const
    {
        if (isUIntType()) {
            return toObjectStructurePropertyNameUintCase(state);
        }
        return objectStructurePropertyName();
    }

    double canonicalNumericIndexString(ExecutionState& state) const
    {
        if (LIKELY(isUIntType())) {
            return uintValue();
        }
        return objectStructurePropertyName().canonicalNumericIndexString(state);
    }

    uint32_t tryToUseAsIndexProperty() const
    {
        // index property uses 32bit unsigned integer
        if (LIKELY(isUIntType())) {
            return uintValue();
        }
        return objectStructurePropertyName().tryToUseAsIndexProperty();
    }

    Value toPlainValue() const
    {
        if (isUIntType()) {
            return Value(uintValue());
        } else {
            return objectStructurePropertyName().toValue();
        }
    }

    String* toExceptionString() const
    {
        if (isUIntType()) {
            return String::fromUint32(uintValue());
        } else {
            return objectStructurePropertyName().toExceptionString();
        }
    }

    Value toPropertyKeyValue(ExecutionState& state) const
    {
        if (isUIntType()) {
            return Value(String::fromUint32(uintValue(), state));
        } else {
            return objectStructurePropertyName().toValue();
        }
    }

private:
    union {
        ObjectStructurePropertyName m_name;
        uint32_t m_uintData;
    };

    inline void setUIntValue(uint32_t value)
    {
        ASSERT(value <= MAXIMUM_UINT_FOR_32BIT_PROPERTY_NAME);
        m_uintData = (value << OBJECT_PROPERTY_NAME_UINT32_VIAS) | OBJECT_PROPERTY_NAME_UINT32_VIAS;
    }

    inline void setNameValue(ExecutionState& state, const Value& v)
    {
        m_name = ObjectStructurePropertyName(state, v);
        ASSERT(!isUIntType());
    }

    ObjectStructurePropertyName toObjectStructurePropertyNameUintCase(ExecutionState& state) const;
};

typedef VectorWithInlineStorage<48, ObjectPropertyName, GCUtil::gc_malloc_allocator<ObjectPropertyName>> ObjectPropertyNameVector;

class JSGetterSetter : public PointerValue {
    friend class ObjectPropertyDescriptor;
    friend class Object;
    friend class DerivedObject;

public:
    JSGetterSetter(Value getter, Value setter)
        : m_getter(getter)
        , m_setter(setter)
    {
        ASSERT(getter.isEmpty() || getter.isCallable() || getter.isUndefined());
        ASSERT(setter.isEmpty() || setter.isCallable() || setter.isUndefined());
    }

    virtual bool isJSGetterSetter() const override
    {
        return true;
    }

    bool hasGetter() const
    {
        return !m_getter.isEmpty();
    }

    bool hasSetter() const
    {
        return !m_setter.isEmpty();
    }

    Value getter() const
    {
        ASSERT(hasGetter());
        return m_getter;
    }

    Value setter() const
    {
        ASSERT(hasSetter());
        return m_setter;
    }

    void setGetter(Value g)
    {
        ASSERT(g.isEmpty() || g.isCallable() || g.isUndefined());
        m_getter = g;
    }

    void setSetter(Value g)
    {
        ASSERT(g.isEmpty() || g.isCallable() || g.isUndefined());
        m_setter = g;
    }

private:
    EncodedValue m_getter;
    EncodedValue m_setter;
};

class ObjectPropertyDescriptor {
    friend class Object;
    friend class DerivedObject;

public:
    enum PresentAttribute {
        NotPresent = 0,
        WritablePresent = 1 << 1,
        EnumerablePresent = 1 << 2,
        ConfigurablePresent = 1 << 3,
        NonWritablePresent = 1 << 4,
        NonEnumerablePresent = 1 << 5,
        NonConfigurablePresent = 1 << 6,
        ValuePresent = 1 << 7,
        AllPresent = WritablePresent | EnumerablePresent | ConfigurablePresent | ValuePresent
    };

    explicit ObjectPropertyDescriptor()
        : m_isDataProperty(false)
        , m_property((PresentAttribute)(NotPresent))
        , m_value(Value())
    {
        // this default constructor is used to create a temporal invalid ObjectPropertyDescriptor
    }

    // for plain data property
    explicit ObjectPropertyDescriptor(const Value& value, PresentAttribute attribute = ObjectPropertyDescriptor::NotPresent)
        : m_isDataProperty(true)
        , m_property((PresentAttribute)(attribute | ValuePresent))
        , m_value(value)
    {
        ASSERT(checkProperty());
    }

    // Accessor descriptor
    explicit ObjectPropertyDescriptor(const JSGetterSetter& jsGetterSetter, PresentAttribute attribute)
        : m_isDataProperty(false)
        , m_property(attribute)
        , m_getterSetter(jsGetterSetter)
    {
        ASSERT(checkProperty());
    }

    // Generic descriptor
    explicit ObjectPropertyDescriptor(PresentAttribute attribute, bool isDataProperty = false)
        : m_isDataProperty(isDataProperty)
        , m_property(attribute)
    {
        ASSERT(!isValuePresent());
        ASSERT(checkProperty());
    }

    explicit ObjectPropertyDescriptor(ExecutionState& state, Object* obj);

    ~ObjectPropertyDescriptor() {}
    ObjectPropertyDescriptor(const ObjectPropertyDescriptor& desc)
    {
        m_property = desc.m_property;
        if (desc.isDataProperty()) {
            m_isDataProperty = true;
            m_value = desc.m_value;
        } else {
            m_isDataProperty = false;
            m_getterSetter = desc.m_getterSetter;
        }
    }

    void operator=(const ObjectPropertyDescriptor& desc)
    {
        if (&desc == this)
            return;

        m_property = desc.m_property;
        if (desc.isDataProperty()) {
            m_isDataProperty = true;
            m_value = desc.m_value;
        } else {
            m_isDataProperty = false;
            m_getterSetter = desc.m_getterSetter;
        }
    }

    const Value& value() const
    {
        ASSERT(isDataProperty());
        ASSERT(isValuePresent());
        return m_value;
    }

    bool isDataDescriptor() const
    {
        return isValuePresent() || isWritablePresent();
    }

    bool isAccessorDescriptor() const
    {
        return !m_isDataProperty;
    }

    bool isGenericDescriptor() const
    {
        return !isDataDescriptor() && !isAccessorDescriptor();
    }

    const PresentAttribute& property() const
    {
        return m_property;
    }

    bool isWritablePresent() const
    {
        return (m_property & WritablePresent) | (m_property & NonWritablePresent);
    }

    bool isEnumerablePresent() const
    {
        return (m_property & EnumerablePresent) | (m_property & NonEnumerablePresent);
    }

    bool isConfigurablePresent() const
    {
        return (m_property & ConfigurablePresent) | (m_property & NonConfigurablePresent);
    }

    bool isValuePresent() const
    {
        return (m_property & ValuePresent);
    }

    bool isWritable() const
    {
        return (m_property & WritablePresent);
    }

    bool isEnumerable() const
    {
        return (m_property & EnumerablePresent);
    }

    bool isConfigurable() const
    {
        return (m_property & ConfigurablePresent);
    }

    bool isDataWritableEnumerableConfigurable() const
    {
        return isDataProperty() && isValuePresent() && isWritable() && isEnumerable() && isConfigurable();
    }

    bool isValuePresentAlone() const
    {
        return (m_property == ValuePresent);
    }

    bool hasJSGetter() const
    {
        ASSERT(!isDataProperty());
        return m_getterSetter.hasGetter();
    }

    bool hasJSSetter() const
    {
        ASSERT(!isDataProperty());
        return m_getterSetter.hasSetter();
    }

    const JSGetterSetter& getterSetter() const
    {
        ASSERT(!isDataProperty());
        return m_getterSetter;
    }

    void setEnumerable(bool enumerable);
    void setConfigurable(bool configurable);
    void setWritable(bool writable);
    void setValue(const Value& v);

    ObjectStructurePropertyDescriptor toObjectStructurePropertyDescriptor() const;
    static ObjectPropertyDescriptor fromObjectStructurePropertyDescriptor(const ObjectStructurePropertyDescriptor& desc, const Value& value);
    static Object* fromObjectPropertyDescriptor(ExecutionState& state, const ObjectPropertyDescriptor& desc);
    static void completePropertyDescriptor(ObjectPropertyDescriptor& desc);

#ifndef NDEBUG
    bool checkProperty() const
    {
        if ((m_property & WritablePresent) && (m_property & NonWritablePresent)) {
            return false;
        }

        if ((m_property & EnumerablePresent) && (m_property & NonEnumerablePresent)) {
            return false;
        }

        if ((m_property & ConfigurablePresent) && (m_property & NonConfigurablePresent)) {
            return false;
        }

        if (!m_isDataProperty && ((m_property & WritablePresent) | (m_property & NonWritablePresent) | (m_property & ValuePresent))) {
            return false;
        }

        return true;
    }
#endif

private:
    bool isDataProperty() const
    {
        return m_isDataProperty;
    }
    bool m_isDataProperty : 1;
    PresentAttribute m_property;
    union {
        Value m_value;
        JSGetterSetter m_getterSetter;
    };
};

class ObjectGetResult {
public:
    ObjectGetResult()
        : m_hasValue(false)
        , m_isWritable(false)
        , m_isEnumerable(false)
        , m_isConfigurable(false)
        , m_isDataProperty(true)
        , m_isDataAccessorProperty(false)
        , m_value()
    {
    }

    ObjectGetResult(const Value& v, bool isWritable, bool isEnumerable, bool isConfigurable)
        : m_hasValue(true)
        , m_isWritable(isWritable)
        , m_isEnumerable(isEnumerable)
        , m_isConfigurable(isConfigurable)
        , m_isDataProperty(true)
        , m_isDataAccessorProperty(false)
        , m_value(v)
    {
    }

    ObjectGetResult(ObjectPropertyNativeGetterSetterData* nativeGetterSetter, Object* self, const EncodedValue& internalData, bool isWritable, bool isEnumerable, bool isConfigurable)
        : m_hasValue(true)
        , m_isWritable(isWritable)
        , m_isEnumerable(isEnumerable)
        , m_isConfigurable(isConfigurable)
        , m_isDataProperty(true)
        , m_isDataAccessorProperty(true)
    {
        m_nativeGetterSetterData.m_nativeGetterSetterData = nativeGetterSetter;
        m_nativeGetterSetterData.m_object = self;
        m_nativeGetterSetterData.m_internalData = internalData;
    }

    ObjectGetResult(JSGetterSetter* getterSetter, bool isEnumerable, bool isConfigurable)
        : m_hasValue(true)
        , m_isWritable(false)
        , m_isEnumerable(isEnumerable)
        , m_isConfigurable(isConfigurable)
        , m_isDataProperty(false)
        , m_isDataAccessorProperty(true)
        , m_jsGetterSetter(getterSetter)
    {
    }

    Value value(ExecutionState& state, const Value& receiver) const
    {
        if (LIKELY(!m_isDataAccessorProperty))
            return m_value;
        return valueSlowCase(state, receiver);
    }

    JSGetterSetter* jsGetterSetter() const
    {
        ASSERT(!isDataProperty());
        return m_jsGetterSetter;
    }

    bool hasValue() const
    {
        return m_hasValue;
    }

    bool isWritable() const
    {
        ASSERT(hasValue());
        ASSERT(isDataProperty());
        return m_isWritable;
    }

    bool isEnumerable() const
    {
        ASSERT(hasValue());
        return m_isEnumerable;
    }

    bool isConfigurable() const
    {
        ASSERT(hasValue());
        return m_isConfigurable;
    }

    bool isDataProperty() const
    {
        ASSERT(hasValue());
        return m_isDataProperty;
    }

    bool isDataAccessorProperty() const
    {
        ASSERT(hasValue());
        return m_isDataAccessorProperty;
    }

    ObjectPropertyDescriptor convertToPropertyDescriptor(ExecutionState& state, const Value& receiver);

    // http://www.ecma-international.org/ecma-262/5.1/#sec-8.10.4
    Value fromPropertyDescriptor(ExecutionState& state, const Value& receiver);

    ObjectPropertyNativeGetterSetterData* nativeGetterSetterData()
    {
        ASSERT(isDataAccessorProperty() && isDataProperty());
        return m_nativeGetterSetterData.m_nativeGetterSetterData;
    }

private:
    bool m_hasValue : 1;
    bool m_isWritable : 1;
    bool m_isEnumerable : 1;
    bool m_isConfigurable : 1;
    // this includes DataAccessorProperty.
    // if isDataAccessorProperty is true, isDataProperty is always true
    bool m_isDataProperty : 1;
    bool m_isDataAccessorProperty : 1;
    union {
        Value m_value;
        struct {
            ObjectPropertyNativeGetterSetterData* m_nativeGetterSetterData;
            Object* m_object;
            EncodedValue m_internalData;
        } m_nativeGetterSetterData;
        JSGetterSetter* m_jsGetterSetter;
    };

protected:
    Value valueSlowCase(ExecutionState& state, const Value& receiver) const;
};

class ObjectHasPropertyResult {
public:
    ObjectHasPropertyResult()
        : m_hasOrdinaryObjectGetResult(true)
        , m_result(ObjectGetResult())
    {
    }

    ObjectHasPropertyResult(const ObjectGetResult& result)
        : m_hasOrdinaryObjectGetResult(true)
        , m_result(result)
    {
    }

    // in this case, hasProperty always returns true
    ObjectHasPropertyResult(Value (*valueHandler)(ExecutionState& state, const ObjectPropertyName& P, void* handlerData), void* handlerData)
        : m_hasOrdinaryObjectGetResult(false)
    {
        m_handler.m_handlerData = handlerData;
        m_handler.m_valueHandler = valueHandler;
    }

    operator bool() const
    {
        return hasProperty();
    }

    bool hasProperty() const
    {
        if (LIKELY(m_hasOrdinaryObjectGetResult)) {
            return m_result.hasValue();
        } else {
            return true;
        }
    }

    Value value(ExecutionState& state, const ObjectPropertyName& P, const Value& receiver)
    {
        if (LIKELY(m_hasOrdinaryObjectGetResult)) {
            return m_result.value(state, receiver);
        } else {
            return m_handler.m_valueHandler(state, P, m_handler.m_handlerData);
        }
    }

private:
    bool m_hasOrdinaryObjectGetResult;
    union {
        ObjectGetResult m_result;
        struct {
            void* m_handlerData;
            Value (*m_valueHandler)(ExecutionState& state, const ObjectPropertyName& P, void* handlerData);
        } m_handler;
    };
};

#define ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER 0

enum class EnumerableOwnPropertiesType {
    Key,
    Value,
    KeyAndValue
};

enum class ElementTypes : uint8_t {
    Undefined = 1,
    Null = 1 << 1,
    Boolean = 1 << 2,
    String = 1 << 3,
    Symbol = 1 << 4,
    Number = 1 << 5,
    BigInt = 1 << 6,
    Object = 1 << 7,
    ALL = Undefined | Null | Boolean | String | Symbol | Number | BigInt | Object
};

class Object : public PointerValue {
    friend class ObjectRef;
#if defined(ESCARGOT_V8_COMPAT)
    friend class V8Operations;
#endif
    friend class Global;
    friend class GlobalObject;
    friend class Interpreter;
    friend class InterpreterSlowPath;
    friend class EnumerateObjectWithDestruction;
    friend class EnumerateObjectWithIteration;
    friend struct ObjectRareData;
    friend class Template;
    friend class ObjectTemplate;

public:
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    static constexpr size_t compressedValuesGCSlot() { return offsetof(Object, m_values) / 4; }
    void* operator new(size_t size);
#endif
    explicit Object(ExecutionState& state);
    static Object* createWithStructure(ExecutionState& state, ObjectStructure* structure, ObjectPropertyValueVector&& values);
    explicit Object(ExecutionState& state, Object* proto);
    enum PrototypeIsNullTag { PrototypeIsNull };
    explicit Object(ObjectStructure* structure, PrototypeIsNullTag);
    explicit Object(ExecutionState& state, PrototypeIsNullTag); // I added new function for reducing checking null for prototype
    // create huge object
    explicit Object(ExecutionState& state, size_t propertyCount,
                    std::pair<Value, Value> (*keyAndValueCallback)(ExecutionState& state, void* data), void* callbackData,
                    bool isWritable, bool isEnumerable, bool isConfigurable);

    static Object* createBuiltinObjectPrototype(ExecutionState& state);
    static Object* createFunctionPrototypeObject(ExecutionState& state, FunctionObject* function);

    virtual bool isOrdinary() const
    {
        return true;
    }

    // https://tc39.es/ecma262/#sec-iscallable , https://tc39.es/ecma262/#sec-isconstructor
    // only Object-derived types can ever be callable/constructable, so these live here
    // instead of on PointerValue
    virtual bool isCallable() const
    {
        return false;
    }

    virtual bool isConstructor() const
    {
        return false;
    }

    bool isConcatSpreadable(ExecutionState& state);

    // http://www.ecma-international.org/ecma-262/6.0/index.html#sec-ordinary-object-internal-methods-and-internal-slots-isextensiblie
    virtual bool isExtensible(ExecutionState&)
    {
        return hasRareData() ? rareData()->m_isExtensible : true;
    }

    // represent that this Object has its own enumeration function other than Object::enumeration
    virtual bool hasOwnEnumeration() const
    {
        return false;
    }

    // http://www.ecma-international.org/ecma-262/6.0/index.html#sec-ordinary-object-internal-methods-and-internal-slots-preventextensions
    virtual bool preventExtensions(ExecutionState&)
    {
        markThisObjectDontNeedStructureTransitionTable();
        ensureRareData()->m_isExtensible = false;
        return true;
    }

    // internal [[prototype]]
    virtual Value getPrototype(ExecutionState&)
    {
        Optional<Object*> prototype = m_prototype.getWithBase(reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX));
        if (UNLIKELY(hasRareData())) {
            prototype = rareData()->m_prototype;
        }
        return prototype ? Value(prototype.value()) : Value(Value::Null);
    }

    // internal [[prototype]]
    virtual Object* getPrototypeObject(ExecutionState&)
    {
        Optional<Object*> prototype = m_prototype.getWithBase(reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX));
        if (UNLIKELY(hasRareData())) {
            prototype = rareData()->m_prototype;
        }
        return prototype.unwrap();
    }

    Optional<Object*> rawInternalPrototypeObject()
    {
        Optional<Object*> prototype = m_prototype.getWithBase(reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX));

        if (UNLIKELY(hasRareData())) {
            prototype = rareData()->m_prototype;
        }
        return prototype;
    }

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    ALWAYS_INLINE Optional<Object*> getPrototypeObjectWithBase(ExecutionState& state, uintptr_t base)
    {
        // A receiver with the same structure can still be a Proxy or another
        // exotic object. Only ordinary vtables allow bypassing the virtual
        // internal method on a simple-IC hit.
        if (LIKELY(hasVTag(g_objectTag) || hasVTag(g_prototypeObjectTag))) {
            return rawInternalPrototypeObjectWithBase(base);
        }
        return getPrototypeObject(state);
    }

    ALWAYS_INLINE Optional<Object*> rawInternalPrototypeObjectWithBase(uintptr_t base) const
    {
        // A cached chain normally has a next prototype. Keep that decode
        // inline instead of sending every hop to a cold non-null branch.
        if (UNLIKELY(!m_prototype)) {
            return nullptr;
        }
        ASSERT(base == (reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)));
        // OR preserves the checked non-zero offset. It lets the compiler
        // remove another null test when advancing the cached chain.
        Object* prototype = reinterpret_cast<Object*>(base | m_prototype.compressedPayload());
        if (UNLIKELY(hasRareData())) {
            return reinterpret_cast<ObjectRareData*>(prototype)->m_prototype;
        }
        return prototype;
    }
#endif

    Optional<Value> readConstructorSlotWithoutState()
    {
        size_t l = m_structure->propertyCount();

        for (size_t i = 0; i < l; i++) {
            if (!m_structure->isIndexProperty(i)
                && m_structure->nonIndexPropertyName(i).isPlainString()
                && m_structure->nonIndexPropertyName(i).plainString()->equals("constructor")) {
                if (m_structure->propertyDescriptor(i).isDataProperty()) {
                    return Value(m_values[i]);
                }
                break;
            }
        }

        return Optional<Value>();
    }

    String* constructorName(ExecutionState& state, bool allowSideEffects = true);
    // Builds a V8-style object tag for errors from stored properties.
    String* classTag(ExecutionState& state);

    // internal [[prototype]]
    virtual bool setPrototype(ExecutionState& state, const Value& proto);

    virtual ObjectGetResult getOwnProperty(ExecutionState& state, const ObjectPropertyName& P);
    virtual bool defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc);
    virtual bool deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& P);
    // callback function should skip un-Enumerable property if needs
    virtual void enumeration(ExecutionState& state, bool (*callback)(ExecutionState& state, Object* self, const ObjectPropertyName&, const ObjectStructurePropertyDescriptor& desc, void* data), void* data, bool shouldSkipSymbolKey = true);
    // ToLength(Get(obj, "length"))
    virtual uint64_t length(ExecutionState& state);

    // https://www.ecma-international.org/ecma-262/10.0/#sec-isarray
    bool isArray(ExecutionState& state);

    virtual bool hasOwnProperty(ExecutionState& state, const ObjectPropertyName& propertyName)
    {
        return getOwnProperty(state, propertyName).hasValue();
    }

    virtual Value getOwnPropertyDescriptor(ExecutionState& state, const ObjectPropertyName& propertyName)
    {
        ObjectGetResult desc = getOwnProperty(state, propertyName);
        return desc.fromPropertyDescriptor(state, this);
    }

    // http://www.ecma-international.org/ecma-262/6.0/#sec-hasproperty
    // basically there is no difference [[hasProperty]] and [[get]]
    // but on ProxyObject, we need to call "has" handler. that's all
    // if you need testing key existence. convert ObjectHasPropertyResult into bool ex) if (O->hasProperty(...)) {}
    // I define return type as ObjectHasPropertyResult for removeing search same object twice by same key, same time.
    virtual ObjectHasPropertyResult hasProperty(ExecutionState& state, const ObjectPropertyName& propertyName);
    virtual ObjectHasPropertyResult hasIndexedProperty(ExecutionState& state, const Value& propertyName);

    typedef VectorWithInlineStorage<32, Value, GCUtil::gc_malloc_allocator<Value>> OwnPropertyKeyVector;
    typedef VectorWithInlineStorage<32, std::pair<Value, ObjectStructurePropertyDescriptor>, CompressiblePointerAllocator<std::pair<Value, ObjectStructurePropertyDescriptor>>> OwnPropertyKeyAndDescVector;
    virtual OwnPropertyKeyVector ownPropertyKeys(ExecutionState& state);
#if defined(ESCARGOT_V8_COMPAT)
    virtual bool hasPropertyInterceptors() const { return false; }
    OwnPropertyKeyVector interceptorKeys(ExecutionState& state, InterceptorKeyFilter filter);
#endif
    bool requiresDynamicEnumeration() const
    {
#if defined(ESCARGOT_V8_COMPAT)
        if (hasPropertyInterceptors())
            return true;
#endif
        return isProxyObject();
    }
    enum class EnumerationLookup { Descriptor,
                                   Attributes,
                                   ForIn };
    ObjectGetResult getOwnPropertyForEnumeration(ExecutionState& state, const ObjectPropertyName& name, EnumerationLookup lookup = EnumerationLookup::Descriptor)
    {
#if defined(ESCARGOT_V8_COMPAT)
        if (hasPropertyInterceptors())
            return interceptorProperty(state, name, lookup);
#endif
        return getOwnProperty(state, name);
    }
    OwnPropertyKeyVector forInKeys(ExecutionState& state)
    {
#if defined(ESCARGOT_V8_COMPAT)
        if (hasPropertyInterceptors()) {
            InterceptorKeyFilter filter;
            filter.enumerableOnly = filter.skipSymbols = true;
            return interceptorKeys(state, filter);
        }
#endif
        return ownPropertyKeys(state);
    }
    virtual bool canUseOwnPropertyKeysFastPath()
    {
        return true;
    }
    OwnPropertyKeyAndDescVector ownPropertyKeysFastPath(ExecutionState& state);

    ObjectGetResult get(ExecutionState& state, const ObjectPropertyName& P)
    {
        return get(state, P, Value(this));
    }
    virtual ObjectGetResult get(ExecutionState& state, const ObjectPropertyName& P, const Value& receiver);
    template <bool skipInterceptors>
    ObjectGetResult ordinaryGet(ExecutionState& state, const ObjectPropertyName& name, const Value& receiver);
    virtual bool set(ExecutionState& state, const ObjectPropertyName& P, const Value& v, const Value& receiver);
    bool isRegExp(ExecutionState& state);

    void setThrowsException(ExecutionState& state, const ObjectPropertyName& P, const Value& v, const Value& receiver);
    void setThrowsExceptionWhenStrictMode(ExecutionState& state, const ObjectPropertyName& P, const Value& v, const Value& receiver);
    void defineOwnPropertyThrowsException(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc)
    {
        if (!defineOwnProperty(state, P, desc)) {
            throwCannotDefineError(state, P.toObjectStructurePropertyName(state));
        }
    }

    void deleteOwnPropertyThrowsException(ExecutionState& state, const ObjectPropertyName& P)
    {
        if (!deleteOwnProperty(state, P)) {
            throwCannotDefineError(state, P.toObjectStructurePropertyName(state));
        }
    }

    ObjectGetResult getIndexedProperty(ExecutionState& state, const Value& property)
    {
        return getIndexedProperty(state, property, this);
    }
    virtual ObjectGetResult getIndexedProperty(ExecutionState& state, const Value& property, const Value& receiver);

    // this function returns value instead of ObjectGetResult
    // can be used for interpreter
    virtual Value getIndexedPropertyValue(ExecutionState& state, const Value& property, const Value& receiver)
    {
        return getIndexedProperty(state, property, receiver).value(state, receiver);
    }

    bool setIndexedProperty(ExecutionState& state, const Value& property, const Value& value)
    {
        return setIndexedProperty(state, property, value, this);
    }
    virtual bool setIndexedProperty(ExecutionState& state, const Value& property, const Value& value, const Value& receiver);
    void setIndexedPropertyThrowsException(ExecutionState& state, const Value& property, const Value& value)
    {
        if (!setIndexedProperty(state, property, value, this)) {
            throwCannotDefineError(state, ObjectStructurePropertyName(state, property.toString(state)));
        }
    }

    void addPrivateField(ExecutionState& state, Object* contextObject, AtomicString propertyName, const Value& value);
    void addPrivateMethod(ExecutionState& state, Object* contextObject, AtomicString propertyName, FunctionObject* fn);
    void addPrivateAccessor(ExecutionState& state, Object* contextObject, AtomicString propertyName, FunctionObject* callback, bool isGetter, bool isSetter);
    Value getPrivateMember(ExecutionState& state, Object* contextObject, AtomicString propertyName, bool shouldReferOuterClass = true);
    void setPrivateMember(ExecutionState& state, Object* contextObject, AtomicString propertyName, const Value& value, bool shouldReferOuterClass = true);
    bool hasPrivateMember(ExecutionState& state, Object* contextObject, AtomicString propertyName, bool shouldReferOuterClass = true);

    void markThisObjectDontNeedStructureTransitionTable()
    {
        m_structure = m_structure->convertToNonTransitionStructure();
    }

    static void nextIndexForward(ExecutionState& state, Object* obj, const int64_t cur, const int64_t len, int64_t& nextIndex);
    static void nextIndexBackward(ExecutionState& state, Object* obj, const int64_t cur, const int64_t end, int64_t& nextIndex);

    virtual void sort(ExecutionState& state, uint64_t length, const std::function<bool(const Value& a, const Value& b)>& comp);
    virtual void toSorted(ExecutionState& state, Object* target, uint64_t length, const std::function<bool(const Value& a, const Value& b)>& comp);

    virtual bool isInlineCacheable()
    {
        if (UNLIKELY(hasRareData())) {
            return rareData()->m_isInlineCacheable;
        }
        return true;
    }

    ObjectRareData* ensureRareData()
    {
        if (!hasRareData()) {
            m_prototype = (Object*)(new ObjectRareData(this));
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            m_values.setRareDataTag();
#endif
        }
        return rareData();
    }

    inline bool hasRareData() const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        ASSERT(m_values.hasRareDataTag() == (m_prototype && m_prototype.value()->isObjectRareData()));
        return m_values.hasRareDataTag();
#else
        return m_prototype != nullptr && m_prototype->isObjectRareData();
#endif
    }

    inline bool hasExtendedExtraData() const
    {
        return (hasRareData() && rareData()->m_hasExtendedExtraData);
    }

    ObjectExtendedExtraData* ensureExtendedExtraData()
    {
        auto rd = ensureRareData();
        if (!rd->m_hasExtendedExtraData) {
            new (&rd->m_extendedExtraData) Optional<ObjectExtendedExtraData*>(new ObjectExtendedExtraData(rd->m_extraData));
            rd->m_hasExtendedExtraData = true;
        }
        return rd->m_extendedExtraData.value();
    }

    virtual bool isEverSetAsPrototypeObject() const
    {
        if (LIKELY(!hasRareData())) {
            return false;
        } else {
            return rareData()->m_isEverSetAsPrototypeObject;
        }
    }

    // whether an indexed property is observable on this object when it sits in
    // a prototype chain, from either storage
    bool mayHaveIndexedPropertyAsPrototype() const
    {
        return m_structure->hasIndexPropertyName() || hasIndexedPropertyOutsideStructure();
    }

    // this object sits in a prototype chain and can answer an array index, so
    // no fast-mode array may keep it in its chain. sticky: an object that once
    // dirtied a chain is never trusted again, which keeps the bit a plain load
    // with no invalidation to track
    bool isIndexedPropertyDirtyAsPrototype() const
    {
        return UNLIKELY(hasRareData()) && rareData()->m_isIndexedPropertyDirtyAsPrototype;
    }

    // the fast-mode ArrayObject invariant: no object in the array's prototype
    // chain can answer an array index. walks the raw [[Prototype]] links so it
    // never runs user code -- a proxy is always dirty as a prototype, so the
    // walk stops before it would need the proxy's getPrototypeOf trap
    static bool prototypeChainMayHaveIndexedProperty(Optional<Object*> proto);

    // this object is already a prototype and just gained an indexed property
    void markIndexedPropertyAppearedAsPrototype(ExecutionState& state);

    bool isSpreadArray() const
    {
        if (LIKELY(!hasRareData())) {
            return false;
        }
        return isArrayObject() && rareData()->m_isSpreadArrayObject;
    }

#if defined(ESCARGOT_V8_COMPAT)
    // A host may discard a pristine wrapper and recreate it later. Changes
    // to the initial shape or observation of the object's identity forbid it.
    void retainApiWrapper()
    {
        if (UNLIKELY(hasRareData()))
            rareData()->m_keepApiWrapper = true;
    }
#endif

    void* extraData()
    {
        if (hasRareData()) {
            auto rd = ensureRareData();
            if (UNLIKELY(rd->m_hasExtendedExtraData)) {
                return rd->m_extendedExtraData->m_extraData.unwrap();
            }
            return rd->m_extraData.unwrap();
        }
        return nullptr;
    }

    void setExtraData(void* e)
    {
        auto rd = ensureRareData();
        if (UNLIKELY(rd->m_hasExtendedExtraData)) {
            rd->m_extendedExtraData->m_extraData = e;
        } else {
            rd->m_extraData = e;
        }
    }

    bool isHTMLDDA() const
    {
        return hasRareData() && rareData()->m_isHTMLDDA;
    }

    void setIsHTMLDDA()
    {
        ensureRareData()->m_isHTMLDDA = true;
    }

    Object* ensureInternalSlot(ExecutionState& state)
    {
        ASSERT(!isArrayObject());
        ensureRareData();
        if (!internalSlot()) {
            setInternalSlot(new Object(state, Object::PrototypeIsNull));
        }
        return internalSlot();
    }

    Object* internalSlot()
    {
        ASSERT(!isArrayObject());
        return hasInternalSlot() ? rareData()->m_internalSlot.value() : nullptr;
    }

    bool hasInternalSlot()
    {
        if (isArrayObject()) {
            return false;
        }
        return hasRareData() && rareData()->m_internalSlot;
    }

    void setInternalSlot(Object* object)
    {
        ASSERT(!isArrayObject());
        ensureRareData()->m_internalSlot = object;
    }

    virtual Context* getFunctionRealm(ExecutionState& state)
    {
        // https://www.ecma-international.org/ecma-262/6.0/#sec-getfunctionrealm
        return state.context();
    }

    // the default implementations below simply throw the "not callable" / "not a constructor"
    // TypeError, so an uncallable Object needs no check at the call site
    virtual Value call(ExecutionState& state, const Value& thisValue, const size_t argc, Value* argv);
#if defined(ESCARGOT_V8_COMPAT)
    ObjectGetResult interceptorProperty(ExecutionState& state, const ObjectPropertyName& name, EnumerationLookup lookup);
    virtual Optional<class ObjectTemplateAccess*> deniedAccess(ExecutionState&) { return {}; }
    virtual bool isCallableTemplateObject() const { return false; }
    virtual Value callAsGetter(ExecutionState& state, const Value& receiver)
    {
        return call(state, receiver, 0, nullptr);
    }
#endif
    virtual Value construct(ExecutionState& state, const size_t argc, Value* argv, Object* newTarget);
    virtual void callConstructor(ExecutionState& state, Object* receiver, const size_t argc, Value* argv, Object* newTarget);

#if defined(ENABLE_TCO)
    bool canBeTailCallTargetRuntime(size_t argc);
#endif

    static Value call(ExecutionState& state, const Value& callee, const Value& thisValue, const size_t argc, Value* argv);
    static Value construct(ExecutionState& state, const Value& constructor, const size_t argc, Value* argv, Optional<Object*> newTarget = NullOption);
    // call constructor with already created object(some clients need this)
    static void callConstructor(ExecutionState& state, const Value& constructor, Object* receiver, const size_t argc, Value* argv, Optional<Object*> newTarget = NullOption);

    static bool setIntegrityLevel(ExecutionState& state, Object* O, bool isSealed);
    static bool testIntegrityLevel(ExecutionState& state, Object* O, bool isSealed);

    // http://www.ecma-international.org/ecma-262/6.0/#sec-getmethod
    static Value getMethod(ExecutionState& state, const Value& O, const ObjectPropertyName& propertyName);
    Optional<Object*> getMethod(ExecutionState& state, const ObjectPropertyName& propertyName, const Value& receiver); // returns nullptr or callable

    // https://www.ecma-international.org/ecma-262/#sec-getv
    static Value getV(ExecutionState& state, const Value& O, const ObjectPropertyName& propertyName);

    static Object* getPrototypeFromConstructor(ExecutionState& state, Object* constructor, Object* (*intrinsicDefaultProtoGetter)(ExecutionState& state, Context* constructorRealm));

    bool hasInstance(ExecutionState& state, const Value O);

    static bool isCompatiblePropertyDescriptor(ExecutionState& state, bool extensible, const ObjectPropertyDescriptor& desc, const ObjectGetResult& current);

    static void throwCannotDefineError(ExecutionState& state, const ObjectStructurePropertyName& P);
    // `object` is used only to build the V8-style "of object '#<Ctor>'"/"of #<Ctor>" tag in the
    // thrown message; `isGetterOnlyAccessor` selects between the "read only property" wording
    // (non-writable data property) and the "which has only a getter" wording (accessor with a
    // getter but no setter) - both are strict-mode ASSIGNMENT failures, never
    // Object.defineProperty/TypedArray-index failures (those keep DefineProperty_NotWritable).
    static void throwCannotWriteError(ExecutionState& state, Object* object, const ObjectStructurePropertyName& P, bool isGetterOnlyAccessor = false);
    void throwCannotDeleteError(ExecutionState& state, const ObjectStructurePropertyName& P);
    // Checks stored descriptors for an accessor without invoking internal methods on proxies.
    static bool isGetterOnlyAccessorProperty(ExecutionState& state, Object* object, const ObjectPropertyName& P);
    static ArrayObject* createArrayFromList(ExecutionState& state, const uint64_t& size, const Value* buffer);
    static ArrayObject* createArrayFromList(ExecutionState& state, const ValueVector& elements);
    static ValueVector createListFromArrayLike(ExecutionState& state, Value obj, uint8_t types = static_cast<uint8_t>(ElementTypes::ALL));
    static ValueVectorWithInlineStorage enumerableOwnProperties(ExecutionState& state, Object* object, EnumerableOwnPropertiesType kind);

    // this function differ with defineOwnProperty.
    // !hasOwnProperty(state, P) is needed for success
    bool defineNativeDataAccessorProperty(ExecutionState& state, const ObjectPropertyName& P, ObjectPropertyNativeGetterSetterData* data, const Value& objectInternalData, bool replaceExisting = false);

    IteratorObject* values(ExecutionState& state);
    IteratorObject* keys(ExecutionState& state);
    IteratorObject* entries(ExecutionState& state);

    Value speciesConstructor(ExecutionState& state, const Value& defaultConstructor);
    virtual void markAsPrototypeObject(ExecutionState& state);

    ALWAYS_INLINE Value uncheckedGetOwnDataProperty(size_t idx)
    {
        ASSERT(m_structure->propertyDescriptor(idx).isDataProperty());
        return m_values[idx];
    }

    ALWAYS_INLINE void uncheckedSetOwnDataProperty(size_t idx, const Value& newValue)
    {
        ASSERT(m_structure->propertyDescriptor(idx).isDataProperty());
        m_values[idx] = newValue;
    }

    virtual void addFinalizer(FinalizerFunction fn, void* data) override;
    virtual bool removeFinalizer(FinalizerFunction fn, void* data, bool shrink) override;

    // true when this object can answer an array-index own property that its
    // ObjectStructure does not record -- string/typed-array/arguments elements,
    // proxy traps, API property handlers. such an object used as a prototype
    // must still count as dirty: fast-mode arrays below it answer holes as
    // undefined and store in place instead of walking up the chain.
    // declared last on purpose: a virtual added in the middle of this class
    // renumbers the vtable slot of every virtual below it -- including the hot
    // markAsPrototypeObject -- and moves them across cache lines for no reason
    virtual bool hasIndexedPropertyOutsideStructure() const
    {
        return false;
    }

    struct FastLookupSymbolResult {
        FastLookupSymbolResult()
            : m_wasSucessful(false)
            , m_propertyIndexInStructure(0)
        {
        }

        FastLookupSymbolResult(bool wasSucessful, Object* o, size_t idx)
            : m_wasSucessful(wasSucessful)
            , m_matchedObject(o)
            , m_propertyIndexInStructure(idx)
        {
        }

        bool wasSucessful() const
        {
            return m_wasSucessful;
        }

        Optional<Object*> matchedObject() const
        {
            return m_matchedObject;
        }

        size_t propertyIndexInStructure() const
        {
            return m_propertyIndexInStructure;
        }

        Value value(ExecutionState& state, Object* receiver)
        {
            ASSERT(wasSucessful());
            if (m_matchedObject) {
                return m_matchedObject->getOwnPropertyUtilForObject(state, m_propertyIndexInStructure, Value(receiver));
            } else {
                return Value();
            }
        }

    private:
        bool m_wasSucessful;
        Optional<Object*> m_matchedObject;
        size_t m_propertyIndexInStructure;
    };
    FastLookupSymbolResult fastLookupForSymbol(ExecutionState& state, Symbol* s, Optional<Object*> protochainSearchStopAt = nullptr);

    // special util function for adding property in builtins
    void directDefineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc);

    // Registers a builtin native method with the canonical attribute set
    // (writable + configurable, non-enumerable). Kept out-of-line so the
    // NativeFunctionObject/ObjectPropertyDescriptor construction is emitted
    // once instead of being inlined at every install site across the builtins
    // (significant code-size win). The explicit function-pointer type matches
    // NativeFunctionPointer (declared in CodeBlock.h, not visible here).
    // returns the created function object so installers can keep a reference
    NEVER_INLINE FunctionObject* defineBuiltinFunction(ExecutionState& state, const AtomicString& name, Value (*fn)(ExecutionState&, Value, size_t, Value*, Optional<Object*>), size_t argc);

    size_t ownPropertyCountOnStructure() const
    {
        return m_structure->propertyCount();
    }

    void preparePropertyStorage(size_t t)
    {
        m_values.expandBuffer(t);
    }

protected:
    // A declined setter must not receive the same store again via
    // [[DefineOwnProperty]] on the receiver.
    template <bool bypassInterceptor>
    bool ordinarySet(ExecutionState& state, const ObjectPropertyName& name, const Value& value, const Value& receiver);

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    static inline void fillCompressedGCDescriptor(GC_word* desc)
    {
        GC_set_bit(desc, offsetof(Object, m_structure) / 4);
        GC_set_bit(desc, offsetof(Object, m_prototype) / 4);
        GC_set_bit(desc, offsetof(Object, m_values) / 4);
    }
#endif
    static inline void fillGCDescriptor(GC_word* desc)
    {
        GC_set_bit(desc, GC_WORD_OFFSET(Object, m_structure));
        GC_set_bit(desc, GC_WORD_OFFSET(Object, m_prototype));
        GC_set_bit(desc, GC_WORD_OFFSET(Object, m_values));
    }

    Object()
        : m_structure(nullptr)
        , m_prototype(nullptr)
    {
        // Leave heap references empty for VMInstance's tag initialization and
        // DateObject's stack temporaries that use only their time value/cache.
    }

    explicit Object(ExecutionState& state, Object* proto, size_t defaultSpace);
    Object(ObjectStructure* structure, Object* proto, size_t defaultSpace);
    // ctor for ObjectTemplate
    explicit Object(ObjectStructure* structure, ObjectPropertyValueVector&& values, Object* proto);

    bool defineOwnPropertyMethod(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc);

    inline ObjectRareData* rareData() const
    {
        ASSERT(hasRareData());
        return reinterpret_cast<ObjectRareData*>(m_prototype.valueWithBase(reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX)));
    }

    ObjectExtendedExtraData* extendedExtraData()
    {
        ASSERT(hasExtendedExtraData());
        return rareData()->m_extendedExtraData.value();
    }

    CompressibleHeapPointer<ObjectStructure> m_structure;
    CompressibleHeapPointer<Object> m_prototype;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    CompressedObjectPropertyValueVector m_values;
#else
    ObjectPropertyValueVector m_values;
#endif

    ALWAYS_INLINE ObjectStructureFindResult findPropertyInStructure(const ObjectPropertyName& propertyName)
    {
        if (LIKELY(propertyName.isUIntType())) {
            return m_structure->findIndexProperty(propertyName.uintValue());
        }
        if (UNLIKELY(m_structure->hasIndexPropertyName())) {
            uint32_t index = propertyName.objectStructurePropertyName().tryToUseAsIndexProperty();
            if (index != Value::InvalidIndexPropertyValue) {
                return m_structure->findIndexProperty(index);
            }
        }
        return m_structure->findNonIndexProperty(propertyName.objectStructurePropertyName());
    }

    ALWAYS_INLINE ObjectStructure* addPropertyToStructure(const ObjectPropertyName& propertyName, const ObjectStructurePropertyDescriptor& descriptor)
    {
        uint32_t index = propertyName.tryToUseAsIndexProperty();
        if (LIKELY(index != Value::InvalidIndexPropertyValue)) {
            return m_structure->addIndexProperty(index, descriptor);
        }
        return m_structure->addNonIndexProperty(propertyName.objectStructurePropertyName(), descriptor);
    }

    ALWAYS_INLINE size_t newPropertyIndexAfterAdd(const ObjectPropertyName& propertyName, size_t previousPropertyCount)
    {
        if (LIKELY(!m_structure->hasPartitionedNonIndexProperties())) {
            return previousPropertyCount;
        }
        uint32_t index = propertyName.tryToUseAsIndexProperty();
        if (index != Value::InvalidIndexPropertyValue) {
            return m_structure->findIndexProperty(index).first;
        }
        if (propertyName.isStringType()) {
            return m_structure->stringPropertyCount() - 1;
        }
        return m_structure->namedPropertyCount() - 1;
    }

    void addValueForNewProperty(ObjectStructure* previousStructure, size_t previousPropertyCount, size_t newPropertyIndex, const Value& value)
    {
        ASSERT(newPropertyIndex <= previousPropertyCount);
        if (UNLIKELY(m_structure->hasPartitionedNonIndexProperties() && !previousStructure->hasPartitionedNonIndexProperties())) {
            ObjectPropertyValueVector reorderedValues;
            reorderedValues.resizeWithUninitializedValues(0, previousPropertyCount + 1);
            for (size_t i = 0; i < previousPropertyCount; i++) {
                ObjectStructureFindResult result;
                if (previousStructure->isIndexProperty(i)) {
                    result = m_structure->findIndexProperty(previousStructure->indexPropertyName(i));
                } else {
                    result = m_structure->findProperty(previousStructure->nonIndexPropertyName(i));
                }
                ASSERT(result.first != SIZE_MAX);
                reorderedValues[result.first] = m_values[i];
            }
            reorderedValues[newPropertyIndex] = value;
            m_values = std::move(reorderedValues);
            return;
        }
        if (newPropertyIndex < previousPropertyCount) {
            m_values.insert(newPropertyIndex, value, previousPropertyCount);
        } else {
            m_values.pushBack(value, previousPropertyCount + 1);
        }
    }

    COMPILE_ASSERT(sizeof(TightVectorWithNoSize<EncodedValue, GCUtil::gc_malloc_allocator<EncodedValue>>) == sizeof(size_t) * 1, "");

    ObjectStructure* structure() const
    {
        return m_structure.value();
    }

    ALWAYS_INLINE Value getOwnDataPropertyUtilForObject(ExecutionState& state, size_t idx)
    {
        return getOwnDataPropertyUtilForObject(state, idx, this);
    }

    ALWAYS_INLINE Value getOwnDataPropertyUtilForObject(ExecutionState& state, size_t idx, const Value& receiver)
    {
        const ObjectStructurePropertyDescriptor& descriptor = m_structure->propertyDescriptor(idx);
        ASSERT(descriptor.isDataProperty());
        if (LIKELY(descriptor.isPlainDataProperty())) {
            return m_values[idx];
        } else {
            return descriptor.nativeGetterSetterData()->m_getter(state, this, receiver, m_values[idx]);
        }
    }

    ALWAYS_INLINE bool setOwnDataPropertyUtilForObjectInner(ExecutionState& state, size_t idx, const ObjectStructurePropertyDescriptor& descriptor, const Value& newValue, const Value& receiver)
    {
        if (LIKELY(descriptor.isPlainDataProperty())) {
            m_values[idx] = newValue;
            return true;
        } else {
            auto* native = descriptor.nativeGetterSetterData();
            if (UNLIKELY(native->m_replaceOnWrite)) {
                // A native getter may supply an initial value until this
                // instance receives its own ordinary data property.
                auto attributes = static_cast<ObjectStructurePropertyDescriptor::PresentAttribute>(native->m_presentAttributes);
                m_structure = m_structure->replacePropertyDescriptor(idx, ObjectStructurePropertyDescriptor::createDataDescriptor(attributes));
                m_values[idx] = newValue;
                return true;
            }
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            EncodedValue t = m_values[idx];
            bool ret = native->m_setter(state, this, receiver, t, newValue);
            m_values[idx] = t;
            return ret;
#else
            return native->m_setter(state, this, receiver, m_values[idx], newValue);
#endif
        }
    }

    ALWAYS_INLINE bool setOwnDataPropertyUtilForObject(ExecutionState& state, size_t idx, const Value& newValue, const Value& receiver)
    {
        const ObjectStructurePropertyDescriptor& descriptor = m_structure->propertyDescriptor(idx);
        if (LIKELY(descriptor.isWritable())) {
            return setOwnDataPropertyUtilForObjectInner(state, idx, descriptor, newValue, receiver);
        } else {
            return false;
        }
    }

    Value getOwnPropertyUtilForObjectAccCase(ExecutionState& state, size_t idx, const Value& receiver);
    Value getOwnPropertyUtilForObject(ExecutionState& state, size_t idx, const Value& receiver)
    {
        const ObjectStructurePropertyDescriptor& descriptor = m_structure->propertyDescriptor(idx);
        if (LIKELY(descriptor.isDataProperty())) {
            if (LIKELY(descriptor.isPlainDataProperty())) {
                return m_values[idx];
            } else {
                return descriptor.nativeGetterSetterData()->m_getter(state, this, receiver, m_values[idx]);
            }
        } else {
            return getOwnPropertyUtilForObjectAccCase(state, idx, receiver);
        }
    }

    NEVER_INLINE Value getOwnNonPlainDataPropertyUtilForObject(ExecutionState& state, size_t idx, const Value& receiver)
    {
        const ObjectStructurePropertyDescriptor& descriptor = m_structure->propertyDescriptor(idx);
        if (LIKELY(descriptor.isDataProperty())) {
            ASSERT(!descriptor.isPlainDataProperty());
            return descriptor.nativeGetterSetterData()->m_getter(state, this, receiver, m_values[idx]);
        } else {
            return getOwnPropertyUtilForObjectAccCase(state, idx, receiver);
        }
    }

    bool setOwnPropertyUtilForObjectAccCase(ExecutionState& state, size_t idx, const Value& newValue, const Value& receiver);
    ALWAYS_INLINE bool setOwnPropertyUtilForObject(ExecutionState& state, size_t idx, const Value& newValue, const Value& receiver)
    {
        const ObjectStructurePropertyDescriptor& descriptor = m_structure->propertyDescriptor(idx);
        if (LIKELY(descriptor.isDataProperty())) {
            return setOwnDataPropertyUtilForObject(state, idx, newValue, receiver);
        } else {
            return setOwnPropertyUtilForObjectAccCase(state, idx, newValue, receiver);
        }
    }

    ALWAYS_INLINE void setOwnPropertyThrowsExceptionWhenStrictMode(ExecutionState& state, size_t idx, const Value& newValue, const Value& receiver)
    {
        if (UNLIKELY(!setOwnPropertyUtilForObject(state, idx, newValue, receiver) && state.inStrictMode())) {
            const ObjectStructurePropertyDescriptor& descriptor = m_structure->propertyDescriptor(idx);
            Object* tagObject = receiver.isObject() ? receiver.asObject() : this;
            throwCannotWriteError(state, tagObject, m_structure->propertyName(state, idx), !descriptor.isDataProperty());
        }
    }

    void setGlobalIntrinsicObject(ExecutionState& state, bool isPrototype = false);

    void deleteOwnProperty(ExecutionState& state, size_t idx);

    void markAsNonInlineCachable();

    void tryToShrinkFinalizers();

    // redefine function used only for builtin installation
    void redefineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc);
};

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
COMPILE_ASSERT(sizeof(Object) == 24, "Object should use three 4-byte pointer slots");
#endif

inline bool Value::isHTMLDDAObject() const
{
    return isObject() && asObject()->isHTMLDDA();
}

class DerivedObject : public Object {
    // DerivedObject is a pure virtual class for sub classes of `Object`

public:
    virtual bool defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc);

protected:
    DerivedObject()
        : Object()
    {
    }
    DerivedObject(ExecutionState& state)
        : Object(state)
    {
    }
    DerivedObject(ExecutionState& state, Object::PrototypeIsNullTag)
        : Object(state, Object::PrototypeIsNull)
    {
    }
    DerivedObject(ExecutionState& state, Object* proto)
        : Object(state, proto)
    {
    }
    DerivedObject(ExecutionState& state, Object* proto, size_t defaultSpace)
        : Object(state, proto, defaultSpace)
    {
    }
    DerivedObject(ObjectStructure* structure, Object* proto, size_t defaultSpace)
        : Object(structure, proto, defaultSpace)
    {
    }
    DerivedObject(ObjectStructure* structure, ObjectPropertyValueVector&& values, Object* proto)
        : Object(structure, std::move(values), proto)
    {
    }
};
} // namespace Escargot

#endif
