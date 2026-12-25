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

#ifndef __EscargotObjectStructurePropertyDescriptor__
#define __EscargotObjectStructurePropertyDescriptor__

#include "runtime/EncodedValue.h"

namespace Escargot {

typedef Value (*ObjectPropertyNativeGetter)(ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea);
typedef bool (*ObjectPropertyNativeSetter)(ExecutionState& state, Object* self, const Value& receiver, EncodedValue& privateDataFromObjectPrivateArea, const Value& setterInputData);

struct ObjectPropertyNativeGetterSetterData : public gc {
#if defined(ESCARGOT_V8_COMPAT)
    size_t m_presentAttributes : 29;
    bool m_isEmbedderAccessor : 1;
#else
    size_t m_presentAttributes : 30;
#endif
    bool m_actsLikeJSGetterSetter : 1;
    bool m_replaceOnWrite : 1;
    ObjectPropertyNativeGetter m_getter;
    ObjectPropertyNativeSetter m_setter;

    ObjectPropertyNativeGetterSetterData(bool isWritable, bool isEnumerable, bool isConfigurable,
                                         ObjectPropertyNativeGetter getter, ObjectPropertyNativeSetter setter,
                                         bool actsLikeJSGetterSetter = false);
    ObjectPropertyNativeGetterSetterData(size_t presentAttributes,
                                         ObjectPropertyNativeGetter getter, ObjectPropertyNativeSetter setter)
        : m_presentAttributes(presentAttributes)
#if defined(ESCARGOT_V8_COMPAT)
        , m_isEmbedderAccessor(false)
#endif
        , m_actsLikeJSGetterSetter(false)
        , m_replaceOnWrite(false)
        , m_getter(getter)
        , m_setter(setter)
    {
    }

    void* operator new(size_t size)
    {
        return GC_MALLOC_ATOMIC(size);
    }
    void* operator new[](size_t size) = delete;
};

class ObjectStructurePropertyDescriptor : public gc {
    MAKE_STACK_ALLOCATED();
    friend class CompressibleObjectStructurePropertyDescriptor;

public:
    enum PresentAttribute {
        NotPresent = 0,
        WritablePresent = 1 << 1, // property can be only read, not written
        EnumerablePresent = 1 << 2, // property doesn't appear in (for .. in ..)
        ConfigurablePresent = 1 << 3, // property can't be deleted
        HasJSGetter = 1 << 4,
        HasJSSetter = 1 << 5,
        AllPresent = WritablePresent | EnumerablePresent | ConfigurablePresent,
        AccessorAllPresent = EnumerablePresent | ConfigurablePresent | HasJSGetter | HasJSSetter
    };

    static ObjectStructurePropertyDescriptor createDataDescriptor(PresentAttribute attribute = (PresentAttribute)(WritablePresent | EnumerablePresent | ConfigurablePresent))
    {
        return ObjectStructurePropertyDescriptor(attribute);
    }

    static ObjectStructurePropertyDescriptor createAccessorDescriptor(PresentAttribute attribute)
    {
        return ObjectStructurePropertyDescriptor(attribute, HasJSGetterSetter);
    }

    static ObjectStructurePropertyDescriptor createDataButHasNativeGetterSetterDescriptor(ObjectPropertyNativeGetterSetterData* nativeGetterSetterData)
    {
        return ObjectStructurePropertyDescriptor(nativeGetterSetterData);
    }

    bool isWritable() const
    {
        return m_descriptorData.presentAttribute(WritablePresent);
    }

    bool isEnumerable() const
    {
        return m_descriptorData.presentAttribute(EnumerablePresent);
    }

    bool isConfigurable() const
    {
        return m_descriptorData.presentAttribute(ConfigurablePresent);
    }

    bool isDataProperty() const
    {
        return m_descriptorData.mode() <= HasDataButHasNativeGetterSetter;
    }

    bool isAccessorProperty() const
    {
        return !isDataProperty();
    }

    bool hasJSGetter() const
    {
        ASSERT(isAccessorProperty());
        return m_descriptorData.presentAttribute(HasJSGetter);
    }

    bool hasJSSetter() const
    {
        ASSERT(isAccessorProperty());
        return m_descriptorData.presentAttribute(HasJSSetter);
    }

    bool isPlainDataProperty() const
    {
        return m_descriptorData.mode() == PlainDataMode;
    }

    bool isNativeAccessorProperty() const
    {
        return m_descriptorData.mode() == HasDataButHasNativeGetterSetter;
    }

    bool operator==(const ObjectStructurePropertyDescriptor& desc) const
    {
        return m_descriptorData.m_data == desc.m_descriptorData.m_data;
    }

    bool operator!=(const ObjectStructurePropertyDescriptor& desc) const
    {
        return !operator==(desc);
    }

    ObjectPropertyNativeGetterSetterData* nativeGetterSetterData() const
    {
        ASSERT(isNativeAccessorProperty());
        return m_descriptorData.nativeGetterSetterData();
    }

    size_t rawValue() const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return (m_descriptorData.m_data & 1) ? m_descriptorData.m_data : reinterpret_cast<size_t>(m_descriptorData.nativeGetterSetterData());
#else
        return m_descriptorData.m_data;
#endif
    }

    enum ObjectStructurePropertyDescriptorMode {
        PlainDataMode,
        HasJSGetterSetter,
        HasDataButHasNativeGetterSetter,
    };

    struct ObjectStructurePropertyDescriptorData {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        uint32_t m_data;
#else
        union {
            size_t m_data;
            ObjectPropertyNativeGetterSetterData* m_nativeGetterSetterData;
        };
#endif

        ObjectStructurePropertyDescriptorData(PresentAttribute attribute, ObjectStructurePropertyDescriptorMode mode)
        {
            m_data = 1;
            m_data |= (attribute & PresentAttribute::WritablePresent) ? 2 : 0; // 2
            m_data |= (attribute & PresentAttribute::EnumerablePresent) ? 4 : 0; // 4
            m_data |= (attribute & PresentAttribute::ConfigurablePresent) ? 8 : 0; // 8
            m_data |= (attribute & PresentAttribute::HasJSGetter) ? 16 : 0; // 16
            m_data |= (attribute & PresentAttribute::HasJSSetter) ? 32 : 0; // 32
            m_data |= (mode) ? 64 : 0; // 64
            ASSERT(mode < 2);
        }

        explicit ObjectStructurePropertyDescriptorData(ObjectPropertyNativeGetterSetterData* nativeGetterSetterData)
        {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            ASSERT(reinterpret_cast<uintptr_t>(nativeGetterSetterData) - ThreadLocal::cageBase() <= UINT32_MAX);
            m_data = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(nativeGetterSetterData));
#else
            m_nativeGetterSetterData = nativeGetterSetterData;
#endif
        }

        ObjectPropertyNativeGetterSetterData* nativeGetterSetterData() const
        {
            ASSERT((m_data & 1) == 0);
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            return reinterpret_cast<ObjectPropertyNativeGetterSetterData*>(ThreadLocal::cageBase() + m_data);
#else
            return m_nativeGetterSetterData;
#endif
        }

        bool presentAttribute(PresentAttribute a) const
        {
            if (LIKELY(m_data & 1)) {
                return a & m_data;
            } else {
                return nativeGetterSetterData()->m_presentAttributes & a;
            }
        }

        // Not a pure PresentAttribute: m_data always carries the inline-tag
        // bit (bit 0) and sometimes the mode bit (bit 6) alongside the real
        // flag bits, so the combined value is never one of the declared
        // enumerators (UBSan's enum-load check flags it). Every caller only
        // ever masks this against a single known PresentAttribute flag, so
        // the extra bits are harmless -- return the raw bits as size_t
        // instead of mislabeling them as the enum type.
        size_t presentAttributes() const
        {
            if (LIKELY(m_data & 1)) {
                return m_data;
            } else {
                return nativeGetterSetterData()->m_presentAttributes;
            }
        }
        ObjectStructurePropertyDescriptorMode mode() const
        {
            if (LIKELY(m_data & 1)) {
                return (ObjectStructurePropertyDescriptorMode)(m_data & 64);
            } else {
                return HasDataButHasNativeGetterSetter;
            }
        }
    };

    const ObjectStructurePropertyDescriptorData& descriptorData() const
    {
        return m_descriptorData;
    }

    ObjectStructurePropertyDescriptor(PresentAttribute attribute = NotPresent)
        : m_descriptorData(attribute, PlainDataMode)
    {
    }

private:
    explicit ObjectStructurePropertyDescriptor(size_t rawValue)
        : m_descriptorData(NotPresent, PlainDataMode)
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        ASSERT((rawValue & 1) || rawValue - ThreadLocal::cageBase() <= UINT32_MAX);
#endif
        m_descriptorData.m_data = rawValue;
    }

    ObjectStructurePropertyDescriptor(PresentAttribute attribute, ObjectStructurePropertyDescriptorMode mode)
        : m_descriptorData(attribute, mode)
    {
        if (m_descriptorData.mode() == HasJSGetterSetter) {
            ASSERT(!(attribute & WritablePresent));
        }

        if (m_descriptorData.mode() == HasJSGetterSetter && (attribute & PresentAttribute::HasJSSetter)) {
            // set writable flag for checking fast
            m_descriptorData = ObjectStructurePropertyDescriptorData((PresentAttribute)(WritablePresent | attribute), mode);
        }
    }

    ObjectStructurePropertyDescriptor(ObjectPropertyNativeGetterSetterData* nativeGetterSetterData)
        : m_descriptorData(nativeGetterSetterData)
    {
    }

    ObjectStructurePropertyDescriptorData m_descriptorData;
};

inline ObjectPropertyNativeGetterSetterData::ObjectPropertyNativeGetterSetterData(bool isWritable, bool isEnumerable, bool isConfigurable,
                                                                                  ObjectPropertyNativeGetter getter, ObjectPropertyNativeSetter setter,
                                                                                  bool actsLikeJSGetterSetter)
    : m_presentAttributes(0)
#if defined(ESCARGOT_V8_COMPAT)
    , m_isEmbedderAccessor(false)
#endif
    , m_actsLikeJSGetterSetter(actsLikeJSGetterSetter)
    , m_replaceOnWrite(false)
    , m_getter(getter)
    , m_setter(setter)
{
    if (isWritable) {
        m_presentAttributes |= ObjectStructurePropertyDescriptor::PresentAttribute::WritablePresent;
    }
    if (isEnumerable) {
        m_presentAttributes |= ObjectStructurePropertyDescriptor::PresentAttribute::EnumerablePresent;
    }
    if (isConfigurable) {
        m_presentAttributes |= ObjectStructurePropertyDescriptor::PresentAttribute::ConfigurablePresent;
    }
}

COMPILE_ASSERT(sizeof(ObjectStructurePropertyDescriptor) <= sizeof(size_t), "");
} // namespace Escargot

#endif
