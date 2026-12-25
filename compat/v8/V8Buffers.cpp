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

namespace v8 {

using Escargot::V8Operations;

void* ArrayBuffer::Allocator::reallocateBuffer(void* data, size_t oldLength, size_t newLength)
{
    if (newLength == oldLength)
        return data;
    Optional<void*> replacement;
    if (newLength) {
        replacement = Allocate(newLength);
        if (!replacement.value_or(nullptr))
            return nullptr;
        if (data && oldLength)
            std::memcpy(replacement.value(), data, std::min(oldLength, newLength));
    }
    if (data)
        Free(data, oldLength);
    return replacement.value_or(nullptr);
}

BackingStore::BackingStore(Escargot::BackingStoreRef* value)
    : m_value(value)
{
}

void* BackingStore::Data() const { return m_value.get()->data(); }
size_t BackingStore::ByteLength() const { return m_value.get()->byteLength(); }
size_t BackingStore::MaxByteLength() const { return V8Operations::maxByteLength(m_value.get()); }
bool BackingStore::IsShared() const { return m_value.get()->isShared(); }
bool BackingStore::IsResizableByUserJavaScript() const { return V8Operations::isResizable(m_value.get()); }

std::unique_ptr<BackingStore> BackingStore::Reallocate(Isolate* isolate,
                                                       std::unique_ptr<BackingStore> store,
                                                       size_t byteLength)
{
    if (!store || store->IsShared() || store->IsResizableByUserJavaScript())
        return {};
    if (store->ByteLength() == byteLength)
        return store;
    auto replacement = ArrayBuffer::NewBackingStore(isolate, byteLength);
    if (replacement && byteLength && store->ByteLength())
        std::memcpy(replacement->Data(), store->Data(), std::min(byteLength, store->ByteLength()));
    return replacement;
}

std::unique_ptr<BackingStore> ArrayBuffer::NewBackingStore(void* data, size_t size,
                                                           BackingStore::DeleterCallback deleter, void* owner)
{
    if ((!data && size) || !deleter)
        return {};
    return std::make_unique<BackingStore>(Escargot::BackingStoreRef::createNonSharedBackingStore(
        data, size, deleter, owner));
}

std::unique_ptr<BackingStore> SharedArrayBuffer::NewBackingStore(void* data, size_t size,
                                                                 BackingStore::DeleterCallback deleter, void* owner)
{
#if defined(ENABLE_THREADING)
    if ((!data && size) || !deleter)
        return {};
    return std::make_unique<BackingStore>(V8Operations::sharedStore(data, size, deleter, owner));
#else
    return {};
#endif
}

namespace {

using AllocatorOwner = std::shared_ptr<ArrayBuffer::Allocator>;

template <class Buffer>
std::unique_ptr<BackingStore> takeOwnership(Isolate* isolate, AllocatorOwner allocator,
                                            Optional<void*> data, size_t size)
{
    // Charge the allocation once. Other ArrayBuffers may refer to the same store.
    auto owner = std::make_unique<AllocatorOwner>(std::move(allocator));
    auto store = Buffer::NewBackingStore(data.value_or(nullptr), size, [](void* bytes, size_t length, void* opaque) {
        std::unique_ptr<AllocatorOwner> owner(static_cast<AllocatorOwner*>(opaque));
        if (bytes)
            (*owner)->Free(bytes, length); }, owner.get());
    if (store) {
        owner.release();
        isolate->escargotVM()->accountArrayBufferAllocation(size);
    }
    return store;
}

template <class Buffer>
std::unique_ptr<BackingStore> allocateStore(Isolate* isolate, AllocatorOwner allocator, size_t size,
                                            BackingStoreInitializationMode mode,
                                            BackingStoreOnFailureMode onFailure)
{
    if (size <= Buffer::kMaxByteLength && size <= allocator->MaxAllocationSize()) {
        isolate->escargotVM()->collectGarbageForArrayBufferAllocation(size);
        Optional<void*> data;
        if (size) {
            if (auto* bytes = mode == BackingStoreInitializationMode::kZeroInitialized
                    ? allocator->Allocate(size)
                    : allocator->AllocateUninitialized(size))
                data = bytes;
        }
        if (!size || data)
            return takeOwnership<Buffer>(isolate, std::move(allocator), data, size);
    }
    if (onFailure == BackingStoreOnFailureMode::kOutOfMemory) {
        if constexpr (std::is_same_v<Buffer, ArrayBuffer>)
            detail::Failure::outOfMemory(isolate, "v8::ArrayBuffer::NewBackingStore");
        else
            detail::Failure::outOfMemory(isolate, "v8::SharedArrayBuffer::NewBackingStore");
    }
    return {};
}

template <class Buffer>
Local<Buffer> wrapAllocation(Isolate* isolate, AllocatorOwner allocator, void* data, size_t size,
                             ArrayBufferCreationMode mode)
{
    if ((!data && size) || isolate->GetCurrentContext().IsEmpty())
        return {};
    if (mode == ArrayBufferCreationMode::kInternalized) {
        isolate->escargotVM()->collectGarbageForArrayBufferAllocation(size);
        return Buffer::New(isolate, takeOwnership<Buffer>(isolate, std::move(allocator), data ? Optional<void*>(data) : std::nullopt, size));
    }
    auto buffer = Buffer::New(isolate, Buffer::NewBackingStore(data, size, BackingStore::EmptyDeleter, nullptr));
    if (!buffer.IsEmpty())
        V8Operations::markExternal(buffer->escargotBuffer());
    return buffer;
}

} // namespace

std::unique_ptr<BackingStore> ArrayBuffer::NewBackingStore(Isolate* isolate, size_t size,
                                                           BackingStoreInitializationMode mode,
                                                           BackingStoreOnFailureMode onFailure)
{
    return allocateStore<ArrayBuffer>(isolate, isolate->arrayBufferAllocator(), size, mode, onFailure);
}

std::unique_ptr<BackingStore> SharedArrayBuffer::NewBackingStore(Isolate* isolate, size_t size,
                                                                 BackingStoreInitializationMode mode,
                                                                 BackingStoreOnFailureMode onFailure)
{
#if defined(ENABLE_THREADING)
    return allocateStore<SharedArrayBuffer>(isolate, isolate->arrayBufferAllocator(), size, mode, onFailure);
#else
    return {};
#endif
}

std::unique_ptr<BackingStore> ArrayBuffer::NewResizableBackingStore(size_t size, size_t maximum)
{
    if (size > maximum || maximum > kMaxByteLength)
        return {};
    if (auto* isolate = Isolate::GetCurrent()) {
        isolate->escargotVM()->collectGarbageForArrayBufferAllocation(maximum);
        isolate->escargotVM()->accountArrayBufferAllocation(maximum);
    }
    return std::make_unique<BackingStore>(V8Operations::resizableStore(size, maximum));
}

ArrayBuffer::ArrayBuffer(Escargot::ArrayBufferRef* value)
    : Object(value)
{
}

v8::Data* ArrayBuffer::clone() const
{
    return new ArrayBuffer(escargotValue()->asArrayBufferObject());
}

Local<ArrayBuffer> ArrayBuffer::New(Isolate* isolate, size_t size, BackingStoreInitializationMode mode)
{
    if (isolate->GetCurrentContext().IsEmpty())
        return {};
    Local<ArrayBuffer> buffer;
    if (!MaybeNew(isolate, size, mode).ToLocal(&buffer))
        detail::Failure::outOfMemory(isolate, "v8::ArrayBuffer::New");
    return buffer;
}

MaybeLocal<ArrayBuffer> ArrayBuffer::MaybeNew(Isolate* isolate, size_t size, BackingStoreInitializationMode mode)
{
    if (isolate->GetCurrentContext().IsEmpty())
        return {};
    return New(isolate, NewBackingStore(isolate, size, mode, BackingStoreOnFailureMode::kReturnNull));
}

Local<ArrayBuffer> ArrayBuffer::New(Isolate* isolate, void* data, size_t size, ArrayBufferCreationMode mode)
{
    return wrapAllocation<ArrayBuffer>(isolate, isolate->arrayBufferAllocator(), data, size, mode);
}

SharedArrayBuffer::SharedArrayBuffer(Escargot::SharedArrayBufferObjectRef* value)
    : ArrayBuffer(value)
{
}

v8::Data* SharedArrayBuffer::clone() const
{
    return new SharedArrayBuffer(escargotValue()->asSharedArrayBufferObject());
}

Local<SharedArrayBuffer> SharedArrayBuffer::New(Isolate* isolate, size_t size, BackingStoreInitializationMode mode)
{
    if (isolate->GetCurrentContext().IsEmpty())
        return {};
#if !defined(ENABLE_THREADING)
    return {};
#else
    Local<SharedArrayBuffer> buffer;
    if (!MaybeNew(isolate, size, mode).ToLocal(&buffer))
        detail::Failure::outOfMemory(isolate, "v8::SharedArrayBuffer::New");
    return buffer;
#endif
}

MaybeLocal<SharedArrayBuffer> SharedArrayBuffer::MaybeNew(Isolate* isolate, size_t size, BackingStoreInitializationMode mode)
{
    if (isolate->GetCurrentContext().IsEmpty())
        return {};
    return New(isolate, NewBackingStore(isolate, size, mode, BackingStoreOnFailureMode::kReturnNull));
}

Local<SharedArrayBuffer> SharedArrayBuffer::New(Isolate* isolate, void* data, size_t size, ArrayBufferCreationMode mode)
{
    return wrapAllocation<SharedArrayBuffer>(isolate, isolate->arrayBufferAllocator(), data, size, mode);
}

Local<ArrayBuffer> ArrayBuffer::New(Isolate* isolate, std::shared_ptr<BackingStore> store)
{
    if (!store || store->IsShared())
        return {};
    return detail::evaluateLocal<ArrayBuffer>(isolate->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               auto* buffer = Escargot::ArrayBufferObjectRef::create(state);
               buffer->attachBuffer(store->escargotBackingStore());
               return buffer;
           })
        .FromMaybe({});
}

Local<SharedArrayBuffer> SharedArrayBuffer::New(Isolate* isolate, std::shared_ptr<BackingStore> store)
{
#if defined(ENABLE_THREADING)
    if (!store || !store->IsShared())
        return {};
    return detail::evaluateLocal<SharedArrayBuffer>(isolate->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               auto* backing = Escargot::BackingStoreRef::createSharedBackingStore(store->escargotBackingStore());
               return Escargot::SharedArrayBufferObjectRef::create(state, backing);
           })
        .FromMaybe({});
#else
    return {};
#endif
}

size_t ArrayBuffer::ByteLength() const { return escargotBuffer()->byteLength(); }
size_t ArrayBuffer::MaxByteLength() const { return V8Operations::maxByteLength(escargotBuffer()); }
void* ArrayBuffer::Data() const { return escargotBuffer()->rawBuffer(); }
bool ArrayBuffer::IsExternal() const { return V8Operations::isExternal(escargotBuffer()); }

bool ArrayBuffer::WasDetached() const
{
    return IsArrayBuffer() && escargotValue()->asArrayBufferObject()->isDetachedBuffer();
}

bool ArrayBuffer::IsResizableByUserJavaScript() const
{
    if (IsArrayBuffer())
        return escargotValue()->asArrayBufferObject()->isResizable();
    auto store = escargotBuffer()->backingStore();
    return store.hasValue() && V8Operations::isResizable(store.value());
}

std::shared_ptr<BackingStore> ArrayBuffer::GetBackingStore() const
{
    auto store = escargotBuffer()->backingStore();
    if (store.hasValue())
        return std::make_shared<BackingStore>(store.value());
    // A detached buffer must not expose the platform's malloc(0) pointer.
    return NewBackingStore(nullptr, 0, BackingStore::EmptyDeleter, nullptr);
}

ArrayBuffer::Contents ArrayBuffer::GetContents() const
{
    Contents result;
    result.m_byteLength = ByteLength();
    result.m_deleter = [](void*, size_t, void* owner) {
        delete static_cast<std::shared_ptr<BackingStore>*>(owner);
    };
    result.m_allocationLength = WasDetached() ? 0 : MaxByteLength();
    if (auto* bytes = Data())
        result.m_data = bytes;
    return result;
}

ArrayBuffer::Contents ArrayBuffer::Externalize()
{
    if (IsExternal())
        return {};
    auto contents = GetContents();
    contents.m_owner = new std::shared_ptr<BackingStore>(GetBackingStore());
    V8Operations::markExternal(escargotBuffer());
    return contents;
}

void ArrayBuffer::Externalize(const std::shared_ptr<BackingStore>& store)
{
    if (store && store->Data() == Data() && store->IsShared() == IsSharedArrayBuffer())
        V8Operations::markExternal(escargotBuffer());
}

bool ArrayBuffer::IsDetachable() const
{
#if defined(ENABLE_WASM)
    if (V8Operations::isWasmMemoryBuffer(escargotBuffer()))
        return false;
#endif
    return !IsSharedArrayBuffer();
}

void ArrayBuffer::SetDetachKey(Local<Value> key)
{
    if (IsDetachable()) {
        V8Operations::setDetachKey(escargotValue()->asArrayBufferObject(),
                                   key.IsEmpty() ? Escargot::ValueRef::createUndefined() : key->escargotValue());
    }
}

Maybe<bool> ArrayBuffer::Detach(Local<Value> key)
{
    if (!IsDetachable())
        return Just(false);
    return detail::evaluateBoolean(owner()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
        V8Operations::detach(state, escargotValue()->asArrayBufferObject(),
                             key.IsEmpty() ? Escargot::ValueRef::createUndefined() : key->escargotValue());
        return true;
    });
}

void ArrayBuffer::Detach()
{
    Detach({});
}

ArrayBufferView::ArrayBufferView(Escargot::ArrayBufferViewRef* value)
    : Object(value)
{
}

Data* ArrayBufferView::clone() const
{
    return new ArrayBufferView(escargotValue()->asArrayBufferView());
}

Local<ArrayBuffer> ArrayBufferView::Buffer() const
{
    if (auto* buffer = escargotValue()->asArrayBufferView()->buffer())
        return owner()->wrapValue(buffer).As<ArrayBuffer>();
    return {};
}

size_t ArrayBufferView::ByteOffset() const
{
    return V8Operations::viewOffset(escargotValue()->asArrayBufferView());
}

MemorySpan<uint8_t> ArrayBufferView::GetContents(MemorySpan<uint8_t>)
{
    // Escargot views always use the backing store, even for short arrays.
    auto* view = escargotValue()->asArrayBufferView();
    return { view->rawBuffer(), view->byteLength() };
}

size_t ArrayBufferView::ByteLength() const
{
    return escargotValue()->asArrayBufferView()->byteLength();
}

size_t ArrayBufferView::CopyContents(void* destination, size_t byteLength) const
{
    auto* view = escargotValue()->asArrayBufferView();
    size_t count = std::min(byteLength, view->byteLength());
    if (count != 0)
        std::memcpy(destination, view->rawBuffer(), count);
    return count;
}

TypedArray::TypedArray(Escargot::ArrayBufferViewRef* value)
    : ArrayBufferView(value)
{
}

Data* TypedArray::clone() const
{
    return new TypedArray(escargotValue()->asArrayBufferView());
}

size_t TypedArray::Length() const
{
    return escargotValue()->asArrayBufferView()->arrayLength();
}

#define ESCARGOT_V8_DEFINE_TYPED_ARRAY(Name, EscargotName, Element)                        \
    Name::Name(Escargot::EscargotName##Ref* value)                                         \
        : TypedArray(value)                                                                \
    {                                                                                      \
    }                                                                                      \
    Data* Name::clone() const                                                              \
    {                                                                                      \
        return new Name(escargotValue()->as##EscargotName());                              \
    }                                                                                      \
    Local<Name> Name::New(Local<ArrayBuffer> buffer, size_t byteOffset,                    \
                          size_t length)                                                   \
    {                                                                                      \
        if (buffer.IsEmpty() || buffer->WasDetached() || byteOffset > buffer->ByteLength() \
            || byteOffset % sizeof(Element) != 0                                           \
            || length > (buffer->ByteLength() - byteOffset) / sizeof(Element)) {           \
            return {};                                                                     \
        }                                                                                  \
        Isolate* isolate = buffer->GetIsolate();                                           \
        Local<Context> context = isolate->GetCurrentContext();                             \
        if (context.IsEmpty()) {                                                           \
            return {};                                                                     \
        }                                                                                  \
        auto result = Escargot::Evaluator::executeWithDeferredSource(                      \
            context->escargotContext(),                                                    \
            [](Escargot::ExecutionStateRef* state,                                         \
               Escargot::ArrayBufferRef* backing, size_t offset,                           \
               size_t count) -> Escargot::ValueRef* {                                      \
                auto* view = Escargot::EscargotName##Ref::create(state);                   \
                view->setBuffer(backing, offset, count * sizeof(Element), count);          \
                return view;                                                               \
            },                                                                             \
            buffer->escargotBuffer(), byteOffset, length);                                 \
        if (!result.isSuccessful()) {                                                      \
            isolate->setException(result);                                                 \
            return {};                                                                     \
        }                                                                                  \
        return isolate->makeLocal<Name>(result.result->as##EscargotName());                \
    }
ESCARGOT_V8_TYPED_ARRAY_LIST(ESCARGOT_V8_DEFINE_TYPED_ARRAY)
#undef ESCARGOT_V8_DEFINE_TYPED_ARRAY

DataView::DataView(Escargot::DataViewObjectRef* value)
    : ArrayBufferView(value)
{
}

Data* DataView::clone() const
{
    return new DataView(escargotValue()->asDataViewObject());
}

Local<DataView> DataView::New(Local<ArrayBuffer> buffer, size_t byteOffset,
                              size_t byteLength)
{
    if (buffer.IsEmpty() || buffer->WasDetached() || byteOffset > buffer->ByteLength()
        || byteLength > buffer->ByteLength() - byteOffset) {
        return {};
    }
    Isolate* isolate = buffer->GetIsolate();
    Local<Context> context = isolate->GetCurrentContext();
    if (context.IsEmpty()) {
        return {};
    }
    auto result = Escargot::Evaluator::executeWithDeferredSource(
        context->escargotContext(),
        [](Escargot::ExecutionStateRef* state,
           Escargot::ArrayBufferRef* backing, size_t offset,
           size_t length) -> Escargot::ValueRef* {
            auto* view = Escargot::DataViewObjectRef::create(state);
            view->setBuffer(backing, offset, length);
            return view;
        },
        buffer->escargotBuffer(), byteOffset, byteLength);
    if (!result.isSuccessful()) {
        isolate->setException(result);
        return {};
    }
    return isolate->makeLocal<DataView>(result.result->asDataViewObject());
}

} // namespace v8
