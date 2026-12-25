/*
 * Copyright (c) 2019-present Samsung Electronics Co., Ltd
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

#ifndef __EscargotEnumerateObject__
#define __EscargotEnumerateObject__

#include "runtime/Object.h"

namespace Escargot {

class EnumerateObject : public PointerValue {
public:
    virtual bool isEnumerateObject() const override
    {
        return true;
    }

    // Returns the active enumerator if a key is ready.
    virtual EnumerateObject* prepareNextKey(ExecutionState& state) = 0;

    virtual void fillRestElement(ExecutionState& state, Object* result)
    {
        ASSERT_UNREACHABLE();
    }

    size_t m_index;
    EncodedValueTightVector m_keys;

protected:
    EnumerateObject(Object* obj)
        : m_index(0)
        , m_object(obj)
    {
        ASSERT(!!m_object);
    }

    Object* m_object;
};

class EnumerateObjectWithSnapshot : public EnumerateObject {
public:
    EnumerateObject* prepareNextKey(ExecutionState& state) override;

protected:
    explicit EnumerateObjectWithSnapshot(Object* object)
        : EnumerateObject(object)
        , m_arrayLength(0)
    {
    }

    Optional<EnumerateObject*> update(ExecutionState& state);

    // A change in the prototype chain can require a Proxy enumerator.
    virtual Optional<EnumerateObject*> executeEnumeration(ExecutionState& state, EncodedValueTightVector& keys) = 0;
    virtual bool checkIfModified(ExecutionState& state);

    uint32_t m_arrayLength;
};

// enumerate object for destruction operation e.g. var obj = { a, ...b };
// include symbol, exclude prototype chain and check modification during enumetation
class EnumerateObjectWithDestruction : public EnumerateObjectWithSnapshot {
public:
    // for an object pattern with a rest element (isObjectRest), the own keys are read only
    // when the rest element is filled, after every other property of the pattern is bound,
    // and m_keys holds the excluded keys until then
    EnumerateObjectWithDestruction(ExecutionState& state, Object* obj, bool isObjectRest = false)
        : EnumerateObjectWithSnapshot(obj)
        , m_hiddenClass(nullptr)
    {
        if (!isObjectRest) {
            executeEnumeration(state, m_keys);
        }
    }

    void addExcludedKey(const Value& key)
    {
        m_keys.pushBack(key);
    }

    virtual void fillRestElement(ExecutionState& state, Object* result) override;

    inline void* operator new(size_t size, void* p)
    {
        return p;
    }
    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

protected:
    Optional<EnumerateObject*> executeEnumeration(ExecutionState& state, EncodedValueTightVector& keys) override;
    virtual bool checkIfModified(ExecutionState& state) override;

    // m_hiddenClass is left null when keys must be rechecked (see executeEnumeration)
    bool isDynamicEnumeration() const
    {
        return !m_hiddenClass;
    }

    void fillRestElementFromDynamicObject(ExecutionState& state, Object* result, const EncodedValueTightVector& excludedKeys);

    ObjectStructure* m_hiddenClass;
};

// enumerate object for iteration operation (for-in)
// exclude symbol, include prototype chain and check modification during enumeration
class EnumerateObjectWithIteration : public EnumerateObjectWithSnapshot {
public:
    static EnumerateObject* create(ExecutionState& state, Object* object);

    inline void* operator new(size_t size, void* p)
    {
        return p;
    }
    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

private:
    explicit EnumerateObjectWithIteration(Object* object)
        : EnumerateObjectWithSnapshot(object)
    {
    }

    Optional<EnumerateObject*> executeEnumeration(ExecutionState& state, EncodedValueTightVector& keys) override;
    bool checkIfModified(ExecutionState& state) override;

    Vector<ObjectStructure*, GCUtil::gc_malloc_allocator<ObjectStructure*>> m_hiddenClassChain;
};
} // namespace Escargot

#endif
