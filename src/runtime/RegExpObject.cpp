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

/*
 * Portions adapted from V8 RegExp optimizations.
 * Copyright 2014 the V8 project authors. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above
 *       copyright notice, this list of conditions and the following
 *       disclaimer in the documentation and/or other materials provided
 *       with the distribution.
 *     * Neither the name of Google Inc. nor the names of its
 *       contributors may be used to endorse or promote products derived
 *       from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "Escargot.h"
#include "ThreadLocal.h"
#include "RegExpObject.h"
#include "heap/Heap.h"
#include "heap/ScopedGCBuffer.h"
#include "Context.h"
#include "VMInstance.h"
#include "ArrayObject.h"

#include "WTFBridge.h"
#include "Yarr.h"
#include "YarrPattern.h"
#include "YarrInterpreter.h"
#include "YarrSyntaxChecker.h"

namespace Escargot {

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
void RegExpObject::destroySharedCharacterClassesForUnload()
{
    JSC::Yarr::YarrPattern::destroySharedCharacterClassesForUnload();
}

LiteralMatchIndices::LiteralMatchIndices(VMInstance* vmInstance)
    : m_vmInstance(vmInstance)
{
    const size_t capacity = vmInstance->regexpMatchBufferCapacity();
    if (capacity) {
        unsigned* buffer = vmInstance->allocateRegExpMatchBuffer(capacity);
        m_buffer = buffer;
        m_end = buffer;
        m_capacityEnd = buffer + capacity;
    }
}

LiteralMatchIndices::~LiteralMatchIndices()
{
    if (m_buffer) {
        m_vmInstance->releaseRegExpMatchBuffer(m_buffer.value(), m_capacityEnd.value() - m_buffer.value());
    }
}

void LiteralMatchIndices::grow()
{
    const size_t length = size();
    const size_t maximumCapacity = std::allocator<unsigned>().max_size();
    if (UNLIKELY(length == maximumCapacity)) {
        throw std::length_error("RegExp match indices exceed maximum size");
    }
    const size_t capacity = length > maximumCapacity / 2 ? maximumCapacity : std::max(size_t(1), length * 2);
    unsigned* buffer = m_vmInstance->allocateRegExpMatchBuffer(capacity);
    if (m_buffer) {
        memcpy(buffer, m_buffer.value(), length * sizeof(unsigned));
        m_vmInstance->releaseRegExpMatchBuffer(m_buffer.value(), length);
    }
    m_buffer = buffer;
    m_end = buffer + length;
    m_capacityEnd = buffer + capacity;
}

#endif
void* RegExpObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::RegExpObject))) {
        GC_word bitmap[(sizeof(RegExpObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        Object::fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(RegExpObject, m_source) / 4);
        GC_set_bit(bitmap, offsetof(RegExpObject, m_optionString) / 4);
        GC_set_bit(bitmap, offsetof(RegExpObject, m_toStringCache) / 4);
        GC_set_bit(bitmap, offsetof(RegExpObject, m_compiledData) / 4);
        GC_set_bit(bitmap, offsetof(RegExpObject, m_lastIndex) / 4);
        GC_set_bit(bitmap, offsetof(RegExpObject, m_lastExecutedString) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::RegExpObject, size, bitmap, sizeof(RegExpObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::RegExpObject, size);
#else
    return GC_MALLOC(size);
#endif
}

RegExpObject::RegExpObject(ExecutionState& state, String* source, String* option)
    : RegExpObject(state, state.context()->globalObject()->regexpPrototype(), source, option)
{
}

RegExpObject::RegExpObject(ExecutionState& state, Object* proto, String* source, String* option)
    : RegExpObject(state, proto, true)
{
    init(state, source, option);
}

RegExpObject::RegExpObject(ExecutionState& state, String* source, unsigned int option)
    : RegExpObject(state, state.context()->globalObject()->regexpPrototype(), source, option)
{
}

RegExpObject::RegExpObject(ExecutionState& state, Object* proto, String* source, unsigned int option)
    : RegExpObject(state, proto, true)
{
    internalInit(state, source, (Option)option);
    m_optionString = String::emptyString();
}

RegExpObject::RegExpObject(ExecutionState& state, Object* proto, bool hasLastIndex)
    : DerivedObject(state, proto, ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + (hasLastIndex ? 5 : 4))
    , m_source(nullptr)
    , m_optionString(nullptr)
    , m_toStringCache(nullptr)
    , m_legacyFeaturesEnabled(true)
    , m_hasNonWritableLastIndexRegExpObject(false)
    , m_hasOwnPropertyWhichHasDefinedFromRegExpPrototype(false)
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    , m_compiledData(new RegExpCompiledData())
#else
    , m_yarrPattern(NULL)
    , m_bytecodePattern(NULL)
#endif
    , m_lastIndex(Value(0))
    , m_lastExecutedString(nullptr)
{
    setOptionValueForGC(None);
    initRegExpObject(state, hasLastIndex);
}

void RegExpObject::initRegExpObject(ExecutionState& state, bool hasLastIndex)
{
    if (hasLastIndex) {
        for (size_t i = 0; i < ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 5; i++)
            m_values[i] = Value();
        m_structure = state.context()->defaultStructureForRegExpObject();
    } else {
        for (size_t i = 0; i < ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 4; i++)
            m_values[i] = Value();
        m_structure = state.context()->defaultStructureForObject();
    }
}

static String* escapePattern(ExecutionState& state, String* patternStr, RegExpObject::Option options)
{
    // EscapeRegExpPattern must produce a pattern that can appear between
    // literal delimiters. Slashes in a character class are already safe.
    auto pattern = patternStr->bufferAccessData();
    StringBuilder builder;
    bool inClass = false;
    bool escaped = false;
    size_t start = 0;
    for (size_t i = 0; i < pattern.length; ++i) {
        char16_t c = pattern.charAt(i);
        if (c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029) {
            if (escaped && (options & (RegExpObject::Unicode | RegExpObject::UnicodeSets))) {
                // An escaped line terminator is an invalid Unicode identity
                // escape. Let the regexp parser report the original syntax.
                return patternStr;
            }
            // A backslash directly preceding a line terminator can serve
            // as the escape prefix. Preserve earlier pairs of backslashes.
            builder.appendSubString(patternStr, start, i, &state);
            if (!escaped) {
                builder.appendChar('\\', &state);
            }
            if (c == '\n') {
                builder.appendChar('n', &state);
            } else if (c == '\r') {
                builder.appendChar('r', &state);
            } else if (c == 0x2028) {
                builder.appendString("u2028", &state);
            } else {
                builder.appendString("u2029", &state);
            }
            start = i + 1;
            escaped = false;
        } else if (escaped) {
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == '[') {
            inClass = true;
        } else if (c == ']') {
            inClass = false;
        } else if (c == '/' && !inClass) {
            builder.appendSubString(patternStr, start, i, &state);
            builder.appendString("\\/", &state);
            start = i + 1;
        }
    }
    if (start == 0) {
        return patternStr;
    }
    builder.appendSubString(patternStr, start, pattern.length, &state);
    return builder.finalize(&state);
}

void RegExpObject::internalInit(ExecutionState& state, String* source, Option option)
{
    String* defaultRegExpString = state.context()->staticStrings().defaultRegExpString.string();

    String* previousSource = m_source;
    RegExpObject::Option previousOptions = this->option();

    setOptionValueForGC(option);
    m_source = source->length() ? source : defaultRegExpString;
    m_source = escapePattern(state, m_source, option);
    m_toStringCache.reset();

    auto& entry = state.context()->regexpCache()->getCacheEntryAndCompileIfNeeded(state, m_source, this->option());
    if (entry.m_yarrError) {
        m_source = previousSource;
        setOptionValueForGC(previousOptions);
        ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, entry.m_yarrError);
    }

    setLastIndex(state, Value(0));
    yarrPatternSlot() = entry.m_yarrPattern;
    bytecodePatternSlot() = entry.m_bytecodePattern;
}

void RegExpObject::init(ExecutionState& state, String* source, String* option)
{
    Option optionVals = parseOption(state, option);
    internalInit(state, source, optionVals);
    m_optionString = option;
    m_toStringCache.reset();
}

bool RegExpObject::defineOwnProperty(ExecutionState& state, const ObjectPropertyName& P, const ObjectPropertyDescriptor& desc)
{
    bool returnValue = DerivedObject::defineOwnProperty(state, P, desc);
    if (!P.isUIntType() && returnValue) {
        if (P.objectStructurePropertyName().isPlainString()) {
            auto name = P.objectStructurePropertyName().plainString();

            if (name->equals(state.context()->staticStrings().global.string())
                || name->equals(state.context()->staticStrings().ignoreCase.string())
                || name->equals(state.context()->staticStrings().multiline.string())
                || name->equals(state.context()->staticStrings().unicode.string())
                || name->equals(state.context()->staticStrings().sticky.string())
                || name->equals(state.context()->staticStrings().dotAll.string())
                || name->equals(state.context()->staticStrings().source.string())
                || name->equals(state.context()->staticStrings().hasIndices.string())
                || name->equals(state.context()->staticStrings().flags.string())) {
                m_hasOwnPropertyWhichHasDefinedFromRegExpPrototype = true;
            }

            if (name->equals(state.context()->staticStrings().lastIndex.string())) {
                if (!structure()->propertyDescriptor((size_t)ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER).isWritable()) {
                    m_hasNonWritableLastIndexRegExpObject = true;
                }
            }
        }
    }
    return returnValue;
}

RegExpObject::Option RegExpObject::parseOption(ExecutionState& state, String* optionString)
{
    Option tempOption = RegExpObject::Option::None;

    auto bufferAccessData = optionString->bufferAccessData();
    for (size_t i = 0; i < bufferAccessData.length; i++) {
        switch (bufferAccessData.charAt(i)) {
        case 'g':
            if (tempOption & Option::Global)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 'g' flags");
            tempOption = (Option)(tempOption | Option::Global);
            break;
        case 'i':
            if (tempOption & Option::IgnoreCase)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 'i' flags");
            tempOption = (Option)(tempOption | Option::IgnoreCase);
            break;
        case 'm':
            if (tempOption & Option::MultiLine)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 'm' flags");
            tempOption = (Option)(tempOption | Option::MultiLine);
            break;
        case 'u':
            if (tempOption & Option::Unicode)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 'u' flags");
            if (tempOption & Option::UnicodeSets)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp already have 'v' flag");
            tempOption = (Option)(tempOption | Option::Unicode);
            break;
        case 'y':
            if (tempOption & Option::Sticky)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 'y' flags");
            tempOption = (Option)(tempOption | Option::Sticky);
            break;
        case 's':
            if (tempOption & Option::DotAll)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 's' flags");
            tempOption = (Option)(tempOption | Option::DotAll);
            break;
        case 'v':
            if (tempOption & Option::UnicodeSets)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 'v' flags");
            if (tempOption & Option::Unicode)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp already have 'u' flag");
            tempOption = (Option)(tempOption | Option::UnicodeSets);
            break;
        case 'd':
            if (tempOption & Option::HasIndices)
                ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has multiple 'd' flags");
            tempOption = (Option)(tempOption | Option::HasIndices);
            break;
        default:
            ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, "RegExp has invalid flag");
        }
    }

    return tempOption;
}

void RegExpObject::setOption(const Option& option)
{
    Option currentOption = this->option();
    if (((currentOption & Option::MultiLine) != (option & Option::MultiLine))
        || ((currentOption & Option::IgnoreCase) != (option & Option::IgnoreCase))) {
        ASSERT(!yarrPatternSlot());
        bytecodePatternSlot() = NULL;
    }
    setOptionValueForGC(option);
}

void RegExpCacheMap::clear()
{
    m_mruCache.clear();
    RegExpCacheMapData::clear();
}

void RegExpCacheMap::pruneUnused()
{
    for (auto it = begin(); it != end();) {
        if (!it.value()->m_used) {
            it = erase(it);
        } else {
            it.value()->m_used = false;
            ++it;
        }
    }
}

RegExpObject::RegExpCacheEntry& RegExpCacheMap::getCacheEntryAndCompileIfNeeded(ExecutionState& state, String* source, const RegExpObject::Option& option)
{
    RegExpObject::RegExpCacheKey key(source, option);

    auto hit = m_mruCache.lookup(key);
    if (hit) {
        hit.value()->m_used = true;
        return *hit.value();
    }

    RegExpObject::RegExpCacheEntry* entry;
    auto it = RegExpCacheMapData::find(key);
    if (it != end()) {
        entry = it.value();
        entry->m_used = true;
    } else {
        const char* yarrError = nullptr;
        JSC::Yarr::YarrPattern* yarrPattern = nullptr;
        try {
            JSC::Yarr::ErrorCode errorCode = JSC::Yarr::ErrorCode::NoError;
            yarrPattern = new JSC::Yarr::YarrPattern(state.context()->atomicStringMap(), source, WTF::OptionSet<JSC::Yarr::Flags>((JSC::Yarr::Flags)option), errorCode);
            yarrError = JSC::Yarr::errorMessage(errorCode);
        } catch (const std::bad_alloc& e) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "got too complicated RegExp pattern to process");
        }
        // RegExpCacheEntry must live in GC-scanned memory: it holds the only long-lived
        // references to YarrPattern/BytecodePattern, which are themselves GC-collectible
        // (atomic, finalized) types. A plain (non-GC) allocation here would be invisible to
        // Boehm's scan, letting the collector reclaim/finalize them out from under the cache.
        entry = new (GC) RegExpObject::RegExpCacheEntry(yarrError, yarrPattern);
        insert(std::make_pair(key, entry));
    }

    m_mruCache.insert(key, entry);
    return *entry;
}


#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
Optional<const char16_t*> RegExpObject::literalMatchCharacters(ExecutionState& state, size_t& length)
{
    if (option() & (Option::IgnoreCase | Option::Sticky))
        return nullptr;
    if (yarrPatern()->m_numSubpatterns || yarrPatern()->m_containsModifiers)
        return nullptr;
    if ((!bytecodePatternSlot() && !ensureBytecodePattern(state)) || !bytecodePattern()->m_fixedPrefixSearch)
        return nullptr;
    const auto& search = *bytecodePattern()->m_fixedPrefixSearch.value();
    if (search.anchoredStart || search.anchoredEnd || search.atoms.size() != 1 || search.atoms[0].isEmpty())
        return nullptr;
    const auto& atom = search.atoms[0];
    // Long parsed atoms already use Yarr's adaptive search. A forward-only
    // collector would lose that benefit on repeated-prefix inputs.
    if (atom.size() >= 7)
        return nullptr;
    length = atom.size();
    return &atom[0];
}

// Adapted from V8 FindStringIndices / StringReplaceGlobalAtomRegExpWithString:
// collect literal offsets directly, including the first match, without Yarr or
// per-match capture vectors. The caller admits nonempty raw ASCII literals or
// parsed, unanchored atoms without captures, case folding or sticky matching.
// https://github.com/v8/v8/blob/e3e0f1c146fc15721a3e8f539ab412cd70fb1082/src/runtime/runtime-regexp.cc
void RegExpObject::collectLiteralMatches(ExecutionState& state, String* string, const StringBufferAccessData& literal, LiteralMatchIndices& matches)
{
    ASSERT(!(option() & (Option::IgnoreCase | Option::Sticky)));
    ASSERT(literal.length && matches.empty());
    auto& legacy = state.context()->regexpLegacyFeatures();
    legacy.input = string;
    m_lastExecutedString = string;
    const size_t matchLength = literal.length;
    auto input = string->bufferAccessData();
    size_t position = 0;
    if (input.length < matchLength) {
        return;
    }
    if (input.has8BitContent && !literal.has8BitContent) {
        for (size_t i = 0; i < matchLength; ++i) {
            if (literal.bufferAs16Bit[i] > 0xff)
                return;
        }
    }
    const char16_t first = literal.charAt(0);
    while (position <= input.length - matchLength) {
        if (input.has8BitContent) {
            // Dense literals often begin at the next candidate already.
            // Avoid calling the scanner again for that known first character.
            if (static_cast<unsigned char>(input.bufferAs8Bit[position]) != first) {
                Optional<const char*> found = static_cast<const char*>(memchr(input.bufferAs8Bit + position, first, input.length - matchLength - position + 1));
                if (!found) {
                    break;
                }
                position = found.value() - input.bufferAs8Bit;
            }
            bool equal;
            if (literal.has8BitContent) {
                equal = !memcmp(input.bufferAs8Bit + position, literal.bufferAs8Bit, matchLength);
            } else {
                size_t i = 1;
                for (; i < matchLength && static_cast<unsigned char>(input.bufferAs8Bit[position + i]) == literal.bufferAs16Bit[i]; ++i) {}
                equal = i == matchLength;
            }
            if (!equal) {
                ++position;
                continue;
            }
        } else {
            if (input.bufferAs16Bit[position] != first) {
                ++position;
                continue;
            }
            size_t i = 1;
            for (; i < matchLength && input.bufferAs16Bit[position + i] == literal.charAt(i); ++i) {}
            if (i < matchLength) {
                ++position;
                continue;
            }
        }
        matches.push_back(position);
        position += matchLength;
    }
    // Parsed characters belong to the compiled pattern; keep its owner alive
    // across match-buffer growth and any collection that growth may trigger.
    GC_reachable_here(this);
    if (matches.empty()) {
        return;
    }
    const size_t last = matches.back();
    legacy.setLiteralMatch(string, last, last + matchLength);
}

#endif
bool RegExpObject::matchNonGlobally(ExecutionState& state, String* str, RegexMatchResult& matchResult, bool testOnly, size_t startIndex, bool updateLastIndex)
{
    Option prevOption = option();
    setOption((Option)(prevOption & ~Option::Global));
    bool ret = match(state, str, matchResult, testOnly, startIndex, updateLastIndex);
    setOption(prevOption);
    return ret;
}

#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
ALWAYS_INLINE bool RegExpObject::ensureBytecodePattern(ExecutionState& state)
{
    if (!bytecodePatternSlot()) {
        RegExpCacheEntry& entry = state.context()->regexpCache()->getCacheEntryAndCompileIfNeeded(state, m_source, option());
        if (entry.m_yarrError) {
            return false;
        }
        yarrPatternSlot() = entry.m_yarrPattern;

        if (entry.m_bytecodePattern) {
            bytecodePatternSlot() = entry.m_bytecodePattern;
        } else {
            WTF::BumpPointerAllocator* bumpAlloc = ThreadLocal::bumpPointerAllocator();
            JSC::Yarr::ErrorCode errorCode = JSC::Yarr::ErrorCode::NoError;
            std::unique_ptr<JSC::Yarr::BytecodePattern> ownedBytecode = JSC::Yarr::byteCompile(*yarrPatternSlot(), bumpAlloc, errorCode);
            if (errorCode != JSC::Yarr::ErrorCode::NoError) {
                return false;
            }
            bytecodePatternSlot() = ownedBytecode.release();
            entry.m_bytecodePattern = bytecodePatternSlot();
        }
    }
    return true;
}

#endif

bool RegExpObject::match(ExecutionState& state, String* str, RegexMatchResult& matchResult, bool testOnly, size_t startIndex, bool updateLastIndex)
{
    Context::RegExpLegacyFeatures& legacyFeatures = state.context()->regexpLegacyFeatures();
    legacyFeatures.input = str;

    m_lastExecutedString = str;

    if (!bytecodePatternSlot()) {
        RegExpCacheEntry& entry = state.context()->regexpCache()->getCacheEntryAndCompileIfNeeded(state, m_source, option());
        if (entry.m_yarrError) {
            matchResult.m_subPatternNum = 0;
            return false;
        }
        yarrPatternSlot() = entry.m_yarrPattern;

        if (entry.m_bytecodePattern) {
            bytecodePatternSlot() = entry.m_bytecodePattern;
        } else {
            WTF::BumpPointerAllocator* bumpAlloc = ThreadLocal::bumpPointerAllocator();
            JSC::Yarr::ErrorCode errorCode = JSC::Yarr::ErrorCode::NoError;
            std::unique_ptr<JSC::Yarr::BytecodePattern> ownedBytecode = JSC::Yarr::byteCompile(*yarrPatternSlot(), bumpAlloc, errorCode);
            if (errorCode != JSC::Yarr::ErrorCode::NoError) {
                return false;
            }
            bytecodePatternSlot() = ownedBytecode.release();
            entry.m_bytecodePattern = bytecodePatternSlot();
        }
    }

    ASSERT(!!bytecodePatternSlot());
    unsigned subPatternNum = bytecodePatternSlot()->m_body->m_numSubpatterns;
    matchResult.m_subPatternNum = (int)subPatternNum;
    size_t length = str->length();
    size_t start = startIndex;
    unsigned result = 0;
    bool isGlobal = option() & RegExpObject::Option::Global;
    bool isSticky = option() & RegExpObject::Option::Sticky;
    bool gotResult = false;
    // Keep reloadable and compressible input alive while reading its buffer.
    auto strAccessData = str->bufferAccessData();
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    const auto& startFilter = bytecodePatternSlot()->m_startCharFilter;
    // An anchored first-character rejection needs no capture output or
    // backtracking storage. Preserve the same failed-match state updates.
    if (startFilter.fixedPosition && startFilter.valid
        && (start >= length || !startFilter.contains(strAccessData.charAt(start)))) {
        if (updateLastIndex && (isGlobal || isSticky))
            setLastIndex(state, Value(0));
        return matchResult.matchCount();
    }
#endif
    unsigned outputBufLength = std::max((2 * (subPatternNum + 1)), bytecodePatternSlot()->m_offsetsSize);
    size_t outputBufBytes = sizeof(unsigned) * outputBufLength;
    unsigned* outputBuf = ALLOCA_ATOMIC(outputBufBytes, unsigned int);
    ScopedGCBuffer outputBufOwner(outputBufBytes >= ALLOCA_STACK_LIMIT ? outputBuf : nullptr);
    outputBuf[1] = start;
    do {
        start = outputBuf[1];
        memset(outputBuf, -1, sizeof(unsigned) * 2 * (subPatternNum + 1));
        if (start > length) {
            break;
        }
#if defined(ESCARGOT_V8_COMPAT)
        if (UNLIKELY(m_backtrackLimit)) {
            if (strAccessData.has8BitContent)
                result = JSC::Yarr::interpret(bytecodePatternSlot(), (const LChar*)strAccessData.bufferAs8Bit, length, start, outputBuf, m_backtrackLimit);
            else
                result = JSC::Yarr::interpret(bytecodePatternSlot(), (const UChar*)strAccessData.bufferAs16Bit, length, start, outputBuf, m_backtrackLimit);
        } else
#endif
        {
            if (LIKELY(strAccessData.has8BitContent))
                result = JSC::Yarr::interpret(bytecodePatternSlot(), (const LChar*)strAccessData.bufferAs8Bit, length, start, outputBuf);
            else
                result = JSC::Yarr::interpret(bytecodePatternSlot(), (const UChar*)strAccessData.bufferAs16Bit, length, start, outputBuf);
        }

        if (result != JSC::Yarr::offsetNoMatch) {
            gotResult = true;
            unsigned maxMatchedIndex = subPatternNum;

            bool lastParenInvalid = false;
            for (; maxMatchedIndex > 0; maxMatchedIndex--) {
                if (outputBuf[maxMatchedIndex * 2] != std::numeric_limits<unsigned>::max()) {
                    break;
                } else {
                    lastParenInvalid = true;
                }
            }

            bool lastParenValid = !lastParenInvalid && subPatternNum;
            if (UNLIKELY(testOnly)) {
                // outputBuf[1] should be set to lastIndex
                if (updateLastIndex && (isGlobal || isSticky)) {
                    setLastIndex(state, Value(outputBuf[1]));
                }
                legacyFeatures.setMatch(str, outputBuf, maxMatchedIndex, lastParenValid, outputBuf[1]);
                return true;
            }
            legacyFeatures.setMatch(str, outputBuf, maxMatchedIndex, lastParenValid, outputBuf[maxMatchedIndex * 2 + 1]);
            matchResult.appendCaptures(outputBuf);
            if (!isGlobal)
                break;
            if (start == outputBuf[1]) {
                outputBuf[1]++;
                if (outputBuf[1] > length) {
                    break;
                }
            }
        } else {
            break;
        }
    } while (result != JSC::Yarr::offsetNoMatch);

    if (updateLastIndex && !gotResult && (isGlobal || isSticky)) {
        setLastIndex(state, Value(0));
    }

    return matchResult.matchCount();
}

void RegExpObject::createRegexMatchResult(ExecutionState& state, String* str, RegexMatchResult& result)
{
    size_t len = 0, previousLastIndex = 0;
    bool testResult;
    RegexMatchResult temp;
    temp.append(result);
    result.m_matchResults.clear();
    do {
        const size_t maximumReasonableMatchSize = 1000000000;
        if (len > maximumReasonableMatchSize) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "Maximum Reasonable match size exceeded.");
        }

        if (lastIndex().toIndex(state) == previousLastIndex) {
            setLastIndex(state, Value(previousLastIndex++));
        } else {
            previousLastIndex = lastIndex().toIndex(state);
        }

        size_t end = temp.matchAt(0, 0).m_end;
        size_t length = end - temp.matchAt(0, 0).m_start;
        if (!length) {
            if (option() & (Unicode | UnicodeSets))
                end = str->advanceStringIndex(end, true);
            else
                ++end;
        }
        result.append(temp);
        len++;
        temp.m_matchResults.clear();
        testResult = matchNonGlobally(state, str, temp, false, end);
    } while (testResult);
}

ArrayObject* RegExpObject::createRegExpMatchedArray(ExecutionState& state, const RegexMatchResult& result, String* input)
{
    uint64_t len = result.matchCount() * result.captureCount();

    // Like V8 AllocateRegExpResult, initialize a shared result layout and its
    // own values directly instead of transitioning once per named property.
    // https://github.com/v8/v8/blob/15.5.35.20/src/builtins/builtins-regexp-gen.cc
    // Full-input captures already have the required immutable string value.
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
    ArrayObject* arr = ArrayObject::createRegExpResult(state, len, result.matchAt(0, 0).m_start, input, option() & HasIndices);
#else
    ArrayObject* arr = new ArrayObject(state, len);
    arr->directDefineOwnProperty(state, state.context()->staticStrings().index, ObjectPropertyDescriptor(Value(result.matchAt(0, 0).m_start)));
    arr->directDefineOwnProperty(state, state.context()->staticStrings().input, ObjectPropertyDescriptor(Value(input)));
#endif
    auto captureString = [&](const RegexMatchResult::RegexMatchResultPiece& match) -> String* {
#if defined(ENABLE_REGEXP_OPTIMIZATIONS)
        if (!match.m_start && match.m_end == input->length()) {
            return input;
        }
#endif
        return input->substring(match.m_start, match.m_end, &state);
    };

    size_t idx = 0;
    for (unsigned i = 0; i < result.matchCount(); i++) {
        for (unsigned j = 0; j < result.captureCount(); j++) {
            if (result.matchAt(i, j).m_start == std::numeric_limits<unsigned>::max()) {
                arr->defineOwnIndexedPropertyWithoutExpanding(state, idx++, Value());
            } else {
                arr->defineOwnIndexedPropertyWithoutExpanding(state, idx++, Value(captureString(result.matchAt(i, j))));
            }
        }
    }

    if (option() & HasIndices) {
        ArrayObject* indices = new ArrayObject(state, len);
        arr->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().indices), ObjectPropertyDescriptor(Value(indices), ObjectPropertyDescriptor::AllPresent));

        size_t idx = 0;
        for (unsigned i = 0; i < result.matchCount(); i++) {
            for (unsigned j = 0; j < result.captureCount(); j++) {
                if (result.matchAt(i, j).m_start == std::numeric_limits<unsigned>::max()) {
                    indices->defineOwnIndexedPropertyWithoutExpanding(state, idx++, Value());
                } else {
                    ArrayObject* pair = new ArrayObject(state, 2);
                    pair->defineOwnIndexedPropertyWithoutExpanding(state, 0, Value(result.matchAt(i, j).m_start));
                    pair->defineOwnIndexedPropertyWithoutExpanding(state, 1, Value(result.matchAt(i, j).m_end));

                    indices->defineOwnIndexedPropertyWithoutExpanding(state, idx++, Value(pair));
                }
            }
        }

        if (yarrPatternSlot()->m_namedGroupToParenIndices.empty()) {
            indices->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().groups), ObjectPropertyDescriptor(Value(), ObjectPropertyDescriptor::AllPresent));
        } else {
            Object* groups = new Object(state, Object::PrototypeIsNull);
            for (auto it = yarrPatternSlot()->m_captureGroupNames.begin(); it != yarrPatternSlot()->m_captureGroupNames.end(); ++it) {
                auto foundMapElement = yarrPatternSlot()->m_namedGroupToParenIndices.find(*it);
                if (foundMapElement != yarrPatternSlot()->m_namedGroupToParenIndices.end()) {
                    Value value;
                    for (size_t i = 0; i < foundMapElement->second.size(); i++) {
                        Value indexValue = indices->getOwnProperty(state,
                                                                   ObjectPropertyName(state, foundMapElement->second[i]))
                                               .value(state, indices);
                        if (!indexValue.isUndefinedOrNull()) {
                            value = indexValue;
                        }
                    }
                    groups->directDefineOwnProperty(state, ObjectPropertyName(*it),
                                                    ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
                }
            }
            indices->directDefineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().groups), ObjectPropertyDescriptor(Value(groups), ObjectPropertyDescriptor::AllPresent));
        }
    }

#if !defined(ENABLE_REGEXP_OPTIMIZATIONS)
    if (yarrPatternSlot()->m_namedGroupToParenIndices.empty()) {
        arr->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().groups), ObjectPropertyDescriptor(Value(), ObjectPropertyDescriptor::AllPresent));
    }
#endif
    if (!yarrPatternSlot()->m_namedGroupToParenIndices.empty()) {
        Object* groups = new Object(state, Object::PrototypeIsNull);
        for (auto it = yarrPatternSlot()->m_captureGroupNames.begin(); it != yarrPatternSlot()->m_captureGroupNames.end(); ++it) {
            auto foundMapElement = yarrPatternSlot()->m_namedGroupToParenIndices.find(*it);
            if (foundMapElement != yarrPatternSlot()->m_namedGroupToParenIndices.end()) {
                Value value;
                for (size_t i = 0; i < foundMapElement->second.size(); i++) {
                    size_t index = foundMapElement->second[i];
                    Value indexValue = arr->getOwnProperty(state, ObjectPropertyName(state, index)).value(state, arr);

                    if (!indexValue.isUndefinedOrNull()) {
                        value = indexValue;
                    }
                }

                groups->directDefineOwnProperty(state, ObjectPropertyName(*it),
                                                ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
            }
        }
        arr->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().groups), ObjectPropertyDescriptor(Value(groups), ObjectPropertyDescriptor::AllPresent));
    }

    // FIXME RegExp should have own Realm internal slot when allocated
    if (state.context() == this->getFunctionRealm(state)) {
        if (!this->legacyFeaturesEnabled()) {
            state.context()->regexpLegacyFeatures().invalidate();
        }
    }
    return arr;
}

void RegExpObject::pushBackToRegExpMatchedArray(ExecutionState& state, ArrayObject* array, size_t& index, const size_t limit, const RegexMatchResult& result, String* str)
{
    for (unsigned i = 0; i < result.matchCount(); i++) {
        for (unsigned j = 0; j < result.captureCount(); j++) {
            if (i == 0 && j == 0)
                continue;

            if (std::numeric_limits<unsigned>::max() == result.matchAt(i, j).m_start) {
                array->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, Value(index++)), ObjectPropertyDescriptor(Value(), ObjectPropertyDescriptor::AllPresent));
            } else {
                array->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, Value(index++)), ObjectPropertyDescriptor(str->substring(result.matchAt(i, j).m_start, result.matchAt(i, j).m_end, &state), ObjectPropertyDescriptor::AllPresent));
            }
            if (index == limit)
                return;
        }
    }
}

bool RegExpObject::hasPristineBuiltinMethod(ExecutionState& state, Object* obj, PrototypeMethod method)
{
    if (!obj->isRegExpObject()) {
        return false;
    }
    Context* context = state.context();
    // The initial structure holds lastIndex only, so no own property can shadow
    // the prototype's methods.
    if (obj->asRegExpObject()->structure() != context->defaultStructureForRegExpObject()) {
        return false;
    }
    GlobalObject* global = context->globalObject();
    ASSERT(global->regexpPrototype()->isRegExpPrototypeObject());
    RegExpPrototypeObject* prototype = static_cast<RegExpPrototypeObject*>(global->regexpPrototype());
    if (obj->rawInternalPrototypeObject() != static_cast<Object*>(prototype)) {
        return false;
    }
    // Adding, removing or redefining any property replaces the structure, so the
    // same structure means the builtin methods still occupy their installed slots
    // as data properties; only their values could have been overwritten.
    if (prototype->structure() != global->regexpPrototypePristineStructure()) {
        return false;
    }
    const auto& slots = global->regexpPrototypeMethodSlots();
    auto holdsBuiltin = [&](uint32_t slot, FunctionObject* builtin) -> bool {
        Value value = prototype->uncheckedGetOwnDataProperty(slot);
        return value.isObject() && value.asObject() == builtin;
    };
    if (!holdsBuiltin(slots.exec, global->regexpExecMethod())) {
        return false;
    }
    switch (method) {
    case PrototypeMethod::Exec:
        return true;
    case PrototypeMethod::Match:
        return holdsBuiltin(slots.match, global->regexpMatchMethod());
    case PrototypeMethod::MatchAll:
        return holdsBuiltin(slots.matchAll, global->regexpMatchAllMethod());
    case PrototypeMethod::Replace:
        return holdsBuiltin(slots.replace, global->regexpReplaceMethod());
    case PrototypeMethod::Search:
        return holdsBuiltin(slots.search, global->regexpSearchMethod());
    case PrototypeMethod::Split:
        return holdsBuiltin(slots.split, global->regexpSplitMethod());
    }
    return false;
}

bool RegExpObject::hasOwnRegExpProperty(ExecutionState& state, Object* obj)
{
    if (obj->isRegExpObject() && !obj->asRegExpObject()->m_hasOwnPropertyWhichHasDefinedFromRegExpPrototype
        && obj->getPrototypeObject(state) && obj->getPrototypeObject(state)->isRegExpPrototypeObject()) {
        return false;
    }
    return true;
}

String* RegExpObject::regexpSourceValue(ExecutionState& state, Object* obj)
{
    if (!hasOwnRegExpProperty(state, obj)) {
        return obj->asRegExpObject()->source();
    } else {
        return obj->get(state, state.context()->staticStrings().source).value(state, obj).toString(state);
    }
}

Value RegExpObject::regexpFlagsValue(ExecutionState& state, Object* obj)
{
    if (!hasOwnRegExpProperty(state, obj)) {
        return computeRegExpOptionString(state, obj);
    } else {
        return obj->get(state, state.context()->staticStrings().flags).value(state, obj);
    }
}

Optional<String*> RegExpObject::checkRegExpSyntax(String* pattern, String* flags)
{
    JSC::Yarr::ErrorCode errorCode = JSC::Yarr::checkSyntax(pattern, flags);
    if (errorCode != JSC::Yarr::ErrorCode::NoError) {
        auto str = JSC::Yarr::errorMessage(errorCode);
        return String::fromASCII(str, strlen(str));
    }
    return nullptr;
}

uint32_t RegExpObject::getOptions(ExecutionState& state)
{
    if (!hasOwnRegExpProperty(state, this)) {
        return this->asRegExpObject()->option();
    }

    uint32_t options = 0;

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().hasIndices)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::HasIndices;
    }

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().global)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::Global;
    }

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().ignoreCase)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::IgnoreCase;
    }

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().multiline)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::MultiLine;
    }

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().dotAll)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::DotAll;
    }

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().unicode)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::Unicode;
    }

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().unicodeSets)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::UnicodeSets;
    }

    if (this->get(state, ObjectPropertyName(state, state.context()->staticStrings().sticky)).value(state, this).toBoolean()) {
        options |= RegExpObject::Option::Sticky;
    }
    return options;
}

String* RegExpObject::computeRegExpOptionString(ExecutionState& state, Option option)
{
    char flags[8] = { 0 };
    size_t flagsIdx = 0;
    size_t cacheIndex = 0;

    if (option & RegExpObject::Option::HasIndices) {
        flags[flagsIdx++] = 'd';
        cacheIndex |= 1 << 0;
    }

    if (option & RegExpObject::Option::Global) {
        flags[flagsIdx++] = 'g';
        cacheIndex |= 1 << 1;
    }

    if (option & RegExpObject::Option::IgnoreCase) {
        flags[flagsIdx++] = 'i';
        cacheIndex |= 1 << 2;
    }

    if (option & RegExpObject::Option::MultiLine) {
        flags[flagsIdx++] = 'm';
        cacheIndex |= 1 << 3;
    }

    if (option & RegExpObject::Option::DotAll) {
        flags[flagsIdx++] = 's';
        cacheIndex |= 1 << 4;
    }

    if (option & RegExpObject::Option::Unicode) {
        flags[flagsIdx++] = 'u';
        cacheIndex |= 1 << 5;
    }

    if (option & RegExpObject::Option::UnicodeSets) {
        flags[flagsIdx++] = 'v';
        cacheIndex |= 1 << 6;
    }

    if (option & RegExpObject::Option::Sticky) {
        flags[flagsIdx++] = 'y';
        cacheIndex |= 1 << 7;
    }

    ASCIIString* result;
    auto cache = state.context()->vmInstance()->regexpOptionStringCache();
    if (cache[cacheIndex]) {
        result = cache[cacheIndex];
    } else {
        result = cache[cacheIndex] = new ASCIIString(flags, flagsIdx);
    }

    return result;
}

String* RegExpObject::computeRegExpOptionString(ExecutionState& state, Object* obj)
{
    if (!hasOwnRegExpProperty(state, obj)) {
        return computeRegExpOptionString(state, obj->asRegExpObject()->option());
    }

    // Generic path (e.g. the RegExp.prototype.flags getter): each flag
    // property is read from the object, in spec order, so user-defined
    // getters run.
    unsigned int option = RegExpObject::Option::None;

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().hasIndices)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::HasIndices;
    }

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().global)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::Global;
    }

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().ignoreCase)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::IgnoreCase;
    }

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().multiline)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::MultiLine;
    }

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().dotAll)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::DotAll;
    }

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().unicode)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::Unicode;
    }

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().unicodeSets)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::UnicodeSets;
    }

    if (obj->get(state, ObjectPropertyName(state, state.context()->staticStrings().sticky)).value(state, obj).toBoolean()) {
        option |= RegExpObject::Option::Sticky;
    }

    return computeRegExpOptionString(state, static_cast<Option>(option));
}

String* RegExpObject::regexpToString(ExecutionState& state, Object* obj)
{
    // Cache the built string on the RegExpObject itself, but only when the generic get(source)/get(flags)
    // path (which could observe user-defined own properties) isn't in play.
    bool canUseCache = obj->isRegExpObject() && !hasOwnRegExpProperty(state, obj);
    if (canUseCache && obj->asRegExpObject()->m_toStringCache.hasValue()) {
        return obj->asRegExpObject()->m_toStringCache.value();
    }

    StringBuilder builder;
    String* pattern = regexpSourceValue(state, obj);
    Value flagsValue = regexpFlagsValue(state, obj);

    builder.appendString("/", &state);
    builder.appendString(pattern, &state);
    builder.appendString("/", &state);

    if (!flagsValue.isUndefined()) {
        builder.appendString(flagsValue.toString(state), &state);
    } else {
        builder.appendString("\0", &state);
    }

    String* result = builder.finalize(&state);
    if (canUseCache) {
        obj->asRegExpObject()->m_toStringCache = result;
    }
    return result;
}

RegExpStringIteratorObject::RegExpStringIteratorObject(ExecutionState& state, bool global, bool unicode, Object* regexp, String* string)
    : IteratorObject(state, state.context()->globalObject()->regexpStringIteratorPrototype())
    , m_isGlobal(global)
    , m_isUnicode(unicode)
    , m_isDone(false)
    , m_regexp(regexp)
    , m_string(string)
{
}

void* RegExpStringIteratorObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::RegExpStringIteratorObject))) {
        GC_word bitmap[(sizeof(RegExpStringIteratorObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(RegExpStringIteratorObject, m_regexp) / 4);
        GC_set_bit(bitmap, offsetof(RegExpStringIteratorObject, m_string) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::RegExpStringIteratorObject, size, bitmap, sizeof(RegExpStringIteratorObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::RegExpStringIteratorObject, size);
#else
    ASSERT(size == sizeof(RegExpStringIteratorObject));
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word obj_bitmap[GC_BITMAP_SIZE(RegExpStringIteratorObject)] = { 0 };
        fillGCDescriptor(obj_bitmap);
        descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(RegExpStringIteratorObject));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
#endif
}

} // namespace Escargot
