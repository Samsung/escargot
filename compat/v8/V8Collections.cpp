/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

namespace v8 {

using detail::evaluate;
using detail::evaluateBoolean;
using detail::evaluateLocal;
using Escargot::V8Operations;

Local<Map> Map::New(Isolate* isolate)
{
    return evaluateLocal<Map>(isolate->GetCurrentContext(), Escargot::MapObjectRef::create).FromMaybe({});
}

size_t Map::Size() const
{
    return escargotValue()->asMapObject()->size(nullptr);
}

void Map::Clear()
{
    evaluate(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
        escargotValue()->asMapObject()->clear(state);
        return Escargot::ValueRef::createUndefined();
    });
}

MaybeLocal<Value> Map::Get(Local<Context> context, Local<Value> key)
{
    return evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asMapObject()->get(state, key->escargotValue());
    });
}

MaybeLocal<Map> Map::Set(Local<Context> context, Local<Value> key, Local<Value> value)
{
    return evaluateLocal<Map>(context, [&](Escargot::ExecutionStateRef* state) {
        escargotValue()->asMapObject()->set(state, key->escargotValue(), value->escargotValue());
        return escargotValue();
    });
}

Maybe<bool> Map::Has(Local<Context> context, Local<Value> key)
{
    return evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asMapObject()->has(state, key->escargotValue());
    });
}

Maybe<bool> Map::Delete(Local<Context> context, Local<Value> key)
{
    return evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asMapObject()->deleteOperation(state, key->escargotValue());
    });
}

Local<Array> Map::AsArray() const
{
    return evaluateLocal<Array>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return V8Operations::collectionEntries(state, escargotValue()->asObject());
           })
        .FromMaybe({});
}

Local<Set> Set::New(Isolate* isolate)
{
    return evaluateLocal<Set>(isolate->GetCurrentContext(), Escargot::SetObjectRef::create).FromMaybe({});
}

size_t Set::Size() const
{
    return escargotValue()->asSetObject()->size(nullptr);
}

void Set::Clear()
{
    evaluate(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
        escargotValue()->asSetObject()->clear(state);
        return Escargot::ValueRef::createUndefined();
    });
}

MaybeLocal<Set> Set::Add(Local<Context> context, Local<Value> key)
{
    return evaluateLocal<Set>(context, [&](Escargot::ExecutionStateRef* state) {
        escargotValue()->asSetObject()->add(state, key->escargotValue());
        return escargotValue();
    });
}

Maybe<bool> Set::Has(Local<Context> context, Local<Value> key)
{
    return evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asSetObject()->has(state, key->escargotValue());
    });
}

Maybe<bool> Set::Delete(Local<Context> context, Local<Value> key)
{
    return evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->asSetObject()->deleteOperation(state, key->escargotValue());
    });
}

Local<Array> Set::AsArray() const
{
    return evaluateLocal<Array>(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return V8Operations::collectionEntries(state, escargotValue()->asObject());
           })
        .FromMaybe({});
}

Function* Function::Cast(v8::Value* value)
{
    if (value->IsProxy() && value->IsFunction())
        return value->owner()->makeLocal<Function>(value->escargotValue()).get();
    return static_cast<Function*>(value);
}

Proxy* Proxy::Cast(v8::Value* value)
{
    if (value->IsFunction() && value->IsProxy())
        return value->owner()->makeLocal<Proxy>(value->escargotValue()).get();
    return static_cast<Proxy*>(value);
}

MaybeLocal<Proxy> Proxy::New(Local<Context> context, Local<Object> target, Local<Object> handler)
{
    return evaluateLocal<Proxy>(context, [&](Escargot::ExecutionStateRef* state) {
        return Escargot::ProxyObjectRef::create(state, target->escargotValue()->asObject(), handler->escargotValue()->asObject());
    });
}

Local<Value> Proxy::GetTarget()
{
    if (IsRevoked())
        return Null(owner());
    return owner()->wrapValue(escargotValue()->asProxyObject()->target());
}

Local<Value> Proxy::GetHandler()
{
    if (IsRevoked())
        return Null(owner());
    return owner()->wrapValue(escargotValue()->asProxyObject()->handler());
}

bool Proxy::IsRevoked() const
{
    return escargotValue()->asProxyObject()->isRevoked();
}

void Proxy::Revoke()
{
    escargotValue()->asProxyObject()->revoke();
}

namespace {
using RegExpRef = Escargot::RegExpObjectRef;

constexpr struct {
    RegExp::Flags api;
    RegExpRef::RegExpObjectOption engine;
} regexpFlags[] = {
    { RegExp::kGlobal, RegExpRef::Global },
    { RegExp::kIgnoreCase, RegExpRef::IgnoreCase },
    { RegExp::kMultiline, RegExpRef::MultiLine },
    { RegExp::kSticky, RegExpRef::Sticky },
    { RegExp::kUnicode, RegExpRef::Unicode },
    { RegExp::kDotAll, RegExpRef::DotAll },
    { RegExp::kHasIndices, RegExpRef::HasIndices },
    { RegExp::kUnicodeSets, RegExpRef::UnicodeSets },
};
} // namespace

MaybeLocal<RegExp> RegExp::New(Local<Context> context, Local<String> pattern, Flags flags)
{
    return evaluateLocal<RegExp>(context, [&](Escargot::ExecutionStateRef* state) {
        int options = 0;
        int unknown = flags;
        for (const auto& flag : regexpFlags) {
            if (flags & flag.api) {
                options |= flag.engine;
                unknown &= ~flag.api;
            }
        }
        if (unknown || ((flags & kUnicode) && (flags & kUnicodeSets))) {
            state->throwException(Escargot::SyntaxErrorObjectRef::create(state,
                                                                         Escargot::StringRef::createFromASCII("Invalid regular expression flags")));
        }
        return RegExpRef::create(state, pattern->escargotValue(), static_cast<RegExpRef::RegExpObjectOption>(options));
    });
}

MaybeLocal<RegExp> RegExp::NewWithBacktrackLimit(Local<Context> context, Local<String> pattern,
                                                 Flags flags, uint32_t limit)
{
    Local<RegExp> regexp;
    if (!New(context, pattern, flags).ToLocal(&regexp))
        return {};
    V8Operations::setBacktrackLimit(regexp->escargotValue()->asRegExpObject(), limit);
    return regexp;
}

Local<String> RegExp::GetSource() const
{
    return owner()->makeLocal<String>(escargotValue()->asRegExpObject()->source());
}

RegExp::Flags RegExp::GetFlags() const
{
    auto options = escargotValue()->asRegExpObject()->option();
    int flags = kNone;
    for (const auto& flag : regexpFlags) {
        if (options & flag.engine)
            flags |= flag.api;
    }
    return static_cast<Flags>(flags);
}

MaybeLocal<Object> RegExp::Exec(Local<Context> context, Local<String> subject)
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::regExpExec(state, escargotValue()->asRegExpObject(), subject->escargotValue()->asString());
    });
    if (!result)
        return {};
    // V8 returns a nonempty Object handle containing JS null for a miss.
    if (result.value()->isNull())
        return owner()->makeLocal<Object>(result.value());
    return owner()->wrapValue(result.value()).As<Object>();
}

} // namespace v8
