/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "V8CompatInternal.h"
#include "wasm/WASMModuleData.h"

#include <cstdio>
#include <cstring>

namespace v8 {

using WasmOps = Escargot::V8Operations;

size_t V8::GetWasmMemoryReservationSizeInBytes(WasmMemoryType type, size_t byteCapacity)
{
    // Walrus grows its mapping up to the declared capacity and needs no
    // guard regions. Memory32 addresses at most 4 GiB of linear memory.
#if defined(ENABLE_WASM)
    constexpr uint64_t memory32Limit = UINT64_C(1) << 32;
    if (type == WasmMemoryType::kMemory32 && byteCapacity > memory32Limit)
        return static_cast<size_t>(memory32Limit);
#endif
    return byteCapacity;
}

bool V8::EnableWebAssemblyTrapHandler(bool)
{
    // Walrus performs explicit bounds checks and never installs a V8 signal handler.
    return false;
}

namespace {

std::string moduleUrl(const Escargot::WASMModuleData& data)
{
    const auto& bytes = data.bytes;
    // V8 names anonymous scripts with the packed 30-bit string hash of
    // their wire bytes, using the length directly for long inputs.
    uint32_t hash = static_cast<uint32_t>(bytes.size());
    if (bytes.size() <= 16383) {
        hash = 0;
        for (uint8_t b : bytes) {
            hash += b;
            hash *= 1025;
            hash ^= hash >> 6;
        }
        hash *= 9;
        hash ^= hash >> 11;
        hash = (hash * 32769) & 0x3fffffff;
        if (!hash)
            hash = 27;
    }
    char suffix[9];
    std::snprintf(suffix, sizeof(suffix), "%08x", static_cast<unsigned>((hash << 2) | 2));
    std::string url = "wasm://wasm/";
    using Span = Escargot::WASMModuleData::Span;
    data.visitCustomSections([&](Span key, Span section, Span) {
        if (key.size != 4 || std::memcmp(key.bytes, "name", 4) != 0)
            return true;
        uint8_t kind;
        while (section.readByte(kind)) {
            Span field = section;
            if (!section.readPayload(field))
                break;
            Span name = field;
            if (!kind && field.readPayload(name)) {
                if (name.size) {
                    url.append(reinterpret_cast<const char*>(name.bytes), name.size);
                    url += '-';
                }
                return false;
            }
        }
        return true;
    });
    return url + suffix;
}

} // namespace

CompiledWasmModule::CompiledWasmModule(std::shared_ptr<const Escargot::WASMModuleData> data)
    : m_data(std::move(data))
{
    // A borrowed VM may contain modules created before the adapter was
    // attached. Their original wire bytes are unavailable.
    if (m_data)
        m_url = m_data->url.empty() ? moduleUrl(*m_data) : m_data->url;
}

MemorySpan<const uint8_t> CompiledWasmModule::GetWireBytesRef() const
{
    if (!m_data)
        return {};
    return { m_data->bytes.data(), m_data->bytes.size() };
}

const std::string& CompiledWasmModule::source_url() const
{
    return m_url;
}

bool Value::IsWasmMemoryObject() const
{
#if defined(ENABLE_WASM)
    return WasmOps::isWasmMemory(escargotValue());
#else
    return false;
#endif
}

bool Value::IsWasmModuleObject() const
{
#if defined(ENABLE_WASM)
    return WasmOps::isWasmModule(escargotValue());
#else
    return false;
#endif
}

Local<ArrayBuffer> WasmMemoryObject::Buffer()
{
#if defined(ENABLE_WASM)
    return owner()->wrapValue(WasmOps::wasmBuffer(escargotValue())).As<ArrayBuffer>();
#else
    return {};
#endif
}

MaybeLocal<WasmModuleObject> WasmModuleObject::Compile(Isolate* isolate, MemorySpan<const uint8_t> wireBytes)
{
#if defined(ENABLE_WASM)
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty() || (!wireBytes.empty() && !wireBytes.data()))
        return {};
    auto data = std::make_shared<Escargot::WASMModuleData>();
    if (!wireBytes.empty())
        data->bytes.assign(wireBytes.begin(), wireBytes.end());
    auto result = detail::evaluate(context, [&](Escargot::ExecutionStateRef* state) {
        if (!Isolate::checkWasmCodeGeneration(state, false))
            return Escargot::ValueRef::createUndefined();
        return WasmOps::compileWasm(state, data);
    });
    if (result && result.value()->isObject())
        return isolate->wrapValue(result.value()).As<WasmModuleObject>();
#endif
    return {};
}

MaybeLocal<WasmModuleObject> WasmModuleObject::FromCompiledModule(Isolate* isolate, const CompiledWasmModule& module)
{
#if defined(ENABLE_WASM)
    auto context = isolate->GetCurrentContext();
    if (!context.IsEmpty() && module.m_data) {
        return detail::evaluateLocal<WasmModuleObject>(context, [&](Escargot::ExecutionStateRef* state) {
            return WasmOps::compileWasm(state, module.m_data);
        });
    }
#endif
    return {};
}

CompiledWasmModule WasmModuleObject::GetCompiledModule()
{
#if defined(ENABLE_WASM)
    return CompiledWasmModule(WasmOps::wasmModuleData(escargotValue()));
#else
    detail::Failure::fatal(__FILE__, __LINE__, "WebAssembly is disabled");
#endif
}

#if defined(ENABLE_WASM)
static Local<Value> makeWasmError(WasmOps::WasmError kind, Local<String> message, Local<Value> options, Isolate* isolate)
{
    if (!isolate)
        isolate = Isolate::GetCurrent();
    if (!isolate || message.IsEmpty())
        return {};
    auto context = isolate->GetCurrentContext();
    if (context.IsEmpty())
        return {};
    return detail::evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
               auto* error = WasmOps::wasmError(state, kind, message->escargotValue()->asString());
               if (!options.IsEmpty())
                   WasmOps::setErrorCause(state, error, options->escargotValue());
               return error;
           })
        .FromMaybe({});
}
#endif

Local<Value> Exception::WasmCompileError(Local<String> message, Local<Value> options)
{
#if defined(ENABLE_WASM)
    return makeWasmError(WasmOps::WasmError::Compile, message, options, Isolate::GetCurrent());
#else
    return {};
#endif
}

Local<Value> Exception::WasmCompileError(Local<String> message, Isolate* isolate)
{
#if defined(ENABLE_WASM)
    return makeWasmError(WasmOps::WasmError::Compile, message, {}, isolate);
#else
    return {};
#endif
}

Local<Value> Exception::WasmLinkError(Local<String> message, Local<Value> options)
{
#if defined(ENABLE_WASM)
    return makeWasmError(WasmOps::WasmError::Link, message, options, Isolate::GetCurrent());
#else
    return {};
#endif
}

Local<Value> Exception::WasmLinkError(Local<String> message, Isolate* isolate)
{
#if defined(ENABLE_WASM)
    return makeWasmError(WasmOps::WasmError::Link, message, {}, isolate);
#else
    return {};
#endif
}

Local<Value> Exception::WasmRuntimeError(Local<String> message, Local<Value> options)
{
#if defined(ENABLE_WASM)
    return makeWasmError(WasmOps::WasmError::Runtime, message, options, Isolate::GetCurrent());
#else
    return {};
#endif
}

Local<Value> Exception::WasmRuntimeError(Local<String> message, Isolate* isolate)
{
#if defined(ENABLE_WASM)
    return makeWasmError(WasmOps::WasmError::Runtime, message, {}, isolate);
#else
    return {};
#endif
}

class WasmStreaming::WasmStreamingImpl {
public:
    WasmStreamingImpl(Isolate* isolate, Local<Context> context, Local<Promise::Resolver> resolver)
        : isolate(isolate)
        , context(isolate, context)
        , resolver(isolate, resolver)
    {
    }

    Isolate* isolate;
    Global<Context> context;
    Global<Promise::Resolver> resolver;
    std::shared_ptr<Escargot::WASMModuleData> data = std::make_shared<Escargot::WASMModuleData>();
    bool forInstantiation = false;
    std::shared_ptr<Client> client;
    std::function<void(CompiledWasmModule)> onSerializable;
};

WasmStreaming::WasmStreaming(std::unique_ptr<WasmStreamingImpl> impl)
    : m_impl(std::move(impl))
{
}

WasmStreaming::~WasmStreaming() = default;

void WasmStreaming::OnBytesReceived(const uint8_t* bytes, size_t size)
{
    if (m_impl && size && bytes)
        m_impl->data->bytes.insert(m_impl->data->bytes.end(), bytes, bytes + size);
}

void WasmStreaming::SetUrl(const char* url, size_t length)
{
    if (m_impl && url)
        m_impl->data->url.assign(url, length);
}

bool WasmStreaming::SetCompiledModuleBytes(const uint8_t*, size_t)
{
    // Walrus accepts only the portable bytes supplied by OnBytesReceived.
    return false;
}

void WasmStreaming::SetClient(std::shared_ptr<Client> client)
{
    if (m_impl)
        m_impl->client = std::move(client);
}

void WasmStreaming::SetMoreFunctionsCanBeSerializedCallback(std::function<void(CompiledWasmModule)> callback)
{
    // Walrus has no native serialization tier. Keep the registration
    // alive for the stream without advertising a spurious cache entry.
    if (m_impl)
        m_impl->onSerializable = std::move(callback);
}

void WasmStreaming::Abort(MaybeLocal<Value> exception)
{
    auto stream = std::move(m_impl);
    Local<Value> reason;
    if (!stream || !exception.ToLocal(&reason))
        return;
    auto* isolate = stream->isolate;
    HandleScope scope(isolate);
    auto context = stream->context.Get(isolate);
    Context::Scope entered(context);
    auto resolver = stream->resolver.Get(isolate);
    if (stream->forInstantiation)
        resolver->Reject(context, reason);
    else
        isolate->resolveWasmPromise(context, resolver, reason, WasmAsyncSuccess::kFail);
}

void WasmStreaming::Finish(bool)
{
#if defined(ENABLE_WASM)
    auto stream = std::move(m_impl);
    if (!stream)
        return;
    auto* isolate = stream->isolate;
    HandleScope scope(isolate);
    auto context = stream->context.Get(isolate);
    Context::Scope entered(context);
    auto resolver = stream->resolver.Get(isolate);
    Local<Value> result;
    bool success;
    {
        TryCatch caught(isolate);
        success = detail::evaluateLocal<Value>(context, [&](Escargot::ExecutionStateRef* state) {
                      return WasmOps::compileWasm(state, stream->data, true);
                  }).ToLocal(&result);
        if (!success)
            result = caught.Exception();
    }
    if (result.IsEmpty())
        return;
    if (success && stream->client)
        stream->client->OnModuleCompiled(result.As<WasmModuleObject>()->GetCompiledModule());
    if (!stream->forInstantiation)
        isolate->resolveWasmPromise(context, resolver, result, success ? WasmAsyncSuccess::kSuccess : WasmAsyncSuccess::kFail);
    else if (success)
        resolver->Resolve(context, result);
    else
        resolver->Reject(context, result);
#endif
}

bool WasmStreaming::install(Local<Context> context)
{
    auto* isolate = context->GetIsolate();
    Local<Value> wasm;
    if (!context->Global()->Get(context, String::NewFromUtf8Literal(isolate, "WebAssembly")).ToLocal(&wasm))
        return false;
    if (!wasm->IsObject())
        return true;
    for (bool instantiate : { false, true }) {
        auto name = instantiate ? String::NewFromUtf8Literal(isolate, "instantiateStreaming")
                                : String::NewFromUtf8Literal(isolate, "compileStreaming");
        Local<Function> function;
        if (!Function::New(context, start, Boolean::New(isolate, instantiate), 1, ConstructorBehavior::kThrow).ToLocal(&function))
            return false;
        function->SetName(name);
        if (!wasm.As<Object>()->DefineOwnProperty(context, name, function, DontEnum).FromMaybe(false))
            return false;
    }
    return true;
}

bool WasmStreaming::allowed(Local<Context> context, Local<Promise::Resolver> resolver)
{
#if defined(ENABLE_WASM)
    auto* isolate = context->GetIsolate();
    Local<Value> reason;
    {
        TryCatch caught(isolate);
        if (detail::evaluateBoolean(context, [](Escargot::ExecutionStateRef* state) {
                return Isolate::checkWasmCodeGeneration(state, true);
            }).IsNothing()) {
            reason = caught.Exception();
        }
    }
    if (!reason.IsEmpty()) {
        isolate->resolveWasmPromise(context, resolver, reason, WasmAsyncSuccess::kFail);
        return false;
    }
    return true;
#else
    return false;
#endif
}

WasmModuleObjectBuilderStreaming::WasmModuleObjectBuilderStreaming(Isolate* isolate)
    : m_isolate(isolate)
    , m_stream(nullptr)
{
#if defined(ENABLE_WASM)
    HandleScope scope(isolate);
    auto context = isolate->GetCurrentContext();
    Local<Promise::Resolver> resolver;
    if (context.IsEmpty() || !Promise::Resolver::New(context).ToLocal(&resolver))
        return;
    m_promise.Reset(isolate, resolver->GetPromise());
    if (WasmStreaming::allowed(context, resolver))
        m_stream.m_impl = std::make_unique<WasmStreaming::WasmStreamingImpl>(isolate, context, resolver);
#endif
}

void WasmStreaming::start(const FunctionCallbackInfo<Value>& info)
{
#if defined(ENABLE_WASM)
    auto* isolate = info.GetIsolate();
    auto context = isolate->GetCurrentContext();
    Local<Promise::Resolver> resolver;
    if (!Promise::Resolver::New(context).ToLocal(&resolver))
        return;
    auto output = resolver->GetPromise();
    info.GetReturnValue().Set(output);
    if (!allowed(context, resolver))
        return;
    bool instantiate = info.Data()->IsTrue();
    if (instantiate) {
        if (!info[1]->IsUndefined() && !info[1]->IsObject()) {
            auto error = Exception::TypeError(String::NewFromUtf8Literal(isolate, "WebAssembly imports must be an object"));
            isolate->resolveWasmPromise(context, resolver, error, WasmAsyncSuccess::kFail);
            return;
        }
        auto promise = detail::evaluateLocal<Promise>(context, [&](Escargot::ExecutionStateRef* state) {
            return Escargot::WASMOperationsRef::instantiatePromiseOfModuleWithImportObject(
                state, output->escargotValue()->asPromiseObject(), info[1]->escargotValue());
        });
        if (!promise.ToLocal(&output))
            return;
        info.GetReturnValue().Set(output);
    }
    auto stream = std::make_shared<WasmStreaming>(std::make_unique<WasmStreamingImpl>(isolate, context, resolver));
    stream->m_impl->forInstantiation = instantiate;
    auto key = Object::New(isolate);
    auto callback = attach(isolate, key, stream);
    if (!callback) {
        stream->Abort(Exception::TypeError(String::NewFromUtf8Literal(isolate, "WebAssembly streaming callback unavailable")));
        return;
    }
    auto reject = [](const FunctionCallbackInfo<Value>& args) {
        if (auto stream = Unpack(args.GetIsolate(), args.Data()))
            stream->Abort(args[0]);
    };
    Local<Function> loaded, failed;
    Local<Promise::Resolver> input;
    if (!Function::New(context, callback.value(), key, 1, ConstructorBehavior::kThrow).ToLocal(&loaded)
        || !Function::New(context, reject, key, 1, ConstructorBehavior::kThrow).ToLocal(&failed)
        || !Promise::Resolver::New(context).ToLocal(&input)
        || !input->Resolve(context, info[0]).FromMaybe(false)
        || input->GetPromise()->Then(context, loaded, failed).IsEmpty())
        stream->Abort({});
#endif
}

} // namespace v8
