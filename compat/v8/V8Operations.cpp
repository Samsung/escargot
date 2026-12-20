/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "Escargot.h"
#include "V8Operations.h"
#include "parser/CodeBlock.h"
#include "runtime/Context.h"
#include "runtime/GlobalObject.h"
#include "runtime/VMInstance.h"
#include "runtime/ProxyObject.h"
#include "runtime/ArrayObject.h"
#include "runtime/ArrayBufferObject.h"
#include "runtime/KeyedCollectionHashIndex.h"
#include "runtime/MapObject.h"
#include "runtime/SetObject.h"
#include "runtime/RopeString.h"
#include "runtime/RegExpObject.h"
#include "runtime/TypedArrayObject.h"
#include "runtime/NativeFunctionObject.h"
#include "runtime/ScriptFunctionObject.h"
#include "runtime/BigInt.h"
#include "runtime/ErrorObject.h"
#include "api/internal/ValueAdapter.h"

namespace Escargot {

bool V8Operations::isAsyncFunction(ValueRef* value)
{
    auto v = toImpl(value);
    return v.isPointerValue() && v.asPointerValue()->isScriptFunctionObject()
        && v.asPointerValue()->asScriptFunctionObject()->interpretedCodeBlock()->isAsync();
}

bool V8Operations::isGeneratorObject(ValueRef* value)
{
    auto v = toImpl(value);
    return v.isPointerValue() && (v.asPointerValue()->isGeneratorObject() || v.asPointerValue()->isAsyncGeneratorObject());
}

BigIntRef* V8Operations::toBigInt(ExecutionStateRef* state, ValueRef* value)
{
    return toRef(toImpl(value).toBigInt(*toImpl(state)));
}

StringRef* V8Operations::functionToString(ExecutionStateRef* state, ValueRef* function)
{
    return toRef(FunctionObject::functionToString(*toImpl(state), toImpl(function)).asString());
}

// Diagnostic formatting must not invoke getters, interceptors or proxy traps.
static Value dataProperty(ExecutionState& state, Object* object, const ObjectPropertyName& name)
{
    Optional<Object*> current = object;
    while (current && !current.value()->isProxyObject()) {
        auto* holder = current.value();
        auto result = holder->Object::getOwnProperty(state, name);
        if (result.hasValue()) {
            if (!result.isDataProperty() || result.isDataAccessorProperty()) {
                return Value();
            }
            return result.value(state, holder);
        }
        current = holder->rawInternalPrototypeObject();
    }
    return Value();
}

static String* errorDetail(ExecutionState& state, Object* object)
{
    auto& names = state.context()->staticStrings();
    Value name = dataProperty(state, object, names.name);
    Value message = dataProperty(state, object, names.message);
    String* type = name.isString() ? name.asString() : String::fromASCII("Error");
    if (!message.isString() || !message.asString()->length()) {
        return type;
    }
    if (!type->length()) {
        return message.asString();
    }
    StringBuilder builder;
    builder.appendString(type);
    builder.appendString(": ");
    builder.appendString(message.asString());
    return builder.finalize(&state);
}

static String* objectTag(ExecutionState& state, Object* object)
{
    Value tag = dataProperty(state, object, state.context()->vmInstance()->globalSymbols().toStringTag);
    if (tag.isString()) {
        return tag.asString();
    }
    if (object->isTypedArrayObject()) {
        return object->asTypedArrayObject()->typedArrayName(state);
    }
    if (object->isArgumentsObject()) {
        return String::fromASCII("Arguments");
    }
    if (object->isArrayObject()) {
        return String::fromASCII("Array");
    }
    if (object->isDateObject()) {
        return String::fromASCII("Date");
    }
    if (object->isRegExpObject()) {
        return String::fromASCII("RegExp");
    }
    if (object->isBooleanObject()) {
        return String::fromASCII("Boolean");
    }
    if (object->isNumberObject()) {
        return String::fromASCII("Number");
    }
    if (object->isStringObject()) {
        return String::fromASCII("String");
    }
    return String::fromASCII("Object");
}

StringRef* V8Operations::detailString(ExecutionStateRef* state, ValueRef* value)
{
    if (value->isSymbol()) {
        return value->asSymbol()->symbolDescriptiveString();
    }
    if (!value->isObject()) {
        return value->toString(state);
    }
    auto& exec = *toImpl(state);
    Object* object = toImpl(value).asObject();
    while (object->isProxyObject()) {
        auto* proxy = object->asProxyObject();
        if (!proxy->target()) {
            return toRef(String::fromASCII("null"));
        }
        object = proxy->target();
    }
    StringBuilder builder;
    if (object->isCallable()) {
        String* source = FunctionObject::functionToString(exec, object).asString();
        if (source->length() <= 128) {
            return toRef(source);
        }
        builder.appendString(source->substring(0, 111));
        builder.appendString("...<omitted>...");
        builder.appendString(source->substring(source->length() - 2, source->length()));
        return toRef(builder.finalize(&exec));
    }
    if (object->isErrorObject()) {
        return toRef(errorDetail(exec, object));
    }

    auto& names = exec.context()->staticStrings();
    Value method = dataProperty(exec, object, names.toString);
    // Escargot keeps a separate intrinsic for Object.prototype.toString.
    auto* intrinsic = exec.context()->globalObject()->objectPrototypeToString()->asNativeFunctionObject()->nativeCodeBlock();
    if (method.isFunctionObject() && method.asFunctionObject()->isNativeFunctionObject()
        && method.asFunctionObject()->asNativeFunctionObject()->nativeCodeBlock()->nativeFunction() == intrinsic->nativeFunction()) {
        Value ctor = dataProperty(exec, object, names.constructor);
        if (ctor.isFunctionObject()) {
            String* name = ctor.asFunctionObject()->codeBlock()->functionName().string();
            if (name->length()) {
                builder.appendString("#<");
                builder.appendString(name);
                builder.appendChar('>');
                return toRef(builder.finalize(&exec));
            }
        }
    }
    builder.appendString("[object ");
    builder.appendString(objectTag(exec, object));
    builder.appendChar(']');
    return toRef(builder.finalize(&exec));
}

BigIntRef* V8Operations::bigIntFromWords(ExecutionStateRef* state, int signBit, int wordCount, const uint64_t* words)
{
    if (wordCount < 0 || static_cast<uint32_t>(wordCount) > BigInt::maxBitLength / 64 || (wordCount && !words)) {
        ErrorObject::throwBuiltinError(*toImpl(state), ErrorCode::RangeError, ErrorObject::Messages::BigIntTooLarge);
    }
    while (wordCount && !words[wordCount - 1]) {
        --wordCount;
    }
    auto* value = new BigInt(uint64_t(0));
    if (!wordCount) {
        return toRef(value);
    }

    // V8 exposes little-endian 64-bit words. libbf uses a normalized
    // significand with 32- or 64-bit limbs independent of host byte order.
    auto* number = value->bf();
    constexpr int limbsPerWord = 64 / LIMB_BITS;
    if (bf_resize(number, wordCount * limbsPerWord) < 0) {
        BigInt::throwBFException(*toImpl(state), BF_ST_MEM_ERROR);
    }
    for (int i = 0; i < wordCount; ++i) {
        for (int j = 0; j < limbsPerWord; ++j) {
            number->tab[i * limbsPerWord + j] = static_cast<limb_t>(words[i] >> (j * LIMB_BITS));
        }
    }
    number->sign = signBit != 0;
    number->expn = wordCount * 64;
    int status = bf_normalize_and_round(number, BF_PREC_INF, BF_RNDZ);
    if (status) {
        BigInt::throwBFException(*toImpl(state), status);
    }
    return toRef(value);
}

int V8Operations::bigIntWordCount(BigIntRef* value)
{
    auto* number = toImpl(value)->bf();
    return bf_is_zero(number) ? 0 : static_cast<int>((number->expn + 63) / 64);
}

static limb_t readLimb(const bf_t* number, int64_t bit)
{
    // A power of two can have just one stored limb, even if its low
    // zero words occupy most of the exported integer.
    if (bit <= -LIMB_BITS) {
        return 0;
    }
    if (bit < 0) {
        return number->tab[0] << -bit;
    }
    size_t index = static_cast<size_t>(bit / LIMB_BITS);
    if (index >= number->len) {
        return 0;
    }
    int shift = static_cast<int>(bit % LIMB_BITS);
    limb_t result = number->tab[index] >> shift;
    if (shift && index + 1 < number->len) {
        result |= number->tab[index + 1] << (LIMB_BITS - shift);
    }
    return result;
}

void V8Operations::bigIntToWords(BigIntRef* value, int* signBit, int* wordCount, uint64_t* words)
{
    int capacity = *wordCount;
    *wordCount = bigIntWordCount(value);
    *signBit = *wordCount && toImpl(value)->isNegative();
    if (!*wordCount || !words) {
        return;
    }
    auto* number = toImpl(value)->bf();
    int64_t offset = static_cast<int64_t>(number->len) * LIMB_BITS - number->expn;
    for (int i = 0; i < *wordCount && i < capacity; ++i) {
        uint64_t word = 0;
        for (int j = 0; j < 64; j += LIMB_BITS) {
            word |= static_cast<uint64_t>(readLimb(number, offset + j)) << j;
        }
        words[i] = word;
        offset += 64;
    }
}

ArrayObjectRef* V8Operations::collectionEntries(ExecutionStateRef* state, ObjectRef* collection)
{
    auto* object = toImpl(collection);
    if (object->isSetObject()) {
        return toRef(SetObject::createDenseArrayCopy(*toImpl(state), object->asSetObject()));
    }
    auto* map = object->asMapObject();
    ValueVector entries;
    entries.reserve(map->size() * 2);
    const auto& storage = map->storage();
    for (size_t i = 0; i < storage.size(); ++i) {
        Value key = storage[i].first;
        if (!key.isEmpty()) {
            entries.pushBack(key);
            entries.pushBack(storage[i].second);
        }
    }
    return toRef(new ArrayObject(*toImpl(state), entries.data(), entries.size()));
}

ValueRef* V8Operations::regExpExec(ExecutionStateRef* state, RegExpObjectRef* regexp, StringRef* subject)
{
    auto& exec = *toImpl(state);
    auto* receiver = toImpl(regexp);
    Value method = receiver->get(exec, exec.context()->staticStrings().exec).value(exec, receiver);
    if (!method.isCallable()) {
        method = exec.context()->globalObject()->regexpExecMethod();
    }
    Value arg = toImpl(subject);
    auto result = Object::call(exec, method, receiver, 1, &arg);
    if (!result.isObject() && !result.isNull()) {
        ErrorObject::throwBuiltinError(exec, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ThisNotObject);
    }
    return toRef(result);
}

StringRef* V8Operations::concat(StringRef* left, StringRef* right)
{
    return toRef(RopeString::createRopeString(toImpl(left), toImpl(right)));
}

bool V8Operations::canReplaceBuffer(StringRef* string)
{
    return toImpl(string)->canReplaceBuffer();
}

bool V8Operations::replaceBuffer(StringRef* string, const void* data, size_t size, bool oneByte)
{
    return toImpl(string)->replaceBuffer(data, size, oneByte);
}

uint32_t V8Operations::hash(ValueRef* value)
{
    uint32_t hash = static_cast<uint32_t>(keyedCollectionHash(toImpl(value))) & 0x3fffffff;
    return hash ? hash : 1;
}

ValueRef* V8Operations::toPrimitive(ExecutionStateRef* state, ValueRef* value)
{
    return toRef(toImpl(value).toPrimitive(*toImpl(state)));
}

ValueRef* V8Operations::toNumeric(ExecutionStateRef* state, ValueRef* value)
{
    return toRef(toImpl(value).toNumeric(*toImpl(state)).first);
}

BackingStoreRef* V8Operations::resizableStore(size_t size, size_t maximum)
{
    return toRef(BackingStore::createDefaultResizableNonSharedBackingStore(size, maximum));
}

#if defined(ENABLE_THREADING)
BackingStoreRef* V8Operations::sharedStore(void* data, size_t size, BackingStoreRef::BackingStoreRefDeleterCallback deleter, void* owner)
{
    return toRef(BackingStore::createSharedBackingStore(new SharedDataBlockInfo(data, size, deleter, owner)));
}
#endif

size_t V8Operations::maxByteLength(BackingStoreRef* store)
{
    auto* backing = toImpl(store);
    return backing->isResizable() ? backing->maxByteLength() : backing->byteLength();
}

bool V8Operations::isResizable(BackingStoreRef* store)
{
    return toImpl(store)->isResizable();
}

size_t V8Operations::maxByteLength(ArrayBufferRef* buffer)
{
    return toImpl(buffer)->maxByteLengthForEmbedder();
}

bool V8Operations::isExternal(ArrayBufferRef* buffer)
{
    return toImpl(buffer)->isExternal();
}

void V8Operations::markExternal(ArrayBufferRef* buffer)
{
    toImpl(buffer)->markExternal();
}

void V8Operations::setDetachKey(ArrayBufferObjectRef* buffer, ValueRef* key)
{
    toImpl(buffer)->setDetachKey(toImpl(key));
}

void V8Operations::detach(ExecutionStateRef* state, ArrayBufferObjectRef* buffer, ValueRef* key)
{
    toImpl(buffer)->checkDetachKey(*toImpl(state), toImpl(key));
    toImpl(buffer)->detachArrayBuffer();
}

size_t V8Operations::viewOffset(ArrayBufferViewRef* view)
{
    auto* native = toImpl(view);
    return native->buffer()->isDetachedBuffer() ? 0 : native->originalByteOffset();
}

} // namespace Escargot
