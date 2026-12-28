/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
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

#ifdef ESCARGOT_DEBUGGER

#include <memory>
#include <string>
#include <stdexcept>
#include <fstream>
#include <sstream>

#include "Escargot.h"
#include "DebuggerTcp.h"
#include "DebuggerDevtools.h"
#include "DebuggerHttpRouter.h"
#include "interpreter/ByteCode.h"
#include "parser/Script.h"
#include "HeapSnapshot.h"

#include "rapidjson/document.h"
#include "rapidjson/prettywriter.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/error/en.h"
#include "runtime/ArrayBufferObject.h"
#include "runtime/ArrayObject.h"
#include "runtime/DataViewObject.h"
#include "runtime/DateObject.h"
#include "runtime/GeneratorObject.h"
#include "runtime/MapObject.h"
#include "runtime/ProxyObject.h"
#include "runtime/SetObject.h"
#include "runtime/StaticStrings.h"
#include "runtime/TypedArrayObject.h"
#include "runtime/WeakMapObject.h"
#include "runtime/WeakSetObject.h"

#if defined(ENABLE_WASM)
#include "wasm.h"
#include "wasm/WASMObject.h"
#include "wasm/BuiltinWASMUtilInl.h"
#endif /* defined(ENABLE_WASM) */

namespace Escargot {

template <typename... Args>
static std::string string_format(const std::string& format, Args... args)
{
    const int size_s = std::snprintf(nullptr, 0, format.c_str(), args...) + 1; // Extra space for '\0'
    if (size_s <= 0) {
        throw std::runtime_error("Error during formatting.");
    }
    const auto size = static_cast<size_t>(size_s);
    const std::unique_ptr<char[]> buf(new char[size]);
    std::snprintf(buf.get(), size, format.c_str(), args...);
    return { buf.get(), buf.get() + size - 1 }; // We don't want the '\0' inside
}


static rapidjson::Value stringToRapidjsonValue(const std::string& value, rapidjson::MemoryPoolAllocator<>& allocator)
{
    rapidjson::Value rapidjsonStringValue(rapidjson::kStringType);
    rapidjsonStringValue.SetString(value.c_str(), value.length(), allocator);
    return rapidjsonStringValue;
}

static bool isErrorObject(const Value& val)
{
    return val.isPointerValue() && val.asPointerValue()->isErrorObject();
}

uint32_t DebuggerDevtools::registerObject(const DebuggerObject& object)
{
    ASSERT(m_debuggerObjectsById.size() == m_nextObjectId - m_objectIdVectorIndexOffset)
    if (object.type == DebuggerObject::OBJECT) {
        ASSERT(object.data.asValue.isObject() || isErrorObject(object.data.asValue))
    }
    m_debuggerObjectsById.push_back(object);
    return m_nextObjectId++;
}

DebuggerObject* DebuggerDevtools::getDebuggerObjectById(const uint32_t objectId)
{
    const uint32_t index = objectId - m_objectIdVectorIndexOffset;
    DebuggerObject* object = &m_debuggerObjectsById[index];
    if (object->type == DebuggerObject::OBJECT) {
        ASSERT(object->data.asValue.isObject() || isErrorObject(object->data.asValue))
    }
    return object;
}

ALWAYS_INLINE void DebuggerDevtools::clearDebuggerObjectLists()
{
    if (!m_silentEvals) {
        m_objectIdVectorIndexOffset += m_debuggerObjectsById.size();
        m_debuggerObjectsById.clear();
    }
}

void DebuggerDevtools::addObjectProperties(ExecutionState* state, PropertyNameValueMap* values, Object* object, const bool addIndexedProperties = true, const uint32_t indexedItemLimit = m_arrayListingMaxSize)
{
    Object::OwnPropertyKeyVector keys = object->ownPropertyKeys(*state);
    uint32_t addedIndexedProperties = 0;
    for (const auto key : keys) {
        ObjectPropertyName propertyName(*state, key);
        AtomicString name(*state, (key.isSymbol() ? key.asSymbol()->symbolDescriptiveString() : key.toStringWithoutException(*state)));

        if (isIndexString(name.string())) {
            if (addIndexedProperties) {
                if (addedIndexedProperties > indexedItemLimit) {
                    continue;
                }
                addedIndexedProperties++;
            } else {
                continue;
            }
        }

        try {
            ObjectGetResult result = object->getOwnProperty(*state, propertyName);

            Value value;
            value = result.value(*state, value);

            if (values->find(name) == values->end()) {
                values->insert(std::make_pair(name, value));
            }
        } catch (const Value& val) {
            if (values->find(name) == values->end()) {
                values->insert(std::make_pair(name, Value()));
            }
        }
    }
}

static void addRecordProperties(ExecutionState* state, PropertyNameValueMap* values, const IdentifierRecordVector& identifiers, EnvironmentRecord* record)
{
    for (const auto identifier : identifiers) {
        try {
            const EnvironmentRecord::GetBindingValueResult result = record->getBindingValue(*state, identifier.m_name);
            ASSERT(result.m_hasBindingValue);
            if (values->find(identifier.m_name) == values->end()) {
                values->insert(std::make_pair(identifier.m_name, result.m_value));
            }
        } catch (const Value& val) {
            if (values->find(identifier.m_name) == values->end()) {
                values->insert(std::make_pair(identifier.m_name, Value()));
            }
        }
    }
}

static void addRecordProperties(ExecutionState* state, PropertyNameValueMap* values, const ModuleEnvironmentRecord::ModuleBindingRecordVector& bindings, ModuleEnvironmentRecord* record)
{
    for (const auto binding : bindings) {
        try {
            EnvironmentRecord::GetBindingValueResult result = record->getBindingValue(*state, binding.m_localName);
            ASSERT(result.m_hasBindingValue);
            if (values->find(binding.m_localName) == values->end()) {
                values->insert(std::make_pair(binding.m_localName, result.m_value));
            }
        } catch (const Value& val) {
            if (values->find(binding.m_localName) == values->end()) {
                values->insert(std::make_pair(binding.m_localName, Value()));
            }
        }
    }
}

rapidjson::Value DebuggerDevtools::formatJsonProperty(const AtomicString& name, const std::string& type, const Value& value, const std::string& subtype, rapidjson::MemoryPoolAllocator<>& allocator)
{
    auto jsonProp = rapidjson::Value(rapidjson::kObjectType);

    jsonProp.AddMember("name", stringToRapidjsonValue(name.string()->toUTF8StringData().data(), allocator), allocator);
    jsonProp.AddMember("type", stringToRapidjsonValue(type, allocator), allocator);
    if (!subtype.empty()) {
        jsonProp.AddMember("subtype", stringToRapidjsonValue(subtype, allocator), allocator);
    }
    jsonProp.AddMember("objectId", stringToRapidjsonValue(string_format("%d", registerObject(DebuggerObject(value))), allocator), allocator);
    return jsonProp;
}

rapidjson::Value DebuggerDevtools::formatJsonProperty(const AtomicString& name, const std::string& type, const std::string& value, const std::string& subtype, rapidjson::MemoryPoolAllocator<>& allocator)
{
    auto jsonProp = rapidjson::Value(rapidjson::kObjectType);

    jsonProp.AddMember("name", stringToRapidjsonValue(name.string()->toUTF8StringData().data(), allocator), allocator);
    jsonProp.AddMember("type", stringToRapidjsonValue(type, allocator), allocator);
    if (!subtype.empty()) {
        jsonProp.AddMember("subtype", stringToRapidjsonValue(subtype, allocator), allocator);
    }
    jsonProp.AddMember("value", stringToRapidjsonValue(value, allocator), allocator);

    return jsonProp;
}

rapidjson::Value DebuggerDevtools::formatJsonProperty(const AtomicString& name, const std::string& type, const std::string& value, rapidjson::MemoryPoolAllocator<>& allocator)
{
    return formatJsonProperty(name, type, value, "", allocator);
}

rapidjson::Value DebuggerDevtools::formatJsonProperty(const AtomicString& name, const std::string& type, const uint64_t& value, rapidjson::MemoryPoolAllocator<>& allocator)
{
    if (type == "bool") {
        return formatJsonProperty(name, type, (value ? std::string("true") : std::string("false")), allocator);
    }
    return formatJsonProperty(name, type, string_format("%d", value), allocator);
}


rapidjson::Value DebuggerDevtools::encodedValueToJsonEntryItem(ExecutionState* state, const EncodedValue encodedValue, rapidjson::MemoryPoolAllocator<>& allocator)
{
    auto result = rapidjson::Value(rapidjson::kObjectType);

    const ObjectDescription description = generateDescription(state, encodedValue);

    result.AddMember("description", stringToRapidjsonValue(description.description, allocator), allocator);
    result.AddMember("type", stringToRapidjsonValue(description.type, allocator), allocator);
    result.AddMember("overflow", false, allocator);
    result.AddMember("properties", rapidjson::Value(rapidjson::kArrayType), allocator);

    return result;
}

ObjectDescription DebuggerDevtools::generateObjectDescription(ExecutionState* state, Object* object)
{
    if (object->isRegExpObject()) {
        RegExpObject* regExpObj = object->asRegExpObject();
        return {
            .type = "object",
            .subType = "regexp",
            .description = RegExpObject::regexpToString(*state, regExpObj)->toUTF8StringData().data()
        };
    }
    if (object->isArrayObject()) {
        ArrayObject* arrayObj = object->asArrayObject();
        return {
            .type = "object",
            .subType = "array",
            .description = string_format("Array(%d)", arrayObj->length(*state))
        };
    }
    if (object->isMapObject()) {
        MapObject* mapObj = object->asMapObject();
        return {
            .type = "object",
            .subType = "map",
            .description = string_format("Map(%d)", mapObj->size())
        };
    }
    if (object->isWeakMapObject()) {
        WeakMapObject* mapObj = object->asWeakMapObject();
        return {
            .type = "object",
            .subType = "weakmap",
            .description = string_format("WeakMap(%d)", mapObj->storage().size())
        };
    }
    if (object->isSetObject()) {
        SetObject* setObj = object->asSetObject();
        return {
            .type = "object",
            .subType = "set",
            .description = string_format("Set(%d)", setObj->size())
        };
    }
    if (object->isWeakSetObject()) {
        WeakSetObject* setObj = object->asWeakSetObject();
        return {
            .type = "object",
            .subType = "weakset",
            .description = string_format("WeakSet(%d)", setObj->storage().size())
        };
    }
    if (object->isArrayBufferObject()) {
        ArrayBufferObject* arrayBufObj = object->asArrayBufferObject();
        return {
            .type = "object",
            .subType = "arraybuffer",
            .description = string_format("ArrayBuffer(%d)", arrayBufObj->byteLength())
        };
    }
    if (object->isTypedArrayObject()) {
        TypedArrayObject* typedArrayObj = object->asTypedArrayObject();
        return {
            .type = "object",
            .subType = "typedarray",
            .description = string_format("%s(%d)", typedArrayObj->typedArrayName(*state)->toUTF8StringData().data(), typedArrayObj->byteLength() / typedArrayObj->elementSize())
        };
    }
    if (object->isProxyObject()) {
        ProxyObject* proxyObj = object->asProxyObject();
        return {
            .type = "object",
            .subType = "proxy",
            .description = string_format("Proxy(%s)", proxyObj->target()->constructorName(*state)->toUTF8StringData().data())
        };
    }
    if (object->isPromiseObject()) {
        return {
            .type = "object",
            .subType = "promise",
            .description = "Promise"
        };
    }
    if (object->isGeneratorObject()) {
        return {
            .type = "object",
            .subType = "generator",
            .description = "generator"
        };
    }
    if (object->isDateObject()) {
        DateObject* dateObj = object->asDateObject();
        return {
            .type = "object",
            .subType = "date",
            .description = dateObj->toFullString(*state)->toUTF8StringData().data()
        };
    }
#define ITERATOR_DESCRIPTION(iteratorType)            \
    if (object->is##iteratorType##IteratorObject()) { \
        return {                                      \
            .type = "object",                         \
            .subType = "iterator",                    \
            .description = #iteratorType "Iterator"   \
        };                                            \
    }
    ITERATOR_DESCRIPTION(Map);
    ITERATOR_DESCRIPTION(Set);
    ITERATOR_DESCRIPTION(String);
    ITERATOR_DESCRIPTION(Array);
    ITERATOR_DESCRIPTION(Generic);
    ITERATOR_DESCRIPTION(IntlSegments);
    ITERATOR_DESCRIPTION(RegExpString);
#undef ITERATOR_DESCRIPTION

    if (object->isFunctionObject()) {
        return {
            .type = "function",
            .subType = "",
            .description = ""
        };
    }

#if defined(ENABLE_WASM)
    if (object->isWASMMemoryObject()) {
        WASMMemoryObject* wasmMemObj = object->asWASMMemoryObject();
        return {
            .type = "object",
            .subType = "webassemblymemory",
            .description = string_format("Memory(%d)", wasm_memory_size(wasmMemObj->memory()))
        };
    }
    if (object->isWASMModuleObject()) {
        return {
            .type = "object",
            .subType = "",
            .description = "Module"
        };
    }
    if (object->isWASMInstanceObject()) {
        return {
            .type = "object",
            .subType = "",
            .description = "Instance"
        };
    }
#endif /* defined(ENABLE_WASM) */

    return {
        .type = "object",
        .subType = "",
        .description = object->constructorName(*state)->toUTF8StringData().data()
    };
}

ObjectDescription DebuggerDevtools::generateDescription(ExecutionState* state, const Value& value)
{
    if (value.isNumber()) {
        return {
            .type = "number",
            .subType = "",
            .description = value.toString(*state)->toUTF8StringData().data()
        };
    }
    if (value.isBoolean()) {
        return {
            .type = "boolean",
            .subType = "",
            .description = value.toString(*state)->toUTF8StringData().data()
        };
    }
    if (value.isBigInt()) {
        return {
            .type = "bigint",
            .subType = "",
            .description = value.toString(*state)->toUTF8StringData().data()
        };
    }
    if (value.isSymbol()) {
        return {
            .type = "symbol",
            .subType = "",
            .description = value.asSymbol()->symbolDescriptiveString()->toUTF8StringData().data()
        };
    }
    if (isErrorObject(value)) {
        ErrorObject* errorObject = value.asPointerValue()->asErrorObject();

        const ObjectPropertyName propertyName(*state, state->context()->staticStrings().message);
        const Value message = errorObject->getOwnProperty(*state, propertyName).value(*state, value);

        const std::string className = errorObject->constructorName(*state)->toUTF8StringData().data();
        return {
            .type = "object",
            .subType = "error",
            .description = string_format("%s: %s", className.c_str(), message.toStringWithoutException(*state)->toUTF8StringData().data())
        };
    }
    if (value.isString()) {
        return {
            .type = "string",
            .subType = "",
            .description = value.asString()->toUTF8StringData().data()
        };
    }
    if (value.isUndefined()) {
        return {
            .type = "undefined",
            .subType = "",
            .description = ""
        };
    }
    if (value.isNull()) {
        return {
            .type = "object",
            .subType = "null",
            .description = ""
        };
    }
    if (value.isObject()) {
        return generateObjectDescription(state, value.asObject());
    }
    return {
        .type = "",
        .subType = "",
        .description = value.toStringWithoutException(*state)->toUTF8StringData().data()
    };
}

static AtomicString toStateString(ExecutionState* state, PromiseObject* promiseObj)
{
    switch (promiseObj->state()) {
    case PromiseObject::Pending: {
        return state->context()->staticStrings().lazyDebuggerPending();
    }
    case PromiseObject::FulFilled: {
        return state->context()->staticStrings().lazyDebuggerFulfilled();
    }
    case PromiseObject::Rejected: {
        return state->context()->staticStrings().lazyDebuggerRejected();
    }
    default: {
        ASSERT_NOT_REACHED();
    }
    }
}

static AtomicString toStateString(ExecutionState* state, const GeneratorObject* generatorObj)
{
    switch (generatorObj->generatorState()) {
    case GeneratorObject::CompletedReturn:
    case GeneratorObject::CompletedThrow: {
        return state->context()->staticStrings().lazyDebuggerGeneratorCompleted();
    }
    case GeneratorObject::Executing: {
        return state->context()->staticStrings().lazyDebuggerGeneratorExucuting();
    }
    case GeneratorObject::SuspendedStart:
    case GeneratorObject::SuspendedYield: {
        return state->context()->staticStrings().lazyDebuggerGeneratorSuspended();
    }
    default: {
        ASSERT_NOT_REACHED();
    }
    }
}

template <typename T>
static AtomicString iteratorTypeToString(ExecutionState* state, T type)
{
    switch (type) {
    case T::TypeKey: {
        return state->context()->staticStrings().keys;
    }
    case T::TypeValue: {
        return state->context()->staticStrings().values;
    }
    case T::TypeKeyValue: {
        return state->context()->staticStrings().lazyDebuggerKeyValue();
    }
    default: {
        ASSERT_NOT_REACHED();
    }
    }
}

#if defined(ENABLE_WASM)
static AtomicString wasmValTypeToTypeName(ExecutionState* state, wasm_valkind_t kind)
{
    switch (kind) {
    case WASM_I32: {
        return state->context()->staticStrings().lazyWASMI32();
    }
    case WASM_I64: {
        return state->context()->staticStrings().lazyWASMI64();
    }
    case WASM_F32: {
        return state->context()->staticStrings().lazyWASMF32();
    }
    case WASM_F64: {
        return state->context()->staticStrings().lazyWASMF64();
    }
    case WASM_V128: {
        return state->context()->staticStrings().lazyWASMV128();
    }
    case WASM_ANYREF: {
        return state->context()->staticStrings().lazyDebuggerAnyref();
    }
    case WASM_FUNCREF: {
        return state->context()->staticStrings().lazyDebuggerFuncref();
    }
    case WASM_EXNREF: {
        return state->context()->staticStrings().lazyWASMExternref();
    }
    default: {
        return state->context()->staticStrings().lazyDebuggerUnknown();
    }
    }
}

static Value wasmValToValue(wasm_val_t val)
{
    switch (val.kind) {
    case WASM_I32: {
        return Value(val.of.i32);
    }
    case WASM_I64: {
        return Value(val.of.i64);
    }
    case WASM_F32: {
        return Value(Value::DoubleToIntConvertibleTestNeedsTag::DoubleToIntConvertibleTestNeeds, val.of.f32);
    }
    case WASM_F64: {
        return Value(Value::DoubleToIntConvertibleTestNeedsTag::DoubleToIntConvertibleTestNeeds, val.of.f64);
    }
    case WASM_V128:
    case WASM_ANYREF:
    case WASM_FUNCREF:
    case WASM_EXNREF:
    default: {
        return Value(val.of.ref);
    }
    }
}
#endif /* defined(ENABLE_WASM) */

static size_t containerSize(ExecutionState* state, const Value value)
{
    if (!value.isObject()) {
        return 0;
    }
    Object* object = value.asObject();

    if (object->isArrayObject()) {
        return object->asArrayObject()->length(*state);
    }
    if (object->isArrayBufferObject()) {
        return object->asArrayBufferObject()->byteLength();
    }
    if (object->isTypedArrayObject()) {
        return object->asTypedArrayObject()->length(*state);
    }
    if (object->isMapObject()) {
        return object->asMapObject()->size();
    }
    if (object->isWeakMapObject()) {
        return object->asWeakMapObject()->storage().size();
    }
    if (object->isSetObject()) {
        return object->asSetObject()->size();
    }
    if (object->isWeakSetObject()) {
        return object->asWeakSetObject()->storage().size();
    }
    if (object->isSetIteratorObject()) {
        // Return number of remaining elements
        const SetIteratorObject* setIterObj = object->asIteratorObject()->asSetIteratorObject();
        size_t setSize;
        if (setIterObj->set().hasValue()) {
            setSize = setIterObj->set().value()->size();
        } else {
            setSize = setIterObj->iteratorIndex();
        }
        return setSize - setIterObj->iteratorIndex();
    }
    if (object->isMapIteratorObject()) {
        // Return number of remaining elements
        const MapIteratorObject* mapIterObj = object->asIteratorObject()->asMapIteratorObject();
        size_t mapSize;
        if (mapIterObj->map().hasValue()) {
            mapSize = mapIterObj->map().value()->size();
        } else {
            mapSize = mapIterObj->iteratorIndex();
        }
        return mapSize - mapIterObj->iteratorIndex();
    }

    return 0;
}

rapidjson::Value DebuggerDevtools::generatePreview(ExecutionState* state, const Value& value, const ObjectDescription& description, rapidjson::MemoryPoolAllocator<>& allocator)
{
    auto result = rapidjson::Value(rapidjson::kObjectType);

    result.AddMember("description", stringToRapidjsonValue(description.description, allocator), allocator);
    result.AddMember("type", stringToRapidjsonValue(description.type, allocator), allocator);
    if (!description.subType.empty()) {
        result.AddMember("subtype", stringToRapidjsonValue(description.subType, allocator), allocator);
    }
    result.AddMember("overflow", false, allocator);
    result.AddMember("properties", rapidjson::Value(rapidjson::kArrayType), allocator);

    if (isErrorObject(value)) {
        ErrorObject* errorObject = value.asPointerValue()->asErrorObject();

        StringBuilder stackStraceStringBuilder;
        if (errorObject->stackTraceData().hasValue()) {
            StackTraceData* stackTrace = errorObject->stackTraceData().value();
            stackTrace->buildStackTrace(state->context(), stackStraceStringBuilder);
        }
        String* stackStraceString = stackStraceStringBuilder.finalize();

        result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().message, "string", description.description, allocator), allocator);
        result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().stack, "string", stackStraceString->toUTF8StringData().data(), allocator), allocator);
    } else if (value.isObject()) {
        Object* object = value.asObject();

        if (object->isMapObject()) {
            MapObject* mapObj = object->asMapObject();
            result.AddMember("entries", rapidjson::Value(rapidjson::kArrayType), allocator);

            size_t i = 0;
            for (const auto& entry_pair : mapObj->storage()) {
                if (i > m_arrayPreviewListingMaxSize) {
                    break;
                }
                if (!entry_pair.first.isEmpty()) {
                    auto jsonEntry = rapidjson::Value(rapidjson::kObjectType);
                    jsonEntry.AddMember("key", encodedValueToJsonEntryItem(state, entry_pair.first, allocator), allocator);
                    jsonEntry.AddMember("value", encodedValueToJsonEntryItem(state, entry_pair.second, allocator), allocator);

                    result["entries"].PushBack(jsonEntry, allocator);
                }
                i++;
            }
        } else if (object->isWeakMapObject()) {
            WeakMapObject* mapObj = object->asWeakMapObject();
            result.AddMember("entries", rapidjson::Value(rapidjson::kArrayType), allocator);

            size_t i = 0;
            for (const auto& entry : mapObj->storage()) {
                if (i > m_arrayPreviewListingMaxSize) {
                    break;
                }
                if (entry->key.hasValue()) {
                    auto jsonEntry = rapidjson::Value(rapidjson::kObjectType);
                    auto* key = entry->key.value();
                    jsonEntry.AddMember("key", generatePreview(state, key, generateDescription(state, key), allocator), allocator);
                    jsonEntry.AddMember("value", encodedValueToJsonEntryItem(state, entry->data, allocator), allocator);

                    result["entries"].PushBack(jsonEntry, allocator);
                }
                i++;
            }
        } else if (object->isSetObject()) {
            SetObject* setObj = object->asSetObject();
            result.AddMember("entries", rapidjson::Value(rapidjson::kArrayType), allocator);

            size_t i = 0;
            for (const auto& entry : setObj->storage()) {
                if (i > m_arrayPreviewListingMaxSize) {
                    break;
                }
                auto jsonEntry = rapidjson::Value(rapidjson::kObjectType);
                jsonEntry.AddMember("value", encodedValueToJsonEntryItem(state, entry, allocator), allocator);

                result["entries"].PushBack(jsonEntry, allocator);
                i++;
            }
        } else if (object->isWeakSetObject()) {
            WeakSetObject* setObj = object->asWeakSetObject();
            result.AddMember("entries", rapidjson::Value(rapidjson::kArrayType), allocator);

            size_t i = 0;
            for (const auto& entry : setObj->storage()) {
                if (i > m_arrayPreviewListingMaxSize) {
                    break;
                }
                if (entry->key.hasValue()) {
                    auto jsonEntry = rapidjson::Value(rapidjson::kObjectType);
                    auto* key = entry->key.value();
                    jsonEntry.AddMember("value", generatePreview(state, key, generateDescription(state, key), allocator), allocator);

                    result["entries"].PushBack(jsonEntry, allocator);
                }
                i++;
            }
        } else if (object->isArrayBufferObject()) {
            ArrayBufferObject* arrayBufObj = object->asArrayBufferObject();

            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().byteLength, "number", arrayBufObj->byteLength(), allocator), allocator);
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().maxByteLength, "number", (arrayBufObj->backingStore()->isResizable() ? arrayBufObj->maxByteLength() : arrayBufObj->byteLength()), allocator), allocator);
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().resizable, "bool", arrayBufObj->isResizableArrayBuffer(), allocator), allocator);
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().detached, "bool", arrayBufObj->isDetachedBuffer(), allocator), allocator);

        } else if (object->isDataViewObject()) {
            DataViewObject* dataViewObj = value.asObject()->asDataViewObject();

            ObjectDescription bufferDescription = { .type = "object", .subType = "arraybuffer", .description = string_format("ArrayBuffer(%d)", dataViewObj->byteLength()) };
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().buffer, bufferDescription.type, bufferDescription.description, bufferDescription.subType, allocator), allocator);
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().byteLength, "number", dataViewObj->byteLength(), allocator), allocator);
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().byteOffset, "number", dataViewObj->byteOffset(), allocator), allocator);

        } else if (value.asObject()->isPromiseObject()) {
            PromiseObject* promiseObj = value.asObject()->asPromiseObject();

            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().lazyDebuggerSectionPromiseState(), "string", toStateString(state, promiseObj).string()->toUTF8StringData().data(), allocator), allocator);
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().lazyDebuggerSectionPromiseResult(), "string", promiseObj->promiseResult().toStringWithoutException(*state)->toUTF8StringData().data(), allocator), allocator);

        } else if (value.asObject()->isGeneratorObject()) {
            GeneratorObject* generatorObj = value.asObject()->asGeneratorObject();
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().lazyDebuggerSectionGeneratorState(), "string", toStateString(state, generatorObj).string()->toUTF8StringData().data(), allocator), allocator);

        } else if (object->isProxyObject()) {
            ProxyObject* proxyObj = value.asObject()->asProxyObject();
            auto targetObjectValue = Value(proxyObj->target());
            return generatePreview(state, targetObjectValue, description, allocator);

        } else if (object->isMapIteratorObject()) {
            MapIteratorObject* mapIterObj = object->asIteratorObject()->asMapIteratorObject();
            result.AddMember("entries", rapidjson::Value(rapidjson::kArrayType), allocator);

            if (mapIterObj->map().hasValue()) {
                for (size_t idx = mapIterObj->iteratorIndex(); idx < mapIterObj->map()->storage().size() && idx < mapIterObj->iteratorIndex() + m_arrayPreviewListingMaxSize; ++idx) {
                    const auto& entry_pair = mapIterObj->map()->storage()[idx];
                    if (!entry_pair.first.isEmpty()) {
                        auto jsonEntry = rapidjson::Value(rapidjson::kObjectType);
                        if (mapIterObj->type() == MapIteratorObject::TypeKey || mapIterObj->type() == MapIteratorObject::TypeKeyValue) {
                            jsonEntry.AddMember("key", encodedValueToJsonEntryItem(state, entry_pair.first, allocator), allocator);
                        }
                        if (mapIterObj->type() == MapIteratorObject::TypeValue || mapIterObj->type() == MapIteratorObject::TypeKeyValue) {
                            jsonEntry.AddMember("value", encodedValueToJsonEntryItem(state, entry_pair.second, allocator), allocator);
                        }

                        result["entries"].PushBack(jsonEntry, allocator);
                    }
                }
            }
        } else if (object->isSetIteratorObject()) {
            SetIteratorObject* setIterObj = object->asIteratorObject()->asSetIteratorObject();
            result.AddMember("entries", rapidjson::Value(rapidjson::kArrayType), allocator);

            if (setIterObj->set().hasValue()) {
                for (size_t idx = setIterObj->iteratorIndex(); idx < setIterObj->set()->storage().size() && idx < setIterObj->iteratorIndex() + m_arrayPreviewListingMaxSize; ++idx) {
                    const auto& entry = setIterObj->set()->storage()[idx];
                    if (!entry.isEmpty()) {
                        auto jsonEntry = rapidjson::Value(rapidjson::kObjectType);
                        if (setIterObj->type() == SetIteratorObject::TypeValue || setIterObj->type() == SetIteratorObject::TypeKeyValue) {
                            jsonEntry.AddMember("value", encodedValueToJsonEntryItem(state, entry, allocator), allocator);
                        }

                        result["entries"].PushBack(jsonEntry, allocator);
                    }
                }
            }
#if defined(ENABLE_WASM)
        } else if (object->isWASMMemoryObject()) {
            WASMMemoryObject* wasmMemObj = object->asWASMMemoryObject();
            result["properties"].PushBack(formatJsonProperty(state->context()->staticStrings().buffer, "object", string_format("ArrayBuffer(%d)", wasm_memory_data_size(wasmMemObj->memory())), "arraybuffer", allocator), allocator);
#endif /* defined(ENABLE_WASM) */
        }

        const auto size = containerSize(state, value);
        if (size > m_arrayPreviewListingMaxSize) {
            result.AddMember("overflow", true, allocator);
            if (size > m_arrayListingMaxSize) {
                return result;
            }
        }

        auto* properties = new (GC) PropertyNameValueMap();
        addObjectProperties(state, properties, object, true, m_arrayPreviewListingMaxSize);

        for (auto property : *properties) {
            auto propertyItem = rapidjson::Value(rapidjson::kObjectType);
            propertyItem.AddMember("name", stringToRapidjsonValue(property.first.string()->toUTF8StringData().data(), allocator), allocator);
            propertyItem.AddMember("type", stringToRapidjsonValue(generateDescription(state, property.second).type, allocator), allocator);

            std::string valueString;
            if (property.second.isSymbol()) {
                valueString = property.second.asSymbol()->symbolDescriptiveString()->toUTF8StringData().data();
            } else if (property.second.isObject()) {
                valueString = "{...}";
            } else {
                valueString = property.second.toStringWithoutException(*state)->toUTF8StringData().data();
            }
            propertyItem.AddMember("value", stringToRapidjsonValue(valueString, allocator), allocator);
            result["properties"].PushBack(propertyItem, allocator);
        }
    }

    return result;
}

rapidjson::Value DebuggerDevtools::jsValueToJsonValue(ExecutionState* state, const Value& value, rapidjson::MemoryPoolAllocator<>& allocator)
{
    rapidjson::Value result;

    if (value.isArrayObject()) {
        ArrayObject* arrayObj = value.asArrayObject();
        result = rapidjson::Value(rapidjson::kArrayType);

        for (size_t i = 0; i < arrayObj->length(*state); i++) {
            auto indexName = String::fromUint32(i);
            Value v;
            ObjectGetResult getResult = arrayObj->get(*state, ObjectPropertyName(*state, indexName), v);
            Value item = getResult.value(*state, v);
            result.PushBack(jsValueToJsonValue(state, item, allocator), allocator);
        }
    } else if (value.isString()) {
        result = stringToRapidjsonValue(value.asString()->toUTF8StringData().data(), allocator);
    } else if (value.isNumber()) {
        result = rapidjson::Value(rapidjson::kNumberType);
        if (value.isInteger(*state)) {
            result.SetInt(value.asInt32());
        } else {
            result.SetDouble(value.asDouble());
        }
    } else if (value.isBoolean()) {
        if (value.isTrue()) {
            result = rapidjson::Value(rapidjson::kTrueType);
        } else {
            result = rapidjson::Value(rapidjson::kFalseType);
        }
    } else if (value.isNull()) {
        result = rapidjson::Value(rapidjson::kNullType);
    } else if (value.isUndefined()) {
        result = rapidjson::Value("undefined");
    } else {
        result = rapidjson::Value(rapidjson::kObjectType);
        auto* properties = new (GC) PropertyNameValueMap();
        addObjectProperties(state, properties, value.asObject());

        for (auto property : *properties) {
            auto propertyName = stringToRapidjsonValue(property.first.string()->toUTF8StringData().data(), allocator);
            result.AddMember(propertyName, jsValueToJsonValue(state, property.second, allocator), allocator);
        }
    }

    return result;
}

uint32_t DebuggerDevtools::extractObjectProperties(ExecutionState* state, const Value& value, bool sendIndexedProperties)
{
    ASSERT(value.isObject() || isErrorObject(value));

    auto* properties = new (GC) PropertyNameValueMap();
    auto* internalProperties = new (GC) PropertyNameValueMap();

    if (isErrorObject(value)) {
        ErrorObject* errorObject = value.asPointerValue()->asErrorObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), errorObject->getPrototype(*state)));

        StringBuilder stackStraceStringBuilder;
        if (errorObject->stackTraceData().hasValue()) {
            StackTraceData* stackTrace = errorObject->stackTraceData().value();
            stackTrace->buildStackTrace(state->context(), stackStraceStringBuilder);
        }
        String* stackStraceString = stackStraceStringBuilder.finalize();

        const ObjectPropertyName propertyName(*state, state->context()->staticStrings().message);
        const Value message = errorObject->getOwnProperty(*state, propertyName).value(*state, value);
        properties->insert(std::make_pair(state->context()->staticStrings().message, message));
        properties->insert(std::make_pair(state->context()->staticStrings().stack, Value(stackStraceString)));
    } else {
        // Do not add properties if its a container and its size is bigger than `arrayListingMaxSize` (Devtools sets the listing threshold at 100)
        // Devtools will request them as ranges using `Runtime.callFunctionOn`
        if (containerSize(state, value) <= m_arrayListingMaxSize) {
            addObjectProperties(state, properties, value.asObject(), sendIndexedProperties);
        }
    }

    Object* object = value.asObject();
    if (object->isRegExpObject()) {
        RegExpObject* regExpObj = object->asRegExpObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), regExpObj->getPrototype(*state)));

        const uint32_t regexOptions = regExpObj->getOptions(*state);

        properties->insert(std::make_pair(state->context()->staticStrings().hasIndices, Value(((regexOptions & RegExpObject::Option::HasIndices) > 0))));
        properties->insert(std::make_pair(state->context()->staticStrings().global, Value(((regexOptions & RegExpObject::Option::Global) > 0))));
        properties->insert(std::make_pair(state->context()->staticStrings().ignoreCase, Value(((regexOptions & RegExpObject::Option::IgnoreCase) > 0))));
        properties->insert(std::make_pair(state->context()->staticStrings().multiline, Value(((regexOptions & RegExpObject::Option::MultiLine) > 0))));
        properties->insert(std::make_pair(state->context()->staticStrings().dotAll, Value(((regexOptions & RegExpObject::Option::DotAll) > 0))));
        properties->insert(std::make_pair(state->context()->staticStrings().unicode, Value(((regexOptions & RegExpObject::Option::Unicode) > 0))));
        properties->insert(std::make_pair(state->context()->staticStrings().unicodeSets, Value(((regexOptions & RegExpObject::Option::UnicodeSets) > 0))));
        properties->insert(std::make_pair(state->context()->staticStrings().sticky, Value(((regexOptions & RegExpObject::Option::Sticky) > 0))));

        properties->insert(std::make_pair(state->context()->staticStrings().flags, RegExpObject::computeRegExpOptionString(*state, regExpObj)));
        properties->insert(std::make_pair(state->context()->staticStrings().source, regExpObj->source()));
        properties->insert(std::make_pair(state->context()->staticStrings().lastIndex, regExpObj->lastIndex()));

    } else if (object->isMapObject()) {
        MapObject* mapObj = object->asMapObject();

        properties->insert(std::make_pair(state->context()->staticStrings().size, Value(mapObj->size())));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), mapObj->getPrototype(*state)));

        if (sendIndexedProperties) {
            auto* entries = new ArrayObject(*state, Object::PrototypeIsNull);
            uint32_t idx = 0;
            for (const auto& entry_pair : mapObj->storage()) {
                if (!entry_pair.first.isEmpty()) {
                    auto* entryObj = new Object(*state, Object::PrototypeIsNull);
                    entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().lazyDebuggerKey()), ObjectPropertyDescriptor(entry_pair.first.toValue<false>()));
                    entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().value), ObjectPropertyDescriptor(entry_pair.second.toValue<false>()));

                    entries->defineOwnProperty(*state, ObjectPropertyName(*state, idx), ObjectPropertyDescriptor(Value(entryObj)));
                    ++idx;
                }
            }
            internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionEntries(), Value(entries)));
        }

    } else if (object->isWeakMapObject()) {
        WeakMapObject* mapObj = object->asWeakMapObject();

        properties->insert(std::make_pair(state->context()->staticStrings().size, Value(mapObj->storage().size())));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), mapObj->getPrototype(*state)));

        if (sendIndexedProperties) {
            auto* entries = new ArrayObject(*state, Object::PrototypeIsNull);
            uint32_t idx = 0;
            for (const auto& entry : mapObj->storage()) {
                if (entry->key.hasValue()) {
                    auto* entryObj = new Object(*state, Object::PrototypeIsNull);
                    entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().lazyDebuggerKey()), ObjectPropertyDescriptor(entry->key.value()));
                    entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().value), ObjectPropertyDescriptor(entry->data.toValue<false>()));

                    entries->defineOwnProperty(*state, ObjectPropertyName(*state, idx), ObjectPropertyDescriptor(Value(entryObj)));
                } else {
                    ESCARGOT_LOG_ERROR("Warning: WeakMap key at index %d has no value!", idx);
                }
                ++idx;
            }
            internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionEntries(), Value(entries)));
        }

    } else if (object->isSetObject()) {
        SetObject* setObj = object->asSetObject();

        properties->insert(std::make_pair(state->context()->staticStrings().size, Value(setObj->size())));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), setObj->getPrototype(*state)));

        if (sendIndexedProperties) {
            auto* entries = new ArrayObject(*state, Object::PrototypeIsNull);
            uint32_t idx = 0;
            for (const auto& entry : setObj->storage()) {
                auto* entryObj = new Object(*state, Object::PrototypeIsNull);
                entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().value), ObjectPropertyDescriptor(entry.toValue<false>()));

                entries->defineOwnProperty(*state, ObjectPropertyName(*state, idx), ObjectPropertyDescriptor(Value(entryObj)));
                ++idx;
            }
            internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionEntries(), Value(entries)));
        }

    } else if (object->isWeakSetObject()) {
        WeakSetObject* setObj = object->asWeakSetObject();

        properties->insert(std::make_pair(state->context()->staticStrings().size, Value(setObj->storage().size())));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), setObj->getPrototype(*state)));

        if (sendIndexedProperties) {
            auto* entries = new ArrayObject(*state, Object::PrototypeIsNull);
            uint32_t idx = 0;
            for (const auto& entry : setObj->storage()) {
                if (entry->key.hasValue()) {
                    auto* entryObj = new Object(*state, Object::PrototypeIsNull);
                    entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().value), ObjectPropertyDescriptor(entry->key.value()));

                    entries->defineOwnProperty(*state, ObjectPropertyName(*state, idx), ObjectPropertyDescriptor(Value(entryObj)));
                } else {
                    ESCARGOT_LOG_ERROR("Warning: WeakSet entry at index %d has no value!", idx);
                }
                ++idx;
            }
            internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionEntries(), Value(entries)));
        }

    } else if (object->isArrayBufferObject()) {
        ArrayBufferObject* arrayBufObj = object->asArrayBufferObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), arrayBufObj->getPrototype(*state)));

        properties->insert(std::make_pair(state->context()->staticStrings().byteLength, Value(arrayBufObj->byteLength())));
        properties->insert(std::make_pair(state->context()->staticStrings().detached, Value(arrayBufObj->isDetachedBuffer())));
        properties->insert(std::make_pair(state->context()->staticStrings().maxByteLength, Value((arrayBufObj->backingStore()->isResizable() ? arrayBufObj->maxByteLength() : arrayBufObj->byteLength()))));
        properties->insert(std::make_pair(state->context()->staticStrings().resizable, Value(arrayBufObj->isResizableArrayBuffer())));

#define PREVIEW_ARRAY(typeArrayType)                                                                                                                       \
    auto* previewObj##typeArrayType = new TypedArrayObject(*state, TypedArrayType::typeArrayType);                                                         \
    previewObj##typeArrayType->setBuffer(arrayBufObj, 0, arrayBufObj->byteLength(), arrayBufObj->byteLength() / previewObj##typeArrayType->elementSize()); \
    internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSection##typeArrayType##Array(), previewObj##typeArrayType->asObject()));

        PREVIEW_ARRAY(Int8);
        PREVIEW_ARRAY(Uint8);
        PREVIEW_ARRAY(Int16);
        PREVIEW_ARRAY(Int32);
#undef PREVIEW_ARRAY

        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionArrayBufferByteLength(), arrayBufObj->byteLength()));

    } else if (object->isTypedArrayObject()) {
        TypedArrayObject* typedArrayObj = object->asTypedArrayObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), typedArrayObj->getPrototype(*state)));

        const uint64_t length = typedArrayObj->length(*state);
        if (sendIndexedProperties && length < m_arrayListingMaxSize) {
            for (size_t i = 0; i < length; ++i) {
                auto indexName = String::fromUint32(i);
                Value v;
                ObjectGetResult getResult = typedArrayObj->get(*state, ObjectPropertyName(*state, indexName), v);
                properties->insert(std::make_pair(AtomicString(*state, indexName), getResult.value(*state, v)));
            }
        }
        properties->insert(std::make_pair(state->context()->staticStrings().buffer, typedArrayObj->buffer()));
        properties->insert(std::make_pair(state->context()->staticStrings().byteLength, Value(typedArrayObj->byteLength())));
        properties->insert(std::make_pair(state->context()->staticStrings().byteOffset, Value(typedArrayObj->byteOffset())));
        properties->insert(std::make_pair(state->context()->staticStrings().length, Value(length)));

    } else if (object->isDataViewObject()) {
        DataViewObject* dataViewObj = object->asDataViewObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), dataViewObj->getPrototype(*state)));

        properties->insert(std::make_pair(state->context()->staticStrings().buffer, dataViewObj->buffer()));
        properties->insert(std::make_pair(state->context()->staticStrings().byteLength, Value(dataViewObj->byteLength())));
        properties->insert(std::make_pair(state->context()->staticStrings().byteOffset, Value(dataViewObj->byteOffset())));

    } else if (object->isProxyObject()) {
        ProxyObject* proxyObj = object->asProxyObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), proxyObj->getPrototype(*state)));

        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionHandler(), proxyObj->handler()));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionTarget(), proxyObj->target()));

    } else if (object->isPromiseObject()) {
        PromiseObject* promiseObj = object->asPromiseObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), promiseObj->getPrototype(*state)));

        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPromiseState(), toStateString(state, promiseObj).string()));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPromiseResult(), promiseObj->promiseResult()));

    } else if (object->isGeneratorObject()) {
        GeneratorObject* generatorObj = object->asGeneratorObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), generatorObj->getPrototype(*state)));

        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionGeneratorState(), toStateString(state, generatorObj).string()));

    } else if (object->isDateObject()) {
        DateObject* dateObj = object->asDateObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), dateObj->getPrototype(*state)));

    } else if (object->isMapIteratorObject()) {
        MapIteratorObject* mapIterObj = object->asIteratorObject()->asMapIteratorObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), mapIterObj->getPrototype(*state)));

        if (sendIndexedProperties) {
            auto* entries = new ArrayObject(*state, Object::PrototypeIsNull);
            if (mapIterObj->map().hasValue()) {
                for (size_t idx = mapIterObj->iteratorIndex(); idx < mapIterObj->map()->storage().size(); ++idx) {
                    const auto& entry_pair = mapIterObj->map()->storage()[idx];
                    if (!entry_pair.first.isEmpty()) {
                        auto* entryObj = new Object(*state, Object::PrototypeIsNull);
                        if (mapIterObj->type() == MapIteratorObject::TypeKey || mapIterObj->type() == MapIteratorObject::TypeKeyValue) {
                            entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().lazyDebuggerKey()), ObjectPropertyDescriptor(entry_pair.first.toValue<false>()));
                        }
                        if (mapIterObj->type() == MapIteratorObject::TypeValue || mapIterObj->type() == MapIteratorObject::TypeKeyValue) {
                            entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().value), ObjectPropertyDescriptor(entry_pair.second.toValue<false>()));
                        }

                        entries->defineOwnProperty(*state, ObjectPropertyName(*state, idx), ObjectPropertyDescriptor(Value(entryObj)));
                    }
                }
            }
            internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionEntries(), Value(entries)));
        }
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerIteratorHasMore(), Value(mapIterObj->map().hasValue() ? mapIterObj->iteratorIndex() < mapIterObj->map()->size() : false)));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerIteratorIndex(), Value(mapIterObj->iteratorIndex())));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerIteratorKind(), iteratorTypeToString<MapIteratorObject::Type>(state, mapIterObj->type()).string()));

    } else if (object->isSetIteratorObject()) {
        SetIteratorObject* setIterObj = object->asIteratorObject()->asSetIteratorObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), setIterObj->getPrototype(*state)));

        if (sendIndexedProperties) {
            auto* entries = new ArrayObject(*state, Object::PrototypeIsNull);
            if (setIterObj->set().hasValue()) {
                for (size_t idx = setIterObj->iteratorIndex(); idx < setIterObj->set()->storage().size(); ++idx) {
                    const auto& entry = setIterObj->set()->storage()[idx];
                    if (!entry.isEmpty()) {
                        auto* entryObj = new Object(*state, Object::PrototypeIsNull);
                        if (setIterObj->type() == SetIteratorObject::TypeValue || setIterObj->type() == SetIteratorObject::TypeKeyValue) {
                            entryObj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().value), ObjectPropertyDescriptor(entry.toValue<false>()));
                        }

                        entries->defineOwnProperty(*state, ObjectPropertyName(*state, idx), ObjectPropertyDescriptor(Value(entryObj)));
                    }
                }
            }
            internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionEntries(), Value(entries)));
        }
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerIteratorHasMore(), Value(setIterObj->set().hasValue() ? setIterObj->iteratorIndex() < setIterObj->set()->size() : false)));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerIteratorIndex(), Value(setIterObj->iteratorIndex())));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerIteratorKind(), iteratorTypeToString<SetIteratorObject::Type>(state, setIterObj->type()).string()));

#if defined(ENABLE_WASM)
    } else if (object->isWASMMemoryObject()) {
        WASMMemoryObject* wasmMemObj = object->asWASMMemoryObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), wasmMemObj->getPrototype(*state)));

        ArrayBuffer* memBuffer = wasmMemObj->buffer();
        if (memBuffer->backingStore().hasValue()) {
            auto* arrayBufObj = new ArrayBufferObject(*state);
            arrayBufObj->attachBuffer(memBuffer->backingStore().value());
            properties->insert(std::make_pair(state->context()->staticStrings().buffer, arrayBufObj->asObject()));
        }
    } else if (object->isWASMModuleObject()) {
        WASMModuleObject* wasmModuleObj = object->asWASMModuleObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), wasmModuleObj->getPrototype(*state)));

        Value argv[1] = { wasmModuleObj };
        auto exports = builtinWASMModuleExports(*state, Value(), 1, argv, nullptr);
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionExports(), exports));

        auto imports = builtinWASMModuleImports(*state, Value(), 1, argv, nullptr);
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionImports(), imports));

    } else if (object->isWASMInstanceObject()) {
        WASMInstanceObject* wasmInstObj = object->asWASMInstanceObject();
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), wasmInstObj->getPrototype(*state)));

        auto* exports = new (GC) PropertyNameValueMap();
        addObjectProperties(state, exports, wasmInstObj->exports());

        auto* fullExports = new Object(*state, Object::PrototypeIsNull);
        auto* globals = new Object(*state, Object::PrototypeIsNull);
        auto* functions = new Object(*state, Object::PrototypeIsNull);
        auto* memories = new Object(*state, Object::PrototypeIsNull);

        for (const auto item : *exports) {
            const auto nameStr = string_format("$%s", item.first.string()->toUTF8StringData().data());
            const auto name = AtomicString(*state, nameStr.c_str(), nameStr.length());
            const Value exportValue = item.second;

            if (exportValue.isObject() && exportValue.asObject()->isWASMGlobalObject()) {
                wasm_val_t globalVal;
                wasm_global_get(exportValue.asObject()->asWASMGlobalObject()->global(), &globalVal);

                auto* obj = new Object(*state, Object::PrototypeIsNull);
                obj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().lazyDebuggerType()), ObjectPropertyDescriptor(wasmValTypeToTypeName(state, globalVal.kind).string()));
                obj->defineOwnProperty(*state, ObjectPropertyName(state->context()->staticStrings().value), ObjectPropertyDescriptor(wasmValToValue(globalVal)));

                globals->defineOwnProperty(*state, ObjectPropertyName(name), ObjectPropertyDescriptor(obj));
                fullExports->defineOwnProperty(*state, ObjectPropertyName(name), ObjectPropertyDescriptor(obj));

            } else if (exportValue.isObject() && exportValue.asObject()->isFunctionObject()) {
                FunctionObject* funcObj = exportValue.asObject()->asFunctionObject();

                functions->defineOwnProperty(*state, ObjectPropertyName(name), ObjectPropertyDescriptor(funcObj));
                fullExports->defineOwnProperty(*state, ObjectPropertyName(name), ObjectPropertyDescriptor(funcObj));
            } else if (exportValue.isObject() && exportValue.asObject()->isWASMMemoryObject()) {
                WASMMemoryObject* memObj = exportValue.asObject()->asWASMMemoryObject();

                memories->defineOwnProperty(*state, ObjectPropertyName(name), ObjectPropertyDescriptor(memObj));
                fullExports->defineOwnProperty(*state, ObjectPropertyName(name), ObjectPropertyDescriptor(memObj));
            }
        }

        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionExports(), fullExports));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionFunctions(), functions));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionGlobals(), globals));
        internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionMemories(), memories));
#endif /* defined(ENABLE_WASM) */
    } else {
        if (object->getPrototype(*state) != Value(Value::Null)) {
            internalProperties->insert(std::make_pair(state->context()->staticStrings().lazyDebuggerSectionPrototype(), object->getPrototype(*state)));
        }
    }
    return registerObject(DebuggerObject(PropertyMaps(object, properties, internalProperties)));
}

rapidjson::Value DebuggerDevtools::jsValueToJsonValueObj(ExecutionState* state, const Value& value, const bool sendIndexedProperties, rapidjson::MemoryPoolAllocator<>& allocator)
{
    auto result = rapidjson::Value(rapidjson::kObjectType);

    const ObjectDescription description = generateDescription(state, value);

    result.AddMember("type", stringToRapidjsonValue(description.type, allocator), allocator);
    if (value.isUndefined()) {
        return result;
    }
    if (value.isObject() || value.isNull()) {
        if (!description.subType.empty()) {
            result.AddMember("subtype", stringToRapidjsonValue(description.subType, allocator), allocator);
        }
        if (value.isNull()) {
            result.AddMember("value", rapidjson::Value(rapidjson::kNullType), allocator);
            return result;
        }
        std::string classNameStr;
        if (value.asObject()->isIteratorObject()) {
            classNameStr = description.description;
        } else {
            classNameStr = value.asObject()->constructorName(*state)->toUTF8StringData().data();
        }
        result.AddMember("className", stringToRapidjsonValue(classNameStr, allocator), allocator);
        result.AddMember("preview", generatePreview(state, value, description, allocator), allocator);
    }
    result.AddMember("value", stringToRapidjsonValue(description.description, allocator), allocator);
    result.AddMember("description", stringToRapidjsonValue(description.description, allocator), allocator); // string representation of the object

    if (value.isObject() || isErrorObject(value)) {
        result.AddMember("objectId", stringToRapidjsonValue(string_format("%d", registerObject(DebuggerObject(value))), allocator), allocator);
    }

    return result;
}

bool DebuggerDevtools::sendMessage(const std::string& msg, const size_t length)
{
    if (UNLIKELY(!m_networkEnabled || !m_debuggerEnabled || !m_runtimeEnabled)) {
        m_pendingMessages.emplace_back(msg);
        return true;
    }

    const bool result = send(0, msg.c_str(), length == static_cast<size_t>(-1) ? msg.length() : length);
    if (result) {
        if (m_verboseLogging) {
            ESCARGOT_LOG_INFO("Escargot -> Devtools: %s", msg.c_str());
        }
    } else {
        ESCARGOT_LOG_ERROR("Error sending message!");
    }
    return result;
}

bool DebuggerDevtools::sendJSONDocument(const rapidjson::Document& document)
{
    rapidjson::StringBuffer sb;
    rapidjson::Writer<rapidjson::StringBuffer> writer(sb);
    document.Accept(writer);
    const char* jsonReplyString = sb.GetString();

    return sendMessage(jsonReplyString);
}

void DebuggerDevtools::init(const char* options, Context* context)
{
    const char* msg = "{\"method\":\"Runtime.executionContextCreated\",\"params\":{"
                      "\"context\":{"
                      "\"id\":1,"
                      "\"origin\":\"\","
                      "\"name\":\"escargot\","
                      "\"auxData\":{\"isDefault\":true}"
                      "}"
                      "}}";

    sendMessage(msg);
}

bool DebuggerDevtools::skipSourceCode(String* srcName) const
{
    if (m_verboseLogging) {
        ESCARGOT_LOG_INFO("Implement this: DebuggerDevtools::skipSourceCode");
    }
    return false;
}

uint8_t DebuggerDevtools::registerScript(String* source, String* srcName)
{
    std::string url(srcName->toUTF8StringData().data(), srcName->toUTF8StringData().size());
    const auto it = m_scriptIdByUrl.find(url);
    if (it != m_scriptIdByUrl.end()) {
        return it->second;
    }

    uint8_t newId = m_nextScriptId++;

    m_scriptsById.emplace(newId, ScriptInfo{ newId, srcName, source });
    m_scriptIdByUrl.emplace(url, newId);

    return newId;
}

static void computeEndLocation(const char* src, size_t length, uint32_t& endLine, uint32_t& endColumn)
{
    for (size_t i = 0; i < length; i++) {
        if (src[i] == '\n') {
            endLine++;
            endColumn = 0;
        } else {
            endColumn++;
        }
    }
}

void DebuggerDevtools::parseCompleted(String* source, String* srcName, const size_t originLineOffset, String* error)
{
    if (!enabled() || m_stopState == ESCARGOT_DEBUGGER_IN_EVAL_MODE || m_silentEvals) {
        return;
    }

    const uint8_t scriptId = registerScript(source, srcName);
    std::set<BreakpointByteCodeLocation, decltype(compareBreakpointLocations)*> breakpointLocationsSet(compareBreakpointLocations);
    m_breakpointInfo.emplace(scriptId, breakpointLocationsSet);

    const size_t breakpointLocationsSize = m_breakpointLocationsVector.size();

    if (originLineOffset > 0) {
        for (size_t i = 0; i < breakpointLocationsSize; i++) {
            // adjust line offset for manipulated source code
            // inserted breakpoint's line info should be bigger than `originLineOffset`
            BreakpointLocationVector& locationVector = m_breakpointLocationsVector[i]->breakpointLocations;
            for (auto& j : locationVector) {
                ASSERT(j.line > originLineOffset);
                j.line -= originLineOffset;
            }
        }
    }

    for (size_t i = 0; i < breakpointLocationsSize; i++) {
        /* function bytecode information */
        auto* codeBlock = reinterpret_cast<InterpretedCodeBlock*>(m_breakpointLocationsVector[i]->weakCodeRef);
        uint8_t* byteCodeStart = codeBlock->byteCodeBlock()->m_code.data();

        /* save breakpoint locations. */
        BreakpointLocationVector breakpointLocations = m_breakpointLocationsVector[i]->breakpointLocations;
        for (auto& breakpointLocation : breakpointLocations) {
            auto b = BreakpointByteCodeLocation(breakpointLocation.line, reinterpret_cast<ByteCode*>(byteCodeStart + breakpointLocation.offset));
            b.byteCode->m_loc.line = breakpointLocation.line;
            m_breakpointInfo[scriptId].insert(b);
        }
    }

    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("method", "Debugger.scriptParsed", reply.GetAllocator());
    reply.AddMember("params", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());

    reply["params"].AddMember("scriptId", stringToRapidjsonValue(string_format("%d", scriptId), reply.GetAllocator()), reply.GetAllocator());

    const std::string url(srcName->toUTF8StringData().data(), srcName->toUTF8StringData().size());
    reply["params"].AddMember("url", stringToRapidjsonValue(url, reply.GetAllocator()), reply.GetAllocator());

    reply["params"].AddMember("startLine", 0, reply.GetAllocator());
    reply["params"].AddMember("startColumn", 0, reply.GetAllocator());

    uint32_t endLine = 0;
    uint32_t endColumn = 0;
    computeEndLocation(source->toUTF8StringData().data(), source->toUTF8StringData().length(), endLine, endColumn);
    reply["params"].AddMember("endLine", endLine, reply.GetAllocator());
    reply["params"].AddMember("endColumn", endColumn, reply.GetAllocator());

    reply["params"].AddMember("executionContextId", 1, reply.GetAllocator());

    sendJSONDocument(reply);
}

void DebuggerDevtools::sendPausedEvent(ByteCodeBlock* byteCodeBlock, const uint32_t offset, ExecutionState* state, StopReason stopReason, const Value* exceptionValue)
{
    if (m_processingPauseEvent) {
        return;
    }
    m_processingPauseEvent = true;
    const auto* stopByteCode = reinterpret_cast<ByteCode*>(byteCodeBlock->m_code.data() + offset);
    const std::string stopFilename = byteCodeBlock->codeBlock()->script()->srcName()->toUTF8StringData().data();
    const uint64_t stopLine = stopByteCode->m_loc.line - 1; // chrome starts line indexes at 0
    const uint64_t stopColumn = stopByteCode->m_loc.column - 1; // chrome starts column indexes at 0

    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("method", "Debugger.paused", reply.GetAllocator());
    reply.AddMember("params", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());
    reply["params"].AddMember("callFrames", rapidjson::Value(rapidjson::kArrayType), reply.GetAllocator());
    reply["params"].AddMember("hitBreakpoints", rapidjson::Value(rapidjson::kArrayType), reply.GetAllocator());

    StackTraceDataOnStackVector stackTraceDataVector;
    SandBox::createStackTrace(stackTraceDataVector, *state, true);


    std::string reason;
    switch (stopReason) {
    case BREAK_ON_START:
        reason = "Break on start";
        break;
    case BREAKPOINT:
        reason = "Breakpoint";
        break;
    case EXCEPTION:
        reason = "exception";
        break;
    }

    if (stopReason == BREAK_ON_START || stopReason == BREAKPOINT) {
        reply["params"]["hitBreakpoints"].PushBack(stringToRapidjsonValue(string_format("%s:%lu:%lu", stopFilename.c_str(), stopLine, stopColumn), reply.GetAllocator()), reply.GetAllocator());
    }
    reply["params"].AddMember("reason", stringToRapidjsonValue(reason, reply.GetAllocator()), reply.GetAllocator());

    if (stopReason == EXCEPTION) {
        ASSERT(exceptionValue != nullptr);
        bool isError = isErrorObject(*exceptionValue);
        Value exception;
        if (isError) {
            ErrorObject* errorObject = exceptionValue->asPointerValue()->asErrorObject();
            if (!errorObject->stackTraceData().hasValue()) {
                errorObject->setStackTraceData(StackTraceData::create(stackTraceDataVector));
            }
            exception = Value(exceptionValue->asPointerValue()->asErrorObject());
        } else {
            exception = *exceptionValue;
        }
        reply["params"].AddMember("data", jsValueToJsonValueObj(state, exception, false, reply.GetAllocator()), reply.GetAllocator());
        reply["params"]["data"].AddMember("uncaught", false, reply.GetAllocator()); // we can't tell is a given error will be caught or not
        if (isError) {
            reply["params"]["data"].AddMember("subtype", "error", reply.GetAllocator());
        }
    }

    ByteCodeLOCDataMap locMap;
    bool first = true;

    for (auto stackTraceData : stackTraceDataVector) {
        if (reinterpret_cast<size_t>(stackTraceData.loc.actualCodeBlock) == SIZE_MAX) {
            continue;
        }

        const std::string currentFunctionNameStr = stackTraceData.functionName->toUTF8StringData().data();
        const uint8_t scripId = m_scriptIdByUrl[stackTraceData.srcName->toUTF8StringData().data()];

        uint64_t line, column;
        ByteCodeBlock* stackTraceByteCodeBlock = stackTraceData.loc.actualCodeBlock;

        if (stackTraceData.loc.index == SIZE_MAX) {
            size_t byteCodePosition = stackTraceData.loc.byteCodePosition;

            ByteCodeLOCData* locData;
            auto iterMap = locMap.find(stackTraceByteCodeBlock);
            if (iterMap == locMap.end()) {
                locData = new ByteCodeLOCData();
                locMap.insert(std::make_pair(stackTraceByteCodeBlock, locData));
            } else {
                locData = iterMap->second;
            }

            ExtendedNodeLOC loc = stackTraceByteCodeBlock->computeNodeLOCFromByteCode(state->context(), byteCodePosition, stackTraceByteCodeBlock->m_codeBlock, locData);
            line = loc.line - 1; // chrome starts line indexes at 0
            column = loc.column - 1; // chrome starts column indexes at 0
        } else {
            line = stackTraceData.loc.line - 1; // chrome starts line indexes at 0
            column = stackTraceData.loc.column - 1; // chrome starts column indexes at 0
        }

        rapidjson::Value callFrameObject(rapidjson::kObjectType);

        callFrameObject.AddMember("callFrameId", stringToRapidjsonValue(string_format("%d", m_nextCallFrameId++), reply.GetAllocator()), reply.GetAllocator());
        callFrameObject.AddMember("functionName", stringToRapidjsonValue(currentFunctionNameStr, reply.GetAllocator()), reply.GetAllocator());
        callFrameObject.AddMember("location", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());
        callFrameObject["location"].AddMember("scriptId", stringToRapidjsonValue(string_format("%d", scripId), reply.GetAllocator()), reply.GetAllocator());
        callFrameObject["location"].AddMember("lineNumber", line, reply.GetAllocator());
        callFrameObject["location"].AddMember("columnNumber", column, reply.GetAllocator());
        callFrameObject.AddMember("scopeChain", rapidjson::Value(rapidjson::kArrayType), reply.GetAllocator());
        callFrameObject.AddMember("canBeRestarted", false, reply.GetAllocator());

        auto* blockValues = new (GC) PropertyNameValueMap();
        auto* localValues = new (GC) PropertyNameValueMap();
        auto* globalValues = new (GC) PropertyNameValueMap();
        auto* moduleValues = new (GC) PropertyNameValueMap();

        LexicalEnvironment* lexEnv;
        if (first) {
            lexEnv = state->lexicalEnvironment();
            first = false;
        } else {
            lexEnv = stackTraceData.lexicalEnvironment;
        }
        while (lexEnv) {
            EnvironmentRecord* envRecord = lexEnv->record();

            if (envRecord->isGlobalEnvironmentRecord()) {
                GlobalEnvironmentRecord* global = envRecord->asGlobalEnvironmentRecord();

                addRecordProperties(stackTraceData.executionState, globalValues, *global->m_globalDeclarativeRecord, envRecord);
                addObjectProperties(stackTraceData.executionState, globalValues, global->m_globalObject);
            } else if (envRecord->isDeclarativeEnvironmentRecord()) {
                DeclarativeEnvironmentRecord* declarativeRecord = envRecord->asDeclarativeEnvironmentRecord();
                if (declarativeRecord->isFunctionEnvironmentRecord()) {
                    IdentifierRecordVector* identifierRecordVector = declarativeRecord->asFunctionEnvironmentRecord()->getRecordVector();

                    if (identifierRecordVector != nullptr) {
                        addRecordProperties(stackTraceData.executionState, localValues, *identifierRecordVector, envRecord);
                    }
                } else if (envRecord->isModuleEnvironmentRecord()) {
                    addRecordProperties(stackTraceData.executionState, moduleValues, envRecord->asModuleEnvironmentRecord()->moduleBindings(), envRecord->asModuleEnvironmentRecord());
                } else if (declarativeRecord->isDeclarativeEnvironmentRecordNotIndexed()) {
                    DeclarativeEnvironmentRecordNotIndexed* record = declarativeRecord->asDeclarativeEnvironmentRecordNotIndexed();
                    addRecordProperties(stackTraceData.executionState, localValues, record->m_recordVector, envRecord);
                }
            } else if (envRecord->isObjectEnvironmentRecord()) {
                addObjectProperties(stackTraceData.executionState, blockValues, envRecord->asObjectEnvironmentRecord()->bindingObject());
            }

            lexEnv = lexEnv->outerEnvironment();
        }

        typedef std::pair<PropertyNameValueMap*, std::string> TypedPropertyDataMap;
        for (const auto& typedValueMap : {
                 // Possible scope types: [ "global", "local", "with", "closure", "catch", "block", "script", "eval", "module", "wasm-expression-stack" ]
                 TypedPropertyDataMap(blockValues, "block"),
                 TypedPropertyDataMap(localValues, "local"),
                 TypedPropertyDataMap(globalValues, "global"),
                 TypedPropertyDataMap(moduleValues, "module") }) {
            if (typedValueMap.first->empty()) {
                continue;
            }
            rapidjson::Value scopeChain(rapidjson::kObjectType);
            scopeChain.AddMember("object", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());

            scopeChain["object"].AddMember("type", stringToRapidjsonValue("object", reply.GetAllocator()), reply.GetAllocator());
            scopeChain["object"].AddMember("objectId", stringToRapidjsonValue(string_format("%d", registerObject(DebuggerObject(*typedValueMap.first))), reply.GetAllocator()), reply.GetAllocator());
            scopeChain.AddMember("type", stringToRapidjsonValue(typedValueMap.second, reply.GetAllocator()), reply.GetAllocator());
            callFrameObject["scopeChain"].PushBack(scopeChain, reply.GetAllocator());
        }

        reply["params"]["callFrames"].PushBack(callFrameObject, reply.GetAllocator());
    }

    sendJSONDocument(reply);
    m_processingPauseEvent = false;
}

bool DebuggerDevtools::stopAtBreakpoint(ByteCodeBlock* byteCodeBlock, const uint32_t offset, ExecutionState* state)
{
    if (m_stopState == ESCARGOT_DEBUGGER_IN_EVAL_MODE) {
        m_delay--;
        if (m_delay == 0) {
            processEvents(state, byteCodeBlock);
            m_delay = ESCARGOT_DEBUGGER_MESSAGE_PROCESS_DELAY;
        }
        return false;
    }

    sendPausedEvent(byteCodeBlock, offset, state, (m_startBreakpoint ? BREAK_ON_START : BREAKPOINT));

    if (m_startBreakpoint) {
        m_startBreakpoint = false;
    }

    if (!enabled()) {
        return false;
    }

    ASSERT(m_activeObjects.empty());
    m_stopState = ESCARGOT_DEBUGGER_IN_WAIT_MODE;

    while (processEvents(state, byteCodeBlock))
        ;

    m_activeObjects.clear();
    m_delay = ESCARGOT_DEBUGGER_MESSAGE_PROCESS_DELAY;

    return false;
}

bool DebuggerDevtools::stopAtException(ByteCodeBlock* byteCodeBlock, const uint32_t offset, ExecutionState* state, const Value* exceptionValue)
{
    if (!(m_pauseOnCaughtExceptions || m_pauseOnUnCaughtExceptions)) {
        return false;
    }

    if (m_processingPauseEvent) {
        return false;
    }

    if (!enabled()) {
        return false;
    }

    ASSERT(m_activeObjects.empty());
    m_stopState = ESCARGOT_DEBUGGER_IN_WAIT_MODE;

    m_activeObjects.clear();
    m_delay = ESCARGOT_DEBUGGER_MESSAGE_PROCESS_DELAY;

    sendPausedEvent(byteCodeBlock, offset, state, EXCEPTION, exceptionValue);

    while (processEvents(state, byteCodeBlock))
        ;

    return false;
}

void DebuggerDevtools::byteCodeReleaseNotification(ByteCodeBlock* byteCodeBlock)
{
}

void DebuggerDevtools::exceptionCaught(String* message, SavedStackTraceDataVector& exceptionTrace)
{
}

void DebuggerDevtools::consoleOut(String* output)
{
    rapidjson::Document message;
    message.SetObject();

    message.AddMember("method", "Runtime.consoleAPICalled", message.GetAllocator());
    message.AddMember("params", rapidjson::Value(rapidjson::kObjectType), message.GetAllocator());
    message["params"].AddMember("args", rapidjson::kArrayType, message.GetAllocator());

    auto remoteObject = rapidjson::Value(rapidjson::kObjectType);
    remoteObject.AddMember("type", "string", message.GetAllocator());
    const auto value = std::string(output->toUTF8StringData().data(), output->toUTF8StringData().length());
    remoteObject.AddMember("value", stringToRapidjsonValue(value, message.GetAllocator()), message.GetAllocator());
    message["params"]["args"].PushBack(remoteObject, message.GetAllocator());

    message["params"].AddMember("type", "info", message.GetAllocator());
    message["params"].AddMember("executionContextId", 1, message.GetAllocator());
    message["params"].AddMember("timestamp", 0, message.GetAllocator());

    sendJSONDocument(message);
}

String* DebuggerDevtools::getClientSource(String** sourceName)
{
    return nullptr;
}

bool DebuggerDevtools::getWaitBeforeExitClient()
{
    while (processEvents(nullptr, nullptr))
        ;
    return true;
}

bool DebuggerDevtools::resume(rapidjson::Document& jsonMessage)
{
    if (m_stopState != ESCARGOT_DEBUGGER_IN_WAIT_MODE) {
        return true;
    }

    clearDebuggerObjectLists();
    m_stopState = nullptr;

    replyOK(jsonMessage);
    return false;
}

bool DebuggerDevtools::stepInto(rapidjson::Document& jsonMessage)
{
    if (m_stopState == ESCARGOT_DEBUGGER_IN_EVAL_MODE) {
        return true;
    }

    clearDebuggerObjectLists();
    m_stopState = ESCARGOT_DEBUGGER_ALWAYS_STOP;

    replyOK(jsonMessage);
    return false;
}

bool DebuggerDevtools::stepOver(rapidjson::Document& jsonMessage, ExecutionState* state)
{
    if (m_stopState != ESCARGOT_DEBUGGER_IN_WAIT_MODE) {
        return true;
    }

    clearDebuggerObjectLists();
    m_stopState = state;

    replyOK(jsonMessage);
    return false;
}

bool DebuggerDevtools::stepOut(rapidjson::Document& jsonMessage, ExecutionState* state)
{
    if (m_stopState != ESCARGOT_DEBUGGER_IN_WAIT_MODE) {
        return true;
    }

    clearDebuggerObjectLists();

    const LexicalEnvironment* lexEnv = getFunctionLexEnv(state);

    if (!lexEnv) {
        m_stopState = nullptr;
        return false;
    }

    ExecutionState* stopState = state->parent();

    while (stopState && getFunctionLexEnv(stopState) == lexEnv) {
        stopState = stopState->parent();
    }

    m_stopState = stopState;

    replyOK(jsonMessage);
    return false;
}

bool DebuggerDevtools::pause(rapidjson::Document& jsonMessage)
{
    if (m_stopState == ESCARGOT_DEBUGGER_IN_EVAL_MODE) {
        return true;
    }
    m_stopState = ESCARGOT_DEBUGGER_ALWAYS_STOP;

    replyOK(jsonMessage);
    return false;
}

bool DebuggerDevtools::setSkipAllPauses(rapidjson::Document& jsonMessage, ExecutionState* state)
{
    if (jsonMessage["params"]["skip"].GetBool()) {
        m_stopState = state;
    } else {
        m_stopState = ESCARGOT_DEBUGGER_ALWAYS_STOP;
    }

    replyOK(jsonMessage);
    return false;
}

void DebuggerDevtools::addToRapidjsonContainer(ExecutionState* state, rapidjson::Value& container, const PropertyNameValueMap* propertyNameValueMap, const bool sendIndexedProperties, rapidjson::MemoryPoolAllocator<>& allocator)
{
    if (propertyNameValueMap == nullptr) {
        return;
    }
    for (const auto& property : *propertyNameValueMap) {
        const std::string& propertyName = property.first.string()->toUTF8StringData().data();
        const Value& propertyValue = property.second;

        rapidjson::Value propertyObject(rapidjson::kObjectType);
        propertyObject.SetObject();

        rapidjson::Value propertyNameStringValue = stringToRapidjsonValue(propertyName, allocator);

        propertyObject.AddMember("name", propertyNameStringValue, allocator);
        propertyObject.AddMember("configurable", true, allocator);
        propertyObject.AddMember("enumerable", true, allocator);
        propertyObject.AddMember("symbol", propertyValue.isSymbol(), allocator);

        propertyObject.AddMember("value", jsValueToJsonValueObj(state, propertyValue, sendIndexedProperties, allocator), allocator);

        container.PushBack(propertyObject, allocator);
    }
}

bool DebuggerDevtools::sendProperties(rapidjson::Document& jsonMessage, ExecutionState* state)
{
    bool sendInternalProperties = true;
    bool sendOwnProperties = true;
    bool sendIndexedProperties = true;

    if (jsonMessage["params"].HasMember("accessorPropertiesOnly")) {
        sendInternalProperties = !jsonMessage["params"]["accessorPropertiesOnly"].GetBool();
    }

    if (jsonMessage["params"].HasMember("ownProperties")) {
        sendOwnProperties = jsonMessage["params"]["ownProperties"].GetBool();
    }

    if (jsonMessage["params"].HasMember("nonIndexedPropertiesOnly")) {
        sendIndexedProperties = !jsonMessage["params"]["nonIndexedPropertiesOnly"].GetBool();
    }

    // NOTE: Devtools requests scope, object and internal properties in separate messages
    // NOTE: for the time being all properties (scope, object, and internal) are sent in the same message,
    // NOTE: the other messages are returned blank to prevent values showing multiple times in the UI
    bool sendScopeProperties = sendInternalProperties;

    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("id", jsonMessage["id"].GetInt(), reply.GetAllocator());
    reply.AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());

    std::string objectIdStr = jsonMessage["params"]["objectId"].GetString();
    uint32_t objectId;
    try {
        objectId = stoi(objectIdStr);
    } catch (const std::exception& e) {
        return sendJSONDocument(reply);
    }

    if (objectId < m_objectIdVectorIndexOffset) {
        return sendJSONDocument(reply);
    }

    reply["result"].AddMember("result", rapidjson::Value(rapidjson::kArrayType), reply.GetAllocator());
    const DebuggerObject* debuggerObject = getDebuggerObjectById(objectId);

    if (debuggerObject->type == DebuggerObject::PROPERTIES) {
        addToRapidjsonContainer(state, reply["result"]["result"], debuggerObject->data.asPropertyNameValueMap, sendIndexedProperties, reply.GetAllocator());
    } else {
        if (debuggerObject->type == DebuggerObject::OBJECT) {
            objectId = extractObjectProperties(state, debuggerObject->data.asValue, sendIndexedProperties);
            debuggerObject = getDebuggerObjectById(objectId);
        }
        ASSERT(debuggerObject->type == DebuggerObject::PROCESSED_OBJECT);

        const auto* properties = debuggerObject->data.asPropertyMaps->properties;
        const auto* internalProperties = debuggerObject->data.asPropertyMaps->internalProperties;

        addToRapidjsonContainer(state, reply["result"]["result"], properties, sendIndexedProperties, reply.GetAllocator());

        if (internalProperties != nullptr) {
            reply["result"].AddMember("internalProperties", rapidjson::Value(rapidjson::kArrayType), reply.GetAllocator());
            addToRapidjsonContainer(state, reply["result"]["internalProperties"], internalProperties, sendIndexedProperties, reply.GetAllocator());
        }
    }

    return sendJSONDocument(reply);
}

bool DebuggerDevtools::sendSourceCode(rapidjson::Document& jsonMessage)
{
    const uint32_t scriptId = std::stoi(jsonMessage["params"]["scriptId"].GetString());

    const auto it = m_scriptsById.find(scriptId);
    if (it == m_scriptsById.end()) {
        return false;
    }

    const String* source = it->second.source;

    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("id", jsonMessage["id"].GetUint(), reply.GetAllocator());
    reply.AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());
    reply["result"].AddMember("scriptSource", stringToRapidjsonValue(source->toUTF8StringData().data(), reply.GetAllocator()), reply.GetAllocator());

    return sendJSONDocument(reply);
}

bool DebuggerDevtools::replyOK(rapidjson::Document& jsonMessage)
{
    const std::string jsonReplyString = string_format(R"({"id": %d, "result": {}})",
                                                      jsonMessage["id"].GetInt());

    sendMessage(jsonReplyString, jsonReplyString.length());
    return true;
}

bool DebuggerDevtools::enableNetwork(rapidjson::Document& jsonMessage)
{
    constexpr int maxMessageSize = 65536;
    if (jsonMessage["params"]["maxPostDataSize"].GetInt() > maxMessageSize) {
        ESCARGOT_LOG_INFO("Warning: messages larger than %d are not supported!\n", maxMessageSize);
    }

    this->m_networkEnabled = true;
    return replyOK(jsonMessage);
}

bool DebuggerDevtools::enableDebugger(rapidjson::Document& jsonMessage)
{
    this->m_debuggerEnabled = true;

    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("id", jsonMessage["id"], reply.GetAllocator());
    reply.AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());
    reply["result"].AddMember("debuggerId", stringToRapidjsonValue(string_format("escargot-%d", rand() % 1000000), reply.GetAllocator()), reply.GetAllocator());

    return sendJSONDocument(reply);
}

bool DebuggerDevtools::enableRuntime(rapidjson::Document& jsonMessage)
{
    this->m_runtimeEnabled = true;
    return replyOK(jsonMessage);
}

bool DebuggerDevtools::enableProfiler(rapidjson::Document& jsonMessage)
{
    this->m_profilerEnabled = true;
    return replyOK(jsonMessage);
}

bool DebuggerDevtools::setPauseOnExceptions(rapidjson::Document& jsonMessage)
{
    const std::string newState = jsonMessage["params"]["state"].GetString();

    if (newState == "all") {
        m_pauseOnCaughtExceptions = true;
        m_pauseOnUnCaughtExceptions = true;
    } else if (newState == "caught") {
        m_pauseOnCaughtExceptions = true;
        m_pauseOnUnCaughtExceptions = false;
        if (m_verboseLogging) {
            ESCARGOT_LOG_INFO("NOTE: We don't distinguish between caught and uncaught exceptions, both settings apply to all exceptions!");
        }
    } else if (newState == "uncaught") {
        m_pauseOnCaughtExceptions = false;
        m_pauseOnUnCaughtExceptions = true;
        if (m_verboseLogging) {
            ESCARGOT_LOG_INFO("NOTE: We don't distinguish between caught and uncaught exceptions, both settings apply to all exceptions!");
        }
    } else if (newState == "none") {
        m_pauseOnCaughtExceptions = false;
        m_pauseOnUnCaughtExceptions = false;
    }

    return replyOK(jsonMessage);
}

static void setBreakpointState(ByteCode* breakpoint, const bool enabled)
{
#if defined(ESCARGOT_COMPUTED_GOTO_INTERPRETER)
    if (enabled) {
        if (breakpoint->m_opcodeInAddress != g_opcodeTable.m_addressTable[BreakpointDisabledOpcode]) {
            return;
        }
        breakpoint->m_opcodeInAddress = g_opcodeTable.m_addressTable[BreakpointEnabledOpcode];
    } else {
        if (breakpoint->m_opcodeInAddress != g_opcodeTable.m_addressTable[BreakpointEnabledOpcode]) {
            return;
        }
        breakpoint->m_opcodeInAddress = g_opcodeTable.m_addressTable[BreakpointDisabledOpcode];
    }
#else
    if (enabled) {
        if (breakpoint->m_opcode != BreakpointDisabledOpcode) {
            return;
        }
        breakpoint->m_opcode = BreakpointEnabledOpcode;
    } else {
        if (breakpoint->m_opcode != BreakpointEnabledOpcode) {
            return;
        }
        breakpoint->m_opcode = BreakpointDisabledOpcode;
    }
#endif
}

bool DebuggerDevtools::setBreakpointsActive(rapidjson::Document& jsonMessage)
{
    this->m_breakpointsActive = jsonMessage["params"]["active"].GetBool();

    for (ByteCode* breakpointBytecode : m_setBreakPoints) {
        setBreakpointState(breakpointBytecode, m_breakpointsActive);
    }

    return replyOK(jsonMessage);
}

bool DebuggerDevtools::setBreakpointByUrl(rapidjson::Document& jsonMessage)
{
    const std::string breakpointCondition = jsonMessage["params"]["condition"].GetString();
    if (!breakpointCondition.empty() && m_verboseLogging) {
        ESCARGOT_LOG_ERROR("Warning: Breakpoint conditions are not supported!");
    }

    std::string breakpointFile = jsonMessage["params"]["url"].GetString();
    if (breakpointFile.find("file://") == 0) {
        breakpointFile.erase(0, 7);
    }

    const uint32_t lineNumber = jsonMessage["params"]["lineNumber"].GetUint() + 1; // chrome starts line indexes at 0
    const uint32_t columnNumber = jsonMessage["params"]["columnNumber"].GetUint() + 1; // chrome starts column indexes at 0

    rapidjson::Document reply;
    reply.SetObject();

    const uint8_t scriptId = this->m_scriptIdByUrl[breakpointFile];
    rapidjson::Value scriptIdValue = stringToRapidjsonValue(string_format("%d", scriptId), reply.GetAllocator());

    reply.AddMember("id", jsonMessage["id"].GetInt(), reply.GetAllocator());
    reply.AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());
    reply["result"].AddMember("locations", rapidjson::Value(rapidjson::kArrayType), reply.GetAllocator());

    for (BreakpointByteCodeLocation breakpointInfo : m_breakpointInfo[scriptId]) {
        if ((lineNumber == breakpointInfo.line && (columnNumber == breakpointInfo.byteCode->m_loc.column || columnNumber == 1))
            || (reply["result"]["locations"].Empty() && breakpointInfo.line > lineNumber)) {
            rapidjson::Value locationObject(rapidjson::kObjectType);
            locationObject.AddMember("scriptId", scriptIdValue, reply.GetAllocator());
            locationObject.AddMember("lineNumber", breakpointInfo.line - 1, reply.GetAllocator());
            locationObject.AddMember("columnNumber", breakpointInfo.byteCode->m_loc.column - 1, reply.GetAllocator());
            reply["result"]["locations"].PushBack(locationObject, reply.GetAllocator());

            std::string breakpointIdString = string_format("%s:%d:%lu", breakpointFile.c_str(), breakpointInfo.line, breakpointInfo.byteCode->m_loc.column);
            reply["result"].AddMember("breakpointId", stringToRapidjsonValue(breakpointIdString, reply.GetAllocator()), reply.GetAllocator());

            /* Enable breakpoint */
            setBreakpointState(breakpointInfo.byteCode, true);
            m_setBreakPoints.emplace(breakpointInfo.byteCode);
            break;
        }
    }

    const auto ret = sendJSONDocument(reply);
    return ret;
}

bool DebuggerDevtools::removeBreakpoint(rapidjson::Document& jsonMessage)
{
    const std::string breakpointId = jsonMessage["params"]["breakpointId"].GetString();

    std::stringstream ss(breakpointId);
    std::string breakpointIdInfo[3];
    constexpr char delim = ':';
    int i = 0;

    while (std::getline(ss, breakpointIdInfo[i], delim)) {
        ++i;
    }
    ASSERT(i == 3);

    const std::string breakpointFile = breakpointIdInfo[0];
    const uint32_t lineNumber = stoi(breakpointIdInfo[1]);
    const uint32_t columnNumber = stoi(breakpointIdInfo[2]);
    const uint8_t scriptId = this->m_scriptIdByUrl[breakpointFile];

    for (BreakpointByteCodeLocation breakpointInfo : m_breakpointInfo[scriptId]) {
        if (lineNumber == breakpointInfo.line && columnNumber == breakpointInfo.byteCode->m_loc.column) {
            /* Disable breakpoint */
            setBreakpointState(breakpointInfo.byteCode, false);
            m_setBreakPoints.erase(breakpointInfo.byteCode);
            break;
        }
    }

    return replyOK(jsonMessage);
}

bool DebuggerDevtools::sendPossibleBreakpoints(rapidjson::Document& jsonMessage)
{
    if (jsonMessage["params"]["restrictToFunction"].GetBool() && m_verboseLogging) {
        ESCARGOT_LOG_ERROR("Warning: restrictToFunction is not supported");
    }

    std::string scriptIdString = jsonMessage["params"]["start"]["scriptId"].GetString();
    const uint8_t scriptId = std::stoi(scriptIdString);

    if (m_breakpointInfo.find(scriptId) == m_breakpointInfo.end()) {
        ESCARGOT_LOG_ERROR("Script Id not found: %d", scriptId);
        return replyOK(jsonMessage);
    }

    if (scriptId != std::stoi(jsonMessage["params"]["end"]["scriptId"].GetString()) && m_verboseLogging) {
        ESCARGOT_LOG_ERROR("Error: Script ranges across multiple scripts not supported!");
        return replyMethodNotFound(jsonMessage);
    }

    const uint32_t startLine = jsonMessage["params"]["start"]["lineNumber"].GetUint() + 1; // chrome starts line indexes at 0
    const uint32_t startColumn = jsonMessage["params"]["start"]["columnNumber"].GetUint() + 1; // chrome starts column indexes at 0
    const uint32_t endLine = jsonMessage["params"]["end"]["lineNumber"].GetUint() + 1; // chrome starts line indexes at 0
    const uint32_t endColumn = jsonMessage["params"]["end"]["columnNumber"].GetUint() + 1; // chrome starts column indexes at 0

    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("id", jsonMessage["id"].GetInt(), reply.GetAllocator());
    reply.AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());
    reply["result"].AddMember("locations", rapidjson::Value(rapidjson::kArrayType), reply.GetAllocator());

    rapidjson::Value scriptIdValue = stringToRapidjsonValue(string_format("%d", scriptId), reply.GetAllocator());

    for (BreakpointByteCodeLocation breakpointInfo : m_breakpointInfo[scriptId]) {
        if (((startLine <= breakpointInfo.line && breakpointInfo.line <= endLine)
             && startColumn <= breakpointInfo.byteCode->m_loc.column && breakpointInfo.byteCode->m_loc.column <= endColumn)
            || (reply["result"]["locations"].Empty() && breakpointInfo.line > startLine && breakpointInfo.line > endLine)) {
            rapidjson::Value locationObject(rapidjson::kObjectType);

            locationObject.AddMember("scriptId", scriptIdValue, reply.GetAllocator());
            locationObject.AddMember("lineNumber", breakpointInfo.line - 1, reply.GetAllocator());
            locationObject.AddMember("columnNumber", breakpointInfo.byteCode->m_loc.column - 1, reply.GetAllocator());

            reply["result"]["locations"].PushBack(locationObject, reply.GetAllocator());
        }
    }

    return sendJSONDocument(reply);
}

bool DebuggerDevtools::takeHeapSnapshot(rapidjson::Document& jsonMessage, ExecutionState* state)
{
    HeapSnapshot snapshot;
    std::string fileName = snapshot.takeHeapSnapshot(state);

    if (fileName.empty()) {
        ESCARGOT_LOG_ERROR("Error: Error happened during heap snapshot creation. Aborting now.");
        abort();
    }
    // DevTools just sends done and total messages, then adds "finished" before sending the snapshot
    // Since we dont record progress, just send a finished and then the snapshot chunks
    // Chrome might change this in the future
    rapidjson::Document progressReport;
    progressReport.SetObject();

    progressReport.AddMember("method", "HeapProfiler.reportHeapSnapshotProgress", progressReport.GetAllocator());
    progressReport.AddMember("params", rapidjson::Value(rapidjson::kObjectType), progressReport.GetAllocator());
    progressReport["params"].AddMember("done", 0, progressReport.GetAllocator());
    progressReport["params"].AddMember("total", 0, progressReport.GetAllocator());
    progressReport["params"].AddMember("finished", true, progressReport.GetAllocator());
    sendJSONDocument(progressReport);

    std::ifstream file(fileName, std::ios::in);
    if (!file.is_open()) {
        ESCARGOT_LOG_ERROR("ERROR: Could not open snapshot file. Aborting now.");
        abort();
    }

    constexpr uint16_t bufferSize = 4096 * 4;
    char buffer[bufferSize];
    while (!file.eof()) {
        file.read(buffer, bufferSize);

        rapidjson::Document snapshotChunk;
        snapshotChunk.SetObject();

        snapshotChunk.AddMember("method", "HeapProfiler.addHeapSnapshotChunk", snapshotChunk.GetAllocator());
        snapshotChunk.AddMember("params", rapidjson::Value(rapidjson::kObjectType), snapshotChunk.GetAllocator());
        auto chunkStr = std::string(buffer, file.gcount());
        snapshotChunk["params"].AddMember("chunk", stringToRapidjsonValue(chunkStr, snapshotChunk.GetAllocator()), snapshotChunk.GetAllocator());

        sendJSONDocument(snapshotChunk);
    }

    return replyOK(jsonMessage);
}

bool DebuggerDevtools::replyMethodNotFound(rapidjson::Document& jsonMessage)
{
    const std::string jsonReplyString = string_format(R"({"id":%d,"error":{"code":-32601,"message":"'%s' wasn't found"}})",
                                                      jsonMessage["id"].GetInt(), jsonMessage["method"].GetString());

    sendMessage(jsonReplyString, jsonReplyString.length());

    return true;
}

bool DebuggerDevtools::evaluate(rapidjson::Document& jsonMessage, ExecutionState* state, Optional<ByteCodeBlock*> byteCodeBlock)
{
    if (!state) {
        auto msg = "The debugger has already terminated!";
        consoleOut(String::fromUTF8(msg, std::strlen(msg)));
        return true;
    }

    if (!jsonMessage["params"].HasMember("objectGroup")) {
        return true;
    }

    std::string group = jsonMessage["params"]["objectGroup"].GetString();
    if (group != "console" && group != "watch-group") {
        return true;
    }

    const char* source = jsonMessage["params"]["expression"].GetString();
    const size_t sourceLen = jsonMessage["params"]["expression"].GetStringLength();

    const Value evalExpression(new Latin1String(source, sourceLen));
    Value result(Value::ForceUninitialized);

    m_stopState = ESCARGOT_DEBUGGER_IN_EVAL_MODE;
    try {
        result = state->context()->globalObject()->evalLocal(*state, evalExpression, state->thisValue(), byteCodeBlock->m_codeBlock, true);
    } catch (const Value& val) {
        result = val;
        if (m_verboseLogging) {
            ESCARGOT_LOG_ERROR("Eval failed: %s", result.toStringWithoutException(*state)->toUTF8StringData().data());
        }
    }
    m_stopState = ESCARGOT_DEBUGGER_IN_WAIT_MODE;

    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("id", jsonMessage["id"], reply.GetAllocator());
    reply.AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());

    reply["result"].AddMember("result", jsValueToJsonValueObj(state, result, true, reply.GetAllocator()), reply.GetAllocator());

    sendJSONDocument(reply);

    return true;
}

static std::string getFunctionName(const std::string& functionDeclaration)
{
    // we assume in the declaration string the format is: `function name(args...) {...}` -> `name`
    const auto firstSpacePos = functionDeclaration.find(' ');
    const auto firstOpeningParenPos = functionDeclaration.find('(');
    return functionDeclaration.substr(firstSpacePos + 1, firstOpeningParenPos - firstSpacePos - 1);
}

bool DebuggerDevtools::evalOnObject(rapidjson::Document& jsonMessage, ExecutionState* state)
{
    rapidjson::Document reply;
    reply.SetObject();

    reply.AddMember("id", jsonMessage["id"], reply.GetAllocator());
    reply.AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());

    DebuggerObject* targetDebuggerObject = getDebuggerObjectById(std::stoi(jsonMessage["params"]["objectId"].GetString()));
    Object* targetObj;
    if (targetDebuggerObject->type == DebuggerObject::OBJECT) {
        targetObj = targetDebuggerObject->data.asValue.asObject();
    } else if (targetDebuggerObject->type == DebuggerObject::PROCESSED_OBJECT) {
        targetObj = targetDebuggerObject->data.asPropertyMaps->object;
    } else {
        ESCARGOT_LOG_ERROR("Eval on object failed: object id only refers to property list, not object.");
        sendJSONDocument(reply);
        return true;
    }
    if (targetObj == nullptr) {
        if (m_verboseLogging) {
            ESCARGOT_LOG_ERROR("Eval on object failed: object reference is null\n");
        }
        sendJSONDocument(reply);
        return true;
    }

    m_silentEvals = true;
    const auto functionDeclarationStr = std::string(jsonMessage["params"]["functionDeclaration"].GetString());
    const auto functionName = getFunctionName(functionDeclarationStr);
    bool returnByValue = false;
    if (jsonMessage["params"].HasMember("returnByValue")) {
        returnByValue = jsonMessage["params"]["returnByValue"].GetBool();
    }

    std::vector<Value> arguments;
    for (rapidjson::SizeType i = 0; i < jsonMessage["params"]["arguments"].Size(); i++) {
        switch (jsonMessage["params"]["arguments"][i]["value"].GetType()) {
        case rapidjson::kNullType: {
            arguments.emplace_back(Value::Null);
            break;
        }
        case rapidjson::kFalseType: {
            arguments.emplace_back(Value::False);
            break;
        }
        case rapidjson::kTrueType: {
            arguments.emplace_back(Value::True);
            break;
        }
        case rapidjson::kStringType: {
            auto s = std::string(jsonMessage["params"]["arguments"][i]["value"].GetString());
            arguments.emplace_back(String::fromUTF8(s.c_str(), s.length()));
            break;
        }
        case rapidjson::kNumberType: {
            if (jsonMessage["params"]["arguments"][i]["value"].IsInt()) {
                arguments.emplace_back(jsonMessage["params"]["arguments"][i]["value"].GetInt());
            } else if (jsonMessage["params"]["arguments"][i]["value"].IsInt64()) {
                arguments.emplace_back(jsonMessage["params"]["arguments"][i]["value"].GetInt64());
            } else {
                arguments.emplace_back(Value::DoubleToIntConvertibleTestNeedsTag::DoubleToIntConvertibleTestNeeds, jsonMessage["params"]["arguments"][i]["value"].GetDouble());
            }
            break;
        }
        case rapidjson::kObjectType: {
            if (m_verboseLogging) {
                ESCARGOT_LOG_ERROR("evalOnObject: Objects as parameters not currently supported!");
            }
            break;
        }
        case rapidjson::kArrayType: {
            if (m_verboseLogging) {
                ESCARGOT_LOG_ERROR("evalOnObject: Arrays as parameters not currently supported!");
            }
            break;
        }
        }
    }

    const Value evalExpression(new Latin1String(functionDeclarationStr.c_str(), functionDeclarationStr.length()));
    Value functionObj(Value::ForceUninitialized);

    if (m_debuggerGlobalObject == nullptr) {
        m_debuggerGlobalState = new ExecutionState(state->context());
        m_debuggerGlobalObject = new GlobalObject(*m_debuggerGlobalState);
    }

    m_stopState = ESCARGOT_DEBUGGER_IN_EVAL_MODE;
    try {
        m_debuggerGlobalObject->eval(*m_debuggerGlobalState, evalExpression);
        functionObj = m_debuggerGlobalObject->eval(*m_debuggerGlobalState, String::fromASCII(functionName.c_str(), functionName.length()));
    } catch (const Value& val) {
        if (m_verboseLogging) {
            ESCARGOT_LOG_ERROR("Evaluating function failed: %s", val.toStringWithoutException(*state)->toUTF8StringData().data());
        }
    }
    m_stopState = ESCARGOT_DEBUGGER_IN_WAIT_MODE;

    if (functionObj.isObject()
        && (functionObj.asObject()->isFunctionObject()
            || functionObj.asObject()->isScriptFunctionObject()
            || functionObj.asObject()->isScriptArrowFunctionObject()
            || functionObj.asObject()->isScriptSimpleFunctionObject())) {
        const Value callResult = Object::call(*m_debuggerGlobalState, functionObj, targetObj, arguments.size(), arguments.data());

        if (returnByValue) {
            reply["result"].AddMember("result", rapidjson::Value(rapidjson::kObjectType), reply.GetAllocator());
            reply["result"]["result"].AddMember("type", stringToRapidjsonValue(generateDescription(state, callResult).type, reply.GetAllocator()), reply.GetAllocator());
            reply["result"]["result"].AddMember("value", jsValueToJsonValue(state, callResult, reply.GetAllocator()), reply.GetAllocator());
        } else {
            reply["result"].AddMember("result", jsValueToJsonValueObj(state, callResult, true, reply.GetAllocator()), reply.GetAllocator());
        }
    }

    sendJSONDocument(reply);

    m_silentEvals = false;
    return true;
}

#define MESSAGE_TYPE(n)                                                                                            \
    template <size_t N>                                                                                            \
    constexpr MessageTypeArg##n messageTypeArg##n(const char (&methodName)[N], const MessageHandlerArg##n handler) \
    {                                                                                                              \
        return MessageTypeArg##n{ methodName, (uint8_t)N, handler };                                               \
    }

MESSAGE_TYPE(1);
MESSAGE_TYPE(2);
MESSAGE_TYPE(3);

bool DebuggerDevtools::processEvents(ExecutionState* state, const Optional<ByteCodeBlock*> byteCodeBlock, const bool isBlockingRequest)
{
    uint8_t buffer[ESCARGOT_WS_MAX_MESSAGE_LENGTH];
    size_t length;

    // NOTE: keep sorted
    static constexpr MessageTypeArg1 messageTypesArg1[] = {
        messageTypeArg1("Debugger.enable", &DebuggerDevtools::enableDebugger),
        messageTypeArg1("Debugger.getPossibleBreakpoints", &DebuggerDevtools::sendPossibleBreakpoints),
        messageTypeArg1("Debugger.getScriptSource", &DebuggerDevtools::sendSourceCode),
        messageTypeArg1("Debugger.pause", &DebuggerDevtools::pause),
        messageTypeArg1("Debugger.removeBreakpoint", &DebuggerDevtools::removeBreakpoint),
        messageTypeArg1("Debugger.resume", &DebuggerDevtools::resume),
        messageTypeArg1("Debugger.setAsyncCallStackDepth", &DebuggerDevtools::replyOK), // we may be able to set something for this one
        messageTypeArg1("Debugger.setBlackboxPatterns", &DebuggerDevtools::replyOK), // we ignore this for now, but if needed set skipSourceName in DebuggerTcp
        messageTypeArg1("Debugger.setBreakpointByUrl", &DebuggerDevtools::setBreakpointByUrl),
        messageTypeArg1("Debugger.setBreakpointsActive", &DebuggerDevtools::setBreakpointsActive),
        messageTypeArg1("Debugger.setPauseOnExceptions", &DebuggerDevtools::setPauseOnExceptions),
        messageTypeArg1("Debugger.stepInto", &DebuggerDevtools::stepInto),
        messageTypeArg1("Network.clearAcceptedEncodingsOverride", &DebuggerDevtools::replyMethodNotFound),
        messageTypeArg1("Network.emulateNetworkConditionsByRule", &DebuggerDevtools::replyMethodNotFound),
        messageTypeArg1("Network.enable", &DebuggerDevtools::enableNetwork),
        messageTypeArg1("Network.overrideNetworkState", &DebuggerDevtools::replyMethodNotFound),
        messageTypeArg1("Network.setAttachDebugStack", &DebuggerDevtools::replyMethodNotFound),
        messageTypeArg1("Network.setBlockedURLs", &DebuggerDevtools::replyMethodNotFound),
        messageTypeArg1("Profiler.enable", &DebuggerDevtools::enableProfiler),
        messageTypeArg1("Runtime.enable", &DebuggerDevtools::enableRuntime),
        messageTypeArg1("Runtime.runIfWaitingForDebugger", &DebuggerDevtools::replyOK),
    };

    static constexpr MessageTypeArg2 messageTypesArg2[] = {
        messageTypeArg2("Debugger.setSkipAllPauses", &DebuggerDevtools::setSkipAllPauses),
        messageTypeArg2("Debugger.stepOut", &DebuggerDevtools::stepOut),
        messageTypeArg2("Debugger.stepOver", &DebuggerDevtools::stepOver),
        messageTypeArg2("HeapProfiler.takeHeapSnapshot", &DebuggerDevtools::takeHeapSnapshot),
        messageTypeArg2("Runtime.getProperties", &DebuggerDevtools::sendProperties),
        messageTypeArg2("Runtime.callFunctionOn", &DebuggerDevtools::evalOnObject),
    };

    static constexpr MessageTypeArg3 messageTypesArg3[] = {
        messageTypeArg3("Debugger.evaluateOnCallFrame", &DebuggerDevtools::evaluate),
    };

    while (true) {
        if (isBlockingRequest) {
            if (!receive(buffer, length)) {
                break;
            }
        } else {
            if (isThereAnyEvent()) {
                if (!receive(buffer, length)) {
                    break;
                }
            } else {
                return false;
            }
        }

        if (m_verboseLogging) {
            ESCARGOT_LOG_INFO("Devtools -> Escargot: %.*s", static_cast<int>(length), reinterpret_cast<const char*>(buffer));
        }

        rapidjson::Document document;
        document.Parse(reinterpret_cast<const rapidjson::GenericDocument<rapidjson::UTF8<>>::Ch*>(buffer));

        rapidjson::Document jsonMessage;
        if (UNLIKELY(jsonMessage.Parse(reinterpret_cast<const char*>(buffer)).HasParseError())) {
            ESCARGOT_LOG_ERROR("Json Message parsing error: %s at offset: %d", GetParseError_En(jsonMessage.GetParseError()), static_cast<int32_t>(jsonMessage.GetErrorOffset()));
            return false;
        }
        const char* methodName = jsonMessage["method"].GetString();
        if (UNLIKELY(methodName == nullptr) && m_verboseLogging) {
            ESCARGOT_LOG_ERROR("Debugger method not provided: %s", reinterpret_cast<const char*>(buffer));
            return false;
        }
#define FOR_EACH_MESSAGE_TYPE(messageTypesList, ...)                                                                                                                       \
    for (const auto& message : messageTypesList) {                                                                                                                         \
        if (!DebuggerHttpRouter::requestStartsWith(reinterpret_cast<const uint8_t*>(methodName), message.methodNameLen, message.methodName, strlen(message.methodName))) { \
            continue;                                                                                                                                                      \
        }                                                                                                                                                                  \
        return (this->*message.handler)(__VA_ARGS__);                                                                                                                      \
    }

        FOR_EACH_MESSAGE_TYPE(messageTypesArg1, jsonMessage);
        FOR_EACH_MESSAGE_TYPE(messageTypesArg2, jsonMessage, state);
        FOR_EACH_MESSAGE_TYPE(messageTypesArg3, jsonMessage, state, byteCodeBlock);
#undef FOR_EACH_MESSAGE_TYPE

        ESCARGOT_LOG_ERROR("Debugger function not supported: %s", reinterpret_cast<const char*>(buffer));
        this->replyMethodNotFound(jsonMessage); // maybe reply with not supported instead? if there is such a reply in the spec
    }

    if (!m_pendingMessages.empty() && m_networkEnabled && m_debuggerEnabled && m_runtimeEnabled) {
        for (const std::string& msg : m_pendingMessages) {
            sendMessage(msg);
        }
        m_pendingMessages.clear();
    }

    return enabled();
}

} // namespace Escargot

#endif /* ESCARGOT_DEBUGGER */
