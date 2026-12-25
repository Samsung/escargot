/*
 * Copyright (c) 2019-present Samsung Electronics Co., Ltd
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

#ifndef __EscargotCompressibleString__
#define __EscargotCompressibleString__

#if defined(ENABLE_COMPRESSIBLE_STRING)

#include "runtime/String.h"
#include "runtime/CompressibleHeapPointer.h"

namespace Escargot {

class VMInstance;

class CompressibleString : public String {
    friend class VMInstance;
    friend class String;
    friend class ScriptSource;

public:
    // 8bit string constructor
    CompressibleString(VMInstance* instance, const char* str, size_t len);
    CompressibleString(VMInstance* instance, const LChar* str, size_t len);

    // 16bit string constructor
    CompressibleString(VMInstance* instance, const char16_t* str, size_t len);

    // from already allocated buffer
    CompressibleString(VMInstance* instance, void* buffer, size_t stringLength, bool is8bit);

    virtual bool isCompressibleString() override
    {
        return true;
    }

    virtual UTF16StringData toUTF16StringData() const override;
    virtual UTF8StringData toUTF8StringData() const override;
    virtual UTF8StringDataNonGCStd toNonGCUTF8StringData(int options = StringWriteOption::NoOptions) const override;

    virtual StringBufferAccessData bufferAccessDataSpecialImpl() override;
    virtual StringBufferAccessData bufferAccessDataSpecialImplForRange(size_t start, size_t length) override;

    bool isCompressed()
    {
        return m_isCompressed;
    }

    size_t refCount() const
    {
        return m_refCount;
    }

    void* operator new(size_t);
    void* operator new[](size_t) = delete;
    void operator delete[](void*) = delete;

    static void* allocateStringDataBuffer(size_t byteLength);
    static void deallocateStringDataBuffer(void* ptr, size_t byteLength);

    bool compress(int acceleration = 1);
    void decompress();

    bool isPartiallyDecompressed() const
    {
        return m_isPartiallyDecompressed;
    }

    void decompressRange(size_t start, size_t length);

private:
    CompressibleString(VMInstance* instance, size_t byteLength);
    CompressibleString(VMInstance* instance, std::string&& utf8);
    void releaseBuffer();
    CompressibleString(VMInstance* instance, void* buffer, size_t stringLength, bool is8bit, bool bufferIsOSAllocated);

    void initBufferAccessData(void* data, size_t len, bool is8bit, bool bufferIsOSAllocated);
    static bool shouldUseOSAllocator(size_t byteLength);
    static void* allocateOwnedStringDataBuffer(size_t byteLength);
    static void deallocateOwnedStringDataBuffer(void* ptr, size_t byteLength, bool bufferIsOSAllocated);

    size_t decomressedBufferSize()
    {
        if (isCompressed()) {
            return 0;
        } else {
            return m_bufferData.length * (m_bufferData.has8BitContent ? 1 : 2);
        }
    }

    template <typename StringType>
    NEVER_INLINE bool compressWorker(int acceleration);
    template <typename StringType>
    NEVER_INLINE void decompressWorker();
    template <typename StringType>
    NEVER_INLINE void decompressRangeWorker(size_t start, size_t length);
    void compressColdChunks(uint64_t currentTickCount, uint64_t idleInterval);

    bool m_isOwnerMayFreed;
    bool m_isCompressed;
    bool m_isPartiallyDecompressed;
    bool m_bufferIsOSAllocated;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    CompressibleHeapPointer<VMInstance> m_vmInstance;
#endif
    size_t m_refCount; // reference count representing the usage of this CompressibleString
#if !defined(ESCARGOT_USE_32BIT_IN_64BIT)
    VMInstance* m_vmInstance;
#endif
    uint64_t m_lastUsedTickcount;
    typedef std::vector<std::vector<char>> CompressedDataVector;
    // Network scripts can borrow their initial buffer from an owned string.
    // The first successful compression releases it. Later decodes use the
    // ordinary allocator and support discarding individual pages.
    Optional<std::string*> m_ownedUTF8;
    CompressedDataVector m_compressedData;
    std::vector<char> m_isChunkDecompressed;
    std::vector<uint64_t> m_chunkLastUsedTicks;
};
} // namespace Escargot

#endif // ENABLE_COMPRESSIBLE_STRING

#endif
