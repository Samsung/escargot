/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8.h"

#include <cstring>
#include <iterator>
#include <limits>
#include <unordered_map>

namespace v8 {
namespace {

constexpr uint8_t kMagic[] = { 'E', 'V', '8', 'C', 1 };
constexpr uint32_t kMaxItems = 1000000;
constexpr unsigned kMaxDepth = 512;

enum class Tag : uint8_t {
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

enum class ViewKind : uint8_t {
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

void append32(std::vector<uint8_t>& bytes, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) {
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
}

void append64(std::vector<uint8_t>& bytes, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) {
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
}

void appendString(std::vector<uint8_t>& bytes, const std::string& value)
{
    append32(bytes, static_cast<uint32_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}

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

} // namespace

struct ValueSerializer::Impl {
    Isolate* isolate;
    Optional<Delegate*> delegate;
    std::vector<uint8_t> bytes;
    std::unordered_map<const void*, uint32_t> objectIds;
    // Getters can return temporary objects. Keep each identity alive until
    // Release, including between successive WriteValue calls.
    std::vector<Escargot::PersistentRefHolder<Escargot::ValueRef>> objects;

    bool writeValue(Escargot::ExecutionStateRef* state,
                    Escargot::ValueRef* value, unsigned depth)
    {
        if (depth > kMaxDepth) {
            return false;
        }
        if (value->isUndefined()) {
            bytes.push_back(static_cast<uint8_t>(Tag::Undefined));
            return true;
        }
        if (value->isNull()) {
            bytes.push_back(static_cast<uint8_t>(Tag::Null));
            return true;
        }
        if (value->isBoolean()) {
            bytes.push_back(static_cast<uint8_t>(value->asBoolean()
                                                     ? Tag::True
                                                     : Tag::False));
            return true;
        }
        if (value->isNumber()) {
            bytes.push_back(static_cast<uint8_t>(Tag::Number));
            double number = value->asNumber();
            uint64_t bits;
            std::memcpy(&bits, &number, sizeof(bits));
            append64(bytes, bits);
            return true;
        }
        if (value->isString()) {
            std::string string = value->asString()->toStdUTF8String();
            if (string.size() > std::numeric_limits<uint32_t>::max()) {
                return false;
            }
            bytes.push_back(static_cast<uint8_t>(Tag::String));
            appendString(bytes, string);
            return true;
        }
        if (!value->isObject() || value->isFunctionObject()) {
            return false;
        }
        auto found = objectIds.find(value);
        if (found != objectIds.end()) {
            bytes.push_back(static_cast<uint8_t>(Tag::Reference));
            append32(bytes, found->second);
            return true;
        }
        if (objectIds.size() >= kMaxItems) {
            return false;
        }
        uint32_t id = static_cast<uint32_t>(objectIds.size());
        objects.emplace_back(value);
        objectIds.emplace(value, id);

        if (value->isSharedArrayBufferObject()) {
            if (!delegate.has_value()) {
                return false;
            }
            HandleScope scope(isolate);
            auto buffer = isolate->makeLocal<SharedArrayBuffer>(
                value->asSharedArrayBufferObject());
            auto maybeId = delegate.value()->GetSharedArrayBufferId(isolate, buffer);
            if (maybeId.IsNothing()) {
                return false;
            }
            bytes.push_back(static_cast<uint8_t>(Tag::SharedArrayBuffer));
            append32(bytes, id);
            append32(bytes, maybeId.FromJust());
            return true;
        }
        if (value->isArrayBufferObject()) {
            auto* buffer = value->asArrayBufferObject();
            if (buffer->byteLength() > std::numeric_limits<uint32_t>::max()) {
                return false;
            }
            bytes.push_back(static_cast<uint8_t>(Tag::ArrayBuffer));
            append32(bytes, id);
            append32(bytes, static_cast<uint32_t>(buffer->byteLength()));
            auto* data = buffer->rawBuffer();
            if (buffer->byteLength() != 0) {
                bytes.insert(bytes.end(), data, data + buffer->byteLength());
            }
            return true;
        }
        if (value->isArrayBufferView()) {
            auto* view = value->asArrayBufferView();
            ViewKind kind;
            if (value->isInt8ArrayObject())
                kind = ViewKind::Int8;
            else if (value->isUint8ArrayObject())
                kind = ViewKind::Uint8;
            else if (value->isUint8ClampedArrayObject())
                kind = ViewKind::Uint8Clamped;
            else if (value->isInt16ArrayObject())
                kind = ViewKind::Int16;
            else if (value->isUint16ArrayObject())
                kind = ViewKind::Uint16;
            else if (value->isInt32ArrayObject())
                kind = ViewKind::Int32;
            else if (value->isUint32ArrayObject())
                kind = ViewKind::Uint32;
            else if (value->isFloat32ArrayObject())
                kind = ViewKind::Float32;
            else if (value->isFloat64ArrayObject())
                kind = ViewKind::Float64;
            else if (value->isDataViewObject())
                kind = ViewKind::DataView;
            else
                return false;
            if (view->byteOffset() > std::numeric_limits<uint32_t>::max()
                || view->byteLength() > std::numeric_limits<uint32_t>::max()) {
                return false;
            }
            bytes.push_back(static_cast<uint8_t>(Tag::View));
            append32(bytes, id);
            bytes.push_back(static_cast<uint8_t>(kind));
            append32(bytes, static_cast<uint32_t>(view->byteOffset()));
            append32(bytes, static_cast<uint32_t>(view->byteLength()));
            return writeValue(state, view->buffer(), depth + 1);
        }
        if (value->isDateObject()) {
            bytes.push_back(static_cast<uint8_t>(Tag::Date));
            append32(bytes, id);
            double number = value->asDateObject()->primitiveValue();
            uint64_t bits;
            std::memcpy(&bits, &number, sizeof(bits));
            append64(bytes, bits);
            return true;
        }

        bool isArray = value->isArrayObject();
        auto* object = value->asObject();
        auto* keys = object->ownPropertyKeys(state);
        if (keys->size() > kMaxItems) {
            return false;
        }
        bytes.push_back(static_cast<uint8_t>(isArray ? Tag::Array : Tag::Object));
        append32(bytes, id);
        if (isArray) {
            uint64_t length = object->length(state);
            if (length > kMaxItems) {
                return false;
            }
            append32(bytes, static_cast<uint32_t>(length));
        }
        size_t countOffset = bytes.size();
        append32(bytes, 0);
        uint32_t count = 0;
        auto* enumerable = Escargot::StringRef::createFromASCII("enumerable");
        for (size_t i = 0; i < keys->size(); ++i) {
            auto* key = keys->at(i);
            if (!key->isString()) {
                continue;
            }
            auto* descriptor = object->getOwnPropertyDescriptor(state, key);
            if (descriptor->isUndefined() || !descriptor->asObject()->get(state, enumerable)->toBoolean(state)) {
                continue;
            }
            std::string name = key->asString()->toStdUTF8String();
            if (name.size() > std::numeric_limits<uint32_t>::max()) {
                return false;
            }
            appendString(bytes, name);
            if (!writeValue(state, object->get(state, key), depth + 1)) {
                return false;
            }
            ++count;
        }
        for (unsigned i = 0; i < 4; ++i) {
            bytes[countOffset + i] = static_cast<uint8_t>(count >> (i * 8));
        }
        return true;
    }
};

Maybe<bool> ValueSerializer::Delegate::WriteHostObject(Isolate*, Local<Object>)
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
    : m_impl(new Impl{ isolate, delegate == nullptr ? Optional<Delegate*>() : Optional<Delegate*>(delegate), {}, {}, {} })
{
}

ValueSerializer::~ValueSerializer() = default;

void ValueSerializer::WriteHeader()
{
    if (m_impl->bytes.empty()) {
        m_impl->bytes.insert(m_impl->bytes.end(), std::begin(kMagic),
                             std::end(kMagic));
    }
}

Maybe<bool> ValueSerializer::WriteValue(Local<Context> context, Local<Value> value)
{
    if (context.IsEmpty() || value.IsEmpty()) {
        return Maybe<bool>(false);
    }
    WriteHeader();
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Impl* impl,
           Escargot::ValueRef* input) -> Escargot::ValueRef* {
            return Escargot::ValueRef::create(impl->writeValue(state, input, 0));
        },
        m_impl.get(), value->escargotValue());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    bool success = result.result->asBoolean();
    if (!success) {
        reportCloneError(m_impl->isolate, m_impl->delegate.value_or(nullptr));
    }
    return Maybe<bool>(success);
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

void ValueSerializer::WriteUint32(uint32_t value) { append32(m_impl->bytes, value); }
void ValueSerializer::WriteUint64(uint64_t value) { append64(m_impl->bytes, value); }
void ValueSerializer::WriteDouble(double value)
{
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    append64(m_impl->bytes, bits);
}
void ValueSerializer::WriteRawBytes(const void* source, size_t length)
{
    if (source != nullptr) {
        auto* bytes = static_cast<const uint8_t*>(source);
        m_impl->bytes.insert(m_impl->bytes.end(), bytes, bytes + length);
    }
}

struct ValueDeserializer::Impl {
    Isolate* isolate;
    Optional<Delegate*> delegate;
    Optional<const uint8_t*> data;
    size_t size;
    size_t cursor = 0;
    bool failed = false;
    std::vector<Escargot::PersistentRefHolder<Escargot::ValueRef>> objects;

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
    Optional<Escargot::ValueRef*> readValue(Escargot::ExecutionStateRef* state,
                                            unsigned depth)
    {
        if (!data || depth > kMaxDepth || cursor >= size)
            return {};
        Tag tag = static_cast<Tag>(data.value()[cursor++]);
        if (tag == Tag::Undefined)
            return Escargot::ValueRef::createUndefined();
        if (tag == Tag::Null)
            return Escargot::ValueRef::createNull();
        if (tag == Tag::False)
            return Escargot::ValueRef::create(false);
        if (tag == Tag::True)
            return Escargot::ValueRef::create(true);
        if (tag == Tag::Number) {
            uint64_t bits;
            if (!read64(bits))
                return {};
            double number;
            std::memcpy(&number, &bits, sizeof(number));
            return Escargot::ValueRef::create(number);
        }
        if (tag == Tag::String) {
            std::string string;
            if (!readString(string))
                return {};
            return Escargot::StringRef::createFromUTF8(string.data(), string.size());
        }
        if (tag == Tag::Reference) {
            uint32_t id;
            if (!read32(id) || id >= objects.size() || !objects[id].get())
                return {};
            return objects[id].get();
        }
        uint32_t id;
        if (!read32(id) || id != objects.size() || id >= kMaxItems)
            return {};
        if (tag == Tag::ArrayBuffer) {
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
        if (tag == Tag::SharedArrayBuffer) {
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
        if (tag == Tag::Date) {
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
        if (tag == Tag::View) {
            if (cursor >= size)
                return {};
            ViewKind kind = static_cast<ViewKind>(data.value()[cursor++]);
            uint32_t offset, length;
            if (!read32(offset) || !read32(length))
                return {};
            // The backing buffer is serialized immediately after the view.
            // Reserve the view ID so its backing buffer receives the next ID.
            objects.emplace_back();
            auto backing = readValue(state, depth + 1);
            if (!backing || !backing.value()->isArrayBuffer())
                return {};
            auto* buffer = backing.value()->asArrayBuffer();
            if (offset > buffer->byteLength()
                || length > buffer->byteLength() - offset)
                return {};
            Escargot::ArrayBufferViewRef* view;
            size_t elementSize = 1;
            switch (kind) {
            case ViewKind::Int8:
                view = Escargot::Int8ArrayObjectRef::create(state);
                break;
            case ViewKind::Uint8:
                view = Escargot::Uint8ArrayObjectRef::create(state);
                break;
            case ViewKind::Uint8Clamped:
                view = Escargot::Uint8ClampedArrayObjectRef::create(state);
                break;
            case ViewKind::Int16:
                view = Escargot::Int16ArrayObjectRef::create(state);
                elementSize = 2;
                break;
            case ViewKind::Uint16:
                view = Escargot::Uint16ArrayObjectRef::create(state);
                elementSize = 2;
                break;
            case ViewKind::Int32:
                view = Escargot::Int32ArrayObjectRef::create(state);
                elementSize = 4;
                break;
            case ViewKind::Uint32:
                view = Escargot::Uint32ArrayObjectRef::create(state);
                elementSize = 4;
                break;
            case ViewKind::Float32:
                view = Escargot::Float32ArrayObjectRef::create(state);
                elementSize = 4;
                break;
            case ViewKind::Float64:
                view = Escargot::Float64ArrayObjectRef::create(state);
                elementSize = 8;
                break;
            case ViewKind::DataView:
                view = Escargot::DataViewObjectRef::create(state);
                break;
            default:
                return {};
            }
            if (kind != ViewKind::DataView && (offset % elementSize != 0 || length % elementSize != 0))
                return {};
            view->setBuffer(buffer, offset, length, length / elementSize);
            objects[id].reset(view);
            return view;
        }
        if (tag != Tag::Object && tag != Tag::Array)
            return {};
        uint32_t length = 0;
        if (tag == Tag::Array && (!read32(length) || length > kMaxItems))
            return {};
        uint32_t count;
        if (!read32(count) || count > kMaxItems)
            return {};
        Escargot::ObjectRef* object = tag == Tag::Array
            ? static_cast<Escargot::ObjectRef*>(Escargot::ArrayObjectRef::create(state, length))
            : Escargot::ObjectRef::create(state);
        if (!remember(id, object))
            return {};
        for (uint32_t i = 0; i < count; ++i) {
            std::string key;
            if (!readString(key))
                return {};
            auto value = readValue(state, depth + 1);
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

Maybe<bool> ValueDeserializer::ReadHeader(Local<Context>)
{
    if (m_impl->cursor != 0 || m_impl->size < sizeof(kMagic)
        || !m_impl->data
        || std::memcmp(m_impl->data.value(), kMagic, sizeof(kMagic)) != 0) {
        return Maybe<bool>(false);
    }
    m_impl->cursor = sizeof(kMagic);
    return Maybe<bool>(true);
}

MaybeLocal<Value> ValueDeserializer::ReadValue(Local<Context> context)
{
    if (context.IsEmpty())
        return {};
    if (m_impl->cursor == 0 && !ReadHeader(context).FromMaybe(false)) {
        reportDeserializeError(m_impl->isolate);
        return {};
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state, Impl* impl) -> Escargot::ValueRef* {
            auto value = impl->readValue(state, 0);
            impl->failed = !value;
            return value.value_or(Escargot::ValueRef::createUndefined());
        },
        m_impl.get());
    if (!result.isSuccessful()) {
        context->GetIsolate()->setException(result);
        return {};
    }
    if (m_impl->failed) {
        reportDeserializeError(m_impl->isolate);
        return {};
    }
    return context->GetIsolate()->wrapValue(result.result);
}

uint32_t ValueDeserializer::GetWireFormatVersion() const { return 1; }
bool ValueDeserializer::ReadUint32(uint32_t* value)
{
    return value != nullptr && m_impl->read32(*value);
}
bool ValueDeserializer::ReadUint64(uint64_t* value)
{
    return value != nullptr && m_impl->read64(*value);
}
bool ValueDeserializer::ReadDouble(double* value)
{
    uint64_t bits;
    if (value == nullptr || !m_impl->read64(bits))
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
