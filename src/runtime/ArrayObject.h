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

#ifndef __EscargotArrayObject__
#define __EscargotArrayObject__

#include "runtime/Object.h"
#include "runtime/ErrorObject.h"
#include "runtime/IteratorObject.h"

namespace Escargot {

#define ESCARGOT_ARRAY_NON_FASTMODE_MIN_SIZE 65536 * 16
#define ESCARGOT_ARRAY_NON_FASTMODE_START_MIN_GAP 1024
// below this length, setArrayLength allocates the backing store at the exact
// requested size instead of tracking spare capacity in ObjectRareData -- a
// handful of elements is cheap to reallocate outright and most arrays never
// grow past it, so it isn't worth paying for capacity bookkeeping
#define ESCARGOT_ARRAY_FASTMODE_EXACT_ALLOC_MAX_LENGTH 16

class ArrayIteratorObject;

class ArrayObject : public DerivedObject {
    friend class VMInstance;
    friend class Global;
    friend class Interpreter;
    friend class InterpreterSlowPath;
    friend class EnumerateObjectWithSnapshot;
    friend class EnumerateObjectWithDestruction;
    friend class EnumerateObjectWithIteration;
    friend class ArrayIteratorObject;
    friend class IteratorRecord;
    friend Value builtinArrayConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget);
    friend void initializeCustomAllocators();
    friend int getValidValueInArrayObject(void* ptr, GC_mark_pair* arr);

    // dummy element to represent non-fast mode array
#if !defined(ESCARGOT_USE_32BIT_IN_64BIT)
    static ObjectPropertyValue DummyArrayElement;
#endif

    enum ForSpreadArray { __ForSpreadArray__ };

public:
    explicit ArrayObject(ExecutionState& state);
    explicit ArrayObject(ExecutionState& state, Object* proto);
    ArrayObject(ExecutionState& state, const uint64_t& size, bool shouldConsiderHole = true);
    ArrayObject(ExecutionState& state, Object* proto, const uint64_t& size, bool shouldConsiderHole = true);
    ArrayObject(ExecutionState& state, const Value* src, const uint64_t& size);
    ArrayObject(ExecutionState& state, Object* proto, const Value* src, const uint64_t& size);

    static ArrayObject* createSpreadArray(ExecutionState& state);
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    static ArrayObject* createRegExpResult(ExecutionState& state, uint64_t size, unsigned index, String* input, bool hasIndices);
#endif

    virtual bool hasOwnEnumeration() const override
    {
        return true;
    }

    virtual ObjectHasPropertyResult hasProperty(ExecutionState& state, const ObjectPropertyName& P) override;
    virtual ObjectGetResult getOwnProperty(ExecutionState& state, const ObjectPropertyName& P) override;
    virtual bool defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc) override;
    virtual bool deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& P) override;
    virtual void enumeration(ExecutionState& state, bool (*callback)(ExecutionState& state, Object* self, const ObjectPropertyName&, const ObjectStructurePropertyDescriptor& desc, void* data), void* data, bool shouldSkipSymbolKey = true) override;
    virtual void sort(ExecutionState& state, uint64_t length, const std::function<bool(const Value& a, const Value& b)>& comp) override;
    virtual void toSorted(ExecutionState& state, Object* target, uint64_t length, const std::function<bool(const Value& a, const Value& b)>& comp) override;
    virtual ObjectGetResult getIndexedProperty(ExecutionState& state, const Value& property, const Value& receiver) override;
    virtual ObjectHasPropertyResult hasIndexedProperty(ExecutionState& state, const Value& propertyName) override;
    virtual bool setIndexedProperty(ExecutionState& state, const Value& property, const Value& value, const Value& receiver) override;
    virtual bool preventExtensions(ExecutionState&) override;
    virtual uint64_t length(ExecutionState& state) override;
    virtual void markAsPrototypeObject(ExecutionState& state) override;

    // Use custom allocator for Array object (for Badtime)
    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    static void iterateArrays(ExecutionState& state, HeapObjectIteratorCallback callback);

    // bulk-copies count elements from src[srcStart..] into this[dstStart..],
    // growing this array when needed; both arrays must be fast-mode. Source
    // holes are skipped (destination slots stay as they are), matching the
    // generic per-index HasProperty/Get/DefineOwnProperty loop when prototypes
    // hold no indexed properties. Returns false when the growth dropped this
    // array out of fast mode and nothing was copied.
    bool copyFastModeElementsFrom(ExecutionState& state, ArrayObject* src, uint32_t srcStart, uint32_t dstStart, uint32_t count);

    // appends `count` values starting at the current length, growing capacity
    // once for the whole batch instead of once per element (see push()'s
    // caller) -- lets Array.prototype.push skip the per-element virtual
    // setIndexedProperty dispatch (index boxing + isFastModeArray/isUInt32
    // re-derivation) entirely for the common fast-mode case. Array must
    // already be fast-mode. Returns false when growth dropped this array out
    // of fast mode (huge sparse gap, non-writable length); nothing was
    // written in that case and the caller must fall back to the generic path.
    bool pushIntoFastModeElements(ExecutionState& state, Value* values, size_t count);

    // builds a plain dense array holding the same elements as src, with holes
    // materialized as undefined. src must be a fast-mode array that is iterated
    // by the pristine builtin ArrayIterator (see tryFastArrayIterationSource),
    // which is what makes this observably identical to running that iterator.
    static ArrayObject* createDenseCopy(ExecutionState& state, ArrayObject* src);

    ALWAYS_INLINE bool isFastModeArray() const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return !m_fastModeData.isNonFastMode();
#else
        return (m_fastModeData != &ArrayObject::DummyArrayElement);
#endif
    }

    ALWAYS_INLINE uint32_t fastModeArrayLength() const
    {
        return m_arrayLength;
    }

    const ObjectPropertyValue* storage() const;

    ALWAYS_INLINE bool isLengthPropertyWritableDirect() const
    {
        return isLengthPropertyWritable();
    }

    ALWAYS_INLINE bool setArrayLengthDirect(ExecutionState& state, const uint32_t newLength, bool useFitStorage = false, bool considerHole = true, bool clearNewSlots = true)
    {
        return setArrayLength(state, newLength, useFitStorage, considerHole, clearNewSlots);
    }

    ALWAYS_INLINE Value getFastModeValue(size_t idx) const
    {
        ASSERT(isFastModeArray());
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return m_fastModeData.data()[idx];
#else
        return m_fastModeData[idx];
#endif
    }

    ALWAYS_INLINE void setFastModeValue(size_t idx, const Value& v)
    {
        ASSERT(isFastModeArray());
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        m_fastModeData.data()[idx] = v;
#else
        m_fastModeData[idx] = v;
#endif
    }

    ALWAYS_INLINE ObjectPropertyValue* fastModeDataRaw()
    {
        ASSERT(isFastModeArray());
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return m_fastModeData.data();
#else
        return m_fastModeData;
#endif
    }

    void defineOwnIndexedPropertyWithoutExpanding(ExecutionState& state, const size_t& index, const Value& value)
    {
        ASSERT(index < arrayLength(state));
        if (LIKELY(isFastModeArray())) {
            setFastModeArrayValueWithoutExpanding(state, index, value);
        } else {
            DerivedObject::defineOwnProperty(state, ObjectPropertyName(state, index), ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
        }
    }

protected:
    ArrayObject()
        : DerivedObject()
        , m_arrayLength(0)
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        , m_fastModeData()
#else
        , m_fastModeData(nullptr)
#endif
    {
        // default constructor
        // only called by Global::initialize to set tag value
    }

    // constructor for SpreadArray (ArrayObject::createSpreadArray)
    ArrayObject(ExecutionState& state, ForSpreadArray);

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    // constructor for RegExp exec results (ArrayObject::createRegExpResult):
    // the named-property storage is sized for `structure` once instead of
    // being grown from the default, and the element store is allocated fitted
    // to `length` without the generic length-change checks
    ArrayObject(ExecutionState& state, Object* proto, ObjectStructure* structure, uint32_t length);
#endif

    void convertIntoNonFastMode(ExecutionState& state);

private:
    bool isLengthPropertyWritable() const
    {
        return hasRareData() ? rareData()->m_isArrayObjectLengthWritable : true;
    }

    void setFastModeArrayValueWithoutExpanding(ExecutionState& state, size_t idx, const Value& v)
    {
        ASSERT(isFastModeArray());
        ASSERT(idx < arrayLength(state));
        m_fastModeData[idx] = v;
    }

    ALWAYS_INLINE const uint32_t& arrayLength(ExecutionState&)
    {
        return m_arrayLength;
    }

    bool setArrayLength(ExecutionState& state, const Value& newLength);
    bool setArrayLength(ExecutionState& state, const uint32_t newLength, bool useFitStorage = false, bool considerHole = true, bool clearNewSlots = true);

    ObjectGetResult getVirtualValue(ExecutionState& state, const ObjectPropertyName& P);

    uint32_t m_arrayLength;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    CompressedObjectPropertyValueVector m_fastModeData;
#else
    ObjectPropertyValue* m_fastModeData;
#endif
};

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
static_assert(sizeof(ArrayObject) == 32, "array mode must fit in the compressed buffer slot");
#endif

class ArrayPrototypeObject : public ArrayObject {
    friend class Global;

public:
    explicit ArrayPrototypeObject(ExecutionState& state);

    virtual void markAsPrototypeObject(ExecutionState& state) override;
    virtual bool isEverSetAsPrototypeObject() const override;

private:
    ArrayPrototypeObject()
        : ArrayObject()
    {
        // dummy default constructor
        // only called by Global::initialize to set tag value
    }
};

class ArrayIteratorObject : public IteratorObject {
    friend class IteratorRecord;

public:
    enum Type {
        TypeKey,
        TypeValue,
        TypeKeyValue
    };

    ArrayIteratorObject(ExecutionState& state, Object* array, Type type);

    virtual bool isArrayIteratorObject() const override
    {
        return true;
    }

    virtual std::pair<Value, bool> advance(ExecutionState& state) override;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

private:
    CompressibleHeapPointer<Object> m_array;

    size_t m_iteratorNextIndex;
    Type m_type;
};
} // namespace Escargot

#endif
