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

#ifndef __EscargotObjectStructure__
#define __EscargotObjectStructure__

#include "runtime/String.h"
#include "runtime/AtomicString.h"
#include "runtime/ExecutionState.h"
#include "runtime/ObjectStructurePropertyName.h"
#include "runtime/ObjectStructurePropertyDescriptor.h"
#include "runtime/CompressibleHeapPointer.h"

namespace Escargot {

class ObjectStructure;

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
using ObjectStructurePropertyNameResult = ObjectStructurePropertyName;
#else
using ObjectStructurePropertyNameResult = const ObjectStructurePropertyName&;
#endif

using ObjectStructureFindResult = std::pair<size_t, Optional<const ObjectStructurePropertyDescriptor*>>;

class CompressibleObjectStructurePropertyName {
public:
    CompressibleObjectStructurePropertyName(const ObjectStructurePropertyName& name)
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        ASSERT(name.rawValue() - ThreadLocal::cageBase() <= UINT32_MAX);
#endif
        m_data = name.rawValue();
    }
    ObjectStructurePropertyName get() const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return ObjectStructurePropertyName(ThreadLocal::cageBase() + m_data);
#else
        return ObjectStructurePropertyName(m_data);
#endif
    }
    ALWAYS_INLINE ObjectStructurePropertyName getWithBase(uintptr_t base) const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        ASSERT(!(base & UINT32_MAX));
        return ObjectStructurePropertyName(base + m_data);
#else
        return ObjectStructurePropertyName(m_data);
#endif
    }
    operator ObjectStructurePropertyName() const { return get(); }
    bool hasAtomicString() const { return m_data & OBJECT_PROPERTY_NAME_ATOMIC_STRING_VIAS; }
    bool hasNonAtomicString() const { return get().hasNonAtomicString(); }
    bool isSymbol() const { return get().isSymbol(); }
    bool isPlainString() const { return get().isPlainString(); }
    bool isIndexString() const { return get().isIndexString(); }
    String* plainString() const { return get().plainString(); }
    Symbol* symbol() const { return get().symbol(); }
    AtomicString asAtomicString() const { return get().asAtomicString(); }
    Value toValue() const { return get().toValue(); }
    uint32_t tryToUseAsIndexProperty() const { return get().tryToUseAsIndexProperty(); }
    size_t rawValue() const { return get().rawValue(); }

    size_t hashValue() const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        if (LIKELY(m_data & OBJECT_PROPERTY_NAME_ATOMIC_STRING_VIAS)) {
            return m_data - OBJECT_PROPERTY_NAME_ATOMIC_STRING_VIAS;
        }
#endif
        return get().hashValue();
    }
    bool operator==(const CompressibleObjectStructurePropertyName& other) const
    {
        if (m_data == other.m_data) {
            return true;
        }
        if (LIKELY((m_data & OBJECT_PROPERTY_NAME_ATOMIC_STRING_VIAS) && (other.m_data & OBJECT_PROPERTY_NAME_ATOMIC_STRING_VIAS))) {
            return false;
        }
        return get() == other.get();
    }
    bool operator==(const AtomicString& other) const { return get() == other; }
    bool operator==(const ObjectStructurePropertyName& other) const
    {
        if (LIKELY((m_data & OBJECT_PROPERTY_NAME_ATOMIC_STRING_VIAS) && other.hasAtomicString())) {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            // Canonical atomic strings share the cage, so their offsets identify them.
            return m_data == static_cast<uint32_t>(other.rawValue());
#else
            return m_data == other.rawValue();
#endif
        }
        if (UNLIKELY(other.isSymbol())) {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            return m_data == static_cast<uint32_t>(other.rawValue());
#else
            return m_data == other.rawValue();
#endif
        }
        return get() == other;
    }

private:
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    uint32_t m_data;
#else
    size_t m_data;
#endif
};

class CompressibleObjectStructurePropertyDescriptor {
public:
    CompressibleObjectStructurePropertyDescriptor(const ObjectStructurePropertyDescriptor& descriptor)
    {
        size_t data = descriptor.rawValue();
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        ASSERT((data & 1) || data - ThreadLocal::cageBase() <= UINT32_MAX);
#endif
        m_data = data;
    }
    ObjectStructurePropertyDescriptor get() const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return ObjectStructurePropertyDescriptor((m_data & 1) ? m_data : ThreadLocal::cageBase() + m_data);
#else
        return ObjectStructurePropertyDescriptor(m_data);
#endif
    }
    operator ObjectStructurePropertyDescriptor() const { return get(); }
    size_t rawValue() const { return get().rawValue(); }
    size_t hashValue() const { return m_data; }
    bool operator==(const CompressibleObjectStructurePropertyDescriptor& other) const { return m_data == other.m_data; }
    bool operator==(const ObjectStructurePropertyDescriptor& other) const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return m_data == static_cast<uint32_t>(other.rawValue());
#else
        return m_data == other.rawValue();
#endif
    }

private:
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    uint32_t m_data;
#else
    size_t m_data;
#endif
};

struct ObjectStructureItem : public gc {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    void* operator new(size_t size) { return allocateObjectStructureItemBuffer(size); }
    void* operator new(size_t, void* pointer) { return pointer; }
#endif
    ObjectStructureItem(const ObjectStructurePropertyName& as, const ObjectStructurePropertyDescriptor& desc)
        : m_propertyName(as)
        , m_descriptor(desc)
    {
    }

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    CompressibleObjectStructurePropertyName m_propertyName;
#else
    ObjectStructurePropertyName m_propertyName;
#endif
    ObjectStructurePropertyDescriptor m_descriptor;
};

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
// Names use bit 0 as an atomic-string pointer tag; descriptors use it as
// an inline-attributes tag. The two slots require different marking rules.
template <>
inline ObjectStructureItem* CompressiblePointerAllocator<ObjectStructureItem>::allocate(size_t count, const void*)
{
    return static_cast<ObjectStructureItem*>(allocateObjectStructureItemBuffer(sizeof(ObjectStructureItem) * count));
}
#endif

struct ObjectStructureTransitionVectorItem : public gc {
    CompressibleObjectStructurePropertyName m_propertyName;
    CompressibleObjectStructurePropertyDescriptor m_descriptor;
    CompressiblePointer<ObjectStructure> m_structure;

    ObjectStructureTransitionVectorItem(const ObjectStructurePropertyName& as, const ObjectStructurePropertyDescriptor& desc, ObjectStructure* structure)
        : m_propertyName(as)
        , m_descriptor(desc)
        , m_structure(structure)
    {
    }
};

struct ObjectStructureTransitionMapItem : public gc {
    static constexpr bool should_never_store_hash = true;
    CompressibleObjectStructurePropertyName m_propertyName;
    CompressibleObjectStructurePropertyDescriptor m_descriptor;

    ObjectStructureTransitionMapItem(const ObjectStructurePropertyName& as, const ObjectStructurePropertyDescriptor& desc)
        : m_propertyName(as)
        , m_descriptor(desc)
    {
    }

    ObjectStructureTransitionMapItem(const CompressibleObjectStructurePropertyName& as, const CompressibleObjectStructurePropertyDescriptor& desc)
        : m_propertyName(as)
        , m_descriptor(desc)
    {
    }
};

typedef HashMap<ObjectStructureTransitionMapItem, CompressiblePointer<ObjectStructure>, std::hash<ObjectStructureTransitionMapItem>,
                std::equal_to<ObjectStructureTransitionMapItem>, CompressiblePointerAllocator<std::pair<ObjectStructureTransitionMapItem const, CompressiblePointer<ObjectStructure>>>>
    ObjectStructureTransitionTableMap;

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
static_assert(sizeof(ObjectStructureTransitionVectorItem) == 12, "Transition entries must use four-byte slots");
#endif

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
static_assert(sizeof(ObjectStructureItem) == 8, "Property entries must use two four-byte slots");
static_assert(sizeof(ObjectStructurePropertyDescriptor) == 4, "Property descriptors must use four-byte slots");
#endif

typedef TightVector<ObjectStructureItem, CompressiblePointerAllocator<ObjectStructureItem>> ObjectStructureItemTightVector;

class PropertyNameMapWithCache;

// Each structure sees an immutable prefix. Only a view of the complete
// storage can append; branching from a shorter prefix creates new storage.
class ObjectStructureTransitionPropertyVector {
public:
    ObjectStructureTransitionPropertyVector() = default;
    ObjectStructureTransitionPropertyVector(ObjectStructureItemTightVector&& properties);
    ObjectStructureTransitionPropertyVector(const ObjectStructureTransitionPropertyVector& properties, const ObjectStructureItem& newItem);

    size_t size() const { return m_size; }
    bool empty() const { return !m_size; }
    Optional<const ObjectStructureItem*> data() const { return m_storage ? m_storage->m_buffer.get().unwrap() : nullptr; }
    Optional<const ObjectStructureItem*> dataWithBase(uintptr_t base) const
    {
        auto storage = m_storage.getWithBase(base);
        return storage ? storage->m_buffer.getWithBase(base).unwrap() : nullptr;
    }
    const ObjectStructureItem& atWithBase(size_t index, uintptr_t base) const
    {
        ASSERT(index < m_size);
        auto buffer = dataWithBase(base);
        ASSERT(buffer);
        return buffer.value()[index];
    }
    const ObjectStructureItem& operator[](size_t index) const
    {
        ASSERT(index < m_size);
        return data().value()[index];
    }
    size_t find(const ObjectStructurePropertyName& name) const;
    size_t findWithBase(const ObjectStructurePropertyName& name, uintptr_t base) const;

private:
    // Keep old allocations alive when a callback grows the shared storage
    // while an enumeration or descriptor reference still uses its old buffer.
    struct RetiredBuffer : public gc {
        RetiredBuffer(ObjectStructureItem* buffer, Optional<RetiredBuffer*> previous)
            : m_buffer(buffer)
            , m_previous(previous)
        {
        }
        void* operator new(size_t size);
        CompressibleHeapPointer<ObjectStructureItem> m_buffer;
        CompressibleHeapPointer<RetiredBuffer> m_previous;
    };

    struct Storage : public gc {
        void* operator new(size_t size);
        CompressibleHeapPointer<ObjectStructureItem> m_buffer;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        uint32_t m_size{ 0 };
        uint32_t m_capacity{ 0 };
#else
        size_t m_size{ 0 };
        size_t m_capacity{ 0 };
#endif
        CompressibleHeapPointer<RetiredBuffer> m_retiredBuffers;
        CompressibleHeapPointer<PropertyNameMapWithCache> m_map;
    };

    CompressiblePointer<Storage> m_storage;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    uint32_t m_size{ 0 };
#else
    size_t m_size{ 0 };
#endif
};

// Structure GC descriptors trace the first pointer slot, now the shared storage
// pointer instead of the TightVector buffer pointer.
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
static_assert(sizeof(ObjectStructureTransitionPropertyVector) == 8, "Transition property views must use four-byte slots");
#else
COMPILE_ASSERT(sizeof(ObjectStructureTransitionPropertyVector) == sizeof(ObjectStructureItemTightVector), "");
#endif

class ObjectStructureItemVector : public Vector<ObjectStructureItem, CompressiblePointerAllocator<ObjectStructureItem>> {
    typedef Vector<ObjectStructureItem, CompressiblePointerAllocator<ObjectStructureItem>> ObjectStructureItemVectorType;

public:
    ObjectStructureItemVector()
    {
    }

    ObjectStructureItemVector(const ObjectStructureItemTightVector& other)
    {
        assign(other.data(), other.data() + other.size());
    }

    ObjectStructureItemVector(const ObjectStructureTransitionPropertyVector& other)
    {
        if (!other.empty()) {
            assign(other.data().value(), other.data().value() + other.size());
        }
    }

    ObjectStructureItemVector(const ObjectStructureTransitionPropertyVector& other, const ObjectStructureItem& newItem)
    {
        resizeFitWithUninitializedValues(other.size() + 1);
        if (!other.empty()) {
            memcpy(data(), other.data().value(), other.size() * sizeof(ObjectStructureItem));
        }
        back() = newItem;
    }

    ObjectStructureItemVector(const ObjectStructureItemVector& other)
        : ObjectStructureItemVectorType(other)
    {
    }

    ObjectStructureItemVector(const ObjectStructureItemVector& other, const ObjectStructureItem& newItem)
        : ObjectStructureItemVectorType(other, newItem)
    {
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
};

class ObjectStructureIndexPropertyVector : public Vector<uint32_t, GCUtil::gc_malloc_atomic_allocator<uint32_t>> {
    using Base = Vector<uint32_t, GCUtil::gc_malloc_atomic_allocator<uint32_t>>;

public:
    ObjectStructureIndexPropertyVector() = default;
    ObjectStructureIndexPropertyVector(const ObjectStructureIndexPropertyVector& other)
        : Base(other)
    {
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
};

class ObjectStructureIndexDescriptorVector : public Vector<ObjectStructurePropertyDescriptor, CompressiblePointerAllocator<ObjectStructurePropertyDescriptor>> {
    using Base = Vector<ObjectStructurePropertyDescriptor, CompressiblePointerAllocator<ObjectStructurePropertyDescriptor>>;

public:
    ObjectStructureIndexDescriptorVector() = default;
    ObjectStructureIndexDescriptorVector(const ObjectStructureIndexDescriptorVector& other)
        : Base(other)
    {
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
};

#if defined(ESCARGOT_SMALL_CONFIG)
#ifndef ESCARGOT_OBJECT_STRUCTURE_ACCESS_CACHE_BUILD_MIN_SIZE
#define ESCARGOT_OBJECT_STRUCTURE_ACCESS_CACHE_BUILD_MIN_SIZE 2048
#endif
#ifndef ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MODE_MAX_SIZE
#define ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MODE_MAX_SIZE 128
#endif
#ifndef ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MAP_MIN_SIZE
#define ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MAP_MIN_SIZE 32
#endif
#else
#ifndef ESCARGOT_OBJECT_STRUCTURE_ACCESS_CACHE_BUILD_MIN_SIZE
#define ESCARGOT_OBJECT_STRUCTURE_ACCESS_CACHE_BUILD_MIN_SIZE 64
#endif
#ifndef ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MODE_MAX_SIZE
#define ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MODE_MAX_SIZE 128
#endif
#ifndef ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MAP_MIN_SIZE
#define ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MAP_MIN_SIZE 32
#endif
#endif

COMPILE_ASSERT(ESCARGOT_OBJECT_STRUCTURE_ACCESS_CACHE_BUILD_MIN_SIZE < 65536, "");

#ifndef ESCARGOT_OBJECT_STRUCTURE_TRANSITION_ACCESS_CACHE_MIN_SIZE
#define ESCARGOT_OBJECT_STRUCTURE_TRANSITION_ACCESS_CACHE_MIN_SIZE 48
#endif

class ObjectStructure : public gc {
public:
    virtual ~ObjectStructure() {}

    static bool isTransitionModeAvailable(size_t propertyCount)
    {
        return propertyCount <= ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MODE_MAX_SIZE;
    }
    static ObjectStructure* create(Context* ctx, ObjectStructureItemTightVector&& properties, bool preferTransition = false);

    ObjectStructureFindResult findProperty(ExecutionState& state, String* propertyName)
    {
        if (UNLIKELY(m_hasIndexPropertyName)) {
            uint32_t index = propertyName->tryToUseAsIndexProperty();
            if (index != Value::InvalidIndexPropertyValue) {
                return findIndexProperty(index);
            }
        }
        ObjectStructurePropertyName name(state, propertyName);
        return findNonIndexProperty(name);
    }

    ObjectStructure* addProperty(ExecutionState& state, String* propertyName, const ObjectStructurePropertyDescriptor& desc)
    {
        uint32_t index = propertyName->tryToUseAsIndexProperty();
        if (index != Value::InvalidIndexPropertyValue) {
            return addIndexProperty(index, desc);
        }
        ObjectStructurePropertyName name(state, propertyName);
        return addNonIndexProperty(name, desc);
    }

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& s) = 0;
    virtual ObjectStructureFindResult findNonIndexProperty(const ObjectStructurePropertyName& s)
    {
        return findProperty(s);
    }
    virtual ObjectStructureFindResult findIndexProperty(uint32_t index) = 0;
    virtual const ObjectStructurePropertyDescriptor& propertyDescriptor(size_t valueIndex) const = 0;
    virtual bool isIndexProperty(size_t valueIndex) const = 0;
    virtual uint32_t indexPropertyName(size_t valueIndex) const = 0;
    // Value indexes span the string and symbol buffers; array indexes have a
    // separate accessor. Each data accessor returns only its own key domain.
    virtual ObjectStructurePropertyNameResult nonIndexPropertyName(size_t valueIndex) const = 0;
    virtual Optional<const ObjectStructureItem*> stringPropertiesData() const
    {
        return nullptr;
    }
    virtual Optional<const ObjectStructureItem*> symbolPropertiesData() const
    {
        return nullptr;
    }
    virtual size_t propertyCount() const = 0;
    virtual size_t namedPropertyCount() const = 0;
    virtual size_t indexPropertyCount() const
    {
        return propertyCount() - namedPropertyCount();
    }
    virtual void fillIndexPropertyOrdinalsInOrder(uint32_t* ordinals) const
    {
        ASSERT(indexPropertyCount() < UINT32_MAX);
        for (size_t i = 0; i < indexPropertyCount(); i++) {
            ordinals[i] = static_cast<uint32_t>(i);
        }
    }

    ObjectStructurePropertyName propertyName(ExecutionState& state, size_t valueIndex) const
    {
        if (isIndexProperty(valueIndex)) {
            return ObjectStructurePropertyName(state, String::fromUint32(indexPropertyName(valueIndex), state));
        }
        return nonIndexPropertyName(valueIndex);
    }
    virtual ObjectStructure* addProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc) = 0;
    virtual ObjectStructure* addNonIndexProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc)
    {
        return addProperty(name, desc);
    }
    virtual ObjectStructure* addIndexProperty(uint32_t index, const ObjectStructurePropertyDescriptor& desc) = 0;
    virtual ObjectStructure* removeProperty(size_t pIndex) = 0;
    virtual ObjectStructure* replacePropertyDescriptor(size_t idx, const ObjectStructurePropertyDescriptor& newDesc) = 0;

    virtual bool hasPartitionedNonIndexProperties() const
    {
        return false;
    }

    virtual size_t stringPropertyCount() const
    {
        ASSERT(!hasSymbolPropertyName());
        return propertyCount();
    }

    virtual ObjectStructure* convertToNonTransitionStructure()
    {
        return this;
    }

    virtual bool inTransitionMode()
    {
        return false;
    }

    void markReferencedByInlineCache()
    {
        m_isReferencedByInlineCache = true;
    }

    bool hasIndexPropertyName() const
    {
        return m_hasIndexPropertyName;
    }

    bool hasSymbolPropertyName() const
    {
        return m_hasSymbolPropertyName;
    }

    bool hasEnumerableProperty() const
    {
        return m_hasEnumerableProperty;
    }

    bool isReferencedByInlineCache() const
    {
        return m_isReferencedByInlineCache;
    }

    bool hasSamePropertiesTo(const ObjectStructure* src) const
    {
        size_t myCount = propertyCount();
        size_t srcCount = src->propertyCount();
        if (myCount == srcCount) {
            for (size_t j = 0; j < myCount; j++) {
                bool myIndex = isIndexProperty(j);
                bool srcIndex = src->isIndexProperty(j);
                if (myIndex != srcIndex || propertyDescriptor(j) != src->propertyDescriptor(j)) {
                    return false;
                }
                if (myIndex ? indexPropertyName(j) != src->indexPropertyName(j)
                            : nonIndexPropertyName(j) != src->nonIndexPropertyName(j)) {
                    return false;
                }
            }
            return true;
        }
        return false;
    }

protected:
    template <typename Properties>
    static void assertPropertyDomain(const Properties& properties, bool isSymbol)
    {
#ifndef NDEBUG
        for (size_t i = 0; i < properties.size(); i++) {
            const auto& item = properties[i];
            ASSERT(item.m_propertyName.isSymbol() == isSymbol);
            ASSERT(item.m_propertyName.tryToUseAsIndexProperty() == Value::InvalidIndexPropertyValue);
        }
#endif
    }

    ObjectStructure(bool hasIndexPropertyName,
                    bool hasSymbolPropertyName, bool hasEnumerableProperty)
        : m_doesTransitionTableUseMap(false)
        , m_hasIndexPropertyName(hasIndexPropertyName)
        , m_hasSymbolPropertyName(hasSymbolPropertyName)
        , m_hasNonAtomicPropertyName(false)
        , m_hasEnumerableProperty(hasEnumerableProperty)
        , m_isReferencedByInlineCache(false)
        , m_transitionTableVectorBufferSize(0)
        , m_transitionTableVectorBufferCapacity(0)
    {
    }

    ObjectStructure(bool hasIndexPropertyName,
                    bool hasSymbolPropertyName, bool hasNonAtomicPropertyName, bool hasEnumerableProperty)
        : m_doesTransitionTableUseMap(false)
        , m_hasIndexPropertyName(hasIndexPropertyName)
        , m_hasSymbolPropertyName(hasSymbolPropertyName)
        , m_hasNonAtomicPropertyName(hasNonAtomicPropertyName)
        , m_hasEnumerableProperty(hasEnumerableProperty)
        , m_isReferencedByInlineCache(false)
        , m_transitionTableVectorBufferSize(0)
        , m_transitionTableVectorBufferCapacity(0)
    {
    }

    // every class should share flag members
    // this way can reduce size of ObjectStructureWithTransition
    bool m_doesTransitionTableUseMap : 1;
    bool m_hasIndexPropertyName : 1;
    bool m_hasSymbolPropertyName : 1;
    bool m_hasNonAtomicPropertyName : 1;
    bool m_hasEnumerableProperty : 1;
    bool m_isReferencedByInlineCache : 1;
    uint8_t m_transitionTableVectorBufferSize : 8;
    uint8_t m_transitionTableVectorBufferCapacity : 8;
};

struct ObjectStructureEqualTo {
    bool operator()(const ObjectStructure* x, const ObjectStructure* y) const
    {
        return x->hasSamePropertiesTo(y);
    }
};

struct ObjectStructureHash {
    size_t operator()(const ObjectStructure* x) const
    {
        size_t propertyCount = x->propertyCount();
        size_t result = propertyCount;
        size_t hashPropertyCount = std::min(propertyCount, static_cast<size_t>(6));
        for (size_t i = 0; i < hashPropertyCount; i++) {
            result += x->isIndexProperty(i) ? x->indexPropertyName(i) : x->nonIndexPropertyName(i).hashValue();
        }
        return result;
    }
};

class ObjectStructureWithoutTransition : public ObjectStructure {
public:
    ObjectStructureWithoutTransition(ObjectStructureItemVector* properties, bool hasIndexPropertyName,
                                     bool hasSymbolPropertyName, bool hasNonAtomicPropertyName, bool hasEnumerableProperty)
        : ObjectStructure(hasIndexPropertyName,
                          hasSymbolPropertyName, hasNonAtomicPropertyName, hasEnumerableProperty)
        , m_properties(properties)
    {
        ASSERT(!hasSymbolPropertyName);
        assertPropertyDomain(*m_properties.value(), false);
        size_t propertyCount = m_properties->size();
        ASSERT(propertyCount < 65535);
        if (LIKELY(propertyCount)) {
            m_lastFoundPropertyName = m_properties->back().m_propertyName;
            setLastFoundPropertyIndex(propertyCount - 1);
        }
    }

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& s) override;
    virtual ObjectStructureFindResult findIndexProperty(uint32_t index) override;
    virtual const ObjectStructurePropertyDescriptor& propertyDescriptor(size_t valueIndex) const override;
    virtual bool isIndexProperty(size_t valueIndex) const override;
    virtual uint32_t indexPropertyName(size_t valueIndex) const override;
    virtual ObjectStructurePropertyNameResult nonIndexPropertyName(size_t valueIndex) const override;
    virtual Optional<const ObjectStructureItem*> stringPropertiesData() const override;
    virtual size_t propertyCount() const override;
    virtual size_t namedPropertyCount() const override;
    virtual ObjectStructure* addProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* addIndexProperty(uint32_t index, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* removeProperty(size_t pIndex) override;
    virtual ObjectStructure* replacePropertyDescriptor(size_t idx, const ObjectStructurePropertyDescriptor& newDesc) override;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    void setLastFoundPropertyIndex(uint16_t s)
    {
        uint8_t* p = reinterpret_cast<uint8_t*>(&s);
        m_transitionTableVectorBufferSize = *p;
        p++;
        m_transitionTableVectorBufferCapacity = *p;
    }

    uint16_t lastFoundPropertyIndex()
    {
        uint16_t s;
        uint8_t* p = reinterpret_cast<uint8_t*>(&s);
        *p = m_transitionTableVectorBufferSize;
        p++;
        *p = m_transitionTableVectorBufferCapacity;
        return s;
    }

private:
    Optional<ObjectStructureItemVector*> m_properties;
    ObjectStructurePropertyName m_lastFoundPropertyName;
};

class ObjectStructureWithTransition : public ObjectStructure {
public:
    static ObjectStructureWithTransition* create(ObjectStructureItemTightVector&& strings, ObjectStructureItemTightVector&& symbols,
                                                 bool hasNonAtomicPropertyName, bool hasEnumerableProperty);
    static ObjectStructureWithTransition* create(ObjectStructureTransitionPropertyVector&& strings, ObjectStructureTransitionPropertyVector&& symbols,
                                                 bool hasNonAtomicPropertyName, bool hasEnumerableProperty);

    ObjectStructureWithTransition(ObjectStructureTransitionPropertyVector&& properties, bool hasIndexPropertyName, bool hasSymbolPropertyName, bool hasNonAtomicPropertyName, bool hasEnumerableProperty)
        : ObjectStructure(hasIndexPropertyName,
                          hasSymbolPropertyName, hasNonAtomicPropertyName, hasEnumerableProperty)
        , m_properties(std::move(properties))
        , m_transitionTableStorage(nullptr)
    {
        ASSERT(!hasIndexPropertyName);
        assertPropertyDomain(m_properties, false);
    }

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& s) override;
    virtual ObjectStructureFindResult findIndexProperty(uint32_t index) override;
    virtual const ObjectStructurePropertyDescriptor& propertyDescriptor(size_t valueIndex) const override;
    virtual bool isIndexProperty(size_t valueIndex) const override;
    virtual uint32_t indexPropertyName(size_t valueIndex) const override;
    virtual ObjectStructurePropertyNameResult nonIndexPropertyName(size_t valueIndex) const override;
    virtual Optional<const ObjectStructureItem*> stringPropertiesData() const override;
    virtual size_t propertyCount() const override;
    virtual size_t namedPropertyCount() const override;
    Optional<ObjectStructure*> findTransition(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc);
    virtual ObjectStructure* addProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* addIndexProperty(uint32_t index, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* removeProperty(size_t pIndex) override;
    virtual ObjectStructure* replacePropertyDescriptor(size_t idx, const ObjectStructurePropertyDescriptor& newDesc) override;
    virtual ObjectStructure* convertToNonTransitionStructure() override;

    virtual bool inTransitionMode() override
    {
        return true;
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

private:
    size_t computeVectorAllocateSize(size_t newSize)
    {
        if (newSize == 0) {
            return 1;
        }
        size_t base = FAST_LOG2_UINT(newSize);
        return size_t(1) << (base + 1);
    }

protected:
    uintptr_t propertyStorageBase() const
    {
        return reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX);
    }

    virtual Optional<const ObjectStructureTransitionPropertyVector*> symbolProperties() const
    {
        return nullptr;
    }

    ObjectStructureTransitionPropertyVector m_properties;
    CompressibleHeapPointer<void> m_transitionTableStorage;

    Optional<ObjectStructureTransitionVectorItem*> transitionTableVectorBuffer() const
    {
        ASSERT(!m_doesTransitionTableUseMap);
        return static_cast<ObjectStructureTransitionVectorItem*>(m_transitionTableStorage.get().unwrap());
    }

    ObjectStructureTransitionTableMap* transitionTableMap() const
    {
        ASSERT(m_doesTransitionTableUseMap && m_transitionTableStorage);
        return static_cast<ObjectStructureTransitionTableMap*>(m_transitionTableStorage.value());
    }
};

// Keep symbol keys in their own buffer while sharing the transition machinery.
class ObjectStructureWithTransitionAndSymbols : public ObjectStructureWithTransition {
public:
    ObjectStructureWithTransitionAndSymbols(ObjectStructureTransitionPropertyVector&& strings, ObjectStructureTransitionPropertyVector&& symbols,
                                            bool hasNonAtomicPropertyName, bool hasEnumerableProperty)
        : ObjectStructureWithTransition(std::move(strings), false, !symbols.empty(), hasNonAtomicPropertyName, hasEnumerableProperty)
        , m_symbolProperties(std::move(symbols))
    {
        assertPropertyDomain(m_symbolProperties, true);
    }

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& s) override;
    virtual const ObjectStructurePropertyDescriptor& propertyDescriptor(size_t valueIndex) const override;
    virtual ObjectStructurePropertyNameResult nonIndexPropertyName(size_t valueIndex) const override;
    virtual Optional<const ObjectStructureItem*> symbolPropertiesData() const override
    {
        return m_symbolProperties.data();
    }
    virtual size_t propertyCount() const override
    {
        return m_properties.size() + m_symbolProperties.size();
    }
    virtual bool hasPartitionedNonIndexProperties() const override
    {
        return hasSymbolPropertyName();
    }
    virtual size_t stringPropertyCount() const override
    {
        return m_properties.size();
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

protected:
    virtual Optional<const ObjectStructureTransitionPropertyVector*> symbolProperties() const override
    {
        return &m_symbolProperties;
    }

    ObjectStructureTransitionPropertyVector m_symbolProperties;
};

COMPILE_ASSERT(ESCARGOT_OBJECT_STRUCTURE_TRANSITION_MAP_MIN_SIZE <= 32, "");
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
static_assert(sizeof(ObjectStructureWithTransition) == 24, "Transition structures must keep compact views and pointers");
#else
COMPILE_ASSERT(sizeof(ObjectStructureWithTransition) == sizeof(size_t) * 5, "");
#endif

// An index into the insertion-ordered properties, not a second copy of the
// keys. The bucket storage contains only integers and is not scanned by GC.
class PropertyNameMapWithCache : public gc {
public:
    explicit PropertyNameMapWithCache(const ObjectStructureItemVector& properties);
    explicit PropertyNameMapWithCache(const ObjectStructureItemTightVector& properties);
    explicit PropertyNameMapWithCache(const ObjectStructureTransitionPropertyVector& properties);
    PropertyNameMapWithCache(const ObjectStructureTransitionPropertyVector& properties, uintptr_t base);

    ~PropertyNameMapWithCache()
    {
        GC_FREE(m_entries.unwrap());
    }

    size_t size() const
    {
        return m_size;
    }

    void insert(const ObjectStructureItemVector& properties);
    void insert(const ObjectStructureTransitionPropertyVector& properties);
    size_t find(const ObjectStructurePropertyName& name, const ObjectStructureItemVector& properties);
    size_t find(const ObjectStructurePropertyName& name, const ObjectStructureItemTightVector& properties);
    size_t find(const ObjectStructurePropertyName& name, const ObjectStructureTransitionPropertyVector& properties);
    size_t find(const ObjectStructurePropertyName& name, const ObjectStructureTransitionPropertyVector& properties, uintptr_t base);

private:
    static uint8_t entryWidth(size_t count);
    size_t hash(const ObjectStructurePropertyName& name) const;
    template <typename Properties>
    void rebuild(const Properties& properties);
    template <typename Properties>
    void insertInProperties(const Properties& properties);
    template <typename Properties>
    size_t findInProperties(const ObjectStructurePropertyName& name, const Properties& properties);
    template <typename Entry>
    void insertEntry(const ObjectStructurePropertyName& name, size_t index);
    template <typename Entry, typename Properties>
    size_t findEntry(const ObjectStructurePropertyName& name, const Properties& properties) const;

    Optional<void*> m_entries;
    size_t m_capacity{ 0 };
    size_t m_denseCapacity{ 0 };
    size_t m_occupied{ 0 };
    size_t m_size{ 0 };
    ObjectStructurePropertyName m_lastName;
    size_t m_lastIndex{ SIZE_MAX };
    uint8_t m_entryWidth{ 1 };
    bool m_hasNonAtomicNames{ false };
};

// Small structures retain their compact layout. Large key domains lazily
// allocate bucket indexes into the existing, separately stored keys.
class ObjectStructureWithTransitionWithMap : public ObjectStructureWithTransitionAndSymbols {
public:
    ObjectStructureWithTransitionWithMap(ObjectStructureTransitionPropertyVector&& strings, ObjectStructureTransitionPropertyVector&& symbols,
                                         bool hasNonAtomicPropertyName, bool hasEnumerableProperty)
        : ObjectStructureWithTransitionAndSymbols(std::move(strings), std::move(symbols), hasNonAtomicPropertyName, hasEnumerableProperty)
    {
    }

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& name) override;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
};

class ObjectStructureWithMap : public ObjectStructure {
public:
    ObjectStructureWithMap(ObjectStructureItemVector* properties, Optional<PropertyNameMapWithCache*> map, bool hasIndexPropertyName, bool hasSymbolPropertyName, bool hasEnumerableProperty)
        : ObjectStructure(hasIndexPropertyName,
                          hasSymbolPropertyName, hasEnumerableProperty)
        , m_properties(properties)
        , m_propertyNameMap(map)
    {
        ASSERT(!hasSymbolPropertyName);
        assertPropertyDomain(*m_properties.value(), false);
    }

    template <typename SourceProperties>
    ObjectStructureWithMap(bool hasIndexPropertyName, bool hasSymbolPropertyName, bool hasEnumerableProperty, const SourceProperties& properties, const ObjectStructureItem& newItem)
        : ObjectStructure(hasIndexPropertyName,
                          hasSymbolPropertyName, hasEnumerableProperty)

    {
        ObjectStructureItemVector* newProperties = new ObjectStructureItemVector();
        newProperties->resizeWithUninitializedValues(properties.size() + 1);
        memcpy(newProperties->data(), properties.data(), properties.size() * sizeof(ObjectStructureItem));
        newProperties->at(properties.size()) = newItem;

        m_properties = newProperties;
        ASSERT(!hasSymbolPropertyName);
        assertPropertyDomain(*m_properties.value(), false);
    }

    ObjectStructureWithMap(bool hasIndexPropertyName, bool hasSymbolPropertyName, bool hasEnumerableProperty, const ObjectStructureItemTightVector& properties)
        : ObjectStructure(hasIndexPropertyName,
                          hasSymbolPropertyName, hasEnumerableProperty)

    {
        ObjectStructureItemVector* newProperties = new ObjectStructureItemVector();
        newProperties->resizeFitWithUninitializedValues(properties.size());
        memcpy(newProperties->data(), properties.data(), properties.size() * sizeof(ObjectStructureItem));

        m_properties = newProperties;
        ASSERT(!hasSymbolPropertyName);
        assertPropertyDomain(*m_properties.value(), false);
    }

    template <typename ItemVector>
    ObjectStructureWithMap(bool hasIndexPropertyName, bool hasSymbolPropertyName, bool hasEnumerableProperty, ItemVector&& properties)
        : ObjectStructure(hasIndexPropertyName,
                          hasSymbolPropertyName, hasEnumerableProperty)
    {
        m_properties = new ObjectStructureItemVector(std::move(properties));
        ASSERT(!hasSymbolPropertyName);
        assertPropertyDomain(*m_properties.value(), false);
    }

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& s) override;
    virtual ObjectStructureFindResult findIndexProperty(uint32_t index) override;
    virtual const ObjectStructurePropertyDescriptor& propertyDescriptor(size_t valueIndex) const override;
    virtual bool isIndexProperty(size_t valueIndex) const override;
    virtual uint32_t indexPropertyName(size_t valueIndex) const override;
    virtual ObjectStructurePropertyNameResult nonIndexPropertyName(size_t valueIndex) const override;
    virtual Optional<const ObjectStructureItem*> stringPropertiesData() const override;
    virtual size_t propertyCount() const override;
    virtual size_t namedPropertyCount() const override;
    virtual ObjectStructure* addProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* addIndexProperty(uint32_t index, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* removeProperty(size_t pIndex) override;
    virtual ObjectStructure* replacePropertyDescriptor(size_t idx, const ObjectStructurePropertyDescriptor& newDesc) override;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    static PropertyNameMapWithCache* createPropertyNameMap(ObjectStructureItemVector* from)
    {
        return new PropertyNameMapWithCache(*from);
    }

private:
    CompressibleHeapPointer<ObjectStructureItemVector> m_properties;
    CompressibleHeapPointer<PropertyNameMapWithCache> m_propertyNameMap;
};

// Property metadata is partitioned into string, symbol, and canonical
// array-index areas. Values use the same string -> symbol -> index partition
// in Object::m_values; enumeration visits indexes first without sorting the
// string/symbol areas.
class IndexPropertyOrderChunk : public gc {
public:
    static constexpr size_t Capacity = 128;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

    size_t m_size{ 0 };
    uint32_t m_ordinals[Capacity];
};

class IndexPropertyMapWithCache : public gc {
public:
    explicit IndexPropertyMapWithCache(const ObjectStructureIndexPropertyVector& properties);

    size_t find(uint32_t index, const ObjectStructureIndexPropertyVector& properties) const;
    void insert(const ObjectStructureIndexPropertyVector& properties);
    void fillOrdinalsInOrder(uint32_t* ordinals) const;

private:
    void rebuildHash(const ObjectStructureIndexPropertyVector& properties);
    void insertHashEntry(uint32_t index, size_t ordinal);
    void rebuildOrder(const ObjectStructureIndexPropertyVector& properties);
    void insertOrder(const ObjectStructureIndexPropertyVector& properties, uint32_t ordinal);

    Vector<IndexPropertyOrderChunk*, GCUtil::gc_malloc_allocator<IndexPropertyOrderChunk*>> m_orderChunks;
    Optional<uint32_t*> m_entries;
    size_t m_capacity{ 0 };
    size_t m_size{ 0 };
};

class ObjectStructureWithIndexProperties : public ObjectStructure {
public:
    struct InlineIndexProperties {
        static constexpr size_t Capacity = 2;

        uint32_t m_keys[Capacity]{ 0, 0 };
        uint8_t m_size{ 0 };
    };

    template <typename SourceProperties>
    explicit ObjectStructureWithIndexProperties(const SourceProperties& properties)
        : ObjectStructure(false, false, false, false)
        , m_namedProperties(emptyProperties())
        , m_symbolProperties(emptyProperties())
        , m_indexProperties(nullptr)
        , m_indexDescriptors(nullptr)
    {
        size_t indexPropertyCount = 0;
        size_t namedPropertyCount = 0;
        size_t symbolPropertyCount = 0;
        for (size_t i = 0; i < properties.size(); i++) {
            const auto& name = properties[i].m_propertyName;
            if (name.tryToUseAsIndexProperty() != Value::InvalidIndexPropertyValue) {
                indexPropertyCount++;
            } else if (name.isSymbol()) {
                symbolPropertyCount++;
            } else {
                namedPropertyCount++;
            }
        }
        if (indexPropertyCount > InlineIndexProperties::Capacity) {
            m_indexProperties = new ObjectStructureIndexPropertyVector();
            m_indexProperties->reserve(indexPropertyCount);
        }
        if (namedPropertyCount) {
            m_namedProperties = new ObjectStructureItemVector();
            m_namedProperties->reserve(namedPropertyCount);
        }
        if (symbolPropertyCount) {
            m_symbolProperties = new ObjectStructureItemVector();
            m_symbolProperties->reserve(symbolPropertyCount);
        }
        for (size_t i = 0; i < properties.size(); i++) {
            appendPartitioned(properties[i]);
        }
        sortIndexProperties();
        finishConstruction();
    }

    template <typename SourceProperties>
    ObjectStructureWithIndexProperties(const SourceProperties& properties, uint32_t index, const ObjectStructurePropertyDescriptor& desc)
        : ObjectStructure(true, false, false, false)
        , m_namedProperties(emptyProperties())
        , m_symbolProperties(emptyProperties())
        , m_indexProperties(nullptr)
        , m_indexDescriptors(nullptr)
    {
        size_t indexPropertyCount = 1;
        size_t namedPropertyCount = 0;
        size_t symbolPropertyCount = 0;
        for (size_t i = 0; i < properties.size(); i++) {
            const auto& name = properties[i].m_propertyName;
            if (name.tryToUseAsIndexProperty() != Value::InvalidIndexPropertyValue) {
                indexPropertyCount++;
            } else if (name.isSymbol()) {
                symbolPropertyCount++;
            } else {
                namedPropertyCount++;
            }
        }
        if (indexPropertyCount > InlineIndexProperties::Capacity) {
            m_indexProperties = new ObjectStructureIndexPropertyVector();
            m_indexProperties->reserve(indexPropertyCount);
        }
        if (namedPropertyCount) {
            m_namedProperties = new ObjectStructureItemVector();
            m_namedProperties->reserve(namedPropertyCount);
        }
        if (symbolPropertyCount) {
            m_symbolProperties = new ObjectStructureItemVector();
            m_symbolProperties->reserve(symbolPropertyCount);
        }
        for (size_t i = 0; i < properties.size(); i++) {
            appendPartitioned(properties[i]);
        }
        appendIndexProperty(index, desc);
        sortIndexProperties();
        finishConstruction();
    }

    ObjectStructureWithIndexProperties(ObjectStructureItemVector* namedProperties,
                                       ObjectStructureItemVector* symbolProperties,
                                       Optional<ObjectStructureIndexPropertyVector*> indexProperties,
                                       const InlineIndexProperties& inlineIndexProperties,
                                       Optional<ObjectStructureIndexDescriptorVector*> indexDescriptors,
                                       Optional<PropertyNameMapWithCache*> namedMap,
                                       Optional<IndexPropertyMapWithCache*> indexMap);
    ObjectStructureWithIndexProperties(ObjectStructureItemVector* namedProperties,
                                       ObjectStructureItemVector* symbolProperties,
                                       Optional<ObjectStructureIndexPropertyVector*> indexProperties,
                                       const InlineIndexProperties& inlineIndexProperties,
                                       Optional<ObjectStructureIndexDescriptorVector*> indexDescriptors,
                                       Optional<PropertyNameMapWithCache*> namedMap,
                                       Optional<IndexPropertyMapWithCache*> indexMap,
                                       bool hasNonAtomicPropertyName,
                                       bool hasEnumerableProperty);

    virtual ObjectStructureFindResult findProperty(const ObjectStructurePropertyName& s) override;
    virtual ObjectStructureFindResult findNonIndexProperty(const ObjectStructurePropertyName& s) override;
    virtual ObjectStructureFindResult findIndexProperty(uint32_t index) override;
    virtual const ObjectStructurePropertyDescriptor& propertyDescriptor(size_t valueIndex) const override;
    virtual bool isIndexProperty(size_t valueIndex) const override;
    virtual uint32_t indexPropertyName(size_t valueIndex) const override;
    virtual ObjectStructurePropertyNameResult nonIndexPropertyName(size_t valueIndex) const override;
    virtual Optional<const ObjectStructureItem*> stringPropertiesData() const override
    {
        return m_namedProperties->data();
    }
    virtual Optional<const ObjectStructureItem*> symbolPropertiesData() const override
    {
        return m_symbolProperties->data();
    }
    virtual size_t propertyCount() const override;
    virtual size_t namedPropertyCount() const override;
    virtual void fillIndexPropertyOrdinalsInOrder(uint32_t* ordinals) const override;
    virtual bool hasPartitionedNonIndexProperties() const override
    {
        return true;
    }
    virtual size_t stringPropertyCount() const override
    {
        return m_namedProperties->size();
    }
    virtual ObjectStructure* addProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* addNonIndexProperty(const ObjectStructurePropertyName& name, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* addIndexProperty(uint32_t index, const ObjectStructurePropertyDescriptor& desc) override;
    virtual ObjectStructure* removeProperty(size_t valueIndex) override;
    virtual ObjectStructure* replacePropertyDescriptor(size_t valueIndex, const ObjectStructurePropertyDescriptor& newDesc) override;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

private:
    static ObjectStructureItemVector* emptyProperties()
    {
        static ObjectStructureItemVector empty;
        return &empty;
    }
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    // Null in the heap slot denotes the existing static empty vector.
    // The static address is reconstructed only when C++ reads the field.
    class PropertyVectorPointer {
    public:
        PropertyVectorPointer(ObjectStructureItemVector* pointer = nullptr) { set(pointer); }
        PropertyVectorPointer(Optional<ObjectStructureItemVector*> pointer) { set(pointer); }
        PropertyVectorPointer(const PropertyVectorPointer&) = delete;
        PropertyVectorPointer& operator=(const PropertyVectorPointer&) = delete;

        void set(Optional<ObjectStructureItemVector*> pointer)
        {
            if (!pointer || pointer.value() == emptyProperties()) {
                m_pointer.set(nullptr);
            } else {
                m_pointer.set(pointer);
            }
        }

        PropertyVectorPointer& operator=(ObjectStructureItemVector* pointer)
        {
            set(pointer);
            return *this;
        }

        PropertyVectorPointer& operator=(Optional<ObjectStructureItemVector*> pointer)
        {
            set(pointer);
            return *this;
        }

        ObjectStructureItemVector* value() const
        {
            return m_pointer ? m_pointer.value() : emptyProperties();
        }

        ObjectStructureItemVector* operator->() const { return value(); }
        operator Optional<ObjectStructureItemVector*>() const { return value(); }

    private:
        CompressibleHeapPointer<ObjectStructureItemVector> m_pointer;
    };
    static_assert(sizeof(PropertyVectorPointer) == 4, "empty-aware pointer slot must be four bytes");
#else
    using PropertyVectorPointer = Optional<ObjectStructureItemVector*>;
#endif

    static ObjectStructureItemVector* copyProperties(ObjectStructureItemVector* properties)
    {
        return properties == emptyProperties() ? properties : new ObjectStructureItemVector(*properties);
    }

    static const ObjectStructurePropertyDescriptor& defaultIndexPropertyDescriptor();
    static bool isDefaultIndexPropertyDescriptor(const ObjectStructurePropertyDescriptor& descriptor);
    size_t indexPropertyStorageSize() const;
    uint32_t indexPropertyAt(size_t ordinal) const;
    void appendIndexProperty(uint32_t index, const ObjectStructurePropertyDescriptor& descriptor);
    void appendPartitioned(const ObjectStructureItem& item)
    {
        uint32_t index = item.m_propertyName.tryToUseAsIndexProperty();
        if (index != Value::InvalidIndexPropertyValue) {
            appendIndexProperty(index, item.m_descriptor);
        } else if (item.m_propertyName.isSymbol()) {
            m_symbolProperties->push_back(item);
        } else {
            m_namedProperties->push_back(item);
        }
    }
    void sortIndexProperties();
    void finishConstruction();

    PropertyVectorPointer m_namedProperties;
    PropertyVectorPointer m_symbolProperties;
    // One- and two-key numeric structures keep their sorted keys in the
    // structure itself. The external atomic vector starts at the third key.
    InlineIndexProperties m_inlineIndexProperties;
    CompressibleHeapPointer<ObjectStructureIndexPropertyVector> m_indexProperties;
    // An absent vector means every numeric property has the common plain-data W/E/C
    // descriptor. Materialize the parallel vector only for an exception.
    CompressibleHeapPointer<ObjectStructureIndexDescriptorVector> m_indexDescriptors;
    CompressibleHeapPointer<PropertyNameMapWithCache> m_namedPropertyMap;
    CompressibleHeapPointer<IndexPropertyMapWithCache> m_indexPropertyMap;
};
} // namespace Escargot

namespace std {

template <>
struct is_fundamental<Escargot::ObjectStructureItem> : public true_type {
};

template <>
struct is_fundamental<Escargot::ObjectStructureTransitionVectorItem> : public true_type {
};

template <>
struct hash<Escargot::ObjectStructureTransitionMapItem> {
    size_t operator()(Escargot::ObjectStructureTransitionMapItem const& x) const
    {
        return x.m_propertyName.hashValue() + x.m_descriptor.hashValue();
    }
};

template <>
struct equal_to<Escargot::ObjectStructureTransitionMapItem> {
    bool operator()(Escargot::ObjectStructureTransitionMapItem const& a, Escargot::ObjectStructureTransitionMapItem const& b) const
    {
        return a.m_descriptor == b.m_descriptor && a.m_propertyName == b.m_propertyName;
    }
};
} // namespace std

namespace tsl {
namespace detail_robin_hash {
template <>
struct should_never_store_hash<Escargot::ObjectStructure*> : std::false_type {
};
} // namespace detail_robin_hash
} // namespace tsl
#endif
