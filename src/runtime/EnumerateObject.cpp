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

#include "Escargot.h"
#include "EnumerateObject.h"
#include "runtime/EncodedValue.h"
#include "runtime/ArrayObject.h"
#include "runtime/TypedArrayObject.h"

namespace Escargot {

EnumerateObject* EnumerateObjectWithSnapshot::prepareNextKey(ExecutionState& state)
{
    if (UNLIKELY(checkIfModified(state))) {
        if (auto replacement = update(state)) {
            auto* next = replacement->prepareNextKey(state);
            if (!next) {
                delete replacement.value();
            }
            return next;
        }
    }

    return m_index < m_keys.size() ? this : nullptr;
}

Optional<EnumerateObject*> EnumerateObjectWithSnapshot::update(ExecutionState& state)
{
    EncodedValueTightVector newKeys;
    if (auto replacement = executeEnumeration(state, newKeys)) {
        return replacement;
    }

    VectorWithInlineStorage<32, Value, GCUtil::gc_malloc_allocator<Value>> remainingKeys;
    for (size_t i = 0; i < newKeys.size(); i++) {
        const auto& key = newKeys[i];
        // Retain only keys that were still pending in the previous snapshot.
        if (std::find(m_keys.begin() + m_index, m_keys.end(), key) != m_keys.end()) {
            remainingKeys.push_back(key);
        }
    }

    // Keep the visited prefix so a later change to the prototype chain can
    // transfer all visited names to a Proxy enumerator.
    if (m_keys.size() != m_index + remainingKeys.size()) {
        m_keys.resizeWithUninitializedValues(m_index + remainingKeys.size());
    }
    for (size_t i = 0; i < remainingKeys.size(); i++) {
        m_keys[m_index + i] = remainingKeys[i];
    }
    return NullOption;
}

bool EnumerateObjectWithSnapshot::checkIfModified(ExecutionState& state)
{
    if (m_object->isArrayObject()) {
        ArrayObject* obj = m_object->asArrayObject();
        if (UNLIKELY(obj->arrayLength(state) != m_arrayLength)) {
            return true;
        }
        if (obj->isFastModeArray() && m_index < m_keys.size()) {
            Value currentKey = m_keys[m_index];
            // a key already consumed by destructuring is left empty, and there
            // is nothing to re-check for it
            if (!currentKey.isEmpty()) {
                auto idx = currentKey.tryToUseAsIndex(state);
                if (idx < m_arrayLength) {
                    if (obj->m_fastModeData[idx].isEmpty()) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

void* EnumerateObjectWithDestruction::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(EnumerateObjectWithDestruction)] = { 0 };
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(EnumerateObjectWithDestruction, m_keys));
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(EnumerateObjectWithDestruction, m_object));
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(EnumerateObjectWithDestruction, m_hiddenClass));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(EnumerateObjectWithDestruction));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

void* EnumerateObjectWithIteration::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(EnumerateObjectWithIteration)] = { 0 };
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(EnumerateObjectWithIteration, m_keys));
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(EnumerateObjectWithIteration, m_object));
        GC_set_bit(obj_bitmap, GC_WORD_OFFSET(EnumerateObjectWithIteration, m_hiddenClassChain));
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(EnumerateObjectWithIteration));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

static bool isExcludedKey(const EncodedValueTightVector& excludedKeys, const Value& key)
{
    for (size_t i = 0; i < excludedKeys.size(); i++) {
        Value excludedKey = excludedKeys[i];
        if (key.isString() && excludedKey.isString()) {
            if (key.asString()->equals(excludedKey.asString())) {
                return true;
            }
        } else if (key.isSymbol() && excludedKey.isSymbol()) {
            if (key.asSymbol() == excludedKey.asSymbol()) {
                return true;
            }
        }
    }
    return false;
}

// CopyDataProperties(result, m_object, excludedKeys) with observable key and descriptor callbacks
// https://tc39.es/ecma262/#sec-copydataproperties
void EnumerateObjectWithDestruction::fillRestElementFromDynamicObject(ExecutionState& state, Object* result, const EncodedValueTightVector& excludedKeys)
{
    ASSERT(m_object->requiresDynamicEnumeration());
    Object::OwnPropertyKeyVector keys = m_object->ownPropertyKeys(state);
    for (size_t i = 0; i < keys.size(); i++) {
        const Value& key = keys[i];
        if (isExcludedKey(excludedKeys, key)) {
            continue;
        }

        ObjectPropertyName name(state, key);
        ObjectGetResult desc = m_object->getOwnPropertyForEnumeration(state, name);
        if (desc.hasValue() && desc.isEnumerable()) {
            Value value = m_object->get(state, name).value(state, m_object);
            result->defineOwnPropertyThrowsException(state, name, ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
        }
    }
}

void EnumerateObjectWithDestruction::fillRestElement(ExecutionState& state, Object* result)
{
    // m_keys holds the keys excluded by the pattern; the own keys are read only now
    EncodedValueTightVector excludedKeys(std::move(m_keys));
    if (UNLIKELY(m_object->requiresDynamicEnumeration())) {
        fillRestElementFromDynamicObject(state, result, excludedKeys);
        return;
    }

    executeEnumeration(state, m_keys);
    m_index = 0;

    Value key, value;
    while (m_index < m_keys.size()) {
        if (UNLIKELY(checkIfModified(state))) {
            update(state);
        } else {
            key = m_keys[m_index++];
            if (!isExcludedKey(excludedKeys, key)) {
                value = m_object->getIndexedProperty(state, key).value(state, m_object);
                // CreateDataProperty: never reach a setter such as Object.prototype.__proto__
                result->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, key), ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
            }
        }
    }
}

Optional<EnumerateObject*> EnumerateObjectWithDestruction::executeEnumeration(ExecutionState& state, EncodedValueTightVector& keys)
{
    ASSERT(!!m_object);

    if (UNLIKELY(m_object->requiresDynamicEnumeration())) {
        // Snapshot keys from the ownKeys trap or enumerator; enumerability is checked
        // right before each key is read (see checkIfModified), so m_hiddenClass stays null
        Object::OwnPropertyKeyVector ownKeys = m_object->ownPropertyKeys(state);
        keys.resizeWithUninitializedValues(ownKeys.size());
        for (size_t i = 0; i < ownKeys.size(); i++) {
            keys[i] = ownKeys[i];
        }
        return NullOption;
    }

    if (m_object->isArrayObject()) {
        m_arrayLength = m_object->asArrayObject()->arrayLength(state);
    }

    m_hiddenClass = m_object->structure();

    // Ordinary Object::enumeration already yields canonical index order,
    // followed by strings and symbols. Keep the sorting fallback only for
    // exotic enumerators that synthesize their own keys.
    if (!m_object->hasOwnEnumeration()) {
        m_object->enumeration(state, [](ExecutionState& state, Object*, const ObjectPropertyName& name, const ObjectStructurePropertyDescriptor& desc, void* data) -> bool {
            if (desc.isEnumerable()) {
                static_cast<EncodedValueTightVector*>(data)->pushBack(name.toPropertyKeyValue(state));
            }
            return true; }, &keys, false);
        return NullOption;
    }

    struct Properties {
        std::multiset<uint32_t> indexes;
        VectorWithInlineStorage<32, EncodedValue, GCUtil::gc_malloc_allocator<EncodedValue>> strings;
        VectorWithInlineStorage<4, Value, GCUtil::gc_malloc_allocator<Value>> symbols;
    } properties;

    m_object->enumeration(state, [](ExecutionState& state, Object* self, const ObjectPropertyName& name, const ObjectStructurePropertyDescriptor& desc, void* data) -> bool {
        auto properties = (Properties*)data;
        if (desc.isEnumerable()) {
            uint32_t index = name.tryToUseAsIndexProperty();
            if (index != Value::InvalidIndexPropertyValue) {
                properties->indexes.insert(index);
            } else {
                Value value = name.toPlainValue();
                if (value.isSymbol()) {
                    properties->symbols.push_back(value);
                } else {
                    properties->strings.push_back(value);
                }
            }
        }
        return true; }, &properties, false);

    keys.resizeWithUninitializedValues(properties.indexes.size() + properties.strings.size() + properties.symbols.size());

    size_t idx = 0;
    for (auto& v : properties.indexes) {
        keys[idx++] = Value(v).toString(state);
    }
    for (auto& v : properties.strings) {
        keys[idx++] = v;
    }
    for (auto& v : properties.symbols) {
        keys[idx++] = v;
    }
    return NullOption;
}

bool EnumerateObjectWithDestruction::checkIfModified(ExecutionState& state)
{
    if (UNLIKELY(isDynamicEnumeration())) {
        ASSERT(m_object->requiresDynamicEnumeration());
        // CopyDataProperties reads [[GetOwnProperty]] of each key right before its value,
        // and skips the key if it is missing or not enumerable
        while (m_index < m_keys.size()) {
            ObjectGetResult desc = m_object->getOwnPropertyForEnumeration(state, ObjectPropertyName(state, m_keys[m_index]));
            if (desc.hasValue() && desc.isEnumerable()) {
                break;
            }
            m_index++;
        }
        return false;
    }

    if (UNLIKELY(m_hiddenClass != m_object->structure())) {
        return true;
    }

    return EnumerateObjectWithSnapshot::checkIfModified(state);
}

struct ForInKeyHash {
    size_t operator()(String* key) const
    {
        return key->hashValue();
    }
};

struct ForInKeyEqual {
    bool operator()(String* a, String* b) const
    {
        return a == b || a->equals(b);
    }
};

using ForInVisitedKeys = HashSet<String*, ForInKeyHash, ForInKeyEqual, GCUtil::gc_malloc_allocator<String*>>;

class EnumerateObjectWithProxyIteration final : public EnumerateObject {
public:
    explicit EnumerateObjectWithProxyIteration(Object* object)
        : EnumerateObject(object)
        , m_nextKey(0)
        , m_depth(0)
    {
    }

    EnumerateObjectWithProxyIteration(Object* object, const EncodedValueTightVector& visitedKeys, size_t visitedCount)
        : EnumerateObjectWithProxyIteration(object)
    {
        for (size_t i = 0; i < visitedCount; ++i) {
            m_visited.insert(Value(visitedKeys[i]).asString());
        }
    }

    EnumerateObject* prepareNextKey(ExecutionState& state) override;

private:
    Object::OwnPropertyKeyVector m_ownKeys;
    ForInVisitedKeys m_visited;
#if defined(ESCARGOT_V8_COMPAT)
    Optional<Object*> m_firstInterceptor;
#endif
    size_t m_nextKey;
    size_t m_depth;
};

EnumerateObject* EnumerateObjectWithProxyIteration::prepareNextKey(ExecutionState& state)
{
    if (m_index < m_keys.size()) {
        return this;
    }

    if (!m_depth) {
        m_ownKeys = m_object->forInKeys(state);
        m_depth = 1;
    }

    // Read each descriptor just before visiting its key so deletions and traps
    // occurring between iterations are visible.
    while (m_object) {
#if defined(ESCARGOT_V8_COMPAT)
        if (!m_firstInterceptor && m_object->hasPropertyInterceptors())
            m_firstInterceptor = m_object;
#endif
        while (m_nextKey < m_ownKeys.size()) {
            Value key = m_ownKeys[m_nextKey++];
            if (!key.isString() || m_visited.count(key.asString())) {
                continue;
            }
            ObjectPropertyName name(state, key);
            auto desc = m_object->getOwnPropertyForEnumeration(state, name, Object::EnumerationLookup::ForIn);
            if (!desc.hasValue()) {
                m_ownKeys[m_nextKey - 1] = Value();
                continue;
            }
            if (desc.isEnumerable()) {
#if defined(ESCARGOT_V8_COMPAT)
                // V8 rechecks each candidate from the first interceptor,
                // including keys found on later prototypes.
                if (m_firstInterceptor && m_firstInterceptor.value() != m_object && !m_firstInterceptor->hasProperty(state, name))
                    continue;
#endif
                if (m_keys.empty()) {
                    m_keys.resizeWithUninitializedValues(1);
                }
                m_keys[0] = key;
                m_index = 0;
                return this;
            }
        }
        Value prototype = m_object->getPrototype(state);
        m_object = prototype.isObject() ? prototype.asObject() : nullptr;
        if (m_object) {
            if (UNLIKELY(++m_depth > 1024 * 128)) {
                ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "Maximum call stack size exceeded");
            }
            // Shadow prototype keys only after finishing this holder. Its
            // index and named interceptors can both yield the same spelling.
            for (auto& key : m_ownKeys) {
                if (key.isString())
                    m_visited.insert(key.asString());
            }
            m_ownKeys = m_object->forInKeys(state);
            m_nextKey = 0;
        }
    }
    return nullptr;
}

EnumerateObject* EnumerateObjectWithIteration::create(ExecutionState& state, Object* object)
{
    if (UNLIKELY(object->requiresDynamicEnumeration())) {
        return new EnumerateObjectWithProxyIteration(object);
    }

    auto* enumerator = new EnumerateObjectWithIteration(object);
    if (auto replacement = enumerator->executeEnumeration(state, enumerator->m_keys)) {
        delete enumerator;
        return replacement.value();
    }
    return enumerator;
}

Optional<EnumerateObject*> EnumerateObjectWithIteration::executeEnumeration(ExecutionState& state, EncodedValueTightVector& keys)
{
    ASSERT(!!m_object);
    m_hiddenClassChain.clear();

    if (UNLIKELY(m_object->isArrayObject())) {
        m_arrayLength = m_object->asArrayObject()->arrayLength(state);
    } else if (UNLIKELY(m_object->isTypedArrayObject() && m_object->asTypedArrayObject()->buffer()->isDetachedBuffer())) {
        return NullOption;
    }

    bool shouldSearchProto = false;
    m_hiddenClassChain.push_back(m_object->structure());

    Object* proto = m_object->getPrototypeObject(state);
    while (proto) {
        if (UNLIKELY(proto->requiresDynamicEnumeration())) {
            return new EnumerateObjectWithProxyIteration(m_object, m_keys, m_index);
        }
        if (!shouldSearchProto) {
            if (proto->hasOwnEnumeration()) {
                proto->enumeration(state, [](ExecutionState& state, Object* self, const ObjectPropertyName& name, const ObjectStructurePropertyDescriptor& desc, void* data) -> bool {
                    if (desc.isEnumerable()) {
                        bool* shouldSearchProto = (bool*)data;
                        *shouldSearchProto = true;
                        return false;
                    }
                    return true; }, &shouldSearchProto);

            } else {
                shouldSearchProto |= proto->structure()->hasEnumerableProperty();
            }
        }
        m_hiddenClassChain.push_back(proto->structure());
        proto = proto->getPrototypeObject(state);

        // v8 throw exception when there is too many things on prototype chain
        if (UNLIKELY(m_hiddenClassChain.size() > 1024 * 128)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "Maximum call stack size exceeded");
        }
    }


    if (shouldSearchProto) {
        // TODO sorting properties
        struct EData {
            ForInVisitedKeys visitedKeys;
            VectorWithInlineStorage<32, EncodedValue, GCUtil::gc_malloc_allocator<EncodedValue>> keys;
        } eData;

        Object* target = m_object;
        while (target) {
            target->enumeration(state, [](ExecutionState& state, Object*, const ObjectPropertyName& name, const ObjectStructurePropertyDescriptor& desc, void* data) -> bool {
                EData* eData = (EData*)data;
                Value key = name.toPropertyKeyValue(state);
                // Non-enumerable keys also shadow keys farther down the prototype chain.
                if (eData->visitedKeys.insert(key.asString()).second && desc.isEnumerable()) {
                    eData->keys.pushBack(key);
                }
                return true; }, &eData);
            target = target->getPrototypeObject(state);
        }

        keys.resizeWithUninitializedValues(eData.keys.size());
        for (size_t i = 0; i < eData.keys.size(); i++) {
            keys[i] = eData.keys[i];
        }

    } else {
        if (m_object->hasOwnEnumeration()) {
            struct Properties {
                std::multiset<uint32_t> indexes;
                VectorWithInlineStorage<32, EncodedValue, GCUtil::gc_malloc_allocator<EncodedValue>> strings;
            } properties;

            m_object->enumeration(state, [](ExecutionState& state, Object* self, const ObjectPropertyName& name, const ObjectStructurePropertyDescriptor& desc, void* data) -> bool {
                auto properties = (Properties*)data;
                if (desc.isEnumerable()) {
                    uint32_t index = name.tryToUseAsIndexProperty();
                    if (index != Value::InvalidIndexPropertyValue) {
                        properties->indexes.insert(index);
                    } else {
                        properties->strings.push_back(name.toPlainValue());
                    }
                }
                return true; }, &properties);

            keys.resizeWithUninitializedValues(properties.indexes.size() + properties.strings.size());
            size_t idx = 0;
            for (auto& v : properties.indexes) {
                keys[idx++] = Value(v).toString(state);
            }
            for (auto& v : properties.strings) {
                keys[idx++] = v;
            }
        } else {
            m_object->enumeration(state, [](ExecutionState& state, Object* self, const ObjectPropertyName& name, const ObjectStructurePropertyDescriptor& desc, void* data) -> bool {
                EncodedValueTightVector* keys = reinterpret_cast<EncodedValueTightVector*>(data);
                if (desc.isEnumerable()) {
                    keys->pushBack(name.toPropertyKeyValue(state));
                }
                return true; }, &keys);
        }
    }
    return NullOption;
}

bool EnumerateObjectWithIteration::checkIfModified(ExecutionState& state)
{
    Object* object = m_object;
    for (auto* structure : m_hiddenClassChain) {
        if (UNLIKELY(!object || structure != object->structure())) {
            return true;
        }
        object = object->getPrototypeObject(state);
    }

    return object || EnumerateObjectWithSnapshot::checkIfModified(state);
}
} // namespace Escargot
