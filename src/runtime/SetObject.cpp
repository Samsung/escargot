/*
 * Copyright (c) 2018-present Samsung Electronics Co., Ltd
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
#include "runtime/SetObject.h"
#include "heap/Heap.h"
#include "runtime/ArrayObject.h"
#include "runtime/Context.h"
#include "runtime/KeyedCollectionHashIndex.h"

namespace Escargot {

SetObject::SetObject(ExecutionState& state)
    : SetObject(state, state.context()->globalObject()->setPrototypeObject())
{
}

SetObject::SetObject(ExecutionState& state, Object* proto)
    : DerivedObject(state, proto)
{
}

SetObject::SetObject(ExecutionState& state, Object* proto, SetObjectData&& data)
    : SetObject(state, proto)
{
    m_storage = std::move(data);
}

void* SetObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::SetObject))) {
        GC_word bitmap[(sizeof(SetObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        Object::fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(SetObject, m_storage) / 4);
        GC_set_bit(bitmap, offsetof(SetObject, m_hashIndex) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::SetObject, size, bitmap, sizeof(SetObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::SetObject, size);
#else
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(SetObject)] = { 0 };
        Object::fillGCDescriptor(obj_bitmap);
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(SetObject, m_storage));
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(SetObject, m_hashIndex));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(SetObject));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

void SetObject::clear(ExecutionState& state)
{
    if (m_hashIndex) {
        KeyedCollectionHashIndex::destroy(m_hashIndex.value());
        m_hashIndex = nullptr;
    }
    for (size_t i = 0; i < m_storage.size(); i++) {
        m_storage[i] = Value(Value::EmptyValue);
    }
}

size_t SetObject::findKeyIndex(ExecutionState& state, const Value& key, size_t* outHash)
{
    size_t hash = 0;
    bool hashComputed = false;

    const EncodedValue encodedKey(key);
    if (LIKELY(!m_hashIndex)) {
        size_t threshold = !key.isPointerValue() ? 128 : KeyedCollectionHashIndex::buildThreshold;
        if (UNLIKELY(m_storage.size() >= threshold)) {
            buildOrRebuildHashIndex();
            hash = keyedCollectionHash(key);
            hashComputed = true;
        } else {
            for (size_t i = 0; i < m_storage.size(); i++) {
                const EncodedValue& existingKey = m_storage[i];
                intptr_t p = existingKey.payload();
                if (p == encodedKey.payload()) {
                    return i;
                }
                if (UNLIKELY(p == ValueEmpty)) {
                    continue;
                }
                if (existingKey.equalsToByTheSameValueZeroAlgorithm(state, encodedKey)) {
                    return i;
                }
            }
            if (outHash) {
                *outHash = keyedCollectionHash(key);
            }
            return SIZE_MAX;
        }
    } else {
        hash = keyedCollectionHash(key);
        hashComputed = true;
    }

    if (outHash && hashComputed) {
        *outHash = hash;
    }

    size_t mask = m_hashIndex.value()->capacity - 1;
    size_t i = hash & mask;
    while (true) {
        uint32_t b = m_hashIndex.value()->buckets[i];
        if (!b) {
            return SIZE_MAX;
        }
        const EncodedValue& existingKey = m_storage[b - 1];
        intptr_t p = existingKey.payload();
        if (p == encodedKey.payload()) {
            return b - 1;
        }
        if (LIKELY(p != ValueEmpty) && existingKey.equalsToByTheSameValueZeroAlgorithm(state, encodedKey)) {
            return b - 1;
        }
        i = (i + 1) & mask;
    }
}

void SetObject::buildOrRebuildHashIndex()
{
    size_t live = 0;
    if (m_hashIndex) {
        live = m_hashIndex.value()->liveCount;
    } else {
        for (size_t i = 0; i < m_storage.size(); i++) {
            live += !m_storage[i].isEmpty();
        }
    }
    KeyedCollectionHashIndex* index = KeyedCollectionHashIndex::create(live);
    for (size_t i = 0; i < m_storage.size(); i++) {
        const EncodedValue& key = m_storage[i];
        if (!key.isEmpty()) {
            index->insert(keyedCollectionHash(key), i);
        }
    }
    if (m_hashIndex) {
        KeyedCollectionHashIndex::destroy(m_hashIndex.value());
    }
    m_hashIndex = index;
}

void SetObject::addToHashIndex(size_t storageIndex, size_t hash)
{
#if defined(ESCARGOT_V8_COMPAT)
    Value key = m_storage[storageIndex];
    if (key.isObject())
        key.asObject()->retainApiWrapper();
#endif
    if (!m_hashIndex) {
        return;
    }
    // bump liveCount before the rebuild check so buildOrRebuildHashIndex's
    // trusted liveCount already covers storageIndex, which is already live
    // in m_storage at this point
    m_hashIndex.value()->liveCount++;
    if (UNLIKELY(m_hashIndex.value()->needsRebuild())) {
        buildOrRebuildHashIndex();
        return;
    }
    if (hash == 0) {
        hash = keyedCollectionHash(m_storage[storageIndex]);
    }
    m_hashIndex.value()->insert(hash, storageIndex);
}

bool SetObject::deleteOperation(ExecutionState& state, const Value& key)
{
    size_t i = findKeyIndex(state, key);
    if (i == SIZE_MAX) {
        return false;
    }
    // the hash index keeps a stale bucket for i; it is skipped by comparison
    // and swept at the next rebuild
    m_storage[i] = Value(Value::EmptyValue);
    if (m_hashIndex) {
        ASSERT(m_hashIndex.value()->liveCount > 0);
        if (--m_hashIndex.value()->liveCount == 0) {
            KeyedCollectionHashIndex::destroy(m_hashIndex.value());
            m_hashIndex = nullptr;
        }
    }
    return true;
}

void SetObject::add(ExecutionState& state, const Value& key)
{
    size_t hash = 0;
    if (findKeyIndex(state, key, &hash) != SIZE_MAX) {
        return;
    }

    // If key is -0, let key be +0.
    if (key.isNumber() && key.asNumber() == 0 && std::signbit(key.asNumber())) {
        m_storage.pushBack(Value(0));
    } else {
        m_storage.pushBack(key);
    }
    addToHashIndex(m_storage.size() - 1, hash);
}

bool SetObject::has(ExecutionState& state, const Value& key)
{
    return findKeyIndex(state, key) != SIZE_MAX;
}

size_t SetObject::size() const
{
    if (m_hashIndex) {
        return m_hashIndex.value()->liveCount;
    }

    size_t live = 0;
    for (size_t i = 0; i < m_storage.size(); i++) {
        live += !m_storage[i].isEmpty();
    }
    return live;
}
ArrayObject* SetObject::createDenseArrayCopy(ExecutionState& state, SetObject* src)
{
    const SetObjectData& storage = src->storage();
    ValueVector buffer;
    buffer.reserve(src->size());
    for (size_t i = 0; i < storage.size(); i++) {
        Value v = storage[i];
        // deleted entries are tombstones left in place (see deleteOperation),
        // not physically removed, so they must be skipped rather than copied
        if (LIKELY(!v.isEmpty())) {
            buffer.pushBack(v);
        }
    }
    return new ArrayObject(state, buffer.data(), buffer.size());
}

IteratorObject* SetObject::values(ExecutionState& state)
{
    return new SetIteratorObject(state, this, SetIteratorObject::TypeValue);
}

IteratorObject* SetObject::keys(ExecutionState& state)
{
    return new SetIteratorObject(state, this, SetIteratorObject::TypeValue);
}

IteratorObject* SetObject::entries(ExecutionState& state)
{
    return new SetIteratorObject(state, this, SetIteratorObject::TypeKeyValue);
}

SetIteratorObject::SetIteratorObject(ExecutionState& state, SetObject* set, Type type)
    : IteratorObject(state, state.context()->globalObject()->setIteratorPrototype())
    , m_set(set)
    , m_iteratorIndex(0)
    , m_type(type)
{
}

void* SetIteratorObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::SetIteratorObject))) {
        GC_word bitmap[(sizeof(SetIteratorObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(SetIteratorObject, m_set) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::SetIteratorObject, size, bitmap, sizeof(SetIteratorObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::SetIteratorObject, size);
#else
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(SetIteratorObject)] = { 0 };
        Object::fillGCDescriptor(obj_bitmap);
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(SetIteratorObject, m_set));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(SetIteratorObject));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

std::pair<Value, bool> SetIteratorObject::advance(ExecutionState& state)
{
    // Let s be the value of the [[IteratedSet]] internal slot of O.
    // Let index be the value of the [[SetNextIndex]] internal slot of O.
    // Let itemKind be the value of the [[SetIterationKind]] internal slot of O.
    SetObject* s = m_set;
    size_t index = m_iteratorIndex;
    Type itemKind = m_type;

    // If s is undefined, return CreateIterResultObject(undefined, true).
    if (s == nullptr) {
        return std::make_pair(Value(), true);
    }

    // Let entries be the List that is the value of the [[SetData]] internal slot of s.
    // Repeat while index is less than the total number of elements of entries. The number of elements must be redetermined each time this method is evaluated.
    while (index < s->m_storage.size()) {
        // Let e be entries[index].
        const EncodedValue& e = s->m_storage[index];
        // Set index to index+1.
        index++;
        // Set the [[SetNextIndex]] internal slot of O to index.
        m_iteratorIndex = index;

        if (e.isEmpty()) {
            continue;
        }

        Value result;
        if (itemKind == Type::TypeKeyValue) {
            ArrayObject* arr = new ArrayObject(state, 2, false);
            arr->defineOwnIndexedPropertyWithoutExpanding(state, 0, e);
            arr->defineOwnIndexedPropertyWithoutExpanding(state, 1, e);
            result = arr;
        } else {
            result = e;
        }

        return std::make_pair(result, false);
    }

    // Set the [[IteratedSet]] internal slot of O to undefined.
    m_set = nullptr;
    // Return CreateIterResultObject(undefined, true).
    return std::make_pair(Value(), true);
}
} // namespace Escargot
