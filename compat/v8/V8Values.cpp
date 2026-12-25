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

using detail::evaluate;
using detail::evaluateBoolean;
using detail::evaluateLocal;
using Escargot::V8Operations;

bool Value::IsUint32() const
{
    if (!IsNumber())
        return false;
    double number = escargotValue()->asNumber();
    return !std::signbit(number) && number <= std::numeric_limits<uint32_t>::max()
        && std::trunc(number) == number;
}

bool Value::IsAsyncFunction() const
{
    return V8Operations::isAsyncFunction(escargotValue());
}

bool Value::IsGeneratorObject() const
{
    return V8Operations::isGeneratorObject(escargotValue());
}

bool Value::SameValue(Local<Value> other) const
{
    if (!IsNumber() || other.IsEmpty() || !other->IsNumber())
        return StrictEquals(other);
    double left = escargotValue()->asNumber();
    double right = other->escargotValue()->asNumber();
    if (left == right)
        return std::signbit(left) == std::signbit(right);
    return std::isnan(left) && std::isnan(right);
}

Maybe<bool> Value::InstanceOf(Local<Context> context, Local<Object> object) const
{
    return evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        return escargotValue()->instanceOf(state, object->escargotValue());
    });
}

MaybeLocal<Integer> Value::ToInteger(Local<Context> context) const
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        double n = escargotValue()->toInteger(state);
        return Escargot::ValueRef::create(n == 0 ? 0.0 : n);
    });
    if (!result)
        return {};
    auto* isolate = context->GetIsolate();
    if (result.value()->isInt32())
        return isolate->makeLocal<Int32>(result.value());
    return isolate->makeLocal<Integer>(result.value());
}

MaybeLocal<Int32> Value::ToInt32(Local<Context> context) const
{
    auto number = Int32Value(context);
    if (number.IsNothing())
        return {};
    return context->GetIsolate()->makeLocal<Int32>(Escargot::ValueRef::create(number.FromJust()));
}

MaybeLocal<Uint32> Value::ToUint32(Local<Context> context) const
{
    // V8 reuses a small integer handle even for negative input. Value()
    // supplies the unsigned view, while other operations see the original.
    if (escargotValue()->isInt32())
        return context->GetIsolate()->makeLocal<Uint32>(escargotValue());
    auto number = Uint32Value(context);
    if (number.IsNothing())
        return {};
    return context->GetIsolate()->makeLocal<Uint32>(Escargot::ValueRef::create(number.FromJust()));
}

MaybeLocal<Uint32> Value::ToArrayIndex(Local<Context> context) const
{
    auto result = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        auto index = escargotValue()->toString(state)->tryToUseAsIndexProperty(state);
        return index == Escargot::ValueRef::InvalidIndexPropertyValue
            ? Escargot::ValueRef::createUndefined()
            : Escargot::ValueRef::create(index);
    });
    if (!result || result.value()->isUndefined())
        return {};
    return context->GetIsolate()->makeLocal<Uint32>(result.value());
}

MaybeLocal<BigInt> Value::ToBigInt(Local<Context> context) const
{
    return evaluateLocal<BigInt>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::toBigInt(state, escargotValue());
    });
}

int64_t Integer::Value() const
{
    double value = escargotValue()->asNumber();
    if (value < -9223372036854775808.0 || value >= 9223372036854775808.0)
        return std::numeric_limits<int64_t>::min();
    return static_cast<int64_t>(value);
}

Int32* Int32::Cast(detail::PrimitiveCastInput* input)
{
    auto value = input->valueView();
    if (!value || !value.value()->IsInt32()) {
        detail::Failure::api("v8::Int32::Cast", "Value is not a 32-bit signed integer");
        return nullptr;
    }
    return value.value()->owner()->makeLocal<Int32>(value.value()->escargotValue()).get();
}

Uint32* Uint32::Cast(detail::PrimitiveCastInput* input)
{
    auto value = input->valueView();
    if (!value || !value.value()->IsUint32()) {
        detail::Failure::api("v8::Uint32::Cast", "Value is not a 32-bit unsigned integer");
        return nullptr;
    }
    return value.value()->owner()->makeLocal<Uint32>(value.value()->escargotValue()).get();
}

Local<Value> BooleanObject::New(Isolate* isolate, bool value)
{
    return Boolean::New(isolate, value)->ToObject(isolate->GetCurrentContext()).ToLocalChecked();
}

bool BooleanObject::ValueOf() const
{
    return escargotValue()->asBooleanObject()->primitiveValue();
}

Local<Value> NumberObject::New(Isolate* isolate, double value)
{
    return Number::New(isolate, value)->ToObject(isolate->GetCurrentContext()).ToLocalChecked();
}

double NumberObject::ValueOf() const
{
    return escargotValue()->asNumberObject()->primitiveValue();
}

Local<Value> BigIntObject::New(Isolate* isolate, int64_t value)
{
    return BigInt::New(isolate, value)->ToObject(isolate->GetCurrentContext()).ToLocalChecked();
}

Local<BigInt> BigIntObject::ValueOf() const
{
    return owner()->makeLocal<BigInt>(escargotValue()->asBigIntObject()->primitiveValue());
}

Local<Value> StringObject::New(Isolate* isolate, Local<String> value)
{
    return value->ToObject(isolate->GetCurrentContext()).ToLocalChecked();
}

Local<String> StringObject::ValueOf() const
{
    return owner()->makeLocal<String>(escargotValue()->asStringObject()->primitiveValue());
}

Local<Value> SymbolObject::New(Isolate* isolate, Local<Symbol> value)
{
    return value->ToObject(isolate->GetCurrentContext()).ToLocalChecked();
}

Local<Symbol> SymbolObject::ValueOf() const
{
    return owner()->makeLocal<Symbol>(escargotValue()->asSymbolObject()->primitiveValue());
}

MaybeLocal<String> Function::FunctionProtoToString(Local<Context> context)
{
    return evaluateLocal<String>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::functionToString(state, escargotValue());
    });
}

MaybeLocal<String> Value::ToDetailString(Local<Context> context) const
{
    return evaluateLocal<String>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::detailString(state, escargotValue());
    });
}

MaybeLocal<BigInt> BigInt::NewFromWords(Local<Context> context, int signBit, int wordCount, const uint64_t* words)
{
    return evaluateLocal<BigInt>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::bigIntFromWords(state, signBit, wordCount, words);
    });
}

int BigInt::WordCount() const
{
    return V8Operations::bigIntWordCount(escargotValue()->asBigInt());
}

void BigInt::ToWordsArray(int* signBit, int* wordCount, uint64_t* words) const
{
    V8Operations::bigIntToWords(escargotValue()->asBigInt(), signBit, wordCount, words);
}

uint32_t Value::GetHash() const
{
    return V8Operations::hash(escargotValue(), owner()->GetHashSeed());
}

MaybeLocal<Primitive> Value::ToPrimitive(Local<Context> context) const
{
    return evaluateLocal<Primitive>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::toPrimitive(state, escargotValue());
    });
}

MaybeLocal<Numeric> Value::ToNumeric(Local<Context> context) const
{
    return evaluateLocal<Numeric>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::toNumeric(state, escargotValue());
    });
}

} // namespace v8
