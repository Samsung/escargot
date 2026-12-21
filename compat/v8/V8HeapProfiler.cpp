/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8-profiler.h"
#include "V8CompatInternal.h"

#include <rapidjson/writer.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace v8 {

using Ops = Escargot::V8Operations;
using NativeValue = Escargot::ValueRef;

// Synthetic roots precede JavaScript objects in every snapshot.
static constexpr uint32_t kGlobalHandleRoot = 1;
static constexpr uint32_t kLocalHandleRoot = 2;
static constexpr uint32_t kFirstObject = 3;

struct HeapProfiler::IdTable {
    struct Entry {
        Entry(NativeValue* value, SnapshotObjectId id)
            : ref(value)
            , id(id)
        {
            ref.setWeak();
        }
        Escargot::PersistentRefHolder<NativeValue> ref;
        SnapshotObjectId id;
    };

    std::unordered_map<NativeValue*, Entry> objects;
    SnapshotObjectId next = kFirstObject + 1;

    SnapshotObjectId assign(NativeValue* value)
    {
        auto it = objects.find(value);
        if (it != objects.end()) {
            if (it->second.ref.get())
                return it->second.id;
            objects.erase(it);
        }
        auto id = next++;
        objects.try_emplace(value, value, id);
        return id;
    }
};

HeapProfiler::HeapProfiler(Isolate* isolate)
    : m_isolate(isolate)
    , m_ids(new IdTable())
{
}

HeapProfiler::~HeapProfiler() = default;

// Hold a traced work list only while scanning. Snapshots keep copied names,
// sizes and numeric edges, and never retain any of the original JS objects.
class HeapSnapshotBuilder final : public Ops::HeapVisitor {
public:
    explicit HeapSnapshotBuilder(HeapSnapshot* snapshot)
        : m_snapshot(*snapshot)
        , m_pending(Escargot::ValueVectorRef::create())
    {
        m_snapshot.m_nodes.push_back(HeapGraphNode(snapshot, HeapGraphNode::kSynthetic, 1, intern(""), 0));
        for (const char* group : { "(Global handles)", "(Handle scope)" }) {
            auto index = static_cast<uint32_t>(m_snapshot.m_nodes.size());
            m_snapshot.m_nodes.push_back(HeapGraphNode(snapshot, HeapGraphNode::kSynthetic, index + 1, intern(group), 0));
            m_snapshot.m_nodes[0].m_edges.push_back(HeapGraphEdge(snapshot, HeapGraphEdge::kElement, 0, index, index));
        }
    }

    void root(Data* handle, Optional<std::string_view> retainer)
    {
        if (handle->IsContext()) {
            auto* ctx = static_cast<Context*>(handle)->escargotContext();
            if (m_contexts.insert(ctx).second) {
                ++m_localCount;
                Ops::visitContextRoots(ctx, *this);
            }
            if (retainer)
                global(ctx->globalObject(), retainer.value(), false);
        } else if (handle->IsValue()) {
            auto value = handle->nativeValue();
            if (!value || !value.value()->isPointerValue())
                return;
            if (retainer) {
                global(value.value(), retainer.value(), static_cast<Value*>(handle)->isWeakReference());
            } else {
                m_current = kLocalHandleRoot;
                edge(HeapGraphEdge::kInternal, intern(std::to_string(++m_localCount)), value.value());
                m_current = 0;
            }
        }
    }

    void visit()
    {
        for (size_t i = 0; i < m_pending.get()->size(); ++i) {
            auto* value = m_pending.get()->at(i);
            if (value->isObject()) {
                m_current = static_cast<uint32_t>(i + kFirstObject);
                Ops::visitObjectEdges(value->asObject(), *this);
            }
        }
        // A weak handle alone must never make an object reachable.
        for (auto& weak : m_weak) {
            auto target = m_nodes.find(weak.value.get());
            if (target != m_nodes.end()) {
                m_snapshot.m_nodes[kGlobalHandleRoot].m_edges.push_back(
                    HeapGraphEdge(&m_snapshot, HeapGraphEdge::kWeak, kGlobalHandleRoot, target->second, weak.name));
            }
        }
    }

private:
    struct WeakEdge {
        Escargot::PersistentRefHolder<NativeValue> value;
        uint32_t name;
    };
    std::vector<WeakEdge> m_weak;
    size_t m_localCount = 0;
    size_t m_globalCount = 0;

    void global(NativeValue* value, std::string_view label, bool weak)
    {
        auto name = std::to_string(++m_globalCount);
        if (weak) {
            WeakEdge pending{ value, intern(name) };
            pending.value.setWeak();
            m_weak.push_back(std::move(pending));
            return;
        }
        if (!label.empty()) {
            name += " / ";
            name += label;
        }
        // Even aliases retain independent edges and annotations.
        m_current = kGlobalHandleRoot;
        edge(HeapGraphEdge::kInternal, intern(name), value);
        m_current = 0;
    }

    uint32_t intern(const std::string& name)
    {
        auto entry = m_names.try_emplace(name, static_cast<uint32_t>(m_names.size()));
        if (entry.second)
            m_snapshot.m_strings.push_back(name);
        return entry.first->second;
    }

    using NodeType = HeapGraphNode::Type;
    std::pair<NodeType, uint32_t> describe(NativeValue* value)
    {
        if (value->isString())
            return { HeapGraphNode::kString, intern(value->asString()->toStdUTF8String(Escargot::StringRef::ReplaceInvalidUtf8)) };
        if (value->isSymbol())
            return { HeapGraphNode::kSymbol, intern("Symbol") };
        if (value->isBigInt())
            return { HeapGraphNode::kBigInt, intern("BigInt") };
        if (value->isArrayObject())
            return { HeapGraphNode::kArray, intern("Array") };
        if (value->isRegExpObject())
            return { HeapGraphNode::kRegExp, intern("RegExp") };
        if (value->isProxyObject())
            return { HeapGraphNode::kObject, intern("Proxy") };
        if (value->isCallable())
            return { HeapGraphNode::kClosure, intern("Function") };
        if (value->isArrayBufferObject())
            return { HeapGraphNode::kObject, intern("ArrayBuffer") };
        if (value->isSharedArrayBufferObject())
            return { HeapGraphNode::kObject, intern("SharedArrayBuffer") };
        if (value->isMapObject())
            return { HeapGraphNode::kObject, intern("Map") };
        if (value->isSetObject())
            return { HeapGraphNode::kObject, intern("Set") };
        if (value->isPromiseObject())
            return { HeapGraphNode::kObject, intern("Promise") };
        if (value->isTypedArrayObject())
            return { HeapGraphNode::kObject, intern("TypedArray") };
        return { HeapGraphNode::kObject, intern("Object") };
    }

    void edge(HeapGraphEdge::Type type, uint32_t name, NativeValue* value)
    {
        auto result = m_nodes.try_emplace(value, static_cast<uint32_t>(m_snapshot.m_nodes.size()));
        if (result.second) {
            m_pending.get()->pushBack(value);
            auto id = m_snapshot.m_profiler->m_ids->assign(value);
            m_snapshot.m_maxId = std::max(id, m_snapshot.m_maxId);
            auto desc = describe(value);
            m_snapshot.m_nodes.push_back(HeapGraphNode(&m_snapshot, desc.first, id, desc.second, Ops::shallowSize(value)));
        }
        m_snapshot.m_nodes[m_current].m_edges.push_back(HeapGraphEdge(&m_snapshot, type, m_current, result.first->second, name));
    }

    void property(Escargot::StringRef* name, NativeValue* target) override
    {
        edge(HeapGraphEdge::kProperty, intern(name->toStdUTF8String(Escargot::StringRef::ReplaceInvalidUtf8)), target);
    }
    void variable(Escargot::StringRef* name, NativeValue* target) override
    {
        edge(HeapGraphEdge::kContextVariable, intern(name->toStdUTF8String(Escargot::StringRef::ReplaceInvalidUtf8)), target);
    }
    void element(uint32_t index, NativeValue* target) override
    {
        edge(HeapGraphEdge::kElement, index, target);
    }
    void internal(const char* name, NativeValue* target) override
    {
        edge(HeapGraphEdge::kInternal, intern(name), target);
    }

    HeapSnapshot& m_snapshot;
    Escargot::PersistentRefHolder<Escargot::ValueVectorRef> m_pending;
    std::unordered_set<Escargot::ContextRef*> m_contexts;
    std::unordered_map<NativeValue*, uint32_t> m_nodes;
    std::unordered_map<std::string, uint32_t> m_names;
    uint32_t m_current = 0;
};

const HeapSnapshot* HeapProfiler::TakeHeapSnapshot()
{
    auto& entries = m_ids->objects;
    for (auto it = entries.begin(); it != entries.end();) {
        if (!it->second.ref.get())
            it = entries.erase(it);
        else
            ++it;
    }
    std::unique_ptr<HeapSnapshot> snapshot(new HeapSnapshot(this));
    HeapSnapshotBuilder builder(snapshot.get());
    m_isolate->visitHeapRoots([&](Data* handle, Optional<std::string_view> label) { builder.root(handle, label); });
    builder.visit();
    m_snapshots.push_back(std::move(snapshot));
    return m_snapshots.back().get();
}

const HeapSnapshot* HeapProfiler::GetHeapSnapshot(int index)
{
    return index >= 0 && index < GetSnapshotCount() ? m_snapshots[index].get() : nullptr;
}

void HeapProfiler::DeleteAllHeapSnapshots()
{
    m_snapshots.clear();
}

SnapshotObjectId HeapProfiler::GetObjectId(Local<Value> value)
{
    if (!value.IsEmpty() && value->owner() == m_isolate) {
        auto it = m_ids->objects.find(value->escargotValue());
        if (it != m_ids->objects.end() && it->second.ref.get())
            return it->second.id;
    }
    return kUnknownObjectId;
}

Local<Value> HeapProfiler::FindObjectById(SnapshotObjectId id)
{
    for (auto& item : m_ids->objects) {
        if (item.second.id == id && item.second.ref.get())
            return m_isolate->wrapValue(item.second.ref.get());
    }
    return {};
}

void HeapProfiler::ClearObjectIds()
{
    m_ids->objects.clear();
}

void HeapSnapshot::Delete()
{
    auto& snapshots = m_profiler->m_snapshots;
    auto it = std::find_if(snapshots.begin(), snapshots.end(), [this](const auto& p) { return p.get() == this; });
    if (it != snapshots.end())
        snapshots.erase(it);
}

const HeapGraphNode* HeapSnapshot::GetNode(int index) const
{
    return index >= 0 && index < GetNodesCount() ? &m_nodes[index] : nullptr;
}

const HeapGraphNode* HeapSnapshot::GetNodeById(SnapshotObjectId id) const
{
    for (const auto& node : m_nodes) {
        if (node.GetId() == id)
            return &node;
    }
    return nullptr;
}

Local<String> HeapSnapshot::stringAt(uint32_t index) const
{
    const auto& name = m_strings[index];
    return String::NewFromUtf8(m_profiler->m_isolate, name.data(), NewStringType::kNormal, static_cast<int>(name.size())).ToLocalChecked();
}

const HeapGraphEdge* HeapGraphNode::GetChild(int index) const
{
    return index >= 0 && index < GetChildrenCount() ? &m_edges[index] : nullptr;
}

Local<String> HeapGraphNode::GetName() const
{
    return m_snapshot->stringAt(m_name);
}

Local<Value> HeapGraphEdge::GetName() const
{
    if (m_type == kElement)
        return Integer::NewFromUnsigned(m_snapshot->m_profiler->m_isolate, m_name);
    return m_snapshot->stringAt(m_name);
}

const HeapGraphNode* HeapGraphEdge::GetFromNode() const
{
    return m_snapshot->GetNode(m_from);
}

const HeapGraphNode* HeapGraphEdge::GetToNode() const
{
    return m_snapshot->GetNode(m_to);
}

namespace {
class SnapshotStream {
public:
    using Ch = char;
    explicit SnapshotStream(OutputStream* out)
        : m_output(out)
        , m_buffer(std::max(1, out->GetChunkSize()))
    {
    }
    void Put(char ch)
    {
        if (aborted)
            return;
        m_buffer[m_used++] = ch;
        if (m_used == m_buffer.size())
            Flush();
    }
    void Flush()
    {
        if (m_used && !aborted) {
            aborted = m_output->WriteAsciiChunk(m_buffer.data(), static_cast<int>(m_used)) == OutputStream::kAbort;
            m_used = 0;
        }
    }
    bool aborted = false;

private:
    OutputStream* m_output;
    std::vector<char> m_buffer;
    size_t m_used = 0;
};
} // namespace

void HeapSnapshot::Serialize(OutputStream* stream, SerializationFormat format) const
{
    if (!stream || format != kJSON)
        return;
    SnapshotStream out(stream);
    rapidjson::Writer<SnapshotStream, rapidjson::UTF8<>, rapidjson::ASCII<>> writer(out);
    auto fields = [&](std::initializer_list<const char*> names) {
        writer.StartArray();
        for (auto* name : names)
            writer.String(name);
        writer.EndArray();
    };
    writer.StartObject();
    writer.Key("snapshot");
    writer.StartObject();
    writer.Key("meta");
    writer.StartObject();
    auto nodeFields = { "type", "name", "id", "self_size", "edge_count", "trace_node_id", "detachedness" };
    writer.Key("node_fields");
    fields(nodeFields);
    writer.Key("node_types");
    writer.StartArray();
    fields({ "hidden", "array", "string", "object", "code", "closure", "regexp", "number", "native", "synthetic",
             "concatenated string", "sliced string", "symbol", "bigint", "object shape" });
    writer.String("string");
    for (size_t i = 2; i < nodeFields.size(); ++i)
        writer.String("number");
    writer.EndArray();
    writer.Key("edge_fields");
    fields({ "type", "name_or_index", "to_node" });
    writer.Key("edge_types");
    writer.StartArray();
    fields({ "context", "element", "property", "internal", "hidden", "shortcut", "weak" });
    writer.String("string_or_number");
    writer.String("node");
    writer.EndArray();
    writer.Key("trace_function_info_fields");
    fields({ "function_id", "name", "script_name", "script_id", "line", "column" });
    writer.Key("trace_node_fields");
    fields({ "id", "function_info_index", "count", "size", "children" });
    writer.Key("sample_fields");
    fields({ "timestamp_us", "last_assigned_id" });
    writer.Key("location_fields");
    fields({ "object_index", "script_id", "line", "column" });
    writer.EndObject();

    if (out.aborted)
        return;
    size_t edgeCount = 0;
    for (const auto& node : m_nodes)
        edgeCount += node.m_edges.size();
    writer.Key("node_count");
    writer.Uint64(m_nodes.size());
    writer.Key("edge_count");
    writer.Uint64(edgeCount);
    writer.Key("trace_function_count");
    writer.Uint(0);
    writer.EndObject();

    writer.Key("nodes");
    writer.StartArray();
    for (const auto& node : m_nodes) {
        if (out.aborted)
            return;
        writer.Uint(node.m_type);
        writer.Uint(node.m_name);
        writer.Uint(node.m_id);
        writer.Uint64(node.m_size);
        writer.Uint64(node.m_edges.size());
        writer.Uint(0);
        writer.Uint(0);
    }
    writer.EndArray();
    writer.Key("edges");
    writer.StartArray();
    for (const auto& node : m_nodes) {
        for (const auto& edge : node.m_edges) {
            if (out.aborted)
                return;
            writer.Uint(edge.m_type);
            writer.Uint(edge.m_name);
            // The JSON edge target is a field offset, not the node ID.
            writer.Uint64(static_cast<uint64_t>(edge.m_to) * nodeFields.size());
        }
    }
    writer.EndArray();
    for (auto* key : { "trace_function_infos", "trace_tree", "samples", "locations" }) {
        writer.Key(key);
        fields({});
    }
    writer.Key("strings");
    writer.StartArray();
    for (const auto& name : m_strings) {
        if (out.aborted)
            return;
        writer.String(name.data(), static_cast<rapidjson::SizeType>(name.size()));
    }
    writer.EndArray();
    writer.EndObject();
    out.Flush();
    if (!out.aborted)
        stream->EndOfStream();
}

namespace detail {
namespace {

// Attribute a cell to the first context that reaches it, then move it and
// its descendants to the shared bucket if a second context also reaches it.
// A shared subgraph needs no further traversal for additional contexts.
enum class ObjectKind : size_t {
    Object,
    Array,
    String,
    Closure,
    Symbol,
    BigInt,
    RegExp,
    Proxy,
    Buffer,
    SharedBuffer,
    TypedArray,
    DataView,
    Map,
    Set,
    Promise,
    Date,
    Error
};

constexpr const char* classNames[] = {
    "JS_OBJECT_TYPE", "JS_ARRAY_TYPE", "STRING_TYPE", "JS_FUNCTION_TYPE",
    "SYMBOL_TYPE", "BIG_INT_TYPE", "JS_REG_EXP_TYPE", "JS_PROXY_TYPE",
    "JS_ARRAY_BUFFER_TYPE", "JS_SHARED_ARRAY_BUFFER_TYPE", "JS_TYPED_ARRAY_TYPE",
    "JS_DATA_VIEW_TYPE", "JS_MAP_TYPE", "JS_SET_TYPE", "JS_PROMISE_TYPE",
    "JS_DATE_TYPE", "JS_ERROR_TYPE"
};

ObjectKind classify(NativeValue* value)
{
    if (value->isString())
        return ObjectKind::String;
    if (value->isSymbol())
        return ObjectKind::Symbol;
    if (value->isBigInt())
        return ObjectKind::BigInt;
    if (value->isArrayObject())
        return ObjectKind::Array;
    if (value->isProxyObject())
        return ObjectKind::Proxy;
    if (value->isCallable())
        return ObjectKind::Closure;
    if (value->isRegExpObject())
        return ObjectKind::RegExp;
    if (value->isArrayBufferObject())
        return ObjectKind::Buffer;
    if (value->isSharedArrayBufferObject())
        return ObjectKind::SharedBuffer;
    if (value->isTypedArrayObject())
        return ObjectKind::TypedArray;
    if (value->isDataViewObject())
        return ObjectKind::DataView;
    if (value->isMapObject())
        return ObjectKind::Map;
    if (value->isSetObject())
        return ObjectKind::Set;
    if (value->isPromiseObject())
        return ObjectKind::Promise;
    if (value->isDateObject())
        return ObjectKind::Date;
    if (value->isErrorObject())
        return ObjectKind::Error;
    return ObjectKind::Object;
}

class ContextMeasurement final : public Ops::HeapVisitor {
    struct Allocation {
        size_t owner;
        size_t bytes;
    };
    std::unordered_map<NativeValue*, Allocation> m_objects;
    std::unordered_map<Escargot::BackingStoreRef*, Allocation> m_stores;
    Escargot::PersistentRefHolder<Escargot::ValueVectorRef> m_pending{ Escargot::ValueVectorRef::create() };
    size_t m_owner = 0;
    Optional<Escargot::GlobalObjectRef*> m_root;
    std::unordered_set<void*> m_environments;
    HeapMeasurement m_result;

    void add(NativeValue* value)
    {
        if (!value->isPointerValue())
            return;
        // A security token can itself be another realm's global. That
        // realm must pass ShouldMeasure independently.
        if (value->isGlobalObject() && value != m_root.value_or(nullptr))
            return;
        auto entry = m_objects.try_emplace(value, Allocation{ m_owner, 0 });
        auto& item = entry.first->second;
        if (!entry.second) {
            if (item.owner == m_owner || item.owner == SIZE_MAX)
                return;
            item.owner = SIZE_MAX;
        } else {
            item.bytes = Ops::shallowSize(value);
            auto& stats = m_result.classes[static_cast<size_t>(classify(value))];
            ++stats.count;
            stats.size += item.bytes;
        }
        if (value->isArrayBufferObject() || value->isSharedArrayBufferObject()) {
            Escargot::ArrayBufferRef* buffer = value->isArrayBufferObject()
                ? static_cast<Escargot::ArrayBufferRef*>(value->asArrayBufferObject())
                : static_cast<Escargot::ArrayBufferRef*>(value->asSharedArrayBufferObject());
            if (auto store = buffer->backingStore()) {
                auto record = m_stores.try_emplace(store.value(), Allocation{ item.owner, store->byteLength() });
                if (!record.second && record.first->second.owner != item.owner)
                    record.first->second.owner = SIZE_MAX;
            }
        }
        m_pending.get()->pushBack(value);
    }

    bool enterEnvironment(void* environment) override { return m_environments.insert(environment).second; }
    void property(Escargot::StringRef*, NativeValue* target) override { add(target); }
    void variable(Escargot::StringRef*, NativeValue* target) override { add(target); }
    void element(uint32_t, NativeValue* target) override { add(target); }
    void internal(const char*, NativeValue* target) override { add(target); }

    void account(const Allocation& item)
    {
        if (item.owner == SIZE_MAX)
            m_result.shared += item.bytes;
        else
            m_result.sizes[item.owner] += item.bytes;
    }

public:
    HeapMeasurement run(const std::vector<Local<Context>>& contexts, const std::vector<NativeValue*>& roots)
    {
        for (auto* type : classNames)
            m_result.classes.push_back({ type, 0, 0 });
        m_result.sizes.resize(contexts.size());
        size_t next = 0;
        auto drain = [&]() {
            while (next < m_pending.get()->size()) {
                auto* value = m_pending.get()->at(next++);
                if (value->isObject())
                    Ops::visitObjectEdges(value->asObject(), *this);
            }
        };
        for (auto context : contexts) {
            m_root = context->escargotContext()->globalObject();
            m_environments.clear();
            Ops::visitContextRoots(context->escargotContext(), *this);
            drain();
            ++m_owner;
        }
        if (!roots.empty()) {
            m_root.reset();
            m_owner = SIZE_MAX;
            m_environments.clear();
            for (auto* root : roots)
                add(root);
            drain();
        }
        for (const auto& entry : m_objects)
            account(entry.second);
        for (const auto& entry : m_stores)
            account(entry.second);
        return std::move(m_result);
    }
};

} // namespace

size_t trackedClassCount() { return sizeof(classNames) / sizeof(classNames[0]); }

HeapMeasurement measureReachable(const std::vector<Local<Context>>& contexts, const std::vector<Escargot::ValueRef*>& roots)
{
    return ContextMeasurement().run(contexts, roots);
}

} // namespace detail


void MeasureMemoryDelegate::MeasurementComplete(Result result)
{
    // Older hosts override the vector overload.
    std::vector<std::pair<Local<Context>, size_t>> entries;
    entries.reserve(result.contexts.size());
    for (size_t i = 0; i < result.contexts.size(); ++i)
        entries.emplace_back(result.contexts[i], result.sizes_in_bytes[i]);
    MeasurementComplete(entries, result.unattributed_size_in_bytes);
}

namespace {

class PromiseMeasurement final : public MeasureMemoryDelegate {
public:
    PromiseMeasurement(Isolate* isolate, Local<Context> context, Local<Promise::Resolver> resolver, MeasureMemoryMode mode)
        : m_isolate(isolate)
        , m_context(isolate, context)
        , m_resolver(isolate, resolver)
        , m_mode(mode)
    {
    }

    bool ShouldMeasure(Local<Context> context) override
    {
        return m_context.Get(m_isolate)->GetSecurityToken()->StrictEquals(context->GetSecurityToken());
    }

    void MeasurementComplete(Result measured) override
    {
        auto context = m_context.Get(m_isolate);
        Context::Scope entered(context);
        auto report = Object::New(m_isolate);
        auto define = [&](Local<Object> target, const char* name, Local<Value> value) {
            return target->CreateDataProperty(context, String::NewFromUtf8(m_isolate, name).ToLocalChecked(), value).FromMaybe(false);
        };
        auto estimate = [&](size_t bytes) -> Local<Object> {
            auto result = Object::New(m_isolate);
            Local<Value> lower = Number::New(m_isolate, static_cast<double>(bytes));
            Local<Value> range[] = { lower, Number::New(m_isolate, static_cast<double>(bytes) + measured.unattributed_size_in_bytes) };
            if (!define(result, "jsMemoryEstimate", lower) || !define(result, "jsMemoryRange", Array::New(m_isolate, range, 2)))
                return {};
            return result;
        };
        size_t total = 0, current = 0;
        LocalVector<Value> others(m_isolate);
        for (size_t i = 0; i < measured.contexts.size(); ++i) {
            auto size = measured.sizes_in_bytes[i];
            total += size;
            if (measured.contexts[i] == context)
                current = size;
            else if (m_mode == MeasureMemoryMode::kDetailed)
                others.push_back(estimate(size));
        }
        if (!define(report, "total", estimate(total)))
            return;
        if (m_mode == MeasureMemoryMode::kDetailed) {
            if (!define(report, "current", estimate(current)) || !define(report, "other", Array::New(m_isolate, others.data(), others.size())))
                return;
        }
        m_resolver.Get(m_isolate)->Resolve(context, report);
    }

private:
    Isolate* m_isolate;
    Global<Context> m_context;
    Global<Promise::Resolver> m_resolver;
    MeasureMemoryMode m_mode;
};

} // namespace

std::unique_ptr<MeasureMemoryDelegate> MeasureMemoryDelegate::Default(Isolate* isolate, Local<Context> context, Local<Promise::Resolver> resolver, MeasureMemoryMode mode)
{
    if (!isolate || context.IsEmpty() || resolver.IsEmpty() || context->GetIsolate() != isolate || resolver->GetIsolate() != isolate)
        return {};
    return std::make_unique<PromiseMeasurement>(isolate, context, resolver, mode);
}

MaybeLocal<Promise> Isolate::MeasureMemory(Local<Context> context, MeasureMemoryMode mode)
{
    if (context.IsEmpty() || context->GetIsolate() != this)
        return {};
    Local<Promise::Resolver> resolver;
    if (!Promise::Resolver::New(context).ToLocal(&resolver) || !MeasureMemory(MeasureMemoryDelegate::Default(this, context, resolver, mode)))
        return {};
    return resolver->GetPromise();
}


} // namespace v8
