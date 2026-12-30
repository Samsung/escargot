/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

#include <cstring>
#include <iterator>
#include <limits>
#include <unordered_map>

namespace v8 {
namespace {

constexpr uint8_t kAdapterMagic[] = { 'E', 'V', '8', 'C', 1 };
constexpr uint32_t kMaxItems = 1000000;
constexpr unsigned kMaxDepth = 512;

enum class LegacyTag : uint8_t {
    Undefined,
    Null,
    False,
    True,
    Number,
    String,
    Object,
    Array,
    ArrayBuffer,
    SharedArrayBuffer,
    View,
    Date,
    Reference
};

enum class LegacyViewKind : uint8_t {
    Int8,
    Uint8,
    Uint8Clamped,
    Int16,
    Uint16,
    Int32,
    Uint32,
    Float32,
    Float64,
    DataView
};

void reportCloneError(Isolate* isolate, ValueSerializer::Delegate* delegate)
{
    Local<String> message = String::NewFromUtf8(
                                isolate, "The value cannot be cloned")
                                .ToLocalChecked();
    if (delegate != nullptr) {
        delegate->ThrowDataCloneError(message);
    } else {
        isolate->ThrowException(Exception::TypeError(message, isolate));
    }
}

void reportDeserializeError(Isolate* isolate)
{
    Local<String> message = String::NewFromUtf8(
                                isolate, "Invalid serialized value")
                                .ToLocalChecked();
    isolate->ThrowException(Exception::TypeError(message, isolate));
}

using State = Escargot::ExecutionStateRef;
using Native = Escargot::ValueRef;
using Text = Escargot::StringRef;
using NativeObject = Escargot::ObjectRef;
using Ops = Escargot::V8Operations;
using Root = Escargot::PersistentRefHolder<Native>;

// V8 structured clone data. Integers use base-128 varints. Doubles,
// BigInt digits and two-byte strings have native byte order.
enum class Wire : uint8_t {
    Version = 0xff,
    Padding = 0,
    VerifyCount = '?',
    Hole = '-',
    Undefined = '_',
    Null = '0',
    True = 'T',
    False = 'F',
    Int = 'I',
    Uint = 'U',
    Double = 'N',
    BigInt = 'Z',
    Utf8 = 'S',
    Latin1 = '"',
    Utf16 = 'c',
    Reference = '^',
    Object = 'o',
    EndObject = '{',
    Sparse = 'a',
    EndSparse = '@',
    Dense = 'A',
    EndDense = '$',
    Date = 'D',
    BoxedTrue = 'y',
    BoxedFalse = 'x',
    BoxedNumber = 'n',
    BoxedBigInt = 'z',
    BoxedString = 's',
    RegExp = 'R',
    Map = ';',
    EndMap = ':',
    Set = '\'',
    EndSet = ',',
    Buffer = 'B',
    Resizable = '~',
    Transfer = 't',
    View = 'V',
    Shared = 'u',
    WasmModule = 'w',
    Host = '\\',
    Error = 'r'
};

enum class WireView : uint8_t {
    Int8 = 'b',
    Uint8 = 'B',
    Uint8Clamped = 'C',
    Int16 = 'w',
    Uint16 = 'W',
    Int32 = 'd',
    Uint32 = 'D',
    Float16 = 'h',
    Float32 = 'f',
    Float64 = 'F',
    BigInt64 = 'q',
    BigUint64 = 'Q',
    DataView = '?'
};

constexpr struct {
    char tag;
    Escargot::ErrorObjectRef::Code code;
    const char* name;
} errorTypes[] = {
    { 'E', Escargot::ErrorObjectRef::EvalError, "EvalError" },
    { 'R', Escargot::ErrorObjectRef::RangeError, "RangeError" },
    { 'F', Escargot::ErrorObjectRef::ReferenceError, "ReferenceError" },
    { 'S', Escargot::ErrorObjectRef::SyntaxError, "SyntaxError" },
    { 'T', Escargot::ErrorObjectRef::TypeError, "TypeError" },
    { 'U', Escargot::ErrorObjectRef::URIError, "URIError" }
};

void varint(std::vector<uint8_t>& out, uint64_t value)
{
    while (value >= 128) {
        out.push_back(static_cast<uint8_t>(value) | 0x80);
        value >>= 7;
    }
    out.push_back(static_cast<uint8_t>(value));
}

void putBytes(std::vector<uint8_t>& out, const void* data, size_t length)
{
    if (!length)
        return;
    const auto* p = static_cast<const uint8_t*>(data);
    out.insert(out.end(), p, p + length);
}

} // namespace

struct ValueSerializer::Impl {
    explicit Impl(Isolate* owner, Optional<Delegate*> callback)
        : isolate(owner)
        , delegate(callback)
        , customHost(delegate && delegate.value()->HasCustomHostObject(owner))
    {
    }

    Isolate* isolate;
    Optional<Delegate*> delegate;
    bool customHost;
    bool hostViews = false;
    std::vector<uint8_t> bytes;
    std::unordered_map<Native*, uint32_t> objectIds;
    // Getters may return temporary objects. Keep identities alive across writes.
    std::vector<Root> objects;
    std::unordered_map<Native*, uint32_t> transfers;
    std::vector<Root> transferRoots;
    unsigned nesting = 0;

    void tag(Wire type) { bytes.push_back(static_cast<uint8_t>(type)); }

    bool string(Text* s)
    {
        size_t length = s->length();
        if (length > UINT32_MAX / 2)
            return false;
        if (s->has8BitContent()) {
            tag(Wire::Latin1);
            varint(bytes, length);
            for (size_t i = 0; i < length; ++i)
                bytes.push_back(static_cast<uint8_t>(s->charAt(i)));
        } else {
            size_t width = 1;
            for (size_t n = length * 2; n >= 128; n >>= 7)
                ++width;
            if ((bytes.size() + 1 + width) & 1)
                tag(Wire::Padding);
            tag(Wire::Utf16);
            varint(bytes, length * 2);
            auto start = bytes.size();
            bytes.resize(start + length * 2);
            for (size_t i = 0; i < length; ++i) {
                char16_t ch = s->charAt(i);
                std::memcpy(bytes.data() + start + i * 2, &ch, 2);
            }
        }
        return true;
    }

    bool bigInt(Escargot::BigIntRef* value)
    {
        int count = Ops::bigIntWordCount(value);
        if (count < 0 || static_cast<unsigned>(count) > UINT32_MAX / 16)
            return false;
        int sign = 0;
        std::vector<uint64_t> words(count);
        Ops::bigIntToWords(value, &sign, &count, words.data());
        varint(bytes, static_cast<uint32_t>(count) * 16u + sign);
        putBytes(bytes, words.data(), words.size() * sizeof(uint64_t));
        return true;
    }

    bool hostObject(Native* value, unsigned depth)
    {
        if (!delegate)
            return false;
        HandleScope handles(isolate);
        tag(Wire::Host);
        auto saved = nesting;
        nesting = depth + 1;
        auto written = delegate.value()->WriteHostObject(isolate, isolate->wrapValue(value).As<Object>());
        nesting = saved;
        return written.FromMaybe(false) && !isolate->HasPendingException();
    }

    bool buffer(Escargot::ArrayBufferObjectRef* value)
    {
        auto it = transfers.find(value);
        if (it != transfers.end()) {
            tag(Wire::Transfer);
            varint(bytes, it->second);
            return true;
        }
        if (value->isDetachedBuffer() || value->byteLength() > UINT32_MAX)
            return false;
        bool resizable = value->isResizable();
        if (resizable && (CurrentValueSerializerFormatVersion() < 14 || value->maxByteLength() > UINT32_MAX))
            return false;
        tag(resizable ? Wire::Resizable : Wire::Buffer);
        varint(bytes, value->byteLength());
        if (resizable)
            varint(bytes, value->maxByteLength());
        putBytes(bytes, value->rawBuffer(), value->byteLength());
        return true;
    }

    bool view(Native* value)
    {
        auto* v = value->asArrayBufferView();
        if (v->isOutOfBounds() || v->byteLength() > UINT32_MAX || v->byteOffset() > UINT32_MAX)
            return false;
        WireView kind;
        if (value->isInt8ArrayObject())
            kind = WireView::Int8;
        else if (value->isUint8ArrayObject())
            kind = WireView::Uint8;
        else if (value->isUint8ClampedArrayObject())
            kind = WireView::Uint8Clamped;
        else if (value->isInt16ArrayObject())
            kind = WireView::Int16;
        else if (value->isUint16ArrayObject())
            kind = WireView::Uint16;
        else if (value->isInt32ArrayObject())
            kind = WireView::Int32;
        else if (value->isUint32ArrayObject())
            kind = WireView::Uint32;
        else if (value->isFloat16ArrayObject())
            kind = WireView::Float16;
        else if (value->isFloat32ArrayObject())
            kind = WireView::Float32;
        else if (value->isFloat64ArrayObject())
            kind = WireView::Float64;
        else if (value->isBigInt64ArrayObject())
            kind = WireView::BigInt64;
        else if (value->isBigUint64ArrayObject())
            kind = WireView::BigUint64;
        else if (value->isDataViewObject())
            kind = WireView::DataView;
        else
            return false;
        tag(Wire::View);
        bytes.push_back(static_cast<uint8_t>(kind));
        varint(bytes, v->byteOffset());
        varint(bytes, v->byteLength());
        if (CurrentValueSerializerFormatVersion() >= 14) {
            bool resizable = v->buffer()->isArrayBufferObject() && v->buffer()->asArrayBufferObject()->isResizable();
            varint(bytes, (v->isLengthTracking() ? 1 : 0) | (resizable ? 2 : 0));
        }
        return true;
    }

    bool error(State* state, NativeObject* object, unsigned depth)
    {
        auto* message = object->getOwnPropertyDescriptor(state, Text::createFromASCII("message"));
        auto* cause = object->getOwnPropertyDescriptor(state, Text::createFromASCII("cause"));
        auto* name = object->get(state, Text::createFromASCII("name"))->toString(state);
        tag(Wire::Error);
        for (const auto& type : errorTypes) {
            if (name->equals(Text::createFromASCII(type.name, std::strlen(type.name)))) {
                bytes.push_back(type.tag);
                break;
            }
        }
        auto* valueKey = Text::createFromASCII("value");
        if (message->isObject() && message->asObject()->hasOwnProperty(state, valueKey)) {
            bytes.push_back('m');
            if (!string(message->asObject()->get(state, valueKey)->toString(state)))
                return false;
        }
        auto* stack = object->get(state, Text::createFromASCII("stack"));
        if (stack->isString()) {
            bytes.push_back('s');
            if (!string(stack->asString()))
                return false;
        }
        if (CurrentValueSerializerFormatVersion() >= 14 && cause->isObject() && cause->asObject()->hasOwnProperty(state, valueKey)) {
            bytes.push_back('c');
            if (!write(state, cause->asObject()->get(state, valueKey), depth + 1))
                return false;
        }
        bytes.push_back('.');
        return true;
    }

    bool properties(State* state, NativeObject* obj, unsigned depth)
    {
        bool array = obj->isArrayObject();
        uint64_t length = array ? obj->length(state) : 0;
        if (length > UINT32_MAX)
            return false;
        bool dense = array && length <= kMaxItems && Ops::isPackedArray(obj);
        tag(dense ? Wire::Dense : (array ? Wire::Sparse : Wire::Object));
        if (array)
            varint(bytes, length);
        if (dense) {
            // A getter or host writer may remove a subsequent element.
            // Keep the original length without reading inherited values.
            for (uint32_t i = 0; i < length; ++i) {
                auto* key = Native::create(i);
                if (!obj->hasOwnProperty(state, key))
                    tag(Wire::Hole);
                else if (!write(state, obj->get(state, key), depth + 1))
                    return false;
            }
        }
        auto* keys = obj->ownPropertyKeys(state);
        if (keys->size() > kMaxItems)
            return false;
        uint32_t count = 0;
        auto* enumerable = Text::createFromASCII("enumerable");
        for (size_t i = 0; i < keys->size(); ++i) {
            auto* key = keys->at(i);
            if (!key->isString() || (dense && key->tryToUseAsIndexProperty(state) != UINT32_MAX))
                continue;
            auto* desc = obj->getOwnPropertyDescriptor(state, key);
            if (desc->isUndefined() || !desc->asObject()->get(state, enumerable)->toBoolean(state))
                continue;
            if (!string(key->asString()) || !write(state, obj->get(state, key), depth + 1))
                return false;
            ++count;
        }
        tag(dense ? Wire::EndDense : (array ? Wire::EndSparse : Wire::EndObject));
        varint(bytes, count);
        if (array)
            varint(bytes, length);
        return true;
    }

    bool write(State* state, Native* value, unsigned depth)
    {
        if (depth > kMaxDepth)
            return false;
        if (value->isUndefined() || value->isNull()) {
            tag(value->isUndefined() ? Wire::Undefined : Wire::Null);
            return true;
        }
        if (value->isBoolean()) {
            tag(value->asBoolean() ? Wire::True : Wire::False);
            return true;
        }
        if (value->isInt32()) {
            tag(Wire::Int);
            int32_t n = value->asInt32();
            varint(bytes, (static_cast<uint32_t>(n) << 1) ^ (n < 0 ? UINT32_MAX : 0u));
            return true;
        }
        if (value->isNumber()) {
            tag(Wire::Double);
            double n = value->asNumber();
            putBytes(bytes, &n, sizeof(n));
            return true;
        }
        if (value->isString())
            return string(value->asString());
        if (value->isBigInt()) {
            tag(Wire::BigInt);
            return bigInt(value->asBigInt());
        }
        if (!value->isObject() || value->isCallable() || value->isProxyObject()
            || value->isWeakSetObject() || value->isWeakMapObject() || value->isWeakRefObject()
            || value->isFinalizationRegistryObject() || value->isPromiseObject()
            || value->isSymbolObject() || Ops::isIteratorObject(value->asObject())
            || value->isArgumentsObject() || value->isModuleNamespaceObject()
            || value->isGlobalObjectProxyObject() || Ops::isGeneratorObject(value))
            return false;
        auto found = objectIds.find(value);
        if (found != objectIds.end()) {
            tag(Wire::Reference);
            varint(bytes, found->second);
            return true;
        }
        // The first occurrence of a view assigns its backing buffer an
        // object ID before the view, including when the buffer is transferred.
        if (value->isArrayBufferView() && !hostViews) {
            auto* backing = value->asArrayBufferView()->buffer();
            if (!write(state, backing, depth + 1))
                return false;
        }
        if (objects.size() >= kMaxItems)
            return false;
        objectIds.emplace(value, static_cast<uint32_t>(objects.size()));
        objects.emplace_back(value);

        if (value->isArrayBufferView())
            return hostViews ? hostObject(value, depth) : view(value);
#if defined(ENABLE_WASM)
        if (Ops::isWasmModule(value)) {
            if (!delegate)
                return false;
            HandleScope scope(isolate);
            auto id = delegate.value()->GetWasmModuleTransferId(isolate, isolate->wrapValue(value).As<WasmModuleObject>());
            if (id.IsNothing() || isolate->HasPendingException())
                return false;
            tag(Wire::WasmModule);
            varint(bytes, id.FromJust());
            return true;
        }
        if (Ops::isWasmMemory(value))
            return false;
#endif
        if (value->isSharedArrayBufferObject()) {
            if (!delegate)
                return false;
            HandleScope scope(isolate);
            auto id = delegate.value()->GetSharedArrayBufferId(isolate, isolate->wrapValue(value).As<SharedArrayBuffer>());
            if (id.IsNothing() || isolate->HasPendingException())
                return false;
            tag(Wire::Shared);
            varint(bytes, id.FromJust());
            return true;
        }
        if (value->isArrayBufferObject())
            return buffer(value->asArrayBufferObject());
        if (value->isMapObject() || value->isSetObject()) {
            bool map = value->isMapObject();
            auto* entries = Ops::collectionEntries(state, value->asObject());
            auto size = entries->length(state);
            if (size > kMaxItems)
                return false;
            tag(map ? Wire::Map : Wire::Set);
            for (uint32_t i = 0; i < size; ++i) {
                if (!write(state, entries->getIndexedProperty(state, Native::create(i)), depth + 1))
                    return false;
            }
            tag(map ? Wire::EndMap : Wire::EndSet);
            varint(bytes, size);
            return true;
        }
        if (value->isBooleanObject()) {
            tag(value->asBooleanObject()->primitiveValue() ? Wire::BoxedTrue : Wire::BoxedFalse);
            return true;
        }
        if (value->isStringObject()) {
            tag(Wire::BoxedString);
            return string(value->asStringObject()->primitiveValue());
        }
        if (value->isDateObject() || value->isNumberObject()) {
            bool date = value->isDateObject();
            tag(date ? Wire::Date : Wire::BoxedNumber);
            double n = date ? value->asDateObject()->primitiveValue() : value->asNumberObject()->primitiveValue();
            putBytes(bytes, &n, sizeof(n));
            return true;
        }
        if (value->isBigIntObject()) {
            tag(Wire::BoxedBigInt);
            return bigInt(value->asBigIntObject()->primitiveValue());
        }
        if (value->isRegExpObject()) {
            HandleScope scope(isolate);
            auto re = isolate->wrapValue(value).As<RegExp>();
            tag(Wire::RegExp);
            if (!string(value->asRegExpObject()->source()))
                return false;
            varint(bytes, re->GetFlags());
            return true;
        }
        if (!value->isArrayObject()) {
            HandleScope scope(isolate);
            auto local = isolate->wrapValue(value).As<Object>();
            if (local->IsExternal())
                return false;
            auto host = customHost ? delegate.value()->IsHostObject(isolate, local) : Just(local->InternalFieldCount() > 0);
            if (host.IsNothing() || isolate->HasPendingException())
                return false;
            if (host.FromJust())
                return hostObject(value, depth);
        }
        if (value->isErrorObject())
            return error(state, value->asObject(), depth);
        return properties(state, value->asObject(), depth);
    }
};

bool ValueSerializer::Delegate::HasCustomHostObject(Isolate*)
{
    return false;
}

Maybe<bool> ValueSerializer::Delegate::IsHostObject(Isolate*, Local<Object> object)
{
    return Just(object->InternalFieldCount() > 0);
}

Maybe<bool> ValueSerializer::Delegate::WriteHostObject(Isolate*, Local<Object>)
{
    return {};
}

Maybe<uint32_t> ValueSerializer::Delegate::GetWasmModuleTransferId(Isolate*, Local<WasmModuleObject>)
{
    return {};
}

Maybe<uint32_t> ValueSerializer::Delegate::GetSharedArrayBufferId(
    Isolate*, Local<SharedArrayBuffer>)
{
    return {};
}

void* ValueSerializer::Delegate::ReallocateBufferMemory(
    void* oldBuffer, size_t size, size_t* actualSize)
{
    *actualSize = size;
    return std::realloc(oldBuffer, size);
}

void ValueSerializer::Delegate::FreeBufferMemory(void* buffer)
{
    std::free(buffer);
}

ValueSerializer::ValueSerializer(Isolate* isolate)
    : ValueSerializer(isolate, nullptr)
{
}

ValueSerializer::ValueSerializer(Isolate* isolate, Delegate* delegate)
    : m_impl(new Impl(isolate, delegate ? Optional<Delegate*>(delegate) : Optional<Delegate*>()))
{
}

ValueSerializer::~ValueSerializer() = default;

void ValueSerializer::WriteHeader()
{
    m_impl->tag(Wire::Version);
    varint(m_impl->bytes, CurrentValueSerializerFormatVersion());
}

void ValueSerializer::SetTreatArrayBufferViewsAsHostObjects(bool mode)
{
    m_impl->hostViews = mode;
}

void ValueSerializer::TransferArrayBuffer(uint32_t id, Local<ArrayBuffer> buffer)
{
    if (buffer.IsEmpty() || buffer->owner() != m_impl->isolate || buffer->IsSharedArrayBuffer())
        return;
    auto* native = buffer->escargotValue();
    if (m_impl->transfers.emplace(native, id).second)
        m_impl->transferRoots.emplace_back(native);
}

Maybe<bool> ValueSerializer::WriteValue(Local<Context> context, Local<Value> value)
{
    auto& impl = *m_impl;
    if (context.IsEmpty() || value.IsEmpty() || context->GetIsolate() != impl.isolate || value->owner() != impl.isolate)
        return {};
    auto start = impl.bytes.size();
    auto count = impl.objects.size();
    auto result = detail::evaluateBoolean(context, [&](State* state) {
        return impl.write(state, value->escargotValue(), impl.nesting);
    });
    if (result.FromMaybe(false))
        return result;
    // A failed getter or host callback must not leave a dangling reference
    // or a partial value in a stream that the caller continues to use.
    impl.bytes.resize(start);
    while (impl.objects.size() > count) {
        impl.objectIds.erase(impl.objects.back().get());
        impl.objects.pop_back();
    }
    if (result.IsJust() && !impl.isolate->HasPendingException())
        reportCloneError(impl.isolate, impl.delegate.value_or(nullptr));
    return {};
}

std::pair<uint8_t*, size_t> ValueSerializer::Release()
{
    size_t size = m_impl->bytes.size();
    if (size == 0) {
        return { nullptr, 0 };
    }
    size_t actualSize = 0;
    auto* delegate = m_impl->delegate.value_or(nullptr);
    auto* data = static_cast<uint8_t*>(delegate == nullptr
                                           ? std::malloc(size)
                                           : delegate->ReallocateBufferMemory(nullptr, size, &actualSize));
    if (data == nullptr || (delegate != nullptr && actualSize < size)) {
        if (data != nullptr && delegate != nullptr) {
            delegate->FreeBufferMemory(data);
        }
        return { nullptr, 0 };
    }
    std::memcpy(data, m_impl->bytes.data(), size);
    m_impl->bytes.clear();
    m_impl->objectIds.clear();
    m_impl->objects.clear();
    return { data, size };
}

void ValueSerializer::WriteUint32(uint32_t value) { varint(m_impl->bytes, value); }
void ValueSerializer::WriteUint64(uint64_t value) { varint(m_impl->bytes, value); }
void ValueSerializer::WriteDouble(double value) { putBytes(m_impl->bytes, &value, sizeof(value)); }
void ValueSerializer::WriteRawBytes(const void* source, size_t length)
{
    if (source)
        putBytes(m_impl->bytes, source, length);
}

struct ValueDeserializer::Impl {
    Isolate* isolate;
    Optional<Delegate*> delegate;
    Optional<const uint8_t*> data;
    size_t size;
    size_t cursor = 0;
    bool failed = false;
    std::vector<Escargot::PersistentRefHolder<Escargot::ValueRef>> objects;

    uint32_t version = 0;
    bool legacy = false;
    bool header = false;
    bool ev8 = false;
    unsigned nesting = 0;
    std::unordered_map<uint32_t, Root> transferred{};

    using Result = Optional<Native*>;

    template <typename UInt>
    bool integer(UInt& n)
    {
        n = 0;
        for (size_t shift = 0; data && cursor < size && shift < sizeof(UInt) * 8; shift += 7) {
            uint8_t byte = data.value()[cursor++];
            if ((byte & 127u) > (std::numeric_limits<UInt>::max() >> shift))
                return false;
            n |= static_cast<UInt>(byte & 127u) << shift;
            if (!(byte & 128u))
                return true;
        }
        return false;
    }

    bool number(double& n)
    {
        if (!data || size - cursor < sizeof(n))
            return false;
        std::memcpy(&n, data.value() + cursor, sizeof(n));
        cursor += sizeof(n);
        return true;
    }

    bool consume(Wire type)
    {
        size_t i = cursor;
        if (!data)
            return false;
        while (i < size && data.value()[i] == 0)
            ++i;
        if (i >= size || static_cast<Wire>(data.value()[i]) != type)
            return false;
        cursor = i + 1;
        return true;
    }

    bool next(Wire& type)
    {
        while (data && cursor < size) {
            type = static_cast<Wire>(data.value()[cursor++]);
            if (type == Wire::Padding)
                continue;
            if (type != Wire::VerifyCount)
                return true;
            uint32_t ignored;
            if (!integer(ignored))
                return false;
        }
        return false;
    }

    Result record(Native* value)
    {
        if (objects.size() >= kMaxItems)
            return {};
        objects.emplace_back(value);
        return value;
    }

    Optional<Text*> string(Wire tag)
    {
        uint32_t length;
        if (!integer(length) || length > size - cursor)
            return {};
        auto* raw = data.value() + cursor;
        cursor += length;
        if (tag == Wire::Latin1)
            return Text::createFromLatin1(raw, length);
        if (tag == Wire::Utf8)
            return Text::createFromUTF8(reinterpret_cast<const char*>(raw), length);
        if (tag != Wire::Utf16 || length % 2)
            return {};
        std::u16string chars(length / 2, 0);
        std::memcpy(chars.data(), raw, length);
        return Text::createFromUTF16(chars.data(), chars.size());
    }

    Optional<Text*> string()
    {
        Wire type = Wire::Utf8;
        if (version >= 12 && !next(type))
            return {};
        return string(type);
    }

    Optional<Escargot::BigIntRef*> bigInt(State* state)
    {
        uint32_t bits;
        if (!integer(bits) || (bits >> 1) > size - cursor)
            return {};
        size_t length = bits >> 1;
        std::vector<uint64_t> words((length + 7) / 8);
        if (length)
            std::memcpy(words.data(), data.value() + cursor, length);
        cursor += length;
        return Ops::bigIntFromWords(state, bits & 1, static_cast<int>(words.size()), words.data());
    }

    Result buffer(State* state, Wire type)
    {
        uint32_t length;
        if (!integer(length))
            return {};
        if (type == Wire::Transfer || type == Wire::Shared) {
            if (type == Wire::Transfer) {
                auto it = transferred.find(length);
                if (it == transferred.end())
                    return {};
                return record(it->second.get());
            }
            if (!delegate)
                return {};
            HandleScope scope(isolate);
            Local<SharedArrayBuffer> result;
            if (!delegate.value()->GetSharedArrayBufferFromId(isolate, length).ToLocal(&result)
                || result->owner() != isolate || !result->IsSharedArrayBuffer() || isolate->HasPendingException())
                return {};
            return record(result->escargotValue());
        }
        uint32_t maximum;
        if (type == Wire::Resizable && (!integer(maximum) || maximum < length))
            return {};
        if (length > size - cursor || length > Escargot::ArrayBufferRef::MaxByteLength
            || (type == Wire::Resizable && maximum > Escargot::ArrayBufferRef::MaxByteLength))
            return {};
        auto* buffer = Escargot::ArrayBufferObjectRef::create(state);
        if (type == Wire::Resizable)
            buffer->allocateResizableBuffer(state, length, maximum);
        else
            buffer->allocateBuffer(state, length);
        if (length)
            std::memcpy(buffer->rawBuffer(), data.value() + cursor, length);
        cursor += length;
        return record(buffer);
    }

    Result view(State* state, Escargot::ArrayBufferRef* backing)
    {
        uint32_t kind, offset, length, flags = 0;
        if (!integer(kind) || kind > UINT8_MAX || !integer(offset) || !integer(length)
            || (version >= 14 && !integer(flags)) || offset > backing->byteLength()
            || length > backing->byteLength() - offset)
            return {};
        bool rab = backing->isArrayBufferObject() && backing->asArrayBufferObject()->isResizable();
        auto store = backing->backingStore();
        if ((flags & ~3u) || static_cast<bool>(flags & 2) != rab || ((flags & 1) && (!store.hasValue() || !Ops::isResizable(store.value()))))
            return {};
        size_t width;
        Escargot::ArrayBufferViewRef* result;
        switch (static_cast<WireView>(kind)) {
        case WireView::Int8:
            result = Escargot::Int8ArrayObjectRef::create(state);
            width = 1;
            break;
        case WireView::Uint8:
            result = Escargot::Uint8ArrayObjectRef::create(state);
            width = 1;
            break;
        case WireView::Uint8Clamped:
            result = Escargot::Uint8ClampedArrayObjectRef::create(state);
            width = 1;
            break;
        case WireView::Int16:
            result = Escargot::Int16ArrayObjectRef::create(state);
            width = 2;
            break;
        case WireView::Uint16:
            result = Escargot::Uint16ArrayObjectRef::create(state);
            width = 2;
            break;
        case WireView::Int32:
            result = Escargot::Int32ArrayObjectRef::create(state);
            width = 4;
            break;
        case WireView::Uint32:
            result = Escargot::Uint32ArrayObjectRef::create(state);
            width = 4;
            break;
        case WireView::Float16:
            result = Escargot::Float16ArrayObjectRef::create(state);
            width = 2;
            break;
        case WireView::Float32:
            result = Escargot::Float32ArrayObjectRef::create(state);
            width = 4;
            break;
        case WireView::Float64:
            result = Escargot::Float64ArrayObjectRef::create(state);
            width = 8;
            break;
        case WireView::BigInt64:
            result = Escargot::BigInt64ArrayObjectRef::create(state);
            width = 8;
            break;
        case WireView::BigUint64:
            result = Escargot::BigUint64ArrayObjectRef::create(state);
            width = 8;
            break;
        case WireView::DataView:
            result = Escargot::DataViewObjectRef::create(state);
            width = 1;
            break;
        default:
            return {};
        }
        if (offset % width || length % width)
            return {};
        if (flags & 1)
            result->setLengthTrackingBuffer(backing, offset, length, length / width);
        else
            result->setBuffer(backing, offset, length, length / width);
        return record(result);
    }

    Result error(State* state, unsigned depth)
    {
        uint32_t part;
        if (!integer(part))
            return {};
        auto code = Escargot::ErrorObjectRef::None;
        for (const auto& type : errorTypes) {
            if (part == static_cast<uint32_t>(type.tag)) {
                code = type.code;
                if (!integer(part))
                    return {};
                break;
            }
        }
        auto* message = Text::createFromASCII("");
        bool hasMessage = part == 'm';
        if (hasMessage) {
            auto text = string();
            if (!text || !integer(part))
                return {};
            message = text.value();
        }
        auto* value = Escargot::ErrorObjectRef::create(state, code, message);
        if (!record(value))
            return {};
        if (!hasMessage)
            value->deleteOwnProperty(state, Text::createFromASCII("message"));
        if (part == 's') {
            auto stack = string();
            if (!stack || !integer(part)
                || !value->defineDataProperty(state, Text::createFromASCII("stack"), stack.value(), true, false, true))
                return {};
        }
        if (part == 'c') {
            auto cause = read(state, depth + 1);
            if (!cause || !integer(part)
                || !value->defineDataProperty(state, Text::createFromASCII("cause"), cause.value(), true, false, true))
                return {};
        }
        if (part != '.')
            return {};
        return value;
    }

    Result collection(State* state, Wire type, unsigned depth)
    {
        bool map = type == Wire::Map;
        NativeObject* result = map ? static_cast<NativeObject*>(Escargot::MapObjectRef::create(state))
                                   : static_cast<NativeObject*>(Escargot::SetObjectRef::create(state));
        if (!record(result))
            return {};
        uint32_t count = 0;
        while (!consume(map ? Wire::EndMap : Wire::EndSet)) {
            if (count >= kMaxItems)
                return {};
            auto key = read(state, depth + 1);
            if (!key)
                return {};
            if (map) {
                auto item = read(state, depth + 1);
                if (!item)
                    return {};
                result->asMapObject()->set(state, key.value(), item.value());
                count += 2;
            } else {
                result->asSetObject()->add(state, key.value());
                ++count;
            }
        }
        uint32_t actual;
        if (!integer(actual) || count != actual)
            return {};
        return result;
    }

    static bool define(State* state, NativeObject* obj, Native* key, Native* value)
    {
        if (!key->isString() && !key->isNumber())
            return false;
        return !obj->hasOwnProperty(state, key)
            && obj->defineDataProperty(state, key, value, true, true, true);
    }

    Result object(State* state, Wire type, unsigned depth)
    {
        bool array = type != Wire::Object;
        uint32_t length = 0;
        if (array && !integer(length))
            return {};
        if (type == Wire::Dense && (length > kMaxItems || length > size - cursor))
            return {};
        NativeObject* result = array ? static_cast<NativeObject*>(Escargot::ArrayObjectRef::create(state, length)) : NativeObject::create(state);
        if (!record(result))
            return {};
        Wire end = array ? Wire::EndSparse : Wire::EndObject;
        if (type == Wire::Dense) {
            end = Wire::EndDense;
            for (uint32_t i = 0; i < length; ++i) {
                if (consume(Wire::Hole))
                    continue;
                auto item = read(state, depth + 1);
                if (!item)
                    return {};
                if (version < 11 && item.value()->isUndefined())
                    continue;
                if (!result->defineDataProperty(state, Native::create(i), item.value(), true, true, true))
                    return {};
            }
        }
        uint32_t count = 0;
        while (!consume(end)) {
            if (count >= kMaxItems)
                return {};
            auto key = read(state, depth + 1);
            if (!key)
                return {};
            auto item = read(state, depth + 1);
            if (!item || !define(state, result, key.value(), item.value()))
                return {};
            ++count;
        }
        uint32_t actual;
        if (!integer(actual) || actual != count)
            return {};
        if (array && (!integer(actual) || actual != length || result->length(state) != length))
            return {};
        return result;
    }

    Result host(unsigned depth)
    {
        if (!delegate || objects.size() >= kMaxItems)
            return {};
        HandleScope scope(isolate);
        auto id = objects.size();
        objects.emplace_back();
        auto saved = nesting;
        nesting = depth + 1;
        Local<Object> result;
        bool success = delegate.value()->ReadHostObject(isolate).ToLocal(&result);
        nesting = saved;
        if (!success || result->owner() != isolate || isolate->HasPendingException())
            return {};
        objects[id].reset(result->escargotValue());
        return result->escargotValue();
    }

    Result one(State* state, Wire type, unsigned depth)
    {
        switch (type) {
        case Wire::Undefined:
            return Native::createUndefined();
        case Wire::Null:
            return Native::createNull();
        case Wire::True:
        case Wire::False:
            return Native::create(type == Wire::True);
        case Wire::Int:
        case Wire::Uint: {
            uint32_t n;
            if (!integer(n))
                return {};
            if (type == Wire::Uint)
                return Native::create(n);
            return Native::create(static_cast<int32_t>((n >> 1) ^ (0u - (n & 1))));
        }
        case Wire::Double:
        case Wire::BoxedNumber:
        case Wire::Date: {
            double n;
            if (!number(n))
                return {};
            auto* value = Native::create(n);
            if (type == Wire::Double)
                return value;
            if (type == Wire::BoxedNumber)
                return record(value->toObject(state));
            auto* date = Escargot::DateObjectRef::create(state);
            date->setTimeValue(state, value);
            return record(date);
        }
        case Wire::BigInt:
        case Wire::BoxedBigInt: {
            auto n = bigInt(state);
            if (!n)
                return {};
            if (type == Wire::BigInt)
                return n.value();
            return record(n.value()->toObject(state));
        }
        case Wire::BoxedTrue:
        case Wire::BoxedFalse:
            return record(Native::create(type == Wire::BoxedTrue)->toObject(state));
        case Wire::Latin1:
        case Wire::Utf16:
        case Wire::Utf8:
            return string(type);
        case Wire::BoxedString: {
            auto text = string();
            if (!text)
                return {};
            return record(text.value()->toObject(state));
        }
        case Wire::RegExp: {
            auto pattern = string();
            uint32_t flags;
            if (!pattern || !integer(flags))
                return {};
            HandleScope scope(isolate);
            Local<RegExp> re;
            if (!RegExp::New(isolate->GetCurrentContext(), isolate->makeLocal<String>(pattern.value()),
                             static_cast<RegExp::Flags>(flags))
                     .ToLocal(&re))
                return {};
            return record(re->escargotValue());
        }
        case Wire::Reference: {
            uint32_t id;
            if (!integer(id) || id >= objects.size() || !objects[id].get())
                return {};
            return objects[id].get();
        }
        case Wire::Object:
        case Wire::Sparse:
        case Wire::Dense:
            return object(state, type, depth);
        case Wire::Map:
        case Wire::Set:
            return collection(state, type, depth);
        case Wire::WasmModule: {
            uint32_t id;
            if (!delegate || !integer(id))
                return {};
            HandleScope scope(isolate);
            Local<WasmModuleObject> module;
            if (!delegate.value()->GetWasmModuleFromId(isolate, id).ToLocal(&module)
                || module->owner() != isolate || !module->IsWasmModuleObject() || isolate->HasPendingException())
                return {};
            return record(module->escargotValue());
        }
        case Wire::Shared:
        case Wire::Transfer:
        case Wire::Buffer:
        case Wire::Resizable:
            return buffer(state, type);
        case Wire::Error:
            return error(state, depth);
        case Wire::Host:
            return host(depth);
        default:
            if (version < 13 && delegate) {
                --cursor;
                return host(depth);
            }
            return {};
        }
    }

    Result read(State* state, unsigned depth)
    {
        Wire type;
        if (depth > kMaxDepth || !next(type))
            return {};
        auto value = one(state, type, depth);
        if (value && value.value()->isArrayBuffer() && consume(Wire::View))
            return view(state, value.value()->asArrayBuffer());
        return value;
    }

    // Unversioned V8 data places object and sparse array terminators
    // after the key/value pairs, without an opening tag.
    Result unversioned(State* state)
    {
        if (!data)
            return {};
        std::vector<Root> stack;
        while (cursor < size) {
            bool array = consume(Wire::EndSparse);
            if (array || consume(Wire::EndObject)) {
                uint32_t count, length = 0;
                if (!integer(count) || count > stack.size() / 2 || (array && !integer(length)))
                    return {};
                auto start = stack.size() - count * 2;
                NativeObject* obj = array ? static_cast<NativeObject*>(Escargot::ArrayObjectRef::create(state, length)) : NativeObject::create(state);
                for (size_t i = start; i < stack.size(); i += 2) {
                    if (!define(state, obj, stack[i].get(), stack[i + 1].get()))
                        return {};
                }
                stack.resize(start);
                stack.emplace_back(obj);
            } else {
                if (data.value()[cursor] == 0) {
                    ++cursor;
                    continue;
                }
                auto start = cursor;
                auto item = read(state, nesting);
                if (!item || cursor == start || stack.size() >= kMaxItems)
                    return {};
                stack.emplace_back(item.value());
            }
        }
        if (stack.size() != 1)
            return {};
        return stack.back().get();
    }

    // Original EV8C stream with explicit object IDs and fixed-width lengths.
    bool read32(uint32_t& value)
    {
        if (!data || size - cursor < 4)
            return false;
        value = 0;
        for (unsigned i = 0; i < 4; ++i) {
            value |= static_cast<uint32_t>(data.value()[cursor++]) << (i * 8);
        }
        return true;
    }
    bool read64(uint64_t& value)
    {
        if (!data || size - cursor < 8)
            return false;
        value = 0;
        for (unsigned i = 0; i < 8; ++i) {
            value |= static_cast<uint64_t>(data.value()[cursor++]) << (i * 8);
        }
        return true;
    }
    bool readString(std::string& value)
    {
        uint32_t length;
        if (!read32(length) || length > size - cursor)
            return false;
        value.assign(reinterpret_cast<const char*>(data.value() + cursor), length);
        cursor += length;
        return true;
    }
    bool remember(uint32_t id, Escargot::ValueRef* value)
    {
        if (id != objects.size() || id >= kMaxItems)
            return false;
        objects.emplace_back(value);
        return true;
    }
    Optional<Escargot::ValueRef*> readAdapterValue(Escargot::ExecutionStateRef* state,
                                                   unsigned depth)
    {
        if (!data || depth > kMaxDepth || cursor >= size)
            return {};
        LegacyTag tag = static_cast<LegacyTag>(data.value()[cursor++]);
        if (tag == LegacyTag::Undefined)
            return Escargot::ValueRef::createUndefined();
        if (tag == LegacyTag::Null)
            return Escargot::ValueRef::createNull();
        if (tag == LegacyTag::False)
            return Escargot::ValueRef::create(false);
        if (tag == LegacyTag::True)
            return Escargot::ValueRef::create(true);
        if (tag == LegacyTag::Number) {
            uint64_t bits;
            if (!read64(bits))
                return {};
            double number;
            std::memcpy(&number, &bits, sizeof(number));
            return Escargot::ValueRef::create(number);
        }
        if (tag == LegacyTag::String) {
            std::string string;
            if (!readString(string))
                return {};
            return Escargot::StringRef::createFromUTF8(string.data(), string.size());
        }
        if (tag == LegacyTag::Reference) {
            uint32_t id;
            if (!read32(id) || id >= objects.size() || !objects[id].get())
                return {};
            return objects[id].get();
        }
        uint32_t id;
        if (!read32(id) || id != objects.size() || id >= kMaxItems)
            return {};
        if (tag == LegacyTag::ArrayBuffer) {
            uint32_t length;
            if (!read32(length) || length > size - cursor)
                return {};
            auto* buffer = Escargot::ArrayBufferObjectRef::create(state);
            if (!remember(id, buffer))
                return {};
            buffer->allocateBuffer(state, length);
            if (length != 0)
                std::memcpy(buffer->rawBuffer(), data.value() + cursor, length);
            cursor += length;
            return buffer;
        }
        if (tag == LegacyTag::SharedArrayBuffer) {
            uint32_t cloneId;
            if (!read32(cloneId) || !delegate.has_value())
                return {};
            HandleScope scope(isolate);
            auto buffer = delegate.value()->GetSharedArrayBufferFromId(isolate, cloneId);
            if (buffer.IsEmpty())
                return {};
            auto* value = buffer.ToLocalChecked()->escargotValue();
            if (!remember(id, value))
                return {};
            return value;
        }
        if (tag == LegacyTag::Date) {
            uint64_t bits;
            if (!read64(bits))
                return {};
            double number;
            std::memcpy(&number, &bits, sizeof(number));
            auto* date = Escargot::DateObjectRef::create(state);
            if (!remember(id, date))
                return {};
            date->setTimeValue(state, Escargot::ValueRef::create(number));
            return date;
        }
        if (tag == LegacyTag::View) {
            if (cursor >= size)
                return {};
            LegacyViewKind kind = static_cast<LegacyViewKind>(data.value()[cursor++]);
            uint32_t offset, length;
            if (!read32(offset) || !read32(length))
                return {};
            // The backing buffer is serialized immediately after the view.
            // Reserve the view ID so its backing buffer receives the next ID.
            objects.emplace_back();
            auto backing = readAdapterValue(state, depth + 1);
            if (!backing || !backing.value()->isArrayBuffer())
                return {};
            auto* buffer = backing.value()->asArrayBuffer();
            if (offset > buffer->byteLength()
                || length > buffer->byteLength() - offset)
                return {};
            Escargot::ArrayBufferViewRef* view;
            size_t elementSize = 1;
            switch (kind) {
            case LegacyViewKind::Int8:
                view = Escargot::Int8ArrayObjectRef::create(state);
                break;
            case LegacyViewKind::Uint8:
                view = Escargot::Uint8ArrayObjectRef::create(state);
                break;
            case LegacyViewKind::Uint8Clamped:
                view = Escargot::Uint8ClampedArrayObjectRef::create(state);
                break;
            case LegacyViewKind::Int16:
                view = Escargot::Int16ArrayObjectRef::create(state);
                elementSize = 2;
                break;
            case LegacyViewKind::Uint16:
                view = Escargot::Uint16ArrayObjectRef::create(state);
                elementSize = 2;
                break;
            case LegacyViewKind::Int32:
                view = Escargot::Int32ArrayObjectRef::create(state);
                elementSize = 4;
                break;
            case LegacyViewKind::Uint32:
                view = Escargot::Uint32ArrayObjectRef::create(state);
                elementSize = 4;
                break;
            case LegacyViewKind::Float32:
                view = Escargot::Float32ArrayObjectRef::create(state);
                elementSize = 4;
                break;
            case LegacyViewKind::Float64:
                view = Escargot::Float64ArrayObjectRef::create(state);
                elementSize = 8;
                break;
            case LegacyViewKind::DataView:
                view = Escargot::DataViewObjectRef::create(state);
                break;
            default:
                return {};
            }
            if (kind != LegacyViewKind::DataView && (offset % elementSize != 0 || length % elementSize != 0))
                return {};
            view->setBuffer(buffer, offset, length, length / elementSize);
            objects[id].reset(view);
            return view;
        }
        if (tag != LegacyTag::Object && tag != LegacyTag::Array)
            return {};
        uint32_t length = 0;
        if (tag == LegacyTag::Array && (!read32(length) || length > kMaxItems))
            return {};
        uint32_t count;
        if (!read32(count) || count > kMaxItems)
            return {};
        Escargot::ObjectRef* object = tag == LegacyTag::Array
            ? static_cast<Escargot::ObjectRef*>(Escargot::ArrayObjectRef::create(state, length))
            : Escargot::ObjectRef::create(state);
        if (!remember(id, object))
            return {};
        for (uint32_t i = 0; i < count; ++i) {
            std::string key;
            if (!readString(key))
                return {};
            auto value = readAdapterValue(state, depth + 1);
            if (!value)
                return {};
            auto* name = Escargot::StringRef::createFromUTF8(key.data(), key.size());
            if (!object->defineDataProperty(state, name, value.value(), true, true, true))
                return {};
        }
        return object;
    }
};

MaybeLocal<Object> ValueDeserializer::Delegate::ReadHostObject(Isolate*)
{
    return {};
}

MaybeLocal<WasmModuleObject> ValueDeserializer::Delegate::GetWasmModuleFromId(Isolate*, uint32_t)
{
    return {};
}

MaybeLocal<SharedArrayBuffer> ValueDeserializer::Delegate::GetSharedArrayBufferFromId(
    Isolate*, uint32_t)
{
    return {};
}

ValueDeserializer::ValueDeserializer(Isolate* isolate, const uint8_t* data,
                                     size_t size)
    : ValueDeserializer(isolate, data, size, nullptr)
{
}

ValueDeserializer::ValueDeserializer(Isolate* isolate, const uint8_t* data,
                                     size_t size, Delegate* delegate)
    : m_impl(new Impl{ isolate, delegate == nullptr ? Optional<Delegate*>() : Optional<Delegate*>(delegate), data ? Optional<const uint8_t*>(data) : std::nullopt, size, 0, false, {} })
{
}

ValueDeserializer::~ValueDeserializer() = default;

void ValueDeserializer::SetSupportsLegacyWireFormat(bool mode)
{
    m_impl->legacy = mode;
}

void ValueDeserializer::TransferArrayBuffer(uint32_t id, Local<ArrayBuffer> value)
{
    if (!value.IsEmpty() && value->owner() == m_impl->isolate && value->IsArrayBuffer())
        m_impl->transferred.try_emplace(id, value->escargotValue());
}

void ValueDeserializer::TransferSharedArrayBuffer(uint32_t id, Local<SharedArrayBuffer> value)
{
    if (!value.IsEmpty() && value->owner() == m_impl->isolate && value->IsSharedArrayBuffer())
        m_impl->transferred.try_emplace(id, value->escargotValue());
}

Maybe<bool> ValueDeserializer::ReadHeader(Local<Context> context)
{
    auto& impl = *m_impl;
    if (context.IsEmpty() || context->GetIsolate() != impl.isolate || impl.header || impl.cursor)
        return {};
    if (impl.data && impl.size >= sizeof(kAdapterMagic) && !std::memcmp(impl.data.value(), kAdapterMagic, sizeof(kAdapterMagic))) {
        // Streams emitted by the initial Escargot adapter had explicit IDs
        // and fixed-width integers. Keep those streams readable.
        impl.ev8 = true;
        impl.version = 1;
        impl.cursor = sizeof(kAdapterMagic);
    } else {
        if (impl.data && impl.size && impl.data.value()[0] == static_cast<uint8_t>(Wire::Version)) {
            ++impl.cursor;
            if (!impl.integer(impl.version) || impl.version > 15) {
                reportDeserializeError(impl.isolate);
                return {};
            }
        }
        if (impl.version < 13 && !impl.legacy) {
            reportDeserializeError(impl.isolate);
            return {};
        }
    }
    impl.header = true;
    return Just(true);
}

MaybeLocal<Value> ValueDeserializer::ReadValue(Local<Context> context)
{
    auto& impl = *m_impl;
    if (context.IsEmpty() || context->GetIsolate() != impl.isolate || impl.failed)
        return {};
    // ReadHeader is explicit. Embedders such as Cobalt pair WriteValue
    // and ReadValue directly, leaving the wire version at zero.
    auto value = detail::evaluate(context, [&](State* state) {
        auto item = impl.ev8 ? impl.readAdapterValue(state, impl.nesting)
            : impl.version   ? impl.read(state, impl.nesting)
                             : impl.unversioned(state);
        impl.failed = impl.failed || !item;
        return item.value_or(Native::createUndefined());
    });
    if (!value)
        return {};
    if (impl.failed) {
        if (!impl.isolate->HasPendingException())
            reportDeserializeError(impl.isolate);
        return {};
    }
    return impl.isolate->wrapValue(value.value());
}

uint32_t ValueDeserializer::GetWireFormatVersion() const { return m_impl->version; }

bool ValueDeserializer::ReadUint32(uint32_t* value)
{
    return value && (m_impl->ev8 ? m_impl->read32(*value) : m_impl->integer(*value));
}

bool ValueDeserializer::ReadUint64(uint64_t* value)
{
    return value && (m_impl->ev8 ? m_impl->read64(*value) : m_impl->integer(*value));
}

bool ValueDeserializer::ReadDouble(double* value)
{
    if (!value)
        return false;
    if (!m_impl->ev8)
        return m_impl->number(*value);
    uint64_t bits;
    if (!m_impl->read64(bits))
        return false;
    std::memcpy(value, &bits, sizeof(bits));
    return true;
}

bool ValueDeserializer::ReadRawBytes(size_t length, const void** data)
{
    if (data == nullptr || !m_impl->data || length > m_impl->size - m_impl->cursor)
        return false;
    *data = m_impl->data.value() + m_impl->cursor;
    m_impl->cursor += length;
    return true;
}

} // namespace v8
