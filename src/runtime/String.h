/*
 * Copyright (c) 2016-present Samsung Electronics Co., Ltd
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

#ifndef __EscargotString__
#define __EscargotString__

#include "runtime/PointerValue.h"
#include "runtime/ThreadLocal.h"
#include "util/BasicString.h"
#include "util/Vector.h"
#include <string>

namespace Escargot {
// A type to hold a single Latin-1 character.
typedef unsigned char LChar;

typedef BasicString<char, GCUtil::gc_malloc_atomic_allocator<char>> ASCIIStringData;
typedef BasicString<LChar, GCUtil::gc_malloc_atomic_allocator<LChar>> Latin1StringData;
typedef BasicString<char, GCUtil::gc_malloc_atomic_allocator<char>> UTF8StringData;
typedef BasicString<char16_t, GCUtil::gc_malloc_atomic_allocator<char16_t>> UTF16StringData;
typedef BasicString<char32_t, GCUtil::gc_malloc_atomic_allocator<char32_t>> UTF32StringData;
typedef Vector<String*, GCUtil::gc_malloc_allocator<String*>> StringVector;

typedef std::basic_string<char, std::char_traits<char>> ASCIIStringDataNonGCStd;
typedef std::basic_string<LChar, std::char_traits<LChar>> Latin1StringDataNonGCStd;
typedef std::basic_string<char, std::char_traits<char>> UTF8StringDataNonGCStd;
typedef std::basic_string<char16_t, std::char_traits<char16_t>> UTF16StringDataNonGCStd;
typedef std::basic_string<char32_t, std::char_traits<char32_t>> UTF32StringDataNonGCStd;

std::vector<std::string> split(const std::string& s, char seperator);
std::vector<std::string> split(const std::string& s, const std::string& seperator);
std::string pad(char ch, unsigned min, const std::string& s);

bool isASCIIAlpha(char ch);
bool isASCIIDigit(char ch);
bool isASCIIAlphanumeric(char ch);
bool isASCIIWhitespace(char character);
bool isASCIILower(char ch);
bool isASCIIUpper(char ch);
char toASCIILower(char ch);
char toASCIIUpper(char ch);
bool isAllSpecialCharacters(const std::string& s, bool (*fn)(char));

ALWAYS_INLINE int parseDigit(char16_t c, int radix)
{
    int digit = -1;

    if (c >= '0' && c <= '9')
        digit = c - '0';
    else if (c >= 'A' && c <= 'Z')
        digit = c - 'A' + 10;
    else if (c >= 'a' && c <= 'z')
        digit = c - 'a' + 10;

    if (digit >= radix)
        return -1;

    return digit;
}

bool isAllASCII(const char* buf, const size_t len);
bool isAllASCII(const char16_t* buf, const size_t len);
bool isAllLatin1(const char16_t* buf, const size_t len);
bool isAllASCIIAlphanumeric(const LChar* buf, const size_t len);
bool isIndexString(String* str);
char32_t readUTF8Sequence(const char*& sequence, bool& valid, int& charlen, size_t remainingLength = SIZE_MAX);
UTF16StringData utf8StringToUTF16String(const char* buf, const size_t len);
UTF8StringData utf16StringToUTF8String(const char16_t* buf, const size_t len);
ASCIIStringData utf16StringToASCIIString(const char16_t* buf, const size_t len);
ASCIIStringDataNonGCStd dtoa(double number);
size_t utf32ToUtf8(char32_t uc, char* UTF8);
size_t utf32ToUtf16(char32_t i, char16_t* u);
bool isWellFormed(const char16_t*& utf16, const char16_t* bufferEnd);
std::pair<char, char> charToHexCode(char c, bool useCapitals);
// https://tc39.es/ecma262/#sec-utf16encodecodepoint
std::pair<char16_t, char16_t> utf16EncodeCodePoint(char32_t cp);

// these functions only care ascii range(0~127)
bool islower(char32_t ch);
bool isupper(char32_t ch);
char32_t tolower(char32_t ch);
char32_t toupper(char32_t ch);
bool isspace(char32_t ch);
bool isdigit(char32_t ch);

class ASCIIString;
class Latin1String;
class UTF16String;
class ReloadableString;
class RopeString;
class StringView;
class VMInstance;
class Context;


class StringWriteOption {
public:
    enum {
        NoOptions = 0,
        ReplaceInvalidUtf8 = 1 << 3
    };
};

struct StringBufferAccessData {
    // should be allocated on the stack
    MAKE_STACK_ALLOCATED();

    // A one-byte flag leaves the rest of this stack word indeterminate.
    // A stale address in that padding can retain an unrelated weak target
    // when the conservative collector scans the interpreter's frame.
    uintptr_t has8BitContent;
    size_t length;
    union {
        const void* buffer;
        const char* bufferAs8Bit;
        const char16_t* bufferAs16Bit;
    };
    void* extraData;

    // increase refCount in CompressibleString or ReloadableString
    // while the count is not zero, the buffer cannot be compressed or unloaded
    static void retainExtraData(void* extraData)
    {
#if defined(ENABLE_COMPRESSIBLE_STRING) || defined(ENABLE_RELOADABLE_STRING)
        if (UNLIKELY(!!extraData)) {
            (*reinterpret_cast<size_t*>(extraData))++;
        }
#endif
    }

    // decrease refCount in CompressibleString or ReloadableString
    static void releaseExtraData(void* extraData)
    {
#if defined(ENABLE_COMPRESSIBLE_STRING) || defined(ENABLE_RELOADABLE_STRING)
        if (UNLIKELY(!!extraData)) {
            size_t& count = *reinterpret_cast<size_t*>(extraData);
            ASSERT(count > 0);
            count--;
        }
#endif
    }

    StringBufferAccessData(bool has8Bit, size_t len, void* buffer, void* extraDataToKeep = nullptr)
        : has8BitContent(has8Bit)
        , length(len)
        , buffer(buffer)
        , extraData(extraDataToKeep)
    {
        retainExtraData(extraData);
    }

    StringBufferAccessData(const StringBufferAccessData& src)
        : has8BitContent(src.has8BitContent)
        , length(src.length)
        , buffer(src.buffer)
        , extraData(src.extraData)
    {
        retainExtraData(extraData);
    }

    StringBufferAccessData& operator=(const StringBufferAccessData& src)
    {
        if (LIKELY(this != &src)) {
            // retain first, `src` may hold the same buffer with this
            retainExtraData(src.extraData);
            releaseExtraData(extraData);
            has8BitContent = src.has8BitContent;
            length = src.length;
            buffer = src.buffer;
            extraData = src.extraData;
        }
        return *this;
    }

    ~StringBufferAccessData()
    {
        releaseExtraData(extraData);
    }

    char16_t uncheckedCharAtFor8Bit(size_t idx) const
    {
        ASSERT(has8BitContent);
        return ((LChar*)buffer)[idx];
    }

    char16_t uncheckedCharAtFor16Bit(size_t idx) const
    {
        ASSERT(!has8BitContent);
        return ((char16_t*)buffer)[idx];
    }

    char16_t charAt(size_t idx) const
    {
        ASSERT(idx < length);
        if (has8BitContent) {
            return ((LChar*)buffer)[idx];
        } else {
            return ((char16_t*)buffer)[idx];
        }
    }

    static bool equals16Bit(const char16_t* c1, const char* c2, size_t len);

    ALWAYS_INLINE bool equalsSameLength(const char* str, size_t compareStartAt = 0) const
    {
        ASSERT(strlen(str) == length);

        if (LIKELY(has8BitContent)) {
            return memcmp((const char*)buffer + compareStartAt, str + compareStartAt, length - compareStartAt) == 0;
        } else {
            return equals16Bit((const char16_t*)buffer + compareStartAt, str + compareStartAt, length - compareStartAt);
        }
    }

    template <typename OutputType, typename ComputingType>
    OutputType toUTF8String() const
    {
        ComputingType s = toUTF8String<ComputingType>();
        return OutputType(s.data(), s.length());
    }

    template <typename OutputType>
    OutputType toUTF8String(int options = StringWriteOption::NoOptions) const
    {
        OutputType ret;
        const bool replaceInvalidUtf8 = options == StringWriteOption::ReplaceInvalidUtf8;
        const auto& accessData = *this;
        for (size_t i = 0; i < accessData.length; i++) {
            char32_t ch = (uint16_t)accessData.charAt(i);
            if (ch < 0x80) {
                ret.append((char*)&ch, 1);
            } else {
                char32_t finalCh;
                if (U16_IS_LEAD(ch)) {
                    if (i + 1 == accessData.length) {
                        if (replaceInvalidUtf8) {
                            finalCh = 0xFFFD;
                        } else {
                            finalCh = ch;
                        }
                    } else {
                        char16_t c2 = accessData.charAt(i + 1);
                        finalCh = ch;
                        if (U16_IS_TRAIL(c2)) {
                            finalCh = U16_GET_SUPPLEMENTARY(ch, c2);
                            i++;
                        } else if (replaceInvalidUtf8) {
                            finalCh = 0xFFFD;
                        }
                    }
                } else if (replaceInvalidUtf8 && U16_IS_TRAIL(ch)) {
                    finalCh = 0xFFFD;
                } else {
                    finalCh = ch;
                }

                char buf[8];
                auto len = utf32ToUtf8(finalCh, buf);
                ret.append(buf, len);
            }
        }
        return ret;
    }
};

class String : public PointerValue {
    friend class AtomicString;
    friend class ThreadLocal;
    friend class VMInstance;

protected:
    String()
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        m_bufferData.typeTag = POINTER_VALUE_STRING_TAG_IN_DATA;
#else
        m_typeTag = POINTER_VALUE_STRING_TAG_IN_DATA;
#endif
    }

    struct StringBufferData {
        StringBufferData()
            : has8BitContent(true)
            , hasSpecialImpl(false)
            , length(0)
            , buffer(nullptr)
        {
        }

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        uint32_t typeTag;
#endif

        union {
            struct {
                bool has8BitContent : 1;
                bool hasSpecialImpl : 1;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
                uint32_t length : 30;
#elif defined(ESCARGOT_32)
                size_t length : 30;
#else
                size_t length : 62;
#endif
            };
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            uint32_t valueShouldBeOddForFewTypes;
#else
            size_t valueShouldBeOddForFewTypes;
#endif
        };

        static constexpr size_t bufferPointerAsArraySize = sizeof(size_t);
        union {
            const void* buffer;
            const char* bufferAs8Bit;
            const char16_t* bufferAs16Bit;
            String* bufferAsString;
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
            // Rope children, or StringView parent and start offset.
            uint32_t compressedStringData[2];
#endif
            LChar bufferPointerAsArray[bufferPointerAsArraySize];
            char16_t bufferPointerAs16BitArray[bufferPointerAsArraySize / 2];
        };

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        COMPILE_ASSERT(STRING_MAXIMUM_LENGTH < (std::numeric_limits<uint32_t>::max() >> 2), "");
#else
        COMPILE_ASSERT(STRING_MAXIMUM_LENGTH < (std::numeric_limits<size_t>::max() >> 2), "");
#endif

        operator StringBufferAccessData() const
        {
            ASSERT(!hasSpecialImpl);
            return StringBufferAccessData(has8BitContent, length, const_cast<void*>(buffer));
        }

        char16_t uncheckedCharAtFor8Bit(size_t idx) const
        {
            ASSERT(has8BitContent);
            return ((LChar*)buffer)[idx];
        }

        char16_t uncheckedCharAtFor16Bit(size_t idx) const
        {
            ASSERT(!has8BitContent);
            return ((char16_t*)buffer)[idx];
        }

        char16_t charAt(size_t idx) const
        {
            if (has8BitContent) {
                return ((LChar*)buffer)[idx];
            } else {
                return ((char16_t*)buffer)[idx];
            }
        }
    };

public:
    virtual bool isStringView()
    {
        return false;
    }

    virtual bool isCompressibleString()
    {
        return false;
    }

    virtual bool isReloadableString()
    {
        return false;
    }

    ReloadableString* asReloadableString()
    {
        ASSERT(isReloadableString());
        return (ReloadableString*)this;
    }

    virtual bool isRopeString()
    {
        return false;
    }

    RopeString* asRopeString()
    {
        ASSERT(isRopeString());
        return (RopeString*)this;
    }

    bool has8BitContent() const
    {
        return m_bufferData.has8BitContent;
    }

    virtual bool hasExternalMemory()
    {
        return false;
    }

    // Only flat strings with private storage can switch to an embedder's
    // immutable buffer. Views, interned strings and storage with its own
    // lifetime protocol must keep their original representation.
    bool canReplaceBuffer()
    {
        return length() && !hasSpecialImpl() && !hasExternalMemory()
            && !isStringView() && !isRopeString() && !isAtomicStringSource()
            && !isCompressibleString() && !isReloadableString();
    }

    bool replaceBuffer(const void* data, size_t size, bool oneByte)
    {
        if (!canReplaceBuffer() || has8BitContent() != oneByte || size != length()
            || !data || memcmp(data, rawBuffer(), size * (oneByte ? 1 : sizeof(char16_t)))) {
            return false;
        }
        m_bufferData.buffer = data;
        return true;
    }

    // initialize String::emptyString() value
    // its called only once by VMInstance constructor
    static String* emptyString()
    {
        return ThreadLocal::emptyString();
    }

    template <const size_t srcLen>
    static String* fromASCII(const char (&src)[srcLen], Optional<Context*> context = NullOption)
    {
        ASSERT(srcLen - 1 == strlen(src));
        return fromASCII(src, srcLen - 1, context);
    }

    static String* fromASCII(const char* s, size_t len, Optional<Context*> context = NullOption)
    {
        return String::fromLatin1(reinterpret_cast<const LChar*>(s), len, context);
    }

    // if you want to change this value, you  should change LATIN1_LARGE_INLINE_BUFFER macro in String.cpp
#define LATIN1_LARGE_INLINE_BUFFER_MAX_SIZE 24
    // how a miss is admitted into the short string cache
    enum class ShortStringCacheAdmission {
        // the content is likely to be asked for again soon, keep it as the most recently
        // used entry of its set
        MostRecentlyUsed,
        // the caller walks through a lot of content it will mostly never see again, so an
        // entry only earns a protected slot once it is actually asked for a second time.
        // this keeps such a caller from evicting the whole cache on its way through
        Probation,
    };

    enum class AtomicStringLookup {
        Check,
        Skip,
    };

    // `context` only enables the short string cache, it is never required. the cache needs
    // nothing of an ExecutionState, so a caller without one -- the parser, which creates a
    // string for every string literal it reads -- can take it too
    static String* fromLatin1(const LChar* s, size_t len, Optional<Context*> context = NullOption, ShortStringCacheAdmission admission = ShortStringCacheAdmission::MostRecentlyUsed, AtomicStringLookup atomicStringLookup = AtomicStringLookup::Check);
    static String* fromLatin1(const char16_t* s, size_t len, Optional<Context*> context = NullOption, ShortStringCacheAdmission admission = ShortStringCacheAdmission::MostRecentlyUsed, AtomicStringLookup atomicStringLookup = AtomicStringLookup::Check);

    static String* fromCharCode(char32_t code, Optional<ExecutionState*> state = NullOption);
    ATTRIBUTE_NO_SANITIZE_FLOAT_CAST_OVERFLOW static String* fromDouble(double v);
    ATTRIBUTE_NO_SANITIZE_FLOAT_CAST_OVERFLOW static String* fromDouble(double v, ExecutionState& state); // give ExecutionState& for double to string cache
    static String* fromInt32(int32_t v);
    static String* fromInt32(int32_t v, ExecutionState& state); // give ExecutionState& for int32 to string cache
    static String* fromUint32(uint32_t v);
    static String* fromUint32(uint32_t v, ExecutionState& state); // give ExecutionState& for int32 to string cache
    static String* fromUTF8(const char* src, size_t len, bool maybeASCII = true);
#if defined(ENABLE_COMPRESSIBLE_STRING)
    static String* fromUTF8ToCompressibleString(VMInstance* instance, const char* src, size_t len, bool maybeASCII = true);
#endif

    static String* getSubstitution(ExecutionState& state, String* matched, String* str, size_t position, StringVector& captures, Value namedCapture, String* replacement);

    size_t length() const
    {
        return m_bufferData.length;
    }

    virtual char16_t charAt(const size_t idx) const
    {
        return bufferAccessData().charAt(idx);
    }

    char16_t operator[](const size_t idx) const
    {
        return charAt(idx);
    }

    ALWAYS_INLINE bool hasSpecialImpl() const
    {
        return m_bufferData.hasSpecialImpl;
    }

    ALWAYS_INLINE const void* rawBuffer() const
    {
        ASSERT(!m_bufferData.hasSpecialImpl);
        return m_bufferData.buffer;
    }

    ALWAYS_INLINE StringBufferAccessData bufferAccessData() const
    {
        if (UNLIKELY(m_bufferData.hasSpecialImpl)) {
            return const_cast<String*>(this)->bufferAccessDataSpecialImpl();
        }
        return m_bufferData;
    }

    ALWAYS_INLINE StringBufferAccessData bufferAccessDataForRange(size_t start, size_t length) const
    {
        if (UNLIKELY(m_bufferData.hasSpecialImpl)) {
            return const_cast<String*>(this)->bufferAccessDataSpecialImplForRange(start, length);
        }
        return m_bufferData;
    }

    bool isAtomicStringSource() const
    {
        return getTypeTag() > POINTER_VALUE_STRING_TAG_IN_DATA;
    }

    ALWAYS_INLINE String* canonicalAtomicString() const
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        uintptr_t upper = reinterpret_cast<uintptr_t>(this) & ~uintptr_t(UINT32_MAX);
        if (const_cast<String*>(this)->isStringView()) {
            // Views may live outside the cage, and their buffer slot contains
            // a packed parent offset and start index rather than a native pointer.
            upper = ThreadLocal::cageBase();
        }
        return reinterpret_cast<String*>(upper | (m_bufferData.typeTag & ~POINTER_VALUE_STRING_TAG_IN_DATA));
#else
        return reinterpret_cast<String*>(m_typeTag & ~POINTER_VALUE_STRING_TAG_IN_DATA);
#endif
    }

    void setAtomicStringSource(String* source)
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        m_bufferData.typeTag = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(source)) | POINTER_VALUE_STRING_TAG_IN_DATA;
#else
        m_typeTag = reinterpret_cast<size_t>(source) | POINTER_VALUE_STRING_TAG_IN_DATA;
#endif
    }

    bool equals(const String* src) const;

    template <const size_t srcLen>
    bool equals(const char (&src)[srcLen]) const
    {
        return equals(src, srcLen - 1);
    }

    bool equals(const char* src, size_t srcLen) const
    {
        if (srcLen != length()) {
            return false;
        }

        auto bad = bufferAccessData();
        for (size_t i = 0; i < srcLen; i++) {
            if (src[i] != bad.charAt(i)) {
                return false;
            }
        }

        return true;
    }

    size_t find(String* str, size_t pos = 0) const;
    size_t find(const char* str, size_t len, size_t pos = 0) const;

    template <size_t N>
    size_t find(const char (&src)[N], size_t pos = 0) const
    {
        ASSERT(N - 1 == strlen(src));
        return find(src, N - 1, 0);
    }

    template <size_t N>
    bool contains(const char (&str)[N]) const
    {
        return find(str) != SIZE_MAX;
    }

    bool contains(String* str) const
    {
        return find(str) != SIZE_MAX;
    }

    size_t rfind(String* str, size_t pos);

    String* substring(size_t from, size_t to, Optional<ExecutionState*> state = NullOption);

    // fnv hash
    // https://github.com/catb0t/fnv-hash
    template <typename T>
    static inline uint32_t stringHash(const T* src, const T* srcEnd)
    {
        uint32_t hash = 0x811c9dc5;
        while (src < srcEnd) {
            // hash = hash xor octet_of_data
            hash ^= *src++;
            // hash = hash * FNV_prime
            hash *= 0x01000193;
        }
        return hash;
    }

    template <const size_t maxLen = 32, const bool useMaxLen = true>
    size_t hashValue() const
    {
        const auto& data = bufferAccessData();
        size_t len;
        if (useMaxLen) {
            len = std::min(maxLen, data.length);
        } else {
            len = data.length;
        }
        size_t hash;
        if (LIKELY(data.has8BitContent)) {
            // Hash Latin-1 code units without sign extension so UTF-16 strings with the same text match.
            auto ptr = reinterpret_cast<const LChar*>(data.bufferAs8Bit);
            hash = stringHash(ptr, ptr + len);
        } else {
            auto ptr = data.bufferAs16Bit;
            hash = stringHash(ptr, ptr + len);
        }
        return hash;
    }

    bool operator==(const String& src) const
    {
        return equals(&src);
    }

    bool operator!=(const String& src) const
    {
        return !operator==(src);
    }

    ALWAYS_INLINE
    friend bool operator<(const String& a, const String& b);
    ALWAYS_INLINE
    friend bool operator<=(const String& a, const String& b);
    ALWAYS_INLINE
    friend bool operator>(const String& a, const String& b);
    ALWAYS_INLINE
    friend bool operator>=(const String& a, const String& b);
    ALWAYS_INLINE
    friend int stringCompare(const String& a, const String& b);

    // NOTE these function generates new copy of string data
    virtual UTF16StringData toUTF16StringData() const
    {
        UTF16StringData ret;
        size_t len = length();
        ret.resizeWithUninitializedValues(len);

        auto bad = bufferAccessData();
        for (size_t i = 0; i < len; i++) {
            ret[i] = bad.charAt(i);
        }

        return ret;
    }

    virtual UTF8StringData toUTF8StringData() const
    {
        return bufferAccessData().toUTF8String<UTF8StringData, UTF8StringDataNonGCStd>();
    }

    virtual UTF8StringDataNonGCStd toNonGCUTF8StringData(int options = StringWriteOption::NoOptions) const
    {
        return bufferAccessData().toUTF8String<UTF8StringDataNonGCStd>();
    }

    uint64_t tryToUseAsIndex() const;
    uint32_t tryToUseAsIndex32() const;
    uint32_t tryToUseAsIndexProperty() const;

    bool is8Bit() const
    {
        return has8BitContent();
    }

    bool isWellFormed() const;
    String* toWellFormed();

    // NOTE there is intentionally no characters8()/characters16() here.
    // some String subclasses(CompressibleString, ReloadableString) own a buffer
    // that can be released whenever the VM compresses/unloads it, so a bare
    // buffer pointer handed out through a `String*` cannot be kept valid.
    // use bufferAccessData() and keep the returned StringBufferAccessData alive
    // for as long as its buffer is read; that struct holds a reference count
    // which blocks compression/unloading in the meantime.

    uint64_t advanceStringIndex(uint64_t index, bool unicode);

    struct CodePointAtResult {
        char32_t codePoint;
        unsigned codeUnitCount;
        bool isUnpairedSurrogate;
    };
    CodePointAtResult codePointAt(size_t position);

    bool isAllSpecialCharacters(bool (*fn)(char));

    enum StringTrimWhere : unsigned {
        TrimStart,
        TrimEnd,
        TrimBoth
    };
    String* trim(StringTrimWhere where = StringTrimWhere::TrimBoth, Optional<ExecutionState*> state = NullOption);

private:
#if !defined(ESCARGOT_USE_32BIT_IN_64BIT)
    size_t m_typeTag;
#endif

protected:
    StringBufferData m_bufferData;
    virtual StringBufferAccessData bufferAccessDataSpecialImpl()
    {
        ASSERT_UNREACHABLE();
        return m_bufferData;
    }

    virtual StringBufferAccessData bufferAccessDataSpecialImplForRange(size_t start, size_t length)
    {
        return bufferAccessDataSpecialImpl();
    }

    static int stringCompare(size_t l1, size_t l2, const String* c1, const String* c2);

    template <typename T>
    static ALWAYS_INLINE bool stringEqual(const T* s, const T* s1, const size_t len)
    {
        // memcmp's pointer arguments are declared nonnull even when len is
        // 0, but an empty string's data pointer can legitimately be null;
        // skip the call in that case instead of relying on memcmp to
        // treat a null+0-length argument as a harmless no-op.
        if (len == 0) {
            return true;
        }
        return memcmp(s, s1, sizeof(T) * len) == 0;
    }

    static ALWAYS_INLINE bool stringEqual(const char16_t* s, const LChar* s1, const size_t len)
    {
        for (size_t i = 0; i < len; i++) {
            if (s[i] != s1[i]) {
                return false;
            }
        }
        return true;
    }
};

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
COMPILE_ASSERT(sizeof(String) == 24, "String should contain a 4-byte tag and length plus a native buffer pointer");
#else
COMPILE_ASSERT(sizeof(String) >= sizeof(PointerValue) + sizeof(size_t), "String must contain the type-tag word read by PointerValue::getTypeTag()");
#endif

#if defined(NDEBUG) && defined(ESCARGOT_32) && !defined(OS_WINDOWS)
COMPILE_ASSERT(sizeof(String) == sizeof(size_t) * 4, "");
#endif

inline bool operator<(const String& a, const String& b)
{
    return String::stringCompare(a.length(), b.length(), &a, &b) < 0;
}

inline bool operator>(const String& a, const String& b)
{
    return String::stringCompare(a.length(), b.length(), &a, &b) > 0;
}

inline bool operator<=(const String& a, const String& b)
{
    return String::stringCompare(a.length(), b.length(), &a, &b) <= 0;
}

inline bool operator>=(const String& a, const String& b)
{
    return String::stringCompare(a.length(), b.length(), &a, &b) >= 0;
}

inline int stringCompare(const String& a, const String& b)
{
    return String::stringCompare(a.length(), b.length(), &a, &b);
}

class ASCIIString : public String {
public:
    explicit ASCIIString()
        : String()
    {
        ASCIIStringData stringData;
        initBufferAccessData(stringData);
    }

    explicit ASCIIString(ASCIIStringData&& src)
        : String()
    {
        ASCIIStringData stringData = std::move(src);
        initBufferAccessData(stringData);
    }

    ASCIIString(const char* str, size_t len)
        : String()
    {
        ASCIIStringData stringData;
        stringData.append(str, len);
        initBufferAccessData(stringData);
    }

    ASCIIString(const char16_t* str, size_t len)
        : String()
    {
        ASCIIStringData stringData;
        stringData.resizeWithUninitializedValues(len);
        for (size_t i = 0; i < len; i++) {
            ASSERT(str[i] < 128);
            stringData[i] = str[i];
        }
        initBufferAccessData(stringData);
    }

    enum FromGCBuffer {
        FromGCBufferTag
    };
    ASCIIString(char* str, size_t len, FromGCBuffer)
        : String()
    {
        m_bufferData.has8BitContent = true;
        m_bufferData.length = len;
        m_bufferData.buffer = str;
    }

    virtual char16_t charAt(const size_t idx) const override
    {
        return m_bufferData.uncheckedCharAtFor8Bit(idx);
    }

    void initBufferAccessData(ASCIIStringData& stringData)
    {
        m_bufferData.has8BitContent = true;
        m_bufferData.length = stringData.length();
        m_bufferData.buffer = stringData.takeBuffer();

        ASSERT(m_bufferData.valueShouldBeOddForFewTypes & 1);
    }

    virtual UTF16StringData toUTF16StringData() const override;
    virtual UTF8StringData toUTF8StringData() const override;
    virtual UTF8StringDataNonGCStd toNonGCUTF8StringData(int options = StringWriteOption::NoOptions) const override;

    void* operator new(size_t size)
    {
        return GC_MALLOC(size);
    }
    void* operator new(size_t size, GCPlacement p)
    {
        return gc::operator new(size, p);
    }
    void* operator new[](size_t size) = delete;
};

class ASCIIStringFromExternalMemory : public ASCIIString {
public:
    ASCIIStringFromExternalMemory(const char* str, size_t len)
        : ASCIIString()
    {
        m_bufferData.buffer = str;
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = false;
        m_bufferData.has8BitContent = true;
    }

    template <const size_t srcLen>
    ASCIIStringFromExternalMemory(const char (&src)[srcLen])
        : ASCIIStringFromExternalMemory(src, srcLen - 1)
    {
    }

    virtual bool hasExternalMemory() override
    {
        return true;
    }
};

class ASCIIStringWithInlineBuffer : public String {
public:
    ASCIIStringWithInlineBuffer(const char* str, size_t len)
        : String()
    {
        ASSERT(len <= m_bufferData.bufferPointerAsArraySize);
        memcpy(m_bufferData.bufferPointerAsArray, str, len);
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = true;
        m_bufferData.has8BitContent = true;
    }

    void* operator new(size_t size)
    {
        return GC_MALLOC_ATOMIC(size);
    }

    virtual StringBufferAccessData bufferAccessDataSpecialImpl() override
    {
        return StringBufferAccessData(true, m_bufferData.length, &m_bufferData.bufferPointerAsArray);
    }
};

class Latin1String : public String {
public:
    explicit Latin1String()
        : String()
    {
        Latin1StringData data;
        initBufferAccessData(data);
    }

    explicit Latin1String(Latin1StringData&& src)
        : String()
    {
        Latin1StringData data = std::move(src);
        initBufferAccessData(data);
    }

    explicit Latin1String(const char* str)
        : String()
    {
        Latin1StringData data;
        data.append((const LChar*)str, strlen(str));
        initBufferAccessData(data);
    }

    Latin1String(const char* str, size_t len)
        : String()
    {
        Latin1StringData data;
        data.append((const LChar*)str, len);
        initBufferAccessData(data);
    }

    Latin1String(const LChar* str, size_t len)
        : String()
    {
        Latin1StringData data;
        data.append(str, len);
        initBufferAccessData(data);
    }

    Latin1String(const char16_t* str, size_t len)
        : String()
    {
        Latin1StringData data;

        data.resizeWithUninitializedValues(len);
        for (size_t i = 0; i < len; i++) {
            ASSERT(str[i] < 256);
            data[i] = str[i];
        }
        initBufferAccessData(data);
    }

    void initBufferAccessData(Latin1StringData& stringData)
    {
        m_bufferData.has8BitContent = true;
        m_bufferData.length = stringData.length();
        m_bufferData.buffer = stringData.takeBuffer();

        ASSERT(m_bufferData.valueShouldBeOddForFewTypes & 1);
    }

    virtual char16_t charAt(const size_t idx) const override
    {
        return m_bufferData.uncheckedCharAtFor8Bit(idx);
    }

    virtual UTF16StringData toUTF16StringData() const override;
    virtual UTF8StringData toUTF8StringData() const override;
    virtual UTF8StringDataNonGCStd toNonGCUTF8StringData(int options = StringWriteOption::NoOptions) const override;

    void* operator new(size_t size)
    {
        return GC_MALLOC(size);
    }
};

class Latin1StringFromExternalMemory : public Latin1String {
public:
    Latin1StringFromExternalMemory(const unsigned char* str, size_t len)
        : Latin1String()
    {
        m_bufferData.buffer = str;
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = false;
        m_bufferData.has8BitContent = true;
    }

    virtual bool hasExternalMemory() override
    {
        return true;
    }
};

class Latin1StringWithInlineBuffer : public String {
public:
    Latin1StringWithInlineBuffer(const LChar* str, size_t len)
        : String()
    {
        ASSERT(len <= m_bufferData.bufferPointerAsArraySize);
        memcpy(m_bufferData.bufferPointerAsArray, str, len);
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = true;
        m_bufferData.has8BitContent = true;
    }

    void* operator new(size_t size)
    {
        return GC_MALLOC_ATOMIC(size);
    }

    virtual StringBufferAccessData bufferAccessDataSpecialImpl() override
    {
        return StringBufferAccessData(true, m_bufferData.length, &m_bufferData.bufferPointerAsArray);
    }
};

template <const int bufferSize>
class Latin1StringWithLargeInlineBuffer : public String {
public:
    Latin1StringWithLargeInlineBuffer(const LChar* str, size_t len)
        : String()
    {
        ASSERT(len <= bufferSize);
        m_bufferData.buffer = m_buffer;
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = false;
        m_bufferData.has8BitContent = true;
        memcpy(m_buffer, str, len);
    }

    void* operator new(size_t size)
    {
        return GC_MALLOC_ATOMIC(size);
    }

private:
    LChar m_buffer[bufferSize];
};

class UTF16String : public String {
public:
    explicit UTF16String()
        : String()
    {
        UTF16StringData data;
        initBufferAccessData(data);
    }

    explicit UTF16String(UTF16StringData&& src)
        : String()
    {
        UTF16StringData data = std::move(src);
        initBufferAccessData(data);
    }

    UTF16String(const char16_t* str, size_t len)
        : String()
    {
        UTF16StringData data;
        data.append(str, len);
        initBufferAccessData(data);
    }

    void initBufferAccessData(UTF16StringData& stringData)
    {
        m_bufferData.has8BitContent = false;
        m_bufferData.length = stringData.length();
        m_bufferData.buffer = stringData.takeBuffer();
    }

    virtual char16_t charAt(const size_t idx) const override
    {
        return m_bufferData.uncheckedCharAtFor16Bit(idx);
    }

    virtual UTF16StringData toUTF16StringData() const override;
    virtual UTF8StringData toUTF8StringData() const override;
    virtual UTF8StringDataNonGCStd toNonGCUTF8StringData(int options = StringWriteOption::NoOptions) const override;

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
};

class UTF16StringFromExternalMemory : public UTF16String {
public:
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    // This buffer can be outside the cage, so retain native-pointer scanning.
    void* operator new(size_t size) { return GC_MALLOC(size); }
#endif
    UTF16StringFromExternalMemory(const char16_t* str, size_t len)
        : UTF16String()
    {
        m_bufferData.buffer = str;
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = false;
        m_bufferData.has8BitContent = false;
    }

    template <const size_t srcLen>
    UTF16StringFromExternalMemory(const char16_t (&src)[srcLen])
        : UTF16StringFromExternalMemory(src, srcLen - 1)
    {
    }

    virtual bool hasExternalMemory() override
    {
        return true;
    }
};

class UTF16StringWithInlineBuffer : public String {
public:
    UTF16StringWithInlineBuffer(const char16_t* str, size_t len)
        : String()
    {
        ASSERT(len <= m_bufferData.bufferPointerAsArraySize / 2);
        memcpy(m_bufferData.bufferPointerAs16BitArray, str, len * 2);
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = true;
        m_bufferData.has8BitContent = false;
    }

    void* operator new(size_t size)
    {
        return GC_MALLOC_ATOMIC(size);
    }

    virtual StringBufferAccessData bufferAccessDataSpecialImpl() override
    {
        return StringBufferAccessData(false, m_bufferData.length, &m_bufferData.bufferPointerAs16BitArray);
    }

    virtual UTF16StringData toUTF16StringData() const override
    {
        UTF16StringData ret;
        size_t len = length();
        ret.resizeWithUninitializedValues(len);

        auto bad = bufferAccessData();
        for (size_t i = 0; i < len; i++) {
            ret[i] = bad.charAt(i);
        }

        return ret;
    }

    virtual UTF8StringData toUTF8StringData() const override
    {
        return bufferAccessData().toUTF8String<UTF8StringData, UTF8StringDataNonGCStd>();
    }

    virtual UTF8StringDataNonGCStd toNonGCUTF8StringData(int options = StringWriteOption::NoOptions) const override
    {
        return bufferAccessData().toUTF8String<UTF8StringDataNonGCStd>();
    }
};

template <const int bufferSize>
class UTF16StringWithLargeInlineBuffer : public String {
public:
    UTF16StringWithLargeInlineBuffer(const char16_t* str, size_t len)
        : String()
    {
        ASSERT(len <= bufferSize);
        m_bufferData.buffer = m_buffer;
        m_bufferData.length = len;
        m_bufferData.hasSpecialImpl = false;
        m_bufferData.has8BitContent = false;
        memcpy(m_buffer, str, len * 2);
    }

    void* operator new(size_t size)
    {
        return GC_MALLOC_ATOMIC(size);
    }

private:
    char16_t m_buffer[bufferSize];
};

class ParserString {
public:
    MAKE_STACK_ALLOCATED();

    ParserString(String* src)
        : m_src(src)
        , m_bad(src->bufferAccessData())
        , m_position(0)
    {
    }

    size_t lengthRemaining() const
    {
        return m_bad.length - m_position;
    }

    void advance()
    {
        m_position++;
    }

    void advanceBy(size_t s)
    {
        m_position += s;
    }

    bool atEnd() const
    {
        return m_position >= m_bad.length;
    }

    char16_t operator*() const
    {
        return m_bad.charAt(m_position);
    }

    bool hasCharactersRemaining() const
    {
        return m_position != m_bad.length;
    }

    char16_t operator[](size_t pos) const
    {
        return m_bad.charAt(m_position + pos);
    }

    std::string first(size_t pos) const
    {
        return m_src->toNonGCUTF8StringData().substr(m_position, pos);
    }

    std::string consume(size_t pos)
    {
        auto ret = first(pos);
        m_position += pos;
        return ret;
    }

    size_t position() const
    {
        return m_position;
    }

    String* src() const
    {
        return m_src;
    }

private:
    String* m_src;
    StringBufferAccessData m_bad;
    size_t m_position;
};

} // namespace Escargot

namespace std {
template <>
struct hash<Escargot::String*> {
    size_t operator()(Escargot::String* const& x) const
    {
        return x->hashValue();
    }
};

template <>
struct equal_to<Escargot::String*> {
    bool operator()(Escargot::String* const& a, Escargot::String* const& b) const
    {
        return a->equals(b);
    }
};
} // namespace std

#include "runtime/RopeString.h"
#include "runtime/StringView.h"
#include "runtime/StringBuilder.h"

namespace Escargot {
typedef HashMap<std::string, String*, std::hash<std::string>, std::equal_to<std::string>, GCUtil::gc_malloc_allocator<std::pair<std::string const, String*>>> StringMapStd;
class StringMap : public StringMapStd, public gc {
public:
    String* at(const std::string& s) const
    {
        auto iter = find(s);
        if (iter != end()) {
            return iter->second;
        }
        return String::emptyString();
    }

    void* operator new(size_t size) = delete;
    void* operator new[](size_t size) = delete;
};
} // namespace Escargot

#endif
