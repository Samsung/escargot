/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef __EscargotObjectTemplateAccess__
#define __EscargotObjectTemplateAccess__

#include "api/internal/ValueAdapter.h"
#include "runtime/ErrorObject.h"
#include "runtime/VMInstance.h"

namespace Escargot {

// An access policy and the interceptors exposed to callers that do not
// have access to an object's ordinary properties.
class ObjectTemplateAccess : public gc {
public:
    using Handler = ObjectTemplatePropertyHandlerConfiguration;
    ObjectTemplateAccess(const Handler& named, const Handler& indexed)
        : m_named(named)
        , m_indexed(indexed)
    {
    }
    virtual bool check(ExecutionState& state, Object* object) = 0;
    virtual void reject(ExecutionState& state, Object* object) = 0;

    const Handler& handler(const ObjectPropertyName& key) const
    {
        static const Handler empty;
        if (key.isIndexString())
            return m_indexed;
        if (m_named.onlyInterceptStrings && key.toPlainValue().isSymbol())
            return empty;
        return m_named;
    }

    ObjectGetResult read(ExecutionState& state, Object* self, const ObjectPropertyName& key, const Value& receiver, bool own = false)
    {
        const auto& h = handler(key);
        auto* name = toRef(key.toPlainValue());
        if (h.getter) {
            auto result = h.getter(toRef(&state), toRef(self), toRef(receiver), h.data, name);
            if (result) {
                if (own && h.query) {
                    using Attr = ObjectTemplatePropertyAttribute;
                    auto attrs = h.query(toRef(&state), toRef(self), toRef(receiver), h.data, name);
                    return ObjectGetResult(toImpl(result.value()), attrs & Attr::PropertyAttributeWritable,
                                           attrs & Attr::PropertyAttributeEnumerable, attrs & Attr::PropertyAttributeConfigurable);
                }
                return ObjectGetResult(toImpl(result.value()), true, true, true);
            }
        }
        if (!own && key.toPlainValue() == Value(state.context()->vmInstance()->globalSymbols().toStringTag))
            return {};
        reject(state, self);
        return {};
    }

    ObjectHasPropertyResult has(ExecutionState& state, Object* self, const ObjectPropertyName& key)
    {
        const auto& h = handler(key);
        if (h.query) {
            auto attr = h.query(toRef(&state), toRef(self), toRef(self), h.data, toRef(key.toPlainValue()));
            if (attr & ObjectTemplatePropertyAttribute::PropertyAttributeExist)
                return ObjectGetResult(Value(), false, false, false);
            reject(state, self);
            return {};
        }
        return read(state, self, key, self, true);
    }

    bool define(ExecutionState& state, Object* self, const ObjectPropertyName& key, const ObjectPropertyDescriptor& desc)
    {
        const auto& h = handler(key);
        if (h.definer) {
            auto result = h.definer(toRef(&state), toRef(self), toRef(self), h.data, toRef(key.toPlainValue()), ObjectPropertyDescriptorRef((void*)&desc));
            if (result)
                return result.value()->toBoolean(toRef(&state));
        }
        reject(state, self);
        return false;
    }

    using Enumerator = bool (*)(ExecutionState&, Object*, const ObjectPropertyName&, const ObjectStructurePropertyDescriptor&, void*);
    void enumerate(ExecutionState& state, Object* self, Enumerator callback, void* data, bool skipSymbols)
    {
        for (auto* h : { &m_indexed, &m_named }) {
            if (!h->enumerator)
                continue;
            auto* keys = h->enumerator(toRef(&state), toRef(self), toRef(self), h->data);
            for (size_t i = 0; i < keys->size(); ++i) {
                auto* key = keys->at(i);
                if (skipSymbols && key->isSymbol())
                    continue;
                auto desc = ObjectStructurePropertyDescriptor::createDataDescriptor();
                if (!callback(state, self, ObjectPropertyName(state, toImpl(key)), desc, data))
                    return;
            }
        }
    }

private:
    Handler m_named;
    Handler m_indexed;
};

// The same virtual operations mediate access to global proxies and API
// objects. Never fall through to the backing properties after denial.
template <typename Base>
class AccessCheckedObject final : public Base {
    // Object::set and related implementations call other virtual operations
    // on the same receiver. Share the check for those internal steps only.
    // A JS call or reentry through the API creates a new execution state.
    class CheckedOperation {
    public:
        CheckedOperation(ExecutionState& state, Object* receiver)
            : m_state(state)
            , m_receiver(receiver)
            , m_parent(current())
        {
            current() = this;
        }
        ~CheckedOperation() { current() = m_parent; }

        static bool contains(ExecutionState& state, Object* receiver)
        {
            auto active = current();
            return active && &active->m_state == &state && active->m_receiver == receiver;
        }

    private:
        static Optional<CheckedOperation*>& current()
        {
            static thread_local Optional<CheckedOperation*> active;
            return active;
        }

        ExecutionState& m_state;
        Object* m_receiver;
        Optional<CheckedOperation*> m_parent;
    };

    Optional<ObjectTemplateAccess*> check(ExecutionState& state)
    {
        return CheckedOperation::contains(state, this) ? Optional<ObjectTemplateAccess*>() : Base::deniedAccess(state);
    }

public:
    using Base::Base;

    ObjectGetResult get(ExecutionState& state, const ObjectPropertyName& key, const Value& receiver) override
    {
        if (auto access = check(state))
            return access->read(state, this, key, receiver);
        CheckedOperation checked(state, this);
        return Base::get(state, key, receiver);
    }

    ObjectGetResult getOwnProperty(ExecutionState& state, const ObjectPropertyName& key) override
    {
        if (auto access = check(state))
            return access->read(state, this, key, this, true);
        CheckedOperation checked(state, this);
        return Base::getOwnProperty(state, key);
    }

    Value getOwnPropertyDescriptor(ExecutionState& state, const ObjectPropertyName& key) override
    {
        if (auto access = check(state)) {
            const auto& h = access->handler(key);
            if (h.descriptor) {
                auto result = h.descriptor(toRef(&state), toRef(static_cast<Object*>(this)), toRef(static_cast<Object*>(this)), h.data, toRef(key.toPlainValue()));
                if (result)
                    return toImpl(result.value());
            }
            // A missing descriptor interceptor falls back to the checked
            // own-property lookup, including any getter interceptor.
            return Object::getOwnPropertyDescriptor(state, key);
        }
        CheckedOperation checked(state, this);
        return Base::getOwnPropertyDescriptor(state, key);
    }

    ObjectHasPropertyResult hasProperty(ExecutionState& state, const ObjectPropertyName& key) override
    {
        if (auto access = check(state))
            return access->has(state, this, key);
        CheckedOperation checked(state, this);
        return Base::hasProperty(state, key);
    }

    bool hasOwnProperty(ExecutionState& state, const ObjectPropertyName& key) override
    {
        if (auto access = check(state))
            return access->has(state, this, key).hasProperty();
        CheckedOperation checked(state, this);
        return Base::hasOwnProperty(state, key);
    }

    bool defineOwnProperty(ExecutionState& state, const ObjectPropertyName& key, const ObjectPropertyDescriptor& desc) override
    {
        // Reflect.set may reach the receiver's DefineOwnProperty after
        // walking the prototype chain. Authorize creation on that receiver.
        bool create = state.isNativeFunctionObjectExecutionContext() && desc.isDataWritableEnumerableConfigurable();
        if (auto access = create ? Base::deniedAccess(state) : check(state))
            return access->define(state, this, key, desc);
        CheckedOperation checked(state, this);
        return Base::defineOwnProperty(state, key, desc);
    }

    bool set(ExecutionState& state, const ObjectPropertyName& key, const Value& value, const Value& receiver) override
    {
        if (auto access = check(state)) {
            const auto& h = access->handler(key);
            auto* self = static_cast<Object*>(this);
            if (h.setter) {
                auto result = h.setter(toRef(&state), toRef(self), toRef(receiver), h.data, toRef(key.toPlainValue()), toRef(value));
                if (result)
                    return result.value()->toBoolean(toRef(&state));
            }
            if (h.getter && h.getter(toRef(&state), toRef(self), toRef(receiver), h.data, toRef(key.toPlainValue())))
                return false;
            access->reject(state, this);
            return false;
        }
        CheckedOperation checked(state, this);
        return Base::set(state, key, value, receiver);
    }

    bool deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& key) override
    {
        if (auto access = check(state)) {
            const auto& h = access->handler(key);
            auto* self = static_cast<Object*>(this);
            if (h.deleter) {
                auto result = h.deleter(toRef(&state), toRef(self), toRef(self), h.data, toRef(key.toPlainValue()));
                if (result)
                    return result.value()->toBoolean(toRef(&state));
            }
            access->reject(state, this);
            return false;
        }
        CheckedOperation checked(state, this);
        return Base::deleteOwnProperty(state, key);
    }

    Value getPrototype(ExecutionState& state) override
    {
        return check(state) ? Value(Value::Null) : Base::getPrototype(state);
    }

    Object* getPrototypeObject(ExecutionState& state) override
    {
        return check(state) ? nullptr : Base::getPrototypeObject(state);
    }

    bool setPrototype(ExecutionState& state, const Value& prototype) override
    {
        if (auto access = check(state)) {
            access->reject(state, this);
            return false;
        }
        CheckedOperation checked(state, this);
        return Base::setPrototype(state, prototype);
    }

    void enumeration(ExecutionState& state, ObjectTemplateAccess::Enumerator callback, void* data, bool skipSymbols) override
    {
        if (auto access = check(state))
            return access->enumerate(state, this, callback, data, skipSymbols);
        Base::enumeration(state, callback, data, skipSymbols);
    }

    bool hasOwnEnumeration() const override { return true; }
    bool canUseOwnPropertyKeysFastPath() override { return true; }

    Object::OwnPropertyKeyVector ownPropertyKeys(ExecutionState& state) override
    {
        return Object::ownPropertyKeys(state);
    }

    bool isExtensible(ExecutionState& state) override
    {
        return check(state) || Base::isExtensible(state);
    }

    bool preventExtensions(ExecutionState& state) override
    {
        if (auto access = check(state)) {
            access->reject(state, this);
            return false;
        }
        CheckedOperation checked(state, this);
        return Base::preventExtensions(state);
    }
};

} // namespace Escargot

#endif
