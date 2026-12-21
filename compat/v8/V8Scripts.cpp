/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

#include <algorithm>
#include <limits>

namespace v8 {

using Escargot::V8Operations;

Local<Data> FixedArray::Get(Local<Context>, int index) const
{
    if (index < 0 || index >= Length())
        return {};
    return owner()->wrapValue(values()->at(index));
}

Local<PrimitiveArray> PrimitiveArray::New(Isolate* isolate, int length)
{
    if (length < 0)
        return {};
    auto* values = Escargot::ValueVectorRef::create(static_cast<size_t>(length));
    for (int i = 0; i < length; ++i)
        values->set(i, Escargot::ValueRef::createUndefined());
    return isolate->makeLocal<PrimitiveArray>(values);
}

void PrimitiveArray::Set(Isolate* isolate, int index, Local<Primitive> item)
{
    if (isolate == owner() && index >= 0 && index < Length() && !item.IsEmpty())
        values()->set(index, item->escargotValue());
}

Local<Primitive> PrimitiveArray::Get(Isolate* isolate, int index)
{
    if (isolate != owner() || index < 0 || index >= Length())
        return {};
    return owner()->wrapValue(values()->at(index)).As<Primitive>();
}

ScriptOrigin::ScriptOrigin(Local<Value> name, Local<Integer> line, Local<Integer> column,
                           Local<Boolean> shared, Local<Integer> id, Local<Value> sourceMap,
                           Local<Boolean> opaque, Local<Boolean> wasm, Local<Boolean> module,
                           Local<PrimitiveArray> hostOptions)
    : ScriptOrigin(name, line.IsEmpty() ? 0 : static_cast<int>(line->Value()),
                   column.IsEmpty() ? 0 : static_cast<int>(column->Value()),
                   !shared.IsEmpty() && shared->Value(), id.IsEmpty() ? -1 : static_cast<int>(id->Value()),
                   sourceMap, !opaque.IsEmpty() && opaque->Value(), !wasm.IsEmpty() && wasm->Value(),
                   !module.IsEmpty() && module->Value(), hostOptions)
{
}

ScriptOrigin::ScriptOrigin(Local<Value> name, int line, int column, bool shared, int id, Local<Value> sourceMap,
                           bool opaque, bool wasm, bool module, Local<Data> hostOptions)
    : m_resourceName(name.IsEmpty() || !name->IsString() ? "v8-compat" : name->escargotValue()->asString()->toStdUTF8String())
    , m_resource(name)
    , m_sourceMap(sourceMap)
    , m_line(line)
    , m_column(column)
    , m_id(id)
    , m_options(shared, opaque, wasm, module)
    , m_hostOptions(hostOptions)
{
}

Local<Integer> ScriptOrigin::ResourceLineOffset() const { return Integer::New(Isolate::GetCurrent(), m_line); }
Local<Integer> ScriptOrigin::ResourceColumnOffset() const { return Integer::New(Isolate::GetCurrent(), m_column); }
Local<Integer> ScriptOrigin::ScriptID() const { return Integer::New(Isolate::GetCurrent(), m_id); }

void detail::attachScriptOrigin(Escargot::ScriptRef* script, const ScriptOrigin* origin)
{
    V8Operations::ScriptInfo info;
    info.dynamicImport = Isolate::importDynamically;
    if (!origin) {
        V8Operations::setScriptInfo(script, info);
        return;
    }
    info.id = origin->ScriptId();
    info.lineOffset = origin->LineOffset();
    info.columnOffset = origin->ColumnOffset();
    info.options = origin->Options().Flags();
    if (!origin->ResourceName().IsEmpty())
        info.resource = origin->ResourceName()->escargotValue();
    if (!origin->SourceMapUrl().IsEmpty())
        info.sourceMap = origin->SourceMapUrl()->escargotValue();
    auto options = origin->GetHostDefinedOptions();
    if (!options.IsEmpty() && options->IsFixedArray())
        info.hostOptions = options.As<FixedArray>()->values();
    V8Operations::setScriptInfo(script, info);
}

ScriptOrigin detail::scriptOrigin(Isolate* isolate, Escargot::ScriptRef* script)
{
    auto info = V8Operations::scriptInfo(script);
    ScriptOriginOptions flags(info.options);
    auto name = info.resource.hasValue() ? isolate->wrapValue(info.resource.value()) : Undefined(isolate).As<Value>();
    auto map = info.sourceMap.hasValue() ? isolate->wrapValue(info.sourceMap.value()) : Undefined(isolate).As<Value>();
    Local<Data> options;
    if (info.hostOptions.hasValue())
        options = isolate->makeLocal<PrimitiveArray>(info.hostOptions.value());
    return ScriptOrigin(name, info.lineOffset, info.columnOffset, flags.IsSharedCrossOrigin(), info.id, map,
                        flags.IsOpaque(), flags.IsWasm(), flags.IsModule(), options);
}

namespace {

bool isLineBreak(char16_t c)
{
    return c == '\r' || c == '\n' || c == 0x2028 || c == 0x2029;
}

Location scriptPosition(Escargot::ScriptRef* script, int position)
{
    auto* text = script->sourceCode();
    size_t index = static_cast<size_t>(std::max(position, 0));
    if (index > text->length())
        return {};
    auto origin = V8Operations::scriptInfo(script);
    int line = origin.lineOffset;
    int column = origin.columnOffset;
    for (size_t j = 0; j < index; ++j) {
        auto ch = text->charAt(j);
        if (ch == '\r' && j + 1 < text->length() && text->charAt(j + 1) == '\n') {
            ++column;
        } else if (isLineBreak(ch)) {
            ++line;
            column = 0;
        } else {
            ++column;
        }
    }
    return { line, column };
}

Local<Value> sourceDirective(Isolate* isolate, Escargot::ScriptRef* script, const char* name)
{
    auto* text = script->sourceCode();
    size_t end = text->length();
    auto space = [](char16_t ch) { return ch == ' ' || ch == '\t'; };
    while (end) {
        size_t begin = end;
        while (begin && !isLineBreak(text->charAt(begin - 1)))
            --begin;
        size_t cursor = begin;
        while (cursor < end && space(text->charAt(cursor)))
            ++cursor;
        if (end - cursor >= 4 && text->charAt(cursor) == '/' && text->charAt(cursor + 1) == '/'
            && (text->charAt(cursor + 2) == '#' || text->charAt(cursor + 2) == '@') && space(text->charAt(cursor + 3))) {
            cursor += 4;
            while (cursor < end && space(text->charAt(cursor)))
                ++cursor;
            const char* key = name;
            while (*key && cursor < end && text->charAt(cursor) == *key) {
                ++key;
                ++cursor;
            }
            if (!*key && cursor < end && text->charAt(cursor) == '=') {
                ++cursor;
                while (cursor < end && space(text->charAt(cursor)))
                    ++cursor;
                while (end > cursor && space(text->charAt(end - 1)))
                    --end;
                std::vector<uint16_t> url;
                for (; cursor < end; ++cursor) {
                    char16_t ch = text->charAt(cursor);
                    if (space(ch) || ch == '"' || ch == '\'')
                        return Undefined(isolate);
                    url.push_back(ch);
                }
                if (!url.empty())
                    return String::NewFromTwoByte(isolate, url.data(), NewStringType::kNormal, static_cast<int>(url.size())).ToLocalChecked();
                return Undefined(isolate);
            }
        }
        end = begin ? begin - 1 : 0;
    }
    return Undefined(isolate);
}

Local<Value> sourceMappingURL(Isolate* isolate, Escargot::ScriptRef* script)
{
    auto origin = V8Operations::scriptInfo(script);
    if (origin.sourceMap.hasValue() && origin.sourceMap.value()->isString())
        return isolate->wrapValue(origin.sourceMap.value());
    return sourceDirective(isolate, script, "sourceMappingURL");
}

} // namespace

Location Module::SourceOffsetToLocation(int offset) const
{
    return scriptPosition(m_script.get(), offset);
}

int UnboundScript::GetLineNumber(int position) const { return scriptPosition(m_script.get(), position).GetLineNumber(); }
int UnboundScript::GetColumnNumber(int position) const { return scriptPosition(m_script.get(), position).GetColumnNumber(); }
Local<Value> UnboundScript::GetSourceURL() const { return sourceDirective(owner(), m_script.get(), "sourceURL"); }

Local<Value> UnboundScript::GetSourceMappingURL() const
{
    return sourceMappingURL(owner(), m_script.get());
}

Local<Value> UnboundModuleScript::GetSourceURL() const
{
    return sourceDirective(owner(), m_script.get(), "sourceURL");
}

Local<Value> UnboundModuleScript::GetSourceMappingURL() const
{
    return sourceMappingURL(owner(), m_script.get());
}

Local<Value> Script::GetResourceName() const
{
    return detail::scriptOrigin(owner(), m_script.get()).ResourceName();
}

int UnboundScript::GetId() const { return V8Operations::scriptInfo(m_script.get()).id; }

Local<Value> UnboundScript::GetScriptName() const
{
    return detail::scriptOrigin(owner(), m_script.get()).ResourceName();
}

Local<Script> UnboundScript::BindToCurrentContext()
{
    auto context = owner()->GetCurrentContext();
    if (context.IsEmpty())
        return {};
    if (context->escargotContext() == m_script.get()->context() && !m_script.get()->isExecuted())
        return owner()->makeLocal<Script>(m_script.get());
    auto origin = detail::scriptOrigin(owner(), m_script.get());
    return Script::CompileSource(context, m_script.get()->source(), &origin).FromMaybe({});
}

MaybeLocal<UnboundScript> ScriptCompiler::CompileUnboundScript(Isolate* isolate, Source* source, CompileOptions options, NoCacheReason reason)
{
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty())
        context = Context::New(isolate);
    Local<Script> script;
    if (!Compile(context, source, options, reason).ToLocal(&script))
        return {};
    return script->GetUnboundScript();
}

Local<Value> ScriptOrModule::GetResourceName() const
{
    return detail::scriptOrigin(owner(), m_script.get()).ResourceName();
}

Local<Data> ScriptOrModule::GetHostDefinedOptions() const
{
    return detail::scriptOrigin(owner(), m_script.get()).GetHostDefinedOptions();
}

MaybeLocal<Function> ScriptCompiler::CompileFunction(Local<Context> context, Source* source,
                                                     size_t count, Local<String> arguments[], size_t scopeCount, Local<Object> scopes[], CompileOptions options, NoCacheReason reason)
{
    return CompileFunctionInContext(context, source, count, arguments, scopeCount, scopes, options, reason);
}

MaybeLocal<Function> ScriptCompiler::CompileFunctionInContext(Local<Context> context, Source* source,
                                                              size_t count, Local<String> arguments[], size_t scopeCount, Local<Object> scopes[], CompileOptions options, NoCacheReason, Local<ScriptOrModule>* output)
{
    if (context.IsEmpty() || !source || source->source_string().IsEmpty() || !CompileOptionsIsValid(options)
        || (count && !arguments) || (scopeCount && !scopes))
        return {};

    std::vector<Escargot::StringRef*> names;
    std::vector<Escargot::ObjectRef*> extensions;
    for (size_t i = 0; i < count; ++i) {
        if (arguments[i].IsEmpty())
            return {};
        auto* parameter = arguments[i]->escargotValue()->asString();
        if (!V8Operations::isFunctionParameter(parameter))
            return {};
        names.push_back(parameter);
    }
    for (size_t i = 0; i < scopeCount; ++i) {
        if (scopes[i].IsEmpty())
            return {};
        extensions.push_back(scopes[i]->escargotValue()->asObject());
    }

    source->checkCache(options);
    return detail::evaluateLocal<Function>(context, [&](Escargot::ExecutionStateRef* state) {
        const auto& filename = source->origin().resourceName();
        auto* name = Escargot::StringRef::createFromUTF8(filename.data(), filename.size());
        auto* body = source->source_string()->escargotValue()->asString();
        auto* function = V8Operations::compileFunction(state, name, body, count, names.data(), scopeCount, extensions.data());
        auto location = V8Operations::functionInfo(function);
        if (location.script.hasValue()) {
            auto* script = location.script.value();
            detail::attachScriptOrigin(script, &source->origin());
            context->GetIsolate()->noteExternalSource(source->source_string());
            auto info = V8Operations::scriptInfo(script);
            info.functionBodyOffset = static_cast<int>(script->sourceCode()->length() - body->length() - 2);
            V8Operations::setScriptInfo(script, info);
            if (output)
                *output = context->GetIsolate()->makeLocal<ScriptOrModule>(script);
        }
        return function;
    });
}

static Local<Value> readFunctionName(const Function* function, V8Operations::FunctionName kind)
{
    return detail::evaluateLocal<Value>(function->GetIsolate()->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
               return V8Operations::functionName(state, function->escargotValue(), kind);
           })
        .FromMaybe({});
}

Local<Value> Function::GetName() const { return readFunctionName(this, V8Operations::FunctionName::Name); }
Local<Value> Function::GetInferredName() const { return readFunctionName(this, V8Operations::FunctionName::Inferred); }
Local<Value> Function::GetDebugName() const { return readFunctionName(this, V8Operations::FunctionName::Debug); }
Local<Value> Function::GetDisplayName() const { return readFunctionName(this, V8Operations::FunctionName::Display); }

Local<Value> Function::GetBoundFunction() const
{
    return owner()->wrapValue(V8Operations::boundFunction(escargotValue()));
}

bool Function::Experimental_IsNopFunction() const
{
    auto context = escargotValue()->asObject()->creationContext();
    if (!context)
        return false;
    TryCatch caught(owner());
    return detail::evaluateBoolean(owner()->makeLocal<Context>(owner(), context.value()), [&](Escargot::ExecutionStateRef* state) {
               return V8Operations::isNopFunction(state, escargotValue());
           })
        .FromMaybe(false);
}

int Function::ScriptId() const
{
    auto location = V8Operations::functionInfo(escargotValue());
    return location.script.hasValue() ? V8Operations::scriptInfo(location.script.value()).id : UnboundScript::kNoScriptId;
}

ScriptOrigin Function::GetScriptOrigin() const
{
    auto location = V8Operations::functionInfo(escargotValue());
    if (!location.script.hasValue())
        return {};
    auto origin = detail::scriptOrigin(owner(), location.script.value());
    auto url = sourceDirective(owner(), location.script.value(), "sourceURL");
    auto flags = origin.Options();
    auto map = origin.SourceMapUrl();
    if (map.IsEmpty() || !map->IsString())
        map = sourceDirective(owner(), location.script.value(), "sourceMappingURL");
    return ScriptOrigin(url->IsString() ? url : origin.ResourceName(), origin.LineOffset(), origin.ColumnOffset(),
                        flags.IsSharedCrossOrigin(), origin.ScriptId(), map, flags.IsOpaque(), flags.IsWasm(), flags.IsModule(),
                        origin.GetHostDefinedOptions());
}

Location Function::GetScriptLocation() const
{
    auto info = V8Operations::functionInfo(escargotValue());
    if (!info.script.hasValue())
        return {};
    auto origin = V8Operations::scriptInfo(info.script.value());
    return { info.line + origin.lineOffset, info.column + (info.line == 0 ? origin.columnOffset : 0) };
}

int Function::GetScriptLineNumber() const { return GetScriptLocation().GetLineNumber(); }
int Function::GetScriptColumnNumber() const { return GetScriptLocation().GetColumnNumber(); }
int Function::GetScriptStartPosition() const { return V8Operations::functionInfo(escargotValue()).position; }

MaybeLocal<Object> Function::NewInstanceWithSideEffectType(Local<Context> context, int argc, Local<Value> argv[], SideEffectType) const
{
    return NewInstance(context, argc, argv);
}

MaybeLocal<Value> Function::Call(Isolate* isolate, Local<Context> context, Local<Value> receiver, int argc, Local<Value> argv[])
{
    if (isolate != owner())
        return {};
    return Call(context, receiver, argc, argv);
}

} // namespace v8
