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

#if defined(ENABLE_COMPRESSIBLE_STRING)

#include "Escargot.h"
#include "CompressibleString.h"
#include "runtime/Context.h"
#include "runtime/VMInstance.h"
#include "lz4.h"
#if defined(ESCARGOT_STRING_COMPRESSION_ZSTD)
#include <zstd.h>
#endif
#include "util/OSMemory.h"

namespace Escargot {

#if defined(ESCARGOT_STRING_COMPRESSION_ZSTD)
// Lazy parsing and stack traces often only need a few characters. Keep
// each decoded range small, but large enough to discard whole OS pages.
static const size_t g_compressChunkSize = std::max<size_t>(16 * 1024, OSMemory::pageSize());
#else
constexpr static const size_t g_compressChunkSize = 65536;
static_assert(LZ4_COMPRESSBOUND(g_compressChunkSize) == 65809, "");
#endif

CompressibleString::CompressibleString(VMInstance* instance, size_t byteLength)
    : String()
    , m_isOwnerMayFreed(false)
    , m_isCompressed(false)
    , m_isPartiallyDecompressed(false)
    , m_bufferIsOSAllocated(false)
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    , m_vmInstance(instance)
#endif
    , m_refCount(0)
#if !defined(ESCARGOT_USE_32BIT_IN_64BIT)
    , m_vmInstance(instance)
#endif
    , m_lastUsedTickcount(fastTickCount())
    , m_isChunkDecompressed()
    , m_chunkLastUsedTicks()
{
    m_bufferData.hasSpecialImpl = true;

    if (instance->optimizeForSize()) {
        instance->collectGarbageForExternalAllocation(byteLength);
    }
    auto& v = instance->compressibleStrings();
    v.push_back(this);
    GC_REGISTER_FINALIZER_NO_ORDER(this, [](void* obj, void*) {
        CompressibleString* self = (CompressibleString*)obj;
        ASSERT(self->refCount() == 0);

        if (!self->isCompressed()) {
            self->releaseBuffer();
        }
        self->m_compressedData.~CompressedDataVector();
        self->m_isChunkDecompressed.~vector<char>();
        self->m_chunkLastUsedTicks.~vector<uint64_t>();

        if (!self->m_isOwnerMayFreed) {
            self->m_vmInstance->compressibleStringsUncomressedBufferSize() -= self->decomressedBufferSize();

            auto& v = self->m_vmInstance->compressibleStrings();
            auto it = std::find(v.begin(), v.end(), self);
            if (it != v.end()) {
                v.erase(it);
            }
        } }, nullptr, nullptr, nullptr);
}

CompressibleString::CompressibleString(VMInstance* instance, const char* str, size_t len)
    : CompressibleString(instance, len)
{
    char* buf = (char*)allocateOwnedStringDataBuffer(sizeof(char) * len);
    memcpy(buf, str, len);
    initBufferAccessData(buf, len, true, shouldUseOSAllocator(len));
}

CompressibleString::CompressibleString(VMInstance* instance, const LChar* str, size_t len)
    : CompressibleString(instance, len)
{
    char* buf = (char*)allocateOwnedStringDataBuffer(sizeof(char) * len);
    memcpy(buf, str, len);
    initBufferAccessData(buf, len, true, shouldUseOSAllocator(len));
}

CompressibleString::CompressibleString(VMInstance* instance, const char16_t* str, size_t len)
    : CompressibleString(instance, len * sizeof(char16_t))
{
    char* buf = (char*)allocateOwnedStringDataBuffer(sizeof(char) * len * 2);
    memcpy(buf, str, len * 2);
    initBufferAccessData(buf, len, false, shouldUseOSAllocator(len * 2));
}

CompressibleString::CompressibleString(VMInstance* instance, void* buffer, size_t stringLength, bool is8bit)
    : CompressibleString(instance, stringLength * (is8bit ? 1 : sizeof(char16_t)))
{
    initBufferAccessData(buffer, stringLength, is8bit, false);
}

CompressibleString::CompressibleString(VMInstance* instance, void* buffer, size_t stringLength, bool is8bit, bool bufferIsOSAllocated)
    : CompressibleString(instance, stringLength * (is8bit ? 1 : sizeof(char16_t)))
{
    initBufferAccessData(buffer, stringLength, is8bit, bufferIsOSAllocated);
}

CompressibleString::CompressibleString(VMInstance* instance, std::string&& utf8)
    : CompressibleString(instance, utf8.size())
{
    auto* owner = new std::string(std::move(utf8));
    m_ownedUTF8 = owner;
    initBufferAccessData(const_cast<char*>(owner->data()), owner->size(), true, false);
}

void CompressibleString::releaseBuffer()
{
    if (m_ownedUTF8) {
        delete m_ownedUTF8.value();
        m_ownedUTF8 = nullptr;
    } else {
        deallocateOwnedStringDataBuffer(const_cast<void*>(m_bufferData.buffer), m_bufferData.length * (m_bufferData.has8BitContent ? 1 : 2), m_bufferIsOSAllocated);
    }
}

void CompressibleString::initBufferAccessData(void* data, size_t len, bool is8bit, bool bufferIsOSAllocated)
{
    m_bufferData.has8BitContent = is8bit;
    m_bufferData.length = len;
    m_bufferData.buffer = data;
    m_bufferIsOSAllocated = bufferIsOSAllocated;

    m_vmInstance->compressibleStringsUncomressedBufferSize() += decomressedBufferSize();
    if (m_vmInstance->optimizeForSize()) {
        m_vmInstance->accountExternalAllocation(decomressedBufferSize());
    }
}

UTF8StringDataNonGCStd CompressibleString::toNonGCUTF8StringData(int options) const
{
    return bufferAccessData().toUTF8String<UTF8StringDataNonGCStd>();
}

UTF8StringData CompressibleString::toUTF8StringData() const
{
    return bufferAccessData().toUTF8String<UTF8StringData>();
}

UTF16StringData CompressibleString::toUTF16StringData() const
{
    auto data = bufferAccessData();
    if (data.has8BitContent) {
        UTF16StringData ret;
        ret.resizeWithUninitializedValues(data.length);
        for (size_t i = 0; i < data.length; i++) {
            ret[i] = data.uncheckedCharAtFor8Bit(i);
        }
        return ret;
    } else {
        return UTF16StringData(data.bufferAs16Bit, data.length);
    }
}

StringBufferAccessData CompressibleString::bufferAccessDataSpecialImpl()
{
    m_lastUsedTickcount = m_vmInstance->lastGCMarkStartTickCount();
    if (isCompressed() || m_isPartiallyDecompressed) {
        decompress();
    }

    // add refCount pointer to count its usage in StringBufferAccessData
    return StringBufferAccessData(m_bufferData.has8BitContent, m_bufferData.length, const_cast<void*>(m_bufferData.buffer), &m_refCount);
}

StringBufferAccessData CompressibleString::bufferAccessDataSpecialImplForRange(size_t start, size_t length)
{
    m_lastUsedTickcount = m_vmInstance->lastGCMarkStartTickCount();
    if (isCompressed() || m_isPartiallyDecompressed) {
        decompressRange(start, length);
    }

    // add refCount pointer to count its usage in StringBufferAccessData
    return StringBufferAccessData(m_bufferData.has8BitContent, m_bufferData.length, const_cast<void*>(m_bufferData.buffer), &m_refCount);
}

void* CompressibleString::allocateStringDataBuffer(size_t byteLength)
{
    return malloc(byteLength);
}

void CompressibleString::deallocateStringDataBuffer(void* ptr, size_t byteLength)
{
    free(ptr);
}

bool CompressibleString::shouldUseOSAllocator(size_t byteLength)
{
#if defined(OS_POSIX) || defined(OS_WINDOWS)
    return byteLength >= 65536;
#else
    return false;
#endif
}

void* CompressibleString::allocateOwnedStringDataBuffer(size_t byteLength)
{
    if (shouldUseOSAllocator(byteLength)) {
        return OSMemory::reserve(byteLength);
    }
    return malloc(byteLength);
}

void CompressibleString::deallocateOwnedStringDataBuffer(void* ptr, size_t byteLength, bool bufferIsOSAllocated)
{
    if (bufferIsOSAllocated) {
        OSMemory::release(ptr, byteLength);
    } else {
        free(ptr);
    }
}

bool CompressibleString::compress(int acceleration)
{
    ASSERT(!m_isCompressed);
    if (UNLIKELY(!m_bufferData.length || m_refCount > 0)) {
        return false;
    }

    bool has8Bit = m_bufferData.has8BitContent;
    if (has8Bit) {
        return compressWorker<LChar>(acceleration);
    } else {
        return compressWorker<char16_t>(acceleration);
    }
}

void CompressibleString::decompress()
{
    ASSERT(m_isCompressed || m_isPartiallyDecompressed);
    ASSERT(m_bufferData.length);

    bool has8Bit = m_bufferData.has8BitContent;
    if (has8Bit) {
        decompressWorker<LChar>();
    } else {
        decompressWorker<char16_t>();
    }
}

void CompressibleString::decompressRange(size_t start, size_t length)
{
    ASSERT(m_isCompressed || m_isPartiallyDecompressed);

    bool has8Bit = m_bufferData.has8BitContent;
    if (has8Bit) {
        decompressRangeWorker<LChar>(start, length);
    } else {
        decompressRangeWorker<char16_t>(start, length);
    }
}

static int stringCompressionBound(int sourceSize)
{
#if defined(ESCARGOT_STRING_COMPRESSION_ZSTD)
    size_t bound = ZSTD_compressBound(sourceSize);
    RELEASE_ASSERT(!ZSTD_isError(bound) && bound <= static_cast<size_t>(std::numeric_limits<int>::max()));
    return static_cast<int>(bound);
#else
    return LZ4::LZ4_compressBound(sourceSize);
#endif
}

static int compressStringChunk(const char* source, char* destination, int sourceSize, int capacity, int acceleration = 1)
{
#if defined(ESCARGOT_STRING_COMPRESSION_ZSTD)
    // Each chunk is independent, so range reads never need a preceding chunk
    // or a retained codec context/dictionary. Faster requests use level one.
    size_t result = ZSTD_compress(destination, capacity, source, sourceSize, acceleration > 1 ? 1 : 3);
    return ZSTD_isError(result) ? 0 : static_cast<int>(result);
#else
    return LZ4::LZ4_compress_fast(source, destination, sourceSize, capacity, acceleration);
#endif
}

static int decompressStringChunk(const char* source, char* destination, size_t sourceSize, int capacity)
{
#if defined(ESCARGOT_STRING_COMPRESSION_ZSTD)
    size_t result = ZSTD_decompress(destination, capacity, source, sourceSize);
    return ZSTD_isError(result) ? -1 : static_cast<int>(result);
#else
    return LZ4::LZ4_decompress_safe(source, destination, sourceSize, capacity);
#endif
}


void CompressibleString::compressColdChunks(uint64_t currentTickCount, uint64_t idleInterval)
{
    if (!m_isPartiallyDecompressed || m_refCount) {
        return;
    }

    if (!m_bufferIsOSAllocated) {
        return;
    }

    const size_t pageSize = OSMemory::pageSize();
    const size_t originByteLength = m_bufferData.length * (m_bufferData.has8BitContent ? 1 : 2);
    const uintptr_t bufferStart = reinterpret_cast<uintptr_t>(m_bufferData.buffer);
    std::unique_ptr<char[]> compBuffer;
    int lastBoundLength = 0;

    for (size_t chunkIndex = 0; chunkIndex < m_compressedData.size(); chunkIndex++) {
        if (!m_isChunkDecompressed[chunkIndex]
            || currentTickCount - m_chunkLastUsedTicks[chunkIndex] < idleInterval) {
            continue;
        }

        const size_t srcIndex = chunkIndex * g_compressChunkSize;
        const int srcSize = (int)std::min(g_compressChunkSize, originByteLength - srcIndex);
        const uintptr_t chunkStart = bufferStart + srcIndex;
        const uintptr_t chunkEnd = chunkStart + srcSize;
        const uintptr_t pageStart = ((chunkStart + pageSize - 1) / pageSize) * pageSize;
        const uintptr_t pageEnd = (chunkEnd / pageSize) * pageSize;
        if (pageStart >= pageEnd) {
            continue;
        }

        if (m_compressedData[chunkIndex].empty()) {
            const int boundLength = stringCompressionBound(srcSize);
            if (boundLength > lastBoundLength) {
                compBuffer.reset(new char[boundLength]);
                lastBoundLength = boundLength;
            }
            const int compressedLength = compressStringChunk(m_bufferData.bufferAs8Bit + srcIndex, compBuffer.get(), srcSize, boundLength);
            if (!compressedLength) {
                continue;
            }
            m_compressedData[chunkIndex].assign(compBuffer.get(), compBuffer.get() + compressedLength);
        }

        // Only discard pages entirely inside this chunk. The compressed copy
        // remains available to restore them on the next range access.
        if (OSMemory::discard(reinterpret_cast<void*>(pageStart), pageEnd - pageStart)) {
            m_isChunkDecompressed[chunkIndex] = false;
            m_chunkLastUsedTicks[chunkIndex] = 0;
        }
    }
}

template <typename StringType>
bool CompressibleString::compressWorker(int acceleration)
{
    ASSERT(!m_isCompressed && !m_refCount);
    ASSERT(m_bufferData.length > 0);

    if (m_isPartiallyDecompressed) {
        // A decoded chunk no longer needs its compressed copy while the raw
        // buffer is alive. Rebuild only those copies before dropping the raw
        // buffer so later range reads can still recover every chunk.
        const size_t originByteLength = m_bufferData.length * sizeof(StringType);
        std::unique_ptr<char[]> compBuffer;
        int lastBoundLength = 0;
        for (size_t chunkIndex = 0; chunkIndex < m_compressedData.size(); chunkIndex++) {
            if (!m_isChunkDecompressed[chunkIndex] || !m_compressedData[chunkIndex].empty()) {
                continue;
            }

            const size_t srcIndex = chunkIndex * g_compressChunkSize;
            const int srcSize = (int)std::min(g_compressChunkSize, originByteLength - srcIndex);
            const int boundLength = stringCompressionBound(srcSize);
            if (boundLength > lastBoundLength) {
                compBuffer.reset(new char[boundLength]);
                lastBoundLength = boundLength;
            }

            const int compressedLength = compressStringChunk(m_bufferData.bufferAs8Bit + srcIndex, compBuffer.get(), srcSize, boundLength);
            if (!compressedLength) {
                return false;
            }
            m_compressedData[chunkIndex].assign(compBuffer.get(), compBuffer.get() + compressedLength);
        }

        m_vmInstance->compressibleStringsUncomressedBufferSize() -= decomressedBufferSize();

        releaseBuffer();

        m_bufferData.bufferAs8Bit = nullptr;
        m_bufferIsOSAllocated = false;
        m_isChunkDecompressed.clear();
        m_isChunkDecompressed.shrink_to_fit();
        m_chunkLastUsedTicks.clear();
        m_chunkLastUsedTicks.shrink_to_fit();
        m_isPartiallyDecompressed = false;
        m_isCompressed = true;
        return true;
    }

    size_t originByteLength = m_bufferData.length * sizeof(StringType);
    int lastBoundLength = 0;
    std::unique_ptr<char[]> compBuffer;
    for (size_t srcIndex = 0; srcIndex < originByteLength; srcIndex += g_compressChunkSize) {
        int srcSize = (int)std::min(g_compressChunkSize, originByteLength - srcIndex);
        int boundLength = stringCompressionBound(srcSize);
        if (boundLength > lastBoundLength) {
            compBuffer.reset(new char[boundLength]);
            lastBoundLength = boundLength;
        }

        int compressedLength = compressStringChunk(m_bufferData.bufferAs8Bit + srcIndex, (char*)compBuffer.get(), srcSize, boundLength, acceleration);
        if (!compressedLength) {
            // compression fail
            return false;
        }

        ASSERT(compressedLength > 0);
        m_compressedData.push_back(std::vector<char>(compBuffer.get(), compBuffer.get() + compressedLength));
    }

    m_vmInstance->compressibleStringsUncomressedBufferSize() -= decomressedBufferSize();

    // immediately free the original string after compression when there is no reference on stack
    releaseBuffer();

    m_bufferData.bufferAs8Bit = nullptr;
    m_bufferIsOSAllocated = false;
    m_isCompressed = true;

    /*
    size_t compressedSize = 0;
    for (size_t i = 0; i < m_compressedData.size(); i ++) {
        compressedSize += m_compressedData[i].size();
    }
    ESCARGOT_LOG_INFO("CompressibleString::compressWorker %fKB -> %fKB\n", originByteLength / 1024.f, compressedSize / 1024.f);
    */

    return true;
}

template <typename StringType>
void CompressibleString::decompressWorker()
{
    ASSERT(m_isCompressed || m_isPartiallyDecompressed);

    size_t originByteLength = m_bufferData.length * sizeof(StringType);

    char* dstBuffer = nullptr;
    if (m_isCompressed) {
        dstBuffer = (char*)allocateOwnedStringDataBuffer(originByteLength);
        m_isChunkDecompressed.resize(m_compressedData.size(), 0);
        m_chunkLastUsedTicks.resize(m_compressedData.size(), 0);
    } else {
        dstBuffer = const_cast<char*>(m_bufferData.bufferAs8Bit);
    }

    for (size_t chunkIndex = 0; chunkIndex < m_compressedData.size(); chunkIndex++) {
        if (!m_isChunkDecompressed[chunkIndex]) {
            size_t srcIndex = chunkIndex * g_compressChunkSize;
            int srcSize = (int)std::min(g_compressChunkSize, originByteLength - srcIndex);

            int decompressedLength = decompressStringChunk(m_compressedData[chunkIndex].data(), dstBuffer + srcIndex, m_compressedData[chunkIndex].size(), srcSize);
            if (decompressedLength != srcSize) {
                // decompress fail
                RELEASE_ASSERT_NOT_REACHED();
            }
            m_isChunkDecompressed[chunkIndex] = true;
            if (m_vmInstance->optimizeForSize()) {
                m_vmInstance->accountExternalAllocation(srcSize);
            }
        }
    }

    CompressedDataVector().swap(m_compressedData);
    m_isChunkDecompressed.clear();
    m_isChunkDecompressed.shrink_to_fit();
    m_chunkLastUsedTicks.clear();
    m_chunkLastUsedTicks.shrink_to_fit();

    if (m_isCompressed) {
        m_bufferData.bufferAs8Bit = const_cast<const char*>(dstBuffer);
        m_bufferIsOSAllocated = shouldUseOSAllocator(originByteLength);
        m_isCompressed = false;
        m_vmInstance->compressibleStringsUncomressedBufferSize() += decomressedBufferSize();
    }
    m_isPartiallyDecompressed = false;
}

template <typename StringType>
void CompressibleString::decompressRangeWorker(size_t start, size_t length)
{
    ASSERT(m_isCompressed || m_isPartiallyDecompressed);

    size_t originByteLength = m_bufferData.length * sizeof(StringType);

    if (m_isCompressed) {
        char* dstBuffer = (char*)allocateOwnedStringDataBuffer(originByteLength);
        m_bufferData.bufferAs8Bit = dstBuffer;
        m_bufferIsOSAllocated = shouldUseOSAllocator(originByteLength);
        m_isChunkDecompressed.resize(m_compressedData.size(), 0);
        m_chunkLastUsedTicks.resize(m_compressedData.size(), 0);
        m_isPartiallyDecompressed = true;
        m_isCompressed = false;
        m_vmInstance->compressibleStringsUncomressedBufferSize() += decomressedBufferSize();
    }

    size_t startByte = start * sizeof(StringType);
    size_t endByte = (start + length) * sizeof(StringType);
    size_t startChunk = startByte / g_compressChunkSize;
    size_t endChunk = length > 0 ? ((endByte - 1) / g_compressChunkSize) : startChunk;

    char* dstBuffer = const_cast<char*>(m_bufferData.bufferAs8Bit);
    const uint64_t currentTickCount = fastTickCount();

    for (size_t chunkIndex = startChunk; chunkIndex <= endChunk && chunkIndex < m_compressedData.size(); chunkIndex++) {
        if (!m_isChunkDecompressed[chunkIndex]) {
            size_t srcIndex = chunkIndex * g_compressChunkSize;
            int srcSize = (int)std::min(g_compressChunkSize, originByteLength - srcIndex);

            int decompressedLength = decompressStringChunk(m_compressedData[chunkIndex].data(), dstBuffer + srcIndex, m_compressedData[chunkIndex].size(), srcSize);
            if (decompressedLength != srcSize) {
                // decompress fail
                RELEASE_ASSERT_NOT_REACHED();
            }
            m_isChunkDecompressed[chunkIndex] = true;
            if (m_vmInstance->optimizeForSize()) {
                m_vmInstance->accountExternalAllocation(srcSize);
            }
            std::vector<char>().swap(m_compressedData[chunkIndex]);
        }
        m_chunkLastUsedTicks[chunkIndex] = currentTickCount;
    }
}
} // namespace Escargot

#endif // ENABLE_COMPRESSIBLE_STRING
