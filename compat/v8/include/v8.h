/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_COMPAT_H
#define ESCARGOT_V8_COMPAT_H

#include <EscargotPublic.h>
#include "cppgc/common.h"
#include "v8-sandbox.h"
#include "v8-source-location.h"
#include "v8-value-serializer-version.h"
#include "v8-version.h"

#include <array>
#include <atomic>
#include <functional>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <thread>
#include <utility>
#include <vector>

namespace Escargot {
class ByteCodeBlock;
class V8ShapeRef;
struct WASMModuleData;
} // namespace Escargot

namespace v8 {

class Isolate;
class CppHeap;
class CpuProfile;

namespace detail {
struct CpuProfiles;
struct CodeListeners;
struct Failure {
    static void api(const char* location, const char* message);
    [[noreturn]] static void fatal(const char* file, int line, const char* message);
    [[noreturn]] static void outOfMemory(Isolate* isolate, const char* location);
    static void check(const char* file, int line, const char* message);
};
} // namespace detail

class CFunction;
class SnapshotCreator;
class ExternalResourceVisitor;
class PersistentHandleVisitor;
class PromiseRejectMessage;
struct OOMDetails;
class Context;
class Value;
class Primitive;
class Numeric;
class Integer;
class Int32;
class Uint32;
class BigInt;
class Name;
class String;
class Private;
class Symbol;
class Boolean;
class Number;
class Object;
class Map;
class Set;
class Proxy;
class RegExp;
class Array;
class ArrayBuffer;
class WasmModuleObject;
class WasmMemoryObject;
class WasmStreaming;
class SharedArrayBuffer;
class BackingStore;
class PageAllocator;
class ArrayBufferView;
class TypedArray;
class DataView;
class Date;
class ValueSerializer;
class ValueDeserializer;
class Promise;
class External;
class Script;
class Module;
class ModuleRequest;
class UnboundModuleScript;
class FixedArray;
class UnboundScript;
class ScriptOrigin;
class ScriptOrModule;
class PrimitiveArray;
class Function;
class FunctionTemplate;
class Signature;
using AccessorSignature = Signature;
class ObjectTemplate;
class Message;
class Exception;
class EmbedderHeapTracer;
namespace metrics {
class Recorder;
struct LongTaskStats;
} // namespace metrics
class TracedGlobalBase;
class EmbedderRootsHandler;
class Platform;
class MicrotaskQueue;
class MicrotasksScope;
class TryCatch;
#define ESCARGOT_V8_TYPED_ARRAY_LIST(F)                    \
    F(Int8Array, Int8ArrayObject, int8_t)                  \
    F(Uint8Array, Uint8ArrayObject, uint8_t)               \
    F(Uint8ClampedArray, Uint8ClampedArrayObject, uint8_t) \
    F(Int16Array, Int16ArrayObject, int16_t)               \
    F(Uint16Array, Uint16ArrayObject, uint16_t)            \
    F(Int32Array, Int32ArrayObject, int32_t)               \
    F(Uint32Array, Uint32ArrayObject, uint32_t)            \
    F(BigInt64Array, BigInt64ArrayObject, int64_t)         \
    F(BigUint64Array, BigUint64ArrayObject, uint64_t)      \
    F(Float16Array, Float16ArrayObject, uint16_t)          \
    F(Float32Array, Float32ArrayObject, float)             \
    F(Float64Array, Float64ArrayObject, double)
template <typename T>
class Global;
template <typename T>
class NonCopyablePersistentTraits;
template <typename T>
struct CopyablePersistentTraits;
template <typename T, typename M = NonCopyablePersistentTraits<T>>
class Persistent;
template <typename T>
class PersistentBase;
template <typename T, bool reference = false>
class TracedGlobal;
using TracedReferenceBase = TracedGlobalBase;
template <typename T>
using BasicTracedReference = TracedGlobal<T, true>;
template <typename T>
using TracedReference = BasicTracedReference<T>;

class Data;

template <typename T>
class Local {
public:
    Local() = default;
    explicit Local(T* value)
        : m_value(value)
    {
    }

    template <typename U, typename = typename std::enable_if<std::is_convertible<U*, T*>::value>::type>
    Local(Local<U> other)
        : Local(other.get())
    {
    }

    bool IsEmpty() const { return get() == nullptr; }
    void Clear() { m_value = {}; }
    T* operator->() const { return get(); }
    T* operator*() const { return get(); }
    T* get() const { return m_value.unwrap(); }

    template <typename U>
    Local<U> As() const
    {
        // Some JS values have two independent API views, such as numeric
        // handles in the signed/unsigned overlap and callable proxies.
        if constexpr ((std::is_same_v<T, Data> || std::is_same_v<T, Script>) && std::is_base_of_v<Value, U>) {
            if (IsEmpty())
                return {};
            auto view = get()->valueView();
            return view ? Local<Value>(view.value()).template As<U>() : Local<U>();
        } else if constexpr ((std::is_same_v<U, Int32> || std::is_same_v<U, Uint32>
                              || std::is_same_v<U, Function> || std::is_same_v<U, Proxy>)
                             && !std::is_same_v<T, U>) {
            return IsEmpty() ? Local<U>() : Local<U>(U::Cast(static_cast<Value*>(get())));
        } else {
            return Local<U>(static_cast<U*>(get()));
        }
    }

    template <typename U>
    bool operator==(Local<U> other) const
    {
        if (IsEmpty() || other.IsEmpty()) {
            return IsEmpty() && other.IsEmpty();
        }
        return get()->identity() == other->identity();
    }

    template <typename U>
    bool operator!=(Local<U> other) const
    {
        return !(*this == other);
    }

    template <typename U>
    bool operator==(const PersistentBase<U>& other) const { return other == *this; }
    template <typename U>
    bool operator!=(const PersistentBase<U>& other) const { return !(*this == other); }

    template <typename U>
    static Local<T> Cast(Local<U> other)
    {
        return other.template As<T>();
    }

    template <typename U>
    static Local<T> New(Isolate* isolate, const PersistentBase<U>& global);
    template <typename U, bool reference>
    static Local<T> New(Isolate* isolate, const TracedGlobal<U, reference>& global);
    static Local<T> New(Isolate* isolate, Local<T> value);

private:
    internal::Optional<T*> m_value;
};

static_assert(sizeof(Local<Value>) == sizeof(void*) && std::is_trivially_copyable_v<Local<Value>>,
              "Node-API requires a trivially copyable one-word local handle");

// Local handles are already rooted by the surrounding HandleScope.
template <typename T>
class LocalVector : public std::vector<Local<T>> {
public:
    explicit LocalVector(Isolate*, size_t size = 0)
        : std::vector<Local<T>>(size)
    {
    }
    explicit LocalVector(Isolate*, std::initializer_list<Local<T>> values)
        : std::vector<Local<T>>(values)
    {
    }
};

template <typename T>
class MaybeLocal {
public:
    MaybeLocal() = default;
    MaybeLocal(Local<T> value)
        : m_value(value)
    {
    }
    template <typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    MaybeLocal(Local<U> value)
        : m_value(value)
    {
    }
    template <typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    MaybeLocal(MaybeLocal<U> value)
        : m_value(value.FromMaybe(Local<U>()))
    {
    }
    bool IsEmpty() const { return m_value.IsEmpty(); }
    template <typename U, typename = typename std::enable_if<std::is_convertible<T*, U*>::value>::type>
    bool ToLocal(Local<U>* out) const
    {
        if (IsEmpty()) {
            *out = Local<U>();
            return false;
        }
        *out = Local<U>(m_value);
        return true;
    }
    template <typename U>
    static MaybeLocal<T> Cast(MaybeLocal<U> value)
    {
        return value.IsEmpty() ? MaybeLocal<T>() : MaybeLocal<T>(Local<T>::Cast(value.ToLocalChecked()));
    }
    template <typename U>
    MaybeLocal<U> As() const { return MaybeLocal<U>::Cast(*this); }
    template <typename U, typename = std::enable_if_t<std::is_convertible_v<T*, U*>>>
    Local<U> FromMaybe(Local<U> fallback) const { return IsEmpty() ? fallback : Local<U>(m_value); }
    Local<T> FromMaybe(Local<T> fallback) const { return IsEmpty() ? fallback : m_value; }
    Local<T> ToLocalChecked() const
    {
        if (IsEmpty())
            detail::Failure::api("v8::ToLocalChecked", "Empty MaybeLocal");
        return m_value;
    }

private:
    Local<T> m_value;
};

template <typename T>
class Maybe {
public:
    Maybe() = default;
    Maybe(T value)
        : m_value(value)
    {
    }
    bool IsNothing() const { return !m_value.has_value(); }
    bool IsJust() const { return m_value.has_value(); }
    bool operator==(const Maybe& other) const { return m_value == other.m_value; }
    bool operator!=(const Maybe& other) const { return !(*this == other); }
    bool To(T* out) const
    {
        if (!m_value.has_value()) {
            return false;
        }
        *out = m_value.value();
        return true;
    }
    T FromMaybe(T fallback) const { return m_value.value_or(fallback); }
    T FromJust() const
    {
        if (m_value)
            return m_value.value();
        detail::Failure::api("v8::FromJust", "Maybe value is Nothing");
        if constexpr (std::is_default_constructible_v<T>)
            return T{};
        else
            detail::Failure::fatal(__FILE__, __LINE__, "Missing non-default-constructible Maybe value");
    }
    T ToChecked() const { return FromJust(); }
    void Check() const
    {
        if (!m_value)
            detail::Failure::api("v8::FromJust", "Maybe value is Nothing");
    }

private:
    Optional<T> m_value;
};

template <>
class Maybe<void> {
public:
    Maybe() = default;
    bool IsNothing() const { return !m_valid; }
    bool IsJust() const { return m_valid; }
    bool operator==(const Maybe& other) const { return m_valid == other.m_valid; }
    bool operator!=(const Maybe& other) const { return !(*this == other); }
    void Check() const
    {
        if (!m_valid)
            detail::Failure::api("v8::FromJust", "Maybe value is Nothing");
    }

private:
    friend Maybe<void> JustVoid();
    bool m_valid = false;
};

inline Maybe<void> JustVoid()
{
    Maybe<void> result;
    result.m_valid = true;
    return result;
}

template <typename T>
Maybe<T> Nothing()
{
    return {};
}

template <typename T>
Maybe<T> Just(const T& value)
{
    return Maybe<T>(value);
}

namespace detail {
// Storing a cloned API wrapper would create an independent persistent
// root. Keep the native references in scanned memory owned by the JS
// object and reconstruct a handle only when a field is read.
struct StoredField {
    virtual Data* load() const = 0;

    template <typename Factory>
    static StoredField* create(Factory factory)
    {
        static_assert(std::is_trivially_destructible_v<Factory>);
        struct Entry final : StoredField {
            explicit Entry(Factory factory)
                : factory(factory)
            {
            }
            Data* load() const override { return factory(); }
            Factory factory;
        };
        return new (Escargot::Memory::gcMalloc(sizeof(Entry))) Entry(factory);
    }
};

#if defined(ESCARGOT_V8_COMPAT_COBALT)
using InternalFieldType = Value;
using PrimitiveCastInput = Value;
#else
using InternalFieldType = Data;
using PrimitiveCastInput = Data;
#endif
} // namespace detail

class Data {
public:
    virtual ~Data() = default;
    virtual bool IsValue() const { return false; }
    virtual Optional<Value*> valueView() { return {}; }
    virtual bool isWeakReference() const { return false; }
    virtual bool IsContext() const { return false; }
    virtual bool IsFixedArray() const { return false; }
    virtual bool IsModule() const { return false; }
    virtual bool IsModuleRequest() const { return false; }
    virtual bool IsFunctionTemplate() const { return false; }
    virtual bool IsObjectTemplate() const { return false; }
    virtual bool IsPrivate() const { return false; }
    virtual Data* clone() const = 0;
    virtual Optional<detail::StoredField*> storeField() const { return {}; }
    virtual const void* identity() const = 0;
    virtual Optional<Escargot::ValueRef*> nativeValue() const { return {}; }
    virtual void setWeakReference() {}
    virtual void clearWeakReference() {}
    void setOwner(Isolate* isolate) { m_owner = isolate; }
    Isolate* owner() const
    {
        if (!m_owner.has_value())
            detail::Failure::fatal(__FILE__, __LINE__, "Local handle has no owning isolate");
        return m_owner.value();
    }

private:
    Optional<Isolate*> m_owner;
};

class TypecheckWitness {
public:
    explicit TypecheckWitness(Isolate*) {}
    void Update(Local<Value> baseline);
    bool Matches(Local<Value> candidate) const;

private:
    mutable Escargot::PersistentRefHolder<Escargot::V8ShapeRef> m_shape;
};

class Value : public Data {
public:
    static Value* Cast(v8::Data* value) { return value->valueView().value_or(nullptr); }
    Optional<Value*> valueView() override { return this; }
    bool IsValue() const override { return true; }
    explicit Value(Escargot::ValueRef* value);
    Escargot::ValueRef* escargotValue() const { return m_value.get(); }
    Optional<Escargot::ValueRef*> nativeValue() const override
    {
        auto* value = escargotValue();
        return value == nullptr ? Optional<Escargot::ValueRef*>() : Optional<Escargot::ValueRef*>(value);
    }
    void setWeakReference() override { m_value.setWeak(); }
    void clearWeakReference() override { m_value.clearWeak(); }
    bool isWeakReference() const override { return m_value.isWeak(); }
    Data* clone() const override;
    const void* identity() const override { return escargotValue(); }

    Maybe<bool> Equals(Local<Context> context, Local<Value> other) const;
    bool StrictEquals(Local<Value> other) const;
    bool SameValue(Local<Value> other) const;
    Maybe<bool> InstanceOf(Local<Context> context, Local<Object> object) const;
    bool IsName() const { return IsString() || IsSymbol(); }
    bool IsPrimitive() const { return !IsObject(); }
    bool IsWeakRef() const { return escargotValue()->isWeakRefObject(); }
    uint32_t GetHash() const;
    MaybeLocal<Primitive> ToPrimitive(Local<Context> context) const;
    MaybeLocal<Numeric> ToNumeric(Local<Context> context) const;
    bool IsUint32() const;
    bool IsAsyncFunction() const;
    bool IsGeneratorObject() const;
    bool IsUndefined() const;
    bool IsNull() const;
    bool IsNullOrUndefined() const { return IsNull() || IsUndefined(); }
    bool IsBoolean() const;
    bool IsTrue() const { return IsBoolean() && escargotValue()->asBoolean(); }
    bool IsFalse() const { return IsBoolean() && !escargotValue()->asBoolean(); }
    bool IsNumber() const;
    bool IsInt32() const;
    bool IsBigInt() const;
    Local<String> TypeOf(Isolate* isolate) const;
    bool IsString() const;
    bool IsSymbol() const;
    bool IsObject() const;
    bool IsFunction() const;
    bool IsArray() const;
    bool IsArrayBuffer() const;
    bool IsSharedArrayBuffer() const;
    bool IsWasmModuleObject() const;
    bool IsWasmMemoryObject() const;
    bool IsArrayBufferView() const;
    bool IsDataView() const;
    bool IsTypedArray() const;
#define ESCARGOT_V8_TYPED_ARRAY_IS(Name, EscargotName, Element) \
    bool Is##Name() const;
    ESCARGOT_V8_TYPED_ARRAY_LIST(ESCARGOT_V8_TYPED_ARRAY_IS)
#undef ESCARGOT_V8_TYPED_ARRAY_IS
    bool IsPromise() const;
    bool IsExternal() const;
    bool IsDate() const;
    bool IsArgumentsObject() const { return escargotValue()->isArgumentsObject(); }
    bool IsGeneratorFunction() const { return escargotValue()->isGeneratorFunctionObject(); }
    bool IsMap() const { return escargotValue()->isMapObject(); }
    bool IsMapIterator() const { return escargotValue()->isMapIteratorObject(); }
    bool IsSet() const { return escargotValue()->isSetObject(); }
    bool IsSetIterator() const { return escargotValue()->isSetIteratorObject(); }
    bool IsModuleNamespaceObject() const { return escargotValue()->isModuleNamespaceObject(); }
    bool IsProxy() const { return escargotValue()->isProxyObject(); }
    bool IsWeakMap() const { return escargotValue()->isWeakMapObject(); }
    bool IsWeakSet() const { return escargotValue()->isWeakSetObject(); }
    bool IsRegExp() const { return escargotValue()->isRegExpObject(); }
    bool IsBooleanObject() const { return escargotValue()->isBooleanObject(); }
    bool IsBigIntObject() const { return escargotValue()->isBigIntObject(); }
    bool IsNumberObject() const { return escargotValue()->isNumberObject(); }
    bool IsStringObject() const { return escargotValue()->isStringObject(); }
    bool IsSymbolObject() const { return escargotValue()->isSymbolObject(); }
    bool IsNativeError() const { return escargotValue()->isErrorObject(); }
    Maybe<double> NumberValue(Local<Context> context) const;
    Maybe<int32_t> Int32Value(Local<Context> context) const;
    Maybe<uint32_t> Uint32Value(Local<Context> context) const;
    Maybe<int64_t> IntegerValue(Local<Context> context) const;
    bool BooleanValue(Isolate* isolate) const;
    Maybe<bool> BooleanValue(Local<Context> context) const;
    Local<Boolean> ToBoolean(Isolate* isolate) const;
    MaybeLocal<Number> ToNumber(Local<Context> context) const;
    MaybeLocal<Integer> ToInteger(Local<Context> context) const;
    MaybeLocal<Int32> ToInt32(Local<Context> context) const;
    MaybeLocal<Uint32> ToUint32(Local<Context> context) const;
    MaybeLocal<Uint32> ToArrayIndex(Local<Context> context) const;
    MaybeLocal<BigInt> ToBigInt(Local<Context> context) const;
    MaybeLocal<String> ToDetailString(Local<Context> context) const;
    MaybeLocal<Object> ToObject(Local<Context> context) const;
    MaybeLocal<String> ToString(Local<Context> context) const;

private:
    friend class Isolate;
    class Root final : public Escargot::PersistentRefHolder<Escargot::ValueRef> {
    public:
        using PersistentRefHolder::PersistentRefHolder;
        inline void setLocal(Escargot::OptionalRef<Escargot::ValueRef> value);
    };
    mutable Root m_value;
};

enum class NewStringType { kNormal,
                           kInternalized };

class Primitive : public Value {
public:
    static Primitive* Cast(v8::Value* value) { return static_cast<Primitive*>(value); }
    using Value::Value;
    Data* clone() const override { return new Primitive(escargotValue()); }
};

class Name : public Primitive {
public:
    int GetIdentityHash() const { return static_cast<int>(GetHash()); }
    static Name* Cast(detail::PrimitiveCastInput* value) { return static_cast<Name*>(value); }
    explicit Name(Escargot::ValueRef* value);
    Data* clone() const override;
};

class String : public Name {
public:
    static String* Cast(detail::PrimitiveCastInput* value) { return static_cast<String*>(value); }
    static constexpr int kMaxLength = sizeof(void*) == 4 ? (1 << 28) - 16 : (1 << 29) - 24;

    enum Encoding { TWO_BYTE_ENCODING = 0,
                    UNKNOWN_ENCODING = 1,
                    ONE_BYTE_ENCODING = 8 };

    class ExternalStringResourceBase {
    public:
        virtual ~ExternalStringResourceBase() = default;
        virtual bool IsCacheable() const { return true; }
        virtual void Unaccount(Isolate*) {}
        static constexpr size_t kDefaultMemoryEstimate = static_cast<size_t>(-1);
        virtual size_t EstimateMemoryUsage() const { return kDefaultMemoryEstimate; }
        class SharedMemoryUsageRecorder {
        public:
            virtual ~SharedMemoryUsageRecorder() = default;
            virtual void RecordSharedMemoryUsage(const void* location, size_t size) = 0;
        };
        virtual void EstimateSharedMemoryUsage(SharedMemoryUsageRecorder*) const {}

    protected:
        ExternalStringResourceBase() = default;
        ExternalStringResourceBase(const ExternalStringResourceBase&) = delete;
        ExternalStringResourceBase& operator=(const ExternalStringResourceBase&) = delete;
        virtual void Dispose() { delete this; }
        virtual void Lock() const {}
        virtual void Unlock() const {}
        friend class String;
        friend class Isolate;
    };

    class ExternalStringResource : public ExternalStringResourceBase {
    public:
        virtual const uint16_t* data() const = 0;
        virtual size_t length() const = 0;
        const uint16_t* cached_data() const { return m_cached.value_or(nullptr); }
        void UpdateDataCache() { m_cached = data(); }

    private:
        Optional<const uint16_t*> m_cached;
    };

    class ExternalOneByteStringResource : public ExternalStringResourceBase {
    public:
        virtual const char* data() const = 0;
        virtual size_t length() const = 0;
        const char* cached_data() const { return m_cached.value_or(nullptr); }
        void UpdateDataCache() { m_cached = data(); }

    private:
        Optional<const char*> m_cached;
    };

    enum WriteOptions {
        NO_OPTIONS = 0,
        HINT_MANY_WRITES_EXPECTED = 1,
        NO_NULL_TERMINATION = 2,
        PRESERVE_ONE_BYTE_NULL = 4,
        REPLACE_INVALID_UTF8 = 1 << 3,
    };

    struct WriteFlags {
        enum { kNone = 0,
               kNullTerminate = 1,
               kReplaceInvalidUtf8 = 2 };
    };

private:
    template <typename Resource>
    static MaybeLocal<String> newExternal(Isolate* isolate, Resource* resource);
    template <typename Resource>
    bool makeExternal(Resource* resource);

public:
    explicit String(Escargot::StringRef* value);
    Data* clone() const override;
    static MaybeLocal<String> NewFromUtf8(Isolate* isolate, const char* data,
                                          NewStringType type = NewStringType::kNormal,
                                          int length = -1);
    template <size_t N>
    static Local<String> NewFromUtf8Literal(Isolate* isolate, const char (&bytes)[N],
                                            NewStringType type = NewStringType::kNormal)
    {
        static_assert(N - 1 <= kMaxLength, "String literal too long");
        return NewFromUtf8(isolate, bytes, type, static_cast<int>(N - 1)).ToLocalChecked();
    }
    static MaybeLocal<String> NewFromOneByte(Isolate* isolate, const uint8_t* data,
                                             NewStringType type = NewStringType::kNormal,
                                             int length = -1);
    static MaybeLocal<String> NewFromTwoByte(Isolate* isolate, const uint16_t* data,
                                             NewStringType type = NewStringType::kNormal,
                                             int length = -1);
    static Local<String> Empty(Isolate* isolate);
    static MaybeLocal<String> NewExternalOneByte(Isolate* isolate, ExternalOneByteStringResource* resource);
    static MaybeLocal<String> NewExternalTwoByte(Isolate* isolate, ExternalStringResource* resource);
    bool IsExternal() const;
    bool IsExternalOneByte() const;
    bool IsExternalTwoByte() const;
    ExternalStringResource* GetExternalStringResource() const;
    const ExternalOneByteStringResource* GetExternalOneByteStringResource() const;
    ExternalStringResourceBase* GetExternalStringResourceBase(Encoding* encoding) const;
    ExternalStringResourceBase* GetExternalStringResourceBase(Isolate*, Encoding* encoding) const
    {
        return GetExternalStringResourceBase(encoding);
    }
    bool CanMakeExternal() const;
    bool CanMakeExternal(Encoding encoding) const;
    bool MakeExternal(ExternalOneByteStringResource* resource);
    bool MakeExternal(ExternalStringResource* resource);
    bool MakeExternal(Isolate*, ExternalOneByteStringResource* resource) { return MakeExternal(resource); }
    bool MakeExternal(Isolate*, ExternalStringResource* resource) { return MakeExternal(resource); }
    static Local<String> Concat(Isolate* isolate, Local<String> left, Local<String> right);
    Local<String> InternalizeString(Isolate* isolate);
    bool IsOneByte() const;
    bool ContainsOnlyOneByte() const;
    bool StringEquals(Local<String> other) const;
    size_t Utf8LengthV2(Isolate* isolate) const;
    int Write(Isolate* isolate, uint16_t* buffer, int start = 0, int length = -1, int options = NO_OPTIONS) const;
    void WriteV2(Isolate* isolate, uint32_t offset, uint32_t length, uint16_t* buffer, int flags = WriteFlags::kNone) const;
    void WriteOneByteV2(Isolate* isolate, uint32_t offset, uint32_t length, uint8_t* buffer, int flags = WriteFlags::kNone) const;
    size_t WriteUtf8V2(Isolate* isolate, char* buffer, size_t capacity, int flags = WriteFlags::kNone,
                       size_t* processed = nullptr) const;
    int Length() const;
    int Utf8Length(Isolate* isolate) const;
    int WriteUtf8(Isolate* isolate, char* buffer, int length = -1,
                  int* ncharsRef = nullptr, int options = NO_OPTIONS) const;
    int WriteOneByte(Isolate* isolate, uint8_t* buffer,
                     int start = 0, int length = -1,
                     int options = NO_OPTIONS) const;

    class ValueView {
    public:
        ValueView(Isolate* isolate, Local<v8::String> str);
        ValueView(const ValueView&) = delete;
        ValueView& operator=(const ValueView&) = delete;
        bool is_one_byte() const { return m_buffer.has8BitContent; }
        uint32_t length() const { return static_cast<uint32_t>(m_buffer.length); }
        const uint8_t* data8() const { return static_cast<const uint8_t*>(m_buffer.buffer); }
        const uint16_t* data16() const { return static_cast<const uint16_t*>(m_buffer.buffer); }

    private:
        Escargot::StringRef::StringBufferAccessDataRef m_buffer;
    };

    class Value {
    public:
        Value(Isolate* isolate, Local<v8::Value> value);
        const uint16_t* operator*() const { return m_text.empty() ? nullptr : m_text.data(); }
#if V8_MAJOR_VERSION >= 13
        uint32_t length() const { return m_text.empty() ? 0 : static_cast<uint32_t>(m_text.size() - 1); }
#else
        int length() const { return m_text.empty() ? 0 : static_cast<int>(m_text.size() - 1); }
#endif

    private:
        std::vector<uint16_t> m_text;
    };

    class Utf8Value {
    public:
        Utf8Value(Isolate* isolate, Local<v8::Value> value);
        const char* operator*() const { return m_text ? m_text->c_str() : nullptr; }
#if V8_MAJOR_VERSION >= 13
        size_t length() const { return m_text ? m_text->size() : 0; }
#else
        int length() const { return m_text ? static_cast<int>(m_text->size()) : 0; }
#endif

    private:
        Optional<std::string> m_text;
    };
};

class ExternalResourceVisitor {
public:
    virtual ~ExternalResourceVisitor() = default;
    virtual void VisitExternalString(Local<String>) {}
};

class Private : public Data {
public:
    static Private* Cast(v8::Data* value) { return static_cast<Private*>(value); }
    explicit Private(Escargot::SymbolRef* key)
        : m_key(key)
    {
    }

    static Local<Private> New(Isolate* isolate, Local<String> name = {});
    static Local<Private> ForApi(Isolate* isolate, Local<String> name);
    Local<Value> Name() const;
    bool IsPrivate() const override { return true; }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = m_key.get()] { return new Private(ref); });
    }
    Data* clone() const override { return new Private(m_key.get()); }
    const void* identity() const override { return m_key.get(); }

private:
    friend class Object;
    friend class Template;
    friend class FunctionTemplate;
    mutable Escargot::PersistentRefHolder<Escargot::SymbolRef> m_key;
};

class Symbol : public Name {
public:
    static Symbol* Cast(detail::PrimitiveCastInput* value) { return static_cast<Symbol*>(value); }
    explicit Symbol(Escargot::SymbolRef* value);
    Data* clone() const override;
    static Local<Symbol> New(Isolate* isolate, Local<String> description = Local<String>());
    static Local<Symbol> For(Isolate* isolate, Local<String> name);
    static Local<Symbol> ForApi(Isolate* isolate, Local<String> name);
    static Local<Symbol> GetAsyncIterator(Isolate* isolate);
    static Local<Symbol> GetAsyncDispose(Isolate* isolate);
    static Local<Symbol> GetDispose(Isolate* isolate);
    static Local<Symbol> GetHasInstance(Isolate* isolate);
    static Local<Symbol> GetIsConcatSpreadable(Isolate* isolate);
    static Local<Symbol> GetIterator(Isolate* isolate);
    static Local<Symbol> GetMatch(Isolate* isolate);
    static Local<Symbol> GetMatchAll(Isolate* isolate);
    static Local<Symbol> GetReplace(Isolate* isolate);
    static Local<Symbol> GetSearch(Isolate* isolate);
    static Local<Symbol> GetSpecies(Isolate* isolate);
    static Local<Symbol> GetSplit(Isolate* isolate);
    static Local<Symbol> GetToPrimitive(Isolate* isolate);
    static Local<Symbol> GetToStringTag(Isolate* isolate);
    static Local<Symbol> GetUnscopables(Isolate* isolate);
    Local<Value> Description() const { return Name(); }
    Local<Value> Description(Isolate*) const { return Name(); }
    Local<Value> Name() const;
};

class Numeric : public Primitive {
public:
    using Primitive::Primitive;
    Data* clone() const override { return new Numeric(escargotValue()); }
};

class Number : public Numeric {
public:
    static Number* Cast(detail::PrimitiveCastInput* value) { return static_cast<Number*>(value); }
    explicit Number(Escargot::ValueRef* value);
    Data* clone() const override;
    static Local<Number> New(Isolate* isolate, double value);
    double Value() const;
};

class Integer : public Number {
public:
    static Integer* Cast(detail::PrimitiveCastInput* value) { return static_cast<Integer*>(value); }
    explicit Integer(Escargot::ValueRef* value);
    Data* clone() const override;
    static Local<Integer> New(Isolate* isolate, int32_t value);
    static Local<Integer> NewFromUnsigned(Isolate* isolate, uint32_t value);
    int64_t Value() const;
};

class Int32 : public Integer {
public:
    static Int32* Cast(detail::PrimitiveCastInput* value);
    explicit Int32(Escargot::ValueRef* value);
    Data* clone() const override;
    int32_t Value() const;
};

class Uint32 : public Integer {
public:
    static Uint32* Cast(detail::PrimitiveCastInput* value);
    using Integer::Integer;
    Data* clone() const override { return new Uint32(escargotValue()); }
    uint32_t Value() const { return static_cast<uint32_t>(static_cast<int64_t>(escargotValue()->asNumber())); }
};

class BigInt : public Numeric {
public:
    static BigInt* Cast(detail::PrimitiveCastInput* value) { return static_cast<BigInt*>(value); }
    explicit BigInt(Escargot::BigIntRef* value);
    Data* clone() const override;
    static Local<BigInt> New(Isolate* isolate, int64_t value);
    static Local<BigInt> NewFromUnsigned(Isolate* isolate, uint64_t value);
    static MaybeLocal<BigInt> NewFromWords(Local<Context> context, int signBit, int wordCount, const uint64_t* words);
    int WordCount() const;
    void ToWordsArray(int* signBit, int* wordCount, uint64_t* words) const;
    int64_t Int64Value(bool* lossless = nullptr) const;
    uint64_t Uint64Value(bool* lossless = nullptr) const;
};

class Boolean : public Primitive {
public:
    static Boolean* Cast(detail::PrimitiveCastInput* value) { return static_cast<Boolean*>(value); }
    explicit Boolean(Escargot::ValueRef* value);
    Data* clone() const override;
    static Local<Boolean> New(Isolate* isolate, bool value);
    bool Value() const;
};

enum AccessControl { DEFAULT = 0 };

enum PropertyAttribute {
    None = 0,
    ReadOnly = 1 << 0,
    DontEnum = 1 << 1,
    DontDelete = 1 << 2,
};

enum PropertyFilter {
    ALL_PROPERTIES = 0,
    ONLY_WRITABLE = 1,
    ONLY_ENUMERABLE = 2,
    ONLY_CONFIGURABLE = 4,
    SKIP_STRINGS = 8,
    SKIP_SYMBOLS = 16,
};

enum class KeyCollectionMode { kOwnOnly,
                               kIncludePrototypes };
enum class IndexFilter { kIncludeIndices,
                         kSkipIndices };
enum class KeyConversionMode { kConvertToString,
                               kKeepNumbers,
                               kNoNumbers };

enum class SideEffectType { kHasSideEffect,
                            kHasNoSideEffect,
                            kHasSideEffectToReceiver };
template <typename T>
class PropertyCallbackInfo;
using AccessorGetterCallback = void (*)(Local<String>, const PropertyCallbackInfo<Value>&);
using AccessorSetterCallback = void (*)(Local<String>, Local<Value>, const PropertyCallbackInfo<void>&);
using AccessorNameGetterCallback = void (*)(Local<Name>, const PropertyCallbackInfo<Value>&);
using AccessorNameSetterCallback = void (*)(Local<Name>, Local<Value>, const PropertyCallbackInfo<void>&);

class PropertyDescriptor;
enum class IntegrityLevel { kFrozen,
                            kSealed };

class Object : public Value {
public:
    int GetIdentityHash() const { return static_cast<int>(GetHash()); }
    static Object* Cast(v8::Value* value) { return static_cast<Object*>(value); }
    explicit Object(Escargot::ValueRef* value);
    Data* clone() const override;
    static Local<Object> New(Isolate* isolate);
    static Local<Object> New(Isolate* isolate, Local<Value> prototypeOrNull,
                             Local<Name>* names, Local<Value>* values, size_t length);
    Isolate* GetIsolate() const { return owner(); }
    MaybeLocal<Context> GetCreationContext();
    MaybeLocal<Context> GetCreationContext(Isolate* isolate);
    Local<Context> GetCreationContextChecked();
    Local<Context> GetCreationContextChecked(Isolate* isolate);
    void* GetAlignedPointerFromEmbedderDataInCreationContext(int index);
    void* GetAlignedPointerFromEmbedderDataInCreationContext(Isolate* isolate, int index);
    Local<Context> CreationContext();
    static Local<Context> CreationContext(const PersistentBase<Object>& object);
    static MaybeLocal<Context> GetCreationContext(const PersistentBase<Object>& object);
    static MaybeLocal<Context> GetCreationContext(Isolate* isolate, const PersistentBase<Object>& object);
    static Isolate* GetIsolate(const TracedReference<Object>& object);
    static int InternalFieldCount(const PersistentBase<Object>& object);
    static int InternalFieldCount(const BasicTracedReference<Object>& object);
    static void* GetAlignedPointerFromInternalField(const PersistentBase<Object>& object, int index);
    static void* GetAlignedPointerFromInternalField(const BasicTracedReference<Object>& object, int index);
    bool IsCallable() const { return escargotValue()->isCallable(); }
    bool IsConstructor() const { return escargotValue()->isConstructible(); }
    bool IsApiWrapper() const;
    bool IsUndetectable() const;
    bool IsCodeLike(Isolate* isolate) const;
    bool HasNamedLookupInterceptor() const;
    bool HasIndexedLookupInterceptor() const;
    Local<String> GetConstructorName();
    Local<Object> Clone();
    Local<Object> Clone(Isolate* isolate) { return owner() == isolate ? Clone() : Local<Object>(); }
    MaybeLocal<Array> PreviewEntries(bool* isKeyValue);
    MaybeLocal<String> ObjectProtoToString(Local<Context> context);
    Maybe<bool> CreateDataProperty(Local<Context> context, Local<Name> key, Local<Value> value);
    Maybe<bool> CreateDataProperty(Local<Context> context, uint32_t index, Local<Value> value);
    Maybe<bool> DefineProperty(Local<Context> context, Local<Name> key, PropertyDescriptor& descriptor);
    Maybe<bool> SetAccessor(Local<Context> context, Local<Name> name, AccessorNameGetterCallback getter,
                            AccessorNameSetterCallback setter = nullptr, MaybeLocal<Value> data = {},
                            AccessControl settings = DEFAULT, PropertyAttribute attributes = None,
                            SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                            SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    void SetAccessorProperty(Local<Name> name, Local<Function> getter, Local<Function> setter = {},
                             PropertyAttribute attributes = None, AccessControl settings = DEFAULT);
    Maybe<bool> SetNativeDataProperty(Local<Context> context, Local<Name> name, AccessorNameGetterCallback getter,
                                      AccessorNameSetterCallback setter = nullptr, Local<Value> data = {},
                                      PropertyAttribute attributes = None, SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                                      SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    Maybe<bool> SetLazyDataProperty(Local<Context> context, Local<Name> name, AccessorNameGetterCallback getter,
                                    Local<Value> data = {}, PropertyAttribute attributes = None,
                                    SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                                    SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    Maybe<bool> SetIntegrityLevel(Local<Context> context, IntegrityLevel level);
    Maybe<bool> HasRealNamedProperty(Local<Context> context, Local<Name> key);
    Maybe<bool> HasRealNamedCallbackProperty(Local<Context> context, Local<Name> key);
    Maybe<bool> HasRealIndexedProperty(Local<Context> context, uint32_t index);
    MaybeLocal<Value> GetRealNamedProperty(Local<Context> context, Local<Name> key);
    MaybeLocal<Value> GetRealNamedPropertyInPrototypeChain(Local<Context> context, Local<Name> key);
    Maybe<PropertyAttribute> GetRealNamedPropertyAttributes(Local<Context> context, Local<Name> key);
    Maybe<PropertyAttribute> GetRealNamedPropertyAttributesInPrototypeChain(Local<Context> context, Local<Name> key);
    MaybeLocal<Value> CallAsConstructor(Local<Context> context, int argc, Local<Value> argv[]);
    Local<Object> FindInstanceInPrototypeChain(Local<FunctionTemplate> type);
    Local<Value> GetPrototypeV2();
    Maybe<bool> SetPrototypeV2(Local<Context> context, Local<Value> prototype);
    void SetAlignedPointerInInternalFields(int count, int indices[], void* values[]);
    Maybe<bool> Delete(Local<Context> context, Local<Value> key);
    Maybe<bool> Delete(Local<Context> context, uint32_t index);
    Maybe<bool> DefineOwnProperty(Local<Context> context, Local<Name> key, Local<Value> value,
                                  PropertyAttribute attributes = None);
    MaybeLocal<Value> Get(Local<Context> context, Local<Value> key);
    MaybeLocal<Value> Get(Local<Context> context, uint32_t index);
    MaybeLocal<Value> Get(Local<Context> context, Local<Value> key, MaybeLocal<Object> receiver);
    MaybeLocal<Array> GetPropertyNames(Local<Context> context);
    MaybeLocal<Array> GetPropertyNames(Local<Context> context, KeyCollectionMode mode,
                                       PropertyFilter filter, IndexFilter indices,
                                       KeyConversionMode conversion = KeyConversionMode::kKeepNumbers);
    MaybeLocal<Array> GetOwnPropertyNames(Local<Context> context);
    MaybeLocal<Array> GetOwnPropertyNames(Local<Context> context, PropertyFilter filter,
                                          KeyConversionMode conversion = KeyConversionMode::kKeepNumbers);
    MaybeLocal<Value> GetOwnPropertyDescriptor(Local<Context> context, Local<Name> key);
    Maybe<PropertyAttribute> GetPropertyAttributes(Local<Context> context, Local<Value> key);
    Maybe<bool> Has(Local<Context> context, Local<Value> key);
    Maybe<bool> Has(Local<Context> context, uint32_t index);
    Maybe<bool> SetPrivate(Local<Context> context, Local<Private> key, Local<Value> value);
    MaybeLocal<Value> GetPrivate(Local<Context> context, Local<Private> key);
    Maybe<bool> DeletePrivate(Local<Context> context, Local<Private> key);
    Maybe<bool> HasPrivate(Local<Context> context, Local<Private> key);
    Maybe<bool> HasOwnProperty(Local<Context> context, Local<Name> key);
    Maybe<bool> HasOwnProperty(Local<Context> context, uint32_t index);
    Maybe<bool> Set(Local<Context> context, Local<Value> key, Local<Value> value);
    Maybe<bool> Set(Local<Context> context, Local<Value> key, Local<Value> value, MaybeLocal<Object> receiver);
    Maybe<bool> Set(Local<Context> context, uint32_t index, Local<Value> value);
    MaybeLocal<Value> CallAsFunction(Local<Context> context,
                                     Local<Value> receiver, int argc,
                                     Local<Value> argv[]);
    int InternalFieldCount() const;
    Local<Value> GetPrototype();
    Maybe<bool> SetPrototype(Local<Context> context, Local<Value> prototype);
    void SetAlignedPointerInInternalField(int index, void* value);
    void* GetAlignedPointerFromInternalField(int index) const;
    void* GetAlignedPointerFromInternalField(Isolate*, int index) const { return GetAlignedPointerFromInternalField(index); }
    void SetInternalField(int index, Local<detail::InternalFieldType> value);
    Local<detail::InternalFieldType> GetInternalField(int index) const;

    template <CppHeapPointerTag tag, typename Handle>
    static void Wrap(Isolate* isolate, const Handle& wrapper, void* wrappable)
    {
        Wrap(isolate, wrapper, wrappable, tag);
    }
    template <typename Handle>
    static void Wrap(Isolate* isolate, const Handle& wrapper, void* wrappable, CppHeapPointerTag tag)
    {
        auto object = wrapperObject(wrapper);
        if (!object.IsEmpty() && object->owner() == isolate)
            object->setWrappable(internal::Optional<void*>(wrappable), tag);
    }
    template <CppHeapPointerTag tag, typename T = void, typename Handle>
    static T* Unwrap(Isolate* isolate, const Handle& wrapper)
    {
        return Unwrap<T>(isolate, wrapper, CppHeapPointerTagRange(tag, tag));
    }
    template <typename T = void, typename Handle>
    static T* Unwrap(Isolate* isolate, const Handle& wrapper, CppHeapPointerTagRange tags)
    {
        auto object = wrapperObject(wrapper);
        if (object.IsEmpty() || object->owner() != isolate)
            return nullptr;
        return static_cast<T*>(object->wrappable(tags).unwrap());
    }

private:
    static Local<Object> wrapperObject(const Local<Object>& object) { return object; }
    static Local<Object> wrapperObject(const PersistentBase<Object>& object);
    static Local<Object> wrapperObject(const BasicTracedReference<Object>& object);
    void setWrappable(internal::Optional<void*> pointer, CppHeapPointerTag tag);
    internal::Optional<void*> wrappable(CppHeapPointerTagRange tags) const;
};

class BooleanObject : public Object {
public:
    static BooleanObject* Cast(v8::Value* value) { return static_cast<BooleanObject*>(value); }
    using Object::Object;
    Data* clone() const override { return new BooleanObject(escargotValue()->asObject()); }
    static Local<Value> New(Isolate* isolate, bool value);
    bool ValueOf() const;
};

class NumberObject : public Object {
public:
    static NumberObject* Cast(v8::Value* value) { return static_cast<NumberObject*>(value); }
    using Object::Object;
    Data* clone() const override { return new NumberObject(escargotValue()->asObject()); }
    static Local<Value> New(Isolate* isolate, double value);
    double ValueOf() const;
};

class BigIntObject : public Object {
public:
    static BigIntObject* Cast(v8::Value* value) { return static_cast<BigIntObject*>(value); }
    using Object::Object;
    Data* clone() const override { return new BigIntObject(escargotValue()->asObject()); }
    static Local<Value> New(Isolate* isolate, int64_t value);
    Local<BigInt> ValueOf() const;
};

class StringObject : public Object {
public:
    static StringObject* Cast(v8::Value* value) { return static_cast<StringObject*>(value); }
    using Object::Object;
    Data* clone() const override { return new StringObject(escargotValue()->asObject()); }
    static Local<Value> New(Isolate* isolate, Local<String> value);
    Local<String> ValueOf() const;
};

class SymbolObject : public Object {
public:
    static SymbolObject* Cast(v8::Value* value) { return static_cast<SymbolObject*>(value); }
    using Object::Object;
    Data* clone() const override { return new SymbolObject(escargotValue()->asObject()); }
    static Local<Value> New(Isolate* isolate, Local<Symbol> value);
    Local<Symbol> ValueOf() const;
};

class Array : public Object {
public:
    static Array* Cast(v8::Value* value) { return static_cast<Array*>(value); }
    explicit Array(Escargot::ArrayObjectRef* value);
    Data* clone() const override;
    static Local<Array> New(Isolate* isolate, int length = 0);
    static Local<Array> New(Isolate* isolate, Local<Value>* elements, size_t length);
    static MaybeLocal<Array> New(Local<Context> context, size_t length,
                                 std::function<MaybeLocal<Value>()> nextValue);
    enum class CallbackResult { kException,
                                kBreak,
                                kContinue };
    using IterationCallback = CallbackResult (*)(uint32_t index, Local<Value> element, void* data);
    Maybe<void> Iterate(Local<Context> context, IterationCallback callback, void* data);
    uint32_t Length() const;
};

enum class ArrayBufferCreationMode { kInternalized,
                                     kExternalized };

class Map : public Object {
public:
    static Map* Cast(v8::Value* value) { return static_cast<Map*>(value); }
    using Object::Object;
    Data* clone() const override { return new Map(escargotValue()); }
    static Local<Map> New(Isolate* isolate);
    size_t Size() const;
    void Clear();
    MaybeLocal<Value> Get(Local<Context> context, Local<Value> key);
    MaybeLocal<Map> Set(Local<Context> context, Local<Value> key, Local<Value> value);
    Maybe<bool> Has(Local<Context> context, Local<Value> key);
    Maybe<bool> Delete(Local<Context> context, Local<Value> key);
    Local<Array> AsArray() const;
};

class Set : public Object {
public:
    static Set* Cast(v8::Value* value) { return static_cast<Set*>(value); }
    using Object::Object;
    Data* clone() const override { return new Set(escargotValue()); }
    static Local<Set> New(Isolate* isolate);
    size_t Size() const;
    void Clear();
    MaybeLocal<Set> Add(Local<Context> context, Local<Value> key);
    Maybe<bool> Has(Local<Context> context, Local<Value> key);
    Maybe<bool> Delete(Local<Context> context, Local<Value> key);
    Local<Array> AsArray() const;
};

class Proxy : public Object {
public:
    static Proxy* Cast(v8::Value* value);
    using Object::Object;
    Data* clone() const override { return new Proxy(escargotValue()); }
    static MaybeLocal<Proxy> New(Local<Context> context, Local<Object> target, Local<Object> handler);
    Local<Value> GetTarget();
    Local<Value> GetHandler();
    bool IsRevoked() const;
    void Revoke();
};

class RegExp : public Object {
public:
    static RegExp* Cast(v8::Value* value) { return static_cast<RegExp*>(value); }
    using Object::Object;
    Data* clone() const override { return new RegExp(escargotValue()); }
    enum Flags {
        kNone = 0,
        kGlobal = 1 << 0,
        kIgnoreCase = 1 << 1,
        kMultiline = 1 << 2,
        kSticky = 1 << 3,
        kUnicode = 1 << 4,
        kDotAll = 1 << 5,
        kHasIndices = 1 << 7,
        kUnicodeSets = 1 << 8,
    };

    static MaybeLocal<RegExp> New(Local<Context> context, Local<String> pattern, Flags flags);
    static MaybeLocal<RegExp> NewWithBacktrackLimit(Local<Context> context, Local<String> pattern, Flags flags, uint32_t limit);
    Local<String> GetSource() const;
    Flags GetFlags() const;
    MaybeLocal<Object> Exec(Local<Context> context, Local<String> subject);
};

enum class BackingStoreInitializationMode { kZeroInitialized,
                                            kUninitialized };
enum class BackingStoreOnFailureMode { kReturnNull,
                                       kOutOfMemory };

class BackingStore {
public:
    using DeleterCallback = void (*)(void*, size_t, void*);
    explicit BackingStore(Escargot::BackingStoreRef* value);
    void* Data() const;
    size_t ByteLength() const;
    size_t MaxByteLength() const;
    bool IsShared() const;
    bool IsResizableByUserJavaScript() const;
    static void EmptyDeleter(void*, size_t, void*) {}
    static std::unique_ptr<BackingStore> Reallocate(Isolate* isolate,
                                                    std::unique_ptr<BackingStore> store,
                                                    size_t byteLength);
    Escargot::BackingStoreRef* escargotBackingStore() const { return m_value.get(); }

private:
    mutable Escargot::PersistentRefHolder<Escargot::BackingStoreRef> m_value;
};

using BackingStoreDeleterCallback = BackingStore::DeleterCallback;

class ArrayBuffer : public Object {
public:
    static ArrayBuffer* Cast(v8::Value* value) { return static_cast<ArrayBuffer*>(value); }
    static constexpr int kInternalFieldCount = 2;
    static constexpr int kEmbedderFieldCount = kInternalFieldCount;
    static constexpr size_t kMaxByteLength = Escargot::ArrayBufferRef::MaxByteLength;
    class Allocator {
    public:
        enum class AllocationMode { kNormal,
                                    kReservation };
        virtual ~Allocator() = default;
        virtual void* Allocate(size_t length) = 0;
        virtual void* AllocateUninitialized(size_t length) = 0;
        virtual void Free(void* data, size_t length) = 0;
        // Keep the virtual entry inline so RTTI-enabled embedders can
        // derive allocators even when Escargot is built without RTTI.
        virtual void* Reallocate(void* data, size_t oldLength, size_t newLength)
        {
            return reallocateBuffer(data, oldLength, newLength);
        }
        virtual size_t MaxAllocationSize() const { return kMaxByteLength; }
        virtual PageAllocator* GetPageAllocator() { return nullptr; }
        static Allocator* NewDefaultAllocator();

    private:
        void* reallocateBuffer(void* data, size_t oldLength, size_t newLength);
    };
    class Contents {
    public:
        using Allocator = ArrayBuffer::Allocator;
        using DeleterCallback = BackingStore::DeleterCallback;
        void* Data() const { return m_data.value_or(nullptr); }
        size_t ByteLength() const { return m_byteLength; }
        void* AllocationBase() const { return Data(); }
        size_t AllocationLength() const { return m_allocationLength; }
        Allocator::AllocationMode AllocationMode() const { return Allocator::AllocationMode::kNormal; }
        DeleterCallback Deleter() const { return m_deleter.value_or(nullptr); }
        void* DeleterData() const { return m_owner.value_or(nullptr); }

    private:
        friend class ArrayBuffer;
        Optional<void*> m_data;
        size_t m_byteLength = 0;
        size_t m_allocationLength = 0;
        Optional<DeleterCallback> m_deleter;
        Optional<std::shared_ptr<BackingStore>*> m_owner;
    };

    explicit ArrayBuffer(Escargot::ArrayBufferRef* value);
    v8::Data* clone() const override;
    static Local<ArrayBuffer> New(Isolate* isolate, size_t byteLength,
                                  BackingStoreInitializationMode mode = BackingStoreInitializationMode::kZeroInitialized);
    static MaybeLocal<ArrayBuffer> MaybeNew(Isolate* isolate, size_t byteLength,
                                            BackingStoreInitializationMode mode = BackingStoreInitializationMode::kZeroInitialized);
    static Local<ArrayBuffer> New(Isolate* isolate, std::shared_ptr<BackingStore> backingStore);
    static Local<ArrayBuffer> New(Isolate* isolate, void* data, size_t byteLength,
                                  ArrayBufferCreationMode mode = ArrayBufferCreationMode::kExternalized);
    static std::unique_ptr<BackingStore> NewBackingStore(
        Isolate* isolate, size_t byteLength,
        BackingStoreInitializationMode mode = BackingStoreInitializationMode::kZeroInitialized,
        BackingStoreOnFailureMode onFailure = BackingStoreOnFailureMode::kOutOfMemory);
    static std::unique_ptr<BackingStore> NewBackingStore(void* data, size_t byteLength,
                                                         BackingStore::DeleterCallback deleter, void* deleterData);
    static std::unique_ptr<BackingStore> NewBackingStoreForNodeLTS(Isolate* isolate, size_t byteLength)
    {
        return NewBackingStore(isolate, byteLength, BackingStoreInitializationMode::kUninitialized,
                               BackingStoreOnFailureMode::kReturnNull);
    }
    static std::unique_ptr<BackingStore> NewResizableBackingStore(size_t byteLength, size_t maxByteLength);
    size_t ByteLength() const;
    size_t MaxByteLength() const;
    void* Data() const;
    Contents GetContents() const;
    bool IsExternal() const;
    Contents Externalize();
    void Externalize(const std::shared_ptr<BackingStore>& store);
    std::shared_ptr<BackingStore> GetBackingStore() const;
    bool IsDetachable() const;
    bool WasDetached() const;
    bool IsResizableByUserJavaScript() const;
    void SetDetachKey(Local<Value> key);
    Maybe<bool> Detach(Local<Value> key);
    void Detach();

    Escargot::ArrayBufferRef* escargotBuffer() const { return static_cast<Escargot::ArrayBufferRef*>(escargotValue()); }
};

// V8 exposes both kinds of buffers through ArrayBufferView::Buffer().
class SharedArrayBuffer : public ArrayBuffer {
public:
    static SharedArrayBuffer* Cast(v8::Value* value) { return static_cast<SharedArrayBuffer*>(value); }
    explicit SharedArrayBuffer(Escargot::SharedArrayBufferObjectRef* value);
    v8::Data* clone() const override;
    static Local<SharedArrayBuffer> New(Isolate* isolate, size_t byteLength,
                                        BackingStoreInitializationMode mode = BackingStoreInitializationMode::kZeroInitialized);
    static MaybeLocal<SharedArrayBuffer> MaybeNew(Isolate* isolate, size_t byteLength,
                                                  BackingStoreInitializationMode mode = BackingStoreInitializationMode::kZeroInitialized);
    static Local<SharedArrayBuffer> New(Isolate* isolate, std::shared_ptr<BackingStore> backingStore);
    static Local<SharedArrayBuffer> New(Isolate* isolate, const Contents& contents,
                                        ArrayBufferCreationMode mode = ArrayBufferCreationMode::kExternalized)
    {
        return New(isolate, contents.Data(), contents.ByteLength(), mode);
    }
    static Local<SharedArrayBuffer> New(Isolate* isolate, void* data, size_t byteLength,
                                        ArrayBufferCreationMode mode = ArrayBufferCreationMode::kExternalized);
    static std::unique_ptr<BackingStore> NewBackingStore(
        Isolate* isolate, size_t byteLength,
        BackingStoreInitializationMode mode = BackingStoreInitializationMode::kZeroInitialized,
        BackingStoreOnFailureMode onFailure = BackingStoreOnFailureMode::kOutOfMemory);
    static std::unique_ptr<BackingStore> NewBackingStore(void* data, size_t byteLength,
                                                         BackingStore::DeleterCallback deleter, void* deleterData);
};

template <typename T>
class MemorySpan {
public:
    constexpr MemorySpan() = default;
    constexpr MemorySpan(T* data, size_t length)
        : m_data(data ? Optional<T*>(data) : std::nullopt)
        , m_size(length)
    {
    }
    template <size_t N>
    constexpr MemorySpan(T (&items)[N])
        : MemorySpan(items, N)
    {
    }
    template <size_t N>
    constexpr MemorySpan(std::array<T, N>& items)
        : MemorySpan(items.data(), N)
    {
    }
    constexpr T* data() const { return m_data.value_or(nullptr); }
    constexpr size_t size() const { return m_size; }
    constexpr bool empty() const { return !m_size; }
    constexpr T* begin() const { return data(); }
    constexpr T* end() const { return empty() ? data() : data() + m_size; }
    constexpr T& operator[](size_t index) const { return data()[index]; }

private:
    Optional<T*> m_data;
    size_t m_size = 0;
};

struct OwnedBuffer {
    std::unique_ptr<const uint8_t[]> buffer;
    size_t size = 0;
    OwnedBuffer() = default;
    OwnedBuffer(std::unique_ptr<const uint8_t[]> bytes, size_t length)
        : buffer(std::move(bytes))
        , size(length)
    {
    }
};

class CompiledWasmModule {
public:
    // Walrus cannot serialize native code. An empty buffer indicates a
    // cache miss, separate from the module's portable WebAssembly bytes.
    OwnedBuffer Serialize() { return {}; }
    MemorySpan<const uint8_t> GetWireBytesRef() const;
    const std::string& source_url() const;

private:
    friend class WasmModuleObject;
    explicit CompiledWasmModule(std::shared_ptr<const Escargot::WASMModuleData> data);
    std::shared_ptr<const Escargot::WASMModuleData> m_data;
    std::string m_url;
};

class WasmModuleObject : public Object {
public:
    using Object::Object;
    static WasmModuleObject* Cast(v8::Value* value) { return static_cast<WasmModuleObject*>(value); }
    Data* clone() const override { return new WasmModuleObject(escargotValue()); }
    static MaybeLocal<WasmModuleObject> Compile(Isolate* isolate, MemorySpan<const uint8_t> wireBytes);
    CompiledWasmModule GetCompiledModule();
    static MaybeLocal<WasmModuleObject> FromCompiledModule(Isolate* isolate, const CompiledWasmModule& module);
};

class WasmMemoryObject : public Object {
public:
    using Object::Object;
    static WasmMemoryObject* Cast(v8::Value* value) { return static_cast<WasmMemoryObject*>(value); }
    Data* clone() const override { return new WasmMemoryObject(escargotValue()); }
    Local<ArrayBuffer> Buffer();
};

class ArrayBufferView : public Object {
public:
    static ArrayBufferView* Cast(v8::Value* value) { return static_cast<ArrayBufferView*>(value); }
    static constexpr int kInternalFieldCount = 2;
    static constexpr int kEmbedderFieldCount = kInternalFieldCount;
    explicit ArrayBufferView(Escargot::ArrayBufferViewRef* value);
    Data* clone() const override;
    Local<ArrayBuffer> Buffer() const;
    bool HasBuffer() const { return escargotValue()->asArrayBufferView()->buffer() != nullptr; }
    size_t ByteOffset() const;
    size_t ByteLength() const;
    size_t CopyContents(void* destination, size_t byteLength) const;
    MemorySpan<uint8_t> GetContents(MemorySpan<uint8_t> storage);
};

class TypedArray : public ArrayBufferView {
public:
    static TypedArray* Cast(v8::Value* value) { return static_cast<TypedArray*>(value); }
    static constexpr size_t kMaxByteLength = Escargot::ArrayBufferRef::MaxByteLength;
    explicit TypedArray(Escargot::ArrayBufferViewRef* value);
    Data* clone() const override;
    size_t Length() const;
};

#define ESCARGOT_V8_DECLARE_TYPED_ARRAY(Name, EscargotName, Element)              \
    class Name : public TypedArray {                                              \
    public:                                                                       \
        static Name* Cast(v8::Value* value) { return static_cast<Name*>(value); } \
        static constexpr size_t kMaxLength = kMaxByteLength / sizeof(Element);    \
        explicit Name(Escargot::EscargotName##Ref* value);                        \
        Data* clone() const override;                                             \
        static Local<Name> New(Local<ArrayBuffer> buffer,                         \
                               size_t byteOffset, size_t length);                 \
        static Local<Name> New(Local<SharedArrayBuffer> buffer,                   \
                               size_t byteOffset, size_t length)                  \
        {                                                                         \
            return New(Local<ArrayBuffer>(buffer), byteOffset, length);           \
        }                                                                         \
    };
ESCARGOT_V8_TYPED_ARRAY_LIST(ESCARGOT_V8_DECLARE_TYPED_ARRAY)
#undef ESCARGOT_V8_DECLARE_TYPED_ARRAY

class DataView : public ArrayBufferView {
public:
    static DataView* Cast(v8::Value* value) { return static_cast<DataView*>(value); }
    explicit DataView(Escargot::DataViewObjectRef* value);
    Data* clone() const override;
    static Local<DataView> New(Local<ArrayBuffer> buffer,
                               size_t byteOffset, size_t byteLength);
    static Local<DataView> New(Local<SharedArrayBuffer> buffer,
                               size_t byteOffset, size_t byteLength)
    {
        return New(Local<ArrayBuffer>(buffer), byteOffset, byteLength);
    }
};

class Date : public Object {
public:
    static Date* Cast(v8::Value* value) { return static_cast<Date*>(value); }
    explicit Date(Escargot::DateObjectRef* value);
    Data* clone() const override;
    static MaybeLocal<Value> New(Local<Context> context, double time);
    static MaybeLocal<Value> Parse(Local<Context> context, Local<String> date);
    Local<String> ToISOString() const;
    Local<String> ToUTCString() const;
    double ValueOf() const;
};

class External : public Object {
public:
    static External* Cast(v8::Value* value) { return static_cast<External*>(value); }
    explicit External(Escargot::ObjectRef* value);
    Data* clone() const override;
    static Local<External> New(Isolate* isolate, void* value);
    void* Value() const;
};

class Promise : public Object {
public:
    static Promise* Cast(v8::Value* value) { return static_cast<Promise*>(value); }
    enum PromiseState { kPending,
                        kFulfilled,
                        kRejected };

    explicit Promise(Escargot::PromiseObjectRef* value);
    Data* clone() const override;
    PromiseState State() const;
    bool HasHandler() const;
    void MarkAsHandled();
    MaybeLocal<Promise> Catch(Local<Context> context, Local<Function> handler);
    Local<Value> Result() const;
    MaybeLocal<Promise> Then(Local<Context> context, Local<Function> onFulfilled,
                             Local<Function> onRejected = Local<Function>());

    class Resolver : public Object {
    public:
        static Resolver* Cast(v8::Data* value) { return static_cast<Resolver*>(value); }
        explicit Resolver(Escargot::PromiseObjectRef* value);
        Data* clone() const override;
        static MaybeLocal<Resolver> New(Local<Context> context);
        Local<Promise> GetPromise() const;
        Maybe<bool> Resolve(Local<Context> context, Local<Value> value);
        Maybe<bool> Reject(Local<Context> context, Local<Value> value);
    };
};

template <typename T>
class ReturnValue {
public:
    ReturnValue(Isolate* isolate, Optional<Escargot::ValueRef*>* slot)
        : m_isolate(isolate)
        , m_slot(slot)
    {
    }
    template <typename U>
    void Set(Local<U> value) const
    {
        // The invocation's stack slot roots the encoded value independently of
        // Local wrappers that a nested HandleScope may destroy.
        *m_slot = value.IsEmpty() ? Optional<Escargot::ValueRef*>()
                                  : Optional<Escargot::ValueRef*>(value->escargotValue());
    }

    template <typename U>
    void Set(const PersistentBase<U>& handle) const { Set(handle.Get(m_isolate)); }
    template <typename U, bool reference>
    void Set(const TracedGlobal<U, reference>& handle) const { Set(handle.Get(m_isolate)); }
    template <typename Handle>
    void SetNonEmpty(const Handle& handle) const { Set(handle); }
    void SetUndefined() const { *m_slot = Escargot::ValueRef::createUndefined(); }
    Isolate* GetIsolate() const { return m_isolate; }
    void SetNull() const { *m_slot = Escargot::ValueRef::createNull(); }
    void SetEmptyString() const { Set(String::Empty(m_isolate)); }
    void SetTrue() const { Set(true); }
    void SetFalse() const { Set(false); }
    void Set(bool value) const;
    void Set(int16_t value) const { Set(static_cast<int32_t>(value)); }
    void Set(int32_t value) const;
    void Set(int64_t value) const { Set(static_cast<double>(value)); }
    void Set(uint16_t value) const { Set(static_cast<uint32_t>(value)); }
    void Set(uint32_t value) const;
    void Set(uint64_t value) const { Set(static_cast<double>(value)); }
    void Set(double value) const;
    template <typename U>
    void Set(U*) const = delete;
    Local<Value> Get() const;

private:
    Isolate* m_isolate;
    Optional<Escargot::ValueRef*>* m_slot;
};

namespace detail {
class CallbackArguments {
public:
    // Template constructors and callable objects supply encoded values.
    // Other callbacks read arguments directly from the active native frame.
    using Values = internal::Optional<Escargot::ValueRef* const*>;
    CallbackArguments(Isolate* isolate, Escargot::ExecutionStateRef* state, size_t count, Values values,
                      Escargot::ObjectRef* receiver, Escargot::ValueRef* data);
    CallbackArguments(const CallbackArguments&) = delete;
    CallbackArguments& operator=(const CallbackArguments&) = delete;
    Local<Object> receiver() const;
    Local<Value> data() const;
    Local<Value> undefined() const;
    size_t size() const { return m_count; }
    Local<Value> operator[](size_t index) const
    {
        auto& slot = m_slots[index];
        return slot.IsEmpty() ? load(index) : slot;
    }
    void materialize() const;

private:
    Local<Value> load(size_t index) const;
    static constexpr size_t inlineCapacity = 6;
    Isolate* m_isolate;
    Escargot::ExecutionStateRef* m_state;
    size_t m_count;
    Values m_values;
    Local<Value> m_inline[inlineCapacity];
    std::unique_ptr<Local<Value>[]> m_overflow;
    Local<Value>* m_slots;
    Escargot::ObjectRef* m_receiver;
    Escargot::ValueRef* m_data;
    mutable Local<Object> m_wrappedReceiver;
    mutable Local<Value> m_wrappedData;
    mutable Local<Value> m_undefined;
};
} // namespace detail

template <typename T>
class FunctionCallbackInfo {
public:
    FunctionCallbackInfo(Isolate* isolate, const detail::CallbackArguments& arguments,
                         Local<Value> newTarget)
        : m_isolate(isolate)
        , m_arguments(arguments)
        , m_newTarget(newTarget)
    {
    }

    int Length() const { return static_cast<int>(m_arguments.size()); }
    Local<Value> operator[](int index) const
    {
        return index >= 0 && static_cast<size_t>(index) < m_arguments.size()
            ? m_arguments[index]
            : m_arguments.undefined();
    }
    Isolate* GetIsolate() const { return m_isolate; }
    Local<Object> This() const { return m_arguments.receiver(); }
    Local<Object> Holder() const { return m_arguments.receiver(); }
    Local<Value> Data() const { return m_arguments.data(); }
    Local<Value> NewTarget() const { return m_newTarget.IsEmpty() ? m_arguments.undefined() : m_newTarget; }
    bool IsConstructCall() const { return !m_newTarget.IsEmpty(); }
    ReturnValue<T> GetReturnValue() const { return ReturnValue<T>(m_isolate, &m_returnValue); }
    Optional<Escargot::ValueRef*> result() const { return m_returnValue; }

private:
    Isolate* m_isolate;
    const detail::CallbackArguments& m_arguments;
    mutable Optional<Escargot::ValueRef*> m_returnValue;
    Local<Value> m_newTarget;
};

using FunctionCallback = void (*)(const FunctionCallbackInfo<Value>& info);
using ExtensionCallback = bool (*)(const FunctionCallbackInfo<Value>& info);
using WasmStreamingCallback = FunctionCallback;
enum class WasmAsyncSuccess { kSuccess,
                              kFail };
using WasmAsyncResolvePromiseCallback = void (*)(Isolate*, Local<Context>, Local<Promise::Resolver>, Local<Value>, WasmAsyncSuccess);

class WasmStreaming final {
public:
    class Client {
    public:
        virtual ~Client() = default;
        virtual void OnModuleCompiled(CompiledWasmModule module) = 0;
    };

    class WasmStreamingImpl;
    explicit WasmStreaming(std::unique_ptr<WasmStreamingImpl> impl);
    ~WasmStreaming();
    void OnBytesReceived(const uint8_t* bytes, size_t size);
    void Finish(bool canUseCompiledModule = true);
    void Abort(MaybeLocal<Value> exception);
    bool SetCompiledModuleBytes(const uint8_t* bytes, size_t size);
    void SetMoreFunctionsCanBeSerializedCallback(std::function<void(CompiledWasmModule)> callback);
    void SetClient(std::shared_ptr<Client> client);
    void SetUrl(const char* url, size_t length);
    static std::shared_ptr<WasmStreaming> Unpack(Isolate* isolate, Local<Value> value);

private:
    friend class Context;
    friend class Isolate;
    friend class WasmModuleObjectBuilderStreaming;
    static bool install(Local<Context> context);
    static bool allowed(Local<Context> context, Local<Promise::Resolver> resolver);
    static void start(const FunctionCallbackInfo<Value>& info);
    static Optional<WasmStreamingCallback> attach(Isolate* isolate, Local<Value> key, std::shared_ptr<WasmStreaming> stream);
    std::unique_ptr<WasmStreamingImpl> m_impl;
};

enum class ConstructorBehavior { kThrow,
                                 kAllow };

class Location {
public:
    Location(int line = -1, int column = -1)
        : m_line(line)
        , m_column(column)
    {
    }
    int GetLineNumber() const { return m_line; }
    int GetColumnNumber() const { return m_column; }

private:
    int m_line, m_column;
};

class Function : public Object {
public:
    static Function* Cast(v8::Value* value);
    explicit Function(Escargot::ValueRef* value);
    Data* clone() const override;
    void SetName(Local<String> name);
    static constexpr int kLineOffsetNotFound = -1;
    Local<Value> GetName() const;
    Local<Value> GetInferredName() const;
    Local<Value> GetDebugName() const;
    Local<Value> GetDisplayName() const;
    Local<Value> GetBoundFunction() const;
    MaybeLocal<UnboundScript> GetUnboundScript() const;
    bool Experimental_IsNopFunction() const;
    int ScriptId() const;
    ScriptOrigin GetScriptOrigin() const;
    int GetScriptLineNumber() const;
    int GetScriptColumnNumber() const;
    int GetScriptStartPosition() const;
    Location GetScriptLocation() const;
    MaybeLocal<Object> NewInstanceWithSideEffectType(Local<Context> context, int argc, Local<Value> argv[],
                                                     SideEffectType effects = SideEffectType::kHasSideEffect) const;
    MaybeLocal<Value> Call(Isolate* isolate, Local<Context> context, Local<Value> receiver, int argc, Local<Value> argv[]);
    MaybeLocal<String> FunctionProtoToString(Local<Context> context);
    static MaybeLocal<Function> New(Local<Context> context, FunctionCallback callback,
                                    Local<Value> data = Local<Value>(), int length = 0,
                                    ConstructorBehavior behavior = ConstructorBehavior::kAllow,
                                    SideEffectType effects = SideEffectType::kHasSideEffect);
    MaybeLocal<Value> Call(Local<Context> context, Local<Value> receiver,
                           int argc, Local<Value> argv[]);
    MaybeLocal<Object> NewInstance(Local<Context> context, int argc = 0,
                                   Local<Value> argv[] = nullptr) const;
};


template <typename T>
class PropertyCallbackInfo {
public:
    PropertyCallbackInfo(Isolate* isolate, Local<Object> holder,
                         Local<Object> receiver, Local<Value> data, bool shouldThrow = false)
        : m_isolate(isolate)
        , m_shouldThrow(shouldThrow)
        , m_holder(holder)
        , m_receiver(receiver)
        , m_data(data)
    {
    }
    Isolate* GetIsolate() const { return m_isolate; }
    bool ShouldThrowOnError() const { return m_shouldThrow; }
    Local<Object> HolderV2() const;
    Local<Object> Holder() const { return m_holder; }
    Local<Object> This() const { return m_receiver; }
    Local<Value> Data() const { return m_data; }
    ReturnValue<T> GetReturnValue() const { return ReturnValue<T>(m_isolate, &m_result); }
    Optional<Escargot::ValueRef*> result() const { return m_result; }

private:
    Isolate* m_isolate;
    bool m_shouldThrow;
    Local<Object> m_holder;
    Local<Object> m_receiver;
    Local<Value> m_data;
    mutable Optional<Escargot::ValueRef*> m_result;
};

class PropertyDescriptor {
public:
    struct PrivateData {
    private:
        friend class PropertyDescriptor;
        Local<Value> m_value, m_get, m_set;
        Optional<bool> m_writable, m_enumerable, m_configurable;
    };
    PrivateData* get_private() const { return &m_data; }

    PropertyDescriptor() = default;
    explicit PropertyDescriptor(Local<Value> value)
    {
        m_data.m_value = value;
    }
    PropertyDescriptor(Local<Value> value, bool writable)
        : PropertyDescriptor(value)
    {
        m_data.m_writable = writable;
    }
    PropertyDescriptor(Local<Value> get, Local<Value> set)
    {
        m_data.m_get = get;
        m_data.m_set = set;
    }
    PropertyDescriptor(Isolate* isolate, const Escargot::ObjectPropertyDescriptorRef& descriptor);
    Local<Value> value() const { return m_data.m_value; }
    Local<Value> get() const { return m_data.m_get; }
    Local<Value> set() const { return m_data.m_set; }
    bool has_value() const { return !m_data.m_value.IsEmpty(); }
    bool has_get() const { return !m_data.m_get.IsEmpty(); }
    bool has_set() const { return !m_data.m_set.IsEmpty(); }
    bool has_writable() const { return m_data.m_writable.has_value(); }
    bool writable() const { return m_data.m_writable.value_or(false); }
    bool has_enumerable() const { return m_data.m_enumerable.has_value(); }
    bool enumerable() const { return m_data.m_enumerable.value_or(false); }
    bool has_configurable() const { return m_data.m_configurable.has_value(); }
    bool configurable() const { return m_data.m_configurable.value_or(false); }
    void set_enumerable(bool value) { m_data.m_enumerable = value; }
    void set_configurable(bool value) { m_data.m_configurable = value; }

private:
    mutable PrivateData m_data;
};

enum class PropertyHandlerFlags {
    kNone = 0,
    kAllCanRead = 1,
    kNonMasking = 2,
    kOnlyInterceptStrings = 4,
    kHasNoSideEffect = 8,
};

enum class Intercepted : uint8_t { kNo,
                                   kYes };

namespace detail {
// The legacy ABI encodes interception by setting a return value. Current
// callbacks return an explicit decision and use a void return slot for
// setters and definers. Keep both function pointer types intact.
template <typename Legacy, typename Current>
struct Interceptor {
    Interceptor(Legacy callback)
        : legacy(callback)
    {
    }
    Interceptor(Current callback)
        : current(callback)
    {
    }
    explicit operator bool() const { return current.unwrap() || legacy.unwrap(); }
    internal::Optional<Legacy> legacy;
    internal::Optional<Current> current;
};
} // namespace detail

template <typename Key>
struct PropertyHandlerConfiguration {
    using Getter = void (*)(Key, const PropertyCallbackInfo<Value>&);
    using Setter = void (*)(Key, Local<Value>, const PropertyCallbackInfo<Value>&);
    using Query = void (*)(Key, const PropertyCallbackInfo<Integer>&);
    using Deleter = void (*)(Key, const PropertyCallbackInfo<Boolean>&);
    using Enumerator = void (*)(const PropertyCallbackInfo<Array>&);
    using Definer = void (*)(Key, const PropertyDescriptor&, const PropertyCallbackInfo<Value>&);
    using Descriptor = Getter;
    using GetterV2 = Intercepted (*)(Key, const PropertyCallbackInfo<Value>&);
    using SetterV2 = Intercepted (*)(Key, Local<Value>, const PropertyCallbackInfo<void>&);
    using QueryV2 = Intercepted (*)(Key, const PropertyCallbackInfo<Integer>&);
    using DeleterV2 = Intercepted (*)(Key, const PropertyCallbackInfo<Boolean>&);
    using DefinerV2 = Intercepted (*)(Key, const PropertyDescriptor&, const PropertyCallbackInfo<void>&);
    using DescriptorV2 = GetterV2;
    PropertyHandlerConfiguration(Getter getter = nullptr, Setter setter = nullptr,
                                 Query query = nullptr, Deleter deleter = nullptr,
                                 Enumerator enumerator = nullptr, Local<Value> data = {},
                                 PropertyHandlerFlags flags = PropertyHandlerFlags::kNone)
        : PropertyHandlerConfiguration(getter, setter, query, deleter, enumerator,
                                       nullptr, nullptr, data, flags)
    {
    }
    PropertyHandlerConfiguration(Getter getter, Setter setter, Descriptor descriptor,
                                 Deleter deleter, Enumerator enumerator, Definer definer,
                                 Local<Value> data = {}, PropertyHandlerFlags flags = PropertyHandlerFlags::kNone)
        : PropertyHandlerConfiguration(getter, setter, nullptr, deleter, enumerator,
                                       definer, descriptor, data, flags)
    {
    }
    PropertyHandlerConfiguration(Getter getter, Setter setter, Query query,
                                 Deleter deleter, Enumerator enumerator, Definer definer,
                                 Descriptor descriptor, Local<Value> data = {},
                                 PropertyHandlerFlags flags = PropertyHandlerFlags::kNone)
        : getter(getter)
        , setter(setter)
        , query(query)
        , deleter(deleter)
        , enumerator(enumerator)
        , definer(definer)
        , descriptor(descriptor)
        , data(data)
        , flags(flags)
    {
    }
    template <typename = void>
    PropertyHandlerConfiguration(GetterV2 getter, SetterV2 setter = nullptr,
                                 QueryV2 query = nullptr, DeleterV2 deleter = nullptr,
                                 Enumerator enumerator = nullptr, Local<Value> data = {},
                                 PropertyHandlerFlags flags = PropertyHandlerFlags::kNone)
        : PropertyHandlerConfiguration(getter, setter, query, deleter, enumerator,
                                       nullptr, nullptr, data, flags)
    {
    }
    template <typename = void>
    PropertyHandlerConfiguration(GetterV2 getter, SetterV2 setter, DescriptorV2 descriptor,
                                 DeleterV2 deleter, Enumerator enumerator, DefinerV2 definer,
                                 Local<Value> data = {}, PropertyHandlerFlags flags = PropertyHandlerFlags::kNone)
        : PropertyHandlerConfiguration(getter, setter, nullptr, deleter, enumerator,
                                       definer, descriptor, data, flags)
    {
    }
    template <typename = void>
    PropertyHandlerConfiguration(GetterV2 getter, SetterV2 setter, QueryV2 query,
                                 DeleterV2 deleter, Enumerator enumerator, DefinerV2 definer,
                                 DescriptorV2 descriptor, Local<Value> data = {},
                                 PropertyHandlerFlags flags = PropertyHandlerFlags::kNone)
        : getter(getter)
        , setter(setter)
        , query(query)
        , deleter(deleter)
        , enumerator(enumerator)
        , definer(definer)
        , descriptor(descriptor)
        , data(data)
        , flags(flags)
    {
    }
    detail::Interceptor<Getter, GetterV2> getter;
    detail::Interceptor<Setter, SetterV2> setter;
    detail::Interceptor<Query, QueryV2> query;
    detail::Interceptor<Deleter, DeleterV2> deleter;
    Enumerator enumerator;
    detail::Interceptor<Definer, DefinerV2> definer;
    detail::Interceptor<Descriptor, DescriptorV2> descriptor;
    Local<Value> data;
    PropertyHandlerFlags flags;
};
using NamedPropertyHandlerConfiguration = PropertyHandlerConfiguration<Local<Name>>;
using IndexedPropertyHandlerConfiguration = PropertyHandlerConfiguration<uint32_t>;
using NamedPropertyGetterCallback = NamedPropertyHandlerConfiguration::GetterV2;
using IndexedPropertyGetterCallbackV2 = IndexedPropertyHandlerConfiguration::GetterV2;
using NamedPropertySetterCallback = NamedPropertyHandlerConfiguration::SetterV2;
using IndexedPropertySetterCallbackV2 = IndexedPropertyHandlerConfiguration::SetterV2;
using NamedPropertyQueryCallback = NamedPropertyHandlerConfiguration::QueryV2;
using IndexedPropertyQueryCallbackV2 = IndexedPropertyHandlerConfiguration::QueryV2;
using NamedPropertyDeleterCallback = NamedPropertyHandlerConfiguration::DeleterV2;
using IndexedPropertyDeleterCallbackV2 = IndexedPropertyHandlerConfiguration::DeleterV2;
using NamedPropertyDefinerCallback = NamedPropertyHandlerConfiguration::DefinerV2;
using IndexedPropertyDefinerCallbackV2 = IndexedPropertyHandlerConfiguration::DefinerV2;
using NamedPropertyDescriptorCallback = NamedPropertyHandlerConfiguration::DescriptorV2;
using IndexedPropertyDescriptorCallbackV2 = IndexedPropertyHandlerConfiguration::DescriptorV2;
using NamedPropertyEnumeratorCallback = NamedPropertyHandlerConfiguration::Enumerator;
using IndexedPropertyGetterCallback = IndexedPropertyHandlerConfiguration::Getter;
using IndexedPropertySetterCallback = IndexedPropertyHandlerConfiguration::Setter;
using IndexedPropertyQueryCallback = IndexedPropertyHandlerConfiguration::Query;
using IndexedPropertyDeleterCallback = IndexedPropertyHandlerConfiguration::Deleter;
using IndexedPropertyEnumeratorCallback = IndexedPropertyHandlerConfiguration::Enumerator;
using IndexedPropertyDefinerCallback = IndexedPropertyHandlerConfiguration::Definer;
using IndexedPropertyDescriptorCallback = IndexedPropertyHandlerConfiguration::Descriptor;
using GenericNamedPropertyGetterCallback = NamedPropertyHandlerConfiguration::Getter;
using GenericNamedPropertySetterCallback = NamedPropertyHandlerConfiguration::Setter;
using GenericNamedPropertyQueryCallback = NamedPropertyHandlerConfiguration::Query;
using GenericNamedPropertyDeleterCallback = NamedPropertyHandlerConfiguration::Deleter;
using GenericNamedPropertyEnumeratorCallback = NamedPropertyHandlerConfiguration::Enumerator;
using GenericNamedPropertyDefinerCallback = NamedPropertyHandlerConfiguration::Definer;
using GenericNamedPropertyDescriptorCallback = NamedPropertyHandlerConfiguration::Descriptor;

enum AccessType { ACCESS_GET,
                  ACCESS_SET,
                  ACCESS_HAS,
                  ACCESS_DELETE,
                  ACCESS_KEYS };
using AccessCheckCallback = bool (*)(Local<Context>, Local<Object>, Local<Value>);
using FailedAccessCheckCallback = void (*)(Local<Object>, AccessType, Local<Value>);

enum Intrinsic { kArrayProto_entries,
                 kArrayProto_forEach,
                 kArrayProto_keys,
                 kArrayProto_values,
                 kArrayPrototype,
                 kAsyncIteratorPrototype,
                 kErrorPrototype,
                 kIteratorPrototype,
                 kMapIteratorPrototype,
                 kObjProto_valueOf,
                 kSetIteratorPrototype };

class Template : public Data {
public:
    Escargot::TemplateRef* escargotTemplate() const { return m_template.get(); }
    template <typename T>
    void Set(Isolate* isolate, const char* name, Local<T> value, PropertyAttribute attributes = None)
    {
        Set(String::NewFromUtf8(isolate, name, NewStringType::kInternalized).ToLocalChecked(), value, attributes);
    }
    void SetPrivate(Local<Private> name, Local<Data> value, PropertyAttribute attributes = None);
    void SetIntrinsicDataProperty(Local<Name> name, Intrinsic intrinsic, PropertyAttribute attributes = None);
    void Set(Local<Name> name, Local<Data> value, PropertyAttribute attributes = None);
    void SetNativeDataProperty(Local<Name> name, AccessorNameGetterCallback getter,
                               AccessorNameSetterCallback setter = nullptr, Local<Value> data = {},
                               PropertyAttribute attributes = None,
                               SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                               SideEffectType setterEffect = SideEffectType::kHasSideEffect)
    {
        SetNativeDataProperty(name, getter, setter, data, attributes, Local<AccessorSignature>(), DEFAULT, getterEffect, setterEffect);
    }
    void SetNativeDataProperty(Local<Name> name, AccessorNameGetterCallback getter, AccessorNameSetterCallback setter,
                               Local<Value> data, PropertyAttribute attributes, Local<AccessorSignature> signature,
                               AccessControl settings = DEFAULT,
                               SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                               SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    void SetNativeDataProperty(Local<String> name, AccessorGetterCallback getter,
                               AccessorSetterCallback setter = nullptr, Local<Value> data = {},
                               PropertyAttribute attributes = None,
                               SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                               SideEffectType setterEffect = SideEffectType::kHasSideEffect)
    {
        SetNativeDataProperty(name, getter, setter, data, attributes, Local<AccessorSignature>(), DEFAULT, getterEffect, setterEffect);
    }
    void SetNativeDataProperty(Local<String> name, AccessorGetterCallback getter, AccessorSetterCallback setter,
                               Local<Value> data, PropertyAttribute attributes, Local<AccessorSignature> signature,
                               AccessControl settings = DEFAULT,
                               SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                               SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    void SetNativeDataProperty(Local<Name> name, AccessorNameGetterCallback getter, AccessorNameSetterCallback setter,
                               Local<Value> data, PropertyAttribute attributes, AccessControl,
                               SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                               SideEffectType setterEffect = SideEffectType::kHasSideEffect)
    {
        SetNativeDataProperty(name, getter, setter, data, attributes, getterEffect, setterEffect);
    }
    void SetNativeDataProperty(Local<String> name, AccessorGetterCallback getter, AccessorSetterCallback setter,
                               Local<Value> data, PropertyAttribute attributes, AccessControl,
                               SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                               SideEffectType setterEffect = SideEffectType::kHasSideEffect)
    {
        SetNativeDataProperty(name, getter, setter, data, attributes, getterEffect, setterEffect);
    }
    void SetLazyDataProperty(Local<Name> name, AccessorNameGetterCallback getter,
                             Local<Value> data = {}, PropertyAttribute attributes = None,
                             SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                             SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    void SetAccessorProperty(Local<Name> name, Local<FunctionTemplate> getter = {},
                             Local<FunctionTemplate> setter = {},
                             PropertyAttribute attributes = None, AccessControl settings = DEFAULT);

protected:
    explicit Template(Escargot::TemplateRef* value);
    mutable Escargot::PersistentRefHolder<Escargot::TemplateRef> m_template;
};

class DictionaryTemplate final : public Data {
public:
    static DictionaryTemplate* Cast(Data* data) { return static_cast<DictionaryTemplate*>(data); }
    static Local<DictionaryTemplate> New(Isolate* isolate, MemorySpan<const std::string_view> names);
    Local<Object> NewInstance(Local<Context> context, MemorySpan<MaybeLocal<Value>> values);
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = m_names.get()] { return new DictionaryTemplate(ref); });
    }
    Data* clone() const override { return new DictionaryTemplate(m_names.get()); }
    const void* identity() const override { return m_names.get(); }

private:
    explicit DictionaryTemplate(Escargot::ValueVectorRef* names)
        : m_names(names)
    {
    }
    mutable Escargot::PersistentRefHolder<Escargot::ValueVectorRef> m_names;
};

class ObjectTemplate : public Template {
public:
    static ObjectTemplate* Cast(v8::Data* value) { return static_cast<ObjectTemplate*>(value); }
    bool IsObjectTemplate() const override { return true; }
    explicit ObjectTemplate(Escargot::ObjectTemplateRef* value);
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = escargotObjectTemplate()] { return new ObjectTemplate(ref); });
    }
    Data* clone() const override;
    const void* identity() const override { return escargotTemplate(); }
    static Local<ObjectTemplate> New(Isolate* isolate, Local<FunctionTemplate> constructor = {});
    void MarkAsUndetectable();
    void SetImmutableProto();
    bool IsImmutableProto() const;
    void SetCodeLike();
    bool IsCodeLike() const;
    MaybeLocal<Object> NewInstance(Local<Context> context);
    void SetAccessor(Local<String> name, AccessorGetterCallback getter,
                     AccessorSetterCallback setter = nullptr, Local<Value> data = {},
                     AccessControl settings = DEFAULT, PropertyAttribute attributes = None, Local<AccessorSignature> signature = {},
                     SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                     SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    void SetAccessor(Local<String> name, AccessorGetterCallback getter,
                     AccessorSetterCallback setter, Local<Value> data, PropertyAttribute attributes,
                     SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                     SideEffectType setterEffect = SideEffectType::kHasSideEffect)
    {
        SetAccessor(name, getter, setter, data, DEFAULT, attributes, {}, getterEffect, setterEffect);
    }
    void SetAccessor(Local<Name> name, AccessorNameGetterCallback getter,
                     AccessorNameSetterCallback setter = nullptr, Local<Value> data = {},
                     AccessControl settings = DEFAULT, PropertyAttribute attributes = None, Local<AccessorSignature> signature = {},
                     SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                     SideEffectType setterEffect = SideEffectType::kHasSideEffect);
    void SetAccessor(Local<Name> name, AccessorNameGetterCallback getter,
                     AccessorNameSetterCallback setter, Local<Value> data, PropertyAttribute attributes,
                     SideEffectType getterEffect = SideEffectType::kHasSideEffect,
                     SideEffectType setterEffect = SideEffectType::kHasSideEffect)
    {
        SetAccessor(name, getter, setter, data, DEFAULT, attributes, {}, getterEffect, setterEffect);
    }
    void SetHandler(const NamedPropertyHandlerConfiguration& configuration);
    void SetHandler(const IndexedPropertyHandlerConfiguration& configuration);
    void SetIndexedPropertyHandler(IndexedPropertyGetterCallback getter,
                                   IndexedPropertySetterCallback setter = nullptr,
                                   IndexedPropertyQueryCallback query = nullptr,
                                   IndexedPropertyDeleterCallback deleter = nullptr,
                                   IndexedPropertyEnumeratorCallback enumerator = nullptr,
                                   Local<Value> data = {})
    {
        SetHandler(IndexedPropertyHandlerConfiguration(getter, setter, query, deleter, enumerator, data));
    }
    void SetAccessCheckCallback(AccessCheckCallback callback, Local<Value> data = {});
    void SetAccessCheckCallbackAndHandler(AccessCheckCallback callback,
                                          const NamedPropertyHandlerConfiguration& named,
                                          const IndexedPropertyHandlerConfiguration& indexed,
                                          Local<Value> data = {});
    void SetCallAsFunctionHandler(FunctionCallback callback, Local<Value> data = {});
    void SetInternalFieldCount(int count);
    int InternalFieldCount() const;
    Escargot::ObjectTemplateRef* escargotObjectTemplate() const;
};

enum class ExceptionContext : uint32_t {
    kUnknown,
    kConstructor,
    kOperation,
    kAttributeGet,
    kAttributeSet,
    kIndexedQuery,
    kIndexedGetter,
    kIndexedDescriptor,
    kIndexedSetter,
    kIndexedDefiner,
    kIndexedDeleter,
    kNamedQuery,
    kNamedGetter,
    kNamedDescriptor,
    kNamedSetter,
    kNamedDefiner,
    kNamedDeleter,
    kNamedEnumerator,
};

class ExceptionPropagationMessage {
public:
    ExceptionPropagationMessage(Isolate* isolate, Local<Object> exception, Local<String> interfaceName,
                                Local<String> propertyName, ExceptionContext context)
        : m_isolate(isolate)
        , m_exception(exception)
        , m_interfaceName(interfaceName)
        , m_propertyName(propertyName)
        , m_context(context)
    {
    }
    Isolate* GetIsolate() const { return m_isolate; }
    Local<Object> GetException() const { return m_exception; }
    Local<String> GetInterfaceName() const { return m_interfaceName; }
    Local<String> GetPropertyName() const { return m_propertyName; }
    ExceptionContext GetExceptionContext() const { return m_context; }

private:
    Isolate* m_isolate;
    Local<Object> m_exception;
    Local<String> m_interfaceName;
    Local<String> m_propertyName;
    ExceptionContext m_context;
};
using ExceptionPropagationCallback = void (*)(ExceptionPropagationMessage);

class FunctionTemplate : public Template {
public:
    static FunctionTemplate* Cast(v8::Data* value) { return static_cast<FunctionTemplate*>(value); }
    bool IsFunctionTemplate() const override { return true; }
    explicit FunctionTemplate(Escargot::FunctionTemplateRef* value);
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = escargotFunctionTemplate()] { return new FunctionTemplate(ref); });
    }
    Data* clone() const override;
    const void* identity() const override { return escargotTemplate(); }
    static Local<FunctionTemplate> New(Isolate* isolate,
                                       FunctionCallback callback = nullptr,
                                       Local<Value> data = Local<Value>(),
                                       Local<Signature> signature = Local<Signature>(),
                                       int length = 0,
                                       ConstructorBehavior behavior = ConstructorBehavior::kAllow,
                                       SideEffectType effects = SideEffectType::kHasSideEffect,
                                       const CFunction* fast = nullptr, uint16_t instanceType = 0,
                                       uint16_t firstReceiverType = 0, uint16_t lastReceiverType = 0);
    static Local<FunctionTemplate> NewWithCFunctionOverloads(Isolate* isolate, FunctionCallback callback = nullptr,
                                                             Local<Value> data = {}, Local<Signature> signature = {}, int length = 0,
                                                             ConstructorBehavior behavior = ConstructorBehavior::kAllow,
                                                             SideEffectType effects = SideEffectType::kHasSideEffect,
                                                             const MemorySpan<const CFunction>& overloads = {});
    static Local<FunctionTemplate> NewWithCache(Isolate* isolate, FunctionCallback callback,
                                                Local<Private> cacheProperty, Local<Value> data = {},
                                                Local<Signature> signature = {}, int length = 0,
                                                SideEffectType effects = SideEffectType::kHasSideEffect);
    MaybeLocal<Object> NewRemoteInstance();
    void SetAcceptAnyReceiver(bool value);
    void SetCallHandler(FunctionCallback callback, Local<Value> data = {},
                        SideEffectType effects = SideEffectType::kHasSideEffect,
                        const MemorySpan<const CFunction>& overloads = {});
    void SetCallHandler(FunctionCallback callback, Local<Value> data, SideEffectType effects, const CFunction* fast)
    {
        SetCallHandler(callback, data, effects, MemorySpan<const CFunction>(fast, fast ? 1 : 0));
    }
    MaybeLocal<Function> GetFunction(Local<Context> context);
    Local<ObjectTemplate> InstanceTemplate();
    Local<ObjectTemplate> PrototypeTemplate();
    void SetClassName(Local<String> name);
    void SetInterfaceName(Local<String> name);
    void SetExceptionContext(ExceptionContext context);
    bool IsLeafTemplateForApiObject(Local<Value> value) const;
    void SetLength(int length);
    void ReadOnlyPrototype();
    void Inherit(Local<FunctionTemplate> parent);
    void SetPrototypeProviderTemplate(Local<FunctionTemplate> provider);
    void RemovePrototype();
    bool HasInstance(Local<Value> value);
    Escargot::FunctionTemplateRef* escargotFunctionTemplate() const;
};

class Signature : public Data {
public:
    static Signature* Cast(v8::Data* value) { return static_cast<Signature*>(value); }
    explicit Signature(Escargot::FunctionTemplateRef* receiver)
        : m_receiver(receiver)
    {
    }
    static Local<Signature> New(Isolate* isolate, Local<FunctionTemplate> receiver = {});
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([receiver = internal::Optional<Escargot::FunctionTemplateRef*>(m_receiver.get())] { return new Signature(receiver.unwrap()); });
    }
    Data* clone() const override { return new Signature(m_receiver.get()); }
    const void* identity() const override { return m_receiver.get(); }
    Escargot::FunctionTemplateRef* receiver() const { return m_receiver.get(); }

private:
    mutable Escargot::PersistentRefHolder<Escargot::FunctionTemplateRef> m_receiver;
};

class HeapProfiler;

enum class MeasureMemoryMode { kSummary,
                               kDetailed };
enum class MeasureMemoryExecution { kDefault,
                                    kEager,
                                    kLazy };

class MeasureMemoryDelegate {
public:
    virtual ~MeasureMemoryDelegate() = default;
    virtual bool ShouldMeasure(Local<Context> context) = 0;
    struct Result {
        const MemorySpan<const Local<Context>>& contexts;
        const MemorySpan<const size_t>& sizes_in_bytes;
        size_t unattributed_size_in_bytes;
        size_t wasm_code_size_in_bytes;
        size_t wasm_metadata_size_in_bytes;
    };
    virtual void MeasurementComplete(Result result);
    virtual void MeasurementComplete(const std::vector<std::pair<Local<Context>, size_t>>&, size_t) {}
    static std::unique_ptr<MeasureMemoryDelegate> Default(Isolate* isolate, Local<Context> context,
                                                          Local<Promise::Resolver> resolver, MeasureMemoryMode mode);
};

class HeapObjectStatistics {
public:
    const char* object_type() const { return m_type; }
    const char* object_sub_type() const { return m_subType; }
    size_t object_count() const { return m_count; }
    size_t object_size() const { return m_size; }

private:
    friend class Isolate;
    const char* m_type = "";
    const char* m_subType = "";
    size_t m_count = 0;
    size_t m_size = 0;
};

// Escargot has no shared read-only heap. Its per-VM heap and shared
// backing stores are accounted for separately from this V8 space.
class SharedMemoryStatistics {
public:
    size_t read_only_space_size() const { return m_size; }
    size_t read_only_space_used_size() const { return m_used; }
    size_t read_only_space_physical_size() const { return m_physical; }

private:
    size_t m_size = 0;
    size_t m_used = 0;
    size_t m_physical = 0;
};

class HeapStatistics {
public:
    size_t total_heap_size() const { return m_totalHeapSize; }
    size_t used_heap_size() const { return m_usedHeapSize; }
    size_t heap_size_limit() const { return m_heapSizeLimit; }
    size_t total_heap_size_executable() const { return 0; } // No executable code in this heap.
    size_t total_physical_size() const { return m_totalHeapSize; }
    size_t total_available_size() const { return m_available; }
    size_t total_global_handles_size() const { return m_globalHandleCapacity; }
    size_t used_global_handles_size() const { return m_globalHandleBytes; }
    size_t external_memory() const { return m_externalMemory; }
    size_t malloced_memory() const { return m_nativeBytes; }
    size_t peak_malloced_memory() const { return m_peakNativeBytes; }
    size_t does_zap_garbage() const { return 0; }
    size_t number_of_native_contexts() const { return m_contexts; }
    size_t number_of_detached_contexts() const { return m_detached; }

private:
    friend class Isolate;
    size_t m_totalHeapSize = 0;
    size_t m_usedHeapSize = 0;
    size_t m_heapSizeLimit = 0;
    size_t m_available = 0;
    size_t m_globalHandleBytes = 0;
    size_t m_globalHandleCapacity = 0;
    size_t m_externalMemory = 0;
    size_t m_nativeBytes = 0;
    size_t m_peakNativeBytes = 0;
    size_t m_contexts = 0;
    size_t m_detached = 0;
};

class HeapCodeStatistics {
public:
    size_t bytecode_and_metadata_size() const { return m_bytecode; }
    size_t external_script_source_size() const { return m_externalSource; }
    // This interpreter neither generates native code nor uses a V8 CPU profiler.
    size_t code_and_metadata_size() const { return 0; }
    size_t cpu_profiler_metadata_size() const { return 0; }

private:
    friend class Isolate;
    size_t m_bytecode = 0;
    size_t m_externalSource = 0;
};

class HeapSpaceStatistics {
public:
    const char* space_name() const { return "bdwgc"; }
    size_t space_size() const { return m_capacity; }
    size_t space_used_size() const { return m_capacity - m_available; }
    size_t space_available_size() const { return m_available; }
    size_t physical_space_size() const { return m_capacity; }

private:
    friend class Isolate;
    size_t m_capacity = 0;
    size_t m_available = 0;
};

enum RAILMode : unsigned {
    PERFORMANCE_RESPONSE,
    PERFORMANCE_ANIMATION,
    PERFORMANCE_IDLE,
    PERFORMANCE_LOAD
};

enum class MemoryPressureLevel { kNone,
                                 kModerate,
                                 kCritical };
enum class ContextDependants { kNoDependants,
                               kSomeDependants };

struct ModifyCodeGenerationFromStringsResult {
    bool codegen_allowed = false;
    MaybeLocal<String> modified_source;
};

enum GCType {
    kGCTypeScavenge = 1 << 0,
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    kGCTypeMarkSweepCompact = 1 << 1,
    kGCTypeIncrementalMarking = 1 << 2,
    kGCTypeProcessWeakCallbacks = 1 << 3,
    kGCTypeAll = (1 << 4) - 1,
#else
    kGCTypeMinorMarkSweep = 1 << 1,
    kGCTypeMarkSweepCompact = 1 << 2,
    kGCTypeIncrementalMarking = 1 << 3,
    kGCTypeProcessWeakCallbacks = 1 << 4,
    kGCTypeAll = (1 << 5) - 1,
#endif
};
enum GCCallbackFlags {
    kNoGCCallbackFlags = 0,
    kGCCallbackFlagConstructRetainedObjectInfos = 1 << 1,
    kGCCallbackFlagForced = 1 << 2,
    kGCCallbackFlagSynchronousPhantomCallbackProcessing = 1 << 3,
    kGCCallbackFlagCollectAllAvailableGarbage = 1 << 4,
    kGCCallbackFlagCollectAllExternalMemory = 1 << 5,
    kGCCallbackScheduleIdleGarbageCollection = 1 << 6,
};
using GCCallback = void (*)(GCType, GCCallbackFlags);
using StackState = cppgc::EmbedderStackState;
using NearHeapLimitCallback = size_t (*)(void*, size_t, size_t);
enum class MicrotasksPolicy { kExplicit,
                              kScoped,
                              kAuto };

using EntropySource = bool (*)(unsigned char*, size_t);
using FatalErrorCallback = void (*)(const char*, const char*);
using DcheckErrorCallback = void (*)(const char*, int, const char*);
using V8FatalErrorCallback = void (*)(const char*, int, const char*);
#if defined(ESCARGOT_V8_COMPAT_COBALT)
using OOMErrorCallback = void (*)(const char*, bool);
#else
using OOMErrorCallback = void (*)(const char*, const OOMDetails&);
#endif
enum class CrashKeyId {
    kIsolateAddress,
    kReadonlySpaceFirstPageAddress,
    kMapSpaceFirstPageAddress,
#if !defined(ESCARGOT_V8_COMPAT_COBALT)
    kOldSpaceFirstPageAddress,
    kCodeRangeBaseAddress,
#endif
    kCodeSpaceFirstPageAddress,
    kDumpType,
    kSnapshotChecksumCalculated,
    kSnapshotChecksumExpected
};
using AddCrashKeyCallback = void (*)(CrashKeyId, const std::string&);
using PrepareStackTraceCallback = MaybeLocal<Value> (*)(Local<Context>, Local<Value>, Local<Array>);
enum class PromiseHookType { kInit,
                             kResolve,
                             kBefore,
                             kAfter };
using InterruptCallback = void (*)(Isolate*, void*);
using PromiseHook = void (*)(PromiseHookType, Local<Promise>, Local<Value>);
enum PromiseRejectEvent {
    kPromiseRejectWithNoHandler,
    kPromiseHandlerAddedAfterReject,
    kPromiseRejectAfterResolved,
    kPromiseResolveAfterResolved
};

class PromiseRejectMessage {
public:
    PromiseRejectMessage(Local<Promise> promise, PromiseRejectEvent event, Local<Value> value)
        : m_promise(promise)
        , m_event(event)
        , m_value(value)
    {
    }
    Local<Promise> GetPromise() const { return m_promise; }
    PromiseRejectEvent GetEvent() const { return m_event; }
    Local<Value> GetValue() const { return m_value; }

private:
    Local<Promise> m_promise;
    PromiseRejectEvent m_event;
    Local<Value> m_value;
};

using CounterLookupCallback = int* (*)(const char*);
using CreateHistogramCallback = void* (*)(const char*, int, int, size_t);
using AddHistogramSampleCallback = void (*)(void*, int);
enum LogEventStatus : int { kStart = 0,
                            kEnd = 1,
                            kLog = 2,
                            kStamp = kLog };
using LogEventCallback = void (*)(const char*, int);
using MicrotaskCallback = void (*)(void*);
using MicrotasksCompletedCallbackWithData = void (*)(Isolate*, void*);
using MicrotasksCompletedCallback = void (*)(Isolate*);
using BeforeCallEnteredCallback = void (*)(Isolate*);
using CallCompletedCallback = void (*)(Isolate*);
using PromiseRejectCallback = void (*)(PromiseRejectMessage);
using HostCreateShadowRealmContextCallback = MaybeLocal<Context> (*)(Local<Context>);
using IsJSApiWrapperNativeErrorCallback = bool (*)(Isolate*, Local<Object>);
using SharedArrayBufferConstructorEnabledCallback = bool (*)(Local<Context>);
using JavaScriptCompileHintsMagicEnabledCallback = bool (*)(Local<Context>);
using HostInitializeImportMetaObjectCallback = void (*)(Local<Context>, Local<Module>, Local<Object>);
using HostImportModuleDynamicallyCallback = MaybeLocal<Promise> (*)(Local<Context>, Local<Data>, Local<Value>, Local<String>, Local<FixedArray>);
using LegacyHostImportModuleDynamicallyCallback = MaybeLocal<Promise> (*)(Local<Context>, Local<ScriptOrModule>, Local<String>);
using AllowCodeGenerationFromStringsCallback = bool (*)(Local<Context>, Local<String>);
using ModifyCodeGenerationFromStringsCallback = ModifyCodeGenerationFromStringsResult (*)(Local<Context>, Local<Value>);
using ModifyCodeGenerationFromStringsCallback2 = ModifyCodeGenerationFromStringsResult (*)(Local<Context>, Local<Value>, bool);
using AllowWasmCodeGenerationCallback = bool (*)(Local<Context>, Local<String>);

// V8 clients read, assign and delete these public pointer fields directly.
// Keep nullability explicit in the adapter and convert at the API boundary.
namespace detail {
struct RuntimeStats;
template <typename T>
class PointerField {
public:
    PointerField(T* value = nullptr)
    {
        if (value)
            m_value = value;
    }
    PointerField& operator=(T* value)
    {
        m_value = value ? Optional<T*>(value) : std::nullopt;
        return *this;
    }
    T* unwrap() const { return m_value.value_or(nullptr); }
    operator T*() const { return unwrap(); }
    T* operator->() const { return unwrap(); }

private:
    Optional<T*> m_value;
};
} // namespace detail

struct JitCodeEvent {
    enum EventType {
        CODE_ADDED,
        CODE_MOVED,
        CODE_REMOVED,
        CODE_ADD_LINE_POS_INFO,
        CODE_START_LINE_INFO_RECORDING,
        CODE_END_LINE_INFO_RECORDING
    };
    enum PositionType { POSITION,
                        STATEMENT_POSITION };
    enum CodeType { BYTE_CODE,
                    JIT_CODE,
                    WASM_CODE };
    struct name_t {
        const char* str;
        size_t len;
    };
    struct line_info_t {
        size_t offset;
        size_t pos;
        PositionType position_type;
    };
    struct wasm_source_info_t {
        const char* filename;
        size_t filename_size;
        const line_info_t* line_number_table;
        size_t line_number_table_size;
    };
    EventType type;
    CodeType code_type;
    void* code_start;
    size_t code_len;
    Local<UnboundScript> script;
    detail::PointerField<void> user_data;
    detail::PointerField<wasm_source_info_t> wasm_source_info;
    union {
        name_t name;
        line_info_t line_info;
        void* new_code_start;
    };
    Isolate* isolate;
};

enum JitCodeEventOptions {
    kJitCodeEventDefault = 0,
    kJitCodeEventEnumExisting = 1,
    kLastJitCodeEventOption = kJitCodeEventEnumExisting
};
using JitCodeEventHandler = void (*)(const JitCodeEvent*);

struct OOMDetails {
    bool is_heap_oom = false;
    detail::PointerField<const char> detail;
};

class ResourceConstraints {
public:
    void ConfigureDefaultsFromHeapSize(size_t initial, size_t maximum);
    void ConfigureDefaults(uint64_t physicalMemory, uint64_t virtualMemoryLimit);
    uint32_t* stack_limit() const { return m_stackLimit.unwrap(); }
    void set_stack_limit(uint32_t* value) { m_stackLimit = value; }
    size_t code_range_size_in_bytes() const { return m_codeRange; }
    void set_code_range_size_in_bytes(size_t value) { m_codeRange = value; }
    size_t max_old_generation_size_in_bytes() const { return m_maxOld; }
    void set_max_old_generation_size_in_bytes(size_t value) { m_maxOld = value; }
    size_t max_young_generation_size_in_bytes() const { return m_maxYoung; }
    void set_max_young_generation_size_in_bytes(size_t value) { m_maxYoung = value; }
    size_t initial_old_generation_size_in_bytes() const { return m_initialOld; }
    void set_initial_old_generation_size_in_bytes(size_t value) { m_initialOld = value; }
    size_t initial_young_generation_size_in_bytes() const { return m_initialYoung; }
    void set_initial_young_generation_size_in_bytes(size_t value) { m_initialYoung = value; }
    size_t code_range_size() const { return m_codeRange >> 20; }
    void set_code_range_size(size_t mb) { m_codeRange = mb << 20; }
    size_t max_semi_space_size_in_kb() const { return m_maxYoung / 3 / 1024; }
    void set_max_semi_space_size_in_kb(size_t kb) { m_maxYoung = kb * 3 * 1024; }
    size_t max_old_space_size() const { return m_maxOld >> 20; }
    void set_max_old_space_size(size_t mb) { m_maxOld = mb << 20; }
    size_t max_zone_pool_size() const { return m_zonePool; }
    void set_max_zone_pool_size(size_t bytes) { m_zonePool = bytes; }

private:
    detail::PointerField<uint32_t> m_stackLimit;
    size_t m_codeRange = 0;
    size_t m_maxOld = 0;
    size_t m_maxYoung = 0;
    size_t m_initialOld = 0;
    size_t m_initialYoung = 0;
    size_t m_zonePool = 0;
};

struct StartupData {
    detail::PointerField<const char> data;
    int raw_size = 0;
};

struct DeserializeInternalFieldsCallback {
    using CallbackFunction = void (*)(Local<Object>, int, StartupData, void*);
    DeserializeInternalFieldsCallback(CallbackFunction function = nullptr, void* argument = nullptr)
        : callback(function)
        , data(argument)
    {
    }
    detail::PointerField<std::remove_pointer_t<CallbackFunction>> callback;
    detail::PointerField<void> data;
};

class MicrotaskQueue {
public:
    static std::unique_ptr<MicrotaskQueue> New(Isolate* isolate, MicrotasksPolicy policy = MicrotasksPolicy::kAuto);
    ~MicrotaskQueue();
    MicrotaskQueue(const MicrotaskQueue&) = delete;
    MicrotaskQueue& operator=(const MicrotaskQueue&) = delete;
    void EnqueueMicrotask(Isolate* isolate, Local<Function> task);
    void EnqueueMicrotask(Isolate* isolate, MicrotaskCallback callback, void* data = nullptr);
    void AddMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data = nullptr);
    void RemoveMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data = nullptr);
    void PerformCheckpoint(Isolate* isolate);
    bool IsRunningMicrotasks() const;
    int GetMicrotasksScopeDepth() const;

private:
    friend class Isolate;
    friend class ApiCallScope;
    friend class Context;
    friend class MicrotasksScope;
    struct Impl;
    MicrotaskQueue(Isolate* isolate, MicrotasksPolicy policy, bool isDefault);
    void detach();
    std::unique_ptr<Impl> m_impl;
};

class PersistentHandleVisitor {
public:
    virtual ~PersistentHandleVisitor() = default;
    virtual void VisitPersistentHandle(Persistent<Value>*, uint16_t) {}
};

class Locker {
public:
    explicit Locker(Isolate* isolate);
    ~Locker();
    Locker(const Locker&) = delete;
    Locker& operator=(const Locker&) = delete;
    static bool IsLocked(Isolate* isolate);
    static bool IsActive();

private:
    Isolate* m_isolate;
};

class Unlocker {
public:
    explicit Unlocker(Isolate* isolate);
    ~Unlocker();
    Unlocker(const Unlocker&) = delete;
    Unlocker& operator=(const Unlocker&) = delete;

private:
    Isolate* m_isolate;
    size_t m_depth = 0;
};

class StackFrame : public Data {
public:
    struct Frame {
        std::string functionName;
        std::string scriptName;
        int line = 0;
        int column = 0;
        int position = -1;
        bool constructor = false;
        bool eval = false;
        bool user = false;
        std::shared_ptr<Escargot::PersistentRefHolder<Escargot::ScriptRef>> script;
    };

    explicit StackFrame(Frame frame);
    Data* clone() const override;
    const void* identity() const override { return this; }
    Local<String> GetFunctionName() const;
    Local<String> GetScriptName() const;
    Local<String> GetScriptNameOrSourceURL() const;
    Local<String> GetScriptSource() const;
    Local<String> GetScriptSourceMappingURL() const;
    Location GetLocation() const;
    int GetScriptId() const;
    int GetSourcePosition() const { return m_frame.position; }
    int GetLineNumber() const { return GetLocation().GetLineNumber() + 1; }
    int GetColumn() const { return GetLocation().GetColumnNumber() + 1; }
    bool IsEval() const { return m_frame.eval; }
    bool IsConstructor() const { return m_frame.constructor; }
    bool IsUserJavaScript() const { return m_frame.user; }
    bool IsWasm() const { return false; }

private:
    Frame m_frame;
};

class StackTrace : public Data {
public:
    struct Snapshot {
        std::vector<StackFrame::Frame> frames;
        int id;
    };
    using Capture = std::shared_ptr<const Snapshot>;
    explicit StackTrace(Capture trace);
    Data* clone() const override;
    const void* identity() const override { return m_trace.get(); }
    int GetID() const { return m_trace->id; }
    enum StackTraceOptions {
        kLineNumber = 1,
        kColumnOffset = (1 << 1) | kLineNumber,
        kScriptName = 1 << 2,
        kFunctionName = 1 << 3,
        kIsEval = 1 << 4,
        kIsConstructor = 1 << 5,
        kScriptNameOrSourceURL = 1 << 6,
        kScriptId = 1 << 7,
        kExposeFramesAcrossSecurityOrigins = 1 << 8,
        kOverview = kLineNumber | kColumnOffset | kScriptName | kFunctionName,
        kDetailed = kOverview | kIsEval | kIsConstructor | kScriptNameOrSourceURL
    };
    static Local<StackTrace> CurrentStackTrace(Isolate* isolate, int frameLimit, StackTraceOptions options = kDetailed);
    static Local<String> CurrentScriptNameOrSourceURL(Isolate* isolate);
    int GetFrameCount() const { return static_cast<int>(m_trace->frames.size()); }
    Local<StackFrame> GetFrame(Isolate* isolate, uint32_t index) const;

private:
    StackTrace::Capture m_trace;
};

// Escargot has a single address space for isolates. As in a single-group
// V8 build, copies refer to that group and moved-from handles are empty.
class IsolateGroup {
public:
    static IsolateGroup GetDefault() { return IsolateGroup(); }
    static bool CanCreateNewGroups() { return false; }
    [[noreturn]] static IsolateGroup Create()
    {
        detail::Failure::fatal(__FILE__, __LINE__, "Multiple isolate groups are unavailable");
    }
    IsolateGroup(const IsolateGroup&) = default;
    IsolateGroup& operator=(const IsolateGroup&) = default;
    IsolateGroup(IsolateGroup&& other) noexcept
        : m_valid(std::exchange(other.m_valid, false))
    {
    }
    IsolateGroup& operator=(IsolateGroup&& other) noexcept
    {
        if (this != &other)
            m_valid = std::exchange(other.m_valid, false);
        return *this;
    }
    bool operator==(const IsolateGroup& other) const { return m_valid == other.m_valid; }
    bool operator!=(const IsolateGroup& other) const { return !(*this == other); }

private:
    IsolateGroup() = default;
    bool m_valid = true;
};

class Isolate {
public:
    enum UseCounterFeature {
#include "v8-use-counter.inc"
    };
    using UseCounterCallback = void (*)(Isolate*, UseCounterFeature);
    void SetUseCounterCallback(UseCounterCallback callback);
    using GetExternallyAllocatedMemoryInBytesCallback = size_t (*)();
    void SetGetExternallyAllocatedMemoryInBytesCallback(GetExternallyAllocatedMemoryInBytesCallback callback);
    void SetEventLogger(LogEventCallback callback);
    void SetCounterFunction(CounterLookupCallback callback);
    void SetCreateHistogramFunction(CreateHistogramCallback callback);
    void SetAddHistogramSampleFunction(AddHistogramSampleCallback callback);
    void DumpAndResetStats();

    using AbortOnUncaughtExceptionCallback = bool (*)(Isolate*);
    using MessageCallback = void (*)(Local<Message>, Local<Value>);
    using ModifyCodeGenerationFromStringsCallback = ModifyCodeGenerationFromStringsCallback2;
    using AllowWasmCodeGenerationCallback = v8::AllowWasmCodeGenerationCallback;
    struct CreateParams {
        CreateParams()
            : allow_atomics_wait(true)
        {
        }
        bool allow_atomics_wait;
        ResourceConstraints constraints;
        detail::PointerField<std::remove_pointer_t<JitCodeEventHandler>> code_event_handler;
        detail::PointerField<std::remove_pointer_t<FatalErrorCallback>> fatal_error_callback;
        detail::PointerField<std::remove_pointer_t<OOMErrorCallback>> oom_error_callback;
        detail::PointerField<std::remove_pointer_t<CounterLookupCallback>> counter_lookup_callback;
        detail::PointerField<std::remove_pointer_t<CreateHistogramCallback>> create_histogram_callback;
        detail::PointerField<std::remove_pointer_t<AddHistogramSampleCallback>> add_histogram_sample_callback;
        detail::PointerField<CppHeap> cpp_heap;
        detail::PointerField<ArrayBuffer::Allocator> array_buffer_allocator;
        std::shared_ptr<ArrayBuffer::Allocator> array_buffer_allocator_shared;
    };
    enum class TimeZoneDetection { kSkip,
                                   kRedetect };
    enum MessageErrorLevel {
        kMessageError = 1,
        kMessageWarning = 2,
        kMessageInfo = 4,
        kMessageDebug = 8,
        kMessageLog = 16,
    };
    class Scope {
    public:
        explicit Scope(Isolate* isolate);
        ~Scope();

    private:
        Isolate* m_isolate;
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    };

    static Isolate* Allocate();
    static Isolate* Allocate(const IsolateGroup& group);
    IsolateGroup GetGroup() const { return IsolateGroup::GetDefault(); }
    static void Initialize(Isolate* isolate, const CreateParams& params);
    static Isolate* New(const CreateParams& params = CreateParams());
    static Isolate* New(const IsolateGroup& group, const CreateParams& params);
    static Isolate* NewFromEscargot(Escargot::VMInstanceRef* vm);
    static Isolate* GetCurrent();
    static Isolate* TryGetCurrent() { return GetCurrent(); }
    bool IsCurrent() const { return GetCurrent() == this; }
    bool HasPendingException() const { return peekException().has_value(); }
    void Enter();
    void Exit();
    bool IsInUse() const;
    void DiscardThreadSpecificMetadata();
    ArrayBuffer::Allocator* GetArrayBufferAllocator() const;
    void Deinitialize();
    static void Free(Isolate* isolate);
    void Dispose();

    Escargot::VMInstanceRef* escargotVM() const;
    std::thread::id ownerThread() const;
    Local<Context> GetCurrentContext() const;
    Local<Context> GetEnteredContext() const { return GetEnteredOrMicrotaskContext(); }
    Local<Context> GetEnteredOrMicrotaskContext() const;
    Local<Context> GetIncumbentContext();
    MaybeLocal<Data> GetCurrentHostDefinedOptions();
    int GetStackTraceLimit();
    std::string GetDefaultLocale();
    void LocaleConfigurationChangeNotification();
    void ClearCachesForTesting();
    static uint32_t GetNumberOfDataSlots();
    void SetData(uint32_t slot, void* data);
    void* GetData(uint32_t slot) const;
    Local<Value> GetContinuationPreservedEmbedderData();
    void SetContinuationPreservedEmbedderData(Local<Value> data);
    uint64_t GetHashSeed();
    HeapProfiler* GetHeapProfiler();
    void GetHeapStatistics(HeapStatistics* statistics) const;
    void SetMetricsRecorder(const std::shared_ptr<metrics::Recorder>& recorder);
    void AddNearHeapLimitCallback(NearHeapLimitCallback callback, void* data);
    void RemoveNearHeapLimitCallback(NearHeapLimitCallback callback, size_t heapLimit);
    void AutomaticallyRestoreInitialHeapLimit(double threshold = 0.5);
    // Deprecated upstream. Debugging no longer changes the heap limit.
    void IncreaseHeapLimitForDebugging() {}
    void RestoreOriginalHeapLimit() {}
    bool IsHeapLimitIncreasedForDebugging() { return false; }
    size_t NumberOfTrackedHeapObjectTypes();
    bool GetHeapObjectStatisticsAtLastGC(HeapObjectStatistics* statistics, size_t index);
    bool MeasureMemory(std::unique_ptr<MeasureMemoryDelegate> delegate,
                       MeasureMemoryExecution execution = MeasureMemoryExecution::kDefault);
    MaybeLocal<Promise> MeasureMemory(Local<Context> context, MeasureMemoryMode mode);
    size_t NumberOfHeapSpaces() const { return 1; }
    bool GetHeapSpaceStatistics(HeapSpaceStatistics* statistics, size_t index) const;
    bool GetHeapCodeAndMetadataStatistics(HeapCodeStatistics* statistics) const;
    size_t NumberOfPhantomHandleResetsSinceLastCall();
    enum class Priority { kBestEffort,
                          kUserVisible,
                          kUserBlocking };
    void SetPriority(Priority priority);
    void IsolateInForegroundNotification() { SetPriority(Priority::kUserBlocking); }
    void IsolateInBackgroundNotification() { SetPriority(Priority::kBestEffort); }
    void SetMemorySaverMode(bool enabled);
    void EnableMemorySavingsMode() { SetMemorySaverMode(true); }
    void DisableMemorySavingsMode() { SetMemorySaverMode(false); }
    void SetBatterySaverMode(bool enabled);
    void SetIdle(bool idle);
    void SetIsLoading(bool loading);
    void Freeze(bool frozen);
    void SetRAILMode(RAILMode mode);
    void UpdateLoadStartTime();
    bool IdleNotificationDeadline(double deadlineInSeconds);
    bool IsDead();
    void SetFatalErrorHandler(FatalErrorCallback callback);
    void SetJitCodeEventHandler(JitCodeEventOptions options, JitCodeEventHandler handler);
    void SetOOMErrorHandler(OOMErrorCallback callback);
    void SetAddCrashKeyCallback(AddCrashKeyCallback callback);
    void SetAbortOnUncaughtExceptionCallback(AbortOnUncaughtExceptionCallback callback);
    bool HasPendingBackgroundTasks();
    void MemoryPressureNotification(MemoryPressureLevel level);
    int ContextDisposedNotification(bool dependentContext = true);
    void ContextDisposedNotification(ContextDependants dependants);
    void ClearKeptObjects();
    void SetAllowAtomicsWait(bool allow);
    enum class AtomicsWaitEvent { kStartWait,
                                  kWokenUp,
                                  kTimedOut,
                                  kTerminatedExecution,
                                  kAPIStopped,
                                  kNotEqual };
    class AtomicsWaitWakeHandle {
    public:
        void Wake();

    private:
        friend class Isolate;
        explicit AtomicsWaitWakeHandle(void* item)
            : m_item(item)
        {
        }
        void* m_item;
    };
    using AtomicsWaitCallback = void (*)(AtomicsWaitEvent, Local<SharedArrayBuffer>, size_t, int64_t, double, AtomicsWaitWakeHandle*, void*);
    void SetAtomicsWaitCallback(AtomicsWaitCallback callback, void* data);
    void RunMicrotasks() { PerformMicrotaskCheckpoint(); }
    using GCCallback = void (*)(Isolate*, GCType, GCCallbackFlags);
    using GCCallbackWithData = void (*)(Isolate*, GCType, GCCallbackFlags, void*);
    void AddGCPrologueCallback(GCCallback callback, GCType filter = kGCTypeAll);
    void AddGCPrologueCallback(GCCallbackWithData callback, void* data = nullptr, GCType filter = kGCTypeAll);
    void AddGCEpilogueCallback(GCCallback callback, GCType filter = kGCTypeAll);
    void AddGCEpilogueCallback(GCCallbackWithData callback, void* data = nullptr, GCType filter = kGCTypeAll);
    void RemoveGCPrologueCallback(GCCallback callback);
    void RemoveGCPrologueCallback(GCCallbackWithData callback, void* data = nullptr);
    void RemoveGCEpilogueCallback(GCCallback callback);
    void RemoveGCEpilogueCallback(GCCallbackWithData callback, void* data = nullptr);
    int64_t AdjustAmountOfExternalAllocatedMemory(int64_t change);
    void SetStackLimit(uintptr_t stackLimit);
    void DateTimeConfigurationChangeNotification(TimeZoneDetection detection = TimeZoneDetection::kSkip);
    void SetModifyCodeGenerationFromStringsCallback(
        ModifyCodeGenerationFromStringsCallback callback);
    void SetModifyCodeGenerationFromStringsCallback(v8::ModifyCodeGenerationFromStringsCallback callback);
    void SetModifyCodeGenerationFromStringsCallback(std::nullptr_t);
    void SetAllowCodeGenerationFromStringsCallback(AllowCodeGenerationFromStringsCallback callback);
    void SetWasmStreamingCallback(WasmStreamingCallback callback);
    void SetWasmAsyncResolvePromiseCallback(WasmAsyncResolvePromiseCallback callback);
    void SetWasmModuleCallback(ExtensionCallback callback);
    void SetWasmInstanceCallback(ExtensionCallback callback);
    void SetAllowWasmCodeGenerationCallback(
        AllowWasmCodeGenerationCallback callback);
    enum GarbageCollectionType { kFullGarbageCollection,
                                 kMinorGarbageCollection };
    void RequestGarbageCollectionForTesting(GarbageCollectionType type);
    void RequestGarbageCollectionForTesting(GarbageCollectionType type, StackState stackState);
    void LowMemoryNotification();
    class SuppressMicrotaskExecutionScope {
    public:
        explicit SuppressMicrotaskExecutionScope(Isolate* isolate, MicrotaskQueue* queue = nullptr);
        ~SuppressMicrotaskExecutionScope();
        SuppressMicrotaskExecutionScope(const SuppressMicrotaskExecutionScope&) = delete;
        SuppressMicrotaskExecutionScope& operator=(const SuppressMicrotaskExecutionScope&) = delete;

    private:
        MicrotaskQueue* m_queue;
    };

    void RequestInterrupt(InterruptCallback callback, void* data);
    void TerminateExecution();
    void CancelTerminateExecution();
    bool IsExecutionTerminating();
    void SetFailedAccessCheckCallbackFunction(FailedAccessCheckCallback callback);
    void SetPromiseHook(PromiseHook hook);
    void SetPromiseRejectCallback(PromiseRejectCallback callback);
    void EnqueueMicrotask(Local<Function> microtask);
    void EnqueueMicrotask(MicrotaskCallback callback, void* data = nullptr);
    void AddMicrotasksCompletedCallback(MicrotasksCompletedCallback callback);
    void AddMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data = nullptr);
    void RemoveMicrotasksCompletedCallback(MicrotasksCompletedCallback callback);
    void RemoveMicrotasksCompletedCallback(MicrotasksCompletedCallbackWithData callback, void* data = nullptr);
    void AddBeforeCallEnteredCallback(BeforeCallEnteredCallback callback);
    void RemoveBeforeCallEnteredCallback(BeforeCallEnteredCallback callback);
    void AddCallCompletedCallback(CallCompletedCallback callback);
    void RemoveCallCompletedCallback(CallCompletedCallback callback);
    void PerformMicrotaskCheckpoint();
    void SetHostCreateShadowRealmContextCallback(HostCreateShadowRealmContextCallback callback);
    void SetIsJSApiWrapperNativeErrorCallback(IsJSApiWrapperNativeErrorCallback callback);
    void SetSharedArrayBufferConstructorEnabledCallback(SharedArrayBufferConstructorEnabledCallback callback);
    void SetJavaScriptCompileHintsMagicEnabledCallback(JavaScriptCompileHintsMagicEnabledCallback callback);
    void InstallConditionalFeatures(Local<Context> context);
    void SetHostInitializeImportMetaObjectCallback(HostInitializeImportMetaObjectCallback callback);
    void SetHostImportModuleDynamicallyCallback(HostImportModuleDynamicallyCallback callback);
    void SetHostImportModuleDynamicallyCallback(LegacyHostImportModuleDynamicallyCallback callback);
    void SetHostImportModuleDynamicallyCallback(std::nullptr_t)
    {
        SetHostImportModuleDynamicallyCallback(static_cast<HostImportModuleDynamicallyCallback>(nullptr));
    }
    void SetMicrotasksPolicy(MicrotasksPolicy policy);
    MicrotasksPolicy GetMicrotasksPolicy() const;
    Local<Value> ThrowException(Local<Value> exception);
    Local<Value> ThrowError(Local<String> message);
    template <size_t N>
    Local<Value> ThrowError(const char (&message)[N])
    {
        return ThrowError(String::NewFromUtf8Literal(this, message));
    }
    void SetPrepareStackTraceCallback(PrepareStackTraceCallback callback);
    void SetExceptionPropagationCallback(ExceptionPropagationCallback callback);
    void SetCaptureStackTraceForUncaughtExceptions(bool capture, int frameLimit = 10,
                                                   StackTrace::StackTraceOptions options = StackTrace::kOverview);
    void SetEmbedderHeapTracer(EmbedderHeapTracer* tracer);
    void SetEmbedderRootsHandler(EmbedderRootsHandler* handler);
    EmbedderHeapTracer* GetEmbedderHeapTracer() const;

    using ReleaseCppHeapCallback = void (*)(std::unique_ptr<CppHeap>);
    void SetReleaseCppHeapCallbackForTesting(ReleaseCppHeapCallback callback);
    void AttachCppHeap(CppHeap* heap);
    void DetachCppHeap();
    CppHeap* GetCppHeap() const;
    bool InContext() const;
    bool AddMessageListener(MessageCallback callback, Local<Value> data = {});
    bool AddMessageListenerWithErrorLevel(MessageCallback callback, int levels, Local<Value> data = {});
    void RemoveMessageListeners(MessageCallback callback);
    void VisitExternalResources(ExternalResourceVisitor* visitor);
    void VisitHandlesWithClassIds(PersistentHandleVisitor* visitor);
    void VisitWeakHandles(PersistentHandleVisitor* visitor);

    template <typename T, typename... Args>
    Local<T> makeLocal(Args&&... args)
    {
        constexpr size_t kind = LocalValues::index<T>();
        if constexpr (kind < LocalValues::count) {
            static_assert(sizeof(T) == sizeof(Value));
            if (auto slot = reuseLocalValue(kind, args...); !slot.IsEmpty())
                return Local<T>(static_cast<T*>(slot.get()));
        }
        T* value = new T(std::forward<Args>(args)...);
        if constexpr (kind < LocalValues::count)
            trackLocalValue(kind, value);
        else
            track(value);
        return Local<T>(value);
    }

    template <typename T>
    Local<T> adoptLocal(T* value)
    {
        track(value);
        return Local<T>(value);
    }

    Local<Value> wrapValue(Escargot::ValueRef* value);
    static Escargot::PromiseObjectRef* importDynamically(Escargot::ExecutionStateRef* state, Escargot::ScriptRef* script,
                                                         Escargot::StringRef* name, Escargot::PlatformRef::ModuleType type);
    static void initializeImportMeta(Escargot::ExecutionStateRef* state, Escargot::ScriptRef* script, Escargot::ObjectRef* meta);
    void setException(Escargot::ValueRef* value);
    void recordHandledException(Escargot::ValueRef* value);
    void reportParseError(Local<Context> context, Escargot::ScriptSourceRef* source,
                          Optional<const ScriptOrigin*> origin,
                          const Escargot::ScriptParserRef::InitializeScriptResult& parsed);
    void setException(Escargot::Evaluator::EvaluatorResult& result);
    Optional<Escargot::ValueRef*> peekException() const;
    Optional<Escargot::ValueRef*> takeException();
    Local<Message> exceptionMessage();
    void enqueueWeakSecondPass(std::function<void()> callback);
    void drainWeakSecondPasses();
    void registerTracedGlobal(TracedGlobalBase* handle);
    void unregisterTracedGlobal(TracedGlobalBase* handle);
    void registerWrapper(Escargot::ObjectRef* object);
    void registerContext(Escargot::ContextRef* context);
    friend class WasmStreaming;
    void resolveWasmPromise(Local<Context> context, Local<Promise::Resolver> resolver, Local<Value> result, WasmAsyncSuccess success);
    friend class WasmModuleObject;
    static bool checkWasmCodeGeneration(Escargot::ExecutionStateRef* state, bool raise);
    static Escargot::OptionalRef<Escargot::ValueRef> interceptWasmConstructor(
        Escargot::ExecutionStateRef* state, bool module, Escargot::ValueRef* receiver,
        size_t argc, Escargot::OptionalRef<Escargot::ObjectRef> newTarget);
    static Escargot::ValueRef* checkGeneratedSource(Escargot::ExecutionStateRef* state, Escargot::ValueRef* input, bool function, bool codeLike);

private:
    friend class TracedGlobalBase;
    friend class CppHeap;
    bool tracesCppHandle(const TracedGlobalBase* handle) const;
    void updateCppHandles(const void* address, size_t size, size_t registrations);
    void refreshTracedHandles();
    Isolate();
    void initializeVM(Optional<Escargot::VMInstanceRef*> vm);
    ~Isolate();
    void track(Data* value);
    void registerFinalizer(Escargot::ValueRef* target, void* data, void (*invoke)(void*, bool));
    void unregisterFinalizer(void* data);
    void registerWeakHandle(void* data, void (*cancel)(void*));
    void unregisterWeakHandle(void* data);
    void drainFinalizers();
    friend class metrics::Recorder;
    friend struct metrics::LongTaskStats;
    template <typename T>
    friend class PersistentBase;
    friend class Object;
    friend class Symbol;
    friend class String;
    friend class MicrotaskQueue;
    void updatePromiseHooks();
    void registerExternalString(Escargot::StringRef* string, String::ExternalStringResourceBase* resource);
    friend class ScriptCompiler;
    void noteExternalSource(Local<String> source);
    Optional<String::ExternalStringResourceBase*> externalResource(Escargot::StringRef* string);
    static void finalizeExternalString(void* target, void* data);
    friend class Template;
    friend class ObjectTemplate;
    friend class FunctionTemplate;
    friend class Private;
    Escargot::SymbolRef* apiSymbol(Local<String> name, bool isPrivate);
    Escargot::OptionalRef<Escargot::MapObjectRef> privateProperties(Escargot::ExecutionStateRef* state,
                                                                    Escargot::ValueRef* receiver, bool create);
    void setClassId(Value* handle, uint16_t id);
    uint32_t registerGlobal(Data* handle);
    void releaseGlobal(uint32_t slot, bool tagged);
    void annotateGlobal(Data* handle, const char* label);
    void recordPhantomReset();
    void handleMemoryPressure();
    void updateMemoryPolicy();
    void visitHandles(PersistentHandleVisitor* visitor, bool weakOnly);
    // Only cache wrappers whose entire per-handle state is the Value root.
    template <typename... Types>
    struct LocalValueTypes {
        static constexpr size_t count = sizeof...(Types);
        template <typename T>
        static constexpr size_t index()
        {
            constexpr bool matches[] = { std::is_same_v<T, Types>... };
            for (size_t i = 0; i < count; ++i) {
                if (matches[i])
                    return i;
            }
            return count;
        }
    };
    using LocalValues = LocalValueTypes<Int32, Uint32, Number, Boolean, Primitive, Object, String, Array, Function, BigInt>;
    Local<Value> reuseLocalValue(size_t kind, Escargot::ValueRef* value);
    void trackLocalValue(size_t kind, Value* value);
    size_t openHandleScope();
    size_t handleCount() const;
    std::shared_ptr<ArrayBuffer::Allocator> arrayBufferAllocator() const;
    void closeHandles(size_t count);
    void enterContext(Context* context, bool retain);
    void dispatchExceptionMessage();
    void captureException();
    Data* escapeHandle(Data* value, size_t& boundary);
    friend class HandleScope;
    friend class ArrayBuffer;
    friend class SharedArrayBuffer;
    friend class EscapableHandleScope;
    friend class Context;
    friend class Script;
    friend class EmbedderHeapTracer;
    friend class HeapProfiler;
    friend struct detail::CpuProfiles;
    friend class CpuProfiler;
    friend class CodeEventHandler;
    friend struct detail::CodeListeners;
    Escargot::OptionalRef<Escargot::ContextRef> codeReplayContext();
    std::shared_ptr<detail::CodeListeners>& codeListeners();
    void dispatchCodeEvents();
    std::shared_ptr<detail::CpuProfiles>& cpuProfiles();
    using HeapRootVisitor = std::function<void(Data*, Optional<std::string_view>)>;
    void visitHeapRoots(const HeapRootVisitor& visitor);
    void scheduleMeasurements();
    void completeMeasurements();
    friend struct detail::Failure;
    void collectGarbage(bool lowMemory, StackState stackState, bool minor = false);
    void checkEmbedderRoots();
    void resetEmbedderRoots();
    void collectObjectStatistics();
    detail::RuntimeStats& runtimeStats();
    void configureHeapBudget(const ResourceConstraints& constraints);
    friend class Locker;
    friend class Unlocker;
    friend class ApiCallScope;
    friend class MicrotasksScope;
    friend class TryCatch;
    friend class Exception;
    friend class ExecutionContextScope;
    struct Impl;
    // Embedders may read and write these between Allocate and Initialize.
    std::array<Optional<void*>, 4> m_dataSlots;
    std::unique_ptr<Impl> m_impl;
};

template <typename T>
void ReturnValue<T>::Set(bool value) const { *m_slot = Escargot::ValueRef::create(value); }
template <typename T>
void ReturnValue<T>::Set(int32_t value) const { *m_slot = Escargot::ValueRef::create(value); }
template <typename T>
void ReturnValue<T>::Set(uint32_t value) const { *m_slot = Escargot::ValueRef::create(value); }
template <typename T>
void ReturnValue<T>::Set(double value) const { *m_slot = Escargot::ValueRef::create(value); }
template <typename T>
Local<Value> ReturnValue<T>::Get() const
{
    return m_isolate->wrapValue(m_slot->value_or(Escargot::ValueRef::createUndefined()));
}

class HandleScope {
public:
    explicit HandleScope(Isolate* isolate);
    ~HandleScope();
    HandleScope(const HandleScope&) = delete;
    HandleScope& operator=(const HandleScope&) = delete;
    Isolate* GetIsolate() const { return m_isolate; }
    static int NumberOfHandles(Isolate* isolate)
    {
        return static_cast<int>(isolate->handleCount());
    }

private:
    Isolate* m_isolate;
    size_t m_start;
};

class SealHandleScope {
public:
    explicit SealHandleScope(Isolate* isolate)
        : m_isolate(isolate)
        , m_start(HandleScope::NumberOfHandles(isolate))
    {
    }
    ~SealHandleScope()
    {
        // A nested scope may allocate, but it must release all of its handles.
        if (HandleScope::NumberOfHandles(m_isolate) != m_start)
            detail::Failure::check(__FILE__, __LINE__, "Handle created inside a sealed handle scope");
    }
    SealHandleScope(const SealHandleScope&) = delete;
    SealHandleScope& operator=(const SealHandleScope&) = delete;

private:
    Isolate* m_isolate;
    int m_start;
};

class EscapableHandleScope {
public:
    explicit EscapableHandleScope(Isolate* isolate);
    ~EscapableHandleScope();
    EscapableHandleScope(const EscapableHandleScope&) = delete;
    EscapableHandleScope& operator=(const EscapableHandleScope&) = delete;
    static int NumberOfHandles(Isolate* isolate) { return HandleScope::NumberOfHandles(isolate); }
    Isolate* GetIsolate() const { return m_isolate; }

    template <typename T>
    MaybeLocal<T> EscapeMaybe(MaybeLocal<T> value)
    {
        Local<T> local;
        return value.ToLocal(&local) ? Escape(local) : Local<T>();
    }


    template <typename T>
    Local<T> Escape(Local<T> value)
    {
        if (m_escaped || value.IsEmpty()) {
            return {};
        }
        m_escaped = true;
        return Local<T>(static_cast<T*>(m_isolate->escapeHandle(value.get(), m_start)));
    }

private:
    Isolate* m_isolate;
    size_t m_start;
    bool m_escaped = false;
};

class Extension {
public:
    Extension(const char* name, const char* source = nullptr, int dependencyCount = 0, const char** dependencies = nullptr, int sourceLength = -1);
    virtual ~Extension();
    Extension(const Extension&) = delete;
    Extension& operator=(const Extension&) = delete;
    virtual Local<FunctionTemplate> GetNativeFunctionTemplate(Isolate*, Local<String>) { return {}; }
    const char* name() const { return m_name.c_str(); }
    size_t source_length() const { return m_source->length(); }
    const String::ExternalOneByteStringResource* source() const { return m_source.get(); }
    int dependency_count() const { return m_dependencyCount; }
    const char** dependencies() const { return m_dependencies.value_or(nullptr); }
    void set_auto_enable(bool value) { m_autoEnable = value; }
    bool auto_enable() const { return m_autoEnable; }

private:
    std::string m_name;
    std::unique_ptr<String::ExternalOneByteStringResource> m_source;
    int m_dependencyCount;
    Optional<const char**> m_dependencies;
    bool m_autoEnable = false;
};

void RegisterExtension(std::unique_ptr<Extension> extension);

class ExtensionConfiguration {
public:
    ExtensionConfiguration() = default;
    ExtensionConfiguration(int count, const char* names[])
    {
        if (names && count > 0) {
            m_names = names;
            m_count = count;
        }
    }
    const char** begin() const { return m_names.value_or(nullptr); }
    const char** end() const { return m_names ? m_names.value() + m_count : nullptr; }

private:
    Optional<const char**> m_names;
    int m_count = 0;
};

class Context : public Data {
public:
    class DeepFreezeDelegate {
    public:
        virtual bool FreezeEmbedderObjectAndGetChildren(Local<Object> object, LocalVector<Object>& children) = 0;
    };
    Maybe<void> DeepFreeze(DeepFreezeDelegate* delegate = nullptr);
    static Context* Cast(v8::Data* value) { return static_cast<Context*>(value); }
    bool IsContext() const override { return true; }
    explicit Context(Isolate* isolate, Escargot::ContextRef* context);
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([isolate = m_isolate, ref = escargotContext()] { return new Context(isolate, ref); });
    }
    Data* clone() const override;
    const void* identity() const override { return escargotContext(); }
    static Local<Context> New(Isolate* isolate, ExtensionConfiguration* extensions = nullptr,
                              MaybeLocal<ObjectTemplate> globalTemplate = {}, MaybeLocal<Value> globalObject = {},
                              DeserializeInternalFieldsCallback deserialize = {}, MicrotaskQueue* queue = nullptr);
    MicrotaskQueue* GetMicrotaskQueue();
    void SetMicrotaskQueue(MicrotaskQueue* queue);
    Escargot::ContextRef* escargotContext() const { return m_context.get(); }
    Isolate* GetIsolate() const { return m_isolate; }
    void Enter();
    void Exit();
    Local<Object> Global();
    void SetSecurityToken(Local<Value> token);
    Local<Value> GetSecurityToken();
    void UseDefaultSecurityToken();
    static MaybeLocal<Object> NewRemoteContext(Isolate* isolate, Local<ObjectTemplate> shape, MaybeLocal<Value> globalObject = {});
    void DetachGlobal();
    using AbortScriptExecutionCallback = void (*)(Isolate*, Local<Context>);
    void SetAbortScriptExecution(AbortScriptExecutionCallback callback);
    class BackupIncumbentScope final {
    public:
        explicit BackupIncumbentScope(Local<Context> context);
        ~BackupIncumbentScope();
        BackupIncumbentScope(const BackupIncumbentScope&) = delete;
        BackupIncumbentScope& operator=(const BackupIncumbentScope&) = delete;
        uintptr_t JSStackComparableAddress() const { return m_stackAddress; }

    private:
        friend class Isolate;
        Local<Context> m_context;
        Optional<BackupIncumbentScope*> m_previous;
        size_t m_callbackDepth;
        uintptr_t m_stackAddress;
    };
    bool HasTemplateLiteralObject(Local<Value> object);
    void SetPromiseHooks(Local<Function> init, Local<Function> before, Local<Function> after, Local<Function> resolve);
    enum EmbedderDataFields { kDebugIdIndex = 0 };
    uint32_t GetNumberOfEmbedderDataFields() const;
    Local<Value> GetEmbedderData(int index);
    void SetEmbedderData(int index, Local<Value> value);
    void* GetAlignedPointerFromEmbedderData(int index);
    void* GetAlignedPointerFromEmbedderData(Isolate* isolate, int index);
    void SetAlignedPointerInEmbedderData(int index, void* value);
    Local<Object> GetExtrasBindingObject();
    Local<Value> GetContinuationPreservedEmbedderData() const { return m_isolate->GetContinuationPreservedEmbedderData(); }
    void SetContinuationPreservedEmbedderData(Local<Value> data) { m_isolate->SetContinuationPreservedEmbedderData(data); }
    void AllowCodeGenerationFromStrings(bool allow);
    bool IsCodeGenerationFromStringsAllowed() const;
    void SetErrorMessageForCodeGenerationFromStrings(Local<String> message);
    void SetErrorMessageForWasmCodeGeneration(Local<String> message);

    class Scope {
    public:
        explicit Scope(Local<Context> context);
        ~Scope();

    private:
        Context* m_context;
        Optional<Context*> m_previous;
        Optional<Context*> m_previousEntered;
    };

private:
    Isolate* m_isolate;
    mutable Escargot::PersistentRefHolder<Escargot::ContextRef> m_context;
};

class FixedArray : public Data {
public:
    static FixedArray* Cast(v8::Data* value) { return static_cast<FixedArray*>(value); }
    explicit FixedArray(Escargot::ValueVectorRef* values)
        : m_values(values)
    {
    }
    bool IsFixedArray() const override { return true; }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = values()] { return new FixedArray(ref); });
    }
    Data* clone() const override { return new FixedArray(m_values.get()); }
    const void* identity() const override { return m_values.get(); }
    virtual int Length() const { return static_cast<int>(m_values.get()->size()); }
    Local<Data> Get(Local<Context> context, int index) const;
    Escargot::ValueVectorRef* values() const { return m_values.get(); }

private:
    virtual Local<Data> elementAt(int index) const;
    mutable Escargot::PersistentRefHolder<Escargot::ValueVectorRef> m_values;
};

class PrimitiveArray : public FixedArray {
public:
    using FixedArray::FixedArray;
    static PrimitiveArray* Cast(v8::Data* value) { return static_cast<PrimitiveArray*>(value); }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = values()] { return new PrimitiveArray(ref); });
    }
    Data* clone() const override { return new PrimitiveArray(values()); }
    static Local<PrimitiveArray> New(Isolate* isolate, int length);
    void Set(Isolate* isolate, int index, Local<Primitive> item);
    Local<Primitive> Get(Isolate* isolate, int index);
};

class ScriptOriginOptions {
public:
    ScriptOriginOptions(bool shared = false, bool opaque = false, bool wasm = false, bool module = false)
        : m_flags((shared ? 1 : 0) | (opaque ? 2 : 0) | (wasm ? 4 : 0) | (module ? 8 : 0))
    {
    }
    explicit ScriptOriginOptions(int flags)
        : m_flags(flags & 15)
    {
    }
    bool IsSharedCrossOrigin() const { return m_flags & 1; }
    bool IsOpaque() const { return m_flags & 2; }
    bool IsWasm() const { return m_flags & 4; }
    bool IsModule() const { return m_flags & 8; }
    int Flags() const { return m_flags; }

private:
    int m_flags;
};

class ScriptOrigin {
public:
    ScriptOrigin(Local<Value> resourceName = {}, Local<Integer> lineOffset = {},
                 Local<Integer> columnOffset = {}, Local<Boolean> shared = {},
                 Local<Integer> scriptId = {}, Local<Value> sourceMap = {},
                 Local<Boolean> opaque = {}, Local<Boolean> wasm = {},
                 Local<Boolean> module = {}, Local<PrimitiveArray> hostOptions = {});
    ScriptOrigin(Local<Value> resourceName, int lineOffset, int columnOffset = 0,
                 bool shared = false, int scriptId = -1, Local<Value> sourceMap = {},
                 bool opaque = false, bool wasm = false, bool module = false, Local<Data> hostOptions = {});
    ScriptOrigin(Isolate*, Local<Value> resourceName, int lineOffset = 0, int columnOffset = 0,
                 bool shared = false, int scriptId = -1, Local<Value> sourceMap = {},
                 bool opaque = false, bool wasm = false, bool module = false, Local<Data> hostOptions = {})
        : ScriptOrigin(resourceName, lineOffset, columnOffset, shared, scriptId, sourceMap, opaque, wasm, module, hostOptions)
    {
    }
    const std::string& resourceName() const { return m_resourceName; }
    Local<Value> ResourceName() const { return m_resource; }
    int LineOffset() const { return m_line; }
    int ColumnOffset() const { return m_column; }
    int ScriptId() const { return m_id; }
    Local<Value> SourceMapUrl() const { return m_sourceMap; }
    ScriptOriginOptions Options() const { return m_options; }
    Local<Data> GetHostDefinedOptions() const { return m_hostOptions; }
    Local<PrimitiveArray> HostDefinedOptions() const { return m_hostOptions.As<PrimitiveArray>(); }
    Local<Integer> ResourceLineOffset() const;
    Local<Integer> ScriptID() const;
    Local<Integer> ResourceColumnOffset() const;

private:
    friend class ScriptCompiler;
    std::string m_resourceName;
    Local<Value> m_resource, m_sourceMap;
    int m_line, m_column, m_id;
    ScriptOriginOptions m_options;
    Local<Data> m_hostOptions;
};

class CompileHintsCollector : public Data {
public:
    explicit CompileHintsCollector(Escargot::OptionalRef<Escargot::ScriptRef> script)
        : m_script(script.get())
    {
    }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([script = Escargot::OptionalRef<Escargot::ScriptRef>(m_script.get())] { return new CompileHintsCollector(script); });
    }
    Data* clone() const override
    {
        return new CompileHintsCollector(m_script.get());
    }
    const void* identity() const override { return m_script.get(); }
    std::vector<int> GetCompileHints(Isolate* isolate) const;

private:
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
};

class Script : public Data {
public:
    explicit Script(Escargot::ScriptRef* script);
    bool IsValue() const override { return true; }
    Optional<Value*> valueView() override;
    Script(Escargot::OptionalRef<Escargot::ScriptRef> script, Escargot::OptionalRef<Escargot::ValueRef> function,
           Escargot::OptionalRef<Escargot::ByteCodeBlock> code = {})
        : m_script(script.get())
        , m_function(function.get())
        , m_code(code.get())
    {
    }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([script = Escargot::OptionalRef<Escargot::ScriptRef>(m_script.get()),
                                            function = Escargot::OptionalRef<Escargot::ValueRef>(m_function.get()),
                                            code = Escargot::OptionalRef<Escargot::ByteCodeBlock>(m_code.get())] {
            return new Script(script, function, code);
        });
    }
    Data* clone() const override;
    const void* identity() const override;
    static MaybeLocal<Script> Compile(Local<Context> context, Local<String> source,
                                      const ScriptOrigin* origin = nullptr);
    // Escargot extension for embedders that already own UTF-8 source bytes.
    // Copies the input and keeps the source in its original byte encoding.
    static MaybeLocal<Script> CompileUtf8(Local<Context> context, const char* source,
                                          size_t length, const ScriptOrigin* origin = nullptr);
    // A synchronous embedder may prepare the source once and retain it with
    // a PersistentRefHolder until compilation in the same isolate.
    static Escargot::ScriptSourceRef* PrepareUtf8(Isolate* isolate, std::string&& source);
    static Escargot::ScriptSourceRef* PrepareUtf8(Isolate* isolate, const char* source, size_t length);
    static MaybeLocal<Script> CompileSource(Local<Context> context, Escargot::ScriptSourceRef* source,
                                            const ScriptOrigin* origin = nullptr);
    MaybeLocal<Value> Run(Local<Context> context);
    MaybeLocal<Value> Run(Local<Context> context, Local<Data> hostDefinedOptions);
    std::vector<int> GetProducedCompileHints() const;
    Local<CompileHintsCollector> GetCompileHintsCollector() const;
    Local<UnboundScript> GetUnboundScript();
    Local<Value> GetResourceName() const;

private:
    friend class ScriptCompiler;
    friend class UnboundScript;
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
    mutable Escargot::PersistentRefHolder<Escargot::ValueRef> m_function;
    // Keep the compiled program with its bound handles, independently of
    // the source retained by functions that outlive those handles.
    mutable Escargot::PersistentRefHolder<Escargot::ByteCodeBlock> m_code;
};

class UnboundScript : public Data {
public:
    explicit UnboundScript(Escargot::ScriptRef* script);
    UnboundScript(Escargot::OptionalRef<Escargot::ScriptRef> script, Escargot::ValueRef* function)
        : m_script(script.get())
        , m_function(function)
    {
    }
    Local<Script> BindToCurrentContext();
    int GetId() const;
    int GetLineNumber(int position = 0) const;
    int GetColumnNumber(int position = 0) const;
    Local<Value> GetScriptName() const;
    Local<Value> GetSourceURL() const;
    Local<Value> GetSourceMappingURL() const;
    static constexpr int kNoScriptId = 0;
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([script = Escargot::OptionalRef<Escargot::ScriptRef>(m_script.get()), function = internal::Optional<Escargot::ValueRef*>(m_function.get())] { return new UnboundScript(script, function.unwrap()); });
    }
    Data* clone() const override;
    const void* identity() const override { return m_function.get() ? static_cast<const void*>(m_function.get()) : m_script.get(); }
    Escargot::StringRef* sourceCode() const;

private:
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
    mutable Escargot::PersistentRefHolder<Escargot::ValueRef> m_function;
};

class UnboundModuleScript : public Data {
public:
    explicit UnboundModuleScript(Escargot::ScriptRef* script)
        : m_script(script)
    {
    }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = m_script.get()] { return new UnboundModuleScript(ref); });
    }
    Data* clone() const override { return new UnboundModuleScript(m_script.get()); }
    const void* identity() const override { return m_script.get(); }
    Local<Value> GetSourceURL() const;
    Local<Value> GetSourceMappingURL() const;
    Escargot::StringRef* sourceCode() const { return m_script.get()->sourceCode(); }

private:
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
};

enum class ModuleImportPhase { kSource,
                               kEvaluation };

class ModuleRequest : public Data {
public:
    static ModuleRequest* Cast(Data* value) { return static_cast<ModuleRequest*>(value); }
    ModuleRequest(Escargot::ScriptRef* script, size_t index)
        : m_script(script)
        , m_index(index)
    {
    }
    bool IsModuleRequest() const override { return true; }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([script = m_script.get(), index = m_index] { return new ModuleRequest(script, index); });
    }
    Data* clone() const override { return new ModuleRequest(m_script.get(), m_index); }
    const void* identity() const override;
    Local<String> GetSpecifier() const;
    ModuleImportPhase GetPhase() const { return ModuleImportPhase::kEvaluation; }
    int GetSourceOffset() const;
    Local<FixedArray> GetImportAttributes() const;
    Local<FixedArray> GetImportAssertions() const { return GetImportAttributes(); }

private:
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
    size_t m_index;
};

class Module : public Data {
public:
    enum Status { kUninstantiated,
                  kInstantiating,
                  kInstantiated,
                  kEvaluating,
                  kEvaluated,
                  kErrored };
    using ResolveCallback = MaybeLocal<Module> (*)(Local<Context>, Local<String>, Local<Module>);
    using ResolveModuleCallback = MaybeLocal<Module> (*)(Local<Context>, Local<String>, Local<FixedArray>, Local<Module>);
    using ResolveSourceCallback = MaybeLocal<Object> (*)(Local<Context>, Local<String>, Local<FixedArray>, Local<Module>);
    explicit Module(Escargot::ScriptRef* script)
        : m_script(script)
    {
    }

    static Module* Cast(Data* value) { return static_cast<Module*>(value); }
    bool IsModule() const override { return true; }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = m_script.get()] { return new Module(ref); });
    }
    Data* clone() const override { return new Module(m_script.get()); }
    const void* identity() const override { return m_script.get(); }
    Status GetStatus() const;
    Local<Value> GetException() const;
    Local<FixedArray> GetModuleRequests() const;
    int GetModuleRequestsLength() const;
    Local<String> GetModuleRequest(int index) const;
    Location GetModuleRequestLocation(int index) const;
    Location SourceOffsetToLocation(int offset) const;
    int GetIdentityHash() const;
    int ScriptId() const;
    using SyntheticModuleEvaluationSteps = MaybeLocal<Value> (*)(Local<Context>, Local<Module>);
    static Local<Module> CreateSyntheticModule(Isolate* isolate, Local<String> name,
                                               const MemorySpan<const Local<String>>& exports, SyntheticModuleEvaluationSteps evaluate);
    static Local<Module> CreateSyntheticModule(Isolate* isolate, Local<String> name,
                                               const std::vector<Local<String>>& exports, SyntheticModuleEvaluationSteps evaluate)
    {
        return CreateSyntheticModule(isolate, name, MemorySpan<const Local<String>>(exports.data(), exports.size()), evaluate);
    }
    Maybe<bool> SetSyntheticModuleExport(Isolate* isolate, Local<String> name, Local<Value> value);
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    void SetSyntheticModuleExport(Local<String> name, Local<Value> value)
    {
        SetSyntheticModuleExport(owner(), name, value).Check();
    }
#else
    Maybe<bool> SetSyntheticModuleExport(Local<String> name, Local<Value> value)
    {
        return SetSyntheticModuleExport(owner(), name, value);
    }
#endif
    bool HasTopLevelAwait() const;
    bool IsGraphAsync() const;
    std::pair<LocalVector<Module>, LocalVector<Message>> GetStalledTopLevelAwaitMessages(Isolate* isolate);
    bool IsSourceTextModule() const;
    bool IsSyntheticModule() const;
    Maybe<bool> InstantiateModule(Local<Context> context, ResolveCallback callback);
    Maybe<bool> InstantiateModule(Local<Context> context, ResolveModuleCallback callback, ResolveSourceCallback source = nullptr);
    MaybeLocal<Value> Evaluate(Local<Context> context);
    Local<Value> GetModuleNamespace();
    Local<UnboundModuleScript> GetUnboundModuleScript();

private:
    template <typename Resolve>
    Maybe<bool> instantiate(Local<Context> context, Resolve resolve);
    friend class ScriptCompiler;
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
};

class ScriptOrModule : public Data {
public:
    explicit ScriptOrModule(Escargot::ScriptRef* script)
        : m_script(script)
    {
    }
    Local<Value> GetResourceName() const;
    Local<Data> HostDefinedOptions() const;
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    Local<PrimitiveArray> GetHostDefinedOptions() const { return HostDefinedOptions().As<PrimitiveArray>(); }
#else
    Local<Data> GetHostDefinedOptions() const { return HostDefinedOptions(); }
#endif
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([ref = m_script.get()] { return new ScriptOrModule(ref); });
    }
    Data* clone() const override { return new ScriptOrModule(m_script.get()); }
    const void* identity() const override { return m_script.get(); }

private:
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
};

enum class ScriptType { kClassic,
                        kModule };
using CompileHintCallback = bool (*)(int, void*);

namespace internal {
struct ScriptStreamingData;
}

class ScriptCompiler {
public:
    enum CompileOptions {
        kNoCompileOptions = 0,
        kConsumeCodeCache = 1,
        kEagerCompile = 2,
        kProduceCompileHints = 4,
        kConsumeCompileHints = 8,
        kFollowCompileHintsMagicComment = 16,
        kFollowCompileHintsPerFunctionMagicComment = 32
    };
    static bool CompileOptionsIsValid(CompileOptions options)
    {
        if (options & (kConsumeCodeCache | kEagerCompile))
            return options == kConsumeCodeCache || options == kEagerCompile;
        return !(options & kProduceCompileHints) || !(options & kConsumeCompileHints);
    }

    enum NoCacheReason {
        kNoCacheNoReason,
        kNoCacheBecauseCachingDisabled,
        kNoCacheBecauseNoResource,
        kNoCacheBecauseInlineScript,
        kNoCacheBecauseModule,
        kNoCacheBecauseStreamingSource,
        kNoCacheBecauseInspector,
        kNoCacheBecauseScriptTooSmall,
        kNoCacheBecauseCacheTooCold,
        kNoCacheBecauseV8Extension,
        kNoCacheBecauseExtensionModule,
        kNoCacheBecausePacScript,
        kNoCacheBecauseInDocumentWrite,
        kNoCacheBecauseResourceWithNoCacheHandler,
        kNoCacheBecauseDeferredProduceCodeCache,
        kNoCacheBecauseStaticCodeCache
    };

    class CachedData {
    public:
        enum BufferPolicy { BufferNotOwned,
                            BufferOwned };
        enum CompatibilityCheckResult {
            kSuccess = 0,
            kMagicNumberMismatch = 1,
            kVersionMismatch = 2,
            kSourceMismatch = 3,
            kFlagsMismatch = 5,
            kChecksumMismatch = 6,
            kInvalidHeader = 7,
            kLengthMismatch = 8,
            kReadOnlySnapshotChecksumMismatch = 9,
            kLast = kReadOnlySnapshotChecksumMismatch
        };
        CompatibilityCheckResult CompatibilityCheck(Isolate* isolate);
        CachedData()
            : CachedData(nullptr, 0)
        {
        }
        CachedData(const uint8_t* data, int length, BufferPolicy policy = BufferNotOwned);
        ~CachedData();
        CachedData(const CachedData&) = delete;
        CachedData& operator=(const CachedData&) = delete;

        detail::PointerField<const uint8_t> data;
        int length;
        bool rejected = false;
        BufferPolicy buffer_policy;
    };

    enum class InMemoryCacheResult { kNotAttempted,
                                     kHit,
                                     kMiss,
                                     kPartial };
    struct CompilationDetails {
        InMemoryCacheResult in_memory_cache_result = InMemoryCacheResult::kNotAttempted;
        static constexpr int64_t kTimeNotMeasured = -1;
        int64_t foreground_time_in_microseconds = kTimeNotMeasured;
        int64_t background_time_in_microseconds = kTimeNotMeasured;
    };

    class ExternalSourceStream {
    public:
        virtual ~ExternalSourceStream() = default;
        virtual size_t GetMoreData(const uint8_t** src) = 0;
        virtual bool SetBookmark() { return false; }
        virtual void ResetToBookmark() {}
    };

    class StreamedSource {
    public:
        enum Encoding { ONE_BYTE,
                        TWO_BYTE,
                        UTF8,
                        WINDOWS_1252 };
        StreamedSource(std::unique_ptr<ExternalSourceStream> input, Encoding encoding);
        StreamedSource(ExternalSourceStream* input, Encoding encoding)
            : StreamedSource(std::unique_ptr<ExternalSourceStream>(input), encoding)
        {
        }
        ~StreamedSource();
        StreamedSource(const StreamedSource&) = delete;
        StreamedSource& operator=(const StreamedSource&) = delete;
        internal::ScriptStreamingData* impl() const { return m_impl.get(); }
        CompilationDetails& compilation_details();

    private:
        std::unique_ptr<internal::ScriptStreamingData> m_impl;
    };

    class ScriptStreamingTask final {
    public:
        void Run();

    private:
        friend class ScriptCompiler;
        explicit ScriptStreamingTask(internal::ScriptStreamingData* data)
            : m_data(data)
        {
        }
        internal::ScriptStreamingData* m_data;
    };

    static ScriptStreamingTask* StartStreaming(Isolate* isolate, StreamedSource* source,
                                               ScriptType type = ScriptType::kClassic, CompileOptions options = kNoCompileOptions,
                                               CompileHintCallback hint = nullptr, void* hintData = nullptr);
    static ScriptStreamingTask* StartStreamingScript(Isolate* isolate, StreamedSource* source,
                                                     CompileOptions options = kNoCompileOptions)
    {
        return StartStreaming(isolate, source, ScriptType::kClassic, options);
    }
    static MaybeLocal<Script> Compile(Local<Context> context, StreamedSource* source,
                                      Local<String> fullSource, const ScriptOrigin& origin);
    static MaybeLocal<Module> CompileModule(Local<Context> context, StreamedSource* source,
                                            Local<String> fullSource, const ScriptOrigin& origin);

    class Source;
    class ConsumeCodeCacheTask final {
    public:
        void Run();
        void SourceTextAvailable(Isolate* isolate, Local<String> text, const ScriptOrigin& origin);
        // Escargot has no mergeable off-thread bytecode in its source cache.
        bool ShouldMergeWithExistingScript() const { return false; }
        void MergeWithExistingScript() {}

    private:
        friend class ScriptCompiler;
        friend class Source;
        ConsumeCodeCacheTask(Isolate* isolate, std::unique_ptr<CachedData> data);
        bool matches(Local<String> text, const ScriptOrigin& origin, const CachedData& data) const;

        Isolate* m_isolate;
        std::unique_ptr<CachedData> m_data;
        std::u16string m_decoded;
        int64_t m_elapsed = CompilationDetails::kTimeNotMeasured;
        Optional<int> m_sourceLength;
        std::string m_resourceName;
        bool m_valid = false;
    };

    static ConsumeCodeCacheTask* StartConsumingCodeCache(Isolate* isolate, std::unique_ptr<CachedData> data);
    static ConsumeCodeCacheTask* StartConsumingCodeCacheOnBackground(Isolate* isolate, std::unique_ptr<CachedData> data)
    {
        return StartConsumingCodeCache(isolate, std::move(data));
    }

    class Source {
    public:
        explicit Source(Local<String> source, CachedData* cachedData = nullptr, ConsumeCodeCacheTask* task = nullptr)
            : Source(source, ScriptOrigin(), cachedData, task)
        {
        }
        Source(Local<String> source, const ScriptOrigin& origin,
               CachedData* cachedData = nullptr, ConsumeCodeCacheTask* task = nullptr);
        Source(Local<String> source, const ScriptOrigin& origin, CompileHintCallback callback, void* data)
            : Source(source, origin)
        {
            if (callback)
                m_compileHint = callback;
            if (data)
                m_hintData = data;
        }
        const CachedData* GetCachedData() const { return m_cachedData.get(); }
        const CompilationDetails& GetCompilationDetails() const { return m_details; }
        const ScriptOriginOptions& GetResourceOptions() const { return m_origin.m_options; }
        Local<String> source_string() const { return m_source; }
        const ScriptOrigin& origin() const { return m_origin; }
        CachedData* cached_data() const { return m_cachedData.get(); }

    private:
        Local<String> m_source;
        ScriptOrigin m_origin;
        friend class ScriptCompiler;
        void checkCache(CompileOptions options);
        Optional<CompileHintCallback> m_compileHint;
        Optional<void*> m_hintData;
        std::unique_ptr<CachedData> m_cachedData;
        std::unique_ptr<ConsumeCodeCacheTask> m_task;
        CompilationDetails m_details;
    };

    static MaybeLocal<UnboundScript> CompileUnboundScript(Isolate* isolate, Source* source,
                                                          CompileOptions options = kNoCompileOptions, NoCacheReason reason = kNoCacheNoReason);
    static MaybeLocal<Module> CompileModule(Isolate* isolate, Source* source, CompileOptions options = kNoCompileOptions,
                                            NoCacheReason reason = kNoCacheNoReason);
    static CachedData* CreateCodeCache(Local<UnboundModuleScript> module);
    static uint32_t CachedDataVersionTag();
    static MaybeLocal<Function> CompileFunction(Local<Context> context, Source* source,
                                                size_t count = 0, Local<String> arguments[] = nullptr, size_t scopeCount = 0, Local<Object> scopes[] = nullptr,
                                                CompileOptions options = kNoCompileOptions, NoCacheReason reason = kNoCacheNoReason);
    static MaybeLocal<Function> CompileFunctionInContext(Local<Context> context, Source* source,
                                                         size_t count = 0, Local<String> arguments[] = nullptr, size_t scopeCount = 0, Local<Object> scopes[] = nullptr,
                                                         CompileOptions options = kNoCompileOptions, NoCacheReason reason = kNoCacheNoReason, Local<ScriptOrModule>* output = nullptr);
    static CachedData* CreateCodeCache(Local<UnboundScript> script);
    static CachedData* CreateCodeCacheForFunction(Local<Function> function);
    static MaybeLocal<Script> Compile(Local<Context> context, Source* source,
                                      CompileOptions options = kNoCompileOptions, NoCacheReason reason = kNoCacheNoReason);

private:
    static bool applyCompileOptions(Local<Context> context, Escargot::ScriptRef* script, CompileOptions options, CompileHintCallback callback, void* data);
    static MaybeLocal<Module> compileModuleSource(Local<Context> context, Escargot::ScriptSourceRef* text, const ScriptOrigin& origin);
};

using PrintCurrentStackTraceFilterCallback = bool (*)(Isolate*, Local<String>);

class Message : public Data {
public:
    struct ParseSource;
    struct Source {
        std::shared_ptr<Escargot::PersistentRefHolder<Escargot::ScriptRef>> script;
        std::shared_ptr<ParseSource> parse;
        size_t index = 0;
        size_t length = 1;
        Optional<Escargot::ScriptSourceRef*> text() const;
    };

    Message(Isolate* isolate, std::string text, std::string sourceName,
            Source source, int line, int column,
            StackTrace::Capture trace, bool uncaught = true);
    Data* clone() const override;
    const void* identity() const override { return this; }
    Isolate* GetIsolate() const { return m_isolate; }
    Local<String> Get() const;
    ScriptOrigin GetScriptOrigin() const;
    Local<Value> GetScriptResourceName() const;
    Maybe<int> GetLineNumber(Local<Context> context) const;
    int GetStartColumn() const;
    Maybe<int> GetStartColumn(Local<Context> context) const;
    int GetEndColumn() const;
    Maybe<int> GetEndColumn(Local<Context> context) const;
    MaybeLocal<String> GetSourceLine(Local<Context> context) const;
    Local<StackTrace> GetStackTrace() const;
    int ErrorLevel() const { return Isolate::kMessageError; }
    bool IsSharedCrossOrigin() const;
    bool IsOpaque() const;
    int GetStartPosition() const;
    int GetEndPosition() const;
    MaybeLocal<String> GetSource(Local<Context> context) const;
    static void PrintCurrentStackTrace(Isolate* isolate, FILE* out);
    static void PrintCurrentStackTrace(Isolate* isolate, std::ostream& out, PrintCurrentStackTraceFilterCallback filter = nullptr);
    static constexpr int kNoLineNumberInfo = 0;
    static constexpr int kNoColumnInfo = 0;
    static constexpr int kNoScriptIdInfo = 0;

private:
    Isolate* m_isolate;
    std::string m_text;
    std::string m_sourceName;
    Source m_source;
    int m_line;
    int m_column;
    bool m_uncaught;
    StackTrace::Capture m_trace;
};

constexpr int kInternalFieldsInWeakCallback = 2;
constexpr int kEmbedderFieldsInWeakCallback = 2;
using WeakCallbackFields = std::array<Optional<void*>, kEmbedderFieldsInWeakCallback>;
WeakCallbackFields weakCallbackFields(Escargot::ObjectRef* object);

enum class WeakCallbackType { kParameter,
                              kInternalFields,
                              kFinalizer };

template <typename T>
class WeakCallbackInfo {
public:
    using Callback = void (*)(const WeakCallbackInfo<T>&);
    WeakCallbackInfo(Isolate* isolate, T* parameter,
                     WeakCallbackFields fields = {}, Callback* secondPass = nullptr)
        : m_isolate(isolate)
        , m_fields(std::move(fields))
    {
        if (parameter != nullptr) {
            m_parameter = parameter;
        }
        if (secondPass != nullptr) {
            m_secondPass = secondPass;
        }
    }
    Isolate* GetIsolate() const { return m_isolate; }
    T* GetParameter() const { return m_parameter.value_or(nullptr); }
    void* GetInternalField(int index) const
    {
        if (index < 0 || index >= kEmbedderFieldsInWeakCallback) {
            detail::Failure::fatal(__FILE__, __LINE__, "Invalid weak callback field index");
        }
        return m_fields[index].value_or(nullptr);
    }
    void SetSecondPassCallback(Callback callback) const
    {
        if (!m_secondPass.has_value()) {
            detail::Failure::fatal(__FILE__, __LINE__, "Second pass callback already running");
        }
        *m_secondPass.value() = callback;
    }

private:
    Isolate* m_isolate;
    Optional<T*> m_parameter;
    WeakCallbackFields m_fields;
    Optional<Callback*> m_secondPass;
};

template <typename T>
class PersistentBase {
public:
    PersistentBase() = default;
    PersistentBase(Isolate* isolate, Local<T> value) { Reset(isolate, value); }
    template <typename S>
    PersistentBase(Isolate* isolate, const PersistentBase<S>& source)
    {
        Reset(isolate, source);
    }

protected:
    ~PersistentBase() = default;
    PersistentBase(const PersistentBase&) = delete;
    PersistentBase& operator=(const PersistentBase&) = delete;
    PersistentBase(PersistentBase&& other) { moveFrom(other); }
    PersistentBase& operator=(PersistentBase&& other)
    {
        if (this != &other) {
            Reset();
            moveFrom(other);
        }
        return *this;
    }

public:
    bool IsEmpty() const { return m_value.IsEmpty(); }
    bool Empty() const { return IsEmpty(); }
    void AnnotateStrongRetainer(const char* label)
    {
        if (!m_value.IsEmpty() && !IsWeak())
            m_value->owner()->annotateGlobal(m_value.get(), label);
    }
    bool IsWeak() const { return m_finalizer.has_value() && !m_finalizer.value()->running; }
    uint16_t WrapperClassId() const { return m_classId; }
    void SetWrapperClassId(uint16_t id)
    {
        static_assert(std::is_base_of<Value, T>::value, "Only JS values have wrapper class IDs");
        if (!m_value.IsEmpty() && m_classId != id) {
            m_value->owner()->setClassId(m_value.get(), id);
            m_classId = id;
        }
    }
    void Reset()
    {
        detachFinalizer();
        if (!m_value.IsEmpty()) {
            auto* isolate = m_value->owner();
            m_value.Clear();
            isolate->releaseGlobal(m_slot, std::exchange(m_classId, 0) != 0);
        }
    }
    void Reset(Isolate* isolate, Local<T> value)
    {
        // The input can be a borrowed local pointing to this handle's clone.
        Local<T> replacement;
        if (!value.IsEmpty()) {
            replacement = Local<T>(static_cast<T*>(value->clone()));
            replacement->setOwner(isolate);
        }
        Reset();
        m_value = replacement;
        if (!m_value.IsEmpty())
            m_slot = isolate->registerGlobal(m_value.get());
    }
    template <typename S>
    void Reset(Isolate* isolate, const PersistentBase<S>& source)
    {
        // Materialize a strong handle before resetting a possibly aliased source.
        Reset(isolate, source.Get(isolate));
    }
    Local<T> Get(Isolate* isolate) const
    {
        if constexpr (std::is_base_of<Value, T>::value) {
            if (!m_value.IsEmpty() && m_value->escargotValue() == nullptr) {
                return {};
            }
        }
        return !m_value.IsEmpty() ? isolate->adoptLocal(static_cast<T*>(m_value->clone())) : Local<T>();
    }

    template <typename P>
    void SetWeak(P* parameter, typename WeakCallbackInfo<P>::Callback callback,
                 WeakCallbackType type)
    {
        if (callback == nullptr) {
            detail::Failure::fatal(__FILE__, __LINE__, "Missing first pass callback");
        }
        auto* record = prepareWeak(type);
        if (record == nullptr) {
            return;
        }
        Optional<P*> savedParameter;
        if (parameter != nullptr) {
            savedParameter = parameter;
        }
        record->invoke = [savedParameter, callback, type](Isolate* isolate,
                                                          WeakCallbackFields fields) {
            typename WeakCallbackInfo<P>::Callback secondPass = nullptr;
            WeakCallbackInfo<P> info(isolate, savedParameter.value_or(nullptr), fields,
                                     type == WeakCallbackType::kFinalizer ? nullptr : &secondPass);
            callback(info);
            if (secondPass != nullptr) {
                isolate->enqueueWeakSecondPass([isolate, savedParameter, fields, secondPass] {
                    WeakCallbackInfo<P> info(isolate, savedParameter.value_or(nullptr), fields);
                    secondPass(info);
                });
            }
        };
        if (parameter != nullptr) {
            record->parameter = parameter;
        }
        m_value->setWeakReference();
    }
    void SetWeak()
    {
        if (prepareWeak(WeakCallbackType::kParameter) != nullptr) {
            m_value->setWeakReference();
        }
    }
    template <typename P>
    P* ClearWeak()
    {
        if (!m_finalizer.has_value()) {
            return nullptr;
        }
        auto* parameter = static_cast<P*>(m_finalizer.value()->parameter.value_or(nullptr));
        m_value->clearWeakReference();
        detachFinalizer();
        return parameter;
    }
    void ClearWeak() { ClearWeak<void>(); }

    template <typename U>
    bool operator==(Local<U> other) const
    {
        return !m_value.IsEmpty() ? !other.IsEmpty() && m_value->identity() == other->identity()
                                  : other.IsEmpty();
    }

    template <typename U>
    bool operator!=(Local<U> other) const { return !(*this == other); }
    template <typename U>
    bool operator==(const PersistentBase<U>& other) const { return other == m_value; }
    template <typename U>
    bool operator!=(const PersistentBase<U>& other) const { return !(*this == other); }

private:
    struct Finalizer {
        PersistentBase* owner;
        Isolate* isolate;
        Escargot::ValueRef* target;
        Optional<void*> parameter;
        std::function<void(Isolate*, WeakCallbackFields)> invoke;
        WeakCallbackType type;
        bool running = false;
        bool detached = false;
    };

    Finalizer* prepareWeak(WeakCallbackType type)
    {
        static_assert(std::is_base_of<Value, T>::value, "weak handles require JavaScript values");
        if (m_value.IsEmpty()) {
            return nullptr;
        }
        ClearWeak();
        auto* target = m_value->escargotValue();
        if (target == nullptr || !(target->isObject() || target->isSymbol() || target->isString())) {
            detail::Failure::fatal(__FILE__, __LINE__, "Invalid weak handle target");
        }
        auto* record = new Finalizer{ this, m_value->owner(), target, {}, {}, type };
        m_finalizer = record;
        if (type == WeakCallbackType::kFinalizer)
            record->isolate->registerFinalizer(target, record, invokeFinalizer);
        else {
            record->isolate->registerWeakHandle(record, cancelWeakHandle);
            Escargot::Memory::gcRegisterFinalizer(target, finalizerCallback, record);
        }
        return record;
    }
    void detachFinalizer()
    {
        if (!m_finalizer.has_value()) {
            return;
        }
        auto* record = m_finalizer.value();
        m_finalizer.reset();
        record->detached = true;
        if (record->type == WeakCallbackType::kFinalizer)
            record->isolate->unregisterFinalizer(record);
        else {
            record->isolate->unregisterWeakHandle(record);
            if (!record->running)
                Escargot::Memory::gcUnregisterFinalizer(record->target, finalizerCallback, record);
        }
        if (!record->running)
            delete record;
    }
    static void cancelWeakHandle(void* data)
    {
        auto* record = static_cast<Finalizer*>(data);
        Escargot::Memory::gcUnregisterFinalizer(record->target, finalizerCallback, record);
        delete record;
    }
    static void invokeFinalizer(void* data, bool cancel)
    {
        auto* record = static_cast<Finalizer*>(data);
        if (cancel) {
            delete record;
            return;
        }
        record->running = true;
        record->invoke(record->isolate, {});
        if (!record->detached)
            detail::Failure::fatal(__FILE__, __LINE__, "Finalizer must reset the handle or clear its weakness");
        delete record;
    }
    static void finalizerCallback(void*, void* data)
    {
        auto* record = static_cast<Finalizer*>(data);
        record->running = true;
        WeakCallbackFields fields;
        if (record->type == WeakCallbackType::kInternalFields && record->target->isObject()) {
            fields = weakCallbackFields(record->target->asObject());
        }
        if (record->invoke) {
            record->invoke(record->isolate, fields);
            // V8 requires Reset() in the first-pass callback.
            if (!record->detached) {
                detail::Failure::fatal(__FILE__, __LINE__, "First pass callback must reset the handle");
            }
        } else {
            record->isolate->recordPhantomReset();
            record->owner->Reset();
        }
        delete record;
    }
    void moveFrom(PersistentBase& other)
    {
        m_slot = std::exchange(other.m_slot, 0);
        m_classId = std::exchange(other.m_classId, 0);
        m_value = std::exchange(other.m_value, Local<T>());
        m_finalizer = other.m_finalizer;
        if (m_finalizer.has_value()) {
            m_finalizer.value()->owner = this;
        }
        other.m_finalizer.reset();
    }

    friend class Isolate;
    template <typename, typename>
    friend class Persistent;
    friend class Object;
    // Some source embedders borrow the leading Local for a strong handle.
    // The PersistentBase owns this clone independently of any HandleScope.
    Local<T> m_value;
    uint16_t m_classId = 0;
    uint32_t m_slot = 0;
    Optional<Finalizer*> m_finalizer;
};

template <typename T>
class Global : public PersistentBase<T> {
public:
    using PersistentBase<T>::PersistentBase;
    Global() = default;
    Global(Global&&) = default;
    Global& operator=(Global&&) = default;
    ~Global() { this->Reset(); }
    Global Pass() { return std::move(*this); }
};

class WasmModuleObjectBuilderStreaming final {
public:
    explicit WasmModuleObjectBuilderStreaming(Isolate* isolate);
    void OnBytesReceived(const uint8_t* bytes, size_t size) { m_stream.OnBytesReceived(bytes, size); }
    void Finish() { m_stream.Finish(); }
    void Abort(MaybeLocal<Value> exception) { m_stream.Abort(exception); }
    Local<Promise> GetPromise() { return m_promise.Get(m_isolate); }

private:
    Isolate* m_isolate;
    Global<Promise> m_promise;
    WasmStreaming m_stream;
};

template <typename T>
class NonCopyablePersistentTraits {
public:
    using NonCopyablePersistent = Persistent<T, NonCopyablePersistentTraits<T>>;
    static constexpr bool kResetInDestructor = false;
    template <typename S, typename M>
    static void Copy(const Persistent<S, M>&, NonCopyablePersistent*) = delete;
};

template <typename T>
struct CopyablePersistentTraits {
    using CopyablePersistent = Persistent<T, CopyablePersistentTraits<T>>;
    static constexpr bool kResetInDestructor = true;
    template <typename S, typename M>
    static void Copy(const Persistent<S, M>&, CopyablePersistent*) {}
};

template <typename T, typename M>
class Persistent : public PersistentBase<T> {
public:
    using PersistentBase<T>::PersistentBase;
    Persistent() = default;
    ~Persistent()
    {
        if constexpr (M::kResetInDestructor)
            this->Reset();
    }
    Persistent(const Persistent& source)
        : PersistentBase<T>()
    {
        copyFrom(source);
    }
    template <typename S, typename M2>
    Persistent(const Persistent<S, M2>& source) { copyFrom(source); }
    Persistent& operator=(const Persistent& source)
    {
        if (this != &source)
            copyFrom(source);
        return *this;
    }
    template <typename S, typename M2>
    Persistent& operator=(const Persistent<S, M2>& source)
    {
        copyFrom(source);
        return *this;
    }

    template <typename S, typename M2>
    static Persistent& Cast(const Persistent<S, M2>& source)
    {
        return reinterpret_cast<Persistent&>(const_cast<Persistent<S, M2>&>(source));
    }
    template <typename S, typename M2 = NonCopyablePersistentTraits<S>>
    Persistent<S, M2>& As() const
    {
        return Persistent<S, M2>::Cast(*this);
    }

private:
    template <typename S, typename M2>
    void copyFrom(const Persistent<S, M2>& source)
    {
        static_assert(std::is_base_of<T, S>::value, "Incompatible persistent handle types");
        if (source.IsEmpty()) {
            this->Reset();
            return;
        }
        this->Reset(source.m_value->owner(), source.m_value);
        M::Copy(source, this);
    }
};

template <typename T>
class Eternal {
public:
    Eternal() = default;
    Eternal(Isolate* isolate, Local<T> value) { Set(isolate, value); }
    bool IsEmpty() const { return m_value.IsEmpty(); }
    void Set(Isolate* isolate, Local<T> value) { m_value.Reset(isolate, value); }
    Local<T> Get(Isolate* isolate) const { return m_value.Get(isolate); }

private:
    Global<T> m_value;
};


class TracedGlobalBase {
public:
    TracedGlobalBase() = default;
    TracedGlobalBase(Isolate* isolate, Local<Data> value) { Reset(isolate, value); }
    virtual ~TracedGlobalBase() { Reset(); }
    TracedGlobalBase(const TracedGlobalBase& other) { copyFrom(other); }
    TracedGlobalBase& operator=(const TracedGlobalBase& other)
    {
        if (this != &other) {
            Reset();
            copyFrom(other);
        }
        return *this;
    }
    TracedGlobalBase(TracedGlobalBase&& other) { moveFrom(other); }
    TracedGlobalBase& operator=(TracedGlobalBase&& other)
    {
        if (this != &other) {
            Reset();
            moveFrom(other);
        }
        return *this;
    }

#if V8_MAJOR_VERSION >= 13
    Local<Data> Get(Isolate* isolate) const
    {
        return IsEmpty() ? Local<Data>() : isolate->adoptLocal(m_value->clone());
    }
#else
    Local<Value> Get(Isolate* isolate) const
    {
        return IsEmpty() ? Local<Value>() : isolate->adoptLocal(m_value->clone()).As<Value>();
    }
#endif
    bool IsEmptyThreadSafe() const { return !m_hasSlot.load(std::memory_order_acquire); }
    bool IsEmpty() const;
    void Reset()
    {
        m_hasSlot.store(false, std::memory_order_release);
        if (m_isolate.has_value()) {
            m_isolate.value()->unregisterTracedGlobal(this);
        }
        if (m_finalizer.has_value()) {
            Finalizer* record = m_finalizer.value();
            record->owner.reset();
            if (!record->running) {
                Escargot::Memory::gcUnregisterFinalizer(
                    record->object, finalizerCallback, record);
                delete record;
            }
        }
        m_finalizer.reset();
        m_value.reset();
        m_isolate.reset();
        m_weakened = false;
        m_droppable = false;
        m_rootState = RootState::Strong;
        m_minorSurvivals = 0;
        m_wrapperClassId = 0;
    }
    void Reset(Isolate* isolate, Local<Data> value)
    {
        Reset();
        if (!value.IsEmpty()) {
            m_isolate = isolate;
            m_value.reset(value->clone());
            m_value->setOwner(isolate);
            isolate->registerTracedGlobal(this);
            m_hasSlot.store(true, std::memory_order_release);
        }
    }
    template <typename U>
    bool operator==(Local<U> other) const
    {
        return m_value && !other.IsEmpty() && m_value->identity() == other->identity();
    }
    void SetWrapperClassId(uint16_t id)
    {
        if (!IsEmpty())
            m_wrapperClassId = id;
    }
    uint16_t WrapperClassId() const { return IsEmpty() ? 0 : m_wrapperClassId; }
    bool operator==(const TracedGlobalBase& other) const
    {
        if (IsEmpty() || other.IsEmpty()) {
            return IsEmpty() && other.IsEmpty();
        }
        return m_value->identity() == other.m_value->identity();
    }
    void SetFinalizationCallback(void* parameter,
                                 WeakCallbackInfo<void>::Callback callback)
    {
        auto value = tracedValue();
        if (!value.has_value() || !value.value()->isObject() || callback == nullptr) {
            return;
        }
        if (m_finalizer.has_value()) {
            Finalizer* old = m_finalizer.value();
            Escargot::Memory::gcUnregisterFinalizer(old->object,
                                                    finalizerCallback, old);
            delete old;
        }
        auto* record = new Finalizer{ this, m_isolate.value(),
                                      value.value()->asObject(),
                                      parameter == nullptr ? Optional<void*>() : Optional<void*>(parameter),
                                      callback, false };
        m_finalizer = record;
        Escargot::Memory::gcRegisterFinalizer(record->object,
                                              finalizerCallback, record);
        updateTracing(m_isolate.value()->GetEmbedderHeapTracer() != nullptr);
    }

    void updateTracing(bool tracing)
    {
        auto value = tracedValue();
        if (!value.has_value())
            return;
        // Immediate values cannot be targets of disappearing links.
        bool weak = value.value()->isStoredInHeap()
            && (tracing || m_finalizer.has_value() || (m_isolate && m_isolate.value()->tracesCppHandle(this)));
        if (weak && !m_weakened) {
            m_value->setWeakReference();
            m_weakened = true;
        } else if (!weak && m_weakened) {
            m_value->clearWeakReference();
            m_weakened = false;
        }
    }
    void dispose()
    {
        if (m_finalizer.has_value()) {
            auto* record = m_finalizer.value();
            Escargot::Memory::gcUnregisterFinalizer(record->object, finalizerCallback, record);
            // The callback may delete the native owner containing this handle.
            finalizerCallback(record->object, record);
        } else {
            Reset();
        }
    }
    Optional<Escargot::ValueRef*> tracedValue() const
    {
        return m_value ? m_value->nativeValue() : Optional<Escargot::ValueRef*>();
    }

protected:
    explicit TracedGlobalBase(bool reference)
        : m_reference(reference)
    {
    }
    struct Finalizer {
        Optional<TracedGlobalBase*> owner;
        Isolate* isolate;
        Escargot::ObjectRef* object;
        Optional<void*> parameter;
        WeakCallbackInfo<void>::Callback callback;
        bool running;
    };

    static void finalizerCallback(void*, void* data)
    {
        auto* record = static_cast<Finalizer*>(data);
        record->running = true;
        auto fields = weakCallbackFields(record->object);
        WeakCallbackInfo<void>::Callback secondPass = nullptr;
        WeakCallbackInfo<void> info(record->isolate, record->parameter.value_or(nullptr),
                                    fields, &secondPass);
        record->callback(info);
        if (secondPass != nullptr) {
            Isolate* isolate = record->isolate;
            auto parameter = record->parameter;
            isolate->enqueueWeakSecondPass([isolate, parameter, fields, secondPass] {
                WeakCallbackInfo<void> info(isolate, parameter.value_or(nullptr), fields);
                secondPass(info);
            });
        }
        if (record->owner.has_value()) {
            TracedGlobalBase* owner = record->owner.value();
            owner->m_finalizer.reset();
            owner->Reset();
        }
        delete record;
    }

    void copyFrom(const TracedGlobalBase& other)
    {
        m_reference = other.m_reference;
        // A copy creates an ordinary slot. Only moving a slot transfers
        // the host's permission to drop the reference without a query.
        m_minorSurvivals = other.m_minorSurvivals;
        // V8 forbids copying handles with finalization callbacks.
        if (other.m_finalizer.has_value())
            detail::Failure::fatal(__FILE__, __LINE__, "Cannot copy a traced handle with a finalizer");
        if (!other.IsEmpty()) {
            m_isolate = other.m_isolate;
            m_value.reset(other.m_value->clone());
            m_value->setOwner(other.m_value->owner());
            m_isolate.value()->registerTracedGlobal(this);
            m_hasSlot.store(true, std::memory_order_release);
        }
    }

    void moveFrom(TracedGlobalBase& other)
    {
        m_reference = other.m_reference;
        m_droppable = std::exchange(other.m_droppable, false);
        m_minorSurvivals = std::exchange(other.m_minorSurvivals, 0);
        m_rootState = std::exchange(other.m_rootState, RootState::Strong);
        if (other.m_isolate.has_value()) {
            other.m_isolate.value()->unregisterTracedGlobal(&other);
        }
        m_isolate = other.m_isolate;
        m_value = std::move(other.m_value);
        m_finalizer = other.m_finalizer;
        m_weakened = other.m_weakened;
        m_hasSlot.store(other.m_hasSlot.exchange(false, std::memory_order_acq_rel), std::memory_order_release);
        m_wrapperClassId = other.m_wrapperClassId;
        if (m_finalizer.has_value()) {
            m_finalizer.value()->owner = this;
        }
        if (m_isolate.has_value()) {
            m_isolate.value()->registerTracedGlobal(this);
        }
        other.m_isolate.reset();
        other.m_finalizer.reset();
        other.m_weakened = false;
    }

    Optional<Isolate*> m_isolate;
    friend class Isolate;
    friend class Object;
    std::unique_ptr<Data> m_value;
    Optional<Finalizer*> m_finalizer;
    friend class EmbedderHeapTracer;
    bool m_reference = false;
    bool m_stackRoot = false;
    bool m_droppable = false;
    enum class RootState : uint8_t { Strong,
                                     Candidate,
                                     PendingReset };
    RootState m_rootState = RootState::Strong;
    // A new V8 handle can survive its first scavenge in young space.
    // Its second explicit minor collection promotes it to a strong root.
    uint8_t m_minorSurvivals = 0;
    bool m_weakened = false;
    std::atomic<bool> m_hasSlot{ false };
    uint16_t m_wrapperClassId = 0;
};

template <typename T, bool reference>
class TracedGlobal final : public TracedGlobalBase {
public:
    TracedGlobal()
        : TracedGlobalBase(reference)
    {
    }
    TracedGlobal(Isolate* isolate, Local<T> value)
        : TracedGlobalBase(reference)
    {
        Reset(isolate, value);
    }
    struct IsDroppable {};
    TracedGlobal(Isolate* isolate, Local<T> value, IsDroppable tag)
        : TracedGlobalBase(reference)
    {
        Reset(isolate, value, tag);
    }
    using TracedGlobalBase::Reset;
    void Reset(Isolate* isolate, Local<T> value, IsDroppable)
    {
        static_assert(reference, "only a TracedReference can be droppable");
        TracedGlobalBase::Reset(isolate, value);
        m_droppable = !value.IsEmpty();
    }
    TracedGlobal(const TracedGlobal&) = default;
    TracedGlobal& operator=(const TracedGlobal&) = default;
    TracedGlobal(TracedGlobal&&) = default;
    TracedGlobal& operator=(TracedGlobal&&) = default;
    template <typename U, typename = typename std::enable_if<std::is_convertible<U*, T*>::value>::type>
    TracedGlobal(const TracedGlobal<U, reference>& other)
        : TracedGlobalBase(other)
    {
    }
    template <typename U, typename = typename std::enable_if<std::is_convertible<U*, T*>::value>::type>
    TracedGlobal& operator=(const TracedGlobal<U, reference>& other)
    {
        TracedGlobalBase::operator=(other);
        return *this;
    }
    Local<T> Get(Isolate* isolate) const
    {
        return IsEmpty() ? Local<T>() : isolate->adoptLocal(static_cast<T*>(m_value->clone()));
    }
    template <typename U>
    TracedGlobal<U, reference>& As() const
    {
        static_assert(std::is_base_of<U, T>::value || std::is_base_of<T, U>::value,
                      "invalid traced handle cast");
        // As in V8, As is a view of the same handle. All state and finalizer
        // operations live in the common base and do not depend on T.
        return reinterpret_cast<TracedGlobal<U, reference>&>(const_cast<TracedGlobal&>(*this));
    }
};

class EmbedderRootsHandler {
public:
    enum class RootHandling {
        kQueryEmbedderForNonDroppableReferences,
        kDontQueryEmbedderForAnyReference
    };
    EmbedderRootsHandler() = default;
    explicit EmbedderRootsHandler(RootHandling handling)
        : m_handling(handling)
    {
    }
    virtual ~EmbedderRootsHandler() = default;
    virtual bool IsRoot(const TracedReference<Value>&) { return true; }
    virtual void ResetRoot(const TracedReference<Value>&) = 0;
    virtual bool TryResetRoot(const TracedReference<Value>&) { return false; }

private:
    friend class Isolate;
    RootHandling m_handling = RootHandling::kQueryEmbedderForNonDroppableReferences;
};

class EmbedderHeapTracer {
public:
    enum TraceFlags : uint64_t { kNoFlags = 0,
                                 kReduceMemory = 1,
                                 kForced = 4 };
    using EmbedderStackState = StackState;
    class TracedGlobalHandleVisitor {
    public:
        virtual ~TracedGlobalHandleVisitor() = default;
        virtual void VisitTracedGlobalHandle(const TracedGlobal<Value>&) {}
        virtual void VisitTracedReference(const TracedReference<Value>&) {}
    };
    struct TraceSummary {
        double time = 0;
        size_t allocated_size = 0;
    };
    virtual ~EmbedderHeapTracer();
    Isolate* isolate() const { return isolate_.unwrap(); }
    void IterateTracedGlobalHandles(TracedGlobalHandleVisitor* visitor);
    void SetStackStart(void* start);
    void NotifyEmptyEmbedderStack();
    void FinalizeTracing();
    void GarbageCollectionForTesting(EmbedderStackState state);
    void IncreaseAllocatedSize(size_t bytes);
    void DecreaseAllocatedSize(size_t bytes);
    virtual bool IsRootForNonTracingGC(const TracedReference<Value>&) { return true; }
    virtual bool IsRootForNonTracingGC(const TracedGlobal<Value>&) { return true; }
    virtual void ResetHandleInNonTracingGC(const TracedReference<Value>& handle);
    virtual void RegisterV8References(
        const std::vector<std::pair<void*, void*>>& embedderFields)
        = 0;
    virtual void TracePrologue(TraceFlags) {}
    virtual bool AdvanceTracing(double deadlineInMs) = 0;
    virtual bool IsTracingDone() = 0;
    virtual void TraceEpilogue(TraceSummary*) {}
    virtual void EnterFinalPause(EmbedderStackState stackState) = 0;
    void RegisterEmbedderReference(const TracedGlobalBase& handle)
    {
        auto value = handle.tracedValue();
        if (m_markingContext.has_value() && value.has_value()) {
            m_markingContext.value()->mark(value.value());
        }
    }

protected:
    detail::PointerField<Isolate> isolate_;

private:
    Optional<Escargot::Memory::GCMarkingContext*> m_markingContext;
    friend class Isolate;
};

template <typename T>
Local<T> Local<T>::New(Isolate* isolate, Local<T> value)
{
    return value.IsEmpty() ? Local<T>()
                           : isolate->adoptLocal(static_cast<T*>(value->clone()));
}

template <typename T>
template <typename U>
Local<T> Local<T>::New(Isolate* isolate, const PersistentBase<U>& global)
{
    return Local<T>::Cast(global.Get(isolate));
}

template <typename T>
template <typename U, bool reference>
Local<T> Local<T>::New(Isolate* isolate, const TracedGlobal<U, reference>& global)
{
    return Local<T>::Cast(global.Get(isolate));
}

class TryCatch {
public:
    static void* JSStackComparableAddress(TryCatch* handler) { return handler ? reinterpret_cast<void*>(handler->m_stackAddress) : nullptr; }
    explicit TryCatch(Isolate* isolate);
    uintptr_t JSStackComparableAddress() const { return m_stackAddress; }
    ~TryCatch();
    bool CanContinue() const;
    bool HasTerminated() const;
    bool IsVerbose() const;
    void SetVerbose(bool verbose);
    void SetCaptureMessage(bool capture);
    bool HasCaught() const;
    Local<Value> Exception() const;
    Local<v8::Message> Message() const;
    static MaybeLocal<Value> StackTrace(Local<Context> context, Local<Value> exception);
    MaybeLocal<Value> StackTrace(Local<Context> context) const;
    void Reset();
    Local<Value> ReThrow();

private:
    Isolate* m_isolate;
    Optional<TryCatch*> m_previous;
    uintptr_t m_stackAddress;
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    bool m_rethrow = false;
    friend class Exception;
    friend class Isolate;
};

class JSON {
public:
    static MaybeLocal<Value> Parse(Local<Context> context, Local<String> text);
    static MaybeLocal<String> Stringify(Local<Context> context, Local<Value> value, Local<String> gap = {});
};

class Exception {
public:
    static Local<Message> CreateMessage(Isolate* isolate, Local<Value> exception);
    static Local<StackTrace> GetStackTrace(Local<Value> exception);
    static Maybe<bool> CaptureStackTrace(Local<Context> context, Local<Object> object);
    static Local<Value> Error(Local<String> message) { return Error(message, Isolate::GetCurrent()); }
    static Local<Value> Error(Local<String> message, Isolate* isolate);
    static Local<Value> Error(Local<String> message, Local<Value> options);
    static Local<Value> TypeError(Local<String> message) { return TypeError(message, Isolate::GetCurrent()); }
    static Local<Value> TypeError(Local<String> message, Isolate* isolate);
    static Local<Value> TypeError(Local<String> message, Local<Value> options);
    static Local<Value> RangeError(Local<String> message) { return RangeError(message, Isolate::GetCurrent()); }
    static Local<Value> RangeError(Local<String> message, Isolate* isolate);
    static Local<Value> RangeError(Local<String> message, Local<Value> options);
    static Local<Value> ReferenceError(Local<String> message) { return ReferenceError(message, Isolate::GetCurrent()); }
    static Local<Value> ReferenceError(Local<String> message, Isolate* isolate);
    static Local<Value> ReferenceError(Local<String> message, Local<Value> options);
    static Local<Value> SyntaxError(Local<String> message) { return SyntaxError(message, Isolate::GetCurrent()); }
    static Local<Value> SyntaxError(Local<String> message, Isolate* isolate);
    static Local<Value> SyntaxError(Local<String> message, Local<Value> options);
    static Local<Value> WasmCompileError(Local<String> message, Local<Value> options = {});
    static Local<Value> WasmCompileError(Local<String> message, Isolate* isolate);
    static Local<Value> WasmLinkError(Local<String> message, Local<Value> options = {});
    static Local<Value> WasmLinkError(Local<String> message, Isolate* isolate);
    static Local<Value> WasmRuntimeError(Local<String> message, Local<Value> options = {});
    static Local<Value> WasmRuntimeError(Local<String> message, Isolate* isolate);
    static Local<Value> URIError(Local<String> message) { return URIError(message, Isolate::GetCurrent()); }
    static Local<Value> URIError(Local<String> message, Isolate* isolate);
};

class MicrotasksScope {
public:
    enum Type { kRunMicrotasks,
                kDoNotRunMicrotasks };
    MicrotasksScope(Isolate* isolate, Type type);
    MicrotasksScope(Local<Context> context, Type type);
    MicrotasksScope(Isolate* isolate, MicrotaskQueue* queue, Type type);
    ~MicrotasksScope();
    MicrotasksScope(const MicrotasksScope&) = delete;
    MicrotasksScope& operator=(const MicrotasksScope&) = delete;
    static int GetCurrentDepth(Isolate* isolate);
    static bool IsRunningMicrotasks(Isolate* isolate);
    static void PerformCheckpoint(Isolate* isolate);

private:
    Isolate* m_isolate;
    MicrotaskQueue* m_queue;
    Type m_type;
};

class ValueSerializer {
public:
    class Delegate {
    public:
        virtual ~Delegate() = default;
        virtual void ThrowDataCloneError(Local<String> message) = 0;
        virtual bool HasCustomHostObject(Isolate* isolate);
        virtual Maybe<bool> IsHostObject(Isolate* isolate, Local<Object> object);
        virtual Maybe<bool> WriteHostObject(Isolate* isolate, Local<Object> object);
        virtual Maybe<uint32_t> GetWasmModuleTransferId(Isolate* isolate, Local<WasmModuleObject> module);
        virtual Maybe<uint32_t> GetSharedArrayBufferId(
            Isolate* isolate, Local<SharedArrayBuffer> buffer);
        virtual void* ReallocateBufferMemory(void* oldBuffer, size_t size,
                                             size_t* actualSize);
        virtual void FreeBufferMemory(void* buffer);
    };

    explicit ValueSerializer(Isolate* isolate);
    ValueSerializer(Isolate* isolate, Delegate* delegate);
    ~ValueSerializer();
    void WriteHeader();
    Maybe<bool> WriteValue(Local<Context> context, Local<Value> value);
    std::pair<uint8_t*, size_t> Release();
    void WriteUint32(uint32_t value);
    void WriteUint64(uint64_t value);
    void WriteDouble(double value);
    void TransferArrayBuffer(uint32_t id, Local<ArrayBuffer> buffer);
    void SetTreatArrayBufferViewsAsHostObjects(bool mode);
    void WriteRawBytes(const void* source, size_t length);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

class ValueDeserializer {
public:
    class Delegate {
    public:
        virtual ~Delegate() = default;
        virtual MaybeLocal<Object> ReadHostObject(Isolate* isolate);
        virtual MaybeLocal<WasmModuleObject> GetWasmModuleFromId(Isolate* isolate, uint32_t transferId);
        virtual MaybeLocal<SharedArrayBuffer> GetSharedArrayBufferFromId(
            Isolate* isolate, uint32_t cloneId);
    };

    ValueDeserializer(Isolate* isolate, const uint8_t* data, size_t size);
    ValueDeserializer(Isolate* isolate, const uint8_t* data, size_t size,
                      Delegate* delegate);
    ~ValueDeserializer();
    Maybe<bool> ReadHeader(Local<Context> context);
    MaybeLocal<Value> ReadValue(Local<Context> context);
    void TransferArrayBuffer(uint32_t id, Local<ArrayBuffer> buffer);
    void TransferSharedArrayBuffer(uint32_t id, Local<SharedArrayBuffer> buffer);
    void SetSupportsLegacyWireFormat(bool mode);
    uint32_t GetWireFormatVersion() const;
    bool ReadUint32(uint32_t* value);
    bool ReadUint64(uint64_t* value);
    bool ReadDouble(double* value);
    bool ReadRawBytes(size_t length, const void** data);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

class V8 {
public:
    enum class WasmMemoryType { kMemory32,
                                kMemory64 };
    static size_t GetWasmMemoryReservationSizeInBytes(WasmMemoryType type, size_t byteCapacity);
    static bool EnableWebAssemblyTrapHandler(bool useV8SignalHandler);
    static void SetIsCrossOriginIsolated();
    static void GetSharedMemoryStatistics(SharedMemoryStatistics* statistics) { *statistics = {}; }
    static void SetEntropySource(EntropySource source);
    static void SetDcheckErrorHandler(DcheckErrorCallback callback);
    static void SetFatalErrorHandler(V8FatalErrorCallback callback);
    static void SetFatalMemoryErrorCallback(OOMErrorCallback callback);
    static bool InitializeICU(const char* dataFile = nullptr) { return InitializeICUDefaultLocation(nullptr, dataFile); }
    static bool InitializeICUDefaultLocation(const char* executable, const char* dataFile = nullptr);
    static void InitializeExternalStartupData(const char* directory);
    static void InitializePlatform(Platform* platform);
    static void SetFlagsFromCommandLine(int* argc, char** argv, bool removeFlags);
    static void ShutdownPlatform();
    static void DisposePlatform() { ShutdownPlatform(); }
    static void SetFlagsFromString(const char* flags);
    static void SetFlagsFromString(const char* flags, size_t length);
    static bool Initialize();
    static bool Dispose();
    static const char* GetVersion();
};

inline Local<Boolean> True(Isolate* isolate) { return Boolean::New(isolate, true); }
inline Local<Boolean> False(Isolate* isolate) { return Boolean::New(isolate, false); }
Local<Primitive> Undefined(Isolate* isolate);
Local<Primitive> Null(Isolate* isolate);

} // namespace v8

#endif // ESCARGOT_V8_COMPAT_H
