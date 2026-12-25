/*
 * Copyright (c) 2024-present Samsung Electronics Co., Ltd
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
#include "runtime/VMInstance.h"
#include "runtime/NativeFunctionObject.h"
#include "runtime/ArrayObject.h"
#include "runtime/PromiseObject.h"

namespace Escargot {

// https://tc39.es/ecma262/#sec-iterator.from
static Value builtinIteratorFrom(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let iteratorRecord be ? GetIteratorFlattenable(O, iterate-string-primitives).
    auto iteratorRecord = IteratorObject::getIteratorFlattenable(state, argv[0], IteratorObject::PrimitiveHandling::IterateStringPrimitives);
    // Let hasInstance be ? OrdinaryHasInstance(%Iterator%, iteratorRecord.[[Iterator]]).
    auto hasInstance = state.context()->globalObject()->iterator()->hasInstance(state, iteratorRecord->iterator(state));
    // If hasInstance is true, then
    if (hasInstance) {
        // Return iteratorRecord.[[Iterator]].
        return iteratorRecord->iterator(state);
    }
    // Let wrapper be OrdinaryObjectCreate(%WrapForValidIteratorPrototype%, « [[Iterated]] »).
    // Set wrapper.[[Iterated]] to iteratorRecord.
    auto wrapper = new WrapForValidIteratorObject(state, state.context()->globalObject()->wrapForValidIteratorPrototype(), iteratorRecord);
    // Return wrapper.
    return wrapper;
}

struct IteratorConcatIterables : public gc {
    EncodedValue openMethod;
    EncodedValue iterable;
};

struct IteratorConcatData : public gc {
    IteratorConcatData(size_t size, IteratorConcatIterables* iterables)
        : counter(0)
        , iterablesSize(size)
        , iterables(iterables)
        , innerAlive(false)
    {
    }

    StorePositiveNumberAsOddNumber counter;
    StorePositiveNumberAsOddNumber iterablesSize;
    IteratorConcatIterables* iterables;
    bool innerAlive;
    Optional<IteratorRecord*> iteratorRecord;
};

static std::pair<Value, bool> iteratorConcatClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    auto iterData = reinterpret_cast<IteratorConcatData*>(data);
    // For each Record iterable of iterables, do
    while (iterData->counter < iterData->iterablesSize && !obj->isDone()) {
        // check re-enter case with iteratorRecord
        if (!iterData->iteratorRecord) {
            auto iterable = iterData->iterables[iterData->counter];
            // Let iter be ? Call(iterable.[[OpenMethod]], iterable.[[Iterable]]).
            auto iter = Object::call(state, iterable.openMethod, iterable.iterable, 0, nullptr);
            // If iter is not an Object, throw a TypeError exception.
            if (!iter.isObject()) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid iterable value");
            }
            // Let iteratorRecord be ? GetIteratorDirect(iter).
            iterData->iteratorRecord = IteratorObject::getIteratorDirect(state, iter.asObject());
            obj->underlyingIterators().pushBack(iterData->iteratorRecord.value());
            // Let innerAlive be true.
            iterData->innerAlive = true;
        }
        // Repeat, while innerAlive is true,
        while (iterData->innerAlive) {
            // Let innerValue be ? IteratorStepValue(iteratorRecord).
            try {
                auto innerValue = IteratorObject::iteratorStepValue(state, iterData->iteratorRecord.value());
                // If innerValue is done, then
                if (!innerValue) {
                    // Set innerAlive to false.
                    iterData->innerAlive = false;
                    iterData->iteratorRecord = nullptr;
                    iterData->counter = StorePositiveNumberAsOddNumber(iterData->counter + 1);
                } else {
                    // Else,
                    // Let completion be Completion(Yield(innerValue)).
                    return std::make_pair(innerValue.value(), false);
                }
            } catch (const Value& error) {
                // If completion is an abrupt completion, then
                // Return ? IteratorClose(iteratorRecord, completion).
                Value value = IteratorObject::iteratorClose(state, iterData->iteratorRecord.value(), error, true);
                iterData->iteratorRecord = nullptr;
                return std::make_pair(value, false);
            }
        }
    }
    obj->markIteratorIsDone();
    return std::make_pair(Value(), true);
}

// https://tc39.es/ecma262/#sec-iterator.concat
static Value builtinIteratorConcat(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let iterables be a new empty List.
    IteratorConcatIterables* iterables = reinterpret_cast<IteratorConcatIterables*>(GC_MALLOC(sizeof(IteratorConcatIterables) * argc));
    // For each element item of items, do
    for (size_t i = 0; i < argc; i++) {
        // If item is not an Object, throw a TypeError exception.
        Value item = argv[i];
        if (!item.isObject()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "item is not an Object");
        }
        // Let method be ? GetMethod(item, %Symbol.iterator%).
        auto method = Object::getMethod(state, item, state.context()->vmInstance()->globalSymbols().iterator);
        // If method is undefined, throw a TypeError exception.
        if (method.isUndefined()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid iterator method");
        }
        // Append the Record { [[OpenMethod]]: method, [[Iterable]]: item } to iterables.
        iterables[i].iterable = item;
        iterables[i].openMethod = method;
    }
    // Let gen be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterators]] »).
    // Set gen.[[UnderlyingIterators]] to a new empty List.
    IteratorHelperObject* gen = new IteratorHelperObject(state, iteratorConcatClosure, NullOption, new IteratorConcatData(argc, iterables));
    // Return gen.
    return gen;
}


struct IteratorZipData {
    static GC_ms_entry* mark(GC_word* addr, GC_ms_entry* stack, GC_ms_entry* limit, GC_word)
    {
#if defined(GC_DEBUG)
        auto* data = static_cast<IteratorZipData*>(GC_USR_PTR_FROM_BASE(addr));
#else
        auto* data = reinterpret_cast<IteratorZipData*>(addr);
#endif
        // iters stores a compressed buffer pointer; the other fields use native
        // pointers. Decode the buffer before passing it to the GC marker.
        GC_mark_pair pointers[] = {
            { reinterpret_cast<GC_word*>(&data->openIters), reinterpret_cast<GC_word*>(data->openIters) },
            { reinterpret_cast<GC_word*>(&data->iters), reinterpret_cast<GC_word*>(data->iters.data()) },
            { reinterpret_cast<GC_word*>(&data->mode), reinterpret_cast<GC_word*>(data->mode ? data->mode.value() : nullptr) },
            { reinterpret_cast<GC_word*>(&data->padding), reinterpret_cast<GC_word*>(data->padding.data()) },
            { reinterpret_cast<GC_word*>(&data->results), reinterpret_cast<GC_word*>(data->results.data()) },
            { reinterpret_cast<GC_word*>(&data->keys), reinterpret_cast<GC_word*>(data->keys.data()) },
        };
        return GC_mark_and_push_ptrs(stack, limit, pointers, sizeof(pointers) / sizeof(pointers[0]));
    }

    void* operator new(size_t size)
    {
        static MAY_THREAD_LOCAL bool typeInited = false;
        static MAY_THREAD_LOCAL unsigned kind;
        if (!typeInited) {
            kind = GC_new_kind(GC_new_free_list(), GC_MAKE_PROC(GC_new_proc(mark), 0), FALSE, TRUE);
            typeInited = true;
        }
        return GC_GENERIC_MALLOC(size, kind);
    }

    IteratorRecords* openIters;
    IteratorRecords iters;
    size_t iterCount;
    Optional<String*> mode;
    ValueVector padding;
    Value (*finishResults)(ExecutionState& state, const ValueVector& results, IteratorZipData* data);
    size_t i;
    ValueVector results;
    ValueVector keys;
};

// https://tc39.es/ecma262/#sec-iteratorcloseall
template <typename T>
static void iteratorCloseAll(ExecutionState& state, const T& iters, bool propagateCloseError = false)
{
    Optional<Value> closeError;
    for (size_t i = 0; i < iters.size(); i++) {
        auto iter = iters[iters.size() - i - 1];
        if (!iter || iter->m_done) {
            continue;
        }
        iter->m_done = true;
        try {
            IteratorObject::iteratorClose(state, iter, Value(), false);
        } catch (const Value& e) {
            if (propagateCloseError && !closeError) {
                closeError = e;
            }
        }
    }
    if (closeError) {
        throw closeError.value();
    }
}

static std::pair<Value, bool> iteratorZipClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    // Let closure be a new Abstract Closure with no parameters that captures iters, iterCount, openIters, mode, padding, and finishResults and performs the following steps when called:
    IteratorZipData* zipData = reinterpret_cast<IteratorZipData*>(data);
    // If iterCount = 0, return ReturnCompletion(undefined).
    if (obj->isDone() || zipData->iterCount == 0) {
        return std::make_pair(Value(), true);
    }

    // Repeat,
    while (true) {
        Optional<Value> result;
        // Let results be a new empty List.
        zipData->results.clear();
        // Assert: openIters is not empty.
        ASSERT(zipData->openIters->size());
        // For each integer i such that 0 ≤ i < iterCount, in ascending order, do
        for (zipData->i = 0; zipData->i < zipData->iterCount; zipData->i++) {
            // Let iter be iters[i].
            auto iter = zipData->iters[zipData->i];
            // If iter is null, then
            if (iter == nullptr) {
                // Assert: mode is "longest".
                ASSERT(zipData->mode->equals("longest"));
                // Let result be padding[i].
                result = zipData->padding[zipData->i];
            } else {
                // Else,
                // Let result be Completion(IteratorStepValue(iter)).
                try {
                    result = IteratorObject::iteratorStepValue(state, iter);
                } catch (const Value& e) {
                    // If result is an abrupt completion, then
                    // Remove iter from openIters.
                    for (size_t j = 0; j < zipData->openIters->size(); j++) {
                        if (zipData->openIters->at(j) == iter) {
                            zipData->openIters->erase(j);
                            break;
                        }
                    }
                    // Return ? IteratorCloseAll(openIters, result).
                    iteratorCloseAll(state, *zipData->openIters);
                    throw;
                }
                // Set result to ! result.
                // If result is done, then
                if (!result) {
                    // Remove iter from openIters.
                    for (size_t j = 0; j < zipData->openIters->size(); j++) {
                        if (zipData->openIters->at(j) == iter) {
                            zipData->openIters->erase(j);
                            break;
                        }
                    }
                    // If mode is "shortest", then
                    if (!zipData->mode || (zipData->mode && zipData->mode->equals("shortest"))) {
                        // Return ? IteratorCloseAll(openIters, ReturnCompletion(undefined)).
                        iteratorCloseAll(state, *zipData->openIters, true);
                        return std::make_pair(Value(), true);
                    } else if (zipData->mode && zipData->mode->equals("strict")) {
                        // Else if mode is "strict", then
                        // If i ≠ 0, then
                        if (zipData->i) {
                            // Return ? IteratorCloseAll(openIters, ThrowCompletion(a newly created TypeError object)).
                            iteratorCloseAll(state, *zipData->openIters);
                            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterators must have the same length in strict mode");
                        }
                        // For each integer k such that 1 ≤ k < iterCount, in ascending order, do
                        for (size_t k = 1; k < zipData->iterCount; k++) {
                            // Assert: iters[k] is not null.
                            ASSERT(zipData->iters[k]);
                            // Let open be Completion(IteratorStep(iters[k])).
                            Optional<Object*> open;
                            try {
                                open = IteratorObject::iteratorStep(state, zipData->iters[k]);
                            } catch (const Value& e) {
                                // If open is an abrupt completion, then
                                // Remove iters[k] from openIters.
                                for (size_t j = 0; j < zipData->openIters->size(); j++) {
                                    if (zipData->openIters->at(j) == zipData->iters[k]) {
                                        zipData->openIters->erase(j);
                                        break;
                                    }
                                }
                                // Return ? IteratorCloseAll(openIters, open).
                                iteratorCloseAll(state, *zipData->openIters);
                                throw;
                            }
                            // Set open to ! open.
                            // If open is done, then
                            if (!open) {
                                // Remove iters[k] from openIters.
                                for (size_t j = 0; j < zipData->openIters->size(); j++) {
                                    if (zipData->openIters->at(j) == zipData->iters[k]) {
                                        zipData->openIters->erase(j);
                                        break;
                                    }
                                }
                            } else {
                                // Return ? IteratorCloseAll(openIters, ThrowCompletion(a newly created TypeError object)).
                                iteratorCloseAll(state, *zipData->openIters);
                                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterators must have the same length in strict mode");
                            }
                        }
                        // Return ReturnCompletion(undefined).
                        return std::make_pair(Value(), true);
                    } else {
                        // Else,
                        // Assert: mode is "longest".
                        ASSERT(zipData->mode->equals("longest"));
                        // If openIters is empty, return ReturnCompletion(undefined).
                        if (zipData->openIters->size() == 0) {
                            return std::make_pair(Value(), true);
                        }
                        // Set iters[i] to null.
                        zipData->iters[zipData->i] = nullptr;
                        // Set result to padding[i].
                        result = zipData->padding[zipData->i];
                    }
                }
            }
            // Append result to results.
            zipData->results.pushBack(result.value());
        }
        // Set results to finishResults(results).
        auto finishedResults = zipData->finishResults(state, zipData->results, zipData);
        // Let completion be Completion(Yield(results)).
        // IfAbruptCloseIterators(completion, openIters).
        return std::make_pair(finishedResults, false);
    }
}

// https://tc39.es/ecma262/#sec-iteratorzip
static Value iteratorZip(ExecutionState& state, const TightVector<IteratorRecord*, GCUtil::gc_malloc_allocator<IteratorRecord*>>& iters, Optional<String*> mode, ValueVector padding, Value (*finishResults)(ExecutionState& state, const ValueVector& results, IteratorZipData* data), ValueVector keys)
{
    // IteratorZip ( iters, mode, padding, finishResults )
    // Let iterCount be the number of elements in iters.
    auto iterCount = iters.size();
    // Let openIters be a copy of iters.
    auto data = new IteratorZipData{
        nullptr, {}, iterCount, mode, std::move(padding), finishResults, 0, {}, std::move(keys)
    };
    data->iters.resizeWithUninitializedValues(iterCount);
    if (iterCount) {
        memcpy(data->iters.data(), iters.data(), sizeof(IteratorRecord*) * iterCount);
    }
    IteratorHelperObject* gen = new IteratorHelperObject(state, iteratorZipClosure, NullOption, data);
    gen->underlyingIterators().resizeWithUninitializedValues(iterCount);
    if (iterCount) {
        memcpy(gen->underlyingIterators().data(), data->iters.data(), sizeof(IteratorRecord*) * iterCount);
    }
    data->openIters = &gen->underlyingIterators();
    // Return gen.
    return gen;
}

// https://tc39.es/ecma262/#sec-iterator.zip
static Value builtinIteratorZip(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Iterator.zip ( iterables [ , options ] )
    // This function performs the following steps when called:
    const Value& iterables = argv[0];
    // If iterables is not an Object, throw a TypeError exception.
    if (!iterables.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator.zip: iterables must be an object");
    }
    // Set options to ? GetOptionsObject(options).
    Optional<Object*> options;
    if (argc > 1) {
        if (argv[1].isObject()) {
            options = argv[1].asObject();
        } else if (!argv[1].isUndefined()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator.zip: options must be an object or undefined");
        }
    }
    // Let mode be ? Get(options, "mode").
    // If mode is undefined, set mode to "shortest".
    // If mode is not one of "shortest", "longest", or "strict", throw a TypeError exception.
    Optional<String*> mode;
    if (options) {
        const auto msg = "Iterator.zip: mode must be 'shortest', 'longest', or 'strict'";
        auto m = options->get(state, ObjectPropertyName(state.context()->staticStrings().mode)).value(state, options.value());
        if (m.isString()) {
            auto s = m.asString();
            if (!s->equals("shortest") && !s->equals("longest") && !s->equals("strict")) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, msg);
            }
            mode = s;
        } else if (!m.isUndefined()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, msg);
        }
    }

    // Let paddingOption be undefined.
    Value paddingOption;
    // If mode is "longest", then
    if (mode && mode->equals("longest")) {
        // Set paddingOption to ? Get(options, "padding").
        if (options) {
            paddingOption = options->get(state, ObjectPropertyName(state.context()->staticStrings().padding)).value(state, options.value());
        }
        // If paddingOption is not undefined and paddingOption is not an Object, throw a TypeError exception.
        if (!paddingOption.isUndefined() && !paddingOption.isObject()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator.zip: padding must be an object or undefined");
        }
    }
    // Let iters be a new empty List.
    TightVector<IteratorRecord*, GCUtil::gc_malloc_allocator<IteratorRecord*>> iters;
    // Let padding be a new empty List.
    ValueVector padding;
    // Let inputIter be ? GetIterator(iterables, sync).
    auto inputIter = IteratorObject::getIterator(state, iterables);
    // Let next be not-started.
    Optional<Value> next = Value(Value::EmptyValue);
    // Repeat, while next is not done,
    while (next) {
        // Set next to Completion(IteratorStepValue(inputIter)).
        try {
            next = IteratorObject::iteratorStepValue(state, inputIter);
        } catch (const Value&) {
            iteratorCloseAll(state, iters);
            throw;
        }
        // IfAbruptCloseIterators(next, iters).
        // If next is not done, then
        if (next) {
            // Let iter be Completion(GetIteratorFlattenable(next, reject-primitives)).
            // Let needClosing be the list-concatenation of « inputIter » and iters.
            IteratorRecord* iter;
            try {
                iter = IteratorObject::getIteratorFlattenable(state, next.value(), IteratorObject::PrimitiveHandling::RejectPrimitives);
            } catch (const Value& e) {
                // IfAbruptCloseIterators(iter, needClosing).
                iteratorCloseAll(state, iters);
                try {
                    IteratorObject::iteratorClose(state, inputIter, Value(), false);
                } catch (const Value& e) {
                }
                throw;
            }
            // Append iter to iters.
            iters.pushBack(iter);
        }
    }
    // Let iterCount be the number of elements in iters.
    auto iterCount = iters.size();
    // If mode is "longest", then
    if (mode && mode->equals("longest")) {
        // If paddingOption is undefined, then
        if (paddingOption.isUndefined()) {
            // Repeat iterCount times:
            for (size_t i = 0; i < iterCount; i++) {
                // Append undefined to padding.
                padding.pushBack(Value());
            }
        } else {
            // Else,
            // Let paddingIter be Completion(GetIterator(paddingOption, sync)).
            IteratorRecord* paddingIter;
            try {
                paddingIter = IteratorObject::getIterator(state, paddingOption);
            } catch (const Value& e) {
                // IfAbruptCloseIterators(paddingIter, iters).
                iteratorCloseAll(state, iters);
                throw;
            }
            // Let usingIterator be true.
            bool usingIterator = true;
            // Repeat iterCount times:
            for (size_t i = 0; i < iterCount; i++) {
                // If usingIterator is true, then
                if (usingIterator) {
                    // Set next to Completion(IteratorStepValue(paddingIter)).
                    Optional<Value> next;
                    try {
                        next = IteratorObject::iteratorStepValue(state, paddingIter);
                    } catch (const Value& e) {
                        // IfAbruptCloseIterators(next, iters).
                        iteratorCloseAll(state, iters);
                        throw;
                    }
                    // If next is done, then
                    if (!next) {
                        // Set usingIterator to false.
                        usingIterator = false;
                        padding.pushBack(Value());
                    } else {
                        // Else,
                        // Append next to padding.
                        padding.pushBack(next.value());
                    }
                } else {
                    // If usingIterator is false, append undefined to padding.
                    padding.pushBack(Value());
                }
            }
            // If usingIterator is true, then
            if (usingIterator) {
                // Let completion be Completion(IteratorClose(paddingIter, NormalCompletion(unused))).
                try {
                    IteratorObject::iteratorClose(state, paddingIter, Value(), false);
                } catch (const Value& e) {
                    // IfAbruptCloseIterators(completion, iters).
                    iteratorCloseAll(state, iters);
                    throw;
                }
            }
        }
    }
    // Let finishResults be a new Abstract Closure with parameters (results) that captures nothing and performs the following steps when called:
    //   Return CreateArrayFromList(results).
    // Return IteratorZip(iters, mode, padding, finishResults).
    return iteratorZip(state, iters, mode, std::move(padding), [](ExecutionState& state, const ValueVector& results, IteratorZipData* data) -> Value { return Object::createArrayFromList(state, results); }, {});
}

// https://tc39.es/ecma262/#sec-iterator.zipkeyed
static Value builtinIteratorZipKeyed(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    const Value& iterables = argv[0];
    // If iterables is not an Object, throw a TypeError exception.
    if (!iterables.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator.zipKeyed: iterables must be an object");
    }
    // Set options to ? GetOptionsObject(options).
    Optional<Object*> options;
    if (argc > 1) {
        if (argv[1].isObject()) {
            options = argv[1].asObject();
        } else if (!argv[1].isUndefined()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator.zipKeyed: options must be an object or undefined");
        }
    }
    // Let mode be ? Get(options, "mode").
    // If mode is undefined, set mode to "shortest".
    // If mode is not one of "shortest", "longest", or "strict", throw a TypeError exception.
    Optional<String*> mode;
    if (options) {
        const auto msg = "Iterator.zipKeyed: mode must be 'shortest', 'longest', or 'strict'";
        auto m = options->get(state, ObjectPropertyName(state.context()->staticStrings().mode)).value(state, options.value());
        if (m.isString()) {
            auto s = m.asString();
            if (!s->equals("shortest") && !s->equals("longest") && !s->equals("strict")) {
                ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, msg);
            }
            mode = s;
        } else if (!m.isUndefined()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, msg);
        }
    }
    // Let paddingOption be undefined.
    Value paddingOption;
    // If mode is "longest", then
    if (mode && mode->equals("longest")) {
        // Set paddingOption to ? Get(options, "padding").
        if (options) {
            paddingOption = options->get(state, ObjectPropertyName(state.context()->staticStrings().padding)).value(state, options.value());
        }
        // If paddingOption is not undefined and paddingOption is not an Object, throw a TypeError exception.
        if (!paddingOption.isUndefined() && !paddingOption.isObject()) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator.zipKeyed: padding must be an object or undefined");
        }
    }

    // Let iters be a new empty List.
    TightVector<IteratorRecord*, GCUtil::gc_malloc_allocator<IteratorRecord*>> iters;
    // Let padding be a new empty List.
    ValueVector padding;
    // Let allKeys be ? iterables.[[OwnPropertyKeys]]().
    auto allKeys = iterables.asObject()->ownPropertyKeys(state);
    // Let keys be a new empty List.
    ValueVector keys;
    // For each element key of allKeys, do
    for (size_t i = 0; i < allKeys.size(); i++) {
        // Let propertyDesc be Completion(iterables.[[GetOwnProperty]](key)).
        ObjectGetResult propertyDesc;
        try {
            propertyDesc = iterables.asObject()->getOwnProperty(state, ObjectPropertyName(state, allKeys[i]));
        } catch (const Value& e) {
            // IfAbruptCloseIterators(propertyDesc, iters).
            iteratorCloseAll(state, iters);
            throw;
        }
        // If propertyDesc is not undefined and propertyDesc.[[Enumerable]] is true, then
        if (propertyDesc.hasValue() && propertyDesc.isEnumerable()) {
            // Let value be Completion(Get(iterables, key)).
            Value value;
            try {
                value = iterables.asObject()->get(state, ObjectPropertyName(state, allKeys[i])).value(state, iterables);
            } catch (const Value& e) {
                // IfAbruptCloseIterators(value, iters).
                iteratorCloseAll(state, iters);
                throw;
            }
            // If value is not undefined, then
            if (!value.isUndefined()) {
                // Append key to keys.
                keys.pushBack(allKeys[i]);
                // Let iter be Completion(GetIteratorFlattenable(value, reject-primitives)).
                IteratorRecord* iter;
                try {
                    iter = IteratorObject::getIteratorFlattenable(state, value, IteratorObject::PrimitiveHandling::RejectPrimitives);
                } catch (const Value& e) {
                    // IfAbruptCloseIterators(iter, iters).
                    iteratorCloseAll(state, iters);
                    throw;
                }
                // Append iter to iters.
                iters.pushBack(iter);
            }
        }
    }

    // Let iterCount be the number of elements in iters.
    size_t iterCount = iters.size();
    // If mode is "longest", then
    if (mode && mode->equals("longest")) {
        // If paddingOption is undefined, then
        if (paddingOption.isUndefined()) {
            // Repeat iterCount times:
            for (size_t i = 0; i < iterCount; i++) {
                // Append undefined to padding.
                padding.pushBack(Value());
            }
        } else {
            // Else,
            // For each element key of keys, do
            for (auto key : keys) {
                // Let value be Completion(Get(paddingOption, key)).
                Value value;
                try {
                    value = paddingOption.asObject()->get(state, ObjectPropertyName(state, key)).value(state, paddingOption);
                } catch (const Value& e) {
                    // IfAbruptCloseIterators(value, iters).
                    iteratorCloseAll(state, iters);
                    throw;
                }
                // Append value to padding.
                padding.pushBack(value);
            }
        }
    }


    // Let finishResults be a new Abstract Closure with parameters (results) that captures keys and iterCount and performs the following steps when called:
    //   Let obj be OrdinaryObjectCreate(null).
    //   For each integer i such that 0 ≤ i < iterCount, in ascending order, do
    //     Perform ! CreateDataPropertyOrThrow(obj, keys[i], results[i]).
    //   Return obj.
    // Return IteratorZip(iters, mode, padding, finishResults).
    return iteratorZip(state, iters, mode, std::move(padding), [](ExecutionState& state, const ValueVector& results, IteratorZipData* data) -> Value {
        Object* obj = new Object(state, Object::PrototypeIsNull);
        for (size_t i = 0; i < data->iterCount; i ++) {
            obj->defineOwnProperty(state, ObjectPropertyName(state, data->keys[i]), ObjectPropertyDescriptor(
                results[i], ObjectPropertyDescriptor::AllPresent));
        }
        return obj; }, std::move(keys));
}

// https://tc39.es/proposal-iterator-helpers/#sec-iterator-constructor
static Value builtinIteratorConstructor(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // If NewTarget is undefined or the active function object, throw a TypeError exception.
    if (!newTarget) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, ErrorObject::Messages::GlobalObject_ConstructorRequiresNew);
    }
    if (newTarget->isFunctionObject() && newTarget->asFunctionObject()->codeBlock()->context()->globalObject()->iterator() == newTarget.value()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Abstract class Iterator is not constructable");
    }

    // Return ? OrdinaryCreateFromConstructor(NewTarget, "%Iterator.prototype%").
    Object* proto = Object::getPrototypeFromConstructor(state, newTarget.value(), [](ExecutionState& state, Context* constructorRealm) -> Object* {
        return constructorRealm->globalObject()->iteratorPrototype();
    });
    return new Object(state, proto);
}

// https://tc39.es/proposal-iterator-helpers/#sec-iteratorprototype-constructor
static Value builtinIteratorPrototypeConstructorGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    return state.context()->globalObject()->iterator();
}

// https://tc39.es/proposal-iterator-helpers/#sec-iteratorprototype-@@tostringtag
static Value builtinIteratorPrototypeToStringTagGetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    return state.context()->staticStrings().Iterator.string();
}

// https://tc39.es/proposal-iterator-helpers/#sec-setterthatignoresprototypeproperties
static Value iteratorPrototypeSetterThatIgnoresPrototypeProperties(ExecutionState& state, Value thisValue, Value value, const ObjectPropertyName& propertyName)
{
    if (!thisValue.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Iterator prototype setter called on non-object");
    }

    Object* object = thisValue.asObject();
    if (object == state.context()->globalObject()->iteratorPrototype()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Cannot assign to Iterator.prototype property");
    }

    // Deliberately inspect only the receiver's own descriptor. Looking through
    // its prototype would invoke this accessor again instead of shadowing it.
    if (!object->getOwnProperty(state, propertyName).hasValue()) {
        if (!object->defineOwnProperty(state, propertyName, ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent))) {
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Cannot define Iterator prototype property");
        }
    } else if (!object->set(state, propertyName, value, object)) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Cannot assign to Iterator prototype property");
    }
    return Value();
}

// https://tc39.es/proposal-iterator-helpers/#sec-set-iteratorprototype-constructor
static Value builtinIteratorPrototypeConstructorSetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    return iteratorPrototypeSetterThatIgnoresPrototypeProperties(state, thisValue, argv[0], ObjectPropertyName(state.context()->staticStrings().constructor));
}

// https://tc39.es/proposal-iterator-helpers/#sec-set-iteratorprototype-@@tostringtag
static Value builtinIteratorPrototypeToStringTagSetter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    return iteratorPrototypeSetterThatIgnoresPrototypeProperties(state, thisValue, argv[0], ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag));
}

// https://tc39.es/ecma262/#sec-iterator.prototype.join
static Value builtinIteratorPrototypeJoin(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    const Value& separator = argv[0];
    // Let obj be the this value.
    const Value& obj = thisValue;
    // If obj is not an Object, throw a TypeError exception.
    if (!obj.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid this value");
    }
    // Let iterated be the Iterator Record { [[Iterator]]: obj, [[NextMethod]]: undefined, [[Done]]: false }.
    IteratorRecord* iterated = new IteratorRecord(obj.asObject(), Value(), false);
    // If separator is undefined, then
    String* separatorString = state.context()->staticStrings().asciiTable[','].string();
    if (separator.isUndefined()) {
        // Let separatorString be ",".
    } else {
        // Else,
        // Let separatorString be Completion(ToString(separator)).
        try {
            separatorString = separator.toString(state);
        } catch (const Value& e) {
            // IfAbruptCloseIterator(separatorString, iterated).
            IteratorObject::iteratorClose(state, iterated, e, true);
        }
    }
    // Set iterated to ? GetIteratorDirect(obj).
    iterated = IteratorObject::getIteratorDirect(state, obj.asObject());
    // Let result be the empty String.
    StringBuilder result;
    // Let first be true.
    bool first = true;
    // Repeat,
    while (true) {
        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, iterated);
        // If value is done, return result.
        if (!value) {
            return result.finalize(&state);
        }
        // If first is true, then
        if (first) {
            // Set first to false.
            first = false;
        } else {
            // Else,
            // Set result to the string-concatenation of result and separatorString.
            result.appendString(separatorString, &state);
        }
        // If value is neither undefined nor null, then
        if (!value.value().isUndefinedOrNull()) {
            // Let valueString be Completion(ToString(value)).
            String* valueString;
            try {
                valueString = value.value().toString(state);
            } catch (const Value& e) {
                // IfAbruptCloseIterator(valueString, iterated).
                IteratorObject::iteratorClose(state, iterated, e, true);
            }
            // Set result to the string-concatenation of result and valueString.
            result.appendString(valueString, &state);
        }
    }
}

// https://tc39.es/ecma262/#sec-iterator.prototype.includes
static Value builtinIteratorPrototypeIncludes(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    const Value& searchElement = argv[0];
    Value skippedElements = argc > 1 ? argv[1] : Value();

    // Let obj be the this value.
    const Value& obj = thisValue;
    // If obj is not an Object, throw a TypeError exception.
    if (!obj.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid this value");
    }
    // Let iterated be the Iterator Record { [[Iterator]]: obj, [[NextMethod]]: undefined, [[Done]]: false }.
    IteratorRecord* iterated = new IteratorRecord(obj.asObject(), Value(), false);
    double toSkip;
    // If skippedElements is undefined, then
    if (skippedElements.isUndefined()) {
        // Let toSkip be +0𝔽.
        toSkip = 0;
    } else {
        // Else,
        // If skippedElements is not one of +∞𝔽, -∞𝔽, or an integral Number, then
        double f;
        if (!skippedElements.isNumber() || (!std::isinf(skippedElements.asNumber()) && std::trunc(skippedElements.asNumber()) != skippedElements.asNumber())) {
            // Let error be ThrowCompletion(a newly created TypeError object).
            // Return ? IteratorClose(iterated, error).
            return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::TypeError, String::emptyString(), false, String::emptyString(), "skippedElements is not intergral nor infinity", true), true);
        }

        // Let toSkip be skippedElements.
        toSkip = skippedElements.asNumber();
    }
    // If toSkip < -0𝔽, then
    if (toSkip < -0.0) {
        // Let error be ThrowCompletion(a newly created RangeError object).
        // Return ? IteratorClose(iterated, error).
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::RangeError, String::emptyString(), false, String::emptyString(), "invalid toSkip value", true), true);
    }

    // If toSkip is finite and toSkip > 𝔽(2**53 - 1), then
    if (!std::isinf(toSkip) && toSkip > ((2LL << 52LL) - 1LL)) {
        // Let error be ThrowCompletion(a newly created RangeError object).
        // Return ? IteratorClose(iterated, error).
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::RangeError, String::emptyString(), false, String::emptyString(), "invalid toSkip value", true), true);
    }

    // 8. Let skipped be +0𝔽.
    double skipped = 0;
    // Set iterated to ? GetIteratorDirect(obj).
    iterated = IteratorObject::getIteratorDirect(state, obj.asObject());
    // Repeat,
    while (true) {
        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, iterated);
        // If value is done, return false.
        if (!value) {
            return Value(false);
        }
        // If skipped < toSkip, then
        if (skipped < toSkip) {
            // Set skipped to skipped + 1𝔽.
            skipped++;
        } else if (value.value().equalsToByTheSameValueZeroAlgorithm(state, searchElement)) {
            // Else if SameValueZero(value, searchElement) is true, then
            // Return ? IteratorClose(iterated, NormalCompletion(true)).
            return IteratorObject::iteratorClose(state, iterated, Value(true), false);
        }
    }
}

struct IteratorChunksData {
    IteratorRecord* iterated;
    uint32_t chunkSize;
    bool exhausted;
};

static std::pair<Value, bool> iteratorChunksClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    IteratorChunksData* chunksData = reinterpret_cast<IteratorChunksData*>(data);
    if (chunksData->exhausted) {
        return std::make_pair(Value(), true);
    }
    // Let buffer be a new empty List.
    ValueVector buffer;
    // Repeat,
    while (true) {
        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, chunksData->iterated);
        // If value is done, then
        if (!value) {
            chunksData->exhausted = true;
            chunksData->iterated->m_done = true;
            // If buffer is not empty, then
            if (buffer.size()) {
                // Perform Completion(Yield(CreateArrayFromList(buffer))).
                return std::make_pair(Object::createArrayFromList(state, buffer), false);
            }
            // Return ReturnCompletion(undefined).
            return std::make_pair(Value(), true);
        }
        // Append value to buffer.
        buffer.pushBack(value.value());
        // If the number of elements in buffer is ℝ(chunkSize), then
        if (buffer.size() == chunksData->chunkSize) {
            // Let completion be Completion(Yield(CreateArrayFromList(buffer))).
            // IfAbruptCloseIterator(completion, iterated).
            // Set buffer to a new empty List.
            return std::make_pair(Object::createArrayFromList(state, buffer), false);
        }
    }
}

// https://tc39.es/ecma262/#sec-iterator.prototype.chunks
static Value builtinIteratorPrototypeChunks(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    const Value& chunkSize = argv[0];
    // Let O be the this value.
    const Value& O = thisValue;
    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid this value");
    }
    // Let iterated be the Iterator Record { [[Iterator]]: O, [[NextMethod]]: undefined, [[Done]]: false }.
    IteratorRecord* iterated = new IteratorRecord(O.asObject(), Value(), false);
    // If chunkSize is not an integral Number, then
    if (!chunkSize.isNumber() || std::isinf(chunkSize.asNumber()) || std::trunc(chunkSize.asNumber()) != chunkSize.asNumber()) {
        // Let error be ThrowCompletion(a newly created TypeError object).
        // Return ? IteratorClose(iterated, error).
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::TypeError, String::emptyString(), false, String::emptyString(), "chunkSize is not integral Number", true), true);
    }
    // If chunkSize is not in the inclusive interval from 1𝔽 to 𝔽(2**32 - 1), then
    if (chunkSize.asNumber() < 1 || chunkSize.asNumber() > 4294967295.0) {
        // Let error be ThrowCompletion(a newly created RangeError object).
        // Return ? IteratorClose(iterated, error).
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::RangeError, String::emptyString(), false, String::emptyString(), "chunkSize should be 1 <= chunkSize <= 2**32 - 1", true), true);
    }
    // Set iterated to ? GetIteratorDirect(O).
    iterated = IteratorObject::getIteratorDirect(state, O.asObject());
    // Let closure be a new Abstract Closure with no parameters that captures iterated and chunkSize and performs the following steps when called:
    // Let result be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterators]] »).
    // Set result.[[UnderlyingIterators]] to « iterated ».
    IteratorHelperObject* result = new IteratorHelperObject(state, iteratorChunksClosure, iterated, new (GC_MALLOC(sizeof(IteratorChunksData))) IteratorChunksData{ iterated, static_cast<uint32_t>(chunkSize.asNumber()), false });
    // Return result.
    return result;
}

struct IteratorWindowsData {
    IteratorRecord* iterated;
    uint32_t windowSize;
    bool allowPartial;
    bool exhausted;
    // Let buffer be a new empty List.
    ValueVector buffer;
};

static std::pair<Value, bool> iteratorWindowsClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    IteratorWindowsData* windowsData = reinterpret_cast<IteratorWindowsData*>(data);
    if (windowsData->exhausted) {
        return std::make_pair(Value(), true);
    }

    // Repeat,
    while (true) {
        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, windowsData->iterated);
        // If value is done, then
        if (!value) {
            windowsData->exhausted = true;
            windowsData->iterated->m_done = true;
            // If undersized is "allow-partial", buffer is not empty, and the number of elements in buffer < ℝ(windowSize), then
            if (windowsData->allowPartial && windowsData->buffer.size() && windowsData->buffer.size() < windowsData->windowSize) {
                // Perform Completion(Yield(CreateArrayFromList(buffer))).
                return std::make_pair(Object::createArrayFromList(state, windowsData->buffer), false);
            }
            // Return ReturnCompletion(undefined).
            return std::make_pair(Value(), true);
        }
        // If the number of elements in buffer is ℝ(windowSize), then
        if (windowsData->buffer.size() == windowsData->windowSize) {
            // Remove the first element from buffer.
            windowsData->buffer.erase(0);
        }
        // Append value to buffer.
        windowsData->buffer.pushBack(value.value());
        // If the number of elements in buffer is ℝ(windowSize), then
        if (windowsData->buffer.size() == windowsData->windowSize) {
            // Let completion be Completion(Yield(CreateArrayFromList(buffer))).
            // IfAbruptCloseIterator(completion, iterated).
            return std::make_pair(Object::createArrayFromList(state, windowsData->buffer), false);
        }
    }
}

// https://tc39.es/ecma262/#sec-iterator.prototype.windows
static Value builtinIteratorPrototypeWindows(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let obj be the this value.
    // If obj is not an Object, throw a TypeError exception.
    if (!thisValue.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "Invalid this value");
    }
    // Let iterated be the Iterator Record { [[Iterator]]: obj, [[NextMethod]]: undefined, [[Done]]: false }.
    IteratorRecord* iterated = new IteratorRecord(thisValue.asObject(), Value(), false);
    const Value& windowSize = argv[0];
    // If windowSize is not an integral Number, then
    if (!windowSize.isNumber() || std::isinf(windowSize.asNumber()) || std::trunc(windowSize.asNumber()) != windowSize.asNumber()) {
        // Let error be ThrowCompletion(a newly created TypeError object).
        // Return ? IteratorClose(iterated, error).
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::TypeError, String::emptyString(), false, String::emptyString(), "windowSize is not an integral Number", true), true);
    }
    // If windowSize is not in the inclusive interval from 1𝔽 to 𝔽(2**32 - 1), then
    if (windowSize.asNumber() < 1 || windowSize.asNumber() > 4294967295.0) {
        // Let error be ThrowCompletion(a newly created RangeError object).
        // Return ? IteratorClose(iterated, error).
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::RangeError, String::emptyString(), false, String::emptyString(), "windowSize is out of range", true), true);
    }
    // If undersized is undefined, set undersized to "only-full".
    bool allowPartial = false;
    if (argc > 1 && !argv[1].isUndefined()) {
        // If undersized is neither "only-full" nor "allow-partial", then
        if (!argv[1].isString() || (!argv[1].asString()->equals("only-full") && !argv[1].asString()->equals("allow-partial"))) {
            // Let error be ThrowCompletion(a newly created TypeError object).
            // Return ? IteratorClose(iterated, error).
            return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::TypeError, String::emptyString(), false, String::emptyString(), "invalid undersized option", true), true);
        }
        allowPartial = argv[1].asString()->equals("allow-partial");
    }
    // Set iterated to ? GetIteratorDirect(obj).
    iterated = IteratorObject::getIteratorDirect(state, thisValue.asObject());
    // Let closure be a new Abstract Closure with no parameters that captures iterated, windowSize, and undersized and performs the following steps when called:
    auto data = new (GC_MALLOC(sizeof(IteratorWindowsData))) IteratorWindowsData{ iterated, static_cast<uint32_t>(windowSize.asNumber()), allowPartial, false, {} };
    // Let result be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterators]] »).
    // Set result.[[UnderlyingIterators]] to « iterated ».
    // Return result.
    return new IteratorHelperObject(state, iteratorWindowsClosure, iterated, data);
}

#define RESOLVE_THIS_BINDING_TO_WRAP_FOR_VALID_ITERATOR(NAME, OBJ, BUILT_IN_METHOD)                                                                                                                                                                    \
    if (!thisValue.isObject() || !thisValue.asObject()->isWrapForValidIteratorObject()) {                                                                                                                                                              \
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().OBJ.string(), true, state.context()->staticStrings().BUILT_IN_METHOD.string(), ErrorObject::Messages::GlobalObject_CalledOnIncompatibleReceiver); \
    }                                                                                                                                                                                                                                                  \
    WrapForValidIteratorObject* NAME = thisValue.asObject()->asWrapForValidIteratorObject();

// https://tc39.es/proposal-iterator-helpers/#sec-wrapforvaliditeratorprototype.next
static Value builtinWrapForValidIteratorPrototypeNext(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let O be this value.
    // Perform ? RequireInternalSlot(O, [[Iterated]]).
    RESOLVE_THIS_BINDING_TO_WRAP_FOR_VALID_ITERATOR(O, Iterator, next);

    // Let iteratorRecord be O.[[Iterated]].
    IteratorRecord* iteratorRecord = O->iterated();
    // Return ? Call(iteratorRecord.[[NextMethod]], iteratorRecord.[[Iterator]]).
    return Object::call(state, iteratorRecord->nextMethod(), iteratorRecord->iterator(state), 0, nullptr);
}

// https://tc39.es/proposal-iterator-helpers/#sec-wrapforvaliditeratorprototype.return
static Value builtinWrapForValidIteratorPrototypeReturn(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let O be this value.
    // Perform ? RequireInternalSlot(O, [[Iterated]]).
    RESOLVE_THIS_BINDING_TO_WRAP_FOR_VALID_ITERATOR(O, Iterator, stringReturn);

    // Let iterator be O.[[Iterated]].[[Iterator]].
    // Assert: iterator is an Object.
    auto iterator = O->iterated()->iterator(state);

    // Let returnMethod be ? GetMethod(iterator, "return").
    auto returnMethod = Object::getMethod(state, iterator, state.context()->staticStrings().stringReturn);

    // If returnMethod is undefined, then
    if (returnMethod.isUndefined()) {
        // Return CreateIterResultObject(undefined, true).
        return IteratorObject::createIterResultObject(state, Value(), true);
    }
    // Return ? Call(returnMethod, iterator).
    return Object::call(state, returnMethod, iterator, 0, nullptr);
}

#define RESOLVE_THIS_BINDING_TO_ITERATOR_HELPER(NAME, OBJ, BUILT_IN_METHOD)                                                                                                                                                                            \
    if (!thisValue.isObject() || !thisValue.asObject()->isIteratorHelperObject()) {                                                                                                                                                                    \
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, state.context()->staticStrings().OBJ.string(), true, state.context()->staticStrings().BUILT_IN_METHOD.string(), ErrorObject::Messages::GlobalObject_CalledOnIncompatibleReceiver); \
    }                                                                                                                                                                                                                                                  \
    IteratorHelperObject* NAME = thisValue.asObject()->asIteratorObject()->asIteratorHelperObject();

// https://tc39.es/proposal-iterator-helpers/#sec-%iteratorhelperprototype%.next
static Value builtinIteratorHelperPrototypeNext(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Return ? GeneratorResume(this value, undefined, "Iterator Helper").
    RESOLVE_THIS_BINDING_TO_ITERATOR_HELPER(obj, Iterator, next);
    return obj->next(state);
}

// https://tc39.es/proposal-iterator-helpers/#sec-wrapforvaliditeratorprototype.return
static Value builtinIteratorHelperPrototypeReturn(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let O be this value.
    // Perform ? RequireInternalSlot(O, [[UnderlyingIterator]]).
    RESOLVE_THIS_BINDING_TO_ITERATOR_HELPER(O, Iterator, stringReturn);
    // Assert: O has a [[GeneratorState]] slot.
    if (O->isRunning()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "You cannot call Iterator helper function recursively");
    }

    // A started helper executes its closure while closing; an unstarted one
    // enters the completed state before closing its underlying iterators.
    IteratorHelperObject::IteratorHelperObjectRunningStateChanger changeRunningState(*O, O->hasStarted() && !O->isDone());

    // If O.[[GeneratorState]] is suspended-start, then
    if (!O->isDone()) {
        // Set O.[[GeneratorState]] to completed.
        O->markIteratorIsDone();
        // NOTE: Once a generator enters the completed state it never leaves it and its associated execution context is never resumed. Any execution state associated with O can be discarded at this point.
        // Close active iterators in reverse order, preserving the first error.
        iteratorCloseAll(state, O->underlyingIterators(), true);
        // Return CreateIterResultObject(undefined, true).
        return IteratorObject::createIterResultObject(state, Value(), true);
    }
    // Let C be Completion { [[Type]]: return, [[Value]]: undefined, [[Target]]: empty }.
    // Return ? GeneratorResumeAbrupt(O, C, "Iterator Helper").
    return IteratorObject::createIterResultObject(state, Value(), true);
}

struct IteratorData : public gc {
    StorePositiveNumberAsOddNumber counter;
    Value callback;

    IteratorData(Value callback)
        : counter(0)
        , callback(callback)
    {
    }
};
struct FlatMapIteratorData : public IteratorData {
    IteratorRecord* innerIterator;
    bool innerAlive;

    FlatMapIteratorData(Value mapper)
        : IteratorData(mapper)
        , innerIterator(nullptr)
        , innerAlive(false)
    {
    }
};

static std::pair<Value, bool> iteratorMapClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    // Let closure be a new Abstract Closure with no parameters that captures iterated and mapper and performs the following steps when called:
    // Let counter be 0.
    // Repeat,
    //   Let value be ? IteratorStepValue(iterated).
    //   If value is done, return undefined.
    //   Let mapped be Completion(Call(mapper, undefined, « value, 𝔽(counter) »)).
    //   IfAbruptCloseIterator(mapped, iterated).
    //   Let completion be Completion(Yield(mapped)).
    //   IfAbruptCloseIterator(completion, iterated).
    //   Set counter to counter + 1.
    IteratorData* closureData = reinterpret_cast<IteratorData*>(data);
    IteratorRecord* iterated = obj->underlyingIterators()[0];
    Value mapper = closureData->callback;

    auto value = IteratorObject::iteratorStepValue(state, iterated);
    if (!value) {
        iterated->m_done = true;
        obj->markIteratorIsDone();
        return std::make_pair(Value(), true);
    }

    Value argv[2] = { value.value(), Value(closureData->counter) };
    Value mapped;
    try {
        mapped = Object::call(state, mapper, Value(), 2, argv);
    } catch (const Value& e) {
        IteratorObject::iteratorClose(state, iterated, e, true);
    }
    closureData->counter = StorePositiveNumberAsOddNumber(closureData->counter + 1);
    return std::make_pair(mapped, false);
}

static void validateIteratorCallback(ExecutionState& state, Object* iterator, const Value& callback, const char* message)
{
    if (!callback.isCallable()) {
        IteratorRecord* iterated = new IteratorRecord(iterator, Value(), false);
        IteratorObject::iteratorClose(state, iterated,
                                      ErrorObject::createBuiltinError(state, ErrorCode::TypeError, String::emptyString(), false, String::emptyString(), message, true), true);
    }
}

// https://tc39.es/proposal-iterator-helpers/#sec-iteratorprototype.map
static Value builtinIteratorMap(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;
    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }
    // If IsCallable(mapper) is false, throw a TypeError exception.
    const Value& mapper = argv[0];
    validateIteratorCallback(state, O.asObject(), mapper, "mapper is not callable");

    // Let iterated be ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());
    // Let result be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterator]] »).
    // Set result.[[UnderlyingIterator]] to iterated.
    IteratorHelperObject* result = new IteratorHelperObject(state, iteratorMapClosure, iterated, new IteratorData(mapper));
    // Return result.
    return result;
}

static Value builtinIteratorDispose(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let O be the this value.
    const Value& O = thisValue;
    // Let return be ? GetMethod(O, "return").
    Value returnValue = Object::getMethod(state, O, state.context()->staticStrings().stringReturn);
    // If return is not undefined, then
    if (!returnValue.isUndefined()) {
        // Perform ? Call(return, O, « »).
        Object::call(state, returnValue, O, 0, nullptr);
    }
    // Return NormalCompletion(empty).
    return Value();
}

static Value builtinIteratorAsyncDispose(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    // Let O be the this value.
    const Value& O = thisValue;
    // Let promiseCapability be ! NewPromiseCapability(%Promise%).
    auto promiseCapability = PromiseObject::newPromiseCapability(state, state.context()->globalObject()->promise());
    // Let return be Completion(GetMethod(O, "return")).
    Value returnValue;
    try {
        returnValue = Object::getMethod(state, O, state.context()->staticStrings().stringReturn);
    } catch (const Value& error) {
        // IfAbruptRejectPromise(return, promiseCapability).
        Value arg = error;
        Object::call(state, promiseCapability.m_rejectFunction, Value(), 1, &arg);
        return promiseCapability.m_promise;
    }
    // If return is undefined, then
    if (returnValue.isUndefined()) {
        // Perform ! Call(promiseCapability.[[Resolve]], undefined, « undefined »).
        Object::call(state, promiseCapability.m_resolveFunction, Value(), 1, &returnValue);
    } else {
        // Else,
        // Let result be Completion(Call(return, O, « undefined »)).
        Value result;
        try {
            result = Object::call(state, returnValue, O, 0, nullptr);
        } catch (const Value& error) {
            // IfAbruptRejectPromise(result, promiseCapability).
            Value arg = error;
            Object::call(state, promiseCapability.m_rejectFunction, Value(), 1, &arg);
            return promiseCapability.m_promise;
        }
        // Let resultWrapper be Completion(PromiseResolve(%Promise%, result)).
        Value resultWrapper;
        try {
            resultWrapper = PromiseObject::promiseResolve(state, state.context()->globalObject()->promise(), result);
        } catch (const Value& error) {
            // IfAbruptRejectPromise(resultWrapper, promiseCapability).
            Value arg = error;
            Object::call(state, promiseCapability.m_rejectFunction, Value(), 1, &arg);
            return promiseCapability.m_promise;
        }
        // Let unwrap be a new Abstract Closure that performs the following steps when called:
        // i. Return undefined.
        // Let onFulfilled be CreateBuiltinFunction(unwrap, 1, "", « »).
        Value onFulfilled = new NativeFunctionObject(state, NativeFunctionInfo(AtomicString(), [](ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget) -> Value { return Value(); }, 1, NativeFunctionInfo::Strict));
        // Perform PerformPromiseThen(resultWrapper, onFulfilled, undefined, promiseCapability).
        resultWrapper.asObject()->asPromiseObject()->then(state, onFulfilled, Value(), promiseCapability);
    }
    // Return promiseCapability.[[Promise]].
    return promiseCapability.m_promise;
}

static std::pair<Value, bool> iteratorFilterClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    // Let closure be a new Abstract Closure with no parameters that captures iterated and predicate and performs the following steps when called:
    // Let counter be 0.
    // Repeat,
    //   Let value be ? IteratorStepValue(iterated).
    //   If value is done, return undefined.
    //   Let selected be Completion(Call(predicate, undefined, « value, 𝔽(counter) »)).
    //   IfAbruptCloseIterator(selected, iterated).
    //   If ToBoolean(selected) is true, then
    //      Let completion be Completion(Yield(value)).
    //      IfAbruptCloseIterator(completion, iterated).
    //   Set counter to counter + 1.
    IteratorData* closureData = reinterpret_cast<IteratorData*>(data);
    IteratorRecord* iterated = obj->underlyingIterators()[0];
    Value predicate = closureData->callback;

    while (true) {
        auto value = IteratorObject::iteratorStepValue(state, iterated);
        if (!value) {
            iterated->m_done = true;
            obj->markIteratorIsDone();
            return std::make_pair(Value(), true);
        }

        Value argv[2] = { value.value(), Value(closureData->counter) };
        Value selected;
        try {
            selected = Object::call(state, predicate, Value(), 2, argv);
        } catch (const Value& e) {
            IteratorObject::iteratorClose(state, iterated, e, true);
        }

        closureData->counter = StorePositiveNumberAsOddNumber(closureData->counter + 1);
        if (selected.toBoolean()) {
            return std::make_pair(value.value(), false);
        }
    }
}

// https://tc39.es/proposal-iterator-helpers/#sec-iteratorprototype.filter
static Value builtinIteratorFilter(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;
    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }
    // If IsCallable(predicate) is false, throw a TypeError exception.
    const Value& predicate = argv[0];
    validateIteratorCallback(state, O.asObject(), predicate, "predicate is not callable");

    // Let iterated be ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());
    // Let result be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterator]] »).
    // Set result.[[UnderlyingIterator]] to iterated.
    IteratorHelperObject* result = new IteratorHelperObject(state, iteratorFilterClosure, iterated, new IteratorData(predicate));
    // Return result.
    return result;
}

// https://tc39.es/ecma262/#sec-iterator.prototype.every
static Value builtinIteratorEvery(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;
    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }

    // Let iterated be the Iterator Record { [[Iterator]]: O, [[NextMethod]]: undefined, [[Done]]: false }.
    IteratorRecord* iterated = new IteratorRecord(O.asObject(), Value(), false);
    // If IsCallable(predicate) is false, then
    //   Let error be ThrowCompletion(a newly created TypeError object).
    //   Return ? IteratorClose(iterated, error).
    const Value& predicate = argv[0];
    if (!predicate.isCallable()) {
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::TypeError, String::emptyString(), false, String::emptyString(), "predicate is not callable", true), true);
    }

    // Set iterated to ? GetIteratorDirect(O).
    iterated = IteratorObject::getIteratorDirect(state, O.asObject());
    // Let counter be 0.
    size_t counter = 0;

    // Repeat,
    //   Let value be ? IteratorStepValue(iterated).
    //   If value is done, return true.
    //   Let result be Completion(Call(predicate, undefined, « value, 𝔽(counter) »)).
    //   IfAbruptCloseIterator(result, iterated).
    //   If ToBoolean(result) is false, return ? IteratorClose(iterated, NormalCompletion(false)).
    //   Set counter to counter + 1.
    while (true) {
        auto value = IteratorObject::iteratorStepValue(state, iterated);
        if (!value) {
            iterated->m_done = true;
            return Value(true);
        }

        Value args[2] = { value.value(), Value(counter) };
        Value result;
        try {
            result = Object::call(state, predicate, Value(), 2, args);
        } catch (const Value& e) {
            IteratorObject::iteratorClose(state, iterated, e, true);
        }

        if (!result.toBoolean()) {
            return IteratorObject::iteratorClose(state, iterated, Value(false), false);
        }

        counter++;
    }
}

// https://tc39.es/proposal-iterator-helpers/#sec-iteratorprototype.reduce
static Value builtinIteratorReduce(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;
    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }

    // If IsCallable(reducer) is false, throw a TypeError exception.
    const Value& reducer = argv[0];
    validateIteratorCallback(state, O.asObject(), reducer, "reducer is not callable");

    // Let iterated be ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());

    // If initialValue is not present, then
    // Let accumulator be ? IteratorStepValue(iterated).
    // If accumulator is done, throw a TypeError exception.
    // Let counter be 1.
    // Else,
    // Let accumulator be initialValue.
    // Let counter be 0.
    size_t counter;
    Value accumulator;

    if (argc < 2) {
        Optional<Value> guessValue = IteratorObject::iteratorStepValue(state, iterated);
        if (!guessValue) {
            iterated->m_done = true;
            ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "accumulator is done");
        }
        accumulator = guessValue.value();
        counter = 1;
    } else {
        const Value& initialValue = argv[1];
        accumulator = initialValue;
        counter = 0;
    }
    // Repeat,
    // Let value be ? IteratorStepValue(iterated).
    // If value is done, return accumulator.
    // Let result be Completion(Call(reducer, undefined, « accumulator, value, 𝔽(counter) »)).
    // IfAbruptCloseIterator(result, iterated).
    // Set accumulator to result.[[Value]].
    // Set counter to counter + 1.
    while (true) {
        auto value = IteratorObject::iteratorStepValue(state, iterated);
        if (!value) {
            iterated->m_done = true;
            return accumulator;
        }

        Value args[3] = { accumulator, value.value(), Value(counter) };
        Value result;
        try {
            result = Object::call(state, reducer, Value(), 3, args);
        } catch (const Value& e) {
            IteratorObject::iteratorClose(state, iterated, e, true);
            return Value();
        }

        accumulator = result;
        counter++;
    }
}

// https://tc39.es/proposal-iterator-helpers/#sec-iteratorprototype.find
static Value builtinIteratorFind(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;

    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }

    // If IsCallable(predicate) is false, throw a TypeError exception.
    const Value& predicate = argv[0];
    validateIteratorCallback(state, O.asObject(), predicate, "predicate is not callable");

    // Set iterated to ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());

    // Let counter be 0.
    size_t counter = 0;

    while (true) {
        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, iterated);

        // If value is done, return undefined.
        if (!value) {
            return Value();
        }

        // Let result be Completion(Call(predicate, undefined, « value, 𝔽(counter) »)).
        Value argv[2] = { value.value(), Value(counter) };
        Value result;

        try {
            result = Object::call(state, predicate, Value(), 2, argv);
        } catch (const Value& e) {
            // IfAbruptCloseIterator(result, iterated).
            IteratorObject::iteratorClose(state, iterated, e, true);
        }

        // If ToBoolean(result) is true, return ? IteratorClose(iterated, NormalCompletion(value)).
        if (result.toBoolean()) {
            IteratorObject::iteratorClose(state, iterated, Value(), false);
            return value.value();
        }

        // Set counter to counter + 1.
        counter++;
    }
}

static Value builtinIteratorSome(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;

    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }

    // If IsCallable(predicate) is false, throw a TypeError exception.
    const Value& predicate = argv[0];
    validateIteratorCallback(state, O.asObject(), predicate, "predicate is not callable");

    // Set iterated to ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());

    // Let counter be 0.
    size_t counter = 0;

    while (true) {
        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, iterated);

        // If value is done, return false.
        if (!value) {
            return Value(false);
        }

        // Let result be Completion(Call(predicate, undefined, « value, 𝔽(counter) »)).
        Value argv[2] = { value.value(), Value(counter) };
        Value result;

        try {
            result = Object::call(state, predicate, Value(), 2, argv);
        } catch (const Value& e) {
            // IfAbruptCloseIterator(result, iterated).
            IteratorObject::iteratorClose(state, iterated, e, true);
        }

        // If ToBoolean(result) is true, return ? IteratorClose(iterated, NormalCompletion(true)).
        if (result.toBoolean()) {
            IteratorObject::iteratorClose(state, iterated, Value(true), false);
            return Value(true);
        }

        // Set counter to counter + 1.
        counter++;
    }
}

static std::pair<Value, bool> iteratorTakeClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    // Let closure be a new Abstract Closure with no parameters that captures iterated and integerLimit and performs the following steps when called:
    // Let remaining be integerLimit.
    // Repeat,
    //     If remaining = 0, then
    //        Return ? IteratorClose(iterated, ReturnCompletion(undefined)).
    //     If remaining ≠ +∞, then
    //         Set remaining to remaining - 1.
    //     Let value be ? IteratorStepValue(iterated).
    //     If value is done, return ReturnCompletion(undefined).
    //     Let completion be Completion(Yield(value)).
    //     IfAbruptCloseIterator(completion, iterated).
    IteratorData* closureData = reinterpret_cast<IteratorData*>(data);
    IteratorRecord* iterated = obj->underlyingIterators()[0];
    double remaining = closureData->callback.asNumber();

    if (remaining == 0) {
        obj->markIteratorIsDone();
        if (!iterated->m_done) {
            iterated->m_done = true;
            IteratorObject::iteratorClose(state, iterated, Value(), false);
        }
        return std::make_pair(Value(), true);
    }
    if (remaining != std::numeric_limits<double>::infinity()) {
        closureData->callback = Value(Value::DoubleToIntConvertibleTestNeeds, remaining - 1);
    }

    auto value = IteratorObject::iteratorStepValue(state, iterated);
    if (!value) {
        iterated->m_done = true;
        obj->markIteratorIsDone();
        return std::make_pair(Value(), true);
    }

    return std::make_pair(value.value(), false);
}

// https://tc39.es/ecma262/#sec-iterator.prototype.take
static Value builtinIteratorTake(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;
    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }
    // Let iterated be the Iterator Record { [[Iterator]]: O, [[NextMethod]]: undefined, [[Done]]: false }.
    IteratorRecord* iterated = new IteratorRecord(O.asObject(), Value(), false);
    // Let numLimit be Completion(ToNumber(limit)).
    // IfAbruptCloseIterator(numLimit, iterated).
    double numLimit;
    try {
        numLimit = argv[0].toNumber(state);
    } catch (const Value& e) {
        IteratorObject::iteratorClose(state, iterated, e, true);
        return Value();
    }

    // If numLimit is NaN, then
    //    a. Let error be ThrowCompletion(a newly created RangeError object).
    //    b. Return ? IteratorClose(iterated, error).
    if (std::isnan(numLimit)) {
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::RangeError, String::emptyString(), false, String::emptyString(), "numLimit is NaN", true), true);
    }
    // If numLimit is finite and greater than 2**53 - 1, close the
    // underlying iterator before reporting the RangeError.
    if (std::isfinite(numLimit) && numLimit > 9007199254740991.0) {
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::RangeError, String::emptyString(), false, String::emptyString(), "numLimit is too large", true), true);
    }
    // Let integerLimit be ! ToIntegerOrInfinity(numLimit).
    // If integerLimit < 0, then
    //    a. Let error be ThrowCompletion(a newly created RangeError object).
    //    b. Return ? IteratorClose(iterated, error).
    double integerLimit = Value(Value::DoubleToIntConvertibleTestNeeds, numLimit).toInteger(state);
    if (integerLimit < 0) {
        return IteratorObject::iteratorClose(state, iterated, ErrorObject::createBuiltinError(state, ErrorCode::RangeError, String::emptyString(), false, String::emptyString(), "integerLimit is negative value", true), true);
    }
    // Set iterated to ? GetIteratorDirect(O).
    iterated = IteratorObject::getIteratorDirect(state, O.asObject());
    // Let result be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterator]] »).
    // Set result.[[UnderlyingIterator]] to iterated.
    IteratorHelperObject* result = new IteratorHelperObject(state, iteratorTakeClosure, iterated, new IteratorData(Value(Value::DoubleToIntConvertibleTestNeeds, integerLimit)));
    // Return result.
    return result;
}

static Value builtinIteratorForEach(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;

    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }

    // If IsCallable(procedure) is false, throw a TypeError exception.
    const Value& procedure = argv[0];
    validateIteratorCallback(state, O.asObject(), procedure, "procedure is not callable");

    // Set iterated to ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());

    // Let counter be 0.
    size_t counter = 0;

    while (true) {
        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, iterated);

        // If value is done, return undefined.
        if (!value) {
            return Value();
        }

        // Let result be Completion(Call(procedure, undefined, « value, 𝔽(counter) »)).
        Value argv[2] = { value.value(), Value(counter) };
        Value result;

        try {
            result = Object::call(state, procedure, Value(), 2, argv);
        } catch (const Value& e) {
            // IfAbruptCloseIterator(result, iterated).
            IteratorObject::iteratorClose(state, iterated, e, true);
        }

        // Set counter to counter + 1.
        counter++;
    }
}


static std::pair<Value, bool> iteratorDropClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    // Let closure be a new Abstract Closure with no parameters that captures iterated and integerLimit and performs the following steps when called:
    //   Let remaining be integerLimit.
    //   Repeat, while remaining > 0
    //     If remaining ≠ +∞, then Set remaining to remaining - 1.
    //     Let next be ? IteratorStep(iterated).
    //     If next is done, return ReturnCompletion(undefined).
    //   Repeat,
    //     Let value be ? IteratorStepValue(iterated).
    //     If value is done, return ReturnCompletion(undefined)
    //     Let completion be Completion(Yield(value)).
    //     IfAbruptCloseIterator(completion, iterated).
    IteratorRecord* iterated = obj->underlyingIterators()[0];
    IteratorData* closureData = reinterpret_cast<IteratorData*>(data);
    double remaining = closureData->callback.asNumber();

    while (remaining > 0) {
        if (!std::isinf(remaining)) {
            remaining -= 1;
        }

        auto next = IteratorObject::iteratorStep(state, iterated);
        if (!next) {
            iterated->m_done = true;
            obj->markIteratorIsDone();
            return std::make_pair(Value(), true);
        }
    }

    closureData->callback = Value(Value::DoubleToIntConvertibleTestNeeds, remaining);

    // Note: The ECMAScript spec (ECMA-262 27.1.4.2) describes this step as a "Repeat" loop,
    // but in this implementation, the closure is invoked once per next() call.
    // Therefore, we only need to fetch and return a single value per invocation.
    // The iterator's state (such as 'remaining') is preserved in IteratorHelperObject/IteratorData,
    // so the effect of repeated next() calls matches the spec's intent without an explicit loop here.
    auto value = IteratorObject::iteratorStepValue(state, iterated);
    if (!value) {
        iterated->m_done = true;
        obj->markIteratorIsDone();
        return std::make_pair(Value(), true);
    }

    return std::make_pair(value.value(), false);
}

static Value builtinIteratorDrop(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;

    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }

    // Let iterated be the Iterator Record { [[Iterator]]: O, [[NextMethod]]: undefined, [[Done]]: false }.
    IteratorRecord* iterated = new IteratorRecord(O.asObject(), Value(), false);

    // Let numLimit be Completion(ToNumber(limit)).
    const Value& limit = argv[0];
    double numLimit;

    try {
        numLimit = limit.toNumber(state);
    } catch (const Value& e) {
        // IfAbruptCloseIterator(numLimit, iterated).
        IteratorObject::iteratorClose(state, iterated, e, true);
    }

    // If numLimit is NaN, throw a RangeError exception.
    if (std::isnan(numLimit)) {
        // Let error be ThrowCompletion(a newly created RangeError object)
        // Return ? IteratorClose(iterated, error)
        Value error = ErrorObject::createBuiltinError(state, ErrorCode::RangeError, "limit must be a number");
        IteratorObject::iteratorClose(state, iterated, error, true);
    }

    // If numLimit is finite and greater than 2**53 - 1, close the
    // underlying iterator before reporting the RangeError.
    if (std::isfinite(numLimit) && numLimit > 9007199254740991.0) {
        Value error = ErrorObject::createBuiltinError(state, ErrorCode::RangeError, "limit must not exceed Number.MAX_SAFE_INTEGER");
        IteratorObject::iteratorClose(state, iterated, error, true);
    }

    // Let integerLimit be ! ToIntegerOrInfinity(numLimit).
    double integerLimit = Value(Value::DoubleToIntConvertibleTestNeeds, numLimit).toInteger(state);

    // If integerLimit < 0, then
    if (integerLimit < 0) {
        // Let error be ThrowCompletion(a newly created RangeError object).
        // Return ? IteratorClose(iterated, error)
        Value error = ErrorObject::createBuiltinError(state, ErrorCode::RangeError, "limit must be a non-negative number");
        IteratorObject::iteratorClose(state, iterated, error, true);
    }

    // Set iterated to ? GetIteratorDirect(O)
    iterated = IteratorObject::getIteratorDirect(state, O.asObject());

    // Let result be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterator]] »).
    // Set result.[[UnderlyingIterator]] to iterated.
    IteratorHelperObject* result = new IteratorHelperObject(state, iteratorDropClosure, iterated, new IteratorData(Value(Value::DoubleToIntConvertibleTestNeeds, integerLimit)));
    // Return result.
    return result;
}

// https://tc39.es/ecma262/#sec-iterator.prototype.toarray
static Value builtinIteratorToArray(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;
    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }
    // Let iterated be ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());
    // Let items be a new empty List.
    ValueVector items;
    // Repeat,
    //   Let value be ? IteratorStepValue(iterated).
    //   If value is done, return CreateArrayFromList(items).
    //   Append value to items.
    while (true) {
        auto value = IteratorObject::iteratorStepValue(state, iterated);
        if (!value) {
            iterated->m_done = true;
            return Value(Object::createArrayFromList(state, items));
        }
        items.pushBack(value.value());
    }
}

static std::pair<Value, bool> iteratorFlatMapClosure(ExecutionState& state, IteratorHelperObject* obj, void* data)
{
    //    Let closure be a new Abstract Closure with no parameters that captures iterated and mapper and performs the following steps when called:
    //    a. Let counter be 0.
    //    b. Repeat,
    //       i. Let value be ? IteratorStepValue(iterated).
    //       ii. If value is done, return ReturnCompletion(undefined).
    //       iii. Let mapped be Completion(Call(mapper, undefined, « value, 𝔽(counter) »)).
    //       iv. IfAbruptCloseIterator(mapped, iterated).
    //       v. Let innerIterator be Completion(GetIteratorFlattenable(mapped, reject-primitives)).
    //       vi. IfAbruptCloseIterator(innerIterator, iterated).
    //       vii. Let innerAlive be true.
    //       viii. Repeat, while innerAlive is true,
    //             1. Let innerValue be Completion(IteratorStepValue(innerIterator)).
    //             2. IfAbruptCloseIterator(innerValue, iterated).
    //             3. If innerValue is done, then
    //                a. Set innerAlive to false.
    //             4. Else,
    //                a. Let completion be Completion(Yield(innerValue)).
    //                b. If completion is an abrupt completion, then
    //                   i. Let backupCompletion be Completion(IteratorClose(innerIterator, completion)).
    //                   ii. IfAbruptCloseIterator(backupCompletion, iterated).
    //                   iii. Return ? IteratorClose(iterated, completion).
    //       ix. Set counter to counter + 1.
    IteratorRecord* iterated = obj->underlyingIterators()[0];
    FlatMapIteratorData* closureData = reinterpret_cast<FlatMapIteratorData*>(data);
    Value mapper = closureData->callback;

    while (true) {
        // while innerAlive is true, Let innerValue be Completion(IteratorStepValue(innerIterator)).
        if (closureData->innerAlive && closureData->innerIterator) {
            Optional<Value> innerValue;
            try {
                innerValue = IteratorObject::iteratorStepValue(state, closureData->innerIterator);
            } catch (const Value& e) {
                // IfAbruptCloseIterator(innerValue, iterated).
                IteratorObject::iteratorClose(state, iterated, e, true);
            }
            if (!innerValue) {
                // If innerValue is done, then Set innerAlive to false.
                closureData->innerAlive = false;
                closureData->innerIterator->m_done = true;
                closureData->innerIterator = nullptr;
            } else {
                // Else, Let completion be Completion(Yield(innerValue)).
                return std::make_pair(innerValue.value(), false);
            }
        }

        // Let value be ? IteratorStepValue(iterated).
        auto value = IteratorObject::iteratorStepValue(state, iterated);
        // If value is done, return ReturnCompletion(undefined).
        if (!value) {
            iterated->m_done = true;
            obj->markIteratorIsDone();
            return std::make_pair(Value(), true);
        }

        // Let mapped be Completion(Call(mapper, undefined, « value, 𝔽(counter) »)).
        Value args[2] = { value.value(), Value(closureData->counter) };
        Value mapped;

        try {
            mapped = Object::call(state, mapper, Value(), 2, args);
        } catch (const Value& e) {
            // IfAbruptCloseIterator(mapped, iterated).
            IteratorObject::iteratorClose(state, iterated, e, true);
        }

        // Let innerIterator be Completion(GetIteratorFlattenable(mapped, reject-primitives)).
        IteratorRecord* innerIterator = nullptr;
        try {
            innerIterator = IteratorObject::getIteratorFlattenable(state, mapped, IteratorObject::PrimitiveHandling::RejectPrimitives);
        } catch (const Value& e) {
            IteratorObject::iteratorClose(state, iterated, e, true);
        }

        // Let innerAlive be true.
        // Set counter to counter + 1.
        closureData->innerAlive = true;
        closureData->innerIterator = innerIterator;
        obj->underlyingIterators().pushBack(innerIterator);
        closureData->counter = StorePositiveNumberAsOddNumber(closureData->counter + 1);
    }
}

static Value builtinIteratorFlatMap(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    ESCARGOT_COUNT_FEATURE(state, kIteratorMethods);
    // Let O be the this value.
    const Value& O = thisValue;

    // If O is not an Object, throw a TypeError exception.
    if (!O.isObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, "this value is not Object");
    }

    // If IsCallable(mapper) is false, throw a TypeError exception.
    const Value& mapper = argv[0];
    validateIteratorCallback(state, O.asObject(), mapper, "mapper is not callable");

    // Set iterated to ? GetIteratorDirect(O).
    IteratorRecord* iterated = IteratorObject::getIteratorDirect(state, O.asObject());

    // Let result be CreateIteratorFromClosure(closure, "Iterator Helper", %IteratorHelperPrototype%, « [[UnderlyingIterator]] »).
    // Set result.[[UnderlyingIterator]] to iterated.
    IteratorHelperObject* result = new IteratorHelperObject(state, iteratorFlatMapClosure, iterated, new FlatMapIteratorData(mapper));

    // Return result.
    return result;
}

static Value builtinGenericIteratorNext(ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget)
{
    if (!thisValue.isObject() || !thisValue.asObject()->isGenericIteratorObject()) {
        ErrorObject::throwBuiltinError(state, ErrorCode::TypeError, String::fromASCII("Iterator"), true, state.context()->staticStrings().next.string(), ErrorObject::Messages::GlobalObject_CalledOnIncompatibleReceiver);
    }

    IteratorObject* iter = thisValue.asObject()->asIteratorObject();
    return iter->next(state);
}

void GlobalObject::initializeIterator(ExecutionState& state)
{
    installIterator(state);
}

void GlobalObject::installIterator(ExecutionState& state)
{
    const StaticStrings* strings = &state.context()->staticStrings();

    m_asyncIteratorPrototype = new PrototypeObject(state);
    m_asyncIteratorPrototype->setGlobalIntrinsicObject(state, true);
    // https://www.ecma-international.org/ecma-262/10.0/index.html#sec-asynciteratorprototype-asynciterator
    m_asyncIteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().asyncIterator),
                                                               ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(AtomicString::fromLiteral(state, "[Symbol.asyncIterator]"), builtinSpeciesGetter, 0, NativeFunctionInfo::Strict)),
                                                                                        (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_asyncIteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().asyncDispose),
                                                               ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(AtomicString::fromLiteral(state, "[Symbol.asyncDispose]"), builtinIteratorAsyncDispose, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_iteratorPrototype = new PrototypeObject(state);
    m_iteratorPrototype->setGlobalIntrinsicObject(state, true);
    // https://www.ecma-international.org/ecma-262/10.0/index.html#sec-%iteratorprototype%-@@iterator
    m_iteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().iterator),
                                                          ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->symbolIterator, builtinSpeciesGetter, 0, NativeFunctionInfo::Strict)),
                                                                                   (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    JSGetterSetter iteratorToStringTag(
        new NativeFunctionObject(state, NativeFunctionInfo(strings->getSymbolToStringTag, builtinIteratorPrototypeToStringTagGetter, 0, NativeFunctionInfo::Strict)),
        new NativeFunctionObject(state, NativeFunctionInfo(strings->getSymbolToStringTag, builtinIteratorPrototypeToStringTagSetter, 1, NativeFunctionInfo::Strict)));
    m_iteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, Value(state.context()->vmInstance()->globalSymbols().toStringTag)),
                                                          ObjectPropertyDescriptor(iteratorToStringTag, ObjectPropertyDescriptor::ConfigurablePresent));

    m_iteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().dispose),
                                                          ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(AtomicString::fromLiteral(state, "[Symbol.dispose]"), builtinIteratorDispose, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_iteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(strings->join),
                                                          ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->join, builtinIteratorPrototypeJoin, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_iteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(strings->includes),
                                                          ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->includes, builtinIteratorPrototypeIncludes, 1, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));

    m_iteratorPrototype->defineBuiltinFunction(state, AtomicString::fromLiteral(state, "chunks"), builtinIteratorPrototypeChunks, 1);
    m_iteratorPrototype->defineBuiltinFunction(state, AtomicString::fromLiteral(state, "windows"), builtinIteratorPrototypeWindows, 1);

    m_genericIteratorPrototype = new PrototypeObject(state, m_iteratorPrototype);
    m_genericIteratorPrototype->setGlobalIntrinsicObject(state, true);

    m_genericIteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(strings->next),
                                                                 ObjectPropertyDescriptor(new NativeFunctionObject(state, NativeFunctionInfo(strings->next, builtinGenericIteratorNext, 0, NativeFunctionInfo::Strict)), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
    m_genericIteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                                 ObjectPropertyDescriptor(Value(String::fromASCII("Iterator")), (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent)));

    m_iterator = new NativeFunctionObject(state, NativeFunctionInfo(strings->Iterator, builtinIteratorConstructor, 0), NativeFunctionObject::__ForBuiltinConstructor__);
    m_iterator->setGlobalIntrinsicObject(state);

    m_iterator->defineBuiltinFunction(state, strings->from, builtinIteratorFrom, 1);

    m_iterator->defineBuiltinFunction(state, strings->concat, builtinIteratorConcat, 0);

    m_iterator->defineBuiltinFunction(state, AtomicString::fromLiteral(state, "zip"), builtinIteratorZip, 1);

    m_iterator->defineBuiltinFunction(state, AtomicString::fromLiteral(state, "zipKeyed"), builtinIteratorZipKeyed, 1);

    // https://tc39.es/proposal-iterator-helpers/#sec-iterator.prototype
    m_iterator->setFunctionPrototype(state, m_iteratorPrototype);

    JSGetterSetter iteratorConstructor(
        new NativeFunctionObject(state, NativeFunctionInfo(strings->constructor, builtinIteratorPrototypeConstructorGetter, 0, NativeFunctionInfo::Strict)),
        new NativeFunctionObject(state, NativeFunctionInfo(strings->constructor, builtinIteratorPrototypeConstructorSetter, 1, NativeFunctionInfo::Strict)));
    m_iteratorPrototype->defineOwnPropertyThrowsException(state, ObjectPropertyName(strings->constructor),
                                                          ObjectPropertyDescriptor(iteratorConstructor, ObjectPropertyDescriptor::ConfigurablePresent));

    // https://tc39.es/proposal-iterator-helpers/#sec-wrapforvaliditeratorprototype-object
    m_wrapForValidIteratorPrototype = new Object(state, m_iteratorPrototype);
    m_wrapForValidIteratorPrototype->setGlobalIntrinsicObject(state, true);

    m_wrapForValidIteratorPrototype->defineBuiltinFunction(state, strings->next, builtinWrapForValidIteratorPrototypeNext, 0);

    m_wrapForValidIteratorPrototype->defineBuiltinFunction(state, strings->stringReturn, builtinWrapForValidIteratorPrototypeReturn, 0);

    m_iteratorHelperPrototype = new Object(state, m_iteratorPrototype);
    m_iteratorHelperPrototype->setGlobalIntrinsicObject(state, true);

    m_iteratorHelperPrototype->directDefineOwnProperty(state, ObjectPropertyName(state.context()->vmInstance()->globalSymbols().toStringTag),
                                                       ObjectPropertyDescriptor(String::fromASCII("Iterator Helper"), ObjectPropertyDescriptor::ConfigurablePresent));

    m_iteratorHelperPrototype->defineBuiltinFunction(state, strings->next, builtinIteratorHelperPrototypeNext, 0);

    m_iteratorHelperPrototype->defineBuiltinFunction(state, strings->stringReturn, builtinIteratorHelperPrototypeReturn, 0);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->map, builtinIteratorMap, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->filter, builtinIteratorFilter, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->every, builtinIteratorEvery, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->reduce, builtinIteratorReduce, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->find, builtinIteratorFind, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->some, builtinIteratorSome, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, AtomicString::fromLiteral(state, "take"), builtinIteratorTake, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->forEach, builtinIteratorForEach, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, AtomicString::fromLiteral(state, "drop"), builtinIteratorDrop, 1);

    m_iteratorPrototype->defineBuiltinFunction(state, AtomicString::fromLiteral(state, "toArray"), builtinIteratorToArray, 0);

    m_iteratorPrototype->defineBuiltinFunction(state, strings->flatMap, builtinIteratorFlatMap, 1);

    directDefineOwnProperty(state, ObjectPropertyName(strings->Iterator),
                            ObjectPropertyDescriptor(m_iterator, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)));
}
} // namespace Escargot
