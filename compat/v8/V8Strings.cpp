/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace v8 {

static Local<String> makeString(Isolate* isolate, NewStringType type, Escargot::StringRef* value)
{
    if (type == NewStringType::kInternalized)
        value = Escargot::AtomicStringRef::create(isolate->escargotVM(), value)->string();
    return isolate->makeLocal<String>(value);
}

String::String(Escargot::StringRef* value)
    : Name(value)
{
}

Data* String::clone() const { return new String(escargotValue()->asString()); }

MaybeLocal<String> String::NewFromUtf8(Isolate* isolate, const char* data,
                                       NewStringType type, int length)
{
    if (length < -1 || (data == nullptr && length != 0)) {
        return {};
    }
    if (length == 0) {
        return Empty(isolate);
    }
    size_t actualLength = length < 0 ? std::strlen(data) : static_cast<size_t>(length);
    if (actualLength > kMaxLength)
        return {};
    // Avoid creating a large GC-managed decoded buffer only to copy it again
    // when a script is compiled. The VM can compress this backing store once
    // it is cold, while StringRef preserves the usual string API semantics.
    if (actualLength >= 128 * 1024 && Escargot::StringRef::isCompressibleStringEnabled()) {
        return makeString(isolate, type, Escargot::StringRef::createFromUTF8ToCompressibleString(isolate->escargotVM(), data, actualLength));
    }
    return makeString(isolate, type, Escargot::StringRef::createFromUTF8(data, actualLength));
}

MaybeLocal<String> String::NewFromOneByte(Isolate* isolate, const uint8_t* data,
                                          NewStringType type, int length)
{
    if (length < -1 || (data == nullptr && length != 0)) {
        return {};
    }
    if (length == 0) {
        return Empty(isolate);
    }
    size_t actualLength = length < 0
        ? std::strlen(reinterpret_cast<const char*>(data))
        : static_cast<size_t>(length);
    if (actualLength > kMaxLength)
        return {};
    if (actualLength >= 128 * 1024 && Escargot::StringRef::isCompressibleStringEnabled()) {
        return makeString(isolate, type, Escargot::StringRef::createFromLatin1ToCompressibleString(isolate->escargotVM(), data, actualLength));
    }
    return makeString(isolate, type, Escargot::StringRef::createFromLatin1(data, actualLength));
}

MaybeLocal<String> String::NewFromTwoByte(Isolate* isolate, const uint16_t* data,
                                          NewStringType type, int length)
{
    if (length < -1 || (data == nullptr && length != 0))
        return {};
    if (!length)
        return Empty(isolate);
    size_t size = 0;
    if (length < 0) {
        while (data[size])
            ++size;
    } else {
        size = static_cast<size_t>(length);
    }
    if (size > kMaxLength)
        return {};
    // Copy code units directly. A UTF-8 round trip would lose lone surrogates.
    std::u16string text(data, data + size);
    if (size >= 128 * 1024 && Escargot::StringRef::isCompressibleStringEnabled()) {
        return makeString(isolate, type, Escargot::StringRef::createFromUTF16ToCompressibleString(isolate->escargotVM(), text.data(), size));
    }
    return makeString(isolate, type, Escargot::StringRef::createFromUTF16(text.data(), size));
}

Local<String> String::Empty(Isolate* isolate)
{
    return isolate->makeLocal<String>(Escargot::StringRef::emptyString());
}

Local<String> String::Concat(Isolate* isolate, Local<String> left, Local<String> right)
{
    if (left->Length() > kMaxLength - right->Length())
        return {};
    return isolate->makeLocal<String>(Escargot::V8Operations::concat(
        left->escargotValue()->asString(), right->escargotValue()->asString()));
}

Local<String> String::InternalizeString(Isolate* isolate)
{
    return makeString(isolate, NewStringType::kInternalized, escargotValue()->asString());
}

bool String::IsOneByte() const
{
    return escargotValue()->asString()->has8BitContent();
}

bool String::ContainsOnlyOneByte() const
{
    if (IsOneByte())
        return true;
    auto data = escargotValue()->asString()->stringBufferAccessData();
    for (size_t i = 0; i < data.length; ++i) {
        if (data.charAt(i) > 0xff)
            return false;
    }
    return true;
}

bool String::StringEquals(Local<String> other) const
{
    return !other.IsEmpty() && escargotValue()->asString()->equals(other->escargotValue()->asString());
}

int String::Length() const
{
    return static_cast<int>(escargotValue()->asString()->length());
}

namespace {
using StringData = Escargot::StringRef::StringBufferAccessDataRef;

template <typename Unit>
size_t writeUnits(const StringData& data, Unit* out, size_t offset, size_t limit)
{
    if (offset >= data.length)
        return 0;
    size_t count = std::min(limit, data.length - offset);
    if (data.has8BitContent == (sizeof(Unit) == 1)) {
        const auto* bytes = static_cast<const uint8_t*>(data.buffer);
        std::memcpy(out, bytes + offset * sizeof(Unit), count * sizeof(Unit));
    } else {
        for (size_t i = 0; i < count; ++i)
            out[i] = static_cast<Unit>(data.charAt(offset + i));
    }
    return count;
}

template <typename Unit>
int writeLegacy(Escargot::StringRef* string, Unit* buffer, int start, int length, int options)
{
    if (!buffer || start < 0 || length < -1)
        return 0;
    size_t limit = length < 0 ? std::numeric_limits<size_t>::max() : static_cast<size_t>(length);
    size_t written = writeUnits(string->stringBufferAccessData(), buffer, start, limit);
    if (written < limit && !(options & String::NO_NULL_TERMINATION))
        buffer[written] = 0;
    return static_cast<int>(written);
}

struct Utf8Result {
    size_t bytes;
    size_t units;
};

// Share the exact same surrogate handling between sizing and writing.
// The legacy writer allows a final lone lead surrogate in WTF-8 mode.
template <bool measure>
Utf8Result encodeUtf8(const StringData& data, char* out, size_t capacity, bool replace, bool legacy)
{
    size_t written = 0;
    size_t i = 0;
    while (i < data.length) {
        uint32_t point = data.charAt(i);
        size_t units = 1;
        if (point >= 0xd800 && point <= 0xdfff) {
            if (point < 0xdc00 && i + 1 < data.length) {
                uint32_t next = data.charAt(i + 1);
                if (next >= 0xdc00 && next <= 0xdfff && (!legacy || replace || capacity - written >= 4)) {
                    point = 0x10000 + ((point - 0xd800) << 10) + next - 0xdc00;
                    units = 2;
                }
            }
            if (units == 1 && replace)
                point = 0xfffd;
        }
        size_t width = point < 0x80 ? 1 : point < 0x800 ? 2
            : point < 0x10000                           ? 3
                                                        : 4;
        if (width > capacity - written)
            break;
        if constexpr (!measure) {
            if (width == 1) {
                out[written] = static_cast<char>(point);
            } else {
                for (size_t j = width - 1; j > 0; --j) {
                    out[written + j] = static_cast<char>(0x80 | (point & 0x3f));
                    point >>= 6;
                }
                unsigned prefix = width == 2 ? 0xc0 : width == 3 ? 0xe0
                                                                 : 0xf0;
                out[written] = static_cast<char>(prefix | point);
            }
        }
        written += width;
        i += units;
    }
    return { written, i };
}

} // namespace

int String::Utf8Length(Isolate* isolate) const
{
    return static_cast<int>(Utf8LengthV2(isolate));
}

size_t String::Utf8LengthV2(Isolate*) const
{
    auto data = escargotValue()->asString()->stringBufferAccessData();
    return encodeUtf8<true>(data, nullptr, std::numeric_limits<size_t>::max(), false, false).bytes;
}

int String::WriteUtf8(Isolate*, char* buffer, int length, int* ncharsRef, int options) const
{
    if (!buffer || length < -1)
        return 0;
    auto data = escargotValue()->asString()->stringBufferAccessData();
    size_t capacity = length < 0 ? std::numeric_limits<size_t>::max() : static_cast<size_t>(length);
    auto result = encodeUtf8<false>(data, buffer, capacity, options & REPLACE_INVALID_UTF8, true);
    if (ncharsRef)
        *ncharsRef = static_cast<int>(result.units);
    if (!(options & NO_NULL_TERMINATION) && result.units == data.length && result.bytes < capacity)
        buffer[result.bytes++] = '\0';
    return static_cast<int>(result.bytes);
}

size_t String::WriteUtf8V2(Isolate*, char* buffer, size_t capacity, int flags, size_t* processed) const
{
    const bool terminate = capacity && (flags & WriteFlags::kNullTerminate);
    auto data = escargotValue()->asString()->stringBufferAccessData();
    auto result = encodeUtf8<false>(data, buffer, capacity - terminate, flags & WriteFlags::kReplaceInvalidUtf8, false);
    if (processed)
        *processed = result.units;
    if (terminate)
        buffer[result.bytes++] = '\0';
    return result.bytes;
}

int String::Write(Isolate*, uint16_t* buffer, int start, int length, int options) const
{
    return writeLegacy(escargotValue()->asString(), buffer, start, length, options);
}

int String::WriteOneByte(Isolate*, uint8_t* buffer, int start, int length, int options) const
{
    return writeLegacy(escargotValue()->asString(), buffer, start, length, options);
}

void String::WriteV2(Isolate*, uint32_t offset, uint32_t length, uint16_t* buffer, int flags) const
{
    auto count = writeUnits(escargotValue()->asString()->stringBufferAccessData(), buffer, offset, length);
    if (flags & WriteFlags::kNullTerminate)
        buffer[count] = 0;
}

void String::WriteOneByteV2(Isolate*, uint32_t offset, uint32_t length, uint8_t* buffer, int flags) const
{
    auto count = writeUnits(escargotValue()->asString()->stringBufferAccessData(), buffer, offset, length);
    if (flags & WriteFlags::kNullTerminate)
        buffer[count] = 0;
}

String::Value::Value(Isolate* isolate, Local<v8::Value> value)
{
    if (value.IsEmpty())
        return;
    HandleScope handles(isolate);
    TryCatch conversion(isolate);
    Local<String> string;
    if (value->IsString()) {
        string = value.As<String>();
    } else {
        auto context = isolate->GetCurrentContext();
        if (context.IsEmpty() || !value->ToString(context).ToLocal(&string))
            return;
    }
    auto buffer = string->escargotValue()->asString()->stringBufferAccessData();
    m_text.resize(buffer.length + 1);
    for (size_t i = 0; i < buffer.length; ++i)
        m_text[i] = buffer.charAt(i);
}

String::ValueView::ValueView(Isolate*, Local<v8::String> str)
    : m_buffer(str->escargotValue()->asString()->stringBufferAccessData())
{
}

String::Utf8Value::Utf8Value(Isolate* isolate, Local<v8::Value> value)
{
    if (value.IsEmpty()) {
        return;
    }
    if (value->IsString()) {
        m_text = value->escargotValue()->asString()->toStdUTF8String();
        return;
    }
    HandleScope handles(isolate);
    TryCatch conversion(isolate);
    Local<Context> context = isolate->GetCurrentContext();
    if (!context.IsEmpty()) {
        Local<String> converted;
        if (value->ToString(context).ToLocal(&converted)) {
            m_text = converted->escargotValue()->asString()->toStdUTF8String();
        }
    }
}

template <typename Resource>
MaybeLocal<String> String::newExternal(Isolate* isolate, Resource* resource)
{
    if (!resource || resource->length() > kMaxLength)
        return {};
    if (!resource->length()) {
        resource->Dispose();
        return Empty(isolate);
    }
    if (!resource->IsCacheable())
        resource->Lock();
    if (!resource->data()) {
        if (!resource->IsCacheable())
            resource->Unlock();
        return {};
    }
    auto make = [resource]() {
        if constexpr (std::is_same_v<Resource, ExternalOneByteStringResource>) {
            return Escargot::StringRef::createExternalFromLatin1(
                reinterpret_cast<const uint8_t*>(resource->data()), resource->length());
        } else {
            return Escargot::StringRef::createExternalFromUTF16(
                reinterpret_cast<const char16_t*>(resource->data()), resource->length());
        }
    };
    auto* string = make();
    isolate->registerExternalString(string, resource);
    return isolate->makeLocal<String>(string);
}

MaybeLocal<String> String::NewExternalOneByte(Isolate* isolate, ExternalOneByteStringResource* resource)
{
    return newExternal(isolate, resource);
}

MaybeLocal<String> String::NewExternalTwoByte(Isolate* isolate, ExternalStringResource* resource)
{
    return newExternal(isolate, resource);
}

bool String::CanMakeExternal() const
{
    return !owner()->externalResource(escargotValue()->asString())
        && Escargot::V8Operations::canReplaceBuffer(escargotValue()->asString());
}

bool String::CanMakeExternal(Encoding encoding) const
{
    return encoding == (IsOneByte() ? ONE_BYTE_ENCODING : TWO_BYTE_ENCODING) && CanMakeExternal();
}

template <typename Resource>
bool String::makeExternal(Resource* resource)
{
    constexpr bool oneByte = std::is_same_v<Resource, ExternalOneByteStringResource>;
    if (!resource || !CanMakeExternal(oneByte ? ONE_BYTE_ENCODING : TWO_BYTE_ENCODING))
        return false;
    auto* string = escargotValue()->asString();
    if (!resource->IsCacheable())
        resource->Lock();
    if (!Escargot::V8Operations::replaceBuffer(string, resource->data(), resource->length(), oneByte)) {
        if (!resource->IsCacheable())
            resource->Unlock();
        return false;
    }
    owner()->registerExternalString(string, resource);
    return true;
}

bool String::MakeExternal(ExternalOneByteStringResource* resource)
{
    return makeExternal(resource);
}

bool String::MakeExternal(ExternalStringResource* resource)
{
    return makeExternal(resource);
}

bool String::IsExternal() const
{
#ifdef ESCARGOT_V8_COMPAT_COBALT
    // The deprecated V8 8.8 query covers two-byte external strings only.
    return IsExternalTwoByte();
#else
    return owner()->externalResource(escargotValue()->asString()).has_value();
#endif
}

bool String::IsExternalOneByte() const
{
    return IsOneByte() && owner()->externalResource(escargotValue()->asString()).has_value();
}

bool String::IsExternalTwoByte() const
{
    return !IsOneByte() && owner()->externalResource(escargotValue()->asString()).has_value();
}

String::ExternalStringResourceBase* String::GetExternalStringResourceBase(Encoding* encoding) const
{
    if (encoding)
        *encoding = IsOneByte() ? ONE_BYTE_ENCODING : TWO_BYTE_ENCODING;
    return owner()->externalResource(escargotValue()->asString()).value_or(nullptr);
}

String::ExternalStringResource* String::GetExternalStringResource() const
{
    return !IsOneByte() ? static_cast<ExternalStringResource*>(GetExternalStringResourceBase(nullptr)) : nullptr;
}

const String::ExternalOneByteStringResource* String::GetExternalOneByteStringResource() const
{
    return IsOneByte() ? static_cast<ExternalOneByteStringResource*>(GetExternalStringResourceBase(nullptr)) : nullptr;
}

} // namespace v8
