#if defined(ENABLE_ICU) && defined(ENABLE_INTL)
/*
 * Copyright (C) 2015 Andy VanWagoner (thetalecrafter@gmail.com)
 * Copyright (C) 2015 Sukolsak Sakshuwong (sukolsak@gmail.com)
 * Copyright (C) 2016-2023 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */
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

#include "Escargot.h"
#include "runtime/V8UseCounter.h"
#include "runtime/Context.h"
#include "runtime/ExecutionState.h"
#include "runtime/VMInstance.h"
#include "runtime/Value.h"
#include "runtime/DateObject.h"
#include "runtime/ArrayObject.h"
#include "Intl.h"
#include "IntlDateTimeFormat.h"
#include "heap/Heap.h"

#if defined(ENABLE_TEMPORAL)
#include "runtime/TemporalObject.h"
#endif

namespace Escargot {

static const char* const intlDateTimeFormatRelevantExtensionKeys[3] = { "ca", "nu", "hc" };
static size_t intlDateTimeFormatRelevantExtensionKeysLength = 3;
static const size_t indexOfExtensionKeyCa = 0;
static const size_t indexOfExtensionKeyNu = 1;
static const size_t indexOfExtensionKeyHc = 2;
static const double minECMAScriptTime = -8.64E15;

std::vector<std::string> Intl::calendarsForLocale(String* locale, bool includeAlias)
{
    std::vector<std::string> keyLocaleData;
    UErrorCode status = U_ZERO_ERROR;
    UEnumeration* calendars = ucal_getKeywordValuesForLocale("calendar", locale->toUTF8StringData().data(), false, &status);
    ASSERT(U_SUCCESS(status));

    status = U_ZERO_ERROR;
    int32_t nameLength;
    while (const char* availableName = uenum_next(calendars, &nameLength, &status)) {
        ASSERT(U_SUCCESS(status));
        status = U_ZERO_ERROR;
        std::string calendar(availableName, nameLength);
        auto id = Calendar::fromString(calendar);
        if (id) {
            keyLocaleData.push_back(id.value().toString()->toNonGCUTF8StringData());
        }
    }
    uenum_close(calendars);

    if (includeAlias) {
#define DEFINE_FIELD(name, string, icuString, fullName, alias) \
    if (alias) {                                               \
        keyLocaleData.push_back(string);                       \
    }
        CALENDAR_ID_RECORDS(DEFINE_FIELD)
#undef DEFINE_FIELD
    }

    return keyLocaleData;
}

static std::vector<std::string> localeDataDateTimeFormat(String* locale, size_t keyIndex)
{
    std::vector<std::string> keyLocaleData;
    switch (keyIndex) {
    case indexOfExtensionKeyCa:
        keyLocaleData = Intl::calendarsForLocale(locale, true);
        break;
    case indexOfExtensionKeyNu:
        keyLocaleData = Intl::numberingSystemsForLocale(locale);
        break;
    case indexOfExtensionKeyHc:
        // ResolveLocale takes the first value as the default. Japanese uses
        // h11 as its ECMA-402 default 12-hour cycle; all other currently
        // supported locale data keeps h12 as the first 12-hour alternative.
        if (locale->toNonGCUTF8StringData() == "ja" || locale->toNonGCUTF8StringData().compare(0, 3, "ja-") == 0) {
            keyLocaleData.push_back("h11");
        } else {
            keyLocaleData.push_back("h12");
        }
        keyLocaleData.push_back("h12");
        keyLocaleData.push_back("h23");
        keyLocaleData.push_back("h24");
        keyLocaleData.push_back("h11");
        break;
    default:
        ASSERT_NOT_REACHED();
    }
    return keyLocaleData;
}

static bool equalIgnoringASCIICase(String* timeZoneName, const UTF16StringDataNonGCStd& ianaTimeZoneView)
{
    if (timeZoneName->length() != ianaTimeZoneView.size()) {
        return false;
    }
    for (size_t i = 0; i < ianaTimeZoneView.size(); i++) {
        if (tolower(ianaTimeZoneView[i]) != tolower(timeZoneName->charAt(i))) {
            return false;
        }
    }
    return true;
}

template <size_t N>
static Optional<String*> equalIgnoringASCIICase(String* timeZoneName, const char (&str)[N])
{
    if (timeZoneName->length() != N - 1) {
        return NullOption;
    }
    for (size_t i = 0; i < N - 1; i++) {
        if (tolower(str[i]) != tolower(timeZoneName->charAt(i))) {
            return NullOption;
        }
    }
    return String::fromASCII(str);
}

// ICU 72 uses narrowNoBreakSpace (u202F) and thinSpace (u2009) for the output of Intl.DateTimeFormat.
// However, a lot of real world code (websites[1], Node.js modules[2] etc.) strongly assumes that this output
// only contains normal spaces and these code stops working because of parsing failures. As a workaround
// for this issue, this function replaces narrowNoBreakSpace and thinSpace with normal space.
// This behavior is aligned to SpiderMonkey[3] and V8[4].
// [1]: https://bugzilla.mozilla.org/show_bug.cgi?id=1806042
// [2]: https://github.com/nodejs/node/issues/46123
// [3]: https://hg.mozilla.org/mozilla-central/rev/40e2c54d5618
// [4]: https://chromium.googlesource.com/v8/v8/+/bab790f9165f65a44845b4383c8df7c6c32cf4b3
template <typename Container>
static void replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(Container& vector)
{
    // The key of this replacement is that we are not changing size of string.
    // This allows us not to adjust offsets reported from formatToParts / formatRangeToParts
    for (auto& character : vector) {
        if (character == 0x202f || character == 0x2009) {
            character = ' ';
        }
    }
}

static Optional<int64_t> parseUTCOffsetInMinutes(const StringBufferAccessData& buffer)
{
    // UTCOffset :::
    //     TemporalSign Hour
    //     TemporalSign Hour HourSubcomponents[+Extended]
    //     TemporalSign Hour HourSubcomponents[~Extended]
    //
    // TemporalSign :::
    //     ASCIISign
    //     <MINUS>
    //
    // ASCIISign ::: one of
    //     + -
    //
    // Hour :::
    //     0 DecimalDigit
    //     1 DecimalDigit
    //     20
    //     21
    //     22
    //     23
    //
    // HourSubcomponents[Extended] :::
    //     TimeSeparator[?Extended] MinuteSecond
    //
    // TimeSeparator[Extended] :::
    //     [+Extended] :
    //     [~Extended] [empty]
    //
    // MinuteSecond :::
    //     0 DecimalDigit
    //     1 DecimalDigit
    //     2 DecimalDigit
    //     3 DecimalDigit
    //     4 DecimalDigit
    //     5 DecimalDigit

    size_t advance = 0;
    // sign and hour.
    if (buffer.length < 3)
        return NullOption;
    int64_t factor = 1;
    if (buffer.charAt(advance) == '+') {
        advance++;
    } else if (buffer.charAt(advance) == '-') {
        factor = -1;
        advance++;
    } else {
        return NullOption;
    }

    auto firstHourCharacter = buffer.charAt(advance);
    if (!(firstHourCharacter >= '0' && firstHourCharacter <= '2')) {
        return NullOption;
    }

    advance++;
    auto secondHourCharacter = buffer.charAt(advance);
    if (!isASCIIDigit(secondHourCharacter)) {
        return NullOption;
    }
    unsigned hour = (secondHourCharacter - '0') + 10 * (firstHourCharacter - '0');
    if (hour >= 24) {
        return NullOption;
    }
    advance++;

    if (advance == buffer.length) {
        return (hour * 60) * factor;
    }

    if (buffer.charAt(advance) == ':') {
        advance++;
    } else if (!(buffer.charAt(advance) >= '0' && buffer.charAt(advance) <= '5')) {
        if (advance != buffer.length) {
            return NullOption;
        }
        return (hour * 60) * factor;
    }

    if ((buffer.length - advance) < 2) {
        return NullOption;
    }
    auto firstMinuteCharacter = buffer.charAt(advance);
    if (!(firstMinuteCharacter >= '0' && firstMinuteCharacter <= '5')) {
        return NullOption;
    }

    advance++;
    auto secondMinuteCharacter = buffer.charAt(advance);
    if (!isASCIIDigit(secondMinuteCharacter)) {
        return NullOption;
    }
    unsigned minute = (secondMinuteCharacter - '0') + 10 * (firstMinuteCharacter - '0');
    advance++;

    if (advance != buffer.length) {
        return NullOption;
    }

    return (hour * 60 + minute) * factor;
}

static String* canonicalizeTimeZoneName(ExecutionState& state, String* timeZoneName)
{
    // 6.4.1 IsValidTimeZoneName (timeZone)
    // The abstract operation returns true if timeZone, converted to upper case as described in 6.1, is equal to one of the Zone or Link names of the IANA Time Zone Database, converted to upper case as described in 6.1. It returns false otherwise.
    if (auto offset = parseUTCOffsetInMinutes(timeZoneName->bufferAccessData())) {
        int64_t minutes = offset.value();
        int64_t absMinutes = std::abs(minutes);
        std::string tz = (minutes < 0 ? std::string("-") : std::string("+")) + pad('0', 2, std::to_string(absMinutes / 60)) + ':' + pad('0', 2, std::to_string(absMinutes % 60));
        return String::fromASCII(tz.data(), tz.length());
    }

    // skip non-iana names like "ACT" in https://github.com/unicode-org/icu/blob/main/icu4c/source/tools/tzcode/icuzones
    if (timeZoneName->length() == 3) {
        auto c = ISO8601::parseTimeZoneName(timeZoneName);
        if (!c) {
            return String::emptyString();
        }
    }

    // exceptional cases
    Optional<String*> exceptional;
    if ((exceptional = equalIgnoringASCIICase(timeZoneName, "UTC")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "Etc/GMT")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "Etc/UTC")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "GMT")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "Etc/UCT")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "Etc/GMT0")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "Australia/Canberra")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "Atlantic/Jan_Mayen")) || (exceptional = equalIgnoringASCIICase(timeZoneName, "Pacific/Truk"))) {
        return exceptional.value();
    }

    UErrorCode status = U_ZERO_ERROR;
    LocalResourcePointer<UEnumeration> timeZones(ucal_openTimeZones(&status), [](UEnumeration* enumeration) {
        uenum_close(enumeration);
    });
    ASSERT(U_SUCCESS(status));

    String* canonical = String::emptyString();
    do {
        status = U_ZERO_ERROR;
        int32_t ianaTimeZoneLength;
        // Time zone names are respresented as UChar[] in all related ICU apis.
        const UChar* ianaTimeZone = uenum_unext(timeZones.get(), &ianaTimeZoneLength, &status);
        ASSERT(U_SUCCESS(status));

        // End of enumeration.
        if (!ianaTimeZone)
            break;

        UTF16StringDataNonGCStd ianaTimeZoneView((char16_t*)ianaTimeZone, ianaTimeZoneLength);
        if (!equalIgnoringASCIICase(timeZoneName, ianaTimeZoneView))
            continue;
        // ECMA-402 preserves the matching IANA Zone or Link name in
        // [[TimeZone]]. ICU's canonical-ID API would turn links such as
        // Asia/Calcutta into Asia/Kolkata, which is observably incorrect.
        canonical = new UTF16String(ianaTimeZoneView.data(), ianaTimeZoneLength);
    } while (canonical->length() == 0);
    // 4. Return ianaTimeZone.
    return canonical;
}


static void toDateTimeOptionsTest(ExecutionState& state, Value options, AtomicString name, bool& needDefaults)
{
    if (options.asObject()->hasProperty(state, name)) {
        needDefaults = false;
    }
}

static String* defaultTimeZone(ExecutionState& state)
{
    return String::fromUTF8(state.context()->vmInstance()->timezoneID().data(), state.context()->vmInstance()->timezoneID().length());
}

std::string IntlDateTimeFormatObject::readHourCycleFromPattern(const UTF16StringDataNonGCStd& patternString)
{
    bool inQuote = false;
    for (size_t i = 0; i < patternString.length(); i++) {
        auto ch = patternString[i];
        switch (ch) {
        case '\'':
            inQuote = !inQuote;
            break;
        case 'K':
            if (!inQuote) {
                return "h11";
            }
            break;
        case 'h':
            if (!inQuote) {
                return "h12";
            }
            break;
        case 'H':
            if (!inQuote) {
                return "h23";
            }
            break;
        case 'k':
            if (!inQuote) {
                return "h24";
            }
            break;
        }
    }
    return "";
}

UTF16StringDataNonGCStd updateHourCycleInPatternDueToHourCycle(const UTF16StringDataNonGCStd& pattern, String* hc)
{
    char16_t newHcChar;
    bool isH23OrH24 = false;
    if (hc->equals("h11")) {
        newHcChar = 'K';
    } else if (hc->equals("h12")) {
        newHcChar = 'h';
    } else if (hc->equals("h23")) {
        newHcChar = 'H';
        isH23OrH24 = true;
    } else {
        ASSERT(hc->equals("h24"));
        newHcChar = 'k';
        isH23OrH24 = true;
    }
    bool inQuote = false;
    UTF16StringDataNonGCStd result;
    for (size_t i = 0; i < pattern.length(); i++) {
        auto ch = pattern[i];
        switch (ch) {
        case 'a':
        case 'b':
        case 'B':
            if (isH23OrH24) {
                // pass next white space
                if (i + 1 < pattern.length() && pattern[i + 1] == ' ') {
                    i++;
                }
                continue;
            }
            result += ch;
            break;
        case '\'':
            inQuote = !inQuote;
            result += ch;
            break;
        case 'K':
        case 'k':
        case 'H':
        case 'h':
            result += inQuote ? ch : newHcChar;
            break;
        default:
            result += ch;
            break;
        }
    }

    if (isH23OrH24) {
        auto pos = result.find(newHcChar, 0);
        if (pos != SIZE_MAX && (pos + 1) != result.size() && result[pos + 1] != newHcChar) {
            result.insert(pos + result.begin(), newHcChar);
        }
    }

    while (result.size() && result.back() == ' ') {
        result.erase(result.size() - 1);
    }

    return result;
}


static String* icuFieldTypeToPartName(ExecutionState& state, int32_t fieldName)
{
    if (fieldName == -1) {
        return state.context()->staticStrings().lazyLiteral().string();
    }

    switch (static_cast<UDateFormatField>(fieldName)) {
    case UDAT_ERA_FIELD:
        return state.context()->staticStrings().lazyEra().string();
    case UDAT_YEAR_FIELD:
    case UDAT_YEAR_WOY_FIELD:
    case UDAT_EXTENDED_YEAR_FIELD:
        return state.context()->staticStrings().lazyYear().string();
    case UDAT_MONTH_FIELD:
    case UDAT_STANDALONE_MONTH_FIELD:
        return state.context()->staticStrings().lazyMonth().string();
    case UDAT_DATE_FIELD:
    case UDAT_JULIAN_DAY_FIELD:
        return state.context()->staticStrings().lazyDay().string();
    case UDAT_HOUR_OF_DAY1_FIELD:
    case UDAT_HOUR_OF_DAY0_FIELD:
    case UDAT_HOUR1_FIELD:
    case UDAT_HOUR0_FIELD:
        return state.context()->staticStrings().lazyHour().string();
    case UDAT_MINUTE_FIELD:
        return state.context()->staticStrings().lazyMinute().string();
    case UDAT_SECOND_FIELD:
        return state.context()->staticStrings().lazySecond().string();
    case UDAT_DAY_OF_WEEK_FIELD:
    case UDAT_STANDALONE_DAY_FIELD:
    case UDAT_DOW_LOCAL_FIELD:
    case UDAT_DAY_OF_WEEK_IN_MONTH_FIELD:
        return state.context()->staticStrings().lazyWeekday().string();
    case UDAT_AM_PM_FIELD:
    case UDAT_AM_PM_MIDNIGHT_NOON_FIELD:
    case UDAT_FLEXIBLE_DAY_PERIOD_FIELD:
        return state.context()->staticStrings().lazyDayPeriod().string();
    case UDAT_TIMEZONE_FIELD:
    case UDAT_TIMEZONE_RFC_FIELD:
    case UDAT_TIMEZONE_GENERIC_FIELD:
    case UDAT_TIMEZONE_SPECIAL_FIELD:
    case UDAT_TIMEZONE_LOCALIZED_GMT_OFFSET_FIELD:
    case UDAT_TIMEZONE_ISO_FIELD:
    case UDAT_TIMEZONE_ISO_LOCAL_FIELD:
        return state.context()->staticStrings().lazyTimeZoneName().string();
    case UDAT_FRACTIONAL_SECOND_FIELD:
        return state.context()->staticStrings().lazyFractionalSecond().string();
#ifndef UDAT_RELATED_YEAR_FIELD
#define UDAT_RELATED_YEAR_FIELD 34
#endif
    case UDAT_RELATED_YEAR_FIELD:
        return state.context()->staticStrings().lazyRelatedYear().string();
    case UDAT_YEAR_NAME_FIELD:
        return state.context()->staticStrings().lazyYearName().string();

    // Any newer additions to the UDateFormatField enum should just be considered an "unknown" part.
    default:
        return new ASCIIStringFromExternalMemory("unknown");
    }
}

void intlDateTimeFormatClear(void* obj, void* cd)
{
    IntlDateTimeFormatObject* self = reinterpret_cast<IntlDateTimeFormatObject*>(obj);
    self->clearNativeResources();
}

void* IntlDateTimeFormatObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::IntlDateTimeFormatObject))) {
        GC_word bitmap[(sizeof(IntlDateTimeFormatObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        Object::fillCompressedGCDescriptor(bitmap);
#define MARK_INTL_DATE_TIME_FIELD(field) GC_set_bit(bitmap, offsetof(IntlDateTimeFormatObject, field) / 4)
        MARK_INTL_DATE_TIME_FIELD(m_locale);
        MARK_INTL_DATE_TIME_FIELD(m_dataLocale);
        MARK_INTL_DATE_TIME_FIELD(m_calendar);
        MARK_INTL_DATE_TIME_FIELD(m_numberingSystem);
        MARK_INTL_DATE_TIME_FIELD(m_timeZone);
        MARK_INTL_DATE_TIME_FIELD(m_timeZoneICU);
        MARK_INTL_DATE_TIME_FIELD(m_hour12);
        MARK_INTL_DATE_TIME_FIELD(m_era);
        MARK_INTL_DATE_TIME_FIELD(m_year);
        MARK_INTL_DATE_TIME_FIELD(m_month);
        MARK_INTL_DATE_TIME_FIELD(m_weekday);
        MARK_INTL_DATE_TIME_FIELD(m_day);
        MARK_INTL_DATE_TIME_FIELD(m_dayPeriod);
        MARK_INTL_DATE_TIME_FIELD(m_dayPeriodInput);
        MARK_INTL_DATE_TIME_FIELD(m_hour);
        MARK_INTL_DATE_TIME_FIELD(m_hourCycle);
        MARK_INTL_DATE_TIME_FIELD(m_temporalHourCycle);
        MARK_INTL_DATE_TIME_FIELD(m_minute);
        MARK_INTL_DATE_TIME_FIELD(m_second);
        MARK_INTL_DATE_TIME_FIELD(m_timeZoneName);
        MARK_INTL_DATE_TIME_FIELD(m_fractionalSecondDigits);
        MARK_INTL_DATE_TIME_FIELD(m_dateStyle);
        MARK_INTL_DATE_TIME_FIELD(m_timeStyle);
#undef MARK_INTL_DATE_TIME_FIELD
        Heap::initializeCompressedType(Heap::CompressedType::IntlDateTimeFormatObject, size, bitmap, sizeof(IntlDateTimeFormatObject) / 4);
    }
    return Heap::mallocCompressedFinalized(Heap::CompressedType::IntlDateTimeFormatObject, size, intlDateTimeFormatClear);
#else
    constexpr static GC_finalizer_closure data = { intlDateTimeFormatClear };
    return GC_finalized_malloc(size, &data);
#endif
}

void IntlDateTimeFormatObject::clearNativeResources()
{
    if (m_icuDateFormat) {
        udat_close(m_icuDateFormat);
    }
    if (m_icuDateIntervalFormat) {
        udtitvfmt_close(m_icuDateIntervalFormat.value());
    }
}

IntlDateTimeFormatObject::IntlDateTimeFormatObject(ExecutionState& state, Value locales, Value options, Optional<String*> toLocaleStringTimeZone, bool isTemporalToLocaleString)
    : IntlDateTimeFormatObject(state, state.context()->globalObject()->intlDateTimeFormatPrototype(), locales, options, toLocaleStringTimeZone, isTemporalToLocaleString)
{
}

IntlDateTimeFormatObject::IntlDateTimeFormatObject(ExecutionState& state, Object* proto, Value locales, Value options, Optional<String*> toLocaleStringTimeZone, bool isTemporalToLocaleString)
    : DerivedObject(state, proto)
    , m_wasThereNoFormatOption(false)
    , m_isTemporalToLocaleString(isTemporalToLocaleString)
    , m_locale(String::emptyString())
    , m_dataLocale(String::emptyString())
    , m_calendar(String::emptyString())
    , m_numberingSystem(String::emptyString())
    , m_timeZone(String::emptyString())
    , m_timeZoneICU(String::emptyString())
    , m_icuDateFormat(nullptr)
{
    // Let requestedLocales be ? CanonicalizeLocaleList(locales).
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    // CreateDateTimeFormat uses GetOptionsObject; ToDateTimeOptions is only
    // for Date prototype methods and would observe component properties too
    // early.
    options = options.isUndefined() ? Value(new Object(state, Object::PrototypeIsNull)) : options.toObject(state);
    // Let opt be a new Record.
    StringMap opt;
    // Let matcher be ? GetOption(options, "localeMatcher", "string", « "lookup", "best fit" », "best fit").
    // Set opt.[[localeMatcher]] to matcher.
    Value matcherValues[2] = { state.context()->staticStrings().lazyLookup().string(), state.context()->staticStrings().lazyBestFit().string() };
    Value matcher = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyLocaleMatcher().string(), Intl::StringValue, matcherValues, 2, matcherValues[1]);

    // Let calendar be ? GetOption(options, "calendar", "string", undefined, undefined).
    Value calendar = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyCalendar().string(), Intl::StringValue, nullptr, 0, Value());
    // If calendar is not undefined, then
    if (!calendar.isUndefined()) {
        // If calendar does not match the Unicode Locale Identifier type nonterminal, throw a RangeError exception.
        if (!Intl::isValidUnicodeLocaleIdentifierTypeNonterminalOrTypeSequence(calendar.asString())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "The calendar value you gave is not valid");
        }
    }

    // Set opt.[[ca]] to calendar.
    if (!calendar.isUndefined()) {
        auto cal = Intl::canonicalizeCalendarTag(calendar.asString()->toNonGCUTF8StringData());
        opt.insert(std::make_pair("ca", String::fromUTF8(cal.data(), cal.length())));
    }

    // Let numberingSystem be ? GetOption(options, "numberingSystem", "string", undefined, undefined).
    Value numberingSystem = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyNumberingSystem().string(), Intl::StringValue, nullptr, 0, Value());
    // If numberingSystem is not undefined, then
    if (!numberingSystem.isUndefined()) {
        // If numberingSystem does not match the Unicode Locale Identifier type nonterminal, throw a RangeError exception.
        if (!Intl::isValidUnicodeLocaleIdentifierTypeNonterminalOrTypeSequence(numberingSystem.asString())) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "The numberingSystem value you gave is not valid");
        }
    }
    // Set opt.[[nu]] to numberingSystem.
    if (!numberingSystem.isUndefined()) {
        opt.insert(std::make_pair("nu", numberingSystem.toString(state)));
    }

    // Let hour12 be ? GetOption(options, "hour12", "boolean", undefined, undefined).
    Value hour12 = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyHour12().string(), Intl::BooleanValue, nullptr, 0, Value());

    // Let hourCycle be ? GetOption(options, "hourCycle", "string", « "h11", "h12", "h23", "h24" », undefined).
    Value hourCycleValue[4] = { state.context()->staticStrings().lazyH11().string(), state.context()->staticStrings().lazyH12().string(), state.context()->staticStrings().lazyH23().string(), state.context()->staticStrings().lazyH24().string() };
    Value hourCycle = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyHourCycle().string(), Intl::StringValue, hourCycleValue, 4, Value());
    // If hour12 is not undefined, then
    if (!hour12.isUndefined()) {
        // Let hourCycle be null.
        hourCycle = Value(Value::Null);
    }
    // Set opt.[[hc]] to hourCycle.
    if (!hourCycle.isUndefinedOrNull()) {
        opt.insert(std::make_pair("hc", hourCycle.toString(state)));
    }

    // Let localeData be %DateTimeFormat%.[[LocaleData]].
    const auto& availableLocales = state.context()->vmInstance()->intlDateTimeFormatAvailableLocales();
    // Let r be ResolveLocale(%DateTimeFormat%.[[AvailableLocales]], requestedLocales, opt, %DateTimeFormat%.[[RelevantExtensionKeys]], localeData).
    StringMap r = Intl::resolveLocale(state, availableLocales, requestedLocales, opt, intlDateTimeFormatRelevantExtensionKeys, intlDateTimeFormatRelevantExtensionKeysLength, localeDataDateTimeFormat);

    // An option only suppresses the hc Unicode extension when it overrides a
    // different requested value. Keep an equal requested extension in the
    // resolved locale (e.g. `en-u-hc-h23` with { hourCycle: "h23" }).
    bool removeHourCycleExtension = !hour12.isUndefined();
    if (!removeHourCycleExtension && !hourCycle.isUndefinedOrNull()) {
        bool hasMatchingRequestedHourCycle = false;
        for (auto requestedLocale : requestedLocales) {
            auto tag = Intl::canonicalizeLanguageTag(requestedLocale.asString()->toNonGCUTF8StringData());
            for (const auto& extension : tag.unicodeExtension) {
                if (extension.first == "hc" && extension.second == hourCycle.asString()->toNonGCUTF8StringData()) {
                    hasMatchingRequestedHourCycle = true;
                    break;
                }
            }
            if (hasMatchingRequestedHourCycle)
                break;
        }
        removeHourCycleExtension = !hasMatchingRequestedHourCycle;
    }
    if (removeHourCycleExtension) {
        auto iter = r.find("locale");
        String* locale = iter->second;
        iter.value() = Intl::canonicalizeLanguageTag(locale->toNonGCUTF8StringData(), "hc").canonicalizedTag.value();
    }

    // Set dateTimeFormat.[f[Locale]] to r.[[locale]].
    m_locale = r.at("locale");
    // Let calendar be r.[[ca]].
    calendar = r.at("ca");
    // Set dateTimeFormat.[[Calendar]] to calendar.
    m_calendar = calendar.asString();
    // Set dateTimeFormat.[[HourCycle]] to r.[[hc]].
    m_hourCycle = r.at("hc");
    m_temporalHourCycle = m_hourCycle;
    if (!hour12.isUndefined()) {
        m_temporalHourCycle = hour12.asBoolean() ? state.context()->staticStrings().lazyH12().string() : state.context()->staticStrings().lazyH23().string();
    }
    // Set dateTimeFormat.[[NumberingSystem]] to r.[[nu]].
    m_numberingSystem = r.at("nu");

    // Let dataLocale be r.[[dataLocale]].
    Value dataLocale = r.at("dataLocale");
    std::string dataLocaleWithExtensions = dataLocale.toString(state)->toNonGCUTF8StringData() + "-u-ca-" + m_calendar->toNonGCUTF8StringData() + "-nu-" + m_numberingSystem->toNonGCUTF8StringData();

    // Let timeZone be ? Get(options, "timeZone").
    Value timeZone = options.asObject()->get(state, state.context()->staticStrings().lazyTimeZone()).value(state, options.asObject());
    // If timeZone is undefined, then
    if (timeZone.isUndefined()) {
        // If toLocaleStringTimeZone is present, then
        if (toLocaleStringTimeZone) {
            // Set timeZone to toLocaleStringTimeZone.
            timeZone = toLocaleStringTimeZone.value();
        } else {
            // Else,
            // Let timeZone be DefaultTimeZone().
            timeZone = defaultTimeZone(state);
        }
    } else {
        // If toLocaleStringTimeZone is present, throw a TypeError exception.
        if (toLocaleStringTimeZone) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "got invalid timezone value");
        }

        // Else,
        // Let timeZone be ? ToString(timeZone).
        // If the result of IsValidTimeZoneName(timeZone) is false, then Throw a RangeError exception.
        // Let timeZone be CanonicalizeTimeZoneName(timeZone).
        String* tzString = timeZone.toString(state);
        timeZone = canonicalizeTimeZoneName(state, tzString);
        tzString = timeZone.toString(state);
        if (tzString->length() == 0) {
            ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "got invalid timezone value");
        }
    }

    // Set dateTimeFormat.[[TimeZone]] to timeZone.
    if (!timeZone.isUndefined()) {
        m_timeZone = timeZone.asString();
    }

    // Let opt be a new Record.
    opt.clear();

    // Table 4: Components of date and time formats
    // [[Weekday]]     "weekday"   "narrow", "short", "long"
    // [[Era]]     "era"   "narrow", "short", "long"
    // [[Year]]    "year"  "2-digit", "numeric"
    // [[Month]]   "month"     "2-digit", "numeric", "narrow", "short", "long"
    // [[Day]]     "day"   "2-digit", "numeric"
    // [[DayPeriod]]   "dayPeriod"     "narrow", "short", "long"
    // [[Hour]]    "hour"  "2-digit", "numeric"
    // [[Minute]]  "minute"    "2-digit", "numeric"
    // [[Second]]  "second"    "2-digit", "numeric"
    // [[FractionalSecondDigits]]  "fractionalSecondDigits"    1𝔽, 2𝔽, 3𝔽
    // [[TimeZoneName]]    "timeZoneName"  "short", "long", "shortOffset", "longOffset", "shortGeneric", "longGeneric"
    StringBuilder skeletonBuilder;

    String* hour = initDateTimeFormatMainHelper(state, opt, options.asObject(), hour12, skeletonBuilder);
    // A timeZoneName alone does not select fields for a Temporal plain value:
    // it is removed from the plain-value pattern and the value's normal
    // date/time defaults must then be applied.
    m_wasThereNoFormatOption = opt.empty() || (opt.size() == 1 && opt.find("timeZoneName") != opt.end());
    auto dp = opt.at("dayPeriod");
    if (dp->length()) {
        m_dayPeriodInput = dp;
    }

    // Let dataLocaleData be localeData.[[<dataLocale>]].

    matcherValues[0] = state.context()->staticStrings().lazyBasic().string();
    matcher = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyFormatMatcher().string(), Intl::StringValue, matcherValues, 2, matcherValues[1]);

    // Let dateStyle be ? GetOption(options, "dateStyle", "string", « "full", "long", "medium", "short" », undefined).
    // Set dateTimeFormat.[[DateStyle]] to dateStyle.
    Value dateTimeStyleValues[4] = { state.context()->staticStrings().lazyFull().string(), state.context()->staticStrings().lazyLong().string(),
                                     state.context()->staticStrings().lazyMedium().string(), state.context()->staticStrings().lazyShort().string() };
    Value dateStyle = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyDateStyle().string(), Intl::StringValue, dateTimeStyleValues, 4, Value());
    m_dateStyle = dateStyle;
    // Let timeStyle be ? GetOption(options, "timeStyle", "string", « "full", "long", "medium", "short" », undefined).
    Value timeStyle = Intl::getOption(state, options.asObject(), state.context()->staticStrings().lazyTimeStyle().string(), Intl::StringValue, dateTimeStyleValues, 4, Value());
    // Set dateTimeFormat.[[TimeStyle]] to timeStyle.
    m_timeStyle = timeStyle;

    // If no component or style option was supplied, CreateDateTimeFormat
    // supplies the default date fields. Keep m_wasThereNoFormatOption true:
    // Temporal formatting uses it to distinguish these implicit Date defaults
    // from fields explicitly requested by the caller.
#if defined(ESCARGOT_V8_COMPAT)
    if (!dateStyle.isUndefined() || !timeStyle.isUndefined())
        V8UseCounter::count(state, V8UseCounter::kDateTimeFormatDateTimeStyle);
#endif
    if (m_wasThereNoFormatOption && dateStyle.isUndefined() && timeStyle.isUndefined()) {
        String* numeric = state.context()->staticStrings().lazyNumeric().string();
        opt.insert(std::make_pair("year", numeric));
        opt.insert(std::make_pair("month", numeric));
        opt.insert(std::make_pair("day", numeric));
        skeletonBuilder.appendString("yMd");
    }

    m_dataLocale = String::fromUTF8(dataLocaleWithExtensions.data(), dataLocaleWithExtensions.size());

    auto result = initDateTimeFormatOtherHelper(state, this, m_dataLocale, m_timeZone, dateStyle, timeStyle, hourCycle, m_hourCycle, hour12, hour, opt, skeletonBuilder);
    m_hourCycle = result.newHourCycle;
    m_timeZoneICU = result.timeZoneICU.value();
    m_icuDateFormat = result.icuDateFormat.value();
}

String* IntlDateTimeFormatObject::initDateTimeFormatMainHelper(ExecutionState& state, StringMap& opt, Object* options, const Value& hour12, StringBuilder& skeletonBuilder)
{
    std::function<void(String * prop, Value * values, size_t valuesSize)> doTable4 = [&](String* prop, Value* values, size_t valuesSize) {
        Value value = Intl::getOption(state, options, prop, Intl::StringValue, values, valuesSize, Value());
        // Set opt.[[<prop>]] to value.
        if (!value.isUndefined()) {
            opt.insert(std::make_pair(prop->toNonGCUTF8StringData(), value.toString(state)));
        }
    };
    // For each row of Table 4, except the header row, in table order, do
    // Let prop be the name given in the Property column of the row.
    // If prop is "fractionalSecondDigits", then
    //   Let value be ? GetNumberOption(options, "fractionalSecondDigits", 1, 3, undefined).
    // Else,
    //   Let value be ? GetOption(options, prop, "string", « the strings given in the Values column of the row », undefined).
    // Set opt.[[<prop>]] to value.

    Value narrowShortLongValues[3] = { state.context()->staticStrings().lazyNarrow().string(), state.context()->staticStrings().lazyShort().string(), state.context()->staticStrings().lazyLong().string() };

    doTable4(state.context()->staticStrings().lazyWeekday().string(), narrowShortLongValues, 3);

    String* ret = opt.at("weekday");

    if (ret->equals("narrow")) {
        skeletonBuilder.appendString("EEEEE");
    } else if (ret->equals("short")) {
        skeletonBuilder.appendString("EEE");
    } else if (ret->equals("long")) {
        skeletonBuilder.appendString("EEEE");
    }

    doTable4(state.context()->staticStrings().lazyEra().string(), narrowShortLongValues, 3);

    ret = opt.at("era");
    if (ret->equals("narrow")) {
        skeletonBuilder.appendString("GGGGG");
    } else if (ret->equals("short")) {
        skeletonBuilder.appendString("GGG");
    } else if (ret->equals("long")) {
        skeletonBuilder.appendString("GGGG");
    }

    Value twoDightNumericValues[2] = { state.context()->staticStrings().lazyTwoDigit().string(), state.context()->staticStrings().lazyNumeric().string() };
    doTable4(state.context()->staticStrings().lazyYear().string(), twoDightNumericValues, 2);

    ret = opt.at("year");
    if (ret->equals("2-digit")) {
        skeletonBuilder.appendString("yy");
    } else if (ret->equals("numeric")) {
        skeletonBuilder.appendString("y");
    }

    Value allValues[5] = { state.context()->staticStrings().lazyTwoDigit().string(), state.context()->staticStrings().lazyNumeric().string(), state.context()->staticStrings().lazyNarrow().string(), state.context()->staticStrings().lazyShort().string(), state.context()->staticStrings().lazyLong().string() };
    doTable4(state.context()->staticStrings().lazyMonth().string(), allValues, 5);

    ret = opt.at("month");
    if (ret->equals("2-digit")) {
        skeletonBuilder.appendString("MM");
    } else if (ret->equals("numeric")) {
        skeletonBuilder.appendString("M");
    } else if (ret->equals("narrow")) {
        skeletonBuilder.appendString("MMMMM");
    } else if (ret->equals("short")) {
        skeletonBuilder.appendString("MMM");
    } else if (ret->equals("long")) {
        skeletonBuilder.appendString("MMMM");
    }

    doTable4(state.context()->staticStrings().lazyDay().string(), twoDightNumericValues, 2);

    ret = opt.at("day");
    if (ret->equals("2-digit")) {
        skeletonBuilder.appendString("dd");
    } else if (ret->equals("numeric")) {
        skeletonBuilder.appendString("d");
    }

    doTable4(state.context()->staticStrings().lazyDayPeriod().string(), narrowShortLongValues, 3);
    String* dayPeriodString = opt.at("dayPeriod");

    doTable4(state.context()->staticStrings().lazyHour().string(), twoDightNumericValues, 2);

    String* hour = ret = opt.at("hour");
    Value hr12Value = hour12;
    bool isHour12Undefined = hr12Value.isUndefined();
    bool hr12 = hr12Value.toBoolean();

    if (isHour12Undefined) {
        if (ret->equals("2-digit"))
            skeletonBuilder.appendString("jj");
        else if (ret->equals("numeric"))
            skeletonBuilder.appendChar('j');
    } else if (hr12) {
        if (ret->equals("2-digit"))
            skeletonBuilder.appendString("hh");
        else if (ret->equals("numeric"))
            skeletonBuilder.appendChar('h');
    } else {
        if (ret->equals("2-digit"))
            skeletonBuilder.appendString("HH");
        else if (ret->equals("numeric"))
            skeletonBuilder.appendChar('H');
    }

    // dayPeriod must be set after setting hour.
    // https://unicode-org.atlassian.net/browse/ICU-20731
    if (dayPeriodString->equals("narrow")) {
        skeletonBuilder.appendString("BBBBB");
    } else if (dayPeriodString->equals("short")) {
        skeletonBuilder.appendString("B");
    } else if (dayPeriodString->equals("long")) {
        skeletonBuilder.appendString("BBBB");
    }

    doTable4(state.context()->staticStrings().lazyMinute().string(), twoDightNumericValues, 2);

    ret = opt.at("minute");
    if (ret->equals("2-digit")) {
        skeletonBuilder.appendString("mm");
    } else if (ret->equals("numeric")) {
        skeletonBuilder.appendString("m");
    }

    doTable4(state.context()->staticStrings().lazySecond().string(), twoDightNumericValues, 2);

    ret = opt.at("second");
    if (ret->equals("2-digit")) {
        skeletonBuilder.appendString("ss");
    } else if (ret->equals("numeric")) {
        skeletonBuilder.appendString("s");
    }

    Value fractionalSecondDigits = Intl::getNumberOption(state, options, state.context()->staticStrings().lazyFractionalSecondDigits().string(), 1, 3, Value());
    if (!fractionalSecondDigits.isUndefined()) {
        for (double i = 0; i < fractionalSecondDigits.asNumber(); i++) {
            skeletonBuilder.appendString("S");
        }
        opt.insert(std::make_pair("fractionalSecondDigits", fractionalSecondDigits.toString(state)));
    }

    Value shortLongValues[] = { state.context()->staticStrings().lazyShort().string(),
                                state.context()->staticStrings().lazyLong().string(),
                                state.context()->staticStrings().lazyShortOffset().string(),
                                state.context()->staticStrings().lazyLongOffset().string(),
                                state.context()->staticStrings().lazyShortGeneric().string(),
                                state.context()->staticStrings().lazyLongGeneric().string() };
    doTable4(state.context()->staticStrings().lazyTimeZoneName().string(), shortLongValues, 6);

    ret = opt.at("timeZoneName");
    if (ret->equals("short")) {
        skeletonBuilder.appendString("z");
    } else if (ret->equals("long")) {
        skeletonBuilder.appendString("zzzz");
    } else if (ret->equals("shortOffset")) {
        skeletonBuilder.appendString("O");
    } else if (ret->equals("longOffset")) {
        skeletonBuilder.appendString("OOOO");
    } else if (ret->equals("shortGeneric")) {
        skeletonBuilder.appendString("v");
    } else if (ret->equals("longGeneric")) {
        skeletonBuilder.appendString("vvvv");
    }

    return hour;
}

IntlDateTimeFormatObject::DateTimeFormatOtherHelperResult IntlDateTimeFormatObject::initDateTimeFormatOtherHelper(ExecutionState& state, Optional<IntlDateTimeFormatObject*> dateObject, const Value& dataLocale, String* timeZone, const Value& dateStyle, const Value& timeStyle, const Value& computedHourCycle, const Value& hourCycle, const Value& hour12, String* hour, const StringMap& opt, StringBuilder& skeletonBuilder, bool ignoreDay, bool ignoreYear, bool ignoreTimeZone)
{
    UErrorCode status = U_ZERO_ERROR;
    UTF16StringData skeleton;
    UTF16StringDataNonGCStd patternBuffer;

    auto u8DataLocale = dataLocale.toString(state)->toUTF8StringData();

    LocalResourcePointer<UDateTimePatternGenerator> generator(udatpg_open(u8DataLocale.data(), &status),
                                                              [](UDateTimePatternGenerator* d) { udatpg_close(d); });
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateTimeFormat");
        return {};
    }

    // If dateStyle is not undefined or timeStyle is not undefined, then
    if (!dateStyle.isUndefined() || !timeStyle.isUndefined()) {
        // For each row in Table 4, except the header row, do
        // Let prop be the name given in the Property column of the row.
        // Let p be opt.[[<prop>]].
        // If p is not undefined, then Throw a TypeError exception.
        auto iter = opt.begin();
        while (iter != opt.end()) {
            if (iter->second->length()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "dateStyle and timeStyle may not be used with other DateTimeFormat options");
            }
            iter++;
        }
        // Let styles be dataLocaleData.[[styles]].[[<calendar>]].
        // Let bestFormat be DateTimeStyleFormat(dateStyle, timeStyle, styles).

        auto convertFormatStyle = [](Value s) -> UDateFormatStyle {
            if (s.isString()) {
                String* style = s.asString();
                if (style->equals("full")) {
                    return UDAT_FULL;
                } else if (style->equals("long")) {
                    return UDAT_LONG;
                } else if (style->equals("medium")) {
                    return UDAT_MEDIUM;
                } else if (style->equals("short")) {
                    return UDAT_SHORT;
                }
            }
            return UDAT_NONE;
        };

        status = U_ZERO_ERROR;
        LocalResourcePointer<UDateFormat> dateFormatFromStyle(
            udat_open(convertFormatStyle(timeStyle), convertFormatStyle(dateStyle), u8DataLocale.data(), timeZone->toUTF16StringData().data(), timeZone->length(), nullptr, -1, &status),
            [](UDateFormat* fmt) { udat_close(fmt); });

        if (U_FAILURE(status)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateTimeFormat");
            return {};
        }

        auto toPatternResult = INTL_ICU_STRING_BUFFER_OPERATION(udat_toPattern, dateFormatFromStyle.get(), false);
        patternBuffer = std::move(toPatternResult.second);
        replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(patternBuffer);
        if (U_FAILURE(toPatternResult.first)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateTimeFormat");
            return {};
        }

        // It is possible that timeStyle includes dayPeriod, which is sensitive to hour-cycle.
        // If dayPeriod is included, just replacing hour based on hourCycle / hour12 produces strange results.
        // Let's consider about the example. The formatted result looks like "02:12:47 PM Coordinated Universal Time"
        // If we simply replace 02 to 14, this becomes "14:12:47 PM Coordinated Universal Time", this looks strange since "PM" is unnecessary!
        //
        // If the generated pattern's hour12 does not match against the option's one, we retrieve skeleton from the pattern, enforcing hour-cycle,
        // and re-generating the best pattern from the modified skeleton. ICU will look into the generated skeleton, and pick the best format for the request.
        // We do not care about h11 vs. h12 and h23 vs. h24 difference here since this will be later adjusted by replaceHourCycleInPattern.
        //
        // test262/test/intl402/DateTimeFormat/prototype/format/timedatestyle-en.js includes the test for this behavior.
        if (!timeStyle.isUndefined() && (!computedHourCycle.isUndefinedOrNull() || !hour12.isUndefined())) {
            bool isHour12 = computedHourCycle.isString() && (computedHourCycle.asString()->equals("h11") || computedHourCycle.asString()->equals("h12"));
            bool specifiedHour12 = false;
            // If hour12 is specified, we prefer it and ignore hourCycle.
            if (!hour12.isUndefined()) {
                specifiedHour12 = hour12.asBoolean();
            } else {
                specifiedHour12 = isHour12;
            }
            std::string extractedHourCycle = readHourCycleFromPattern(patternBuffer);
            if (extractedHourCycle.size() && (extractedHourCycle == "h11" || extractedHourCycle == "h12") != specifiedHour12) {
                auto getSkeletonResult = INTL_ICU_STRING_BUFFER_OPERATION(udatpg_getSkeleton, nullptr, (UChar*)patternBuffer.data(), patternBuffer.size());
                if (U_FAILURE(getSkeletonResult.first)) {
                    ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateTimeFormat");
                    return {};
                }

                UTF16StringDataNonGCStd skeleton = std::move(getSkeletonResult.second);
                for (size_t i = 0; i < skeleton.size(); i++) {
                    auto ch = skeleton[i];
                    if (ch == 'h' || ch == 'H' || ch == 'j') {
                        if (specifiedHour12) {
                            skeleton[i] = 'H';
                        } else {
                            skeleton[i] = 'h';
                        }
                    }
                }

                auto getBestPatternWithOptionsResult = INTL_ICU_STRING_BUFFER_OPERATION(udatpg_getBestPatternWithOptions, generator.get(), (UChar*)skeleton.data(), skeleton.length(), UDATPG_MATCH_HOUR_FIELD_LENGTH);
                if (U_FAILURE(getBestPatternWithOptionsResult.first)) {
                    ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateTimeFormat");
                    return {};
                }
                patternBuffer = std::move(getBestPatternWithOptionsResult.second);
                replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(patternBuffer);
            }
        }

    } else {
        // Else,
        // Let formats be dataLocaleData.[[formats]].[[<calendar>]].
        // If matcher is "basic", then
        // Let bestFormat be BasicFormatMatcher(opt, formats).
        // Else,
        // Let bestFormat be BestFitFormatMatcher(opt, formats).
        skeleton = skeletonBuilder.finalize()->toUTF16StringData();
        auto getBestPatternWithOptionsResult = INTL_ICU_STRING_BUFFER_OPERATION(udatpg_getBestPatternWithOptions, generator.get(), (UChar*)skeleton.data(), skeleton.length(), UDATPG_MATCH_HOUR_FIELD_LENGTH);
        if (U_FAILURE(getBestPatternWithOptionsResult.first)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateTimeFormat");
            return {};
        }
        patternBuffer = std::move(getBestPatternWithOptionsResult.second);
        replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(patternBuffer);
    }

    Value hourCycleBefore = hourCycle;
    Value hourCycleAfter = hourCycleBefore;
    // If dateTimeFormat.[[Hour]] is not undefined, then
    // A timeStyle supplies an hour field through its selected pattern even
    // though no explicit `hour` option was present. It therefore has the
    // same resolved HourCycle/Hour12 semantics as an explicit hour field.
    bool hasHourOption = hour->length() || !timeStyle.isUndefined();
    if (hasHourOption) {
        // Let hcDefault be dataLocaleData.[[hourCycle]].
        UTF16StringDataNonGCStd patternBuffer;
        auto getBestPatternResult = INTL_ICU_STRING_BUFFER_OPERATION(udatpg_getBestPattern, generator.get(), u"jjmm", 4);
        ASSERT(U_SUCCESS(getBestPatternResult.first));
        patternBuffer = std::move(getBestPatternResult.second);
        replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(patternBuffer);
        auto hcDefault = readHourCycleFromPattern(patternBuffer);
        // Let hc be dateTimeFormat.[[HourCycle]].
        auto hc = hourCycle;
        // If hc is null, then
        if (Value(hc).isUndefined()) {
            // Set hc to hcDefault.
            hc = String::fromUTF8(hcDefault.data(), hcDefault.size());
        }
        // If hour12 is not undefined, then
        if (!hour12.isUndefined()) {
            // If hour12 is true, then
            if (hour12.asBoolean()) {
                // ECMA-402 locale data uses h11 only for Japanese in the
                // supported locale set; ICU's default j-hour pattern alone
                // cannot distinguish this from locales whose requested
                // 12-hour cycle is h12 (for example fr and it).
                auto localeName = dataLocale.toString(state)->toNonGCUTF8StringData();
                hc = localeName == "ja" || localeName.compare(0, 3, "ja-") == 0
                    ? state.context()->staticStrings().lazyH11().string()
                    : state.context()->staticStrings().lazyH12().string();
            } else {
                // ECMA-402 uses h23 for hour12: false in every locale.
                hc = state.context()->staticStrings().lazyH23().string();
            }
        }

        // Let dateTimeFormat.[[HourCycle]] to hc.
        // If dateTimeformat.[[HourCycle]] is "h11" or "h12", then
        //   Let pattern be bestFormat.[[pattern12]].
        //   Let rangePatterns be bestFormat.[[rangePatterns12]].
        // Else,
        //   Let pattern be bestFormat.[[pattern]].
        //   Let rangePatterns be bestFormat.[[rangePatterns]].
        hourCycleAfter = hc;
    } else {
        // Set dateTimeFormat.[[HourCycle]] to undefined.
        // Let pattern be bestFormat.[[pattern]].
        // Let rangePatterns be bestFormat.[[rangePatterns]].
        hourCycleAfter = Value();
    }

    // Set dateTimeFormat.[[Pattern]] to pattern.
    // Set dateTimeFormat.[[RangePatterns]] to rangePatterns.
    // Return dateTimeFormat.
    Value hc = hourCycleAfter;
    if (!hc.isString() && hourCycleBefore.isString()) {
        hc = hourCycleBefore.asString();
    }
    // After generating pattern from skeleton, we need to change h11 vs. h12 and h23 vs. h24 if hourCycle is specified.
    if (!Value(hc).isUndefined()) {
        patternBuffer = updateHourCycleInPatternDueToHourCycle(patternBuffer, Value(hc).asString());
    }

    // For each row in Table 4, except the header row, in table order, do
    // Let prop be the name given in the Property column of the row.
    // If bestFormat has a field [[<prop>]], then
    // Let p be bestFormat.[[<prop>]].
    // Set dateTimeFormat's internal slot whose name is the Internal Slot column of the row to p.
    if (dateObject) {
        dateObject->setDateFromPattern(state, patternBuffer, hasHourOption);
    }

    status = U_ZERO_ERROR;
    UTF16StringData timeZoneView = timeZone->toUTF16StringData();
    // Plain Temporal values are formatted as their ISO fields, not as an
    // instant interpreted in DateTimeFormat object's [[TimeZone]].
    if (ignoreTimeZone) {
        timeZoneView = state.context()->staticStrings().UTC.string()->toUTF16StringData();
    }
    if (auto offset = parseUTCOffsetInMinutes((UTF16String(timeZoneView.data(), timeZoneView.length())).bufferAccessData())) {
        int64_t minutes = offset.value();
        int64_t absMinutes = std::abs(minutes);
        std::string timeZoneForICU = std::string("GMT") + (minutes < 0 ? "-" : "+")
            + pad('0', 2, std::to_string(absMinutes / 60)) + pad('0', 2, std::to_string(absMinutes % 60));
        timeZoneView = utf8StringToUTF16String(timeZoneForICU.data(), timeZoneForICU.length());
    }

    auto replacePattern = [](UTF16StringDataNonGCStd& patternBuffer, char16_t big, char16_t small) -> UTF16StringDataNonGCStd {
        auto replaceString = [](UTF16StringDataNonGCStd& subject, const UTF16StringDataNonGCStd& search, const UTF16StringDataNonGCStd& replace) -> UTF16StringDataNonGCStd {
            size_t pos = 0;
            while ((pos = subject.find(search, pos)) != UTF16StringDataNonGCStd::npos) {
                subject.replace(pos, search.length(), replace);
                pos += replace.length();
            }
            return subject;
        };

        patternBuffer = replaceString(patternBuffer, UTF16StringDataNonGCStd(&big, 1), UTF16StringDataNonGCStd(&small, 1));

        Optional<size_t> removeStart;
        Optional<size_t> removeEnd;

        int patternLength = patternBuffer.size();
        for (int i = 0; i < patternLength; i++) {
            auto c = patternBuffer[i];
            if (c == small) {
                removeStart = i;
                removeEnd = i + 1;

                for (int j = i - 1; j >= 0; j--) {
                    auto c = patternBuffer[j];
                    if (c == '/' || c == ',' || c == '.') {
                        removeStart = j;
                        break;
                    } else {
                        break;
                    }
                }

                for (int j = i + 1; j < patternLength; j++) {
                    auto c = patternBuffer[j];
                    if (c == ' ') {
                        removeEnd = j + 1;
                        break;
                    } else if (c == small) {
                        removeEnd = j + 1;
                    }
                }
                break;
            }
        }

        if (removeStart && removeEnd) {
            patternBuffer.replace(removeStart.value(), removeEnd.value() - removeStart.value(), u"");
        }

        patternBuffer = replaceString(patternBuffer, u"  ", u" ");
        while (patternBuffer.size() && (patternBuffer.back() == ' ' || patternBuffer.back() == ',' || patternBuffer.back() == '/' || patternBuffer.back() == '.')) {
            patternBuffer.pop_back();
        }

        while (patternBuffer.size() && patternBuffer.front() == ' ') {
            patternBuffer.erase(patternBuffer.begin());
        }

        return patternBuffer;
    };

    if (ignoreDay) {
        patternBuffer = replacePattern(patternBuffer, 'D', 'd');
        patternBuffer = replacePattern(patternBuffer, 'E', 'e');
        patternBuffer = replacePattern(patternBuffer, 'C', 'c');
    }

    if (ignoreYear) {
        patternBuffer = replacePattern(patternBuffer, 'Y', 'y');
        patternBuffer = replacePattern(patternBuffer, 'U', 'u');
        patternBuffer = replacePattern(patternBuffer, 'G', 'g');
        patternBuffer = replacePattern(patternBuffer, 'R', 'r');
    }

    if (ignoreTimeZone) {
        patternBuffer = replacePattern(patternBuffer, 'Z', 'z');
        patternBuffer = replacePattern(patternBuffer, 'O', 'o');
        patternBuffer = replacePattern(patternBuffer, 'V', 'v');
        patternBuffer = replacePattern(patternBuffer, 'X', 'x');
    }

    auto timeZoneICU = new UTF16String(std::move(timeZoneView));
    auto icuDateFormat = udat_open(UDAT_PATTERN, UDAT_PATTERN, u8DataLocale.data(), timeZoneICU->bufferAccessData().bufferAs16Bit,
                                   timeZoneICU->length(), (UChar*)patternBuffer.data(), patternBuffer.length(), &status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateTimeFormat");
        return {};
    }

    status = U_ZERO_ERROR;
    UCalendar* cal = const_cast<UCalendar*>(udat_getCalendar(icuDateFormat));
    std::string type(ucal_getType(cal, &status));
    if (status == U_ZERO_ERROR && (type == "gregorian" || type == "iso8601")) {
        ucal_setGregorianChange(cal, minECMAScriptTime, &status);
    }

    return {
        icuDateFormat,
        hourCycleAfter,
        timeZoneICU
    };
}

void IntlDateTimeFormatObject::setDateFromPattern(ExecutionState& state, UTF16StringDataNonGCStd& patternBuffer, bool hasHourOption)
{
    bool inQuote = false;
    unsigned length = patternBuffer.length();
    for (unsigned i = 0; i < length; ++i) {
        char16_t currentCharacter = patternBuffer[i];

        if (currentCharacter == '\'') {
            inQuote = !inQuote;
        }

        if (!isASCIIAlpha(currentCharacter))
            continue;

        unsigned count = 1;
        while (i + 1 < length && patternBuffer[i + 1] == currentCharacter) {
            ++count;
            ++i;
        }

        if (hasHourOption && !inQuote) {
            if (currentCharacter == 'h' || currentCharacter == 'K') {
                m_hour12 = Value(true);
            } else if (currentCharacter == 'H' || currentCharacter == 'k') {
                m_hour12 = Value(false);
            }
        }

        switch (currentCharacter) {
        case 'G':
            if (count <= 3) {
                m_era = state.context()->staticStrings().lazyShort().string();
            } else if (count == 4) {
                m_era = state.context()->staticStrings().lazyLong().string();
            } else if (count == 5) {
                m_era = state.context()->staticStrings().lazyNarrow().string();
            }
            break;
        case 'y':
            if (count == 1) {
                m_year = state.context()->staticStrings().lazyNumeric().string();
            } else if (count == 2) {
                m_year = state.context()->staticStrings().lazyTwoDigit().string();
            }
            break;
        case 'M':
        case 'L':
            if (count == 1) {
                m_month = state.context()->staticStrings().lazyNumeric().string();
            } else if (count == 2) {
                m_month = state.context()->staticStrings().lazyTwoDigit().string();
            } else if (count == 3) {
                m_month = state.context()->staticStrings().lazyShort().string();
            } else if (count == 4) {
                m_month = state.context()->staticStrings().lazyLong().string();
            } else if (count == 5) {
                m_month = state.context()->staticStrings().lazyNarrow().string();
            }
            break;
        case 'E':
        case 'e':
        case 'c':
            if (count <= 3) {
                m_weekday = state.context()->staticStrings().lazyShort().string();
            } else if (count == 4) {
                m_weekday = state.context()->staticStrings().lazyLong().string();
            } else if (count == 5) {
                m_weekday = state.context()->staticStrings().lazyNarrow().string();
            }
            break;
        case 'd':
            if (count == 1) {
                m_day = state.context()->staticStrings().lazyNumeric().string();
            } else if (count == 2) {
                m_day = state.context()->staticStrings().lazyTwoDigit().string();
            }
            break;
        case 'a':
        case 'b':
        case 'B':
            if (count <= 3) {
                m_dayPeriod = state.context()->staticStrings().lazyShort().string();
            } else if (count == 4) {
                m_dayPeriod = state.context()->staticStrings().lazyLong().string();
            } else if (count == 5) {
                m_dayPeriod = state.context()->staticStrings().lazyNarrow().string();
            }
            break;
        case 'h':
        case 'H':
        case 'k':
        case 'K':
            if (count == 1) {
                m_hour = state.context()->staticStrings().lazyNumeric().string();
            } else if (count == 2) {
                m_hour = state.context()->staticStrings().lazyTwoDigit().string();
            }
            break;
        case 'm':
            if (count == 1) {
                m_minute = state.context()->staticStrings().lazyNumeric().string();
            } else if (count == 2) {
                m_minute = state.context()->staticStrings().lazyTwoDigit().string();
            }
            break;
        case 's':
            if (count == 1) {
                m_second = state.context()->staticStrings().lazyNumeric().string();
            } else if (count == 2) {
                m_second = state.context()->staticStrings().lazyTwoDigit().string();
            }
            break;
        case 'z':
        case 'V':
            if (count == 1) {
                m_timeZoneName = state.context()->staticStrings().lazyShort().string();
            } else if (count == 4) {
                m_timeZoneName = state.context()->staticStrings().lazyLong().string();
            }
            break;
        case 'O':
            if (count == 1) {
                m_timeZoneName = state.context()->staticStrings().lazyShortOffset().string();
            } else if (count == 4) {
                m_timeZoneName = state.context()->staticStrings().lazyLongOffset().string();
            }
            break;
        case 'v':
            if (count == 1) {
                m_timeZoneName = state.context()->staticStrings().lazyShortGeneric().string();
            } else if (count == 4) {
                m_timeZoneName = state.context()->staticStrings().lazyLongGeneric().string();
            }
            break;
        case 'S':
            m_fractionalSecondDigits = Value(count);
            break;
        }
    }
}

std::tuple<double, LocalResourcePointer<UDateFormat>, bool> IntlDateTimeFormatObject::icuFormatTemporalHelper(ExecutionState& state, Value value, bool allowZonedDateTime)
{
    LocalResourcePointer<UDateFormat> newFormatHolder(nullptr, [](UDateFormat* fmt) {
        udat_close(fmt);
    });

    double x;
    bool isPlainTemporal = false;
    if (value.isUndefined()) {
        x = DateObject::currentTime();
    } else {
#if defined(ENABLE_TEMPORAL)
        auto dateTimeValue = Temporal::handleDateTimeValue(state, this, value, allowZonedDateTime);
        x = dateTimeValue.first;

        if (dateTimeValue.second) {
            isPlainTemporal = dateTimeValue.second.value() != TemporalKind::Instant && dateTimeValue.second.value() != TemporalKind::ZonedDateTime;
            bool ignoreDay = dateTimeValue.second.value() == TemporalKind::PlainYearMonth;
            bool ignoreYear = dateTimeValue.second.value() == TemporalKind::PlainMonthDay;
            bool ignoreTimeZone = dateTimeValue.second.value() != TemporalKind::ZonedDateTime && dateTimeValue.second.value() != TemporalKind::Instant;
            // An era alone does not select date or time fields for a Temporal value.
            // Temporal supplies the value-kind default fields in that case, retaining the era.
            bool temporalNeedsDefaultFields = (dateTimeValue.second.value() == TemporalKind::PlainDateTime || dateTimeValue.second.value() == TemporalKind::PlainDate || dateTimeValue.second.value() == TemporalKind::PlainMonthDay || dateTimeValue.second.value() == TemporalKind::PlainYearMonth || dateTimeValue.second.value() == TemporalKind::PlainTime || dateTimeValue.second.value() == TemporalKind::Instant || dateTimeValue.second.value() == TemporalKind::ZonedDateTime)
                && !m_era.isUndefined()
                && m_year.isUndefined() && m_month.isUndefined() && m_day.isUndefined() && m_weekday.isUndefined()
                && m_dayPeriod.isUndefined() && m_hour.isUndefined() && m_minute.isUndefined() && m_second.isUndefined()
                && m_fractionalSecondDigits.isUndefined();
            if ((m_wasThereNoFormatOption || temporalNeedsDefaultFields) && m_dateStyle.isUndefined() && m_timeStyle.isUndefined()) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                String* numeric = state.context()->staticStrings().lazyNumeric().string();
                String* shortString = state.context()->staticStrings().lazyShort().string();
                String* noneString = state.context()->staticStrings().lazyNone().string();

                if (dateTimeValue.second.value() == TemporalKind::Instant) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyHour(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMinute(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazySecond(), ObjectPropertyDescriptor(numeric));
                    if (!m_timeZoneName.isUndefined()) {
                        options->directDefineOwnProperty(state, state.context()->staticStrings().lazyTimeZoneName(), ObjectPropertyDescriptor(m_timeZoneName));
                    }
                    if (!m_era.isUndefined()) {
                        options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));
                    }
                } else if (dateTimeValue.second.value() == TemporalKind::ZonedDateTime) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyHour(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMinute(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazySecond(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyTimeZoneName(), ObjectPropertyDescriptor(m_timeZoneName.isUndefined() ? shortString : Value(m_timeZoneName)));
                    if (!m_era.isUndefined()) {
                        options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));
                    }
                } else if (dateTimeValue.second.value() == TemporalKind::PlainDate) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(numeric));
                    if (!m_era.isUndefined()) {
                        options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));
                    }
                } else if (dateTimeValue.second.value() == TemporalKind::PlainTime) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyHour(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMinute(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazySecond(), ObjectPropertyDescriptor(numeric));
                } else if (dateTimeValue.second.value() == TemporalKind::PlainDateTime) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyHour(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMinute(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazySecond(), ObjectPropertyDescriptor(numeric));
                    if (!m_era.isUndefined()) {
                        options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));
                    }
                } else if (dateTimeValue.second.value() == TemporalKind::PlainMonthDay) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(numeric));
                } else if (dateTimeValue.second.value() == TemporalKind::PlainYearMonth) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(numeric));
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(numeric));
                    if (!m_era.isUndefined()) {
                        options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));
                    }
                } else {
                    ASSERT_NOT_REACHED();
                }

                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, Value(), Value(), m_temporalHourCycle, m_temporalHourCycle, Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if (isPlainTemporal && !m_isTemporalToLocaleString && (!m_dateStyle.isUndefined() || !m_timeStyle.isUndefined()) && (dateTimeValue.second.value() == TemporalKind::PlainDateTime || ((dateTimeValue.second.value() == TemporalKind::PlainDate || dateTimeValue.second.value() == TemporalKind::PlainYearMonth || dateTimeValue.second.value() == TemporalKind::PlainMonthDay) && !m_dateStyle.isUndefined()) || (dateTimeValue.second.value() == TemporalKind::PlainTime && !m_timeStyle.isUndefined()))) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                Value dateStyle = dateTimeValue.second.value() == TemporalKind::PlainTime ? Value() : Value(m_dateStyle);
                Value timeStyle = (dateTimeValue.second.value() == TemporalKind::PlainDate || dateTimeValue.second.value() == TemporalKind::PlainYearMonth || dateTimeValue.second.value() == TemporalKind::PlainMonthDay) ? Value() : Value(m_timeStyle);
                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, dateStyle, timeStyle, m_hourCycle, m_hourCycle, Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainDate) && !m_wasThereNoFormatOption && m_year.isUndefined() && m_month.isUndefined() && m_day.isUndefined() && m_weekday.isUndefined()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid option to YearMonth");
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainYearMonth) && !m_wasThereNoFormatOption && m_year.isUndefined() && m_month.isUndefined() && m_weekday.isUndefined()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid option to YearMonth");
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainMonthDay) && !m_wasThereNoFormatOption && m_month.isUndefined() && m_day.isUndefined()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid option to MonthDay");
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainTime) && !m_wasThereNoFormatOption && m_hour.isUndefined() && m_minute.isUndefined() && m_second.isUndefined() && m_fractionalSecondDigits.isUndefined() && m_dayPeriod.isUndefined()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid option to PlainTime");
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainYearMonth || dateTimeValue.second.value() == TemporalKind::PlainMonthDay) && !m_timeStyle.isUndefined()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "can't set option timeStyle for date formats");
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainDate) && !m_timeStyle.isUndefined()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "can't set option timeStyle for date formats");
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainYearMonth || dateTimeValue.second.value() == TemporalKind::PlainMonthDay) && m_wasThereNoFormatOption && !m_dateStyle.isUndefined()) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, m_dateStyle, Value(), Value(), Value(), Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if (dateTimeValue.second.value() == TemporalKind::PlainTime && m_wasThereNoFormatOption && !m_timeStyle.isUndefined() && m_dateStyle.isUndefined()) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, Value(), m_timeStyle, Value(), Value(), Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainTime) && !m_dateStyle.isUndefined()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "can't set option dateStyle for time formats");
            } else if (dateTimeValue.second.value() == TemporalKind::PlainDate && m_wasThereNoFormatOption && !m_dateStyle.isUndefined()) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, m_dateStyle, Value(), Value(), Value(), Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if (dateTimeValue.second.value() == TemporalKind::PlainDateTime && m_wasThereNoFormatOption) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, m_dateStyle, m_timeStyle, Value(), Value(), Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainDate) && !m_wasThereNoFormatOption) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);

                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(m_year));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(m_month));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(m_day));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyWeekday(), ObjectPropertyDescriptor(m_weekday));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));

                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, Value(), Value(), Value(), Value(), Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainYearMonth) && !m_wasThereNoFormatOption) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);

                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(m_year));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(m_month));

                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, Value(), Value(), Value(), Value(), Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainMonthDay) && !m_wasThereNoFormatOption) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);

                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(m_month));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(m_day));

                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, Value(), Value(), Value(), Value(), Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainTime) && !m_wasThereNoFormatOption) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);

                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyHour(), ObjectPropertyDescriptor(m_hour));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMinute(), ObjectPropertyDescriptor(m_minute));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazySecond(), ObjectPropertyDescriptor(m_second));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyFractionalSecondDigits(), ObjectPropertyDescriptor(m_fractionalSecondDigits));
                if (!m_dayPeriodInput.isUndefined()) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDayPeriod(), ObjectPropertyDescriptor(m_dayPeriodInput));
                }
                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, Value(), Value(), Value(), m_hourCycle, Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::PlainDateTime) && !m_wasThereNoFormatOption) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(m_year));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(m_month));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(m_day));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyWeekday(), ObjectPropertyDescriptor(m_weekday));
                if (!m_era.isUndefined()) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));
                }
                if (!m_dayPeriodInput.isUndefined()) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDayPeriod(), ObjectPropertyDescriptor(m_dayPeriodInput));
                }
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyHour(), ObjectPropertyDescriptor(m_hour));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMinute(), ObjectPropertyDescriptor(m_minute));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazySecond(), ObjectPropertyDescriptor(m_second));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyFractionalSecondDigits(), ObjectPropertyDescriptor(m_fractionalSecondDigits));

                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, Value(), Value(), m_hourCycle, m_hourCycle, Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            } else if ((dateTimeValue.second.value() == TemporalKind::Instant) && !m_wasThereNoFormatOption) {
                StringMap opt;
                StringBuilder skeletonBuilder;
                Object* options = new Object(state, Object::PrototypeIsNull);
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyYear(), ObjectPropertyDescriptor(m_year));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMonth(), ObjectPropertyDescriptor(m_month));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDay(), ObjectPropertyDescriptor(m_day));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyWeekday(), ObjectPropertyDescriptor(m_weekday));
                if (!m_era.isUndefined()) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyEra(), ObjectPropertyDescriptor(m_era));
                }
                if (!m_dayPeriodInput.isUndefined()) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyDayPeriod(), ObjectPropertyDescriptor(m_dayPeriodInput));
                }

                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyHour(), ObjectPropertyDescriptor(m_hour));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyMinute(), ObjectPropertyDescriptor(m_minute));
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazySecond(), ObjectPropertyDescriptor(m_second));
                if (!m_timeZoneName.isUndefined()) {
                    options->directDefineOwnProperty(state, state.context()->staticStrings().lazyTimeZoneName(), ObjectPropertyDescriptor(m_timeZoneName));
                }
                options->directDefineOwnProperty(state, state.context()->staticStrings().lazyFractionalSecondDigits(), ObjectPropertyDescriptor(m_fractionalSecondDigits));

                String* hour = initDateTimeFormatMainHelper(state, opt, options, Value(), skeletonBuilder);
                auto result = initDateTimeFormatOtherHelper(state, NullOption, m_dataLocale, m_timeZone, m_dateStyle, m_timeStyle, m_hourCycle, m_hourCycle, Value(), hour, opt, skeletonBuilder, ignoreDay, ignoreYear, ignoreTimeZone);
                newFormatHolder.reset(result.icuDateFormat.value());
            }
        }
#else
        x = value.toNumber(state);
#endif
    }
    return std::make_tuple(x, std::move(newFormatHolder), isPlainTemporal);
}

UTF16StringDataNonGCStd IntlDateTimeFormatObject::format(ExecutionState& state, Value value, bool allowZonedDateTime)
{
    auto utilResult = icuFormatTemporalHelper(state, value, allowZonedDateTime);
    double x = std::get<0>(utilResult);
    auto icuFormat = std::get<1>(utilResult).get() ? std::get<1>(utilResult).get() : m_icuDateFormat;
    return format(state, icuFormat, x, std::get<2>(utilResult));
}

UTF16StringDataNonGCStd IntlDateTimeFormatObject::format(ExecutionState& state, double x)
{
    return format(state, m_icuDateFormat, x);
}

UTF16StringDataNonGCStd IntlDateTimeFormatObject::format(ExecutionState& state, UDateFormat* dateFormat, double x, bool isPlainTemporal)
{
    // If x is not a finite Number, then throw a RangeError exception.
    // If x is NaN, throw a RangeError exception
    // If abs(time) > 8.64 × 10^15, return NaN.
    if (std::isinf(x) || std::isnan(x) || (!isPlainTemporal && !IS_IN_TIME_RANGE(x))) {
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "date value is valid in DateTimeFormat format()");
    }

    x = Value(Value::DoubleToIntConvertibleTestNeeds, x).toInteger(state);

    // Delegate remaining steps to ICU.
    auto formatResult = INTL_ICU_STRING_BUFFER_OPERATION_COMPLEX(udat_format, nullptr, dateFormat, x);
    if (U_FAILURE(formatResult.first)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format date value");
    }

    replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(formatResult.second);

    return formatResult.second;
}

ArrayObject* IntlDateTimeFormatObject::formatToParts(ExecutionState& state, Value xInput)
{
    auto utilResult = icuFormatTemporalHelper(state, xInput, false);
    double x = std::get<0>(utilResult);
    auto icuFormat = std::get<1>(utilResult) ? std::get<1>(utilResult).get() : m_icuDateFormat;
    // If x is not a finite Number, then throw a RangeError exception.
    // If x is NaN, throw a RangeError exception
    // If abs(time) > 8.64 × 10^15, return NaN.
    if (std::isinf(x) || std::isnan(x) || (!std::get<2>(utilResult) && !IS_IN_TIME_RANGE(x))) {
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "date value is not valid in DateTimeFormat formatToParts()");
    }

    x = Value(Value::DoubleToIntConvertibleTestNeeds, x).toInteger(state);

    ArrayObject* result = new ArrayObject(state);

    UErrorCode status = U_ZERO_ERROR;

    UFieldPositionIterator* fpositer;
    fpositer = ufieldpositer_open(&status);
    ASSERT(U_SUCCESS(status));

    auto formatResult = INTL_ICU_STRING_BUFFER_OPERATION_COMPLEX(udat_formatForFields, fpositer, icuFormat, x);
    UTF16StringDataNonGCStd resultString = std::move(formatResult.second);
    replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(resultString);

    struct FieldItem {
        int32_t start;
        int32_t end;
        int32_t type;
    };

    std::vector<FieldItem> fields;
    while (true) {
        int32_t start;
        int32_t end;
        int32_t type = ufieldpositer_next(fpositer, &start, &end);
        if (type < 0) {
            break;
        }

        FieldItem item;
        item.start = start;
        item.end = end;
        item.type = type;

        fields.push_back(item);
    }

    ufieldpositer_close(fpositer);

    // add literal field if needs
    std::vector<FieldItem> literalFields;
    for (size_t i = 0; i < resultString.length(); i++) {
        bool found = false;
        for (size_t j = 0; j < fields.size(); j++) {
            if ((size_t)fields[j].start <= i && i < (size_t)fields[j].end) {
                found = true;
                break;
            }
        }
        if (!found) {
            size_t end = i + 1;
            while (end != resultString.length()) {
                bool found = false;
                for (size_t j = 0; j < fields.size(); j++) {
                    if ((size_t)fields[j].start <= end && end < (size_t)fields[j].end) {
                        found = true;
                        break;
                    }
                }
                if (found) {
                    break;
                }
                end++;
            }

            FieldItem newItem;
            newItem.type = -1;
            newItem.start = i;
            newItem.end = end;
            i = end - 1;
            literalFields.push_back(newItem);
        }
    }
    fields.insert(fields.end(), literalFields.begin(), literalFields.end());

    std::sort(fields.begin(), fields.end(),
              [](const FieldItem& a, const FieldItem& b) -> bool {
                  return a.start < b.start;
              });

    AtomicString typeAtom(state, "type", 4);
    AtomicString valueAtom = state.context()->staticStrings().value;

    for (size_t i = 0; i < fields.size(); i++) {
        const FieldItem& item = fields[i];

        Object* o = new Object(state);
        o->defineOwnPropertyThrowsException(state, ObjectPropertyName(typeAtom), ObjectPropertyDescriptor(icuFieldTypeToPartName(state, item.type), ObjectPropertyDescriptor::AllPresent));
        auto sub = resultString.substr(item.start, item.end - item.start);
        o->defineOwnPropertyThrowsException(state, ObjectPropertyName(valueAtom), ObjectPropertyDescriptor(new UTF16String(sub.data(), sub.length()), ObjectPropertyDescriptor::AllPresent));

        result->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, i), ObjectPropertyDescriptor(o, ObjectPropertyDescriptor::AllPresent));
    }

    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format date value");
    }

    return result;
}

std::pair<Value, bool> IntlDateTimeFormatObject::toDateTimeOptions(ExecutionState& state, Value options, Value required, Value defaults)
{
    bool wasThereNoFormatOption = false;

    // If options is undefined, then let options be null, else let options be ToObject(options).
    if (options.isUndefined()) {
        options = Value(Value::Null);
    } else {
        options = options.toObject(state);
    }
    // Let options be OrdinaryObjectCreate(options).
    if (options.isObject()) {
        Value proto = options;
        options = new Object(state);
        options.asObject()->setPrototype(state, proto);
    } else {
        options = new Object(state, Object::PrototypeIsNull);
    }

    // Let needDefaults be true.
    bool needDefaults = true;
    // If required is "date" or "any", then
    if (required.equalsTo(state, state.context()->staticStrings().lazyDate().string()) || required.equalsTo(state, state.context()->staticStrings().lazyAny().string())) {
        // For each of the property names "weekday", "year", "month", "day":
        // If the result of calling the [[Get]] internal method of options with the property name is not undefined, then let needDefaults be false.
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyWeekday(), needDefaults);
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyYear(), needDefaults);
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyMonth(), needDefaults);
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyDay(), needDefaults);
    }
    // If required is "time" or "any", then
    if (required.equalsTo(state, state.context()->staticStrings().lazyTime().string()) || required.equalsTo(state, state.context()->staticStrings().lazyAny().string())) {
        // For each of the property names "dayPeriod", "hour", "minute", "second", "fractionalSecondDigits"
        // If the result of calling the [[Get]] internal method of options with the property name is not undefined, then let needDefaults be false.
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyDayPeriod(), needDefaults);
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyHour(), needDefaults);
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyMinute(), needDefaults);
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazySecond(), needDefaults);
        toDateTimeOptionsTest(state, options, state.context()->staticStrings().lazyFractionalSecondDigits(), needDefaults);
    }

    if (needDefaults) {
        wasThereNoFormatOption = true;
    }

    // Let dateStyle be ? Get(options, "dateStyle").
    bool dateStyle = options.asObject()->hasProperty(state, state.context()->staticStrings().lazyDateStyle());
    // Let timeStyle be ? Get(options, "timeStyle").
    bool timeStyle = options.asObject()->hasProperty(state, state.context()->staticStrings().lazyTimeStyle());
    // If dateStyle is not undefined or timeStyle is not undefined, let needDefaults be false.
    if (dateStyle || timeStyle) {
        needDefaults = false;
    }
    // If required is "date" and timeStyle is not undefined, then
    if (required.equalsTo(state, state.context()->staticStrings().lazyDate().string())) {
        if (timeStyle) {
            // Throw a TypeError exception.
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "The given option value is invalid");
        }
    }
    // If required is "time" and dateStyle is not undefined, then
    if (required.equalsTo(state, state.context()->staticStrings().lazyTime().string())) {
        if (dateStyle) {
            // Throw a TypeError exception.
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "The given option value is invalid");
        }
    }

    // If needDefaults is true and defaults is either "date" or "all", then
    if (needDefaults && (defaults.equalsTo(state, state.context()->staticStrings().lazyDate().string()) || defaults.equalsTo(state, state.context()->staticStrings().all.string()))) {
        // For each of the property names "year", "month", "day":
        // Call the [[DefineOwnProperty]] internal method of options with the property name,
        // Property Descriptor {[[Value]]: "numeric", [[Writable]]: true, [[Enumerable]]: true, [[Configurable]]: true}, and false.
        String* v = state.context()->staticStrings().lazyNumeric().string();
        options.asObject()->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyYear()), ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent));
        options.asObject()->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyMonth()), ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent));
        options.asObject()->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyDay()), ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent));
    }
    // If needDefaults is true and defaults is either "time" or "all", then
    if (needDefaults && (defaults.equalsTo(state, state.context()->staticStrings().lazyTime().string()) || defaults.equalsTo(state, state.context()->staticStrings().all.string()))) {
        // For each of the property names "hour", "minute", "second":
        // Call the [[DefineOwnProperty]] internal method of options with the property name, Property Descriptor {[[Value]]: "numeric", [[Writable]]: true, [[Enumerable]]: true, [[Configurable]]: true}, and false.
        String* v = state.context()->staticStrings().lazyNumeric().string();
        options.asObject()->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyHour()), ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent));
        options.asObject()->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyMinute()), ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent));
        options.asObject()->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazySecond()), ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent));
    }

    return std::make_pair(options, wasThereNoFormatOption);
}

static LocalResourcePointer<UDateIntervalFormat> initICUIntervalFormat(ExecutionState& state, UDateFormat* icuDateFormat,
                                                                       String* localeInput, String* calendar, String* numberingSystem, Value hourCycle, String* timeZoneICU)
{
    LocalResourcePointer<UDateIntervalFormat> ret(nullptr, [](UDateIntervalFormat* format) {
        udtitvfmt_close(format);
    });
    auto toPatternResult = INTL_ICU_STRING_BUFFER_OPERATION(udat_toPattern, icuDateFormat, false);
    if (U_FAILURE(toPatternResult.first)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateIntervalFormat");
        return ret;
    }
    auto pattern(std::move(toPatternResult.second));

    auto getSkeletonResult = INTL_ICU_STRING_BUFFER_OPERATION(udatpg_getSkeleton, nullptr, pattern.data(), pattern.size());
    if (U_FAILURE(getSkeletonResult.first)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateIntervalFormat");
        return ret;
    }
    auto skeleton(std::move(getSkeletonResult.second));

    // While the pattern is including right HourCycle patterns, UDateIntervalFormat does not follow.
    // We need to enforce HourCycle by setting "hc" extension if it is specified.
    std::string locale = localeInput->toNonGCUTF8StringData();
    locale += "-u-ca-";
    locale += calendar->asString()->toNonGCUTF8StringData();
    locale += "-nu-";
    locale += numberingSystem->asString()->toNonGCUTF8StringData();
    if (!hourCycle.isUndefined()) {
        locale += "-hc-";
        locale += hourCycle.asString()->toNonGCUTF8StringData();
    }

    UErrorCode status = U_ZERO_ERROR;

    auto icuDateIntervalFormat = udtitvfmt_open(locale.data(), skeleton.data(), skeleton.size(), timeZoneICU->bufferAccessData().bufferAs16Bit, timeZoneICU->length(), &status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to initialize DateIntervalFormat");
    }

    ret.reset(icuDateIntervalFormat);

    return ret;
}

void IntlDateTimeFormatObject::initICUIntervalFormatIfNecessary(ExecutionState& state)
{
    if (m_icuDateIntervalFormat) {
        return;
    }

    auto fmt = initICUIntervalFormat(state, m_icuDateFormat, m_locale, m_calendar, m_numberingSystem, m_hourCycle, m_timeZoneICU);
    m_icuDateIntervalFormat = fmt.release();
}

static LocalResourcePointer<UFormattedDateInterval> formattedValueFromDateRange(ExecutionState& state, UDateIntervalFormat* dateIntervalFormat,
                                                                                UDateFormat* dateFormat, double startDate, double endDate, UErrorCode& status)
{
#if defined(ENABLE_RUNTIME_ICU_BINDER)
    UVersionInfo versionArray;
    u_getVersion(versionArray);
    if (versionArray[0] < 67) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "some function of Intl.DateTimeFormat needs 67+ version of ICU");
    }
#endif

    LocalResourcePointer<UFormattedDateInterval> result(udtitvfmt_openResult(&status),
                                                        [](UFormattedDateInterval* d) { udtitvfmt_closeResult(d); });
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return result;
    }

    // If a date is after Oct 15, 1582, the configuration of gregorian calendar change date in UCalendar does not affect
    // on the formatted string. To ensure that it is after Oct 15 in all timezones, we add one day to gregorian calendar
    // change date in UTC, so that this check can conservatively answer whether the date is definitely after gregorian
    // calendar change date.
    auto definitelyAfterGregorianCalendarChangeDate = [](double millisecondsFromEpoch) {
        constexpr double gregorianCalendarReformDateInUTC = -12219292800000.0;
        return millisecondsFromEpoch >= (gregorianCalendarReformDateInUTC + TimeConstant::MsPerDay);
    };

    // UFormattedDateInterval does not have a way to configure gregorian calendar change date while ECMAScript requires that
    // gregorian calendar change should not have effect (we are setting ucal_setGregorianChange(cal, minECMAScriptTime, &status) explicitly).
    // As a result, if the input date is older than gregorian calendar change date (Oct 15, 1582), the formatted string becomes
    // julian calendar date.
    // udtitvfmt_formatCalendarToResult API offers the way to set calendar to each date of the input, so that we can use UDateFormat's
    // calendar which is already configured to meet ECMAScript's requirement (effectively clearing gregorian calendar change date).
    //
    // If we can ensure that startDate is after gregorian calendar change date, we can just use udtitvfmt_formatToResult since gregorian
    // calendar change date does not affect on the formatted string.
    //
    // https://unicode-org.atlassian.net/browse/ICU-20705
    if (definitelyAfterGregorianCalendarChangeDate(startDate)) {
        udtitvfmt_formatToResult(dateIntervalFormat, startDate, endDate, result.get(), &status);
    } else {
        auto createCalendarForDate = [](const UCalendar* calendar, double date, UErrorCode& status) -> LocalResourcePointer<UCalendar> {
            auto result = LocalResourcePointer<UCalendar>(ucal_clone(calendar, &status), [](UCalendar* cal) {
                ucal_close(cal);
            });
            if (U_FAILURE(status)) {
                result.reset();
                return result;
            }
            ucal_setMillis(result.get(), date, &status);
            if (U_FAILURE(status)) {
                result.reset();
                return result;
            }
            return result;
        };

        auto calendar = udat_getCalendar(dateFormat);

        auto startCalendar = createCalendarForDate(calendar, startDate, status);
        if (U_FAILURE(status)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
            return result;
        }

        auto endCalendar = createCalendarForDate(calendar, endDate, status);
        if (U_FAILURE(status)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
            return result;
        }

        udtitvfmt_formatCalendarToResult(dateIntervalFormat, startCalendar.get(), endCalendar.get(), result.get(), &status);
    }

    return result;
}

static bool dateFieldsPracticallyEqual(const UFormattedValue* formattedValue, UErrorCode& status)
{
    LocalResourcePointer<UConstrainedFieldPosition> iterator(ucfpos_open(&status), [](UConstrainedFieldPosition* pos) {
        ucfpos_close(pos);
    });

    if (U_FAILURE(status)) {
        return false;
    }

    // We only care about UFIELD_CATEGORY_DATE_INTERVAL_SPAN category.
    ucfpos_constrainCategory(iterator.get(), UFIELD_CATEGORY_DATE_INTERVAL_SPAN, &status);
    if (U_FAILURE(status)) {
        return false;
    }

    bool hasSpan = ufmtval_nextPosition(formattedValue, iterator.get(), &status);
    if (U_FAILURE(status)) {
        return false;
    }

    return !hasSpan;
}

#if defined(ENABLE_TEMPORAL)
static std::pair<bool, bool> checkTemporalType(Value t1, Value t2)
{
    bool isKindDiffer = false;
    bool isTemporalObject = false;
    if (t1.isObject() && t1.asObject()->isTemporalInstantObject()) {
        isTemporalObject = true;
        if (!t2.isObject() || !t2.asObject()->isTemporalInstantObject()) {
            isKindDiffer = true;
        }
    } else if (t1.isObject() && t1.asObject()->isTemporalPlainDateObject()) {
        isTemporalObject = true;
        if (!t2.isObject() || !t2.asObject()->isTemporalPlainDateObject()) {
            isKindDiffer = true;
        }
    } else if (t1.isObject() && t1.asObject()->isTemporalPlainYearMonthObject()) {
        isTemporalObject = true;
        if (!t2.isObject() || !t2.asObject()->isTemporalPlainYearMonthObject()) {
            isKindDiffer = true;
        }
    } else if (t1.isObject() && t1.asObject()->isTemporalPlainMonthDayObject()) {
        isTemporalObject = true;
        if (!t2.isObject() || !t2.asObject()->isTemporalPlainMonthDayObject()) {
            isKindDiffer = true;
        }
    } else if (t1.isObject() && t1.asObject()->isTemporalPlainTimeObject()) {
        isTemporalObject = true;
        if (!t2.isObject() || !t2.asObject()->isTemporalPlainTimeObject()) {
            isKindDiffer = true;
        }
    } else if (t1.isObject() && t1.asObject()->isTemporalPlainDateTimeObject()) {
        isTemporalObject = true;
        if (!t2.isObject() || !t2.asObject()->isTemporalPlainDateTimeObject()) {
            isKindDiffer = true;
        }
    } else if (t1.isObject() && t1.asObject()->isTemporalZonedDateTimeObject()) {
        isTemporalObject = true;
        if (!t2.isObject() || !t2.asObject()->isTemporalZonedDateTimeObject()) {
            isKindDiffer = true;
        }
    }
    return std::make_pair(isKindDiffer, isTemporalObject);
}
#endif

std::tuple<double, double, UCalendar*, UDateIntervalFormat*, LocalResourcePointer<UCalendar>, LocalResourcePointer<UDateIntervalFormat>> IntlDateTimeFormatObject::
    prepareFormatRangeArguments(ExecutionState& state, Value startDateInput, Value endDateInput)
{
#if defined(ENABLE_TEMPORAL)
    auto t1 = checkTemporalType(startDateInput, endDateInput);
    auto t2 = checkTemporalType(endDateInput, startDateInput);
    bool isKindDiffer = t1.first || t2.first;
    bool isTemporalObject = t1.second;

    if (isKindDiffer) {
        if (!t1.second && !startDateInput.isUndefined()) {
            startDateInput.toNumber(state);
        }
        if (!t2.second && !endDateInput.isUndefined()) {
            endDateInput.toNumber(state);
        }

        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "get invalid date value");
    }
#endif

    auto utilResult1 = icuFormatTemporalHelper(state, startDateInput, false);
    auto utilResult2 = icuFormatTemporalHelper(state, endDateInput, false);

    auto icuFormat = std::get<1>(utilResult1).get() ? std::get<1>(utilResult1).get() : m_icuDateFormat;
#if defined(ENABLE_TEMPORAL)
    // Preserve the original era-only range pattern for Temporal.Instant.
    if (isTemporalObject && startDateInput.isObject()
        && startDateInput.asObject()->isTemporalInstantObject()
        && !m_era.isUndefined() && m_year.isUndefined() && m_month.isUndefined()
        && m_weekday.isUndefined() && m_day.isUndefined() && m_dayPeriod.isUndefined()
        && m_hour.isUndefined() && m_minute.isUndefined() && m_second.isUndefined()
        && m_fractionalSecondDigits.isUndefined() && m_dateStyle.isUndefined() && m_timeStyle.isUndefined()) {
        icuFormat = m_icuDateFormat;
    }
#endif
    LocalResourcePointer<UCalendar> tempICUFormatHolder(nullptr, [](UCalendar* format) {
        udat_close(format);
    });
    if (std::get<1>(utilResult1).get()) {
        tempICUFormatHolder = std::move(std::get<1>(utilResult1));
    }

    double startDate = std::get<0>(utilResult1);
    double endDate = std::get<0>(utilResult2);
    if (!std::get<2>(utilResult1)) {
        startDate = DateObject::timeClip(startDate);
        endDate = DateObject::timeClip(endDate);
    }

    if (std::isnan(startDate) || std::isnan(endDate)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "get invalid date value");
    }

    UDateIntervalFormat* icuDateIntervalFormat;
    LocalResourcePointer<UDateIntervalFormat> tempICUIntervalFormatHolder(nullptr, [](UDateIntervalFormat* format) {
        udtitvfmt_close(format);
    });

#if defined(ENABLE_TEMPORAL)
    if (!isTemporalObject) {
        initICUIntervalFormatIfNecessary(state);
        icuDateIntervalFormat = m_icuDateIntervalFormat.value();
    } else {
        String* intervalTimeZone = m_timeZoneICU;
        if (startDateInput.isObject()) {
            auto startObject = startDateInput.asObject();
            if (startObject->isTemporalPlainDateObject() || startObject->isTemporalPlainDateTimeObject() || startObject->isTemporalPlainMonthDayObject() || startObject->isTemporalPlainTimeObject() || startObject->isTemporalPlainYearMonthObject()) {
                intervalTimeZone = state.context()->staticStrings().UTC.string();
            }
        }
        auto fmt = initICUIntervalFormat(state, icuFormat, m_locale, m_calendar, m_numberingSystem, m_hourCycle, intervalTimeZone);
        tempICUIntervalFormatHolder = std::move(fmt);
        icuDateIntervalFormat = tempICUIntervalFormatHolder.get();
    }
#else
    initICUIntervalFormatIfNecessary(state);
    icuDateIntervalFormat = m_icuDateIntervalFormat.value();
#endif

    return std::make_tuple(startDate, endDate, icuFormat, icuDateIntervalFormat,
                           std::move(tempICUFormatHolder), std::move(tempICUIntervalFormatHolder));
}

UTF16StringDataNonGCStd IntlDateTimeFormatObject::formatRange(ExecutionState& state, Value startDateInput, Value endDateInput)
{
    auto args = prepareFormatRangeArguments(state, startDateInput, endDateInput);
    double startDate = std::get<0>(args);
    double endDate = std::get<1>(args);
    UCalendar* icuFormat = std::get<2>(args);
    UDateIntervalFormat* icuDateIntervalFormat = std::get<3>(args);

    UErrorCode status = U_ZERO_ERROR;
    auto result = formattedValueFromDateRange(state, icuDateIntervalFormat, icuFormat, startDate, endDate, status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return UTF16StringDataNonGCStd();
    }

    // UFormattedValue is owned by UFormattedDateInterval. We do not need to close it.
    auto formattedValue = udtitvfmt_resultAsValue(result.get(), &status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return UTF16StringDataNonGCStd();
    }

    // If the formatted parts of startDate and endDate are the same, it is possible that the resulted string does not look like range.
    // For example, if the requested format only includes "year" and startDate and endDate are the same year, the result just contains one year.
    // In that case, startDate and endDate are *practically-equal* (spec term), and we generate parts as we call `formatToParts(startDate)` with
    // `source: "shared"` additional fields.
    bool equal = dateFieldsPracticallyEqual(formattedValue, status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return UTF16StringDataNonGCStd();
    }

    if (equal) {
#if defined(ENABLE_TEMPORAL)
        if (startDateInput.isObject() && startDateInput.asObject()->isTemporalInstantObject()
            && !m_era.isUndefined() && m_year.isUndefined() && m_month.isUndefined()
            && m_weekday.isUndefined() && m_day.isUndefined() && m_dayPeriod.isUndefined()
            && m_hour.isUndefined() && m_minute.isUndefined() && m_second.isUndefined()
            && m_fractionalSecondDigits.isUndefined() && m_dateStyle.isUndefined() && m_timeStyle.isUndefined()) {
            // Retain the formatter era-only pattern for equal Instant fields.
            return format(state, m_icuDateFormat, startDate);
        }
#endif
        return format(state, startDateInput);
    }

    int32_t formattedStringLength = 0;
    const UChar* formattedStringPointer = ufmtval_getString(formattedValue, &formattedStringLength, &status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return UTF16StringDataNonGCStd();
    }

    UTF16StringDataNonGCStd buffer(formattedStringPointer, formattedStringLength);
    replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(buffer);
    return buffer;
}

ArrayObject* IntlDateTimeFormatObject::formatRangeToParts(ExecutionState& state, Value startDateInput, Value endDateInput)
{
    auto args = prepareFormatRangeArguments(state, startDateInput, endDateInput);
    double startDate = std::get<0>(args);
    double endDate = std::get<1>(args);
    UCalendar* icuFormat = std::get<2>(args);
    UDateIntervalFormat* icuDateIntervalFormat = std::get<3>(args);

    ArrayObject* parts = new ArrayObject(state);
    UErrorCode status = U_ZERO_ERROR;
    auto result = formattedValueFromDateRange(state, icuDateIntervalFormat, icuFormat, startDate, endDate, status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return parts;
    }

    // UFormattedValue is owned by UFormattedDateInterval. We do not need to close it.
    auto formattedValue = udtitvfmt_resultAsValue(result.get(), &status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return parts;
    }

    // ICU produces ranges for the formatted string, and we construct parts array from that.
    // For example, startDate = Jan 3, 2019, endDate = Jan 5, 2019 with en-US locale is,
    //
    // Formatted string: "1/3/2019 – 1/5/2019"
    //                    | | |  |   | | |  |
    //                    B C |  |   F G |  |
    //                    |   +-D+   |   +-H+
    //                    |      |   |      |
    //                    +--A---+   +--E---+
    //
    // Ranges ICU generates:
    //     A:    (0, 8)   UFIELD_CATEGORY_DATE_INTERVAL_SPAN startRange
    //     B:    (0, 1)   UFIELD_CATEGORY_DATE month
    //     C:    (2, 3)   UFIELD_CATEGORY_DATE day
    //     D:    (4, 8)   UFIELD_CATEGORY_DATE year
    //     E:    (11, 19) UFIELD_CATEGORY_DATE_INTERVAL_SPAN endRange
    //     F:    (11, 12) UFIELD_CATEGORY_DATE month
    //     G:    (13, 14) UFIELD_CATEGORY_DATE day
    //     H:    (15, 19) UFIELD_CATEGORY_DATE year
    //
    //  We use UFIELD_CATEGORY_DATE_INTERVAL_SPAN range to determine each part is either "startRange", "endRange", or "shared".
    //  It is guaranteed that UFIELD_CATEGORY_DATE_INTERVAL_SPAN comes first before any other parts including that range.
    //  For example, in the above formatted string, " – " is "shared" part. For UFIELD_CATEGORY_DATE ranges, we generate corresponding
    //  part object with types such as "month". And non populated parts (e.g. "/") become "literal" parts.
    //  In the above case, expected parts are,
    //
    //     { type: "month", value: "1", source: "startRange" },
    //     { type: "literal", value: "/", source: "startRange" },
    //     { type: "day", value: "3", source: "startRange" },
    //     { type: "literal", value: "/", source: "startRange" },
    //     { type: "year", value: "2019", source: "startRange" },
    //     { type: "literal", value: " - ", source: "shared" },
    //     { type: "month", value: "1", source: "endRange" },
    //     { type: "literal", value: "/", source: "endRange" },
    //     { type: "day", value: "5", source: "endRange" },
    //     { type: "literal", value: "/", source: "endRange" },
    //     { type: "year", value: "2019", source: "endRange" },
    //

    int32_t formattedStringLength = 0;
    const UChar* formattedStringPointer = ufmtval_getString(formattedValue, &formattedStringLength, &status);
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return parts;
    }

    UTF16StringDataNonGCStd buffer(formattedStringPointer, formattedStringLength);
    replaceNarrowNoBreakSpaceOrThinSpaceWithNormalSpace(buffer);

    // We care multiple categories (UFIELD_CATEGORY_DATE and UFIELD_CATEGORY_DATE_INTERVAL_SPAN).
    // So we do not constraint iterator.
    LocalResourcePointer<UConstrainedFieldPosition> iterator(ucfpos_open(&status), [](UConstrainedFieldPosition* pos) {
        ucfpos_close(pos);
    });
    if (U_FAILURE(status)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
        return parts;
    }

    String* sharedString = new ASCIIStringFromExternalMemory("shared");
    String* startRangeString = new ASCIIStringFromExternalMemory("startRange");
    String* endRangeString = new ASCIIStringFromExternalMemory("endRange");
    String* literalString = new ASCIIStringFromExternalMemory("literal");

    AtomicString typeAtom(state, "type", 4);
    AtomicString valueAtom = state.context()->staticStrings().value;
    AtomicString sourceAtom = state.context()->staticStrings().source;

    std::pair<int32_t, int32_t> startRange{ -1, -1 };
    std::pair<int32_t, int32_t> endRange{ -1, -1 };

    auto createPart = [&](String* type, int32_t beginIndex, int32_t length) {
        auto sourceType = [&](int32_t index) -> String* {
            if (startRange.first <= index && index < startRange.second) {
                return startRangeString;
            }
            if (endRange.first <= index && index < endRange.second) {
                return endRangeString;
            }
            return sharedString;
        };

        auto value = new UTF16String(buffer.data() + beginIndex, length);
        Object* part = new Object(state);
        part->defineOwnPropertyThrowsException(state, ObjectPropertyName(typeAtom), ObjectPropertyDescriptor(type, ObjectPropertyDescriptor::AllPresent));
        part->defineOwnPropertyThrowsException(state, ObjectPropertyName(valueAtom), ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
        part->defineOwnPropertyThrowsException(state, ObjectPropertyName(sourceAtom), ObjectPropertyDescriptor(sourceType(beginIndex), ObjectPropertyDescriptor::AllPresent));
        return part;
    };

    size_t resultIndex = 0;
    int32_t resultLength = buffer.length();
    int32_t previousEndIndex = 0;
    while (true) {
        bool next = ufmtval_nextPosition(formattedValue, iterator.get(), &status);
        if (U_FAILURE(status)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
            return parts;
        }
        if (!next) {
            break;
        }

        int32_t category = ucfpos_getCategory(iterator.get(), &status);
        if (U_FAILURE(status)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
            return parts;
        }

        int32_t fieldType = ucfpos_getField(iterator.get(), &status);
        if (U_FAILURE(status)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
            return parts;
        }

        int32_t beginIndex = 0;
        int32_t endIndex = 0;
        ucfpos_getIndexes(iterator.get(), &beginIndex, &endIndex, &status);
        if (U_FAILURE(status)) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "failed to format DateIntervalFormat");
            return parts;
        }

        if (previousEndIndex < beginIndex) {
            Object* part = createPart(literalString, previousEndIndex, beginIndex - previousEndIndex);
            parts->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, resultIndex++), ObjectPropertyDescriptor(part, ObjectPropertyDescriptor::AllPresent));
            previousEndIndex = beginIndex;
        }

        if (category == UFIELD_CATEGORY_DATE_INTERVAL_SPAN) {
            // > The special field category UFIELD_CATEGORY_DATE_INTERVAL_SPAN is used to indicate which datetime
            // > primitives came from which arguments: 0 means fromCalendar, and 1 means toCalendar. The span category
            // > will always occur before the corresponding fields in UFIELD_CATEGORY_DATE in the nextPosition() iterator.
            // from ICU comment. So, field 0 is startRange, field 1 is endRange.
            if (!fieldType) {
                startRange = std::make_pair(beginIndex, endIndex);
            } else {
                ASSERT(fieldType == 1);
                endRange = std::make_pair(beginIndex, endIndex);
            }
            continue;
        }

        ASSERT(category == UFIELD_CATEGORY_DATE);

        auto type = icuFieldTypeToPartName(state, fieldType);
        Object* part = createPart(type, beginIndex, endIndex - beginIndex);
        parts->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, resultIndex++), ObjectPropertyDescriptor(part, ObjectPropertyDescriptor::AllPresent));
        previousEndIndex = endIndex;
    }

    if (previousEndIndex < resultLength) {
        Object* part = createPart(literalString, previousEndIndex, resultLength - previousEndIndex);
        parts->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, resultIndex++), ObjectPropertyDescriptor(part, ObjectPropertyDescriptor::AllPresent));
    }

    return parts;
}

} // namespace Escargot
#endif
