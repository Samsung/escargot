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

#ifndef __EscargotRegExpObject__
#define __EscargotRegExpObject__

#include "runtime/Object.h"
#include "runtime/ErrorObject.h"
#include "runtime/IteratorObject.h"
#include "runtime/PrototypeObject.h"
#include "runtime/SetAssociativeCache.h"
#include "util/Optional.h"


namespace JSC {
namespace Yarr {
struct YarrPattern;
struct BytecodePattern;
} // namespace Yarr
} // namespace JSC

namespace Escargot {

class VMInstance;

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
class LiteralMatchIndices {
public:
    explicit LiteralMatchIndices(VMInstance* vmInstance);
    ~LiteralMatchIndices();
    LiteralMatchIndices(const LiteralMatchIndices&) = delete;
    LiteralMatchIndices& operator=(const LiteralMatchIndices&) = delete;

    bool empty() const { return m_end == m_buffer; }
    size_t size() const
    {
        return m_buffer ? m_end.value() - m_buffer.value() : 0;
    }

    unsigned operator[](size_t index) const
    {
        ASSERT(m_buffer && index < size());
        return m_buffer.value()[index];
    }

    unsigned back() const
    {
        ASSERT(m_buffer && !empty());
        return m_end.value()[-1];
    }

    void push_back(unsigned index)
    {
        if (m_end == m_capacityEnd) {
            grow();
        }
        ASSERT(m_end);
        *m_end.value() = index;
        m_end = m_end.value() + 1;
    }

private:
    void grow();
    Optional<unsigned*> m_buffer;
    Optional<unsigned*> m_end;
    Optional<unsigned*> m_capacityEnd;
    VMInstance* m_vmInstance;
};

#endif
struct RegexMatchResult {
    struct RegexMatchResultPiece {
        unsigned m_start, m_end;
    };
    COMPILE_ASSERT((sizeof(RegexMatchResultPiece)) == (sizeof(unsigned) * 2), sizeof_RegexMatchResultPiece_wrong);
    int m_subPatternNum{ 0 };
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    // Captures of successive matches share one contiguous offset buffer.
    // No strings or GC-managed values are stored here.
    std::vector<RegexMatchResultPiece> m_matchResults;
#else
    std::vector<std::vector<RegexMatchResultPiece>> m_matchResults;
#endif

    size_t captureCount() const { return m_subPatternNum + 1; }
    size_t matchCount() const
    {
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
        return m_matchResults.size() / captureCount();
#else
        return m_matchResults.size();
#endif
    }

    const RegexMatchResultPiece& matchAt(size_t matchIndex, size_t captureIndex) const
    {
        ASSERT(matchIndex < matchCount() && captureIndex < captureCount());
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
        return m_matchResults[matchIndex * captureCount() + captureIndex];
#else
        return m_matchResults[matchIndex][captureIndex];
#endif
    }

    void append(const RegexMatchResult& result)
    {
        ASSERT(m_matchResults.empty() || captureCount() == result.captureCount());
        m_subPatternNum = result.m_subPatternNum;
        m_matchResults.insert(m_matchResults.end(), result.m_matchResults.begin(), result.m_matchResults.end());
    }
    void appendCaptures(const unsigned* offsets)
    {
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
        size_t offset = m_matchResults.size();
        m_matchResults.resize(offset + captureCount());
        memcpy(m_matchResults.data() + offset, offsets, sizeof(unsigned) * 2 * captureCount());
#else
        std::vector<RegexMatchResultPiece> captures(captureCount());
        for (size_t i = 0; i < captureCount(); ++i)
            captures[i] = { offsets[i * 2], offsets[i * 2 + 1] };
        m_matchResults.push_back(std::move(captures));
#endif
    }
};

#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
struct RegExpCompiledData : public gc {
    JSC::Yarr::YarrPattern* m_yarrPattern{ nullptr };
    JSC::Yarr::BytecodePattern* m_bytecodePattern{ nullptr };
};
#endif

class RegExpObject : public DerivedObject {
    void initRegExpObject(ExecutionState& state, bool hasLastIndex = true);

public:
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    static void destroySharedCharacterClassesForUnload();
#endif

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
    enum Option : unsigned int {
        None = 0 << 0,
        HasIndices = 1 << 0,
        Global = 1 << 1,
        IgnoreCase = 1 << 2,
        MultiLine = 1 << 3,
        DotAll = 1 << 4,
        Unicode = 1 << 5,
        UnicodeSets = 1 << 6,
        Sticky = 1 << 7,
    };

    struct RegExpCacheKey {
        RegExpCacheKey()
            : m_body(nullptr)
            , m_ignoreCase(false)
            , m_multiline(false)
            , m_dotAll(false)
            , m_unicode(false)
            , m_unicodeSets(false)
            , m_sticky(false)
        {
        }

        RegExpCacheKey(String* body, Option option)
            : m_body(body)
            , m_ignoreCase(option & RegExpObject::Option::IgnoreCase)
            , m_multiline(option & RegExpObject::Option::MultiLine)
            , m_dotAll(option & RegExpObject::Option::DotAll)
            , m_unicode(option & RegExpObject::Option::Unicode)
            , m_unicodeSets(option & RegExpObject::Option::UnicodeSets)
            , m_sticky(option & RegExpObject::Option::Sticky)
        {
        }

        bool operator==(const RegExpCacheKey& otherKey) const
        {
            if ((m_ignoreCase != otherKey.m_ignoreCase)
                || (m_multiline != otherKey.m_multiline)
                || (m_dotAll != otherKey.m_dotAll)
                || (m_unicode != otherKey.m_unicode)
                || (m_unicodeSets != otherKey.m_unicodeSets)
                || (m_sticky != otherKey.m_sticky)) {
                return false;
            }
            return m_body->equals(otherKey.m_body);
        }
        String* m_body;
        bool m_ignoreCase : 1;
        bool m_multiline : 1;
        bool m_dotAll : 1;
        bool m_unicode : 1;
        bool m_unicodeSets : 1;
        bool m_sticky : 1;
    };

    struct RegExpCacheEntry {
        RegExpCacheEntry(const char* yarrError = nullptr, JSC::Yarr::YarrPattern* yarrPattern = nullptr, JSC::Yarr::BytecodePattern* bytecodePattern = nullptr)
            : m_yarrError(yarrError)
            , m_yarrPattern(yarrPattern)
            , m_bytecodePattern(bytecodePattern)
            , m_used(true)
        {
        }

        const char* m_yarrError;
        JSC::Yarr::YarrPattern* m_yarrPattern;
        JSC::Yarr::BytecodePattern* m_bytecodePattern;
        // Set on every insert and on every hit (MRU or hashmap); cleared by
        // RegExpCacheMap::pruneUnused()'s CLOCK-style sweep. Lets the GC-triggered
        // prune keep the working set while dropping entries untouched since the
        // previous sweep, instead of wiping the whole map.
        bool m_used;
    };

    RegExpObject(ExecutionState& state, String* source, String* option);
    RegExpObject(ExecutionState& state, Object* proto, String* source, String* option);

    RegExpObject(ExecutionState& state, String* source, unsigned int option);
    RegExpObject(ExecutionState& state, Object* proto, String* source, unsigned int option);

    void init(ExecutionState& state, String* source, String* option = String::emptyString());

    uint64_t computedLastIndex(ExecutionState& state)
    {
        // NOTE(ES6): if global is false and sticy is false, let lastIndex be 0
        // Compute the result first with toInteger() and then examine if it is global or sticky
        auto res = lastIndex().toLength(state);
        if (!(option() & (Option::Global | Option::Sticky)))
            return 0;
        return res;
    }

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    Optional<const char16_t*> literalMatchCharacters(ExecutionState& state, size_t& length);
    void collectLiteralMatches(ExecutionState& state, String* str, const StringBufferAccessData& literal, LiteralMatchIndices& matches);
#endif
#if defined(ESCARGOT_V8_COMPAT)
    void setBacktrackLimit(uint32_t limit) { m_backtrackLimit = limit; }
#endif
    bool match(ExecutionState& state, String* str, RegexMatchResult& result, bool testOnly = false, size_t startIndex = 0, bool updateLastIndex = true);
    bool matchNonGlobally(ExecutionState& state, String* str, RegexMatchResult& result, bool testOnly = false, size_t startIndex = 0, bool updateLastIndex = true);
    uint32_t getOptions(ExecutionState& state);

    String* source()
    {
        return m_source;
    }

    String* regexpOptionString()
    {
        return m_optionString;
    }

    Option option()
    {
        return static_cast<Option>(m_option >> 1);
    }

    JSC::Yarr::YarrPattern* yarrPatern()
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return m_compiledData->m_yarrPattern;
#else
        return m_yarrPattern;
#endif
    }

    JSC::Yarr::BytecodePattern* bytecodePattern()
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return m_compiledData->m_bytecodePattern;
#else
        return m_bytecodePattern;
#endif
    }

    Value lastIndex()
    {
        return m_lastIndex;
    }

    void setLastIndex(ExecutionState& state, const Value& v)
    {
        if (UNLIKELY(m_hasNonWritableLastIndexRegExpObject && (option() & (Option::Sticky | Option::Global)))) {
            Object::throwCannotWriteError(state, this, ObjectStructurePropertyName(state, String::fromASCII("lastIndex")));
        }
        m_lastIndex = v;
    }

    bool hasNonWritableLastIndex()
    {
        return m_hasNonWritableLastIndexRegExpObject;
    }

    bool legacyFeaturesEnabled()
    {
        return m_legacyFeaturesEnabled;
    }

    void setLegacyFeaturesEnabled(bool isEnabled)
    {
        m_legacyFeaturesEnabled = isEnabled;
    }

    virtual bool defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc) override;

    virtual bool isRegExpObject() const override
    {
        return true;
    }

    void createRegexMatchResult(ExecutionState& state, String* str, RegexMatchResult& result);
    ArrayObject* createRegExpMatchedArray(ExecutionState& state, const RegexMatchResult& result, String* input);
    void pushBackToRegExpMatchedArray(ExecutionState& state, ArrayObject* array, size_t& index, const size_t limit, const RegexMatchResult& result, String* str);

    static String* computeRegExpOptionString(ExecutionState& state, Object* obj);
    // Builds the flags string from the internal option bits alone (the
    // [[OriginalFlags]] value), without reading any object properties.
    static String* computeRegExpOptionString(ExecutionState& state, Option option);
    static String* regexpSourceValue(ExecutionState& state, Object* obj);
    static Value regexpFlagsValue(ExecutionState& state, Object* obj);
    static String* regexpToString(ExecutionState& state, Object* obj);
    // returns error string if there is error
    static Optional<String*> checkRegExpSyntax(String* pattern, String* flags);

    enum class PrototypeMethod : uint8_t {
        Exec,
        Match,
        MatchAll,
        Replace,
        Search,
        Split,
    };
    // True when obj is a RegExp instance of the current realm that still has only
    // its initial own property (lastIndex), whose prototype is %RegExp.prototype%
    // with the structure it was installed with, and whose exec and the given method
    // are still the builtin functions. Such a RegExp resolves those properties to
    // the builtins, so callers may skip the lookups and the observable behaviour
    // stays identical.
    static bool hasPristineBuiltinMethod(ExecutionState& state, Object* obj, PrototypeMethod method);

protected:
    explicit RegExpObject(ExecutionState& state, Object* proto, bool hasLastIndex = true);

private:
    void setOptionValueForGC(const Option& option)
    {
        m_option = static_cast<Option>(option << 1 | 1);
    }
    void setOption(const Option& option);
    void internalInit(ExecutionState& state, String* source, Option option = None);
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    bool ensureBytecodePattern(ExecutionState& state);
#endif

    // has source, option...
    static bool hasOwnRegExpProperty(ExecutionState& state, Object* obj);

    Option parseOption(ExecutionState& state, String* optionString);

    JSC::Yarr::YarrPattern*& yarrPatternSlot()
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return m_compiledData->m_yarrPattern;
#else
        return m_yarrPattern;
#endif
    }

    JSC::Yarr::BytecodePattern*& bytecodePatternSlot()
    {
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
        return m_compiledData->m_bytecodePattern;
#else
        return m_bytecodePattern;
#endif
    }

    CompressibleHeapPointer<String> m_source;
    CompressibleHeapPointer<String> m_optionString;
    CompressibleHeapPointer<String> m_toStringCache;

    Option m_option : 16;
    bool m_legacyFeaturesEnabled : 1;
    bool m_hasNonWritableLastIndexRegExpObject : 1;
    bool m_hasOwnPropertyWhichHasDefinedFromRegExpPrototype : 1; // source, option, global, ignoreCase...
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    CompressibleHeapPointer<RegExpCompiledData> m_compiledData;
#else
    JSC::Yarr::YarrPattern* m_yarrPattern;
    JSC::Yarr::BytecodePattern* m_bytecodePattern;
#endif
    HeapEncodedValue m_lastIndex;

    CompressibleHeapPointer<const String> m_lastExecutedString;
#if defined(ESCARGOT_V8_COMPAT)
    uint32_t m_backtrackLimit = 0;
#endif
};

class RegExpStringIteratorObject : public IteratorObject {
public:
    RegExpStringIteratorObject(ExecutionState& state, bool global, bool unicode, Object* regexp, String* string);

    virtual bool isRegExpStringIteratorObject() const override
    {
        return true;
    }
    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;
    static inline void fillGCDescriptor(GC_word* desc)
    {
        Object::fillGCDescriptor(desc);

        GC_set_bit(desc, GC_WORD_OFFSET(RegExpStringIteratorObject, m_regexp));
        GC_set_bit(desc, GC_WORD_OFFSET(RegExpStringIteratorObject, m_string));
    }
    virtual std::pair<Value, bool> advance(ExecutionState& state) override;

private:
    bool m_isGlobal;
    bool m_isUnicode;
    bool m_isDone;
    CompressibleHeapPointer<Object> m_regexp;
    CompressibleHeapPointer<String> m_string;
};

class RegExpPrototypeObject : public PrototypeObject {
public:
    explicit RegExpPrototypeObject(ExecutionState& state)
        : PrototypeObject(state)
    {
    }

    virtual bool isRegExpPrototypeObject() const override
    {
        return true;
    }

    // Exposed for the identity check in RegExpObject::hasPristineBuiltinMethod().
    using Object::structure;
};

} // namespace Escargot

namespace std {

template <>
struct hash<Escargot::RegExpObject::RegExpCacheKey> {
    size_t operator()(Escargot::RegExpObject::RegExpCacheKey const& x) const
    {
        size_t hash = x.m_body->hashValue();
        // Combine compilation-affecting flags into hash
        hash ^= static_cast<size_t>(x.m_ignoreCase) << 1;
        hash ^= static_cast<size_t>(x.m_multiline) << 2;
        hash ^= static_cast<size_t>(x.m_dotAll) << 3;
        hash ^= static_cast<size_t>(x.m_unicode) << 4;
        hash ^= static_cast<size_t>(x.m_unicodeSets) << 5;
        hash ^= static_cast<size_t>(x.m_sticky) << 6;
        return hash;
    }
};

template <>
struct equal_to<Escargot::RegExpObject::RegExpCacheKey> {
    bool operator()(Escargot::RegExpObject::RegExpCacheKey const& a, Escargot::RegExpObject::RegExpCacheKey const& b) const
    {
        return a == b;
    }
};
} // namespace std

namespace Escargot {

// Cache entries are heap-allocated and referenced from the map by pointer (rather than stored
// inline) so their addresses stay stable across HashMap rehashes -- the MRU slots below hold onto
// those addresses across calls.
typedef HashMap<RegExpObject::RegExpCacheKey, RegExpObject::RegExpCacheEntry*,
                std::hash<RegExpObject::RegExpCacheKey>, std::equal_to<RegExpObject::RegExpCacheKey>,
                GCUtil::gc_malloc_allocator<std::pair<const RegExpObject::RegExpCacheKey, RegExpObject::RegExpCacheEntry*>>>
    RegExpCacheMapData;
class RegExpCacheMap : private RegExpCacheMapData {
public:
    RegExpObject::RegExpCacheEntry& getCacheEntryAndCompileIfNeeded(ExecutionState& state, String* source, const RegExpObject::Option& option);
    size_t size() const
    {
        return RegExpCacheMapData::size();
    }
    void clear();
    // CLOCK (second-chance) sweep, called from GC mark start once size() exceeds
    // REGEXP_CACHE_SIZE_MAX instead of clear()ing the whole map: erases entries not
    // used since the previous sweep, and gives every survivor a fresh chance by
    // resetting its used bit. Leaves the MRU cache alone -- entries erased here that
    // still have an MRU slot are harmless (see RegExpCacheEntry::m_used comment).
    void pruneUnused();

private:
    // Fast path for the last MRUCacheSize distinct (source, option) keys, checked before the
    // hashmap lookup. Size tuned empirically against a real access trace (an Octane run): hits
    // are heavily front-loaded (most land in the first couple of slots), so scan cost stays low
    // regardless of size, while widening from the previous size meaningfully raised the hit rate
    // and, because misses became much rarer, lowered total wasted scan work despite scanning more
    // slots per miss. Returns diminished well before this size doubled again -- re-measure if a
    // different workload suggests otherwise.
    //
    // Eviction uses CLOCK (second-chance), not move-to-front: the same trace showed recurring
    // small rotation cycles (e.g. a stable set of ~4 keys accessed round-robin) which defeat
    // move-to-front -- every hit still reorders the array even though the working set never
    // changes. CLOCK leaves slot positions fixed on a hit (just sets a used bit), so a hit never
    // moves data; only eviction (a hashmap-fallback path, rare by construction) scans slots and
    // sweeps used bits to pick a victim.
    static const size_t MRUCacheSize = 16;

    ClockCache<RegExpObject::RegExpCacheKey, RegExpObject::RegExpCacheEntry*, MRUCacheSize> m_mruCache;
};
} // namespace Escargot

#endif
