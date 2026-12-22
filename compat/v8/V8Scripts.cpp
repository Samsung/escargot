/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace v8 {

using Escargot::V8Operations;

namespace internal {

// Stream tasks can run on a worker without an Escargot VM. Keep only native
// storage here and transfer the source to the VM on its owning thread.
struct ScriptStreamingData {
    using Source = ScriptCompiler::StreamedSource;
    enum class State { Initial,
                       Scheduled,
                       Running,
                       Ready,
                       Failed,
                       Consumed };

    ScriptStreamingData(std::unique_ptr<ScriptCompiler::ExternalSourceStream> stream, Source::Encoding encoding)
        : input(std::move(stream))
        , encoding(encoding)
    {
    }

    bool append(const uint8_t* chunk, size_t size)
    {
        constexpr size_t maxUnits = String::kMaxLength;
        if (encoding == Source::UTF8 || encoding == Source::ONE_BYTE) {
            // Preserve split UTF-8 sequences until the complete byte source
            // is handed to the VM's UTF-8 cursor.
            size_t limit = encoding == Source::UTF8 ? maxUnits * 3 : maxUnits;
            if (size > limit - bytes.size())
                return false;
            bytes.append(reinterpret_cast<const char*>(chunk), size);
            return true;
        }
        size_t count = encoding == Source::TWO_BYTE ? size / 2 : size;
        if (count > maxUnits - units.size())
            return false;
        if (encoding == Source::TWO_BYTE) {
            if (size % sizeof(char16_t))
                return false;
            size_t start = units.size();
            units.resize(start + count);
            std::memcpy(units.data() + start, chunk, size);
            return true;
        }
        if (encoding != Source::WINDOWS_1252)
            return false;

        static constexpr char16_t windows1252[] = {
            0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021,
            0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0x8d, 0x17d, 0x8f,
            0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
            0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178
        };
        for (size_t i = 0; i < size; ++i) {
            uint8_t c = chunk[i];
            units.push_back(c >= 0x80 && c < 0xa0 ? windows1252[c - 0x80] : c);
        }
        return true;
    }

    bool canCompile(Isolate* isolate, ScriptType expected) const
    {
        return state == State::Ready && owner == isolate && type == expected;
    }

    Escargot::ScriptSourceRef* takeSource(Isolate* isolate)
    {
        state = State::Consumed;
        if (encoding == Source::UTF8)
            return Script::PrepareUtf8(isolate, std::move(bytes));
        if (encoding == Source::ONE_BYTE) {
            auto source = std::move(bytes);
            return Escargot::ScriptSourceRef::createFromASCII(source.data(), source.size());
        }
        auto source = std::move(units);
        return Escargot::ScriptSourceRef::createFromUTF16(source.data(), source.size());
    }

    std::unique_ptr<ScriptCompiler::ExternalSourceStream> input;
    Source::Encoding encoding;
    State state = State::Initial;
    ScriptType type = ScriptType::kClassic;
    v8::Optional<Isolate*> owner;
    ScriptCompiler::CompileOptions options = ScriptCompiler::kNoCompileOptions;
    v8::Optional<CompileHintCallback> hint;
    v8::Optional<void*> hintData;
    ScriptCompiler::CompilationDetails details;
    std::string bytes;
    std::u16string units;
};

} // namespace internal

ScriptCompiler::StreamedSource::StreamedSource(std::unique_ptr<ExternalSourceStream> input, Encoding encoding)
    : m_impl(new internal::ScriptStreamingData(std::move(input), encoding))
{
}

ScriptCompiler::StreamedSource::~StreamedSource() = default;

ScriptCompiler::CompilationDetails& ScriptCompiler::StreamedSource::compilation_details()
{
    return m_impl->details;
}

ScriptCompiler::ScriptStreamingTask* ScriptCompiler::StartStreaming(Isolate* isolate, StreamedSource* source,
                                                                    ScriptType type, CompileOptions options, CompileHintCallback hint, void* hintData)
{
    using State = internal::ScriptStreamingData::State;
    if (!isolate || !source || !CompileOptionsIsValid(options) || options == kConsumeCodeCache)
        return nullptr;
    auto* data = source->impl();
    if (!data->input || data->state != State::Initial)
        return nullptr;
    data->owner = isolate;
    data->type = type;
    data->options = options;
    if (hint)
        data->hint = hint;
    if (hintData)
        data->hintData = hintData;
    data->state = State::Scheduled;
    return new ScriptStreamingTask(data);
}

void ScriptCompiler::ScriptStreamingTask::Run()
{
    using State = internal::ScriptStreamingData::State;
    if (m_data->state != State::Scheduled)
        return;
    m_data->state = State::Running;
    detail::CompilationTimer timer(m_data->details.background_time_in_microseconds);
    for (;;) {
        internal::Optional<const uint8_t*> chunk;
        size_t size = m_data->input->GetMoreData(chunk.receive());
        std::unique_ptr<const uint8_t[]> owner(chunk.unwrap());
        if (!size) {
            m_data->state = State::Ready;
            return;
        }
        if (!owner || !m_data->append(owner.get(), size)) {
            m_data->state = State::Failed;
            return;
        }
    }
}

MaybeLocal<Script> ScriptCompiler::Compile(Local<Context> context, StreamedSource* source, Local<String> fullSource, const ScriptOrigin& origin)
{
    if (context.IsEmpty() || !source || fullSource.IsEmpty() || !source->impl()->canCompile(context->GetIsolate(), ScriptType::kClassic))
        return {};
    detail::CompilationTimer timer(source->compilation_details().foreground_time_in_microseconds);
    auto* data = source->impl();
    Local<Script> result;
    if (!Script::CompileSource(context, data->takeSource(context->GetIsolate()), &origin).ToLocal(&result)
        || !applyCompileOptions(context, result->m_script.get(), data->options, data->hint.value_or(nullptr), data->hintData.value_or(nullptr)))
        return {};
    return result;
}

MaybeLocal<Module> ScriptCompiler::CompileModule(Local<Context> context, StreamedSource* source, Local<String> fullSource, const ScriptOrigin& origin)
{
    if (context.IsEmpty() || !source || fullSource.IsEmpty() || !source->impl()->canCompile(context->GetIsolate(), ScriptType::kModule))
        return {};
    detail::CompilationTimer timer(source->compilation_details().foreground_time_in_microseconds);
    auto* data = source->impl();
    Local<Module> result;
    if (!compileModuleSource(context, data->takeSource(context->GetIsolate()), origin).ToLocal(&result)
        || !applyCompileOptions(context, result->m_script.get(), data->options, data->hint.value_or(nullptr), data->hintData.value_or(nullptr)))
        return {};
    return result;
}

Local<Data> FixedArray::Get(Local<Context>, int index) const
{
    if (index < 0 || index >= Length())
        return {};
    return elementAt(index);
}

Local<Data> FixedArray::elementAt(int index) const
{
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

int UnboundScript::GetLineNumber(int position) const { return m_script.get() ? scriptPosition(m_script.get(), position).GetLineNumber() : -1; }
int UnboundScript::GetColumnNumber(int position) const { return m_script.get() ? scriptPosition(m_script.get(), position).GetColumnNumber() : -1; }
Local<Value> UnboundScript::GetSourceURL() const { return m_script.get() ? sourceDirective(owner(), m_script.get(), "sourceURL") : Local<Value>(); }

Local<Value> UnboundScript::GetSourceMappingURL() const
{
    if (!m_script.get())
        return {};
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

std::vector<int> Script::GetProducedCompileHints() const
{
    return m_script.get() ? V8Operations::compileHints(m_script.get()) : std::vector<int>();
}

Local<CompileHintsCollector> Script::GetCompileHintsCollector() const
{
    return owner()->makeLocal<CompileHintsCollector>(m_script.get());
}

std::vector<int> CompileHintsCollector::GetCompileHints(Isolate* isolate) const
{
    return isolate == owner() && m_script.get() ? V8Operations::compileHints(m_script.get()) : std::vector<int>();
}

Local<Value> Script::GetResourceName() const
{
    if (!m_script.get())
        return {};
    return detail::scriptOrigin(owner(), m_script.get()).ResourceName();
}

int UnboundScript::GetId() const { return m_script.get() ? V8Operations::scriptInfo(m_script.get()).id : kNoScriptId; }

Local<Value> UnboundScript::GetScriptName() const
{
    if (!m_script.get())
        return {};
    return detail::scriptOrigin(owner(), m_script.get()).ResourceName();
}

Local<Script> UnboundScript::BindToCurrentContext()
{
    auto context = owner()->GetCurrentContext();
    if (context.IsEmpty())
        return {};
    if (auto* target = m_function.get()) {
        if (!target->isString())
            return owner()->makeLocal<Script>(m_script.get(), target);
        if (!target->asString()->length() || !m_script.get())
            return {};
        auto origin = detail::scriptOrigin(owner(), m_script.get());
        Local<Script> literal;
        Local<Value> function;
        if (!Script::Compile(context, owner()->wrapValue(target).As<String>(), &origin).ToLocal(&literal)
            || !literal->Run(context).ToLocal(&function) || !function->IsFunction())
            return {};
        return owner()->makeLocal<Script>(m_script.get(), function->escargotValue());
    }
    if (context->escargotContext() == m_script.get()->context() && !m_script.get()->isExecuted())
        return owner()->makeLocal<Script>(m_script.get());
    auto origin = detail::scriptOrigin(owner(), m_script.get());
    Local<Script> script;
    if (!Script::CompileSource(context, m_script.get()->source(), &origin).ToLocal(&script))
        return {};
    V8Operations::inheritCompileHints(script->m_script.get(), m_script.get());
    return script;
}

bool ScriptCompiler::applyCompileOptions(Local<Context> context, Escargot::ScriptRef* script, CompileOptions options, CompileHintCallback callback, void* data)
{
    if (options == kNoCompileOptions || options == kConsumeCodeCache)
        return true;
    std::function<bool(int)> consume;
    if ((options & kConsumeCompileHints) && callback)
        consume = [=](int position) { return callback(position, data); };
    const V8Operations::CompileOptions configuration{
        !!(options & kProduceCompileHints),
        !!(options & kEagerCompile),
        !!(options & kFollowCompileHintsMagicComment),
        !!(options & kFollowCompileHintsPerFunctionMagicComment),
        std::move(consume)
    };
    auto result = Escargot::Evaluator::executeWithDeferredSource(context->escargotContext(), V8Operations::configureCompilation, script, &configuration);
    if (!result.isSuccessful())
        context->GetIsolate()->setException(result);
    return result.isSuccessful();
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

    detail::CompilationTimer timer(source->m_details.foreground_time_in_microseconds);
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
            info.functionBodyOffset = static_cast<int>(script->sourceCode()->length() - body->length() - 3);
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

Local<Value> Function::GetName() const
{
    auto* isolate = GetIsolate();
    auto context = isolate->GetCurrentContext();
    if (!context.IsEmpty()) {
        auto self = isolate->wrapValue(escargotValue()).As<Object>();
        Local<Value> overrideName;
        if (self->GetPrivate(context, Private::ForApi(isolate, String::NewFromUtf8Literal(isolate, "v8.Function.name"))).ToLocal(&overrideName)
            && overrideName->IsString())
            return overrideName;
    }
    return readFunctionName(this, V8Operations::FunctionName::Name);
}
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

MaybeLocal<UnboundScript> Function::GetUnboundScript() const
{
    auto target = V8Operations::unboundFunctionTarget(escargotValue());
    if (!target)
        return {};
    auto location = V8Operations::functionInfo(escargotValue());
    return owner()->makeLocal<UnboundScript>(location.script, target.value());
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
