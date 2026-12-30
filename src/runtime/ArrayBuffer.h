/*
 * Copyright (c) 2021-present Samsung Electronics Co., Ltd
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301
 *  USA
 */

#ifndef __EscargotArrayBuffer__
#define __EscargotArrayBuffer__

#include "runtime/Context.h"
#include "runtime/BackingStore.h"
#include "heap/Heap.h"

namespace Escargot {

enum class TypedArrayType : unsigned {
    Int8 = 0,
    Int16,
    Int32,
    Uint8,
    Uint16,
    Uint32,
    Uint8Clamped,
    Float16,
    Float32,
    Float64,
    BigInt64,
    BigUint64
};

class ArrayBuffer : public DerivedObject, public BufferAddressObserverManager<ArrayBuffer> {
    friend int getValidValueInArrayBufferObject(void* ptr, GC_mark_pair* arr);

public:
    static const uint64_t maxArrayBufferSize = 210000000;

    explicit ArrayBuffer(ExecutionState& state, Object* proto)
        : DerivedObject(state, proto, ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER)
        , BufferAddressObserverManager<ArrayBuffer>()
        , m_isResizable(false)
    {
    }

    virtual bool isArrayBuffer() const override
    {
        return true;
    }

    // pure virtual function to ensure that ArrayBuffer instance never created
    // all these pure virtual functions guarantee thread-safe operations
    virtual void fillData(const uint8_t* newData, size_t length) = 0;
    virtual Value getValueFromBuffer(ExecutionState& state, size_t byteindex, TypedArrayType type, bool isLittleEndian = true) = 0;
    virtual void setValueInBuffer(ExecutionState& state, size_t byteindex, TypedArrayType type, const Value& val, bool isLittleEndian = true) = 0;

    Optional<BackingStore*> backingStore()
    {
        return m_backingStore;
    }

    ALWAYS_INLINE uint8_t* data()
    {
        if (LIKELY(m_backingStore)) {
            return reinterpret_cast<uint8_t*>(m_backingStore->data());
        }
        return nullptr;
    }

    ALWAYS_INLINE size_t byteLength()
    {
        if (LIKELY(m_backingStore.hasValue())) {
            return m_backingStore->byteLength();
        }
        return 0;
    }

    ALWAYS_INLINE size_t maxByteLength()
    {
        ASSERT(m_backingStore && m_backingStore->isResizable());
        return m_backingStore->maxByteLength();
    }

    ALWAYS_INLINE bool isDetachedBuffer()
    {
        return !m_backingStore.hasValue();
    }

    // https://tc39.es/ecma262/#sec-isfixedlengtharraybuffer
    ALWAYS_INLINE bool isFixedLengthArrayBuffer() const
    {
        return !isResizableArrayBuffer();
    }
    ALWAYS_INLINE bool isResizableArrayBuffer() const
    {
        return m_isResizable;
    }

#if defined(ESCARGOT_V8_COMPAT)
    bool isExternal() { return hasExtendedExtraData() && extendedExtraData()->m_isExternalArrayBuffer; }
    void markExternal() { ensureExtendedExtraData()->m_isExternalArrayBuffer = true; }

#if defined(ENABLE_WASM)
    bool isWasmMemoryBuffer() { return hasExtendedExtraData() && extendedExtraData()->m_isWasmMemoryBuffer; }

    void setWasmMemoryOwner(Object* owner)
    {
        // A reachable buffer keeps the Walrus memory alive. A non-undefined
        // detach key also prevents transfers through JavaScript.
        auto* data = ensureExtendedExtraData();
        data->m_isWasmMemoryBuffer = true;
        data->m_arrayBufferDetachKey = owner;
    }
#endif

    size_t maxByteLengthForEmbedder()
    {
        if (isDetachedBuffer()) {
            return hasExtendedExtraData() ? extendedExtraData()->m_detachedMaxByteLength : 0;
        }
        return isResizableArrayBuffer() ? maxByteLength() : byteLength();
    }

    void setDetachKey(const Value& key)
    {
        if (!key.isUndefined() || hasExtendedExtraData()) {
            ensureExtendedExtraData()->m_arrayBufferDetachKey = key;
        }
    }

    void checkDetachKey(ExecutionState& state, const Value& key)
    {
        const Value expected = hasExtendedExtraData() ? extendedExtraData()->m_arrayBufferDetachKey : Value();
        if (UNLIKELY(!expected.equalsTo(state, key))) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "ArrayBuffer detach key mismatch");
        }
    }
#endif

    void checkTransfer(ExecutionState& state)
    {
        throwTypeErrorIfDetached(state);
#if defined(ESCARGOT_V8_COMPAT)
        checkDetachKey(state, Value());
#endif
    }

    ALWAYS_INLINE void throwTypeErrorIfDetached(ExecutionState& state)
    {
        if (UNLIKELY(isDetachedBuffer())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().TypedArray.string(), true, state.context()->staticStrings().constructor.string(), ErrorObject::Messages::GlobalObject_DetachedBuffer);
        }
    }

    void* operator new(size_t size) = delete;
    void* operator new[](size_t size) = delete;

protected:
    static void backingStoreObserver(Object* from, void* newAddress, size_t newByteLength)
    {
        reinterpret_cast<ArrayBuffer*>(from)->bufferUpdated(newAddress, newByteLength);
    }

    void updateBackingStore(Optional<BackingStore*> bs)
    {
        if (m_backingStore) {
            m_backingStore->removeObserver(this, backingStoreObserver);
        }
        m_backingStore = bs;
        if (m_backingStore) {
            m_backingStore->addObserver(this, backingStoreObserver);
            bufferUpdated(m_backingStore->data(), m_backingStore->byteLength());
            m_isResizable = m_backingStore->isResizable();
        } else {
            bufferUpdated(nullptr, 0);
            // no m_isResizable update here
        }
    }

    // We needs m_isResizable because
    // IsResizableArrayBuffer ( arrayBuffer )
    // 1. Assert: Type(arrayBuffer) is Object and arrayBuffer has an
    //    [[ArrayBufferData]] internal slot.
    // 2. If buffer has an [[ArrayBufferMaxByteLength]] internal slot, return true.
    // 3. Return false.

    bool m_isResizable;
    CompressibleHeapPointer<BackingStore> m_backingStore;
};

class ArrayBufferView : public DerivedObject {
    enum class LengthMode : uint8_t { Fixed,
                                      Tracking,
                                      SharedTracking };

public:
    explicit ArrayBufferView(ExecutionState& state, Object* proto)
        : DerivedObject(state, proto, ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER)
        , m_buffer(nullptr)
        , m_cachedRawBufferAddress(nullptr)
        , m_byteLength(0)
        , m_byteOffset(0)
        , m_arrayLength(0)
        , m_originalByteLength(0)
        , m_originalByteOffset(0)
        , m_lengthMode(LengthMode::Fixed)
        , m_wasResetByInvalidByteLength(false)
    {
    }

protected:
    ArrayBufferView()
        : DerivedObject()
        , m_buffer(nullptr)
        , m_cachedRawBufferAddress(nullptr)
        , m_byteLength(0)
        , m_byteOffset(0)
        , m_arrayLength(0)
        , m_originalByteLength(0)
        , m_originalByteOffset(0)
        , m_lengthMode(LengthMode::Fixed)
        , m_wasResetByInvalidByteLength(false)
    {
    }

public:
    ALWAYS_INLINE ArrayBuffer* buffer() { return m_buffer; }
    ALWAYS_INLINE size_t byteLength()
    {
#if defined(ENABLE_THREADING)
        if (UNLIKELY(m_lengthMode == LengthMode::SharedTracking)) {
            size_t size = elementSize();
            return sharedElementCount(size) * size;
        }
#endif
        return m_byteLength;
    }
    ALWAYS_INLINE size_t byteOffset() { return m_byteOffset; }
    ALWAYS_INLINE size_t arrayLength()
    {
#if defined(ENABLE_THREADING)
        if (UNLIKELY(m_lengthMode == LengthMode::SharedTracking)) {
            return sharedElementCount(elementSize());
        }
#endif
        return m_arrayLength;
    }
    ALWAYS_INLINE uint8_t* rawBuffer()
    {
        return m_cachedRawBufferAddress;
    }
    ALWAYS_INLINE bool wasResetByInvalidByteLength()
    {
        return m_wasResetByInvalidByteLength;
    }
    ALWAYS_INLINE bool isOutOfBounds()
    {
        return !m_buffer || m_buffer->isDetachedBuffer() || m_wasResetByInvalidByteLength;
    }
    ALWAYS_INLINE size_t originalByteLength() { return m_originalByteLength; }
    ALWAYS_INLINE size_t originalByteOffset() { return m_originalByteOffset; }

    ALWAYS_INLINE void setBuffer(Optional<ArrayBuffer*> bo, size_t byteOffset, size_t byteLength, size_t arrayLength, bool isAuto = false)
    {
        if (m_buffer) {
            m_buffer->removeObserver(this, arrayBufferObserver);
        }

        m_buffer = bo;
        m_wasResetByInvalidByteLength = false;
        m_originalByteOffset = m_byteOffset = byteOffset;
        m_originalByteLength = m_byteLength = byteLength;
        m_arrayLength = arrayLength;
        m_lengthMode = isAuto ? LengthMode::Tracking : LengthMode::Fixed;
#if defined(ENABLE_THREADING)
        if (isAuto && bo && bo->isSharedArrayBufferObject()) {
            m_lengthMode = LengthMode::SharedTracking;
        }
#endif

        updateBufferCallback((m_buffer && m_buffer->data()) ? m_buffer->data() : nullptr);

        if (m_buffer) {
            m_buffer->addObserver(this, arrayBufferObserver);
        }
    }

    virtual bool isArrayBufferView() const override
    {
        return true;
    }

    virtual size_t elementSize()
    {
        return 1;
    }

    bool isAuto() const
    {
        return m_lengthMode != LengthMode::Fixed;
    }

    void* operator new(size_t size)
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        ASSERT(size == sizeof(ArrayBufferView));
        if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::ArrayBufferView))) {
            GC_word bitmap[(sizeof(ArrayBufferView) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
            fillCompressedGCDescriptor(bitmap);
            GC_set_bit(bitmap, offsetof(ArrayBufferView, m_buffer) / 4);
            Heap::initializeCompressedType(Heap::CompressedType::ArrayBufferView, size, bitmap, sizeof(ArrayBufferView) / 4);
        }
        return Heap::mallocCompressed(Heap::CompressedType::ArrayBufferView, size);
#else
        static MAY_THREAD_LOCAL bool typeInited = false;
        static MAY_THREAD_LOCAL GC_descr descr;
        if (!typeInited) {
            GC_word obj_bitmap[GC_BITMAP_SIZE(ArrayBufferView)] = { 0 };
            Object::fillGCDescriptor(obj_bitmap);
            GC_set_bit(obj_bitmap, GC_WORD_OFFSET(ArrayBufferView, m_buffer));
            descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(ArrayBufferView));
            typeInited = true;
        }
        return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
    }
    void* operator new[](size_t size) = delete;

protected:
    virtual void updateBufferCallback(void* bufferStartAddress)
    {
        m_cachedRawBufferAddress = bufferStartAddress ? static_cast<uint8_t*>(bufferStartAddress) + m_byteOffset : nullptr;
    }

private:
#if defined(ENABLE_THREADING)
    // Each wrapper observes its own backing store, but another wrapper can
    // grow the same shared data block without notifying this view.
    size_t sharedElementCount(size_t size)
    {
        size_t length = m_buffer->byteLength();
        return length > m_byteOffset ? (length - m_byteOffset) / size : 0;
    }
#endif

    static void arrayBufferObserver(Object* from, void* newAddress, size_t newByteLength)
    {
        ArrayBufferView* self = reinterpret_cast<ArrayBufferView*>(from);

        self->m_wasResetByInvalidByteLength = false;

        bool reset = self->isAuto() ? newByteLength < self->m_originalByteOffset : self->m_originalByteOffset + self->m_originalByteLength > newByteLength;
        if (reset) {
            // reset to 0
            self->m_arrayLength = self->m_byteLength = self->m_byteOffset = 0;
            newAddress = nullptr;
            self->m_wasResetByInvalidByteLength = true;
        } else if (self->isAuto()) {
            // auto mode within boundary
            self->m_byteOffset = self->m_originalByteOffset;
            if (newByteLength > self->m_byteOffset) {
                self->m_byteLength = ((newByteLength - self->m_byteOffset) / self->elementSize()) * self->elementSize();
            } else {
                self->m_byteLength = 0;
            }
            ASSERT(self->elementSize());
            self->m_arrayLength = self->m_byteLength / self->elementSize();
        } else if (self->buffer()->isResizableArrayBuffer() && newByteLength >= self->m_originalByteOffset + self->m_originalByteLength) {
            // reset to original size if possible
            self->m_byteOffset = self->m_originalByteOffset;
            self->m_byteLength = self->m_originalByteLength;
            self->m_arrayLength = self->m_byteLength / self->elementSize();
        }

        if (!newByteLength) {
            newAddress = nullptr;
        }

        self->updateBufferCallback(newAddress);
    }

    CompressibleHeapPointer<ArrayBuffer> m_buffer;

    uint8_t* m_cachedRawBufferAddress;
    size_t m_byteLength;
    size_t m_byteOffset;
    size_t m_arrayLength;
    size_t m_originalByteLength;
    size_t m_originalByteOffset;
    LengthMode m_lengthMode;
    bool m_wasResetByInvalidByteLength;
};

} // namespace Escargot

#endif
