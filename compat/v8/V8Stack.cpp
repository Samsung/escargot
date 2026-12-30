/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"
#include <climits>
#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace v8 {

namespace detail {
namespace {

using Sites = Escargot::GCManagedVector<Escargot::V8Operations::CallSite>;

Local<String> string(Isolate* isolate, const std::string& text)
{
    return String::NewFromUtf8(isolate, text.data(), NewStringType::kNormal, static_cast<int>(text.size())).ToLocalChecked();
}

std::string utf8(Local<String> value)
{
    return value.IsEmpty() ? std::string() : value->escargotValue()->asString()->toStdUTF8String();
}

// Every site shares the same methods in a realm. The values are kept in
// private storage so retained sites remain usable after the callback returns.
constexpr const char* methods[] = {
    "getThis", "getTypeName", "getFunction", "getFunctionName", "getMethodName",
    "getFileName", "getLineNumber", "getColumnNumber", "getEvalOrigin",
    "isToplevel", "isEval", "isNative", "isConstructor", "isAsync",
    "isPromiseAll", "getPromiseIndex", "getPosition", "getScriptNameOrSourceURL",
    "getEnclosingLineNumber", "getEnclosingColumnNumber", "toString", "getScriptHash"
};

Local<Private> siteKey(Isolate* isolate)
{
    return Private::ForApi(isolate, String::NewFromUtf8Literal(isolate, "v8.CallSite.fields"));
}

// Load a digest provider only when a host requests a script hash. Most
// embedders only format locations and do not link a crypto library.
Local<Value> scriptHash(Isolate* isolate, Local<String> source)
{
#if defined(__linux__)
    using Digest = unsigned char* (*)(const unsigned char*, size_t, unsigned char*);
    struct Provider {
        Optional<void*> library;
        Optional<Digest> digest;
        Provider()
        {
            for (auto* name : { "libcrypto.so.3", "libcrypto.so.1.1", "libcrypto.so" }) {
                if (auto* module = dlopen(name, RTLD_LAZY | RTLD_LOCAL)) {
                    if (auto symbol = dlsym(module, "SHA256")) {
                        library = module;
                        digest = reinterpret_cast<Digest>(symbol);
                        return;
                    }
                    dlclose(module);
                }
            }
        }
        ~Provider()
        {
            if (library)
                dlclose(library.value());
        }
    };
    static const Provider provider;
    if (provider.digest) {
        auto bytes = utf8(source);
        unsigned char hash[32];
        if (provider.digest.value()(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), hash)) {
            constexpr char hex[] = "0123456789abcdef";
            std::string result;
            result.reserve(64);
            for (auto byte : hash) {
                result += hex[byte >> 4];
                result += hex[byte & 15];
            }
            return string(isolate, result);
        }
    }
#endif
    return Undefined(isolate);
}

void readSite(const FunctionCallbackInfo<Value>& info)
{
    auto* isolate = info.GetIsolate();
    auto context = isolate->GetCurrentContext();
    Local<Value> data;
    if (!info.This()->GetPrivate(context, siteKey(isolate)).ToLocal(&data))
        return;
    auto index = static_cast<size_t>(info.Data().As<Integer>()->Value());
    if (!data->IsArray()) {
        isolate->ThrowException(Exception::TypeError(string(isolate, std::string("CallSite method ") + methods[index] + " expects CallSite as receiver")));
        return;
    }
    Local<Value> result;
    if (data.As<Array>()->Get(context, static_cast<uint32_t>(index)).ToLocal(&result)) {
        if (index == sizeof(methods) / sizeof(methods[0]) - 1 && result->IsString())
            result = scriptHash(isolate, result.As<String>());
        info.GetReturnValue().Set(result);
    }
}

MaybeLocal<Object> sitePrototype(Local<Context> context, Local<Object> errorConstructor)
{
    auto* isolate = context->GetIsolate();
    auto key = Private::ForApi(isolate, String::NewFromUtf8Literal(isolate, "v8.CallSite.prototype"));
    Local<Value> cached;
    if (!errorConstructor->GetPrivate(context, key).ToLocal(&cached))
        return {};
    if (cached->IsObject())
        return cached.As<Object>();
    Local<Function> constructor;
    if (!Function::New(context, [](const FunctionCallbackInfo<Value>& info) {
             info.GetIsolate()->ThrowException(Exception::Error(String::NewFromUtf8Literal(info.GetIsolate(), "Not supported")));
         }).ToLocal(&constructor))
        return {};
    constructor->SetName(String::NewFromUtf8Literal(isolate, "CallSite"));
    Local<Value> value;
    if (!constructor->Get(context, String::NewFromUtf8Literal(isolate, "prototype")).ToLocal(&value) || !value->IsObject())
        return {};
    auto prototype = value.As<Object>();
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        Local<Function> method;
        auto name = string(isolate, methods[i]);
        if (!Function::New(context, readSite, Integer::New(isolate, static_cast<int>(i)), 0, ConstructorBehavior::kThrow).ToLocal(&method))
            return {};
        method->SetName(name);
        if (!prototype->DefineOwnProperty(context, name, method, DontEnum).FromMaybe(false))
            return {};
    }
    if (!errorConstructor->SetPrivate(context, key, prototype).FromMaybe(false))
        return {};
    return prototype;
}

std::string siteText(const std::string& name, const std::string& type, const std::string& method, bool constructor, std::string position)
{
    std::string label;
    if (constructor) {
        label = "new " + (name.empty() ? "<anonymous>" : name);
    } else if (!type.empty()) {
        if (name.compare(0, type.size() + 1, type + ".") != 0)
            label = type + ".";
        label += !name.empty() ? name : !method.empty() ? method
                                                        : "<anonymous>";
        if (!name.empty() && !method.empty() && method != name && (name.size() <= method.size() || name.compare(name.size() - method.size() - 1, std::string::npos, "." + method) != 0))
            label += " [as " + method + "]";
    } else {
        label = name;
    }
    return label.empty() ? position : label + " (" + position + ")";
}

Local<Value> nullable(Isolate* isolate, Local<String> value)
{
    if (value.IsEmpty())
        return Null(isolate);
    return value;
}

Local<String> nameOf(Isolate* isolate, const Escargot::V8Operations::CallSite& site)
{
    if (site.frame.functionName && site.frame.functionName->length())
        return isolate->makeLocal<String>(site.frame.functionName);
    if (site.frame.isEval)
        return String::NewFromUtf8Literal(isolate, "eval");
    return {};
}

MaybeLocal<Value> renderSites(Local<Context> context, const Sites& sites, Local<Object> prototype, std::string& text)
{
    auto* isolate = context->GetIsolate();
    LocalVector<Value> entries(isolate);
    for (size_t i = 0; i < sites.size(); ++i) {
        EscapableHandleScope scope(isolate);
        auto site = sites[i];
        auto& source = site.frame;
        if (!source.script)
            continue;
        StackFrame::Frame frame;
        frame.script = std::make_shared<Escargot::PersistentRefHolder<Escargot::ScriptRef>>(source.script.value());
        frame.line = static_cast<int>(source.loc.line);
        frame.column = static_cast<int>(source.loc.column);
        frame.position = source.loc.index <= INT_MAX ? static_cast<int>(source.loc.index) : -1;
        auto location = isolate->makeLocal<StackFrame>(std::move(frame));
        auto lineColumn = location->GetLocation();
        int line = lineColumn.GetLineNumber() + 1;
        int column = lineColumn.GetColumnNumber() + 1;
        auto file = location->GetScriptName();
        auto url = location->GetScriptNameOrSourceURL();
        auto name = nameOf(isolate, site);
        auto type = site.typeName ? isolate->makeLocal<String>(site.typeName.value()) : Local<String>();
        auto method = site.methodName ? isolate->makeLocal<String>(site.methodName.value()) : Local<String>();
        std::string position = url.IsEmpty() ? "<anonymous>" : utf8(url);
        Local<Value> evalOrigin = Undefined(isolate);
        if (source.isEval && url.IsEmpty()) {
            auto caller = i + 1 < sites.size() ? utf8(nameOf(isolate, sites[i + 1])) : std::string();
            auto origin = "eval at " + (caller.empty() ? std::string("<anonymous>") : caller) + " (unknown source)";
            evalOrigin = string(isolate, origin);
            position = origin + ", " + position;
        }
        position += ":" + std::to_string(line) + ":" + std::to_string(column);
        auto formatted = siteText(utf8(name), utf8(type), utf8(method), source.isConstructor, std::move(position));
        if (prototype.IsEmpty()) {
            text += "\n    at " + formatted;
            continue;
        }

        auto origin = Escargot::V8Operations::scriptInfo(source.script.value());
        auto enclosingLine = site.enclosingLine + origin.lineOffset;
        auto enclosingColumn = site.enclosingColumn + (site.enclosingLine == 1 ? origin.columnOffset : 0);
        Local<Value> callee = Undefined(isolate);
        if (source.callee)
            callee = isolate->wrapValue(source.callee.value());
        Local<Value> fields[] = {
            isolate->wrapValue(site.receiver), nullable(isolate, type), callee,
            nullable(isolate, name), nullable(isolate, method), nullable(isolate, file),
            Integer::New(isolate, line), Integer::New(isolate, column), evalOrigin,
            Boolean::New(isolate, site.topLevel), Boolean::New(isolate, source.isEval),
            False(isolate), Boolean::New(isolate, source.isConstructor),
            False(isolate), False(isolate), Null(isolate),
            Integer::New(isolate, location->GetSourcePosition()), nullable(isolate, url),
            Integer::New(isolate, enclosingLine), Integer::New(isolate, enclosingColumn),
            string(isolate, formatted), location->GetScriptSource()
        };
        constexpr size_t count = sizeof(fields) / sizeof(fields[0]);
        static_assert(count == sizeof(methods) / sizeof(methods[0]), "Each CallSite method needs a stored value");
        auto entry = Object::New(isolate, prototype, nullptr, nullptr, 0);
        if (entry.IsEmpty() || !entry->SetPrivate(context, siteKey(isolate), Array::New(isolate, fields, count)).FromMaybe(false))
            return {};
        entries.push_back(scope.Escape(entry));
    }
    if (prototype.IsEmpty())
        return string(isolate, text);
    return Array::New(isolate, entries.data(), entries.size());
}

} // namespace

MaybeLocal<Value> formatStack(Escargot::ExecutionStateRef* state, Local<Context> context, Local<Object> error, Local<Object> constructor,
                              const Sites& sites, Optional<PrepareStackTraceCallback> callback, bool nested)
{
    auto* isolate = context->GetIsolate();
    Local<Value> prepare;
    if (!nested && !callback && !constructor->Get(context, String::NewFromUtf8Literal(isolate, "prepareStackTrace")).ToLocal(&prepare))
        return {};
    std::string text;
    if (nested || (!callback && !prepare->IsFunction())) {
        auto value = evaluate(context, [&](Escargot::ExecutionStateRef* state) {
            return Escargot::V8Operations::stackHeader(state, error->escargotValue()->asObject());
        });
        if (!value)
            return {};
        text = value.value()->asString()->toStdUTF8String();
        return renderSites(context, sites, {}, text);
    }
    Local<Object> prototype;
    Local<Value> array;
    if (!sitePrototype(context, constructor).ToLocal(&prototype) || !renderSites(context, sites, prototype, text).ToLocal(&array))
        return {};
    if (callback)
        return callback.value()(context, error, array.As<Array>());
    // This is a JS-to-JS call. Leave the original caller on the stack for
    // errors created inside Error.prepareStackTrace.
    Escargot::ValueRef* args[] = { error->escargotValue(), array->escargotValue() };
    return isolate->wrapValue(prepare->escargotValue()->call(state, constructor->escargotValue(), 2, args));
}

} // namespace detail
} // namespace v8
