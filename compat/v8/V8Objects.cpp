/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

#include <cmath>
#include <limits>

namespace v8 {

using Escargot::V8Operations;

using Flag = V8Operations::TemplateFlag;
using Search = V8Operations::PropertySearch;
using Info = V8Operations::PropertyInfo;

void TypecheckWitness::Update(Local<Value> baseline)
{
    m_shape.reset(baseline.IsEmpty() ? nullptr : V8Operations::captureShape(baseline->escargotValue()));
}

bool TypecheckWitness::Matches(Local<Value> candidate) const
{
    return m_shape.get() && !candidate.IsEmpty() && V8Operations::matchesShape(m_shape.get(), candidate->escargotValue());
}

Local<DictionaryTemplate> DictionaryTemplate::New(Isolate* isolate, MemorySpan<const std::string_view> names)
{
    auto* keys = Escargot::ValueVectorRef::create(names.size());
    for (size_t i = 0; i < names.size(); ++i) {
        const auto key = names[i];
        keys->set(i, key.empty() ? Escargot::StringRef::emptyString() : Escargot::StringRef::createFromLatin1(reinterpret_cast<const unsigned char*>(key.data()), key.size()));
    }
    return isolate->adoptLocal(new DictionaryTemplate(keys));
}

Local<Object> DictionaryTemplate::NewInstance(Local<Context> context, MemorySpan<MaybeLocal<Value>> values)
{
    if (values.size() != m_names.get()->size() || context.IsEmpty())
        return {};
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Escargot::ValueVectorRef* keys, MemorySpan<MaybeLocal<Value>> entries) -> Escargot::ValueRef* {
            auto* object = Escargot::ObjectRef::create(state);
            for (size_t i = 0; i < entries.size(); ++i) {
                Local<Value> value;
                if (entries[i].ToLocal(&value))
                    object->defineDataProperty(state, keys->at(i), value->escargotValue(), true, true, true);
            }
            return object;
        },
        m_names.get(), values);
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    return context->GetIsolate()->makeLocal<Object>(result.result->asObject());
}

void ObjectTemplate::MarkAsUndetectable() { V8Operations::setTemplateFlag(escargotObjectTemplate(), Flag::Undetectable); }
void ObjectTemplate::SetImmutableProto() { V8Operations::setTemplateFlag(escargotObjectTemplate(), Flag::ImmutablePrototype); }
bool ObjectTemplate::IsImmutableProto() const { return V8Operations::hasTemplateFlag(escargotObjectTemplate(), Flag::ImmutablePrototype); }
void ObjectTemplate::SetCodeLike() { V8Operations::setTemplateFlag(escargotObjectTemplate(), Flag::CodeLike); }
bool ObjectTemplate::IsCodeLike() const { return V8Operations::hasTemplateFlag(escargotObjectTemplate(), Flag::CodeLike); }

bool Object::HasIndexedLookupInterceptor() const { return V8Operations::hasFlag(escargotValue()->asObject(), Flag::IndexedInterceptor); }
bool Object::HasNamedLookupInterceptor() const { return V8Operations::hasFlag(escargotValue()->asObject(), Flag::NamedInterceptor); }
bool Object::IsUndetectable() const { return V8Operations::hasFlag(escargotValue()->asObject(), Flag::Undetectable); }
bool Object::IsCodeLike(Isolate*) const { return V8Operations::hasFlag(escargotValue()->asObject(), Flag::CodeLike); }

MaybeLocal<Context> Object::GetCreationContext(Isolate* isolate)
{
    return isolate == owner() ? GetCreationContext() : MaybeLocal<Context>();
}

Local<Context> Object::GetCreationContextChecked() { return GetCreationContext().ToLocalChecked(); }
Local<Context> Object::GetCreationContextChecked(Isolate* isolate) { return GetCreationContext(isolate).ToLocalChecked(); }
Local<Context> Object::CreationContext() { return GetCreationContext().FromMaybe({}); }

Local<Context> Object::CreationContext(const PersistentBase<Object>& object)
{
    return object.m_value->CreationContext();
}

MaybeLocal<Context> Object::GetCreationContext(const PersistentBase<Object>& object)
{
    return object.m_value->GetCreationContext();
}

MaybeLocal<Context> Object::GetCreationContext(Isolate* isolate, const PersistentBase<Object>& object)
{
    return object.m_value->GetCreationContext(isolate);
}

Isolate* Object::GetIsolate(const TracedReference<Object>& object)
{
    return object.m_value->owner();
}

int Object::InternalFieldCount(const PersistentBase<Object>& object)
{
    return object.m_value->InternalFieldCount();
}

int Object::InternalFieldCount(const BasicTracedReference<Object>& object)
{
    return static_cast<Object*>(object.m_value.get())->InternalFieldCount();
}

void* Object::GetAlignedPointerFromInternalField(const PersistentBase<Object>& object, int index)
{
    return object.m_value->GetAlignedPointerFromInternalField(index);
}

void* Object::GetAlignedPointerFromInternalField(const BasicTracedReference<Object>& object, int index)
{
    return static_cast<Object*>(object.m_value.get())->GetAlignedPointerFromInternalField(index);
}

Local<String> Object::GetConstructorName()
{
    return detail::evaluateLocal<String>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return V8Operations::constructorName(state, escargotValue()->asObject());
           })
        .FromMaybe({});
}

MaybeLocal<String> Object::ObjectProtoToString(Local<Context> context)
{
    return detail::evaluateLocal<String>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::objectToString(state, escargotValue()->asObject());
    });
}

Maybe<bool> Object::CreateDataProperty(Local<Context> context, Local<Name> key, Local<Value> value)
{
    return DefineOwnProperty(context, key, value);
}

Maybe<bool> Object::CreateDataProperty(Local<Context> context, uint32_t index, Local<Value> value)
{
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asObject()->defineDataProperty(state, Escargot::ValueRef::create(index),
                                                               value->escargotValue(), true, true, true);
    });
}

Maybe<bool> Object::DefineProperty(Local<Context> context, Local<Name> key, PropertyDescriptor& descriptor)
{
    using Native = Escargot::ObjectRef;
    int attributes = 0;
    if (descriptor.has_writable())
        attributes |= descriptor.writable() ? Native::WritablePresent : Native::NonWritablePresent;
    if (descriptor.has_enumerable())
        attributes |= descriptor.enumerable() ? Native::EnumerablePresent : Native::NonEnumerablePresent;
    if (descriptor.has_configurable())
        attributes |= descriptor.configurable() ? Native::ConfigurablePresent : Native::NonConfigurablePresent;
    auto optional = [](Local<Value> value) -> Escargot::OptionalRef<Escargot::ValueRef> {
        return value.IsEmpty() ? nullptr : value->escargotValue();
    };
    for (auto handler : { descriptor.get(), descriptor.set() }) {
        if (!handler.IsEmpty() && !handler->IsUndefined() && !handler->IsFunction()) {
            owner()->ThrowException(Exception::TypeError(String::NewFromUtf8Literal(owner(), "Invalid accessor")));
            return {};
        }
    }
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::defineProperty(state, escargotValue()->asObject(), key->escargotValue(), attributes,
                                            optional(descriptor.value()), optional(descriptor.get()), optional(descriptor.set()));
    });
}

Maybe<bool> Object::SetIntegrityLevel(Local<Context> context, IntegrityLevel level)
{
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asObject()->setIntegrityLevel(state, level == IntegrityLevel::kSealed);
    });
}

static Maybe<bool> hasReal(Object* object, Local<Context> context, Escargot::ValueRef* key, bool callback)
{
    return detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        Info info;
        V8Operations::realProperty(state, object->escargotValue()->asObject(), key, Search::Own, false, info);
        return callback ? info.callback : info.present;
    });
}

Maybe<bool> Object::HasRealNamedProperty(Local<Context> context, Local<Name> key)
{
    return hasReal(this, context, key->escargotValue(), false);
}

Maybe<bool> Object::HasRealNamedCallbackProperty(Local<Context> context, Local<Name> key)
{
    return hasReal(this, context, key->escargotValue(), true);
}

Maybe<bool> Object::HasRealIndexedProperty(Local<Context> context, uint32_t index)
{
    return hasReal(this, context, Escargot::ValueRef::create(index), false);
}

static MaybeLocal<Value> readReal(Object* object, Local<Context> context, Local<Name> key, Search search)
{
    Info info;
    auto result = detail::evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::realProperty(state, object->escargotValue()->asObject(), key->escargotValue(), search, true, info);
    });
    if (!result || !info.present)
        return {};
    return context->GetIsolate()->wrapValue(result.value());
}

MaybeLocal<Value> Object::GetRealNamedProperty(Local<Context> context, Local<Name> key)
{
    return readReal(this, context, key, Search::Chain);
}

MaybeLocal<Value> Object::GetRealNamedPropertyInPrototypeChain(Local<Context> context, Local<Name> key)
{
    return readReal(this, context, key, Search::Prototype);
}

static Maybe<PropertyAttribute> realAttributes(Object* object, Local<Context> context, Local<Name> key, Search search)
{
    Info info;
    auto result = detail::evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::realProperty(state, object->escargotValue()->asObject(), key->escargotValue(), search, false, info);
    });
    if (!result || !info.present)
        return {};
    return Just(static_cast<PropertyAttribute>((info.readOnly ? ReadOnly : None)
                                               | (info.dontEnum ? DontEnum : None)
                                               | (info.dontDelete ? DontDelete : None)));
}

Maybe<PropertyAttribute> Object::GetRealNamedPropertyAttributes(Local<Context> context, Local<Name> key)
{
    return realAttributes(this, context, key, Search::Chain);
}

Maybe<PropertyAttribute> Object::GetRealNamedPropertyAttributesInPrototypeChain(Local<Context> context, Local<Name> key)
{
    return realAttributes(this, context, key, Search::Prototype);
}

MaybeLocal<Value> Object::CallAsConstructor(Local<Context> context, int argc, Local<Value> argv[])
{
    if (!IsConstructor()) {
        owner()->ThrowException(Exception::TypeError(String::NewFromUtf8Literal(owner(), "Value is not a constructor")));
        return {};
    }
    if (argc < 0 || (argc && !argv))
        return {};
    std::vector<Escargot::ValueRef*> arguments;
    arguments.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i)
        arguments.push_back(argv[i].IsEmpty() ? Escargot::ValueRef::createUndefined() : argv[i]->escargotValue());
    return detail::evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->construct(state, arguments.size(), arguments.data());
    });
}

Local<Object> Object::FindInstanceInPrototypeChain(Local<FunctionTemplate> type)
{
    Local<Object> current(this);
    while (!current.IsEmpty() && !current->IsProxy()) {
        if (type->HasInstance(current))
            return current;
        auto next = current->GetPrototype();
        if (next.IsEmpty() || !next->IsObject())
            break;
        current = next.As<Object>();
    }
    return {};
}

Local<Value> Object::GetPrototypeV2()
{
    return detail::evaluateLocal<Value>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return escargotValue()->asObject()->getPrototype(state);
           })
        .FromMaybe({});
}

Maybe<bool> Object::SetPrototypeV2(Local<Context> context, Local<Value> prototype)
{
    return SetPrototype(context, prototype);
}

void Object::SetAlignedPointerInInternalFields(int count, int indices[], void* values[])
{
    for (int i = 0; i < count; ++i)
        SetAlignedPointerInInternalField(indices[i], values[i]);
}

void Object::SetAccessorProperty(Local<Name> name, Local<Function> getter, Local<Function> setter,
                                 PropertyAttribute attributes, AccessControl)
{
    PropertyDescriptor descriptor{ Local<Value>(getter), Local<Value>(setter) };
    descriptor.set_enumerable(!(attributes & DontEnum));
    descriptor.set_configurable(!(attributes & DontDelete));
    DefineProperty(owner()->GetCurrentContext(), name, descriptor);
}

MaybeLocal<Value> Date::Parse(Local<Context> context, Local<String> date)
{
    return detail::evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
        auto* result = Escargot::DateObjectRef::create(state);
        result->setTimeValue(state, date->escargotValue());
        return result;
    });
}

Local<String> Date::ToISOString() const
{
    if (std::isnan(ValueOf()))
        return String::NewFromUtf8Literal(owner(), "Invalid Date");
    return detail::evaluateLocal<String>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return V8Operations::isoString(state, escargotValue()->asDateObject());
           })
        .FromMaybe({});
}

Local<String> Date::ToUTCString() const
{
    return detail::evaluateLocal<String>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return escargotValue()->asDateObject()->toUTCString(state);
           })
        .FromMaybe({});
}

MaybeLocal<Array> Array::New(Local<Context> context, size_t length, std::function<MaybeLocal<Value>()> nextValue)
{
    if (length > std::numeric_limits<uint32_t>::max() || (!nextValue && length))
        return {};
    bool failed = false;
    auto result = detail::evaluate(context, [&](Escargot::ExecutionStateRef* state) -> Escargot::ValueRef* {
        auto* array = Escargot::ArrayObjectRef::create(state, length);
        for (uint32_t i = 0; i < length; ++i) {
            HandleScope scope(context->GetIsolate());
            Local<Value> value;
            if (!nextValue().ToLocal(&value)) {
                failed = true;
                break;
            }
            array->defineDataProperty(state, Escargot::ValueRef::create(i), value->escargotValue(), true, true, true);
        }
        return array;
    });
    if (failed || !result)
        return {};
    return context->GetIsolate()->wrapValue(result.value()).As<Array>();
}

Maybe<void> Array::Iterate(Local<Context> context, IterationCallback callback, void* data)
{
    if (!callback)
        return {};
    auto result = detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        auto* object = escargotValue()->asArrayObject();
        auto length = object->length(state);
        for (uint32_t i = 0; i < length; ++i) {
            auto* element = object->getIndexedProperty(state, Escargot::ValueRef::create(i));
            HandleScope scope(owner());
            auto action = callback(i, owner()->wrapValue(element), data);
            if (action != CallbackResult::kContinue)
                return action == CallbackResult::kBreak;
        }
        return true;
    });
    return result.FromMaybe(false) ? JustVoid() : Nothing<void>();
}

MaybeLocal<Array> Object::PreviewEntries(bool* isKeyValue)
{
    if (!isKeyValue || !(IsMap() || IsSet() || IsWeakMap() || IsWeakSet() || IsMapIterator() || IsSetIterator()))
        return {};
    return detail::evaluateLocal<Array>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::previewEntries(state, escargotValue()->asObject(), *isKeyValue);
    });
}

Local<Object> Object::Clone()
{
    if (IsProxy() || IsCallable() || HasNamedLookupInterceptor() || HasIndexedLookupInterceptor())
        return {};
    return detail::evaluateLocal<Object>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return V8Operations::cloneObject(state, escargotValue()->asObject());
           })
        .FromMaybe({});
}

void* Object::GetAlignedPointerFromEmbedderDataInCreationContext(int index)
{
    return GetAlignedPointerFromEmbedderDataInCreationContext(owner(), index);
}

void* Object::GetAlignedPointerFromEmbedderDataInCreationContext(Isolate* isolate, int index)
{
    if (owner() != isolate)
        return nullptr;
    HandleScope handles(isolate);
    Local<Context> context;
    if (!GetCreationContext(isolate).ToLocal(&context))
        return nullptr;
    return context->GetAlignedPointerFromEmbedderData(index);
}

uint32_t Context::GetNumberOfEmbedderDataFields() const
{
    return V8Operations::contextSlotCount(escargotContext());
}

Local<Value> Context::GetEmbedderData(int index)
{
    if (index < 0)
        return {};
    return m_isolate->wrapValue(V8Operations::contextSlot(escargotContext(), index));
}

void Context::SetEmbedderData(int index, Local<Value> value)
{
    if (index < 0 || value.IsEmpty() || value->owner() != m_isolate)
        return;
    V8Operations::setContextSlot(escargotContext(), index, value->escargotValue(), nullptr);
}

void* Context::GetAlignedPointerFromEmbedderData(int index)
{
    return GetAlignedPointerFromEmbedderData(m_isolate, index);
}

void* Context::GetAlignedPointerFromEmbedderData(Isolate* isolate, int index)
{
    if (isolate != m_isolate || index < 0)
        return nullptr;
    return V8Operations::contextPointer(escargotContext(), index).get();
}

void Context::SetAlignedPointerInEmbedderData(int index, void* value)
{
    if (index < 0 || (reinterpret_cast<uintptr_t>(value) & 1))
        return;
    V8Operations::setContextSlot(escargotContext(), index, Escargot::ValueRef::createUndefined(), value);
}

Local<Object> Context::GetExtrasBindingObject()
{
    return detail::evaluateLocal<Object>(Local<Context>(this), V8Operations::extrasBindingObject).FromMaybe({});
}

Local<Value> Isolate::GetContinuationPreservedEmbedderData()
{
    return wrapValue(V8Operations::continuationData(escargotVM()));
}

void Isolate::SetContinuationPreservedEmbedderData(Local<Value> data)
{
    if (!data.IsEmpty() && data->owner() == this)
        V8Operations::setContinuationData(escargotVM(), data->escargotValue());
}

} // namespace v8
