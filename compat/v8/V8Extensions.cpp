/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace v8 {
namespace {
class ExtensionSource final : public String::ExternalOneByteStringResource {
public:
    ExtensionSource(const char* source, int length)
        : m_text(source ? std::string(source, length < 0 ? std::strlen(source) : static_cast<size_t>(length)) : std::string())
    {
    }

    const char* data() const override { return m_text.data(); }
    size_t length() const override { return m_text.size(); }

private:
    std::string m_text;
};

std::mutex registryMutex;
std::vector<std::shared_ptr<Extension>> registry;

Local<String> latin1(Isolate* isolate, const std::string& bytes)
{
    return String::NewFromOneByte(isolate, reinterpret_cast<const uint8_t*>(bytes.data()),
                                  NewStringType::kNormal, static_cast<int>(bytes.size()))
        .FromMaybe({});
}

bool installExtension(Local<Context> context, Extension& extension, detail::ExtensionTemplates& templates)
{
    using Operations = Escargot::V8Operations;
    auto* isolate = context->GetIsolate();
    HandleScope scope(isolate);
    if (!extension.source_length())
        return true;
    std::string source(extension.source()->data(), extension.source_length());
    auto text = latin1(isolate, source);
    if (text.IsEmpty())
        return false;
    Escargot::OptionalRef<Escargot::ObjectRef> bindings;
    if (source.find("native") != std::string::npos) {
        std::vector<Operations::NativeDeclaration> declarations;
        if (!Operations::collectNativeDeclarations(context->escargotContext(), text->escargotValue()->asString(), declarations))
            return false;
        if (!declarations.empty()) {
            auto table = Object::New(isolate, Null(isolate), nullptr, nullptr, 0);
            if (table.IsEmpty())
                return false;
            bindings = table->escargotValue()->asObject();
            std::string prefix = "__native_";
            while (source.find(prefix) != std::string::npos)
                prefix.push_back('_');
            // The ordinary script compiler handles var scoping, closures
            // and lazy function parsing after each declaration is lowered.
            std::string lowered;
            size_t offset = 0;
            for (const auto& decl : declarations) {
                const auto name = source.substr(decl.nameStart, decl.nameEnd - decl.nameStart);
                const auto key = std::make_pair(&extension, name);
                auto localName = latin1(isolate, name);
                auto it = templates.find(key);
                if (it == templates.end()) {
                    auto shape = extension.GetNativeFunctionTemplate(isolate, localName);
                    if (shape.IsEmpty() || shape->owner() != isolate)
                        return false;
                    it = templates.try_emplace(key, shape->escargotFunctionTemplate()).first;
                }
                auto shape = isolate->makeLocal<FunctionTemplate>(it->second.get());
                Local<Function> function;
                if (!shape->GetFunction(context).ToLocal(&function))
                    return false;
                function->SetName(localName);
                auto binding = prefix + std::to_string(decl.start);
                if (!table->CreateDataProperty(context, latin1(isolate, binding), function).FromMaybe(false))
                    return false;
                lowered.append(source, offset, decl.start - offset);
                lowered += "var " + name + "=" + binding + ";";
                offset = decl.end;
            }
            lowered.append(source, offset);
            text = latin1(isolate, lowered);
            if (text.IsEmpty())
                return false;
        }
    }
    auto* name = Escargot::StringRef::createFromUTF8(extension.name(), std::strlen(extension.name()));
    return detail::evaluate(context, [&](Escargot::ExecutionStateRef* state) {
               return Operations::runExtension(state, text->escargotValue()->asString(), name, bindings);
           })
        .has_value();
}
} // namespace

Extension::Extension(const char* name, const char* source, int depCount, const char** deps, int sourceLength)
    : m_name(name)
    , m_source(std::make_unique<ExtensionSource>(source, sourceLength))
    , m_dependencyCount(deps && depCount > 0 ? depCount : 0)
{
    if (m_dependencyCount)
        m_dependencies = deps;
}

Extension::~Extension() = default;

void RegisterExtension(std::unique_ptr<Extension> extension)
{
    if (!extension)
        return;
    std::lock_guard<std::mutex> lock(registryMutex);
    registry.emplace_back(std::move(extension));
}

namespace detail {
void clearExtensions()
{
    std::vector<std::shared_ptr<Extension>> expired;
    std::lock_guard<std::mutex> lock(registryMutex);
    expired.swap(registry);
}

bool installExtensions(Local<Context> context, ExtensionConfiguration* configuration, ExtensionTemplates& templates)
{
    std::vector<std::shared_ptr<Extension>> available;
    {
        // Extensions may call into the embedder during installation.
        std::lock_guard<std::mutex> lock(registryMutex);
        if (!configuration && registry.empty())
            return true;
        available = registry;
    }
    std::unordered_map<std::string, Extension*> names;
    std::vector<Extension*> roots;
    for (const auto& extension : available) {
        names[extension->name()] = extension.get();
        if (extension->auto_enable())
            roots.push_back(extension.get());
    }
    if (configuration) {
        for (auto* name : *configuration) {
            auto it = names.find(name);
            if (it == names.end())
                return false;
            roots.push_back(it->second);
        }
    }

    struct Frame {
        Extension* extension;
        int next;
    };
    std::vector<Frame> path;
    std::unordered_set<Extension*> visiting;
    std::unordered_set<Extension*> installed;
    std::vector<Extension*> order;
    for (auto* root : roots) {
        if (installed.count(root))
            continue;
        visiting.insert(root);
        path.push_back({ root, 0 });
        while (!path.empty()) {
            auto& frame = path.back();
            auto* current = frame.extension;
            if (frame.next == current->dependency_count()) {
                path.pop_back();
                visiting.erase(current);
                installed.insert(current);
                order.push_back(current);
                continue;
            }
            auto dependency = names.find(current->dependencies()[frame.next++]);
            if (dependency == names.end())
                return false;
            auto* child = dependency->second;
            if (installed.count(child))
                continue;
            if (!visiting.insert(child).second)
                return false;
            path.push_back({ child, 0 });
        }
    }
    for (auto* extension : order) {
        if (!installExtension(context, *extension, templates))
            return false;
    }
    return true;
}
} // namespace detail
} // namespace v8
