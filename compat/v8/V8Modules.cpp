/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

#include <algorithm>
#include <unordered_set>

namespace v8 {

using Escargot::V8Operations;

namespace {

struct SyntheticModuleSteps final : V8Operations::SyntheticModuleData {
    explicit SyntheticModuleSteps(Module::SyntheticModuleEvaluationSteps callback)
        : SyntheticModuleData(run)
        , steps(callback)
    {
    }

    static Escargot::OptionalRef<Escargot::ValueRef> run(SyntheticModuleData* data,
                                                         Escargot::ExecutionStateRef* state, Escargot::ScriptRef* script)
    {
        auto* isolate = Isolate::GetCurrent();
        HandleScope handles(isolate);
        detail::CallbackStateScope callback(state);
        auto context = isolate->GetCurrentContext();
        auto result = static_cast<SyntheticModuleSteps*>(data)->steps(context, isolate->makeLocal<Module>(script));
        if (auto error = isolate->takeException())
            return error.value();
        if (result.IsEmpty())
            return Escargot::ErrorObjectRef::create(state, Escargot::ErrorObjectRef::Code::TypeError,
                                                    Escargot::StringRef::createFromASCII("Synthetic module evaluation failed"));
        return nullptr;
    }

    Module::SyntheticModuleEvaluationSteps steps;
};

class ModuleRequestArray final : public FixedArray {
public:
    explicit ModuleRequestArray(Escargot::ScriptRef* script, Escargot::ValueVectorRef* storage = Escargot::ValueVectorRef::create(0))
        : FixedArray(storage)
        , m_script(script)
    {
    }
    Optional<detail::StoredField*> storeField() const override
    {
        return detail::StoredField::create([script = m_script.get(), storage = values()] { return new ModuleRequestArray(script, storage); });
    }
    Data* clone() const override { return new ModuleRequestArray(m_script.get(), values()); }
    int Length() const override { return static_cast<int>(m_script.get()->moduleRequestsLength()); }
    Local<Data> Get(Local<Context>, int index) const override
    {
        if (index < 0 || index >= Length())
            return {};
        return owner()->makeLocal<ModuleRequest>(m_script.get(), index);
    }

private:
    mutable Escargot::PersistentRefHolder<Escargot::ScriptRef> m_script;
};

} // namespace

const void* ModuleRequest::identity() const
{
    return V8Operations::moduleRequest(m_script.get(), m_index).identity;
}

Local<String> ModuleRequest::GetSpecifier() const
{
    return owner()->wrapValue(m_script.get()->moduleRequest(m_index)).As<String>();
}

int ModuleRequest::GetSourceOffset() const
{
    return V8Operations::moduleRequest(m_script.get(), m_index).specifierOffset;
}

Local<FixedArray> ModuleRequest::GetImportAttributes() const
{
    auto info = V8Operations::moduleRequest(m_script.get(), m_index);
    bool hasType = info.type != Escargot::PlatformRef::ModuleES;
    auto* attrs = Escargot::ValueVectorRef::create(hasType ? 3 : 0);
    if (hasType) {
        attrs->set(0, Escargot::StringRef::createFromASCII("type"));
        attrs->set(1, info.type == Escargot::PlatformRef::ModuleJSON ? Escargot::StringRef::createFromASCII("json") : Escargot::StringRef::createFromASCII("text"));
        attrs->set(2, Escargot::ValueRef::create(info.attributeOffset));
    }
    return owner()->makeLocal<FixedArray>(attrs);
}

MaybeLocal<Module> ScriptCompiler::CompileModule(Isolate* isolate, Source* source, CompileOptions options, NoCacheReason)
{
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty() || !source || source->source_string().IsEmpty() || !CompileOptionsIsValid(options))
        return {};
    detail::CompilationTimer timer(source->m_details.foreground_time_in_microseconds);
    source->checkCache(options);
    auto* text = Escargot::ScriptSourceRef::createFromString(source->source_string()->escargotValue()->asString());
    auto result = compileModuleSource(context, text, source->origin());
    Local<Module> module;
    if (!result.ToLocal(&module)
        || !applyCompileOptions(context, module->m_script.get(), options, source->m_compileHint.value_or(nullptr), source->m_hintData.value_or(nullptr)))
        return {};
    isolate->noteExternalSource(source->source_string());
    return module;
}

MaybeLocal<Module> ScriptCompiler::compileModuleSource(Local<Context> context, Escargot::ScriptSourceRef* text, const ScriptOrigin& origin)
{
    auto* isolate = context->GetIsolate();
    const auto& name = origin.resourceName();
    auto parsed = context->escargotContext()->scriptParser()->initializeScript(
        text, Escargot::StringRef::createFromUTF8(name.data(), name.size()), true);
    if (!parsed.isSuccessful()) {
        isolate->reportParseError(context, text, &origin, parsed);
        return {};
    }
    auto* script = parsed.script.value();
    detail::attachScriptOrigin(script, &origin);
    V8Operations::setImportMetaInitializer(script, Isolate::initializeImportMeta);
    isolate->dispatchCodeEvents();
    return isolate->makeLocal<Module>(script);
}

Module::Status Module::GetStatus() const
{
    return static_cast<Status>(m_script.get()->moduleStatus());
}

Local<Value> Module::GetException() const
{
    if (GetStatus() != kErrored)
        return {};
    return owner()->wrapValue(m_script.get()->moduleEvaluationError());
}

Local<FixedArray> Module::GetModuleRequests() const
{
    return owner()->makeLocal<ModuleRequestArray>(m_script.get());
}

int Module::GetModuleRequestsLength() const
{
    return static_cast<int>(m_script.get()->moduleRequestsLength());
}

Local<String> Module::GetModuleRequest(int index) const
{
    if (index < 0 || index >= GetModuleRequestsLength())
        return {};
    return owner()->wrapValue(m_script.get()->moduleRequest(index)).As<String>();
}

Location Module::GetModuleRequestLocation(int index) const
{
    if (index < 0 || index >= GetModuleRequestsLength())
        return {};
    return SourceOffsetToLocation(V8Operations::moduleRequest(m_script.get(), index).specifierOffset);
}

int Module::ScriptId() const
{
    return V8Operations::scriptInfo(m_script.get()).id;
}

int Module::GetIdentityHash() const
{
    auto address = reinterpret_cast<uintptr_t>(m_script.get());
    return static_cast<int>((address >> 3) & 0x3fffffff) + 1;
}

bool Module::IsSourceTextModule() const
{
    return !IsSyntheticModule();
}

bool Module::IsSyntheticModule() const
{
    return V8Operations::isSyntheticModule(m_script.get());
}

bool Module::HasTopLevelAwait() const
{
    return V8Operations::hasTopLevelAwait(m_script.get());
}

bool Module::IsGraphAsync() const
{
    std::unordered_set<Escargot::ScriptRef*> visited;
    std::vector<Escargot::ScriptRef*> pending{ m_script.get() };
    while (!pending.empty()) {
        auto* script = pending.back();
        pending.pop_back();
        if (!visited.insert(script).second)
            continue;
        if (V8Operations::hasTopLevelAwait(script))
            return true;
        for (size_t i = 0; i < script->moduleRequestsLength(); ++i) {
            auto target = V8Operations::moduleRequest(script, i).resolved;
            if (target.hasValue())
                pending.push_back(target.value());
        }
    }
    return false;
}

std::pair<LocalVector<Module>, LocalVector<Message>> Module::GetStalledTopLevelAwaitMessages(Isolate* isolate)
{
    LocalVector<Module> modules(isolate);
    LocalVector<Message> messages(isolate);
    std::unordered_set<Escargot::ScriptRef*> visited;
    std::vector<Escargot::ScriptRef*> pending{ m_script.get() };
    while (!pending.empty()) {
        auto* script = pending.back();
        pending.pop_back();
        if (!visited.insert(script).second)
            continue;
        auto location = V8Operations::stalledAwait(script);
        if (location.index != SIZE_MAX) {
            Message::Source source;
            source.script = std::make_shared<Escargot::PersistentRefHolder<Escargot::ScriptRef>>(script);
            source.index = location.index;
            modules.push_back(isolate->makeLocal<Module>(script));
            messages.push_back(isolate->makeLocal<Message>(isolate, "Top-level await promise never resolved", std::string(),
                                                           std::move(source), location.line, location.column - 1, StackTrace::Capture(), false));
            continue;
        }
        // Visit dependencies in source order and report only the modules
        // actually suspended, excluding parents waiting for their imports.
        for (size_t i = script->moduleRequestsLength(); i > 0; --i) {
            auto target = V8Operations::moduleRequest(script, i - 1).resolved;
            if (target.hasValue())
                pending.push_back(target.value());
        }
    }
    return { std::move(modules), std::move(messages) };
}

Local<UnboundModuleScript> Module::GetUnboundModuleScript()
{
    return owner()->makeLocal<UnboundModuleScript>(m_script.get());
}

MaybeLocal<Value> Module::Evaluate(Local<Context> context)
{
    auto status = GetStatus();
    if (context.IsEmpty() || context->escargotContext() != m_script.get()->context()
        || (status != kInstantiated && status != kEvaluated && status != kErrored))
        return {};
    Escargot::V8Activity activity(context->GetIsolate()->escargotVM(), Escargot::V8Activity::Kind::Execute);
    return detail::evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::evaluateModule(state, m_script.get());
    });
}

Local<Value> Module::GetModuleNamespace()
{
    if (GetStatus() < kInstantiated)
        return {};
    auto context = owner()->GetCurrentContext();
    if (context.IsEmpty() || context->escargotContext() != m_script.get()->context())
        context = owner()->makeLocal<Context>(owner(), m_script.get()->context());
    return detail::evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
               return m_script.get()->moduleNamespace(state);
           })
        .FromMaybe({});
}

Maybe<bool> Module::InstantiateModule(Local<Context> context, ResolveCallback callback)
{
    return instantiate(context, [&](Local<Module> referrer, Local<ModuleRequest> request) {
        return callback ? callback(context, request->GetSpecifier(), referrer) : MaybeLocal<Module>();
    });
}

Maybe<bool> Module::InstantiateModule(Local<Context> context, ResolveModuleCallback callback, ResolveSourceCallback)
{
    return instantiate(context, [&](Local<Module> referrer, Local<ModuleRequest> request) {
        return callback ? callback(context, request->GetSpecifier(), request->GetImportAttributes(), referrer) : MaybeLocal<Module>();
    });
}

template <typename Resolve>
Maybe<bool> Module::instantiate(Local<Context> context, Resolve resolve)
{
    if (context.IsEmpty() || context->escargotContext() != m_script.get()->context())
        return {};
    if (GetStatus() >= kInstantiated)
        return Just(true);
    if (GetStatus() != kUninstantiated)
        return {};

    HandleScope handles(owner());
    std::unordered_set<Escargot::ScriptRef*> visited;
    auto result = detail::evaluateBoolean(context, [&](Escargot::ExecutionStateRef* state) {
        // The engine may load an edge repeatedly for linking, re-exports
        // and evaluation. Resolve it once and retain it with the referrer.
        std::vector<Local<Module>> pending{ owner()->makeLocal<Module>(m_script.get()) };
        while (!pending.empty()) {
            auto referrer = pending.back();
            pending.pop_back();
            auto* script = referrer->m_script.get();
            if (referrer->GetStatus() != kUninstantiated || !visited.insert(script).second)
                continue;
            auto first = pending.size();
            for (size_t i = 0; i < script->moduleRequestsLength(); ++i) {
                auto request = owner()->makeLocal<ModuleRequest>(script, i);
                Local<Module> target;
                auto module = resolve(referrer, request);
                if (auto exception = owner()->takeException()) {
                    state->throwException(exception.value());
                    return false;
                }
                if (!module.ToLocal(&target) || target->m_script.get()->context() != context->escargotContext()) {
                    state->throwException(Escargot::ErrorObjectRef::create(state, Escargot::ErrorObjectRef::Code::TypeError,
                                                                           Escargot::StringRef::createFromASCII("Invalid module resolution")));
                    return false;
                }
                V8Operations::resolveModule(script, i, target->m_script.get());
                pending.push_back(target);
            }
            std::reverse(pending.begin() + first, pending.end());
        }
        m_script.get()->moduleInstantiate(state);
        return true;
    });

    if (!result.FromMaybe(false)) {
        for (auto* script : visited) {
            if (script->moduleStatus() == Escargot::ScriptRef::Uninstantiated) {
                for (size_t i = 0; i < script->moduleRequestsLength(); ++i)
                    V8Operations::resolveModule(script, i, nullptr);
            }
        }
    }
    return result;
}

Local<Module> Module::CreateSyntheticModule(Isolate* isolate, Local<String> name,
                                            const MemorySpan<const Local<String>>& exports, SyntheticModuleEvaluationSteps evaluate)
{
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty() || name.IsEmpty() || !evaluate || (exports.size() && !exports.data()))
        return {};
    auto* names = Escargot::ValueVectorRef::create(exports.size());
    for (size_t i = 0; i < exports.size(); ++i) {
        if (exports[i].IsEmpty())
            return {};
        names->set(i, exports[i]->escargotValue());
    }
    auto* data = new (Escargot::Memory::gcMalloc(sizeof(SyntheticModuleSteps))) SyntheticModuleSteps(evaluate);
    auto* script = V8Operations::createSyntheticModule(context->escargotContext(), name->escargotValue()->asString(), names, data);
    return isolate->makeLocal<Module>(script);
}

Maybe<bool> Module::SetSyntheticModuleExport(Isolate* isolate, Local<String> name, Local<Value> value)
{
    if (isolate != owner() || !IsSyntheticModule() || GetStatus() < kInstantiated || name.IsEmpty() || value.IsEmpty())
        return {};
    return detail::evaluateBoolean(isolate->GetCurrentContext(), [&](Escargot::ExecutionStateRef* state) {
        return V8Operations::setSyntheticExport(state, m_script.get(), name->escargotValue()->asString(), value->escargotValue());
    });
}

} // namespace v8
