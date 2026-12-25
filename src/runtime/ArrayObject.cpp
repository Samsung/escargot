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
#include "ArrayObject.h"
#include "TypedArrayObject.h"
#include "ErrorObject.h"
#include "Context.h"
#include "VMInstance.h"
#include "heap/Heap.h"

namespace Escargot {

#if !defined(ESCARGOT_USE_32BIT_IN_64BIT)
ObjectPropertyValue ArrayObject::DummyArrayElement;
#endif

ArrayObject::ArrayObject(ExecutionState& state, ForSpreadArray)
    : DerivedObject(state.context()->vmInstance()->arrayObjectStructure(), state.context()->globalObject()->arrayPrototype(), ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER)
    , m_arrayLength(0)
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    , m_fastModeData()
#else
    , m_fastModeData(nullptr)
#endif
{
    // SpreadArray should be fast mode
    // it does not affect or be affected by indexed property in other prototype objects
    ensureRareData();
#if defined(ESCARGOT_V8_COMPAT)
    state.context()->vmInstance()->sampleObjectAllocation(state, this);
#endif
}

ArrayObject::ArrayObject(ExecutionState& state)
    : ArrayObject(state, state.context()->globalObject()->arrayPrototype())
{
}

ArrayObject::ArrayObject(ExecutionState& state, Object* proto)
    : ArrayObject(state, proto, uint64_t{ 0 }, false)
{
}

ArrayObject::ArrayObject(ExecutionState& state, const uint64_t& size, bool shouldConsiderHole)
    : ArrayObject(state, state.context()->globalObject()->arrayPrototype(), size, shouldConsiderHole)
{
}

ArrayObject::ArrayObject(ExecutionState& state, Object* proto, const uint64_t& size, bool shouldConsiderHole)
    : DerivedObject(state.context()->vmInstance()->arrayObjectStructure(), proto, ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER)
    , m_arrayLength(0)
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    , m_fastModeData()
#else
    , m_fastModeData(nullptr)
#endif
{
    // fast mode requires that nothing in this array's prototype chain can
    // answer an array index; the VM-wide bit only short-circuits the walk while
    // no object in the heap is dirty at all
    if (UNLIKELY(state.context()->vmInstance()->didSomePrototypeObjectDefineIndexedProperty()
                 && Object::prototypeChainMayHaveIndexedProperty(proto))) {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        m_fastModeData.setNonFastMode();
#else
        m_fastModeData = &ArrayObject::DummyArrayElement;
#endif
    }

    if (UNLIKELY(size > ((1LL << 32LL) - 1LL))) {
        if (UNLIKELY(!isFastModeArray())) {
            // m_fastModeData has the initial value `DummyArrayElement`
            // this could trigger an error while destructing of m_fastModeData when an exception thrown right after here
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            m_fastModeData.setFastMode();
#else
            m_fastModeData = nullptr;
#endif
        }
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, ErrorObject::Messages::GlobalObject_InvalidArrayLength);
    }

    if (size)
        setArrayLength(state, size, true, shouldConsiderHole);
#if defined(ESCARGOT_V8_COMPAT)
    state.context()->vmInstance()->sampleObjectAllocation(state, this);
#endif
}

ArrayObject::ArrayObject(ExecutionState& state, const Value* src, const uint64_t& size)
    : ArrayObject(state, state.context()->globalObject()->arrayPrototype(), src, size)
{
}

ArrayObject::ArrayObject(ExecutionState& state, Object* proto, const Value* src, const uint64_t& size)
    : ArrayObject(state, proto, size, false)
{
    // Let array be ! ArrayCreate(0).
    // Let n be 0.
    // For each element e of elements, do
    // Let status be CreateDataProperty(array, ! ToString(n), e).
    // Assert: status is true.
    // Increment n by 1.
    // Return array.

    if (isFastModeArray()) {
        for (size_t n = 0; n < size; n++) {
            setFastModeArrayValueWithoutExpanding(state, n, src[n]);
        }
    } else {
        for (size_t n = 0; n < size; n++) {
            defineOwnProperty(state, ObjectPropertyName(state, n), ObjectPropertyDescriptor(src[n], ObjectPropertyDescriptor::AllPresent));
        }
    }
}

ArrayObject* ArrayObject::createDenseCopy(ExecutionState& state, ArrayObject* src)
{
    ASSERT(src->isFastModeArray());
    const uint32_t len = src->m_arrayLength;
    ArrayObject* dst = new ArrayObject(state, static_cast<uint64_t>(len), false);
    // no allocation happens below, so src->m_fastModeData stays valid
    if (LIKELY(dst->isFastModeArray())) {
        for (uint32_t i = 0; i < len; i++) {
            Value v = src->m_fastModeData[i];
            dst->m_fastModeData[i] = UNLIKELY(v.isEmpty()) ? Value() : v;
        }
    } else {
        for (uint32_t i = 0; i < len; i++) {
            Value v = src->m_fastModeData[i];
            dst->defineOwnProperty(state, ObjectPropertyName(state, i), ObjectPropertyDescriptor(UNLIKELY(v.isEmpty()) ? Value() : v, ObjectPropertyDescriptor::AllPresent));
        }
    }
    return dst;
}

ArrayObject* ArrayObject::createSpreadArray(ExecutionState& state)
{
    // SpreadArray is a Fixed Array which has no __proto__ property
    // Array.Prototype should not affect any SpreadArray operation
    ArrayObject* spreadArray = new ArrayObject(state, __ForSpreadArray__);
    spreadArray->rareData()->m_isSpreadArrayObject = true;
    spreadArray->rareData()->m_prototype = nullptr;

    return spreadArray;
}

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
ArrayObject::ArrayObject(ExecutionState& state, Object* proto, ObjectStructure* structure, uint32_t length)
    : DerivedObject(structure, proto, structure->propertyCount())
    , m_arrayLength(0)
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    , m_fastModeData()
#else
    , m_fastModeData(nullptr)
#endif
{
    // same fast-mode condition as ArrayObject(ExecutionState&, Object*)
    if (UNLIKELY(state.context()->vmInstance()->didSomePrototypeObjectDefineIndexedProperty()
                 && Object::prototypeChainMayHaveIndexedProperty(proto))) {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        m_fastModeData.setNonFastMode();
#else
        m_fastModeData = &ArrayObject::DummyArrayElement;
#endif
        setArrayLength(state, length, true, false);
    } else if (length) {
        // the fitted-storage allocation of setArrayLength() for a fresh array,
        // without its writable-length and hole checks
        m_arrayLength = length;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        m_fastModeData.resizeWithRealloc(length);
        memset(static_cast<void*>(m_fastModeData.data()), 0, sizeof(ObjectPropertyValue) * length);
#else
        m_fastModeData = (EncodedValue*)GC_REALLOC(m_fastModeData, sizeof(EncodedValue) * length);
        memset(static_cast<void*>(m_fastModeData), 0, sizeof(ObjectPropertyValue) * length);
#endif
    }
#if defined(ESCARGOT_V8_COMPAT)
    state.context()->vmInstance()->sampleObjectAllocation(state, this);
#endif
}

ArrayObject* ArrayObject::createRegExpResult(ExecutionState& state, uint64_t size, unsigned index, String* input, bool hasIndices)
{
    ASSERT(size <= std::numeric_limits<uint32_t>::max());
    ObjectStructure* structure = state.context()->vmInstance()->regExpResultStructure(hasIndices);
    ArrayObject* result = new ArrayObject(state, state.context()->globalObject()->arrayPrototype(), structure, static_cast<uint32_t>(size));
    result->m_values[0] = Value(index);
    result->m_values[1] = Value(input);
    for (size_t i = 2; i < structure->propertyCount(); ++i) {
        result->m_values[i] = Value();
    }
    return result;
}

#endif
ObjectHasPropertyResult ArrayObject::hasProperty(ExecutionState& state, const ObjectPropertyName& P)
{
    ObjectGetResult v = getVirtualValue(state, P);
    if (LIKELY(v.hasValue())) {
        return ObjectHasPropertyResult(v);
    }

    return Object::hasProperty(state, P);
}


ObjectGetResult ArrayObject::getOwnProperty(ExecutionState& state, const ObjectPropertyName& P)
{
    ObjectGetResult v = getVirtualValue(state, P);
    if (LIKELY(v.hasValue())) {
        return v;
    } else {
        return Object::getOwnProperty(state, P);
    }
}

bool ArrayObject::defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc)
{
    if (!P.isUIntType() && P.objectStructurePropertyName() == state.context()->staticStrings().length) {
        // Let newLen be ToUint32(Desc.[[Value]]).
        uint32_t newLen = 0;

        if (desc.isValuePresent()) {
            newLen = desc.value().toUint32(state);
            // If newLen is not equal to ToNumber( Desc.[[Value]]), throw a RangeError exception.
            if (newLen != desc.value().toNumber(state)) {
                ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, ErrorObject::Messages::GlobalObject_InvalidArrayLength);
            }
        }
        if (!isLengthPropertyWritable() && desc.isValuePresent() && m_arrayLength != newLen) {
            return false;
        }

        if (desc.isConfigurablePresent() && desc.isConfigurable()) {
            return false;
        }

        if (desc.isEnumerablePresent() && desc.isEnumerable()) {
            return false;
        }

        if (desc.isAccessorDescriptor()) {
            return false;
        }

        if (!isLengthPropertyWritable() && desc.isWritable()) {
            return false;
        }

        if (desc.isValuePresent() && m_arrayLength != newLen) {
            if (newLen > m_arrayLength) {
                // growing: per ArraySetLength step 6, this is a plain atomic
                // OrdinaryDefineOwnProperty over the whole descriptor -- grow
                // the length first (while [[Writable]] is still true, since
                // the non-writable case was already rejected above), and only
                // afterward flip [[Writable]] to false. Doing it in the other
                // order would make setArrayLength's own non-writable growth
                // guard reject this same call for the flag it is itself in
                // the middle of setting.
                if (!setArrayLength(state, newLen)) {
                    return false;
                }
            } else {
                // shrinking: per ArraySetLength steps 9/12.b.ii, [[Writable]]
                // must already read false by the time a non-configurable
                // element blocks full truncation, even though the overall
                // call still fails -- apply it before attempting the shrink.
                if (desc.isWritablePresent() && !desc.isWritable()) {
                    ensureRareData()->m_isArrayObjectLengthWritable = false;
                }
                return setArrayLength(state, newLen);
            }
        }

        if (desc.isWritablePresent() && !desc.isWritable()) {
            ensureRareData()->m_isArrayObjectLengthWritable = false;
        }

        return true;
    }

    uint32_t idx = P.tryToUseAsIndexProperty();
    if (LIKELY(isFastModeArray())) {
        if (LIKELY(idx != Value::InvalidIndexPropertyValue)) {
            uint32_t len = arrayLength(state);
            if (len > idx && !m_fastModeData[idx].isEmpty()) {
                // Non-empty slot of fast-mode array always has {writable:true, enumerable:true, configurable:true}.
                // So, when new desciptor is not present, keep {w:true, e:true, c:true}
                if (UNLIKELY(!(desc.isValuePresentAlone() || desc.isDataWritableEnumerableConfigurable()))) {
                    convertIntoNonFastMode(state);
                    goto NonFastPath;
                }
            } else if (UNLIKELY(!desc.isDataWritableEnumerableConfigurable())) {
                // In case of empty slot property or over-lengthed property,
                // when new desciptor is not present, keep {w:false, e:false, c:false}
                convertIntoNonFastMode(state);
                goto NonFastPath;
            }

            if (!desc.isValuePresent()) {
                convertIntoNonFastMode(state);
                goto NonFastPath;
            }

            if (UNLIKELY(len <= idx)) {
                if (UNLIKELY(!isExtensible(state))) {
                    goto NonFastPath;
                }
                if (UNLIKELY(!setArrayLength(state, idx + 1)) || UNLIKELY(!isFastModeArray())) {
                    goto NonFastPath;
                }
            }
            m_fastModeData[idx] = desc.value();
            return true;
        }
    }

NonFastPath:

    uint32_t oldLen = arrayLength(state);

    if (idx != Value::InvalidIndexPropertyValue) {
        if ((idx >= oldLen) && !isLengthPropertyWritable())
            return false;
        bool succeeded = DerivedObject::defineOwnProperty(state, P, desc);
        if (!succeeded)
            return false;
        if (idx >= oldLen) {
            return setArrayLength(state, idx + 1);
        }
        return true;
    }

    return DerivedObject::defineOwnProperty(state, P, desc);
}

bool ArrayObject::deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& P)
{
    if (!P.isUIntType() && P.toObjectStructurePropertyName(state) == state.context()->staticStrings().length) {
        return false;
    }

    if (LIKELY(isFastModeArray())) {
        uint32_t idx = P.tryToUseAsIndexProperty();
        if (LIKELY(idx != Value::InvalidIndexPropertyValue)) {
            uint32_t len = arrayLength(state);
            if (idx < len) {
                if (!m_fastModeData[idx].isEmpty()) {
                    m_fastModeData[idx] = Value(Value::EmptyValue);
                }
                return true;
            }
        }
    }

    return Object::deleteOwnProperty(state, P);
}

void ArrayObject::enumeration(ExecutionState& state, bool (*callback)(ExecutionState& state, Object* self, const ObjectPropertyName&, const ObjectStructurePropertyDescriptor& desc, void* data), void* data, bool shouldSkipSymbolKey)
{
    if (LIKELY(isFastModeArray())) {
        size_t len = arrayLength(state);
        for (size_t i = 0; i < len; i++) {
            ASSERT(isFastModeArray());
            if (m_fastModeData[i].isEmpty())
                continue;
            if (!callback(state, this, ObjectPropertyName(state, Value(i)), ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::AllPresent), data)) {
                return;
            }
        }
    }

    int attr = isLengthPropertyWritable() ? (int)ObjectStructurePropertyDescriptor::WritablePresent : 0;
    if (!callback(state, this, ObjectPropertyName(state.context()->staticStrings().length), ObjectStructurePropertyDescriptor::createDataDescriptor((ObjectStructurePropertyDescriptor::PresentAttribute)attr), data)) {
        return;
    }

    Object::enumeration(state, callback, data, shouldSkipSymbolKey);
}

void ArrayObject::sort(ExecutionState& state, uint64_t length, const std::function<bool(const Value& a, const Value& b)>& comp)
{
    if (length) {
        if (isFastModeArray()) {
            size_t byteLength = sizeof(Value) * length;
            bool canUseStack = byteLength <= 1024;
            Value* tempBuffer = canUseStack ? (Value*)alloca(byteLength) : CustomAllocator<Value>().allocate(length);

            for (uint64_t i = 0; i < length; i++) {
                tempBuffer[i] = m_fastModeData[i];
            }

            Value* tempSpace = canUseStack ? (Value*)alloca(byteLength) : CustomAllocator<Value>().allocate(length);

            mergeSort(tempBuffer, length, tempSpace, [&](const Value& a, const Value& b, bool* lessOrEqualp) -> bool {
                *lessOrEqualp = comp(a, b);
                return true;
            });

            // The comparator may resize the array or change its descriptors.
            // Only write directly while fast storage covers the sorted range.
            if (LIKELY(isFastModeArray() && arrayLength(state) >= length)) {
                for (uint64_t i = 0; i < length; i++) {
                    m_fastModeData[i] = tempBuffer[i];
                }
            } else {
                for (uint64_t i = 0; i < length; i++) {
                    if (tempBuffer[i].isEmpty()) {
                        deleteOwnPropertyThrowsException(state, ObjectPropertyName(state, Value(i)));
                    } else {
                        setIndexedPropertyThrowsException(state, Value(i), tempBuffer[i]);
                    }
                }
            }

            if (!canUseStack) {
                GC_FREE(tempSpace);
                GC_FREE(tempBuffer);
            }
        } else {
            Object::sort(state, length, comp);
        }
    }
}

void ArrayObject::toSorted(ExecutionState& state, Object* target, uint64_t length, const std::function<bool(const Value& a, const Value& b)>& comp)
{
    ASSERT(target && target->isArrayObject() && target->length(state) == length);
    ArrayObject* arr = target->asArrayObject();

    if (length) {
        if (isFastModeArray()) {
            size_t byteLength = sizeof(Value) * length;
            bool canUseStack = byteLength <= 1024;
            Value* tempBuffer = canUseStack ? (Value*)alloca(byteLength) : CustomAllocator<Value>().allocate(length);

            for (uint64_t i = 0; i < length; i++) {
                // toSorted handles all hole elements as undefined values
                Value v = m_fastModeData[i];
                tempBuffer[i] = v.isEmpty() ? Value() : v;
            }

            Value* tempSpace = canUseStack ? (Value*)alloca(byteLength) : CustomAllocator<Value>().allocate(length);

            mergeSort(tempBuffer, length, tempSpace, [&](const Value& a, const Value& b, bool* lessOrEqualp) -> bool {
                *lessOrEqualp = comp(a, b);
                return true;
            });

            ASSERT(arr->arrayLength(state) == length);
            if (LIKELY(arr->isFastModeArray())) {
                for (uint64_t i = 0; i < length; i++) {
                    arr->m_fastModeData[i] = tempBuffer[i];
                }
            } else {
                // fast-mode could be changed due to the compare function executed in the previous merge sort
                for (uint64_t i = 0; i < length; i++) {
                    arr->setIndexedProperty(state, Value(i), tempBuffer[i], arr);
                }
            }

            if (!canUseStack) {
                GC_FREE(tempSpace);
                GC_FREE(tempBuffer);
            }
        } else {
            Object::toSorted(state, arr, length, comp);
        }
    }
}

void* ArrayObject::operator new(size_t size)
{
    return CustomAllocator<ArrayObject>().allocate(1);
}

void ArrayObject::iterateArrays(ExecutionState& state, HeapObjectIteratorCallback callback)
{
    iterateSpecificKindOfObject(state, HeapObjectKind::ArrayObjectKind, callback);
}

void ArrayObject::convertIntoNonFastMode(ExecutionState& state)
{
    if (!isFastModeArray())
        return;

    m_structure = structure()->convertToNonTransitionStructure();

    // convert to non-fast mode first because it could affect Object::defineOwnProperty
    // hold a temporal array until the end of non-fast mode conversion
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    ObjectPropertyValueVector tempFastModeData;
    tempFastModeData.reset(m_fastModeData.takeBuffer());
    m_fastModeData.setNonFastMode();
#else
    ObjectPropertyValue* tempFastModeData = m_fastModeData;
    m_fastModeData = &ArrayObject::DummyArrayElement;
#endif

    auto length = arrayLength(state);
    for (size_t i = 0; i < length; i++) {
        if (!tempFastModeData[i].isEmpty()) {
            Object::defineOwnPropertyThrowsException(state, ObjectPropertyName(state, Value(i)), ObjectPropertyDescriptor(tempFastModeData[i], ObjectPropertyDescriptor::AllPresent));
        }
    }

    // deallocate fast mode data
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    tempFastModeData.resizeWithUninitializedValues(length, 0);
#else
    GC_FREE(tempFastModeData);
#endif
}

bool ArrayObject::copyFastModeElementsFrom(ExecutionState& state, ArrayObject* src, uint32_t srcStart, uint32_t dstStart, uint32_t count)
{
    ASSERT(isFastModeArray() && src->isFastModeArray());
    ASSERT(srcStart + count <= src->m_arrayLength);
    if (m_arrayLength < dstStart + count) {
        setArrayLength(state, dstStart + count, true, false);
        if (UNLIKELY(!isFastModeArray())) {
            return false;
        }
    }

    for (uint32_t i = 0; i < count; i++) {
        Value v = src->m_fastModeData[srcStart + i];
        if (LIKELY(!v.isEmpty())) {
            m_fastModeData[dstStart + i] = v;
        }
    }
    return true;
}

bool ArrayObject::pushIntoFastModeElements(ExecutionState& state, Value* values, size_t count)
{
    ASSERT(isFastModeArray());
    uint32_t oldLength = m_arrayLength;
    // useFitStorage=false: this is append growth, so let setArrayLength keep
    // tracking spare capacity (see its append-growth fast path) instead of
    // reallocating to the exact new size every push() call
    if (UNLIKELY(!setArrayLength(state, oldLength + (uint32_t)count, false, true, false)) || UNLIKELY(!isFastModeArray())) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        m_fastModeData[oldLength + i] = values[i];
    }
    return true;
}

bool ArrayObject::setArrayLength(ExecutionState& state, const Value& newLength)
{
    // Assignment to an already non-writable length fails before converting
    // the value, even if it equals the current length.
    if (UNLIKELY(!isLengthPropertyWritable())) {
        return false;
    }

    bool isPrimitiveValue;
    if (LIKELY(newLength.isPrimitive())) {
        isPrimitiveValue = true;
    } else {
        isPrimitiveValue = false;
    }
    // Let newLen be ToUint32(Desc.[[Value]]).
    uint32_t newLen = newLength.toUint32(state);
    // If newLen is not equal to ToNumber( Desc.[[Value]]), throw a RangeError exception.
    if (newLen != newLength.toNumber(state)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, ErrorObject::Messages::GlobalObject_InvalidArrayLength);
    }

    bool ret;
    if (UNLIKELY(!isPrimitiveValue && !isLengthPropertyWritable())) {
        // Conversion may have made length non-writable. The assignment had
        // already passed its writable check, so defining the same length succeeds.
        ret = m_arrayLength == newLen;
    } else {
        ret = setArrayLength(state, newLen, true);
    }
    return ret;
}

bool ArrayObject::setArrayLength(ExecutionState& state, const uint32_t newLength, bool useFitStorage, bool considerHole, bool clearNewSlots)
{
    bool isFastMode = isFastModeArray();

    // growing while the length property is already non-writable must fail
    // outright, before touching length or the backing store -- this is what
    // an index write at/past the current length (push, arr[arr.length]=v,
    // defineProperty) hits per the Array exotic [[DefineOwnProperty]]
    // algorithm. Checked here, before any mutation, unlike the post-hoc
    // isLengthPropertyWritable() check below (which covers the shrink /
    // no-growth-needed case, e.g. `Object.defineProperty(arr, "length",
    // {value: smaller, writable: false})`, where the resize itself is this
    // call's own doing and must still go through).
    if (UNLIKELY(isFastMode && newLength > arrayLength(state) && !isLengthPropertyWritable())) {
        return false;
    }

    if (UNLIKELY(isFastMode && (newLength > ESCARGOT_ARRAY_NON_FASTMODE_MIN_SIZE) && considerHole)) {
        uint32_t orgLength = arrayLength(state);
        constexpr uint32_t maxSize = std::numeric_limits<uint32_t>::max() / 2;
        if (newLength > orgLength && ((newLength - orgLength > ESCARGOT_ARRAY_NON_FASTMODE_START_MIN_GAP) || newLength >= maxSize)) {
            convertIntoNonFastMode(state);
            isFastMode = false;
        }
    }

    if (LIKELY(isFastMode)) {
        auto oldLength = arrayLength(state);
        if (LIKELY(oldLength != newLength)) {
            m_arrayLength = newLength;
            if (useFitStorage || oldLength == 0 || newLength <= ESCARGOT_ARRAY_FASTMODE_EXACT_ALLOC_MAX_LENGTH) {
                bool hasRD = hasRareData();
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
                m_fastModeData.resizeWithRealloc(newLength);

                if (oldLength < newLength) {
                    memset(static_cast<void*>(m_fastModeData.data() + oldLength), 0, sizeof(ObjectPropertyValue) * (newLength - oldLength));
                }
#else
                size_t oldCapacity = hasRD ? (size_t)rareData()->m_arrayObjectFastModeBufferCapacity : 0;
                if (oldCapacity) {
                    if (newLength > oldCapacity) {
                        m_fastModeData = (EncodedValue*)GC_REALLOC(m_fastModeData, sizeof(EncodedValue) * newLength);

                        if (oldLength < newLength) {
                            memset(static_cast<void*>(m_fastModeData + oldLength), 0, sizeof(ObjectPropertyValue) * (newLength - oldLength));
                        }

                    } else {
                        m_fastModeData = (EncodedValue*)GC_REALLOC(m_fastModeData, sizeof(EncodedValue) * newLength);
                    }
                } else {
                    m_fastModeData = (EncodedValue*)GC_REALLOC(m_fastModeData, sizeof(EncodedValue) * newLength);

                    if (oldLength < newLength) {
                        memset(static_cast<void*>(m_fastModeData + oldLength), 0, sizeof(ObjectPropertyValue) * (newLength - oldLength));
                    }
                }
#endif
                if (hasRD) {
                    rareData()->m_arrayObjectFastModeBufferCapacity = 0;
                }
            } else {
                ASSERT(newLength > ESCARGOT_ARRAY_FASTMODE_EXACT_ALLOC_MAX_LENGTH);

                const size_t minExpandCountForUsingLog2Function = 3;
                bool hasRD = hasRareData();
                size_t oldCapacity = hasRD ? (size_t)rareData()->m_arrayObjectFastModeBufferCapacity : 0;
                // Zero means the backing store was fitted to the array length.
                if (!oldCapacity) {
                    oldCapacity = oldLength;
                }
                // push()/arr[arr.length]=v/defineProperty-at-end all funnel through here as
                // a +1 length bump. That pattern means more growth is likely coming, so skip
                // the conservative %130-for-a-few-times ramp (meant for one-off length jumps,
                // e.g. `arr.length = N`) and go straight to power-of-two doubling, same as a
                // typical std::vector push_back.
                bool isAppendGrowth = (newLength == oldLength + 1);

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
                auto rd = ensureRareData();
                if (newLength > oldCapacity) {
                    size_t newCapacity;
                    if (isAppendGrowth || rd->m_arrayObjectFastModeBufferExpandCount >= minExpandCountForUsingLog2Function) {
                        ComputeReservedCapacityFunctionWithLog2<> f;
                        newCapacity = f(newLength);
                    } else {
                        ComputeReservedCapacityFunctionWithPercent<130> f;
                        newCapacity = f(newLength);
                    }
                    m_fastModeData.resizeWithRealloc(newCapacity);


                    if (oldLength < newLength) {
                        memset(static_cast<void*>(m_fastModeData.data() + oldLength), 0, sizeof(ObjectPropertyValue) * (newLength - oldLength));
                    }

                    rd->m_arrayObjectFastModeBufferCapacity = newCapacity;
                    if (rd->m_arrayObjectFastModeBufferExpandCount < minExpandCountForUsingLog2Function) {
                        rd->m_arrayObjectFastModeBufferExpandCount++;
                    }
                } else {
                    if (oldLength < newLength) {
                        memset(static_cast<void*>(m_fastModeData.data() + oldLength), 0, sizeof(ObjectPropertyValue) * (newLength - oldLength));
                    }

                    rd->m_arrayObjectFastModeBufferCapacity = oldCapacity;
                }
#else
                auto rd = ensureRareData();
                if (newLength > oldCapacity) {
                    size_t newCapacity;
                    if (isAppendGrowth || rd->m_arrayObjectFastModeBufferExpandCount >= minExpandCountForUsingLog2Function) {
                        ComputeReservedCapacityFunctionWithLog2<> f;
                        newCapacity = f(newLength);
                    } else {
                        ComputeReservedCapacityFunctionWithPercent<130> f;
                        newCapacity = f(newLength);
                    }
                    auto newFastModeData = (EncodedValue*)GC_MALLOC(sizeof(EncodedValue) * newCapacity);
                    memcpy(newFastModeData, m_fastModeData, sizeof(EncodedValue) * oldLength);
                    GC_FREE(m_fastModeData);
                    m_fastModeData = newFastModeData;

                    if (clearNewSlots && oldLength < newLength) {
                        memset(static_cast<void*>(m_fastModeData + oldLength), 0, sizeof(ObjectPropertyValue) * (newLength - oldLength));
                    }

                    rd->m_arrayObjectFastModeBufferCapacity = newCapacity;
                    if (rd->m_arrayObjectFastModeBufferExpandCount < minExpandCountForUsingLog2Function) {
                        rd->m_arrayObjectFastModeBufferExpandCount++;
                    }
                } else {
                    if (clearNewSlots && oldLength < newLength) {
                        memset(static_cast<void*>(m_fastModeData + oldLength), 0, sizeof(ObjectPropertyValue) * (newLength - oldLength));
                    }
                    rd->m_arrayObjectFastModeBufferCapacity = oldCapacity;
                }
#endif
            }

            if (UNLIKELY(!isLengthPropertyWritable())) {
                convertIntoNonFastMode(state);
            }
        }
        return true;
    } else {
        int64_t oldLen = arrayLength(state);
        int64_t newLen = newLength;

        while (newLen < oldLen) {
            oldLen--;
            ObjectPropertyName key(state, oldLen);

            if (!getOwnProperty(state, key).hasValue()) {
                int64_t result;
                Object::nextIndexBackward(state, this, oldLen, -1, result);
                oldLen = result;

                if (oldLen < newLen) {
                    break;
                }

                key = ObjectPropertyName(state, Value(oldLen));
            }

            bool deleteSucceeded = deleteOwnProperty(state, key);
            if (!deleteSucceeded) {
                m_arrayLength = oldLen + 1;
                return false;
            }
        }
        m_arrayLength = newLength;
        return true;
    }
}

ObjectGetResult ArrayObject::getVirtualValue(ExecutionState& state, const ObjectPropertyName& P)
{
    if (!P.isUIntType() && P.objectStructurePropertyName() == state.context()->staticStrings().length) {
        return ObjectGetResult(Value(m_arrayLength), isLengthPropertyWritable(), false, false);
    }
    if (LIKELY(isFastModeArray())) {
        uint32_t idx = P.tryToUseAsIndexProperty();
        if (LIKELY(idx != Value::InvalidIndexPropertyValue) && LIKELY(idx < arrayLength(state))) {
            Value v = m_fastModeData[idx];
            if (LIKELY(!v.isEmpty())) {
                return ObjectGetResult(v, true, true, true);
            }
            return ObjectGetResult();
        }
    }
    return ObjectGetResult();
}

ObjectHasPropertyResult ArrayObject::hasIndexedProperty(ExecutionState& state, const Value& propertyName)
{
    if (LIKELY(isFastModeArray())) {
        // Fast path: only handle UInt32 and String to avoid toString()/valueOf() side effects
        // Object property keys can trigger toString()/valueOf() which may convert array to non-fast mode
        uint32_t idx = Value::InvalidIndexPropertyValue;
        if (LIKELY(propertyName.isUInt32())) {
            idx = propertyName.asUInt32();
        } else if (propertyName.isString()) {
            idx = propertyName.asString()->tryToUseAsIndex32();
        }
        if (LIKELY(idx != Value::InvalidIndexPropertyValue) && LIKELY(idx < arrayLength(state))) {
            Value v = m_fastModeData[idx];
            if (LIKELY(!v.isEmpty())) {
                return ObjectHasPropertyResult(ObjectGetResult(v, true, true, true));
            }
        }
        // For Object or other types, fall through to standard property lookup to avoid side effects
    }
    return hasProperty(state, ObjectPropertyName(state, propertyName));
}

ObjectGetResult ArrayObject::getIndexedProperty(ExecutionState& state, const Value& property, const Value& receiver)
{
    if (LIKELY(isFastModeArray())) {
        // Fast path: only handle UInt32 and String to avoid toString()/valueOf() side effects
        // Object property keys can trigger toString()/valueOf() which may convert array to non-fast mode
        uint32_t idx = Value::InvalidIndexPropertyValue;
        if (LIKELY(property.isUInt32())) {
            idx = property.asUInt32();
        } else if (property.isString()) {
            idx = property.asString()->tryToUseAsIndex32();
        }
        if (LIKELY(idx != Value::InvalidIndexPropertyValue) && LIKELY(idx < arrayLength(state))) {
            Value v = m_fastModeData[idx];
            if (LIKELY(!v.isEmpty())) {
                return ObjectGetResult(v, true, true, true);
            }
        }
        // For Object or other types, fall through to standard property lookup to avoid side effects
    }
    return get(state, ObjectPropertyName(state, property), receiver);
}

bool ArrayObject::setIndexedProperty(ExecutionState& state, const Value& property, const Value& value, const Value& receiver)
{
    // checking isUint32 to prevent invoke toString on property more than once while calling setIndexedProperty
    if (LIKELY(isFastModeArray() && property.isUInt32())) {
        uint32_t idx = property.tryToUseAsIndexProperty(state);
        if (LIKELY(idx != Value::InvalidIndexPropertyValue)) {
            uint32_t len = arrayLength(state);
            if (UNLIKELY(len <= idx)) {
                if (UNLIKELY(!isExtensible(state))) {
                    return false;
                }
                if (UNLIKELY(!setArrayLength(state, idx + 1)) || UNLIKELY(!isFastModeArray())) {
                    return set(state, ObjectPropertyName(state, property), value, this);
                }
                // fast, non-fast mode can be changed while changing length
                if (LIKELY(isFastModeArray())) {
                    m_fastModeData[idx] = value;
                    return true;
                }
            } else {
                m_fastModeData[idx] = value;
                return true;
            }
        }
    }
    return set(state, ObjectPropertyName(state, property), value, receiver);
}

bool ArrayObject::preventExtensions(ExecutionState& state)
{
    // first, convert to non-fast-mode.
    // then, set preventExtensions
    convertIntoNonFastMode(state);
    return Object::preventExtensions(state);
}

uint64_t ArrayObject::length(ExecutionState& state)
{
    return arrayLength(state);
}

void ArrayObject::markAsPrototypeObject(ExecutionState& state)
{
    Object::markAsPrototypeObject(state);
    convertIntoNonFastMode(state);
}

ArrayIteratorObject::ArrayIteratorObject(ExecutionState& state, Object* a, Type type)
    : IteratorObject(state, state.context()->globalObject()->arrayIteratorPrototype())
    , m_array(a)
    , m_iteratorNextIndex(0)
    , m_type(type)
{
}

void* ArrayIteratorObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::ArrayIteratorObject))) {
        GC_word bitmap[(sizeof(ArrayIteratorObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(ArrayIteratorObject, m_array) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::ArrayIteratorObject, size, bitmap, sizeof(ArrayIteratorObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::ArrayIteratorObject, size);
#else
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(ArrayIteratorObject)] = { 0 };
        Object::fillGCDescriptor(obj_bitmap);
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(ArrayIteratorObject, m_array));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(ArrayIteratorObject));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

std::pair<Value, bool> ArrayIteratorObject::advance(ExecutionState& state)
{
    // Let a be the value of the [[IteratedObject]] internal slot of O.
    Object* a = m_array;
    // If a is undefined, return CreateIterResultObject(undefined, true).
    if (a == nullptr) {
        return std::make_pair(Value(), true);
    }
    // Let index be the value of the [[ArrayIteratorNextIndex]] internal slot of O.
    size_t index = m_iteratorNextIndex;
    // Let itemKind be the value of the [[ArrayIterationKind]] internal slot of O.
    Type itemKind = m_type;

    size_t len;
    // a fast-mode array answers both the length read and the element read from
    // its internal storage, so the generic property lookups can be skipped
    Optional<ArrayObject*> fastArray;
    // If a has a [[TypedArrayName]] internal slot, then
    if (a->isTypedArrayObject()) {
        // If IsDetachedBuffer(a.[[ViewedArrayBuffer]]) is true, throw a TypeError exception.
        if (a->asArrayBufferView()->buffer()->isDetachedBuffer()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().lazyArrayIterator().string(), true, state.context()->staticStrings().next.string(), ErrorObject::Messages::GlobalObject_DetachedBuffer);
            return std::make_pair(Value(), false);
        }
        // https://tc39.es/ecma262/#sec-istypedarrayoutofbounds
        // 5. Let byteOffsetStart be O.[[ByteOffset]].
        // 6. If O.[[ArrayLength]] is auto, then
        //     a. Let byteOffsetEnd be bufferByteLength.
        // 7. Else,
        //     a. Let elementSize be TypedArrayElementSize(O).
        //     b. Let byteOffsetEnd be byteOffsetStart + O.[[ArrayLength]] × elementSize.
        // 8. If byteOffsetStart > bufferByteLength or byteOffsetEnd > bufferByteLength, return true.
        auto bufferByteLength = a->asArrayBufferView()->buffer()->byteLength();
        auto byteOffsetStart = a->asTypedArrayObject()->byteOffset();
        auto byteOffsetEnd = byteOffsetStart + a->asTypedArrayObject()->byteLength();
        if (byteOffsetStart > bufferByteLength || byteOffsetEnd > bufferByteLength || a->asTypedArrayObject()->wasResetByInvalidByteLength()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().lazyArrayIterator().string(), true, state.context()->staticStrings().next.string(), ErrorObject::Messages::GlobalObject_DetachedBuffer);
            return std::make_pair(Value(), false);
        }
        // Let len be a.[[ArrayLength]].
        len = a->asArrayBufferView()->arrayLength();
    } else if (LIKELY(a->isArrayObject() && a->asArrayObject()->isFastModeArray())) {
        fastArray = a->asArrayObject();
        len = fastArray.value()->arrayLength(state);
    } else {
        // Let len be ? ToLength(? Get(a, "length")).
        len = a->length(state);
    }

    // If index ≥ len, then
    if (index >= len) {
        // Set the value of the [[IteratedObject]] internal slot of O to undefined.
        m_array = nullptr;
        // Return CreateIterResultObject(undefined, true).
        return std::make_pair(Value(), true);
    }

    // Set the value of the [[ArrayIteratorNextIndex]] internal slot of O to index+1.
    m_iteratorNextIndex = index + 1;

    // If itemKind is "key", return CreateIterResultObject(index, false).
    if (itemKind == Type::TypeKey) {
        return std::make_pair(Value(index), false);
    } else {
        Value elementValue;
        if (LIKELY(fastArray)) {
            elementValue = fastArray.value()->m_fastModeData[index];
            // a hole must still be resolved through the prototype chain
            if (UNLIKELY(elementValue.isEmpty())) {
                elementValue = a->getIndexedProperty(state, Value(index)).value(state, a);
            }
        } else {
            elementValue = a->getIndexedProperty(state, Value(index)).value(state, a);
        }
        if (itemKind == Type::TypeValue) {
            return std::make_pair(elementValue, false);
        } else {
            ASSERT(itemKind == Type::TypeKeyValue);
            Value v[2] = { Value(index), elementValue };
            Value resultValue = Object::createArrayFromList(state, 2, v);
            return std::make_pair(resultValue, false);
        }
    }
}

const ObjectPropertyValue* ArrayObject::storage() const
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    return m_fastModeData.data();
#else
    return m_fastModeData;
#endif
}

ArrayPrototypeObject::ArrayPrototypeObject(ExecutionState& state)
    : ArrayObject(state, state.context()->globalObject()->objectPrototype())
{
    convertIntoNonFastMode(state);
}

void ArrayPrototypeObject::markAsPrototypeObject(ExecutionState& state)
{
    // as in PrototypeObject::markAsPrototypeObject: an ArrayPrototypeObject
    // keeps its elements in its ObjectStructure -- it is non-fast mode from
    // construction -- so the virtual query cannot be true and re-marking on
    // every `new` must not pay for an indirect call
    ASSERT(!hasIndexedPropertyOutsideStructure());
    if (UNLIKELY(structure()->hasIndexPropertyName() && !isIndexedPropertyDirtyAsPrototype())) {
        state.context()->vmInstance()->somePrototypeObjectDefineIndexedProperty(state, this, true);
    }
}

bool ArrayPrototypeObject::isEverSetAsPrototypeObject() const
{
    ASSERT(!hasRareData() || !rareData()->m_isEverSetAsPrototypeObject);
    return true;
}
} // namespace Escargot
