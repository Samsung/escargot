/*
 * Copyright (c) 2020-present Samsung Electronics Co., Ltd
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

#if defined(ENABLE_EXTENDED_API)

#include "Escargot.h"
#include "ObjectTemplate.h"
#include "runtime/Value.h"
#include "runtime/Object.h"
#include "runtime/Context.h"
#include "runtime/FunctionTemplate.h"
#include "runtime/SandBox.h"
#include "api/EscargotPublic.h"
#include "api/internal/ValueAdapter.h"
#if defined(ESCARGOT_V8_COMPAT)
#include "runtime/ObjectTemplateAccess.h"
#include "runtime/SetObject.h"
#endif
#include "heap/Heap.h"

namespace Escargot {

class ObjectTemplatePropertyHandlerData : public gc {
    friend class ObjectWithPropertyHandler;
    friend class Object;
    friend class ObjectTemplate;

public:
    explicit ObjectTemplatePropertyHandlerData(const ObjectTemplatePropertyHandlerConfiguration& data)
        : m_getter(data.getter)
        , m_setter(data.setter)
        , m_query(data.query)
        , m_deleter(data.deleter)
        , m_enumerator(data.enumerator)
        , m_definer(data.definer)
        , m_descriptor(data.descriptor)
        , m_data(data.data)
        , m_nonMasking(data.nonMasking)
        , m_onlyInterceptStrings(data.onlyInterceptStrings)
    {
    }

    void* operator new(size_t size)
    {
        static MAY_THREAD_LOCAL bool typeInited = false;
        static MAY_THREAD_LOCAL GC_descr descr;
        if (!typeInited) {
            // only mark m_data
            GC_word obj_bitmap[GC_BITMAP_SIZE(ObjectTemplatePropertyHandlerData)] = { 0 };
            GC_set_bit(obj_bitmap, GC_WORD_OFFSET(ObjectTemplatePropertyHandlerData, m_data));
            descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(ObjectTemplatePropertyHandlerData));
            typeInited = true;
        }
        return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
    }

private:
    PropertyHandlerGetterCallback m_getter;
    PropertyHandlerSetterCallback m_setter;
    PropertyHandlerQueryCallback m_query;
    PropertyHandlerDeleteCallback m_deleter;
    PropertyHandlerEnumerationCallback m_enumerator;
    PropertyHandlerDefineOwnPropertyCallback m_definer;
    PropertyHandlerGetPropertyDescriptorCallback m_descriptor;
    void* m_data;
    bool m_nonMasking;
    bool m_onlyInterceptStrings;
#if defined(ESCARGOT_V8_COMPAT)
    bool m_interceptor = false;
#endif
};

class ObjectWithPropertyHandler : public DerivedObject {
public:
    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
    ObjectWithPropertyHandler(ObjectStructure* structure, ObjectPropertyValueVector&& values, Object* proto, ObjectTemplate* source)
        : DerivedObject(structure, std::move(values), proto)
        , m_namedPropertyHandler(source->m_namedPropertyHandler)
        , m_indexedPropertyHandler(source->m_indexedPropertyHandler)
#if defined(ESCARGOT_V8_COMPAT)
        , m_callHandler(source->m_callHandler)
        , m_access(source->m_access)
#endif
    {
    }

#if defined(ESCARGOT_V8_COMPAT)
    ObjectWithPropertyHandler(ExecutionState& state, ObjectTemplateAccess* access)
        : DerivedObject(state, Object::PrototypeIsNull)
        , m_namedPropertyHandler(nullptr)
        , m_indexedPropertyHandler(nullptr)
        , m_access(access)
    {
    }

    Optional<ObjectTemplateAccess*> deniedAccess(ExecutionState& state) override
    {
        auto access = m_access.get();
        return access && !access->check(state, this) ? access : Optional<ObjectTemplateAccess*>();
    }

    bool hasPropertyInterceptors() const override
    {
        // AccessCheckedObject selects its own enumerator after checking the
        // caller. Keep those objects on the checked path.
        if (m_access)
            return false;
        return (m_namedPropertyHandler && m_namedPropertyHandler->m_interceptor)
            || (m_indexedPropertyHandler && m_indexedPropertyHandler->m_interceptor);
    }

    OwnPropertyKeyVector ownPropertyKeys(ExecutionState& state) override
    {
        if (hasPropertyInterceptors())
            return interceptorKeys(state, InterceptorKeyFilter());
        return Object::ownPropertyKeys(state);
    }

    friend class Object;

    bool isCallableTemplateObject() const override { return m_callHandler.hasValue(); }
    bool isCallable() const override { return m_callHandler.hasValue(); }
    bool isConstructor() const override { return m_callHandler.hasValue(); }

    Value call(ExecutionState& state, const Value& receiver, size_t argc, Value* argv) override
    {
        auto handler = m_callHandler.get();
        if (handler)
            return handler->invoke(state, this, argc, argv, false);
        return Object::call(state, receiver, argc, argv);
    }

    Value construct(ExecutionState& state, size_t argc, Value* argv, Object* newTarget) override
    {
        auto handler = m_callHandler.get();
        if (handler)
            return handler->invoke(state, this, argc, argv, true);
        return Object::construct(state, argc, argv, newTarget);
    }
#endif

    virtual bool hasIndexedPropertyOutsideStructure() const override
    {
        return m_indexedPropertyHandler != nullptr;
    }

    virtual ObjectGetResult getOwnProperty(ExecutionState& state, const ObjectPropertyName& P) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
#if defined(ESCARGOT_V8_COMPAT)
        // Structural operations such as deletion and enumeration must only
        // see actual storage. Interceptors have dedicated get/has/descriptor
        // operations, each with a different callback protocol.
        if (propertyHandler && propertyHandler->m_interceptor)
            return Object::getOwnProperty(state, P);
#endif
        if (propertyHandler && propertyHandler->m_getter) {
            auto ret = propertyHandler->m_getter(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                 toRef(P.toPlainValue()));

            if (ret.hasValue()) {
                if (propertyHandler->m_query) {
                    auto attr = propertyHandler->m_query(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                         toRef(P.toPlainValue()));
                    return ObjectGetResult(toImpl(ret.value()), attr & ObjectTemplatePropertyAttribute::PropertyAttributeWritable, attr & ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable, attr & ObjectTemplatePropertyAttribute::PropertyAttributeConfigurable);
                } else {
                    return ObjectGetResult(toImpl(ret.value()), true, true, true);
                }
            }
        }

        return Object::getOwnProperty(state, P);
    }

    virtual Value getOwnPropertyDescriptor(ExecutionState& state, const ObjectPropertyName& P) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
#if defined(ESCARGOT_V8_COMPAT)
        if (propertyHandler && propertyHandler->m_interceptor) {
            ObjectPropertyDescriptor descriptor;
            if (interceptorDescriptor(state, P, propertyHandler.value(), descriptor))
                return ObjectPropertyDescriptor::fromObjectPropertyDescriptor(state, descriptor);
            return Object::getOwnProperty(state, P).fromPropertyDescriptor(state, this);
        }
#endif
        if (propertyHandler && propertyHandler->m_descriptor) {
            auto ret = propertyHandler->m_descriptor(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                     toRef(P.toPlainValue()));
            if (ret.hasValue()) {
                return toImpl(ret.value());
            }
        }

        return Object::getOwnPropertyDescriptor(state, P);
    }

    virtual bool defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
        if (propertyHandler) {
#if defined(ESCARGOT_V8_COMPAT)
            ObjectPropertyDescriptor current;
            bool intercepted = propertyHandler->m_interceptor && interceptorDescriptor(state, P, propertyHandler.value(), current);
#endif
            if (propertyHandler->m_definer) {
                auto ret = propertyHandler->m_definer(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data, toRef(P.toPlainValue()), ObjectPropertyDescriptorRef((void*)&desc));
                if (ret.hasValue()) {
                    return ret.value()->toBoolean(toRef(&state));
                }
            }
            bool useSetter = !propertyHandler->m_definer && desc.isWritable() && desc.isEnumerable() && desc.isConfigurable();
#if defined(ESCARGOT_V8_COMPAT)
            if (intercepted)
                return defineIntercepted(state, P, propertyHandler.value(), current, desc);
            useSetter |= propertyHandler->m_interceptor;
#endif
            if (useSetter && propertyHandler->m_setter && desc.isValuePresent()) {
                auto ret = propertyHandler->m_setter(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data, toRef(P.toPlainValue()), toRef(desc.value()));
                if (ret.hasValue()) {
                    return ret.value()->toBoolean(toRef(&state));
                }
            }
        }

        return DerivedObject::defineOwnProperty(state, P, desc);
    }

    virtual bool hasOwnProperty(ExecutionState& state, const ObjectPropertyName& P) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
#if defined(ESCARGOT_V8_COMPAT)
        if (propertyHandler && propertyHandler->m_interceptor)
            return Object::getOwnProperty(state, P).hasValue() || interceptorHasOwn(state, P, propertyHandler.value());
#endif
        if (propertyHandler && propertyHandler->m_query) {
            auto attr = propertyHandler->m_query(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                 toRef(P.toPlainValue()));
            if (attr & ObjectTemplatePropertyAttribute::PropertyAttributeExist) {
                return true;
            }
        }

        return Object::hasOwnProperty(state, P);
    }

    virtual ObjectHasPropertyResult hasProperty(ExecutionState& state, const ObjectPropertyName& P) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
#if defined(ESCARGOT_V8_COMPAT)
        if (propertyHandler && propertyHandler->m_interceptor) {
            if (interceptorHasOwn(state, P, propertyHandler.value())) {
                // Existence queries must not fetch the value. Array methods
                // which need it can still perform a separate [[Get]] later.
                return ObjectHasPropertyResult([](ExecutionState& state, const ObjectPropertyName& key, void* data) -> Value {
                    auto* object = static_cast<ObjectWithPropertyHandler*>(data);
                    return object->get(state, key, object).value(state, object);
                },
                                               this);
            }
            Optional<Object*> parent = getPrototypeObject(state);
            if (parent) {
                CHECK_STACK_OVERFLOW(state);
                return parent->hasProperty(state, P);
            }
            return {};
        }
#endif
        if (propertyHandler) {
            if (propertyHandler->m_query) {
                auto attr = propertyHandler->m_query(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                     toRef(P.toPlainValue()));
                if (attr & ObjectTemplatePropertyAttribute::PropertyAttributeExist) {
                    bool isWritable = attr & ObjectTemplatePropertyAttribute::PropertyAttributeWritable;
                    bool isEnumerable = attr & ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable;
                    bool isConfigurable = attr & ObjectTemplatePropertyAttribute::PropertyAttributeConfigurable;

                    Value v;
                    if (propertyHandler->m_getter) {
                        OptionalRef<ValueRef> ret = propertyHandler->m_getter(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                                              toRef(P.toPlainValue()));
                        if (ret.hasValue()) {
                            v = toImpl(ret.value());
                        }
                    }

                    ObjectHasPropertyResult result(ObjectGetResult(v, isWritable, isEnumerable, isConfigurable));
                    return result;
                }
            } else if (propertyHandler->m_getter) {
                OptionalRef<ValueRef> ret = propertyHandler->m_getter(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                                      toRef(P.toPlainValue()));
                if (ret.hasValue()) {
                    return ObjectGetResult(toImpl(ret.value()), true, true, true);
                }
            }
        }

        return Object::hasProperty(state, P);
    }

    virtual bool deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& P) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
        if (propertyHandler && propertyHandler->m_deleter) {
            auto ret = propertyHandler->m_deleter(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                  toRef(P.toPlainValue()));
            if (ret.hasValue()) {
                return ret.value()->toBoolean(toRef(&state));
            }
        }

        return Object::deleteOwnProperty(state, P);
    }

    virtual void enumeration(ExecutionState& state, bool (*callback)(ExecutionState& state, Object* self, const ObjectPropertyName&, const ObjectStructurePropertyDescriptor& desc, void* data), void* data, bool shouldSkipSymbolKey = true) override
    {
        Optional<ObjectTemplatePropertyHandlerData*> propertyHandler = m_indexedPropertyHandler;
        for (size_t i = 0; i < 2; i++) {
            if (propertyHandler && propertyHandler->m_enumerator) {
                auto ret = propertyHandler->m_enumerator(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data);
                if (propertyHandler->m_query) {
                    for (size_t i = 0; i < ret->size(); i++) {
                        if (shouldSkipSymbolKey && ret->at(i)->isSymbol()) {
                            continue;
                        }

                        auto attr = propertyHandler->m_query(toRef(&state), toRef(this), toRef(this), propertyHandler->m_data,
                                                             ret->at(i));

                        ObjectStructurePropertyDescriptor desc = ObjectStructurePropertyDescriptor::createDataDescriptor(
                            (ObjectStructurePropertyDescriptor::PresentAttribute)(((attr & ObjectTemplatePropertyAttribute::PropertyAttributeWritable) ? ObjectStructurePropertyDescriptor::WritablePresent : 0) | ((attr & ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable) ? ObjectStructurePropertyDescriptor::EnumerablePresent : 0) | ((attr & ObjectTemplatePropertyAttribute::PropertyAttributeConfigurable) ? ObjectStructurePropertyDescriptor::ConfigurablePresent : 0)));
                        if (!callback(state, this, ObjectPropertyName(state, toImpl(ret->at(i))), desc, data)) {
                            return;
                        }
                    }
                } else {
                    for (size_t i = 0; i < ret->size(); i++) {
                        if (shouldSkipSymbolKey && ret->at(i)->isSymbol()) {
                            continue;
                        }
                        ObjectStructurePropertyDescriptor desc = ObjectStructurePropertyDescriptor::createDataDescriptor();
                        if (!callback(state, this, ObjectPropertyName(state, toImpl(ret->at(i))), desc, data)) {
                            return;
                        }
                    }
                }
            }

            propertyHandler = m_namedPropertyHandler;
        }

        Object::enumeration(state, callback, data, shouldSkipSymbolKey);
    }

    virtual ObjectGetResult get(ExecutionState& state, const ObjectPropertyName& P, const Value& receiver) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
        if (propertyHandler && propertyHandler->m_getter) {
            auto ret = propertyHandler->m_getter(toRef(&state), toRef(this), toRef(receiver), propertyHandler->m_data,
                                                 toRef(P.toPlainValue()));

            if (ret.hasValue()) {
                // [[Get]] needs only the value. Querying attributes here calls
                // the embedder twice and can change observable getter effects.
                return ObjectGetResult(toImpl(ret.value()), true, true, true);
            }
        }

        auto own = Object::getOwnProperty(state, P);
        if (own.hasValue()) {
            return own;
        }
        Optional<Object*> parent = getPrototypeObject(state);
        if (!parent)
            return ObjectGetResult();
        CHECK_STACK_OVERFLOW(state);
        return parent->get(state, P, receiver);
    }

    virtual bool set(ExecutionState& state, const ObjectPropertyName& P, const Value& v, const Value& receiver) override
    {
        auto propertyHandler = propertyHandlerFor(state, P);
        if (propertyHandler && propertyHandler->m_setter) {
            auto ret = propertyHandler->m_setter(toRef(&state), toRef(this), toRef(receiver), propertyHandler->m_data, toRef(P.toPlainValue()), toRef(v));
            if (ret.hasValue()) {
                return ret.value()->toBoolean(toRef(&state));
            }
        }

#if defined(ESCARGOT_V8_COMPAT)
        if (propertyHandler && propertyHandler->m_interceptor) {
            if (receiver.isObject() && receiver.asObject() == this && !Object::getOwnProperty(state, P).hasValue()) {
                ObjectPropertyDescriptor desc;
                if (interceptorDescriptor(state, P, propertyHandler.value(), desc)) {
                    if (desc.isAccessorDescriptor()) {
                        if (!desc.hasJSSetter() || desc.getterSetter().setter().isUndefined())
                            return false;
                        Value argv[] = { v };
                        Object::call(state, desc.getterSetter().setter(), receiver, 1, argv);
                        return true;
                    }
                    if (!desc.isWritable())
                        return false;
                    desc.setValue(v);
                    return defineOwnProperty(state, P, desc);
                }
                // V8 takes a cached data-property transition after the first
                // declined query. A new transition requires a second lookup.
                if (!P.isIndexString() && structure()->inTransitionMode()) {
                    auto* shape = static_cast<ObjectStructureWithTransition*>(structure());
                    if (shape->findTransition(P.toObjectStructurePropertyName(state), ObjectStructurePropertyDescriptor::createDataDescriptor()))
                        return ordinarySet<true>(state, P, v, receiver);
                }
                if (interceptorDescriptor(state, P, propertyHandler.value(), desc) && (desc.isAccessorDescriptor() || !desc.isWritable()))
                    return false;
            }
            return ordinarySet<true>(state, P, v, receiver);
        }
#endif
        return Object::set(state, P, v, receiver);
    }

    virtual bool isInlineCacheable() override
    {
        return false;
    }

    virtual bool canUseOwnPropertyKeysFastPath() override
    {
        return false;
    }

private:
#if defined(ESCARGOT_V8_COMPAT)
    bool interceptorDescriptor(ExecutionState& state, const ObjectPropertyName& P, ObjectTemplatePropertyHandlerData* handler, ObjectPropertyDescriptor& descriptor)
    {
        auto* key = toRef(P.toPlainValue());
        using Attribute = ObjectTemplatePropertyAttribute;
        if (handler->m_descriptor) {
            auto result = handler->m_descriptor(toRef(&state), toRef(this), toRef(this), handler->m_data, key);
            if (result.hasValue()) {
                auto value = toImpl(result.value());
                if (!value.isObject())
                    return false;
                descriptor = ObjectPropertyDescriptor(state, value.asObject());
                return true;
            }
        } else {
            auto attributes = Attribute::PropertyAttributeNotExist;
            if (handler->m_query)
                attributes = handler->m_query(toRef(&state), toRef(this), toRef(this), handler->m_data, key);
            else if (handler->m_getter && handler->m_getter(toRef(&state), toRef(this), toRef(this), handler->m_data, key).hasValue())
                attributes = Attribute::PropertyAttributeExist | Attribute::PropertyAttributeWritable | Attribute::PropertyAttributeConfigurable;
            if (attributes & Attribute::PropertyAttributeExist) {
                OptionalRef<ValueRef> result;
                if (handler->m_getter)
                    result = handler->m_getter(toRef(&state), toRef(this), toRef(this), handler->m_data, key);
                Value value;
                if (result.hasValue()) {
                    value = toImpl(result.value());
                } else {
                    auto stored = Object::getOwnProperty(state, P);
                    if (stored.hasValue())
                        value = stored.value(state, this);
                }
                descriptor = ObjectPropertyDescriptor(value);
                descriptor.setWritable(attributes & Attribute::PropertyAttributeWritable);
                descriptor.setEnumerable(attributes & Attribute::PropertyAttributeEnumerable);
                descriptor.setConfigurable(attributes & Attribute::PropertyAttributeConfigurable);
                return true;
            }
        }
        return false;
    }

    bool defineIntercepted(ExecutionState& state, const ObjectPropertyName& P, ObjectTemplatePropertyHandlerData* handler, ObjectPropertyDescriptor& current, const ObjectPropertyDescriptor& desc)
    {
        // A declined definer sees the original request. Apply the omitted
        // fields from the virtual property only when falling back to storage.
        ObjectPropertyDescriptor::completePropertyDescriptor(current);
        auto previous = current.isDataDescriptor()
            ? ObjectGetResult(current.value(), current.isWritable(), current.isEnumerable(), current.isConfigurable())
            : ObjectGetResult(new JSGetterSetter(current.getterSetter()), current.isEnumerable(), current.isConfigurable());
        if (!Object::isCompatiblePropertyDescriptor(state, true, desc, previous))
            return false;
        ObjectPropertyDescriptor merged(desc);
        if (!merged.isEnumerablePresent())
            merged.setEnumerable(current.isEnumerable());
        if (!merged.isConfigurablePresent())
            merged.setConfigurable(current.isConfigurable());
        bool unchanged = current.isEnumerable() == merged.isEnumerable() && current.isConfigurable() == merged.isConfigurable();
        if (current.isDataDescriptor() && !desc.isAccessorDescriptor()) {
            if (!merged.isWritablePresent())
                merged.setWritable(current.isWritable());
            if (!merged.isValuePresent())
                merged.setValue(current.value());
            if (unchanged && current.isWritable() == merged.isWritable() && current.value().equalsToByTheSameValueAlgorithm(state, merged.value()))
                return true;
        } else if (!current.isDataDescriptor() && !desc.isDataDescriptor()) {
            auto get = desc.isAccessorDescriptor() && desc.hasJSGetter() ? desc.getterSetter().getter() : current.getterSetter().getter();
            auto set = desc.isAccessorDescriptor() && desc.hasJSSetter() ? desc.getterSetter().setter() : current.getterSetter().setter();
            if (unchanged && current.getterSetter().getter() == get && current.getterSetter().setter() == set)
                return true;
            merged = ObjectPropertyDescriptor(JSGetterSetter(get, set), merged.property());
        }
        ObjectPropertyDescriptor::completePropertyDescriptor(merged);
        if (handler->m_setter && merged.isValuePresent()) {
            auto result = handler->m_setter(toRef(&state), toRef(this), toRef(this), handler->m_data, toRef(P.toPlainValue()), toRef(merged.value()));
            if (result.hasValue())
                return result.value()->toBoolean(toRef(&state));
        }
        return DerivedObject::defineOwnProperty(state, P, merged);
    }

    bool interceptorHasOwn(ExecutionState& state, const ObjectPropertyName& name, ObjectTemplatePropertyHandlerData* handler)
    {
        if (handler->m_query) {
            auto attr = handler->m_query(toRef(&state), toRef(this), toRef(this), handler->m_data, toRef(name.toPlainValue()));
            if (attr & ObjectTemplatePropertyAttribute::PropertyAttributeExist)
                return true;
        } else if (handler->m_getter) {
            auto value = handler->m_getter(toRef(&state), toRef(this), toRef(this), handler->m_data, toRef(name.toPlainValue()));
            if (value.hasValue())
                return true;
        }
        // A declined query goes straight to ordinary storage. Virtual
        // dispatch through Object::hasOwnProperty would run the getter again.
        return Object::getOwnProperty(state, name).hasValue();
    }
#endif

    Optional<ObjectTemplatePropertyHandlerData*> propertyHandlerFor(ExecutionState& state, const ObjectPropertyName& name) const
    {
        Optional<ObjectTemplatePropertyHandlerData*> handler = name.isIndexString()
            ? static_cast<ObjectTemplatePropertyHandlerData*>(m_indexedPropertyHandler)
            : static_cast<ObjectTemplatePropertyHandlerData*>(m_namedPropertyHandler);
        if (!handler || (handler->m_onlyInterceptStrings && name.toPlainValue().isSymbol())) {
            return nullptr;
        }
        if (handler->m_nonMasking) {
            Optional<Object*> current = const_cast<ObjectWithPropertyHandler*>(this);
            while (current) {
                if (current->Object::getOwnProperty(state, name).hasValue()) {
                    return nullptr;
                }
                current = current->getPrototypeObject(state);
            }
        }
        return handler;
    }

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    CompressibleHeapPointer<ObjectTemplatePropertyHandlerData> m_namedPropertyHandler;
    CompressibleHeapPointer<ObjectTemplatePropertyHandlerData> m_indexedPropertyHandler;
#else
    ObjectTemplatePropertyHandlerData* m_namedPropertyHandler;
    ObjectTemplatePropertyHandlerData* m_indexedPropertyHandler;
#endif
#if defined(ESCARGOT_V8_COMPAT)
    CompressibleHeapPointer<ObjectTemplateCallHandler> m_callHandler;
    CompressibleHeapPointer<ObjectTemplateAccess> m_access;
#endif
};

#if defined(ESCARGOT_V8_COMPAT)
ObjectGetResult Object::interceptorProperty(ExecutionState& state, const ObjectPropertyName& name, EnumerationLookup lookup)
{
    ASSERT(hasPropertyInterceptors());
    auto* object = static_cast<ObjectWithPropertyHandler*>(this);
    auto handler = object->propertyHandlerFor(state, name);
    if (!handler || !handler->m_interceptor)
        return getOwnProperty(state, name);
    if (lookup == EnumerationLookup::Descriptor) {
        ObjectPropertyDescriptor descriptor;
        if (object->interceptorDescriptor(state, name, handler.value(), descriptor))
            return ObjectGetResult(Value(), false, descriptor.isEnumerable(), false);
    } else if (lookup == EnumerationLookup::ForIn) {
        if (object->hasProperty(state, name))
            return ObjectGetResult(Value(), false, true, false);
        return ObjectGetResult();
    } else {
        auto* key = toRef(name.toPlainValue());
        using Attribute = ObjectTemplatePropertyAttribute;
        if (handler->m_query) {
            auto attributes = handler->m_query(toRef(&state), toRef(this), toRef(this), handler->m_data, key);
            if (attributes & Attribute::PropertyAttributeExist)
                return ObjectGetResult(Value(), false, attributes & Attribute::PropertyAttributeEnumerable, false);
        } else if (handler->m_getter && handler->m_getter(toRef(&state), toRef(this), toRef(this), handler->m_data, key).hasValue()) {
            return ObjectGetResult(Value(), false, false, false);
        }
    }
    return Object::getOwnProperty(state, name);
}

Object::OwnPropertyKeyVector Object::interceptorKeys(ExecutionState& state, InterceptorKeyFilter filter)
{
    ASSERT(hasPropertyInterceptors());
    auto* object = static_cast<ObjectWithPropertyHandler*>(this);
    // V8 collects stored indices, intercepted indices, stored names and
    // intercepted names in that order. Numeric indices stay distinct from
    // strings returned by the named enumerator until final conversion.
    struct Keys {
        InterceptorKeyFilter filter;
        SetObject* seen;
        OwnPropertyKeyVector indices;
        OwnPropertyKeyVector names;
    } keys{ filter, new SetObject(state), {}, {} };
    Object::enumeration(state, [](ExecutionState& state, Object*, const ObjectPropertyName& name, const ObjectStructurePropertyDescriptor& desc, void* data) {
        auto& keys = *static_cast<Keys*>(data);
        auto& filter = keys.filter;
        auto index = name.tryToUseAsIndexProperty();
        bool indexed = index != Value::InvalidIndexPropertyValue;
        Value key = indexed ? Value(index) : name.toPlainValue();
        if ((indexed && filter.skipIndices) || (key.isSymbol() ? filter.skipSymbols : filter.skipStrings))
            return true;
        if ((filter.enumerableOnly && !desc.isEnumerable()) || (filter.configurableOnly && !desc.isConfigurable())
            || (filter.writableOnly && desc.isDataProperty() && !desc.isWritable()))
            return true;
        keys.seen->add(state, key);
        if (indexed)
            keys.indices.pushBack(filter.keepNumbers ? key : Value(key.toString(state)));
        else
            keys.names.pushBack(key);
        return true; }, &keys, filter.skipSymbols);

    auto collect = [&](Optional<ObjectTemplatePropertyHandlerData*> handler, bool indexed) {
        if (!handler || !handler->m_enumerator)
            return;
        auto* list = handler->m_enumerator(toRef(&state), toRef(this), toRef(this), handler->m_data);
        for (size_t i = 0; i < list->size(); ++i) {
            auto* raw = list->at(i);
            Value key = toImpl(raw);
            if (key.isSymbol() ? filter.skipSymbols : filter.skipStrings)
                continue;
            // An unfiltered ownKeys request never calls the query callback.
            // For enumerable keys, query each occurrence before deduplication.
            if (filter.enumerableOnly && handler->m_query) {
                auto attrs = handler->m_query(toRef(&state), toRef(this), toRef(this), handler->m_data, raw);
                if (!(attrs & ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable))
                    continue;
            }
            if (indexed && key.isString()) {
                auto index = ObjectPropertyName(state, key).tryToUseAsIndexProperty();
                if (index != Value::InvalidIndexPropertyValue)
                    key = Value(index);
            }
            if (keys.seen->has(state, key))
                continue;
            keys.seen->add(state, key);
            keys.indices.pushBack(key.isNumber() && !filter.keepNumbers ? Value(key.toString(state)) : key);
        }
    };
    if (!filter.skipIndices && !filter.skipStrings)
        collect(object->m_indexedPropertyHandler, true);
    for (auto& name : keys.names)
        keys.indices.pushBack(name);
    collect(object->m_namedPropertyHandler, false);
    return keys.indices;
}
#endif

void* ObjectWithPropertyHandler::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::ObjectWithPropertyHandler))) {
        GC_word bitmap[(sizeof(ObjectWithPropertyHandler) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(ObjectWithPropertyHandler, m_namedPropertyHandler) / 4);
        GC_set_bit(bitmap, offsetof(ObjectWithPropertyHandler, m_indexedPropertyHandler) / 4);
#if defined(ESCARGOT_V8_COMPAT)
        GC_set_bit(bitmap, offsetof(ObjectWithPropertyHandler, m_callHandler) / 4);
        GC_set_bit(bitmap, offsetof(ObjectWithPropertyHandler, m_access) / 4);
#endif
        Heap::initializeCompressedType(Heap::CompressedType::ObjectWithPropertyHandler, size, bitmap, sizeof(ObjectWithPropertyHandler) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::ObjectWithPropertyHandler, size);
#else
    return GC_MALLOC(size);
#endif
}

void* ObjectTemplate::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word objBitmap[GC_BITMAP_SIZE(ObjectTemplate)] = { 0 };
        Template::fillGCDescriptor(objBitmap);
        GC_set_bit(objBitmap, GC_WORD_OFFSET(ObjectTemplate, m_constructor));
        GC_set_bit(objBitmap, GC_WORD_OFFSET(ObjectTemplate, m_namedPropertyHandler));
        GC_set_bit(objBitmap, GC_WORD_OFFSET(ObjectTemplate, m_indexedPropertyHandler));
#if defined(ESCARGOT_V8_COMPAT)
        GC_set_bit(objBitmap, GC_WORD_OFFSET(ObjectTemplate, m_callHandler));
        GC_set_bit(objBitmap, GC_WORD_OFFSET(ObjectTemplate, m_access));
#endif
        descr = GC_make_descriptor(objBitmap, GC_WORD_LEN(ObjectTemplate));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

ObjectTemplate::ObjectTemplate(Optional<FunctionTemplate*> constructor)
    : m_constructor(constructor)
    , m_namedPropertyHandler(nullptr)
    , m_indexedPropertyHandler(nullptr)
{
}

#if defined(ESCARGOT_V8_COMPAT)
Object* ObjectTemplate::instantiateRemote(ExecutionState& state)
{
    RELEASE_ASSERT(m_access);
    return new AccessCheckedObject<ObjectWithPropertyHandler>(state, m_access.value());
}
#endif

Object* ObjectTemplate::instantiate(Context* ctx)
{
    if (!m_cachedObjectStructure.m_objectStructure) {
        if (m_constructor && m_constructor->isConstructor() && m_constructor->parent()) {
            // for inheritance, ObjectTemplate inherits its parent's AccessorProperties of InstanceTemplate
            addNativeDataAccessorProperties(m_constructor->parent()->instanceTemplate());
        }
        bool preferTransition = false;
#if defined(ESCARGOT_V8_COMPAT)
        preferTransition = m_namedPropertyHandler && m_namedPropertyHandler->m_interceptor;
#endif
        m_cachedObjectStructure = constructObjectStructure(ctx, nullptr, 0, preferTransition);
    }
    ObjectPropertyValueVector objectPropertyValues;
    constructObjectPropertyValues(ctx, nullptr, 0, objectPropertyValues);

    Object* result;
    Object* proto;

    if (m_constructor && m_constructor->isConstructor()) {
        FunctionObject* fn = m_constructor->instantiate(ctx)->asFunctionObject();
        proto = fn->uncheckedGetOwnDataProperty(ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 2).asPointerValue()->asObject();
    } else {
        proto = ctx->globalObject()->objectPrototype();
    }

    bool needsHandler = m_namedPropertyHandler || m_indexedPropertyHandler;
#if defined(ESCARGOT_V8_COMPAT)
    needsHandler |= m_callHandler.hasValue() || m_access.hasValue();
#endif
    if (needsHandler) {
#if defined(ESCARGOT_V8_COMPAT)
        if (m_access) {
            result = new AccessCheckedObject<ObjectWithPropertyHandler>(m_cachedObjectStructure.m_objectStructure, std::move(objectPropertyValues), proto, this);
        } else {
#endif
            result = new ObjectWithPropertyHandler(m_cachedObjectStructure.m_objectStructure, std::move(objectPropertyValues), proto, this);
#if defined(ESCARGOT_V8_COMPAT)
        }
#endif
    } else {
        result = new Object(m_cachedObjectStructure.m_objectStructure, std::move(objectPropertyValues), proto);
    }

#if defined(ESCARGOT_V8_COMPAT)
    // A code-like brand belongs to the constructor's instance template.
    // Other embedder fields and handlers imply a constructor in V8.
    bool codeLike = m_constructor ? m_constructor->instanceTemplate()->isCodeLike()
                                  : m_codeLike && (m_undetectable || needsHandler || instanceExtraData());
    if (m_undetectable || m_immutablePrototype || codeLike || m_namedPropertyHandler || m_indexedPropertyHandler) {
        auto* metadata = result->ensureRareData();
        metadata->m_isHTMLDDA = m_undetectable;
        metadata->m_isImmutablePrototype = m_immutablePrototype;
        metadata->m_isCodeLike = codeLike;
        metadata->m_hasNamedInterceptor = m_namedPropertyHandler != nullptr;
        metadata->m_hasIndexedInterceptor = m_indexedPropertyHandler != nullptr;
    }
#endif
    postProcessing(ctx, result);
    return result;
}

bool ObjectTemplate::installTo(Context* ctx, Object* target)
{
#if defined(ESCARGOT_V8_COMPAT)
    if (m_initializer)
        m_initializer->initialize(ctx, target);
#endif
    if (!m_properties.size()) {
        return true;
    }

    struct Sender {
        ObjectTemplate* self;
        Context* ctx;
        Object* target;
    } sender;

    sender.self = this;
    sender.ctx = ctx;
    sender.target = target;

    SandBox sb(ctx);
    auto result = sb.run([](ExecutionState& state, void* data) -> Value {
        Sender* sender = (Sender*)data;
        size_t propertyCount = sender->self->m_properties.size();
        auto properties = sender->self->m_properties;
        for (size_t i = 0; i < propertyCount; i++) {
            auto propertyNameValue = properties[i].first.toValue();
            ObjectStructurePropertyName name;

            if (propertyNameValue.isString()) {
                name = ObjectStructurePropertyName(AtomicString(state, propertyNameValue.asString()));
            } else {
                ASSERT(propertyNameValue.isSymbol());
                name = ObjectStructurePropertyName(propertyNameValue.asSymbol());
            }
            auto a = properties[i].second.presentAttributes();
            int attr = 0;

            if (a & ObjectStructurePropertyDescriptor::PresentAttribute::WritablePresent) {
                attr |= ObjectPropertyDescriptor::WritablePresent;
            }
            if (a & ObjectStructurePropertyDescriptor::PresentAttribute::EnumerablePresent) {
                attr |= ObjectPropertyDescriptor::EnumerablePresent;
            }
            if (a & ObjectStructurePropertyDescriptor::PresentAttribute::ConfigurablePresent) {
                attr |= ObjectPropertyDescriptor::ConfigurablePresent;
            }

            auto type = properties[i].second.propertyType();
            ObjectStructurePropertyDescriptor desc;
            if (type == Template::TemplatePropertyData::PropertyType::PropertyValueData) {
                sender->target->defineOwnPropertyThrowsException(state, name,
                                                                 ObjectPropertyDescriptor(properties[i].second.valueData(), (ObjectPropertyDescriptor::PresentAttribute)attr));
            } else if (type == Template::TemplatePropertyData::PropertyType::PropertyTemplateData) {
                sender->target->defineOwnPropertyThrowsException(state, name,
                                                                 ObjectPropertyDescriptor(properties[i].second.templateData()->instantiate(sender->ctx), (ObjectPropertyDescriptor::PresentAttribute)attr));
            } else if (type == Template::TemplatePropertyData::PropertyType::PropertyNativeAccessorData) {
                sender->target->defineNativeDataAccessorProperty(state, name, properties[i].second.nativeAccessorData(),
                                                                 Value(Value::FromPayload, (intptr_t)properties[i].second.nativeAccessorPrivateData()));
                if (properties[i].second.nativeAccessorData()->m_actsLikeJSGetterSetter) {
                    sender->target->markAsNonInlineCachable();
                }
            } else {
                ASSERT(type == Template::TemplatePropertyData::PropertyType::PropertyAccessorData);
                Value getter = properties[i].second.accessorData().m_getterTemplate ? properties[i].second.accessorData().m_getterTemplate->instantiate(sender->ctx) : Value(Value::EmptyValue);
                Value setter = properties[i].second.accessorData().m_setterTemplate ? properties[i].second.accessorData().m_setterTemplate->instantiate(sender->ctx) : Value(Value::EmptyValue);
                sender->target->defineOwnPropertyThrowsException(state, name, ObjectPropertyDescriptor(JSGetterSetter(getter, setter), (ObjectPropertyDescriptor::PresentAttribute)attr));
            }
        }

        return Value();
    },
                         &sender);

    return result.error.isEmpty();
}

#if defined(ESCARGOT_V8_COMPAT)
void ObjectTemplate::setInterceptor(const ObjectTemplatePropertyHandlerConfiguration& data, bool indexed)
{
    auto* handler = new ObjectTemplatePropertyHandlerData(data);
    handler->m_interceptor = true;
    if (indexed)
        m_indexedPropertyHandler = handler;
    else
        m_namedPropertyHandler = handler;
}
#endif

void ObjectTemplate::setNamedPropertyHandler(const ObjectTemplatePropertyHandlerConfiguration& data)
{
    ASSERT(!m_namedPropertyHandler);
    m_namedPropertyHandler = new ObjectTemplatePropertyHandlerData(data);
}

void ObjectTemplate::setIndexedPropertyHandler(const ObjectTemplatePropertyHandlerConfiguration& data)
{
    ASSERT(!m_indexedPropertyHandler);
    m_indexedPropertyHandler = new ObjectTemplatePropertyHandlerData(data);
}

void ObjectTemplate::removeNamedPropertyHandler()
{
    // just set nullptr here because property handler might be used in instantiated ObjectWithPropertyHandler
    ASSERT(!m_namedPropertyHandler);
    m_namedPropertyHandler = nullptr;
}

void ObjectTemplate::removeIndexedPropertyHandler()
{
    // just set nullptr here because property handler might be used in instantiated ObjectWithPropertyHandler
    ASSERT(!m_indexedPropertyHandler);
    m_indexedPropertyHandler = nullptr;
}
} // namespace Escargot

#endif // ENABLE_EXTENDED_API
