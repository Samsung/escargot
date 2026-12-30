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
#include "runtime/MapObject.h"
#include "heap/Heap.h"
#include "runtime/ArrayObject.h"
#include "runtime/Context.h"
#include "runtime/KeyedCollectionHashIndex.h"

namespace Escargot {

MapObject::MapObject(ExecutionState& state)
    : MapObject(state, state.context()->globalObject()->mapPrototype())
{
}

MapObject::MapObject(ExecutionState& state, Object* proto)
    : DerivedObject(state, proto)
{
}

void* MapObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::MapObject))) {
        GC_word bitmap[(sizeof(MapObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        Object::fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(MapObject, m_storage) / 4);
        GC_set_bit(bitmap, offsetof(MapObject, m_hashIndex) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::MapObject, size, bitmap, sizeof(MapObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::MapObject, size);
#else
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(MapObject)] = { 0 };
        Object::fillGCDescriptor(obj_bitmap);
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(MapObject, m_storage));
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(MapObject, m_hashIndex));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(MapObject));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

void MapObject::clear(ExecutionState& state)
{
    if (m_hashIndex) {
        KeyedCollectionHashIndex::destroy(m_hashIndex.value());
        m_hashIndex = nullptr;
    }
    for (size_t i = 0; i < m_storage.size(); i++) {
        m_storage[i].first = Value(Value::EmptyValue);
        m_storage[i].second = Value(Value::EmptyValue);
    }
}

size_t MapObject::findKeyIndex(ExecutionState& state, const Value& key, size_t* outHash)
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
                const EncodedValue& existingKey = m_storage[i].first;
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
        const EncodedValue& existingKey = m_storage[b - 1].first;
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

void MapObject::buildOrRebuildHashIndex()
{
    size_t live = 0;
    if (m_hashIndex) {
        live = m_hashIndex.value()->liveCount;
    } else {
        for (size_t i = 0; i < m_storage.size(); i++) {
            live += !m_storage[i].first.isEmpty();
        }
    }
    KeyedCollectionHashIndex* index = KeyedCollectionHashIndex::create(live);
    for (size_t i = 0; i < m_storage.size(); i++) {
        const EncodedValue& key = m_storage[i].first;
        if (!key.isEmpty()) {
            index->insert(keyedCollectionHash(key), i);
        }
    }
    if (m_hashIndex) {
        KeyedCollectionHashIndex::destroy(m_hashIndex.value());
    }
    m_hashIndex = index;
}

void MapObject::addToHashIndex(size_t storageIndex, size_t hash)
{
#if defined(ESCARGOT_V8_COMPAT)
    Value key = m_storage[storageIndex].first;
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
        hash = keyedCollectionHash(m_storage[storageIndex].first);
    }
    m_hashIndex.value()->insert(hash, storageIndex);
}

bool MapObject::deleteOperation(ExecutionState& state, const Value& key)
{
    size_t i = findKeyIndex(state, key);
    if (i == SIZE_MAX) {
        return false;
    }
    // the hash index keeps a stale bucket for i; it is skipped by comparison
    // and swept at the next rebuild
    m_storage[i].first = Value(Value::EmptyValue);
    m_storage[i].second = Value(Value::EmptyValue);
    if (m_hashIndex) {
        ASSERT(m_hashIndex.value()->liveCount > 0);
        if (--m_hashIndex.value()->liveCount == 0) {
            KeyedCollectionHashIndex::destroy(m_hashIndex.value());
            m_hashIndex = nullptr;
        }
    }
    return true;
}

Value MapObject::get(ExecutionState& state, const Value& key)
{
    size_t i = findKeyIndex(state, key);
    return i == SIZE_MAX ? Value() : Value(m_storage[i].second);
}

static Value canonicalizeKeyedCollectionKey(Value& key)
{
    // If key is -0, let key be +0.
    if (key.isNumber() && key.asNumber() == 0 && std::signbit(key.asNumber())) {
        return Value(0);
    }
    return key;
}

Value MapObject::getOrInsert(ExecutionState& state, Value& key, const Value& value)
{
    key = canonicalizeKeyedCollectionKey(key);
    size_t hash = 0;
    size_t i = findKeyIndex(state, key, &hash);
    if (i != SIZE_MAX) {
        return m_storage[i].second;
    }

    m_storage.pushBack(std::make_pair(key, value));
    addToHashIndex(m_storage.size() - 1, hash);
    return value;
}

Value MapObject::getOrInsertComputed(ExecutionState& state, Value& key, const Value& callback)
{
    if (!callback.isCallable()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::NOT_Callable);
    }
    key = canonicalizeKeyedCollectionKey(key);

    size_t hash = 0;
    size_t i = findKeyIndex(state, key, &hash);
    if (i != SIZE_MAX) {
        return m_storage[i].second;
    }

    Value argv[1] = { key };
    Value value = Object::call(state, callback, Value(), 1, argv);

    // the callback may have mutated the map
    size_t newHash = 0;
    i = findKeyIndex(state, key, &newHash);
    if (i != SIZE_MAX) {
        m_storage[i].second = value;
        return value;
    }

    m_storage.pushBack(std::make_pair(key, value));
    addToHashIndex(m_storage.size() - 1, newHash);
    return value;
}

bool MapObject::has(ExecutionState& state, const Value& key)
{
    return findKeyIndex(state, key) != SIZE_MAX;
}

void MapObject::set(ExecutionState& state, const Value& key, const Value& value)
{
    size_t hash = 0;
    size_t i = findKeyIndex(state, key, &hash);
    if (i != SIZE_MAX) {
        m_storage[i].second = value;
        return;
    }

    // If key is -0, let key be +0.
    if (key.isNumber() && key.asNumber() == 0 && std::signbit(key.asNumber())) {
        m_storage.pushBack(std::make_pair(Value(0), value));
    } else {
        m_storage.pushBack(std::make_pair(key, value));
    }
    addToHashIndex(m_storage.size() - 1, hash);
}

size_t MapObject::size() const
{
    if (m_hashIndex) {
        return m_hashIndex.value()->liveCount;
    }

    size_t live = 0;
    for (size_t i = 0; i < m_storage.size(); i++) {
        live += !m_storage[i].first.isEmpty();
    }
    return live;
}
IteratorObject* MapObject::values(ExecutionState& state)
{
    return new MapIteratorObject(state, this, MapIteratorObject::TypeValue);
}

IteratorObject* MapObject::keys(ExecutionState& state)
{
    return new MapIteratorObject(state, this, MapIteratorObject::TypeKey);
}

IteratorObject* MapObject::entries(ExecutionState& state)
{
    return new MapIteratorObject(state, this, MapIteratorObject::TypeKeyValue);
}

MapIteratorObject::MapIteratorObject(ExecutionState& state, MapObject* map, Type type)
    : IteratorObject(state, state.context()->globalObject()->mapIteratorPrototype())
    , m_map(map)
    , m_iteratorIndex(0)
    , m_type(type)
{
}

void* MapIteratorObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::MapIteratorObject))) {
        GC_word bitmap[(sizeof(MapIteratorObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(MapIteratorObject, m_map) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::MapIteratorObject, size, bitmap, sizeof(MapIteratorObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::MapIteratorObject, size);
#else
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(MapIteratorObject)] = { 0 };
        Object::fillGCDescriptor(obj_bitmap);
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(MapIteratorObject, m_map));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(MapIteratorObject));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

std::pair<Value, bool> MapIteratorObject::advance(ExecutionState& state)
{
    // Let m be the value of the [[Map]] internal slot of O.
    // Let index be the value of the [[MapNextIndex]] internal slot of O.
    // Let itemKind be the value of the [[MapIterationKind]] internal slot of O.
    MapObject* m = m_map;
    size_t index = m_iteratorIndex;
    Type itemKind = m_type;

    // If m is undefined, return CreateIterResultObject(undefined, true).
    if (m == nullptr) {
        return std::make_pair(Value(), true);
    }

    // Let entries be the List that is the value of the [[MapData]] internal slot of m.
    // Repeat while index is less than the total number of elements of entries. The number of elements must be redetermined each time this method is evaluated.
    while (index < m->m_storage.size()) {
        // Let e be the Record {[[Key]], [[Value]]} that is the value of entries[index].
        const auto& e = m->m_storage[index];
        // Set index to index+1.
        index++;
        // Set the [[MapNextIndex]] internal slot of O to index.
        m_iteratorIndex = index;

        if (e.first.isEmpty()) {
            continue;
        }
        // If e.[[Key]] is not empty, then
        // If itemKind is "key", let result be e.[[Key]].
        // Else if itemKind is "value", let result be e.[[Value]].
        // Else,
        // Assert: itemKind is "key+value".
        // Let result be CreateArrayFromList(« e.[[Key]], e.[[Value]] »).
        // Return CreateIterResultObject(result, false).
        Value result;
        if (itemKind == Type::TypeKey) {
            result = e.first;
        } else if (itemKind == Type::TypeValue) {
            result = e.second;
        } else if (itemKind == Type::TypeKeyValue) {
            ArrayObject* arr = new ArrayObject(state, 2, false);
            arr->defineOwnIndexedPropertyWithoutExpanding(state, 0, e.first);
            arr->defineOwnIndexedPropertyWithoutExpanding(state, 1, e.second);
            result = arr;
        }
        return std::make_pair(result, false);
    }

    // Set the [[Map]] internal slot of O to undefined.
    m_map = nullptr;
    // Return CreateIterResultObject(undefined, true).
    return std::make_pair(Value(), true);
}
} // namespace Escargot
