/*
 * Copyright (C) 2015 Andy VanWagoner (thetalecrafter@gmail.com)
 * Copyright (C) 2015 Sukolsak Sakshuwong (sukolsak@gmail.com)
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
 * Copyright (c) 2017-present Samsung Electronics Co., Ltd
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
#include "runtime/GlobalObject.h"
#include "runtime/Context.h"
#include "runtime/StringObject.h"
#include "runtime/ArrayObject.h"
#include "runtime/VMInstance.h"
#include "runtime/NativeFunctionObject.h"
#include "runtime/DateObject.h"
#include "runtime/BigInt.h"
#include "intl/Intl.h"
#include "intl/IntlCollator.h"
#include "intl/IntlNumberFormat.h"
#include "intl/IntlDateTimeFormat.h"
#include "intl/IntlPluralRules.h"
#include "intl/IntlLocale.h"
#include "intl/IntlRelativeTimeFormat.h"
#include "intl/IntlDisplayNames.h"
#include "intl/IntlListFormat.h"
#include "intl/IntlDurationFormat.h"
#include "intl/IntlSegmenter.h"

namespace Escargot {

#if defined(ENABLE_ICU) && defined(ENABLE_INTL)

static Value builtinIntlCollatorConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kCollator);
    // https://www.ecma-international.org/ecma-402/6.0/index.html#sec-intl.collator
    Value locales, options;
    if (argc >= 1) {
        locales = argv[0];
    }
    if (argc >= 2) {
        options = argv[1];
    }

    // If NewTarget is undefined, let newTarget be the active function object, else let newTarget be NewTarget.
    if (!newTarget) {
        newTarget = state.resolveCallee();
    }

    // Let internalSlotsList be « [[InitializedCollator]], [[Locale]], [[Usage]], [[Sensitivity]], [[IgnorePunctuation]], [[Collation]], [[BoundCompare]] ».
    // If %Collator%.[[RelevantExtensionKeys]] contains "kn", then
    // Append [[Numeric]] as the last element of internalSlotsList.
    // If %Collator%.[[RelevantExtensionKeys]] contains "kf", then
    // Append [[CaseFirst]] as the last element of internalSlotsList.
    // Let collator be ? OrdinaryCreateFromConstructor(newTarget, "%CollatorPrototype%", internalSlotsList).
    // Return ? InitializeCollator(collator, locales, options).
    return IntlCollator::create(state, newTarget->getFunctionRealm(state), locales, options);
}

static Value builtinIntlCollatorCompare(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    FunctionObject* callee = state.resolveCallee();
    if (!callee->hasInternalSlot() || !callee->internalSlot()->hasOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyInitializedCollator()))) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    Object* colllator = callee->asObject();

    String* x = argv[0].toString(state);
    String* y = argv[1].toString(state);

    return Value(IntlCollator::compare(state, colllator, x, y));
}

static Value builtinIntlCollatorCompareGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->hasInternalSlot() || !thisValue.asObject()->internalSlot()->hasOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyInitializedCollator()))) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    Object* internalSlot = thisValue.asObject()->internalSlot();
    FunctionObject* fn;
    auto g = internalSlot->get(state, ObjectPropertyName(state.context()->staticStrings().lazyCompareFunction()));
    if (g.hasValue()) {
        fn = g.value(state, internalSlot).asFunctionObject();
    } else {
        fn = new NativeFunctionObject(state, NativeFunctionInfo(AtomicString(), builtinIntlCollatorCompare, 2, NativeFunctionInfo::Strict));
        internalSlot->set(state, ObjectPropertyName(state.context()->staticStrings().lazyCompareFunction()), Value(fn), internalSlot);
        fn->setInternalSlot(internalSlot);
    }

    return fn;
}

static Value builtinIntlCollatorResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->hasInternalSlot() || !thisValue.asObject()->internalSlot()->hasOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyInitializedCollator()))) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    Object* internalSlot = thisValue.asObject()->internalSlot();
    auto r = IntlCollator::resolvedOptions(state, internalSlot);
    Object* result = new Object(state);
    result->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazySmallLetterLocale()), ObjectPropertyDescriptor(r.locale, ObjectPropertyDescriptor::AllPresent));
    result->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyUsage()), ObjectPropertyDescriptor(r.usage, ObjectPropertyDescriptor::AllPresent));
    result->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazySensitivity()), ObjectPropertyDescriptor(r.sensitivity, ObjectPropertyDescriptor::AllPresent));
    result->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyIgnorePunctuation()), ObjectPropertyDescriptor(Value(r.ignorePunctuation), ObjectPropertyDescriptor::AllPresent));
    result->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyCollation()), ObjectPropertyDescriptor(r.collation, ObjectPropertyDescriptor::AllPresent));
    result->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyNumeric()), ObjectPropertyDescriptor(Value(r.numeric), ObjectPropertyDescriptor::AllPresent));
    result->defineOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyCaseFirst()), ObjectPropertyDescriptor(Value(r.caseFirst), ObjectPropertyDescriptor::AllPresent));
    return result;
}

static Value builtinIntlCollatorSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If options is not provided, then let options be undefined.
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    // Let availableLocales be the value of the [[availableLocales]] internal property of the standard built-in object that is the initial value of Intl.Collator.
    const auto& availableLocales = state.context()->vmInstance()->intlCollatorAvailableLocales();
    // Let requestedLocales be the result of calling the CanonicalizeLocaleList abstract operation (defined in 9.2.1) with argument locales.
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    // Return the result of calling the SupportedLocales abstract operation (defined in 9.2.8) with arguments availableLocales, requestedLocales, and options.
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}


static Value builtinIntlDateTimeFormatConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kDateTimeFormat);
    Value locales, options;
    if (argc >= 1) {
        locales = argv[0];
    }
    if (argc >= 2) {
        options = argv[1];
    }

    // ChainDateTimeFormat is a normative-optional ECMA-402 feature. When
    // called as a function with a DateTimeFormat-prototype receiver, attach a
    // freshly initialized formatter under this realm's private fallback Symbol.
    if (!newTarget.hasValue() && thisValue.isObject()) {
        Object* dateTimeFormatPrototype = state.context()->globalObject()->intlDateTimeFormatPrototype();
        Value prototype = thisValue;
        bool hasDateTimeFormatPrototype = false;
        while (prototype.isObject()) {
            prototype = prototype.asObject()->getPrototype(state);
            if (prototype.isObject() && prototype.asObject() == dateTimeFormatPrototype) {
                hasDateTimeFormatPrototype = true;
                break;
            }
        }

        if (hasDateTimeFormatPrototype) {
            Object* dateTimeFormat = new IntlDateTimeFormatObject(state, locales, options);
            Symbol* fallbackSymbol = state.context()->globalObject()->intlLegacyConstructedSymbol();
            thisValue.asObject()->defineOwnPropertyThrowsException(
                state, ObjectPropertyName(state, Value(fallbackSymbol)),
                ObjectPropertyDescriptor(Value(dateTimeFormat),
                                         (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::NonWritablePresent | ObjectPropertyDescriptor::NonEnumerablePresent | ObjectPropertyDescriptor::NonConfigurablePresent)));
            return thisValue;
        }
    }

    // If NewTarget is undefined, let newTarget be the active function object, else let newTarget be NewTarget.
    Object* newTargetVariable;
    if (!newTarget.hasValue()) {
        newTargetVariable = state.resolveCallee();
    } else {
        newTargetVariable = newTarget.value();
    }

    // Let dateTimeFormat be ? OrdinaryCreateFromConstructor(newTarget, "%DateTimeFormatPrototype%", « [[InitializedDateTimeFormat]], [[Locale]], [[Calendar]], [[NumberingSystem]], [[TimeZone]], [[Weekday]], [[Era]], [[Year]], [[Month]], [[Day]], [[Hour]], [[Minute]], [[Second]], [[TimeZoneName]], [[HourCycle]], [[Pattern]], [[BoundFormat]] »).
    Object* proto = Object::getPrototypeFromConstructor(state, newTargetVariable, [](ExecutionState& state, Context* realm) -> Object* {
        return realm->globalObject()->intlDateTimeFormatPrototype();
    });
    Object* dateTimeFormat = new IntlDateTimeFormatObject(state, proto, locales, options);
    return dateTimeFormat;
}

static IntlDateTimeFormatObject* unwrapDateTimeFormat(ExecutionState& state, Value thisValue)
{
    if (thisValue.isObject() && thisValue.asObject()->isIntlDateTimeFormatObject()) {
        return thisValue.asObject()->asIntlDateTimeFormatObject();
    }

    if (thisValue.isObject()) {
        Symbol* fallbackSymbol = state.context()->globalObject()->intlLegacyConstructedSymbol();
        Value fallback = thisValue.asObject()->get(state, ObjectPropertyName(state, Value(fallbackSymbol))).value(state, thisValue.asObject());
        if (fallback.isObject() && fallback.asObject()->isIntlDateTimeFormatObject()) {
            return fallback.asObject()->asIntlDateTimeFormatObject();
        }
    }

    ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    return nullptr;
}

static Value builtinIntlDateTimeFormatFormat(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    FunctionObject* callee = state.resolveCallee();
    if (!callee->internalSlot() || !callee->internalSlot()->isIntlDateTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlDateTimeFormatObject* dateTimeFormat = callee->internalSlot()->asIntlDateTimeFormatObject();
    Value value = argc ? argv[0] : Value();
    UTF16StringDataNonGCStd result = dateTimeFormat->format(state, value);

    return Value(new UTF16String(result.data(), result.length()));
}

static Value builtinIntlDateTimeFormatFormatGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDateTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlDateTimeFormatObject* dtf = thisValue.asObject()->asIntlDateTimeFormatObject();

    if (!dtf->internalSlot()) {
        FunctionObject* formatFunction = new NativeFunctionObject(state, NativeFunctionInfo(AtomicString(), builtinIntlDateTimeFormatFormat, 1, NativeFunctionInfo::Strict));
        formatFunction->setInternalSlot(dtf);
        dtf->setInternalSlot(formatFunction);
    }

    return dtf->internalSlot();
}

static Value builtinIntlDateTimeFormatFormatToParts(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let dtf be this value.
    // If Type(dtf) is not Object, throw a TypeError exception.
    // If dtf does not have an [[InitializedDateTimeFormat]] internal slot, throw a TypeError exception.
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDateTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    IntlDateTimeFormatObject* dtf = thisValue.asObject()->asIntlDateTimeFormatObject();
    return dtf->formatToParts(state, argv[0]);
}

static Value builtinIntlDateTimeFormatFormatRange(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kDateTimeFormatRange);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDateTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    if (argv[0].isUndefined() || argv[1].isUndefined()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "get invalid date value");
    }

    IntlDateTimeFormatObject* dtf = thisValue.asObject()->asIntlDateTimeFormatObject();
    auto result = dtf->formatRange(state, argv[0], argv[1]);
    return Value(new UTF16String(result.data(), result.length()));
}

static Value builtinIntlDateTimeFormatFormatRangeToParts(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kDateTimeFormatRange);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDateTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    if (argv[0].isUndefined() || argv[1].isUndefined()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "get invalid date value");
    }

    IntlDateTimeFormatObject* dtf = thisValue.asObject()->asIntlDateTimeFormatObject();
    return dtf->formatRangeToParts(state, argv[0], argv[1]);
}


static void setFormatOpt(ExecutionState& state, Object* internalSlot, Object* result, String* prop)
{
    ObjectGetResult r;
    r = internalSlot->get(state, ObjectPropertyName(state, prop));

    if (r.hasValue()) {
        result->defineOwnProperty(state, ObjectPropertyName(state, prop), ObjectPropertyDescriptor(Value(r.value(state, internalSlot)), ObjectPropertyDescriptor::AllPresent));
    }
}

static Value builtinIntlDateTimeFormatResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    IntlDateTimeFormatObject* intlDateTimeFormatObject = unwrapDateTimeFormat(state, thisValue);
    Object* result = new Object(state);

#define SET_RESULT(name)                                                                                                                                                         \
    {                                                                                                                                                                            \
        Value v(intlDateTimeFormatObject->name());                                                                                                                               \
        if (!v.isUndefined()) {                                                                                                                                                  \
            const char s[] = #name;                                                                                                                                              \
            result->defineOwnProperty(state, ObjectPropertyName(state, String::fromASCII(s, sizeof(s) - 1)), ObjectPropertyDescriptor(v, ObjectPropertyDescriptor::AllPresent)); \
        }                                                                                                                                                                        \
    }

    SET_RESULT(locale);
    SET_RESULT(calendar);
    SET_RESULT(numberingSystem);
    SET_RESULT(timeZone);
    SET_RESULT(hourCycle);
    SET_RESULT(hour12);
    SET_RESULT(weekday);
    SET_RESULT(era);
    SET_RESULT(year);
    SET_RESULT(month);
    SET_RESULT(day);
    SET_RESULT(dayPeriod);
    SET_RESULT(hour);
    SET_RESULT(minute);
    SET_RESULT(second);
    SET_RESULT(fractionalSecondDigits);
    SET_RESULT(timeZoneName);
    SET_RESULT(dateStyle);
    SET_RESULT(timeStyle);
#undef SET_RESULT

    return Value(result);
}

static Value builtinIntlDateTimeFormatSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If options is not provided, then let options be undefined.
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    // Let availableLocales be the value of the [[availableLocales]] internal property of the standard built-in object that is the initial value of Intl.DateTimeFormat.
    const auto& availableLocales = state.context()->vmInstance()->intlDateTimeFormatAvailableLocales();
    // Let requestedLocales be the result of calling the CanonicalizeLocaleList abstract operation (defined in 9.2.1) with argument locales.
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    // Return the result of calling the SupportedLocales abstract operation (defined in 9.2.8) with arguments availableLocales, requestedLocales, and options.
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}

#if defined(ENABLE_INTL_NUMBERFORMAT)

static bool isIntlNumberChar(char c)
{
    return c == '.' || c == '-' || isdigit(c);
}

static String* toIntlDecimalString(ExecutionState& state, const Value& v)
{
    if (v.isNumber()) {
        return v.toString(state);
    } else if (v.isString() && v.asString()->isAllSpecialCharacters(isIntlNumberChar)) {
        return v.asString();
    } else {
        auto numeric = v.toNumeric(state);
        if (numeric.second) {
            return numeric.first.asBigInt()->toString();
        } else {
            return numeric.first.toString(state);
        }
    }
}

static Value builtinIntlNumberFormatFormat(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    FunctionObject* callee = state.resolveCallee();
    if (!callee->hasInternalSlot() || !callee->internalSlot()->hasOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyInitializedNumberFormat()))) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    Object* numberFormat = callee->asObject();

    UTF16StringDataNonGCStd result;
    if (argv[0].isNumber()) {
        result = IntlNumberFormat::format(state, numberFormat, argv[0].asNumber());
    } else {
        result = IntlNumberFormat::format(state, numberFormat, toIntlDecimalString(state, argv[0]));
    }

    return new UTF16String(result.data(), result.length());
}

static Value builtinIntlNumberFormatFormatGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->hasInternalSlot() || !thisValue.asObject()->internalSlot()->hasOwnProperty(state, ObjectPropertyName(state.context()->staticStrings().lazyInitializedNumberFormat()))) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    Object* internalSlot = thisValue.asObject()->internalSlot();
    FunctionObject* fn;
    auto g = internalSlot->get(state, ObjectPropertyName(state.context()->staticStrings().lazyFormat()));
    if (g.hasValue()) {
        fn = g.value(state, internalSlot).asFunctionObject();
    } else {
        fn = new NativeFunctionObject(state, NativeFunctionInfo(AtomicString(), builtinIntlNumberFormatFormat, 1, NativeFunctionInfo::Strict));
        internalSlot->set(state, ObjectPropertyName(state.context()->staticStrings().lazyFormat()), Value(fn), internalSlot);
        fn->setInternalSlot(internalSlot);
    }

    return fn;
}

static Object* unwrapNumberFormat(ExecutionState& state, Value thisValue)
{
    if (thisValue.isObject() && thisValue.asObject()->hasInternalSlot()
        && thisValue.asObject()->internalSlot()->hasOwnProperty(state, state.context()->staticStrings().lazyInitializedNumberFormat())) {
        return thisValue.asObject();
    }

    if (thisValue.isObject()) {
        Symbol* fallbackSymbol = state.context()->globalObject()->intlLegacyConstructedSymbol();
        Value fallback = thisValue.asObject()->get(state, ObjectPropertyName(state, Value(fallbackSymbol))).value(state, thisValue.asObject());
        if (fallback.isObject() && fallback.asObject()->hasInternalSlot()
            && fallback.asObject()->internalSlot()->hasOwnProperty(state, state.context()->staticStrings().lazyInitializedNumberFormat())) {
            return fallback.asObject();
        }
    }

    ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    return nullptr;
}

static Value builtinIntlNumberFormatConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kNumberFormat);
    Value locales, options;
    if (argc >= 1) {
        locales = argv[0];
    }
    if (argc >= 2) {
        options = argv[1];
    }

    // ChainNumberFormat is a normative-optional ECMA-402 feature. When
    // called as a function with a NumberFormat-prototype receiver, attach a
    // freshly initialized formatter under this realm's private fallback Symbol.
    if (!newTarget.hasValue() && thisValue.isObject()) {
        Object* numberFormatPrototype = state.context()->globalObject()->intlNumberFormatPrototype();
        Value prototype = thisValue;
        bool hasNumberFormatPrototype = false;
        while (prototype.isObject()) {
            prototype = prototype.asObject()->getPrototype(state);
            if (prototype.isObject() && prototype.asObject() == numberFormatPrototype) {
                hasNumberFormatPrototype = true;
                break;
            }
        }

        if (hasNumberFormatPrototype) {
            Object* numberFormat = new Object(state, numberFormatPrototype);
            IntlNumberFormat::initialize(state, numberFormat, locales, options);
            Symbol* fallbackSymbol = state.context()->globalObject()->intlLegacyConstructedSymbol();
            thisValue.asObject()->defineOwnPropertyThrowsException(
                state, ObjectPropertyName(state, Value(fallbackSymbol)),
                ObjectPropertyDescriptor(Value(numberFormat),
                                         (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::NonWritablePresent | ObjectPropertyDescriptor::NonEnumerablePresent | ObjectPropertyDescriptor::NonConfigurablePresent)));
            return thisValue;
        }
    }

    // If NewTarget is undefined, let newTarget be the active function object, else let newTarget be NewTarget.
    Object* newTargetVariable;
    if (!newTarget.hasValue()) {
        newTargetVariable = state.resolveCallee();
    } else {
        newTargetVariable = newTarget.value();
    }

    // Let numberFormat be ? OrdinaryCreateFromConstructor(newTarget, "%NumberFormatPrototype%", « [[InitializedNumberFormat]], [[Locale]], [[DataLocale]], [[NumberingSystem]], [[Style]], [[Unit]], [[UnitDisplay]], [[Currency]], [[CurrencyDisplay]], [[CurrencySign]], [[MinimumIntegerDigits]], [[MinimumFractionDigits]], [[MaximumFractionDigits]], [[MinimumSignificantDigits]], [[MaximumSignificantDigits]], [[RoundingType]], [[Notation]], [[CompactDisplay]], [[UseGrouping]], [[SignDisplay]], [[BoundFormat]] »).
    Object* proto = Object::getPrototypeFromConstructor(state, newTargetVariable, [](ExecutionState& state, Context* realm) -> Object* {
        return realm->globalObject()->intlNumberFormatPrototype();
    });
    Object* numberFormat = new Object(state, proto);
    IntlNumberFormat::initialize(state, numberFormat, locales, options);
    return numberFormat;
}

static Value builtinIntlNumberFormatResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Object* numberFormat = unwrapNumberFormat(state, thisValue);
    Object* internalSlot = numberFormat->internalSlot();
    Object* result = new Object(state);


    setFormatOpt(state, internalSlot, result, String::fromASCII("locale"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("numberingSystem"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("style"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("currency"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("currencyDisplay"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("currencySign"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("unit"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("unitDisplay"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("minimumIntegerDigits"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("minimumFractionDigits"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("maximumFractionDigits"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("minimumSignificantDigits"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("maximumSignificantDigits"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("useGrouping"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("notation"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("compactDisplay"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("signDisplay"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("roundingIncrement"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("roundingMode"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("roundingPriority"));
    setFormatOpt(state, internalSlot, result, String::fromASCII("trailingZeroDisplay"));

    return result;
}

static Value builtinIntlNumberFormatFormatToParts(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let nf be the this value.
    // If Type(nf) is not Object, throw a TypeError exception.
    // If nf does not have an [[InitializedNumberFormat]] internal slot, throw a TypeError exception.
    if (!thisValue.isObject() || !thisValue.asObject()->hasInternalSlot() || !thisValue.asObject()->internalSlot()->hasOwnProperty(state, state.context()->staticStrings().lazyInitializedNumberFormat())) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    // Let x be ? ToNumeric(value).
    double x = argv[0].toNumber(state);
    // Return ? FormatNumericToParts(nf, x).
    return IntlNumberFormat::formatToParts(state, thisValue.asObject(), x);
}

static Value builtinIntlNumberFormatFormatRange(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->hasInternalSlot() || !thisValue.asObject()->internalSlot()->hasOwnProperty(state, state.context()->staticStrings().lazyInitializedNumberFormat())) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    if (argv[0].isUndefined() || argv[1].isUndefined()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid parameter: undefined");
    }

    if (argv[0].isNumber() && argv[1].isNumber()) {
        return IntlNumberFormat::formatRange(state, thisValue.asObject(), argv[0].asNumber(), argv[1].asNumber());
    } else {
        return IntlNumberFormat::formatRange(state, thisValue.asObject(),
                                             toIntlDecimalString(state, argv[0]), toIntlDecimalString(state, argv[1]));
    }
}

static Value builtinIntlNumberFormatFormatRangeToParts(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->hasInternalSlot() || !thisValue.asObject()->internalSlot()->hasOwnProperty(state, state.context()->staticStrings().lazyInitializedNumberFormat())) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    if (argv[0].isUndefined() || argv[1].isUndefined()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid parameter: undefined");
    }

    return IntlNumberFormat::formatRangeToParts(state, thisValue.asObject(),
                                                toIntlDecimalString(state, argv[0]), toIntlDecimalString(state, argv[1]));
}

static Value builtinIntlNumberFormatSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If options is not provided, then let options be undefined.
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    // Let availableLocales be the value of the [[availableLocales]] internal property of the standard built-in object that is the initial value of Intl.NumberFormat.
    const auto& availableLocales = state.context()->vmInstance()->intlNumberFormatAvailableLocales();
    // Let requestedLocales be the result of calling the CanonicalizeLocaleList abstract operation (defined in 9.2.1) with argument locales.
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    // Return the result of calling the SupportedLocales abstract operation (defined in 9.2.8) with arguments availableLocales, requestedLocales, and options.
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}
#endif

#if defined(ENABLE_INTL_PLURALRULES)
static Value builtinIntlPluralRulesConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kPluralRules);
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

#if defined(ENABLE_RUNTIME_ICU_BINDER)
    UVersionInfo versionArray;
    u_getVersion(versionArray);
    if (versionArray[0] < 60) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Intl.PluralRules needs 60+ version of ICU");
    }
#endif

    Value locales = argc >= 1 ? argv[0] : Value();
    Value options = argc >= 2 ? argv[1] : Value();

    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* constructorRealm) -> Object* {
        return constructorRealm->globalObject()->intlPluralRulesPrototype();
    });

    return new IntlPluralRulesObject(state, proto, locales, options);
}

static Value builtinIntlPluralRulesSelect(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // https://www.ecma-international.org/ecma-402/6.0/index.html#sec-intl.pluralrules.prototype.select
    // Let pr be the this value.
    // If Type(pr) is not Object, throw a TypeError exception.
    // If pr does not have an [[InitializedPluralRules]] internal slot, throw a TypeError exception.
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlPluralRulesObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    // Let n be ? ToNumber(value).
    double n = argv[0].toNumber(state);
    // Return ? ResolvePlural(pr, n).
    return thisValue.asObject()->asIntlPluralRulesObject()->asIntlPluralRulesObject()->resolvePlural(state, n);
}

static Value builtinIntlPluralRulesSelectRange(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // https://tc39.es/ecma402/#sec-intl.pluralrules.prototype.selectrange
    // Perform ? RequireInternalSlot(pr, [[InitializedPluralRules]]).
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlPluralRulesObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    // If start is undefined or end is undefined, throw a TypeError exception.
    if (argv[0].isUndefined() || argv[1].isUndefined()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid parameter: undefined");
    }
    // Let x be ? ToNumber(start).
    double x = argv[0].toNumber(state);
    // Let y be ? ToNumber(end).
    double y = argv[1].toNumber(state);

    // Return ? ResolvePluralRange(pr, x, y).
    return thisValue.asObject()->asIntlPluralRulesObject()->asIntlPluralRulesObject()->resolvePluralRange(state, x, y);
}

static Value builtinIntlPluralRulesResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let pr be the this value.
    // If Type(pr) is not Object, throw a TypeError exception.
    // If pr does not have an [[InitializedPluralRules]] internal slot, throw a TypeError exception.
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlPluralRulesObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlPluralRulesObject* pr = thisValue.asObject()->asIntlPluralRulesObject();

    // Let options be ! ObjectCreate(%ObjectPrototype%).
    Object* options = new Object(state);
    // For each row of Table 8, except the header row, in table order, do
    // Let p be the Property value of the current row.
    // Let v be the value of pr's internal slot whose name is the Internal Slot value of the current row.
    // If v is not undefined, then
    // Perform ! CreateDataPropertyOrThrow(options, p, v).

    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazySmallLetterLocale()), ObjectPropertyDescriptor(pr->locale(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyType()), ObjectPropertyDescriptor(pr->type(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyNotation()), ObjectPropertyDescriptor(pr->notation(), ObjectPropertyDescriptor::AllPresent));
    if (pr->compactDisplay()) {
        options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyCompactDisplay()), ObjectPropertyDescriptor(pr->compactDisplay(), ObjectPropertyDescriptor::AllPresent));
    }
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyMinimumIntegerDigits()), ObjectPropertyDescriptor(Value(Value::DoubleToIntConvertibleTestNeeds, pr->minimumIntegerDigits()), ObjectPropertyDescriptor::AllPresent));

    if (!pr->minimumSignificantDigits().isUndefined()) {
        options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyMinimumSignificantDigits()), ObjectPropertyDescriptor(pr->minimumSignificantDigits(), ObjectPropertyDescriptor::AllPresent));
        options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyMaximumSignificantDigits()), ObjectPropertyDescriptor(pr->maximumSignificantDigits(), ObjectPropertyDescriptor::AllPresent));
    }
    if (!pr->minimumFractionDigits().isUndefined()) {
        options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyMinimumFractionDigits()), ObjectPropertyDescriptor(pr->minimumFractionDigits(), ObjectPropertyDescriptor::AllPresent));
        options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyMaximumFractionDigits()), ObjectPropertyDescriptor(pr->maximumFractionDigits(), ObjectPropertyDescriptor::AllPresent));
    }

    // Let pluralCategories be a List of Strings representing the possible results of PluralRuleSelect for the selected locale pr.[[Locale]]. This List consists of unique string values, from the the list "zero", "one", "two", "few", "many" and "other", that are relevant for the locale whose localization is specified in LDML Language Plural Rules.
    // Perform ! CreateDataProperty(options, "pluralCategories", CreateArrayFromList(pluralCategories)).
    ArrayObject* pluralCategories = new ArrayObject(state);

    UErrorCode status = U_ZERO_ERROR;
    UEnumeration* ue = uplrules_getKeywords(pr->icuPluralRules(), &status);
    ASSERT(U_SUCCESS(status));
    Vector<String*, GCUtil::gc_malloc_allocator<String*>> v;
    do {
        int32_t size;
        const char* str = uenum_next(ue, &size, &status);
        ASSERT(U_SUCCESS(status));

        if (!str) {
            break;
        }

        v.pushBack(String::fromUTF8(str, size));
    } while (true);


    constexpr std::array<const char*, 6> candidates = { { "zero", "one", "two", "few", "many", "other" } };

    size_t i = 0;
    for (auto candidate : candidates) {
        for (auto s : v) {
            if (s->equals(candidate, strlen(candidate))) {
                pluralCategories->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, i++), ObjectPropertyDescriptor(Value(s), ObjectPropertyDescriptor::AllPresent));
                break;
            }
        }
    }

    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(AtomicString(state.context()->atomicStringMap(), "pluralCategories", sizeof("pluralCategories") - 1, AtomicString::FromExternalMemory)),
                                              ObjectPropertyDescriptor(pluralCategories, ObjectPropertyDescriptor::AllPresent));

    uenum_close(ue);

    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyRoundingIncrement()), ObjectPropertyDescriptor(Value(Value::DoubleToIntConvertibleTestNeeds, pr->roundingIncrement()), ObjectPropertyDescriptor::AllPresent));

    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyRoundingMode()), ObjectPropertyDescriptor(pr->roundingMode(), ObjectPropertyDescriptor::AllPresent));

    Value roundingType;
    switch (pr->computedRoundingPriority()) {
    case Intl::RoundingPriority::Auto:
        roundingType = state.context()->staticStrings().lazyAuto().string();
        break;
    case Intl::RoundingPriority::MorePrecision:
        roundingType = state.context()->staticStrings().lazyMorePrecision().string();
        break;
    case Intl::RoundingPriority::LessPrecision:
        roundingType = state.context()->staticStrings().lazyLessPrecision().string();
        break;
    default:
        ASSERT_NOT_REACHED();
    }

    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyRoundingPriority()), ObjectPropertyDescriptor(roundingType, ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyTrailingZeroDisplay()), ObjectPropertyDescriptor(pr->trailingZeroDisplay(), ObjectPropertyDescriptor::AllPresent));

    // Return options.
    return options;
}

static Value builtinIntlPluralRulesSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If options is not provided, then let options be undefined.
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    // Let availableLocales be the value of the [[availableLocales]] internal property of the standard built-in object that is the initial value of Intl.Collator.
    const auto& availableLocales = state.context()->vmInstance()->intlPluralRulesAvailableLocales();
    // Let requestedLocales be the result of calling the CanonicalizeLocaleList abstract operation (defined in 9.2.1) with argument locales.
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    // Return the result of calling the SupportedLocales abstract operation (defined in 9.2.8) with arguments availableLocales, requestedLocales, and options.
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}
#endif

static Value builtinIntlLocaleConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kLocale);
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

    Value tagValue = argv[0];

    // If Type(tag) is not String or Object, throw a TypeError exception.
    if (!tagValue.isObject() && !tagValue.isString()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "First argument of Intl.Locale should be String or Object");
    }

    String* tag;
    // If Type(tag) is Object and tag has an [[InitializedLocale]] internal slot, then
    if (tagValue.isObject() && tagValue.asObject()->isIntlLocaleObject()) {
        // Let tag be tag.[[Locale]].
        tag = tagValue.asObject()->asIntlLocaleObject()->locale();
    } else {
        // Else,
        // Let tag be ? ToString(tag).
        tag = tagValue.toString(state);
    }

    Object* options;
    // If options is undefined, then
    if (argc <= 1 || argv[1].isUndefined()) {
        // Let options be ! ObjectCreate(null).
        options = new Object(state, Object::PrototypeIsNull);
    } else {
        // Let options be ? ToObject(options).
        options = argv[1].toObject(state);
    }

    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* constructorRealm) -> Object* {
        return constructorRealm->globalObject()->intlLocalePrototype();
    });
    return new IntlLocaleObject(state, proto, tag, options);
}

static Value builtinIntlLocaleToString(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let loc be the this value.
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    // Return loc.[[Locale]].
    return loc.asObject()->asIntlLocaleObject()->locale();
}

static Value builtinIntlLocaleBaseNameGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->baseName();
}

static Value builtinIntlLocaleCalendarGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->calendar().hasValue() ? loc.asObject()->asIntlLocaleObject()->calendar().value() : Value();
}

static Value builtinIntlLocaleCaseFirstGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->caseFirst().hasValue() ? loc.asObject()->asIntlLocaleObject()->caseFirst().value() : Value();
}

static Value builtinIntlLocaleCollationGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->collation().hasValue() ? loc.asObject()->asIntlLocaleObject()->collation().value() : Value();
}

static Value builtinIntlLocaleHourCycleGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->hourCycle().hasValue() ? loc.asObject()->asIntlLocaleObject()->hourCycle().value() : Value();
}

static Value builtinIntlLocaleFirstDayOfWeekGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->firstDayOfWeek().hasValue() ? loc.asObject()->asIntlLocaleObject()->firstDayOfWeek().value() : Value();
}

static Value builtinIntlLocaleNumericGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->numeric().hasValue() ? Value(loc.asObject()->asIntlLocaleObject()->numeric().value()->equals("yes")) : Value(false);
}

static Value builtinIntlLocaleNumberingSystemGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->numberingSystem().hasValue() ? loc.asObject()->asIntlLocaleObject()->numberingSystem().value() : Value();
}

static Value builtinIntlLocaleLanguageGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return loc.asObject()->asIntlLocaleObject()->language();
}

static Value builtinIntlLocaleScriptGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    auto r = loc.asObject()->asIntlLocaleObject()->script();
    if (r->length()) {
        return r;
    } else {
        return Value();
    }
}

static Value builtinIntlLocaleRegionGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    auto r = loc.asObject()->asIntlLocaleObject()->region();
    if (r->length()) {
        return r;
    } else {
        return Value();
    }
}

static Value builtinIntlLocaleVariantsGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    auto r = loc.asObject()->asIntlLocaleObject()->variants();
    if (r->length()) {
        return r;
    } else {
        return Value();
    }
}

static size_t icuLocleToBCP47Locale(char* buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '_') {
            buf[i] = '-';
        } else if ((std::numeric_limits<char>::is_signed && buf[i] < 0) || (!std::numeric_limits<char>::is_signed && buf[i] > 127)) {
            // when using uloc_addLikelySubtags with `und-...` input, old version of ICU shows weird behavior
            // it contains minus value in string
            buf[i] = 0;
            len = i;
            break;
        } else if (buf[i] == '@') { // we should ignore tags after '@'. ex) es-Latn-ES@currency=ESP -> es-Latn-ES
            buf[i] = 0;
            len = i;
            break;
        }
    }

    if (len) {
        for (size_t i = 0; i < len - 1; i++) {
            if (buf[i] == '-' && buf[i + 1] == '-') {
                for (size_t j = i; j < len - 1; j++) {
                    buf[j] = buf[j + 1];
                }
                len--;
                buf[len] = 0;
            }
        }
    }
    ASSERT(buf[len] == 0);
    return len;
}

static Value builtinIntlLocaleMaximize(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    // Let maximal be the result of the Add Likely Subtags algorithm applied to loc.[[Locale]]. If an error is signaled, set maximal to loc.[[Locale]].
    // Return ! Construct(%Locale%, maximal).
    IntlLocaleObject* localeObject = loc.asObject()->asIntlLocaleObject();
    String* locale = localeObject->locale();
    auto u8Locale = locale->toNonGCUTF8StringData();
    UErrorCode status = U_ZERO_ERROR;
    char buf[128];
    int32_t len = uloc_addLikelySubtags(u8Locale.data(), buf, sizeof(buf), &status);
    if (U_SUCCESS(status)) {
        size_t newLen = icuLocleToBCP47Locale(buf, strlen(buf));
        StringBuilder sb;
        sb.appendString(buf, newLen);
        sb.appendSubString(locale, localeObject->baseName()->length(), locale->length());
        return new IntlLocaleObject(state, sb.finalize(), new Object(state, Object::PrototypeIsNull));

    } else if (status != U_BUFFER_OVERFLOW_ERROR) {
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "Unexpected error is occured while parsing locale");
    }
    status = U_ZERO_ERROR;
    char* newBuf = (char*)alloca(len + 1);
    uloc_addLikelySubtags(u8Locale.data(), newBuf, len + 1, &status);
    ASSERT(U_SUCCESS(status));

    size_t newLen = icuLocleToBCP47Locale(newBuf, strlen(newBuf));
    StringBuilder sb;
    sb.appendString(newBuf, newLen);
    sb.appendSubString(locale, localeObject->baseName()->length(), locale->length());
    return new IntlLocaleObject(state, sb.finalize(), new Object(state, Object::PrototypeIsNull));
}

static Value builtinIntlLocaleMinimize(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value loc = thisValue;
    // If Type(loc) is not Object or loc does not have an [[InitializedLocale]] internal slot, then
    if (!loc.isObject() || !loc.asObject()->isIntlLocaleObject()) {
        // Throw a TypeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    // Let minimal be the result of the Remove Likely Subtags algorithm applied to loc.[[Locale]]. If an error is signaled, set minimal to loc.[[Locale]].
    // Return ! Construct(%Locale%, minimal).
    IntlLocaleObject* localeObject = loc.asObject()->asIntlLocaleObject();
    String* locale = localeObject->locale();
    auto u8Locale = locale->toNonGCUTF8StringData();
    UErrorCode status = U_ZERO_ERROR;
    char buf[128];
    int32_t len = uloc_minimizeSubtags(u8Locale.data(), buf, sizeof(buf), &status);
    if (U_SUCCESS(status)) {
        size_t newLen = icuLocleToBCP47Locale(buf, len);
        StringBuilder sb;
        sb.appendString(buf, newLen);
        sb.appendSubString(locale, localeObject->baseName()->length(), locale->length());
        return new IntlLocaleObject(state, sb.finalize(), new Object(state, Object::PrototypeIsNull));
    } else if (status != U_BUFFER_OVERFLOW_ERROR) {
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "Unexpected error is occured while parsing locale");
    }
    status = U_ZERO_ERROR;
    char* newBuf = (char*)alloca(len + 1);
    len = uloc_minimizeSubtags(u8Locale.data(), newBuf, len + 1, &status);
    ASSERT(U_SUCCESS(status));

    size_t newLen = icuLocleToBCP47Locale(newBuf, len);
    StringBuilder sb;
    sb.appendString(newBuf, newLen);
    sb.appendSubString(locale, localeObject->baseName()->length(), locale->length());
    return new IntlLocaleObject(state, sb.finalize(), new Object(state, Object::PrototypeIsNull));
}

// ECMA-402 originally exposed these methods as accessors. Keep track of
// the invoked entry point even if the public name has been redefined.
template <AtomicString (StaticStrings::*getterName)()>
static void countLocaleInfo(ExecutionState& state)
{
#if defined(ESCARGOT_V8_COMPAT)
    auto name = state.resolveCallee()->codeBlock()->functionName();
    bool getter = name == (state.context()->staticStrings().*getterName)();
    V8UseCounter::count(state, getter ? V8UseCounter::kLocaleInfoObsoletedGetters : V8UseCounter::kLocaleInfoFunctions);
#endif
}

static Value builtinIntlLocaleCalendarsGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    countLocaleInfo<&StaticStrings::lazyGetSpaceCalendars>(state);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlLocaleObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlLocaleObject()->calendars(state);
}

static Value builtinIntlLocaleCollationsGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    countLocaleInfo<&StaticStrings::lazyGetSpaceCollations>(state);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlLocaleObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlLocaleObject()->collations(state);
}

static Value builtinIntlLocaleHourCyclesGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    countLocaleInfo<&StaticStrings::lazyGetSpaceHourCycles>(state);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlLocaleObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlLocaleObject()->hourCycles(state);
}

static Value builtinIntlLocaleNumberingSystemsGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    countLocaleInfo<&StaticStrings::lazyGetSpaceNumberingSystems>(state);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlLocaleObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlLocaleObject()->numberingSystems(state);
}

static Value builtinIntlLocaleTextInfoGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    countLocaleInfo<&StaticStrings::lazyGetSpaceTextInfo>(state);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlLocaleObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlLocaleObject()->textInfo(state);
}

static Value builtinIntlLocaleWeekInfoGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    countLocaleInfo<&StaticStrings::lazyGetSpaceWeekInfo>(state);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlLocaleObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlLocaleObject()->weekInfo(state);
}

static Value builtinIntlLocaleTimeZonesGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    countLocaleInfo<&StaticStrings::lazyGetSpaceTimeZones>(state);
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlLocaleObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlLocaleObject()->timeZones(state);
}

#if defined(ENABLE_INTL_RELATIVETIMEFORMAT)
static Value builtinIntlRelativeTimeFormatConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kRelativeTimeFormat);
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

#if defined(ENABLE_RUNTIME_ICU_BINDER)
    UVersionInfo versionArray;
    u_getVersion(versionArray);
    if (versionArray[0] < 64) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Intl.RelativeTimeFormat needs 64+ version of ICU");
    }
#endif

    Value locales = argc >= 1 ? argv[0] : Value();
    Value options = argc >= 2 ? argv[1] : Value();

    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* constructorRealm) -> Object* {
        return constructorRealm->globalObject()->intlRelativeTimeFormatPrototype();
    });

    return new IntlRelativeTimeFormatObject(state, proto, locales, options);
}

static Value builtinIntlRelativeTimeFormatResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlRelativeTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlRelativeTimeFormatObject* r = thisValue.asObject()->asIntlRelativeTimeFormatObject();

    // Let options be ! ObjectCreate(%ObjectPrototype%).
    Object* options = new Object(state);

    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazySmallLetterLocale()), ObjectPropertyDescriptor(r->locale(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyStyle()), ObjectPropertyDescriptor(r->style(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyNumeric()), ObjectPropertyDescriptor(r->numeric(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->staticStrings().lazyNumberingSystem()), ObjectPropertyDescriptor(r->numberingSystem(), ObjectPropertyDescriptor::AllPresent));

    return options;
}

static Value builtinIntlRelativeTimeFormatSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    // Let availableLocales be %RelativeTimeFormat%.[[AvailableLocales]].
    const auto& availableLocales = state.context()->vmInstance()->intlRelativeTimeFormatAvailableLocales();
    // Let requestedLocales be ? CanonicalizeLocaleList(locales).
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    // Return ? SupportedLocales(availableLocales, requestedLocales, options).
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}

static Value builtinIntlRelativeTimeFormatFormat(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlRelativeTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    // Let relativeTimeFormat be the this value.
    // Perform ? RequireInternalSlot(relativeTimeFormat, [[InitializedRelativeTimeFormat]]).
    // Let value be ? ToNumber(value).
    double value = argv[0].toNumber(state);
    // Let unit be ? ToString(unit).
    String* unit = argv[1].toString(state);
    // Return ? FormatRelativeTime(relativeTimeFormat, value, unit).
    return thisValue.asObject()->asIntlRelativeTimeFormatObject()->format(state, value, unit);
}

static Value builtinIntlRelativeTimeFormatFormatToParts(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlRelativeTimeFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    // Let relativeTimeFormat be the this value.
    // Perform ? RequireInternalSlot(relativeTimeFormat, [[InitializedRelativeTimeFormat]]).
    // Let value be ? ToNumber(value).
    double value = argv[0].toNumber(state);
    // Let unit be ? ToString(unit).
    String* unit = argv[1].toString(state);
    // Return ? FormatRelativeTimeToParts(relativeTimeFormat, value, unit).
    return thisValue.asObject()->asIntlRelativeTimeFormatObject()->formatToParts(state, value, unit);
}
#endif

#if defined(ENABLE_INTL_DISPLAYNAMES)
static Value builtinIntlDisplayNamesConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kDisplayNames);
    // https://402.ecma-international.org/8.0/#sec-Intl.DisplayNames
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* realm) -> Object* {
        return realm->globalObject()->intlDisplayNamesPrototype();
    });
    return new IntlDisplayNamesObject(state, proto, argv[0], argv[1]);
}

static Value builtinIntlDisplayNamesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDisplayNamesObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlDisplayNamesObject* r = thisValue.asObject()->asIntlDisplayNamesObject();
    return r->of(state, argv[0]);
}

static Value builtinIntlDisplayNamesResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDisplayNamesObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlDisplayNamesObject* r = thisValue.asObject()->asIntlDisplayNamesObject();

    Object* options = new Object(state);

    auto& staticStrings = state.context()->staticStrings();
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazySmallLetterLocale()), ObjectPropertyDescriptor(r->locale(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazyStyle()), ObjectPropertyDescriptor(r->style(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazyType()), ObjectPropertyDescriptor(r->type(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazyFallback()), ObjectPropertyDescriptor(r->fallback(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazyLanguageDisplay()), ObjectPropertyDescriptor(r->languageDisplay(), ObjectPropertyDescriptor::AllPresent));
    return options;
}
#endif

#if defined(ENABLE_INTL_LISTFORMAT)
static Value builtinIntlListFormatConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kListFormat);
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* realm) -> Object* {
        return realm->globalObject()->intlListFormatPrototype();
    });
    if (argc >= 2) {
        return new IntlListFormatObject(state, proto, argv[0], argv[1]);
    } else if (argc >= 1) {
        return new IntlListFormatObject(state, proto, argv[0], Value());
    } else {
        return new IntlListFormatObject(state, proto, Value(), Value());
    }
}

static Value builtinIntlListFormatSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    const auto& availableLocales = state.context()->vmInstance()->intlListFormatAvailableLocales();
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}

static Value builtinIntlListFormatResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlListFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlListFormatObject* r = thisValue.asObject()->asIntlListFormatObject();

    Object* options = new Object(state);

    auto& staticStrings = state.context()->staticStrings();
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazySmallLetterLocale()), ObjectPropertyDescriptor(r->locale(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazyType()), ObjectPropertyDescriptor(r->type(), ObjectPropertyDescriptor::AllPresent));
    options->defineOwnPropertyThrowsException(state, ObjectPropertyName(staticStrings.lazyStyle()), ObjectPropertyDescriptor(r->style(), ObjectPropertyDescriptor::AllPresent));
    return options;
}

static Value builtinIntlListFormatFormat(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlListFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlListFormatObject* r = thisValue.asObject()->asIntlListFormatObject();
    return r->format(state, argv[0]);
}

static Value builtinIntlListFormatFormatToParts(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlListFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlListFormatObject* r = thisValue.asObject()->asIntlListFormatObject();
    return r->formatToParts(state, argv[0]);
}
#endif

#if defined(ENABLE_INTL_DURATIONFORMAT)
static Value builtinIntlDurationFormatConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kDurationFormat);
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* realm) -> Object* {
        return realm->globalObject()->intlDurationFormatPrototype();
    });
    if (argc >= 2) {
        return new IntlDurationFormatObject(state, proto, argv[0], argv[1]);
    } else if (argc >= 1) {
        return new IntlDurationFormatObject(state, proto, argv[0], Value());
    } else {
        return new IntlDurationFormatObject(state, proto, Value(), Value());
    }
}

static Value builtinIntlDurationFormatResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDurationFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlDurationFormatObject* r = thisValue.asObject()->asIntlDurationFormatObject();
    return r->resolvedOptions(state);
}

static Value builtinIntlDurationFormatFormat(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDurationFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlDurationFormatObject* r = thisValue.asObject()->asIntlDurationFormatObject();
    return r->format(state, argv[0]);
}

static Value builtinIntlDurationFormatFormatToParts(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlDurationFormatObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlDurationFormatObject* r = thisValue.asObject()->asIntlDurationFormatObject();
    return r->formatToParts(state, argv[0]);
}

static Value builtinIntlDurationFormatSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    const auto& availableLocales = state.context()->vmInstance()->intlDurationFormatAvailableLocales();
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}

#endif
#if defined(ENABLE_INTL_SEGMENTER)
static Value builtinIntlSegmenterConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kSegmenter);
    // If NewTarget is undefined, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
        return Value();
    }

    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* realm) -> Object* {
        return realm->globalObject()->intlSegmenterPrototype();
    });
    if (argc >= 2) {
        return new IntlSegmenterObject(state, proto, argv[0], argv[1]);
    } else if (argc >= 1) {
        return new IntlSegmenterObject(state, proto, argv[0], Value());
    } else {
        return new IntlSegmenterObject(state, proto, Value(), Value());
    }
}

static Value builtinIntlSegmenterResolvedOptions(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlSegmenterObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    IntlSegmenterObject* r = thisValue.asObject()->asIntlSegmenterObject();
    return r->resolvedOptions(state);
}

static Value builtinIntlSegmenterSupportedLocalesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    Value locales = argv[0];
    Value options;
    if (argc >= 2) {
        options = argv[1];
    }
    const auto& availableLocales = state.context()->vmInstance()->intlSegmenterAvailableLocales();
    ValueVector requestedLocales = Intl::canonicalizeLocaleList(state, locales);
    return Intl::supportedLocales(state, availableLocales, requestedLocales, options);
}

static Value builtinIntlSegmenterSegment(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlSegmenterObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlSegmenterObject()->segment(state, argv[0].toString(state));
}

static Value builtinIntlSegmentsIterator(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlSegmentsObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }

    return thisValue.asObject()->asIntlSegmentsObject()->createIteratorObject(state);
}

static Value builtinIntlSegmentsContaining(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlSegmentsObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlSegmentsObject()->containing(state, argv[0]);
}

static Value builtinIntlSegmentsIteratorNext(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isIntlSegmentsIteratorObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Method called on incompatible receiver");
    }
    return thisValue.asObject()->asIntlSegmentsIteratorObject()->next(state);
}

#endif

static Value builtinIntlGetCanonicalLocales(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let ll be ? CanonicalizeLocaleList(locales).
    ValueVector ll = Intl::canonicalizeLocaleList(state, argv[0]);
    // Return CreateArrayFromList(ll);
    return Object::createArrayFromList(state, ll);
}

static ValueVector availableCalendars()
{
    ValueVector resultVector;

    auto ns = Intl::calendarsForLocale(String::emptyString(), false);

    for (const auto& s : ns) {
        resultVector.pushBack(String::fromUTF8(s.data(), s.length()));
    }
    return resultVector;
}

static ValueVector availableCollation()
{
    ValueVector resultVector;
    UErrorCode status = U_ZERO_ERROR;
    LocalResourcePointer<UEnumeration> collation(
        ucol_getKeywordValues("collation", &status),
        [](UEnumeration* fmt) { uenum_close(fmt); });

    if (!U_SUCCESS(status)) {
        return {};
    }

    const char* buffer;
    int32_t bufferLength = 0;
    while ((buffer = uenum_next(collation.get(), &bufferLength, &status)) && U_SUCCESS(status)) {
        std::string co(uloc_toUnicodeLocaleType("co", buffer));
        if (co == "search") {
            continue;
        }
        if (co == "standard") {
            continue;
        }
        resultVector.pushBack(String::fromUTF8(co.data(), co.size()));
    }

    if (!U_SUCCESS(status)) {
        return {};
    }

    return resultVector;
}

static ValueVector availableCurrency()
{
    ValueVector resultVector;
    UErrorCode status = U_ZERO_ERROR;

    LocalResourcePointer<UEnumeration> curr(
        ucurr_getKeywordValuesForLocale("currency", "", false, &status),
        [](UEnumeration* fmt) { uenum_close(fmt); });

    if (!U_SUCCESS(status)) {
        return {};
    }

    const char* buffer;
    int32_t bufferLength = 0;
    while ((buffer = uenum_next(curr.get(), &bufferLength, &status)) && U_SUCCESS(status)) {
        resultVector.pushBack(String::fromUTF8(buffer, bufferLength));
    }

    if (!U_SUCCESS(status)) {
        return {};
    }

    return resultVector;
}

static ValueVector availableNumberingSystem()
{
    ValueVector resultVector;
    auto ns = Intl::numberingSystemsForLocale(String::emptyString());

    for (const auto& s : ns) {
        resultVector.pushBack(String::fromUTF8(s.data(), s.length()));
    }

    return resultVector;
}

static ValueVector availableTimeZone()
{
    // 1. Let records be AvailableNamedTimeZoneIdentifiers().
    // 2. Let result be a new empty List.
    // 3. For each element timeZoneIdentifierRecord of records, do
    //   a. If timeZoneIdentifierRecord.[[Identifier]] is timeZoneIdentifierRecord.[[PrimaryIdentifier]], then
    //     i. Append timeZoneIdentifierRecord.[[Identifier]] to result.
    // 4. Return result.
    ValueVector resultVector;
    Intl::availableTimeZones([&](const char* data, size_t len) {
        resultVector.pushBack(String::fromUTF8(data, len));
    });
    return resultVector;
}

static ValueVector availableUnit()
{
    // ecma402 #sec-issanctionedsimpleunitidentifier
    ValueVector resultVector;
    std::array<const char*, 45> data = {
        "acre", "bit", "byte", "celsius",
        "centimeter", "day", "degree", "fahrenheit",
        "fluid-ounce", "foot", "gallon", "gigabit",
        "gigabyte", "gram", "hectare", "hour",
        "inch", "kilobit", "kilobyte", "kilogram",
        "kilometer", "liter", "megabit", "megabyte",
        "meter", "microsecond", "mile", "mile-scandinavian",
        "millimeter", "milliliter", "millisecond", "minute",
        "month", "nanosecond", "ounce", "percent",
        "petabyte", "pound", "second", "stone",
        "terabit", "terabyte", "week", "yard",
        "year"
    };
    for (size_t i = 0; i < data.size(); i++) {
        resultVector.pushBack(String::fromASCII(data[i], strlen(data[i])));
    }
    return resultVector;
}


// https://402.ecma-international.org/12.0/index.html#sec-intl.supportedvaluesof
static Value builtinIntlSupportedValuesOf(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let key be ? ToString(key).
    String* key = argv[0].toString(state);
    ValueVector resultVector;
    // If key is "calendar", then
    if (key->equals("calendar")) {
        resultVector = availableCalendars();
    } else if (key->equals("collation")) {
        // Else if key is "collation", then
        resultVector = availableCollation();
    } else if (key->equals("currency")) {
        // Else if key is "currency", then
        resultVector = availableCurrency();
    } else if (key->equals("numberingSystem")) {
        // Else if key is "numberingSystem", then
        resultVector = availableNumberingSystem();
    } else if (key->equals("timeZone")) {
        // Else if key is "timeZone", then
        resultVector = availableTimeZone();
    } else if (key->equals("unit")) {
        // Else if key is "unit", then
        resultVector = availableUnit();
    } else {
        // Throw a RangeError exception.
        ErrorObject::throwBuiltinError(state, ErrorCode::RangeError, "Invalid key");
    }

    ArrayObject* arr = Object::createArrayFromList(state, resultVector);
    arr->sort(state, arr->length(state), [](const Value& a, const Value& b) -> bool {
        return *a.asString() < *b.asString();
    });

    return arr;
}

void GlobalObject::initializeIntl(ExecutionState& state)
{
    ObjectPropertyNativeGetterSetterData* nativeData = new ObjectPropertyNativeGetterSetterData(true, false, true, [](ExecutionState& state, Object* self, const Value& receiver, const EncodedValue& privateDataFromObjectPrivateArea) -> Value {
                                                                                                    ASSERT(self->isGlobalObject());
                                                                                                    return self->asGlobalObject()->intl(); }, nullptr);

    defineNativeDataAccessorProperty(state, ObjectPropertyName(state.context()->staticStrings().Intl), nativeData, Value(Value::EmptyValue));
}

void GlobalObject::installIntl(ExecutionState& state)
{
    m_intl = new Object(state);
    m_intl->setGlobalIntrinsicObject(state);

    StaticStrings* strings = &state.context()->staticStrings();
    redefineOwnProperty(state, ObjectPropertyName(strings->Intl),
                        ObjectPropertyDescriptor(m_intl, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlCollator = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalCollator(), builtinIntlCollatorConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlCollator->setGlobalIntrinsicObject(state);
    m_intlCollator->getFunctionPrototype(state).asObject()->setGlobalIntrinsicObject(state);

    FunctionObject* compareFunction = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceCompare(), builtinIntlCollatorCompareGetter, 0, NativeFunctionInfo::Strict));
    m_intlCollator->getFunctionPrototype(state).asObject()->directDefineOwnProperty(state, strings->lazyCompare(),
                                                                                    ObjectPropertyDescriptor(JSGetterSetter(compareFunction, Value(Value::EmptyValue)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlCollator->getFunctionPrototype(state).asObject()->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                                                    ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlCollatorResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlCollator->getFunctionPrototype(state).asObject()->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                                                    ObjectPropertyDescriptor(strings->lazyIntlDotCollator().string(), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlCollator->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                            ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlCollatorSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDateTimeFormat = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalDateTimeFormat(), builtinIntlDateTimeFormatConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlDateTimeFormat->setGlobalIntrinsicObject(state);
    m_intlDateTimeFormatPrototype = m_intlDateTimeFormat->getFunctionPrototype(state).asObject();
    m_intlDateTimeFormatPrototype->setGlobalIntrinsicObject(state, true);

    m_intlDateTimeFormatPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                           ObjectPropertyDescriptor(strings->lazyIntlDotDateTimeFormat().string(), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    FunctionObject* formatFunction = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceFormat(), builtinIntlDateTimeFormatFormatGetter, 0, NativeFunctionInfo::Strict));
    m_intlDateTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyFormat(),
                                                           ObjectPropertyDescriptor(JSGetterSetter(formatFunction, Value(Value::EmptyValue)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlDateTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatToParts(),
                                                           ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatToParts(), builtinIntlDateTimeFormatFormatToParts, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDateTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatRange(),
                                                           ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatRange(), builtinIntlDateTimeFormatFormatRange, 2, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDateTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatRangeToParts(),
                                                           ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatRangeToParts(), builtinIntlDateTimeFormatFormatRangeToParts, 2, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDateTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                           ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlDateTimeFormatResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDateTimeFormat->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                                  ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlDateTimeFormatSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

#if defined(ENABLE_INTL_NUMBERFORMAT)
    m_intlNumberFormat = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalNumberFormat(), builtinIntlNumberFormatConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlNumberFormat->setGlobalIntrinsicObject(state);
    m_intlNumberFormatPrototype = m_intlNumberFormat->getFunctionPrototype(state).asObject();
    m_intlNumberFormatPrototype->setGlobalIntrinsicObject(state, true);

    {
        formatFunction = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceFormat(), builtinIntlNumberFormatFormatGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(formatFunction, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlNumberFormatPrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyFormat()), desc);
    }

    m_intlNumberFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatToParts(),
                                                         ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatToParts(), builtinIntlNumberFormatFormatToParts, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlNumberFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatRange(),
                                                         ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatRange(), builtinIntlNumberFormatFormatRange, 2, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlNumberFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatRangeToParts(),
                                                         ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatRangeToParts(), builtinIntlNumberFormatFormatRangeToParts, 2, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlNumberFormatPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                         ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlNumberFormatResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlNumberFormatPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                         ObjectPropertyDescriptor(Value(strings->lazyIntlDotNumberFormat().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlNumberFormat->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                                ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlNumberFormatSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
#endif

#if defined(ENABLE_INTL_PLURALRULES)
    m_intlPluralRules = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalPluralRules(), builtinIntlPluralRulesConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlPluralRules->setGlobalIntrinsicObject(state);

    m_intlPluralRulesPrototype = m_intlPluralRules->getFunctionPrototype(state).asObject();
    m_intlPluralRulesPrototype->setGlobalIntrinsicObject(state, true);

    m_intlPluralRulesPrototype->directDefineOwnProperty(state, strings->lazySelect(),
                                                        ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySelect(), builtinIntlPluralRulesSelect, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlPluralRulesPrototype->directDefineOwnProperty(state, strings->lazySelectRange(),
                                                        ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySelectRange(), builtinIntlPluralRulesSelectRange, 2, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlPluralRulesPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                        ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlPluralRulesResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlPluralRulesPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                        ObjectPropertyDescriptor(Value(strings->lazyIntlDotPluralRules().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlPluralRules->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                               ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlPluralRulesSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
#endif

    m_intlLocale = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalLocale(), builtinIntlLocaleConstructor, 1), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlLocale->setGlobalIntrinsicObject(state);

    m_intlLocalePrototype = m_intlLocale->getFunctionPrototype(state).asObject();
    m_intlLocalePrototype->setGlobalIntrinsicObject(state, true);

    m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                   ObjectPropertyDescriptor(Value(strings->lazyIntlDotLocale().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceBaseName(), builtinIntlLocaleBaseNameGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyBaseName()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceCalendar(), builtinIntlLocaleCalendarGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyCalendar()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceCaseFirst(), builtinIntlLocaleCaseFirstGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyCaseFirst()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceCollation(), builtinIntlLocaleCollationGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyCollation()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceHourCycle(), builtinIntlLocaleHourCycleGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyHourCycle()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceFirstDayOfWeek(), builtinIntlLocaleFirstDayOfWeekGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyFirstDayOfWeek()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceNumeric(), builtinIntlLocaleNumericGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyNumeric()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceNumberingSystem(), builtinIntlLocaleNumberingSystemGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyNumberingSystem()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceLanguage(), builtinIntlLocaleLanguageGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyLanguage()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceScript(), builtinIntlLocaleScriptGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyScript()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceRegion(), builtinIntlLocaleRegionGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyRegion()), desc);
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceVariants(), builtinIntlLocaleVariantsGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyVariants()), desc);
    }

    m_intlLocalePrototype->directDefineOwnProperty(state, strings->toString,
                                                   ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->toString, builtinIntlLocaleToString, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyMaximize(),
                                                   ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyMaximize(), builtinIntlLocaleMaximize, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyMinimize(),
                                                   ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyMinimize(), builtinIntlLocaleMinimize, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceCalendars(), builtinIntlLocaleCalendarsGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyCalendars()), desc);
        m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyGetCalendars(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetCalendars(), builtinIntlLocaleCalendarsGetter, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceCollations(), builtinIntlLocaleCollationsGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyCollations()), desc);
        m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyGetCollations(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetCollations(), builtinIntlLocaleCollationsGetter, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceHourCycles(), builtinIntlLocaleHourCyclesGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyHourCycles()), desc);
        m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyGetHourCycles(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetHourCycles(), builtinIntlLocaleHourCyclesGetter, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceNumberingSystems(), builtinIntlLocaleNumberingSystemsGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyNumberingSystems()), desc);
        m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyGetNumberingSystems(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetNumberingSystems(), builtinIntlLocaleNumberingSystemsGetter, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceTextInfo(), builtinIntlLocaleTextInfoGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyTextInfo()), desc);
        m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyGetTextInfo(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetTextInfo(), builtinIntlLocaleTextInfoGetter, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceWeekInfo(), builtinIntlLocaleWeekInfoGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyWeekInfo()), desc);
        m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyGetWeekInfo(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetWeekInfo(), builtinIntlLocaleWeekInfoGetter, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
    }

    {
        Value getter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetSpaceTimeZones(), builtinIntlLocaleTimeZonesGetter, 0, NativeFunctionInfo::Strict));
        JSGetterSetter gs(getter, Value());
        ObjectPropertyDescriptor desc(gs, ObjectPropertyDescriptor::ConfigurablePresent);
        m_intlLocalePrototype->directDefineOwnProperty(state, ObjectPropertyName(state, strings->lazyTimeZones()), desc);
        m_intlLocalePrototype->directDefineOwnProperty(state, strings->lazyGetTimeZones(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetTimeZones(), builtinIntlLocaleTimeZonesGetter, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
    }

#if defined(ENABLE_INTL_RELATIVETIMEFORMAT)
    m_intlRelativeTimeFormat = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalRelativeTimeFormat(), builtinIntlRelativeTimeFormatConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlRelativeTimeFormat->setGlobalIntrinsicObject(state);

    m_intlRelativeTimeFormatPrototype = m_intlRelativeTimeFormat->getFunctionPrototype(state).asObject();
    m_intlRelativeTimeFormatPrototype->setGlobalIntrinsicObject(state, true);

    m_intlRelativeTimeFormatPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                               ObjectPropertyDescriptor(Value(strings->lazyIntlDotRelativeTimeFormat().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlRelativeTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyFormat(),
                                                               ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormat(), builtinIntlRelativeTimeFormatFormat, 2, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlRelativeTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatToParts(),
                                                               ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatToParts(), builtinIntlRelativeTimeFormatFormatToParts, 2, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlRelativeTimeFormatPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                               ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlRelativeTimeFormatResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlRelativeTimeFormat->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                                      ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlRelativeTimeFormatSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
#endif

#if defined(ENABLE_INTL_DISPLAYNAMES)
    m_intlDisplayNames = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalDisplayNames(), builtinIntlDisplayNamesConstructor, 2), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlDisplayNames->setGlobalIntrinsicObject(state);

    m_intlDisplayNamesPrototype = m_intlDisplayNames->getFunctionPrototype(state).asObject();
    m_intlDisplayNamesPrototype->setGlobalIntrinsicObject(state, true);

    m_intlDisplayNamesPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                         ObjectPropertyDescriptor(Value(strings->lazyIntlDotDisplayNames().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlDisplayNamesPrototype->directDefineOwnProperty(state, strings->of,
                                                         ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->of, builtinIntlDisplayNamesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDisplayNamesPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                         ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlDisplayNamesResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));
#endif

#if defined(ENABLE_INTL_LISTFORMAT)
    m_intlListFormat = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalListFormat(), builtinIntlListFormatConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlListFormat->setGlobalIntrinsicObject(state);

    m_intlListFormat->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                              ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlListFormatSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlListFormatPrototype = m_intlListFormat->getFunctionPrototype(state).asObject();
    m_intlListFormatPrototype->setGlobalIntrinsicObject(state, true);

    m_intlListFormatPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlListFormatResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlListFormatPrototype->directDefineOwnProperty(state, strings->lazyFormat(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormat(), builtinIntlListFormatFormat, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlListFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatToParts(),
                                                       ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatToParts(), builtinIntlListFormatFormatToParts, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlListFormatPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                       ObjectPropertyDescriptor(Value(strings->lazyIntlDotListFormat().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));
#endif

#if defined(ENABLE_INTL_DURATIONFORMAT)
    m_intlDurationFormat = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalDurationFormat(), builtinIntlDurationFormatConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlDurationFormat->setGlobalIntrinsicObject(state);

    m_intlDurationFormat->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                                  ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlDurationFormatSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDurationFormatPrototype = m_intlDurationFormat->getFunctionPrototype(state).asObject();
    m_intlDurationFormatPrototype->setGlobalIntrinsicObject(state, true);

    m_intlDurationFormatPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                           ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlDurationFormatResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDurationFormatPrototype->directDefineOwnProperty(state, strings->lazyFormat(),
                                                           ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormat(), builtinIntlDurationFormatFormat, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDurationFormatPrototype->directDefineOwnProperty(state, strings->lazyFormatToParts(),
                                                           ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyFormatToParts(), builtinIntlDurationFormatFormatToParts, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlDurationFormatPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                           ObjectPropertyDescriptor(Value(strings->lazyIntlDotDurationFormat().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
#if defined(ENABLE_INTL_SEGMENTER)
    m_intlSegmenter = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyCapitalSegmenter(), builtinIntlSegmenterConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_intlSegmenter->setGlobalIntrinsicObject(state);

    m_intlSegmenter->directDefineOwnProperty(state, strings->lazySupportedLocalesOf(),
                                             ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedLocalesOf(), builtinIntlSegmenterSupportedLocalesOf, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlSegmenterPrototype = m_intlSegmenter->getFunctionPrototype(state).asObject();
    m_intlSegmenterPrototype->setGlobalIntrinsicObject(state, true);

    m_intlSegmenterPrototype->directDefineOwnProperty(state, strings->lazyResolvedOptions(),
                                                      ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyResolvedOptions(), builtinIntlSegmenterResolvedOptions, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlSegmenterPrototype->directDefineOwnProperty(state, strings->lazySegment(),
                                                      ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySegment(), builtinIntlSegmenterSegment, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlSegmenterPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                      ObjectPropertyDescriptor(Value(strings->lazyIntlDotSegmenter().string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlSegmentsPrototype = new PrototypeObject(state, m_objectPrototype);
    m_intlSegmentsPrototype->setGlobalIntrinsicObject(state, true);

    m_intlSegmentsPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().iterator),
                                                     ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->symbolIterator, builtinIntlSegmentsIterator, 0, NativeFunctionInfo::Strict)),
                                                                              (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intlSegmentsPrototype->directDefineOwnProperty(state, strings->lazyContaining(),
                                                     ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyContaining(), builtinIntlSegmentsContaining, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::WritablePresent)));

    m_intlSegmentsIteratorPrototype = new PrototypeObject(state, m_iteratorPrototype);
    m_intlSegmentsIteratorPrototype->setGlobalIntrinsicObject(state, true);

    m_intlSegmentsIteratorPrototype->defineBuiltinFunction(state, state.context()->staticStrings().next, builtinIntlSegmentsIteratorNext, 0);
#endif

    m_intl->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                    ObjectPropertyDescriptor(Value(strings->Intl.string()), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalCollator()),
                                    ObjectPropertyDescriptor(m_intlCollator, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalDateTimeFormat()),
                                    ObjectPropertyDescriptor(m_intlDateTimeFormat, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#if defined(ENABLE_INTL_NUMBERFORMAT)
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalNumberFormat()),
                                    ObjectPropertyDescriptor(m_intlNumberFormat, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
#if defined(ENABLE_INTL_PLURALRULES)
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalPluralRules()),
                                    ObjectPropertyDescriptor(m_intlPluralRules, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalLocale()),
                                    ObjectPropertyDescriptor(m_intlLocale, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#if defined(ENABLE_INTL_RELATIVETIMEFORMAT)
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalRelativeTimeFormat()),
                                    ObjectPropertyDescriptor(m_intlRelativeTimeFormat, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
#if defined(ENABLE_INTL_DISPLAYNAMES)
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalDisplayNames()),
                                    ObjectPropertyDescriptor(m_intlDisplayNames, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
#if defined(ENABLE_INTL_LISTFORMAT)
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalListFormat()),
                                    ObjectPropertyDescriptor(m_intlListFormat, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
#if defined(ENABLE_INTL_DURATIONFORMAT)
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalDurationFormat()),
                                    ObjectPropertyDescriptor(m_intlDurationFormat, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
#if defined(ENABLE_INTL_SEGMENTER)
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyCapitalSegmenter()),
                                    ObjectPropertyDescriptor(m_intlSegmenter, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
#endif
    FunctionObject* getCanonicalLocales = new NativeFunctionObject(state, NativeFunctionInfo(strings->lazyGetCanonicalLocales(), builtinIntlGetCanonicalLocales, 1, NativeFunctionInfo::Strict));
    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazyGetCanonicalLocales()),
                                    ObjectPropertyDescriptor(getCanonicalLocales, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_intl->directDefineOwnProperty(state, ObjectPropertyName(strings->lazySupportedValuesOf()),
                                    ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->lazySupportedValuesOf(), builtinIntlSupportedValuesOf, 1, NativeFunctionInfo::Strict)),
                                                             (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
}

#else

void GlobalObject::initializeIntl(ExecutionState& state)
{
    // dummy initialize function
}

#endif // ENABLE_ICU
} // namespace Escargot
