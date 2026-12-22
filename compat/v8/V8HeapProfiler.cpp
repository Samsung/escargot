/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8-profiler.h"
#include "V8CompatInternal.h"
#include "V8ProfilerStream.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <random>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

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
    std::unordered_map<const void*, SnapshotObjectId> native;
    struct Alias {
        NativeValue* target;
        SnapshotObjectId id;
    };
    std::unordered_map<void*, Alias> merged;

    struct Callback {
        BuildEmbedderGraphCallback build;
        Optional<void*> data;
    };
    std::vector<Callback> callbacks;
    Optional<GetDetachednessCallback> detachedness;
    Optional<void*> detachednessData;
    SnapshotObjectId next = kFirstObject + 1;

    struct Interval {
        SnapshotObjectId end;
        uint32_t count;
        uint32_t size;
        int64_t elapsed;
    };
    struct Tracking {
        std::chrono::steady_clock::time_point start;
        std::vector<Interval> intervals;
    };
    std::shared_ptr<Tracking> tracking;

    bool alive(const Alias& alias)
    {
        auto it = objects.find(alias.target);
        return it != objects.end() && it->second.id == alias.id && it->second.ref.get();
    }

    void prune()
    {
        for (auto it = objects.begin(); it != objects.end();) {
            if (!it->second.ref.get())
                it = objects.erase(it);
            else
                ++it;
        }
    }

    void pruneAliases()
    {
        for (auto it = merged.begin(); it != merged.end();) {
            if (!alive(it->second))
                it = merged.erase(it);
            else
                ++it;
        }
    }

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

HeapProfiler::~HeapProfiler()
{
    StopTrackingHeapObjects();
    StopSamplingHeapProfiler();
}

namespace {

class SampledProfile final : public AllocationProfile {
public:
    Node* GetRootNode() override { return &nodes.front(); }
    const std::vector<Sample>& GetSamples() override { return samples; }

    std::deque<Node> nodes;
    std::vector<Sample> samples;
};

} // namespace

struct HeapProfiler::Sampler final : Escargot::V8AllocationSampler, std::enable_shared_from_this<Sampler> {
    using Frame = Ops::AllocationFrame;
    struct Site {
        Frame frame;
        uint32_t id;
        uint32_t parent;
        std::vector<uint32_t> children;
        uint64_t count = 0;
        uint64_t bytes = 0;
        SnapshotObjectId functionId = 0;
    };
    struct Entry {
        AllocationProfile::Sample sample;
        Escargot::PersistentRefHolder<Escargot::ObjectRef> object;
    };
    // Creating weak handles and converting frame names to JS strings may
    // allocate. Keep the sampling cursor fixed during either operation.
    struct Pause {
        explicit Pause(Sampler& sampler)
            : remaining(sampler.remaining)
            , resumeAt(std::exchange(remaining, std::numeric_limits<double>::infinity()))
        {
        }
        ~Pause() { remaining = resumeAt; }
        double& remaining;
        double resumeAt;
    };

    Sampler(uint64_t interval, size_t depth, SamplingFlags flags, uint64_t seed)
        : depth(depth)
        , flags(flags)
        , random(seed)
        , spacing(interval ? 1.0 / interval : 1.0)
        , trackAll(!interval)
    {
        remaining = trackAll ? 0 : spacing(random);
        Frame root;
        root.name = "(root)";
        sites.push_back({ std::move(root), 1, 0, {} });
    }

    uint32_t child(uint32_t parent, Frame&& frame)
    {
        auto& children = sites[parent - 1].children;
        for (uint32_t id : children) {
            const auto& other = sites[id - 1].frame;
            if (other.scriptId == frame.scriptId && other.position == frame.position && other.name == frame.name)
                return id;
        }
        uint32_t id = static_cast<uint32_t>(sites.size() + 1);
        children.push_back(id);
        sites.push_back({ std::move(frame), id, parent, {} });
        return id;
    }

    void prune()
    {
        if (flags & kSamplingIncludeObjectsCollectedByMajorGC)
            return;
        entries.erase(std::remove_if(entries.begin(), entries.end(), [](Entry& entry) { return !entry.object.get(); }), entries.end());
    }

    void record(Escargot::ExecutionStateRef* state, Escargot::ObjectRef* object, size_t bytes, uint64_t epoch) override
    {
        auto keepAlive = shared_from_this();
        Pause pause(*this);
        pause.resumeAt = trackAll ? 0 : spacing(random);
        // An exact allocation trace and a statistical profile can coexist.
        // Advance the latter's independent cursor even while tracking every
        // object for the former.
        if (auto sample = concurrentSample) {
            sample->remaining -= bytes;
            if (sample->remaining <= 0)
                sample->record(state, object, bytes, epoch);
        }
        if (lastEpoch != epoch) {
            prune();
            lastEpoch = epoch;
        }
        uint32_t id = 1;
        for (auto& frame : Ops::allocationStack(state, depth))
            id = child(id, std::move(frame));

        // One object is recorded at most once. Weight it by the inverse
        // probability of a Poisson sample in an allocation of this size.
        double count = 1;
        if (trackAll) {
            ++sites[id - 1].count;
            sites[id - 1].bytes += bytes;
        } else {
            count = -1.0 / std::expm1(-static_cast<double>(bytes) * spacing.lambda());
        }
        Entry entry;
        entry.sample = { id, bytes, static_cast<unsigned>(std::min<double>(UINT_MAX, std::round(count))), ++nextId };
        // BDWGC performs a full mark even for a requested minor collection.
        if (!(flags & kSamplingIncludeObjectsCollectedByMajorGC)) {
            entry.object.reset(object);
            entry.object.setWeak();
        }
        entries.push_back(std::move(entry));
    }

    std::unique_ptr<AllocationProfile> snapshot(Isolate* isolate)
    {
        Pause pause(*this);
        prune();
        auto result = std::make_unique<SampledProfile>();
        std::vector<bool> live(sites.size() + 1);
        live[1] = true;
        for (const auto& entry : entries) {
            live[entry.sample.node_id] = true;
            result->samples.push_back(entry.sample);
        }
        // Parents precede their children. Only copy paths with samples, but
        // preserve site and sample IDs across successive profiles.
        for (auto it = sites.rbegin(); it != sites.rend(); ++it) {
            if (live[it->id])
                live[it->parent] = true;
        }
        auto string = [isolate](const std::string& text) {
            return String::NewFromUtf8(isolate, text.data(), NewStringType::kNormal, static_cast<int>(text.size())).ToLocalChecked();
        };
        std::unordered_map<uint32_t, AllocationProfile::Node*> nodes;
        for (const auto& site : sites) {
            if (!live[site.id])
                continue;
            const auto& frame = site.frame;
            auto& node = result->nodes.emplace_back();
            node.name = string(frame.name);
            node.script_name = string(frame.scriptName);
            node.script_id = frame.scriptId;
            node.start_position = frame.position;
            node.line_number = frame.line;
            node.column_number = frame.column;
            node.node_id = site.id;
            nodes.emplace(site.id, &node);
            if (site.parent)
                nodes.at(site.parent)->children.push_back(&node);
        }
        for (const auto& sample : result->samples) {
            auto& counts = nodes.at(sample.node_id)->allocations;
            auto it = std::find_if(counts.begin(), counts.end(), [&](const AllocationProfile::Allocation& alloc) { return alloc.size == sample.size; });
            if (it == counts.end())
                counts.push_back({ sample.size, sample.count });
            else
                it->count += std::min(UINT_MAX - it->count, sample.count);
        }
        return result;
    }

    size_t depth;
    SamplingFlags flags;
    std::mt19937_64 random;
    std::exponential_distribution<double> spacing;
    bool trackAll;
    std::shared_ptr<Sampler> concurrentSample;
    std::vector<Site> sites;
    std::vector<Entry> entries;
    uint64_t lastEpoch = 0;
    uint64_t nextId = 0;
};

void HeapProfiler::updateAllocationSampler()
{
    if (m_tracker)
        m_tracker->concurrentSample = m_sampler;
    Ops::setAllocationSampler(m_isolate->escargotVM(), m_tracker ? m_tracker.get() : m_sampler.get());
}

bool HeapProfiler::StartSamplingHeapProfiler(uint64_t interval, int depth, SamplingFlags flags)
{
    if (m_sampler || !interval || depth < 0)
        return false;
    m_sampler = std::make_shared<Sampler>(interval, static_cast<size_t>(depth), flags, m_isolate->GetHashSeed());
    updateAllocationSampler();
    return true;
}

void HeapProfiler::StopSamplingHeapProfiler()
{
    if (m_sampler) {
        auto stopped = std::move(m_sampler);
        updateAllocationSampler();
    }
}

AllocationProfile* HeapProfiler::GetAllocationProfile()
{
    auto sampler = m_sampler;
    if (!sampler)
        return nullptr;
    if (sampler->flags & kSamplingForceGC) {
        m_isolate->RequestGarbageCollectionForTesting(Isolate::kFullGarbageCollection);
        if (sampler != m_sampler)
            return nullptr;
    }
    return sampler->snapshot(m_isolate).release();
}

EmbedderGraph::Node* EmbedderGraph::V8Node(const Local<Data>& data)
{
    return !data.IsEmpty() && data->IsValue() ? V8Node(data.As<Value>()) : nullptr;
}

void HeapProfiler::AddBuildEmbedderGraphCallback(BuildEmbedderGraphCallback callback, void* data)
{
    if (callback)
        m_ids->callbacks.push_back({ callback, data ? Optional<void*>(data) : std::nullopt });
}

void HeapProfiler::RemoveBuildEmbedderGraphCallback(BuildEmbedderGraphCallback callback, void* data)
{
    auto& callbacks = m_ids->callbacks;
    auto it = std::find_if(callbacks.begin(), callbacks.end(), [&](const auto& item) {
        return item.build == callback && item.data.value_or(nullptr) == data;
    });
    if (it != callbacks.end())
        callbacks.erase(it);
}

void HeapProfiler::SetGetDetachednessCallback(GetDetachednessCallback callback, void* data)
{
    m_ids->detachedness = callback ? Optional<GetDetachednessCallback>(callback) : std::nullopt;
    m_ids->detachednessData = callback && data ? Optional<void*>(data) : std::nullopt;
}

// Keep the traversal separate from snapshots. A query must not issue IDs,
// and reading statistics must not create names, edges or a saved snapshot.
class HeapProfiler::ReachableObjects final : public Ops::HeapVisitor {
public:
    explicit ReachableObjects(Isolate* isolate)
    {
        isolate->collectGarbage(false, StackState::kMayContainHeapPointers);
        std::unordered_set<Escargot::ContextRef*> contexts;
        isolate->visitHeapRoots([&](Data* handle, Optional<std::string_view>) {
            if (handle->IsContext()) {
                auto* context = static_cast<Context*>(handle)->escargotContext();
                if (contexts.insert(context).second)
                    Ops::visitContextRoots(context, *this);
            } else if (handle->IsValue() && !handle->isWeakReference()) {
                if (auto value = handle->nativeValue())
                    add(value.value());
            }
        });
        forEach([&](NativeValue* value) {
            if (value->isObject())
                detail::visitHeapObject(value->asObject(), *this);
        });
    }

    template <typename Callback>
    void forEach(Callback callback)
    {
        for (size_t i = 0; i < m_values.get()->size(); ++i)
            callback(m_values.get()->at(i));
    }

private:
    void add(NativeValue* value)
    {
        if (value->isPointerValue() && m_seen.insert(value).second)
            m_values.get()->pushBack(value);
    }

    bool enterEnvironment(void* environment) override { return m_environments.insert(environment).second; }
    void property(Escargot::StringRef*, NativeValue* target) override { add(target); }
    void variable(Escargot::StringRef*, NativeValue* target) override { add(target); }
    void element(uint32_t, NativeValue* target) override { add(target); }
    void internal(const char*, NativeValue* target) override { add(target); }

    Escargot::PersistentRefHolder<Escargot::ValueVectorRef> m_values{ Escargot::ValueVectorRef::create() };
    std::unordered_set<void*> m_environments;
    std::unordered_set<NativeValue*> m_seen;
};

void HeapProfiler::QueryObjects(Local<Context> context, QueryObjectPredicate* predicate, std::vector<Global<Object>>* objects)
{
    if (context.IsEmpty() || context->GetIsolate() != m_isolate || !predicate || !objects)
        return;
    // Finish scanning before allowing the predicate to allocate or mutate.
    ReachableObjects(m_isolate).forEach([&](NativeValue* value) {
        if (!value->isObject() || value->isProxyObject())
            return;
        HandleScope handles(m_isolate);
        auto local = m_isolate->wrapValue(value);
        if (!local->IsExternal() && predicate->Filter(local.As<Object>()))
            objects->emplace_back(m_isolate, local.As<Object>());
    });
}

std::vector<Local<Value>> HeapProfiler::GetDetachedJSWrapperObjects()
{
    std::vector<Local<Value>> result;
    if (!m_ids->detachedness)
        return result;
    // Escargot wrappers store native addresses in template fields. Do not
    // ask the host to unwrap ordinary objects or uninitialized templates.
    ReachableObjects(m_isolate).forEach([&](NativeValue* value) {
        if (!m_ids->detachedness || !value->isObject() || !detail::hasNativeWrapper(value->asObject()))
            return;
        EscapableHandleScope scope(m_isolate);
        auto wrapper = m_isolate->wrapValue(value);
        if (m_ids->detachedness.value()(m_isolate, wrapper, kPersistentHandleNoClassId, m_ids->detachednessData.value_or(nullptr))
            == EmbedderGraph::Node::Detachedness::kDetached)
            result.push_back(scope.Escape(wrapper));
    });
    return result;
}

void HeapProfiler::StartTrackingHeapObjects(bool trackAllocations)
{
    ReachableObjects objects(m_isolate);
    m_ids->prune();
    objects.forEach([&](NativeValue* value) { m_ids->assign(value); });
    if (!m_ids->tracking)
        m_ids->tracking = std::make_shared<IdTable::Tracking>();
    if (trackAllocations && !m_tracker) {
        m_tracker = std::make_shared<Sampler>(0, 64, kSamplingNoFlags, 0);
        updateAllocationSampler();
    }
}

SnapshotObjectId HeapProfiler::GetHeapStats(OutputStream* stream, int64_t* timestampUs)
{
    if (!stream || !m_ids->tracking)
        return kUnknownObjectId;

    int chunkSize = std::max(stream->GetChunkSize(), 1);
    ReachableObjects objects(m_isolate);
    if (!m_ids->tracking)
        return kUnknownObjectId;
    m_ids->prune();
    auto tracking = m_ids->tracking;
    auto& intervals = tracking->intervals;
    auto now = std::chrono::steady_clock::now();
    if (intervals.empty())
        tracking->start = now;
    auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - tracking->start).count();

    // New IDs are monotonically increasing. Attribute surviving objects to
    // the interval in which they first appeared, including changes of size.
    std::vector<HeapStatsUpdate> totals;
    for (size_t i = 0; i <= intervals.size(); ++i)
        totals.emplace_back(static_cast<uint32_t>(i), 0, 0);
    objects.forEach([&](NativeValue* value) {
        auto id = m_ids->assign(value);
        auto it = std::upper_bound(intervals.begin(), intervals.end(), id,
                                   [](SnapshotObjectId id, const IdTable::Interval& entry) { return id < entry.end; });
        auto& update = totals[it - intervals.begin()];
        ++update.count;
        update.size += static_cast<uint32_t>(Ops::shallowSize(value));
    });
    auto last = m_ids->next - 1;
    intervals.push_back({ m_ids->next, 0, 0, elapsed });
    // Do not keep an iterator into the profiler across a host callback.
    // An aborted stream leaves unreported intervals pending for next time.
    std::vector<HeapStatsUpdate> changed;
    for (auto update : totals) {
        auto& interval = intervals[update.index];
        if (interval.count != update.count || interval.size != update.size) {
            interval.count = update.count;
            interval.size = update.size;
            changed.push_back(update);
        }
        if (static_cast<int>(changed.size()) == chunkSize) {
            if (stream->WriteHeapStatsChunk(changed.data(), chunkSize) == OutputStream::kAbort
                || m_ids->tracking != tracking)
                return last;
            changed.clear();
        }
    }
    if (!changed.empty() && stream->WriteHeapStatsChunk(changed.data(), static_cast<int>(changed.size())) == OutputStream::kAbort)
        return last;
    stream->EndOfStream();
    if (timestampUs)
        *timestampUs = elapsed;
    return last;
}

void HeapProfiler::StopTrackingHeapObjects()
{
    if (m_tracker) {
        auto stopped = std::move(m_tracker);
        updateAllocationSampler();
    }
    m_ids->tracking.reset();
}

// Hold a traced work list only while scanning. Snapshots keep copied names,
// sizes and numeric edges, and never retain any of the original JS objects.
class HeapSnapshotBuilder final : public Ops::HeapVisitor, public EmbedderGraph {
public:
    HeapSnapshotBuilder(HeapSnapshot* snapshot, const HeapProfiler::HeapSnapshotOptions& options)
        : m_snapshot(*snapshot)
        , m_options(options)
        , m_pending(Escargot::ValueVectorRef::create())
    {
        exposeNumbers = options.numerics_mode == HeapProfiler::NumericsMode::kExposeNumericValues;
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
                m_current = kLocalHandleRoot;
                Ops::visitContextRoots(ctx, *this);
                m_current = 0;
                if (m_options.snapshot_mode == HeapProfiler::HeapSnapshotMode::kRegular)
                    edge(HeapGraphEdge::kShortcut, intern(std::to_string(m_contexts.size())), ctx->globalObject());
            }
            if (retainer)
                global(ctx->globalObject(), retainer.value(), false);
        } else if (handle->IsValue()) {
            auto value = handle->nativeValue();
            if (!value || !value.value()->isPointerValue())
                return;
            if (retainer) {
                global(value.value(), retainer.value(), handle->isWeakReference());
            } else {
                m_current = kLocalHandleRoot;
                edge(HeapGraphEdge::kInternal, intern(std::to_string(++m_localCount)), value.value());
                m_current = 0;
            }
        }
    }

    const char* copyName(const char* name)
    {
        return m_copiedNames.emplace(name).first->c_str();
    }

    bool visit()
    {
        for (size_t i = 0; i < m_pending.get()->size(); ++i) {
            if (i % 10000 == 0 && !report(i))
                return false;
            auto* value = m_pending.get()->at(i);
            if (!value->isObject())
                continue;
            m_current = m_nodes.at(value);
            if (m_options.global_object_name_resolver && value->isGlobalObject()) {
                auto* isolate = m_snapshot.m_profiler->m_isolate;
                HandleScope scope(isolate);
                auto object = isolate->wrapValue(value).As<Object>();
                if (auto* name = m_options.global_object_name_resolver->GetName(object))
                    m_snapshot.m_nodes[m_current].m_name = intern(std::string("global / ") + name);
            }
            detail::visitHeapObject(value->asObject(), *this);
        }
        // A weak handle alone must never make an object reachable.
        for (auto& weak : m_weak) {
            auto target = m_nodes.find(weak.value.get());
            if (target != m_nodes.end()) {
                m_snapshot.m_nodes[kGlobalHandleRoot].m_edges.push_back(
                    HeapGraphEdge(&m_snapshot, HeapGraphEdge::kWeak, kGlobalHandleRoot, target->second, weak.name));
            }
        }
        buildEmbedderGraph();
        if (!report(m_pending.get()->size()))
            return false;
        if (auto tracker = m_snapshot.m_profiler->m_tracker)
            copyAllocationTrace(*tracker);
        // Publish identities only for a completed snapshot. A standalone
        // native node must be reported again to remain visible. A merged
        // node instead follows the lifetime of its JavaScript wrapper.
        auto& ids = *m_snapshot.m_profiler->m_ids;
        ids.native = std::move(m_nativeIds);
        ids.pruneAliases();
        for (const auto& item : m_aliases)
            ids.merged.insert_or_assign(item.first, item.second);
        return true;
    }

private:
    void copyAllocationTrace(HeapProfiler::Sampler& tracker)
    {
        HeapProfiler::Sampler::Pause pause(tracker);
        tracker.prune();
        // The allocation tree counts every allocation since tracking began.
        // Only live objects in this snapshot have a link back to that tree.
        for (auto& entry : tracker.entries) {
            auto it = m_nodes.find(entry.object.get());
            if (it != m_nodes.end())
                m_snapshot.m_nodes[it->second].m_traceNodeId = entry.sample.node_id;
        }
        // A function may appear under multiple callers. Keep a single
        // function record and a distinct trace node for each call path.
        std::map<std::tuple<int, int, uint32_t>, uint32_t> functions;
        auto& ids = *m_snapshot.m_profiler->m_ids;
        for (auto& site : tracker.sites) {
            const auto& frame = site.frame;
            auto name = intern(frame.name);
            auto key = std::make_tuple(frame.scriptId, frame.position, name);
            auto entry = functions.try_emplace(key, static_cast<uint32_t>(functions.size()));
            if (entry.second) {
                if (site.parent && !site.functionId)
                    site.functionId = ids.next++;
                m_snapshot.m_traceFunctions.push_back({ site.functionId, name, intern(frame.scriptName),
                                                        frame.scriptId, frame.line, frame.column });
            }
            m_snapshot.m_traceNodes.push_back({ entry.first->second, site.count, site.bytes, site.children });
        }
    }

    struct ScriptNode final : public Node {
        const char* Name() override { return ""; }
        size_t SizeInBytes() override { return 0; }
        bool IsEmbedderNode() override { return false; }
    };

    struct Edge {
        Node* from;
        Node* to;
        Optional<uint32_t> name;
    };
    using Alias = HeapProfiler::IdTable::Alias;
    std::vector<std::unique_ptr<Node>> m_embedderNodes;
    std::vector<Edge> m_embedderEdges;
    std::unordered_map<Node*, uint32_t> m_indices;
    std::unordered_map<Node*, NativeValue*> m_wrappers;
    std::unordered_map<const void*, SnapshotObjectId> m_nativeIds;
    std::unordered_map<void*, Alias> m_aliases;

    Node* V8Node(const Local<Value>& value) override
    {
        auto* node = AddNode(std::make_unique<ScriptNode>());
        if (!value.IsEmpty() && value->owner() == m_snapshot.m_profiler->m_isolate) {
            auto* native = value->escargotValue();
            auto it = m_nodes.find(native);
            if (it != m_nodes.end()) {
                m_indices.emplace(node, it->second);
                m_wrappers.emplace(node, native);
            }
        }
        return node;
    }

    Node* V8Node(const Local<Data>& data) override
    {
        if (!data.IsEmpty() && data->IsContext()) {
            auto* node = AddNode(std::make_unique<ScriptNode>());
            auto* global = data.As<Context>()->escargotContext()->globalObject();
            auto it = m_nodes.find(global);
            if (it != m_nodes.end())
                m_indices.emplace(node, it->second);
            return node;
        }
        return EmbedderGraph::V8Node(data);
    }

    Node* AddNode(std::unique_ptr<Node> node) override
    {
        if (!node)
            return nullptr;
        m_embedderNodes.emplace_back(std::move(node));
        return m_embedderNodes.back().get();
    }

    void AddEdge(Node* from, Node* to, const char* name) override
    {
        if (from && to)
            m_embedderEdges.push_back({ from, to, name ? Optional<uint32_t>(intern(name)) : std::nullopt });
    }

    void AddNativeSize(size_t size) override { m_snapshot.m_extraNativeBytes += size; }

    void link(uint32_t from, uint32_t to, Optional<uint32_t> name)
    {
        auto& edges = m_snapshot.m_nodes[from].m_edges;
        auto type = name ? HeapGraphEdge::kInternal : HeapGraphEdge::kElement;
        edges.push_back(HeapGraphEdge(&m_snapshot, type, from, to, name.value_or(static_cast<uint32_t>(edges.size() + 1))));
    }

    void addNative(Node& node)
    {
        auto& ids = *m_snapshot.m_profiler->m_ids;
        Optional<const void*> key;
        if (auto* object = node.GetNativeObject())
            key = object;
        else if (auto* address = node.GetAddress())
            key = address;
        auto it = ids.native.find(key.value_or(nullptr));
        auto id = it == ids.native.end() ? ids.next++ : it->second;
        if (key)
            m_nativeIds.emplace(key.value(), id);
        auto index = static_cast<uint32_t>(m_snapshot.m_nodes.size());
        m_indices.emplace(&node, index);
        m_snapshot.m_nodes.push_back(HeapGraphNode(&m_snapshot, HeapGraphNode::kNative, id, 0, 0));
    }

    void buildEmbedderGraph()
    {
        auto* profiler = m_snapshot.m_profiler;
        if (profiler->m_ids->callbacks.empty())
            return;
        HandleScope scope(profiler->m_isolate);
        const auto callbacks = profiler->m_ids->callbacks;
        for (const auto& item : callbacks)
            item.build(profiler->m_isolate, this, item.data.value_or(nullptr));

        // Establish all independent nodes first. A wrapper may be added
        // after its native owner, and edges can form cycles.
        for (const auto& node : m_embedderNodes) {
            if (node->IsEmbedderNode() && !node->WrapperNode())
                addNative(*node);
        }
        for (const auto& node : m_embedderNodes) {
            if (!node->IsEmbedderNode())
                continue;
            if (auto* wrapper = node->WrapperNode()) {
                auto existing = m_indices.find(wrapper);
                if (existing == m_indices.end())
                    continue;
                auto index = existing->second;
                m_indices.emplace(node.get(), index);
                auto target = m_wrappers.find(wrapper);
                if (target != m_wrappers.end()) {
                    if (auto* address = node->GetNativeObject())
                        m_aliases.emplace(address, Alias{ target->second, m_snapshot.m_nodes[index].m_id });
                }
            }
            auto index = m_indices.at(node.get());
            auto& entry = m_snapshot.m_nodes[index];
            std::string name;
            if (auto* prefix = node->NamePrefix())
                name = std::string(prefix) + " ";
            name += node->Name();
            const auto& old = m_snapshot.m_strings[entry.m_name];
            auto suffix = old.find('/');
            if (suffix != std::string::npos)
                name += " " + old.substr(suffix);
            entry.m_name = intern(name);
            entry.m_size += node->SizeInBytes();
            entry.m_detachedness = node->GetDetachedness();
            if (node->IsRootNode()) {
                entry.m_type = HeapGraphNode::kSynthetic;
                link(0, index, {});
            } else {
                entry.m_type = HeapGraphNode::kNative;
            }
        }
        for (const auto& edge : m_embedderEdges) {
            auto from = m_indices.find(edge.from);
            auto to = m_indices.find(edge.to);
            if (from != m_indices.end() && to != m_indices.end())
                link(from->second, to->second, edge.name);
        }
    }

    bool report(size_t done)
    {
        return !m_options.control || m_options.control->ReportProgressValue(static_cast<uint32_t>(done), static_cast<uint32_t>(m_pending.get()->size())) == ActivityControl::kContinue;
    }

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

    uint32_t number(double value, bool integer)
    {
        auto text = intern(Ops::numberText(value));
        auto& nodes = m_snapshot.m_nodes;
        auto index = static_cast<uint32_t>(nodes.size());
        auto entry = m_numbers.try_emplace(text, index);
        if (!entry.second)
            return entry.first->second;
        auto& ids = *m_snapshot.m_profiler->m_ids;
        nodes.push_back(HeapGraphNode(&m_snapshot, HeapGraphNode::kHeapNumber, ids.next++,
                                      intern(integer ? "smi number" : "heap number"), 0));
        nodes.push_back(HeapGraphNode(&m_snapshot, HeapGraphNode::kString, ids.next++, text, 0));
        nodes[index].m_edges.push_back(HeapGraphEdge(&m_snapshot, HeapGraphEdge::kInternal, index, index + 1, intern("value")));
        return index;
    }

    void edge(HeapGraphEdge::Type type, uint32_t name, NativeValue* value)
    {
        if (value->isNumber()) {
            auto target = number(value->asNumber(), value->isInt32());
            m_snapshot.m_nodes[m_current].m_edges.push_back(HeapGraphEdge(&m_snapshot, type, m_current, target, name));
            return;
        }
        auto result = m_nodes.try_emplace(value, static_cast<uint32_t>(m_snapshot.m_nodes.size()));
        if (result.second) {
            m_pending.get()->pushBack(value);
            auto id = m_snapshot.m_profiler->m_ids->assign(value);
            m_snapshot.m_maxId = std::max(id, m_snapshot.m_maxId);
            auto desc = describe(value);
            m_snapshot.m_nodes.push_back(HeapGraphNode(&m_snapshot, desc.first, id, desc.second, Ops::shallowSize(value)));
            if (desc.first == HeapGraphNode::kClosure) {
                auto function = Ops::functionInfo(value);
                if (function.script) {
                    auto script = Ops::scriptInfo(function.script.value());
                    m_snapshot.m_locations.push_back({ result.first->second, script.id, function.line + script.lineOffset,
                                                       function.column + (function.line ? 0 : script.columnOffset) });
                }
            }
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
    HeapProfiler::HeapSnapshotOptions m_options;
    std::unordered_set<std::string> m_copiedNames;
    std::unordered_map<uint32_t, uint32_t> m_numbers;
    Escargot::PersistentRefHolder<Escargot::ValueVectorRef> m_pending;
    std::unordered_set<Escargot::ContextRef*> m_contexts;
    std::unordered_map<NativeValue*, uint32_t> m_nodes;
    std::unordered_map<std::string, uint32_t> m_names;
    uint32_t m_current = 0;
};

bool HeapProfiler::IsTakingSnapshot()
{
    return m_builder.has_value();
}

const char* HeapProfiler::CopyNameForHeapSnapshot(const char* name)
{
    return m_builder && name ? m_builder.value()->copyName(name) : nullptr;
}

const HeapSnapshot* HeapProfiler::TakeHeapSnapshot(ActivityControl* control, ObjectNameResolver* resolver, bool hideInternals, bool captureNumericValue)
{
    HeapSnapshotOptions options;
    options.control = control;
    options.global_object_name_resolver = resolver;
    options.snapshot_mode = hideInternals ? HeapSnapshotMode::kRegular : HeapSnapshotMode::kExposeInternals;
    options.numerics_mode = captureNumericValue ? NumericsMode::kExposeNumericValues : NumericsMode::kHideNumericValues;
    return TakeHeapSnapshot(options);
}

const HeapSnapshot* HeapProfiler::TakeHeapSnapshot(const HeapSnapshotOptions& options)
{
    if (IsTakingSnapshot())
        return nullptr;
    std::unique_ptr<HeapSnapshot> snapshot(new HeapSnapshot(this));
    HeapSnapshotBuilder builder(snapshot.get(), options);
    m_builder = &builder;
    struct Reset {
        Optional<HeapSnapshotBuilder*>& slot;
        ~Reset() { slot.reset(); }
    } reset{ m_builder };
    m_isolate->collectGarbage(false, options.stack_state);
    m_ids->prune();
    m_isolate->visitHeapRoots([&](Data* handle, Optional<std::string_view> label) { builder.root(handle, label); });
    if (!builder.visit())
        return nullptr;
    if (m_ids->tracking) {
        for (const auto& interval : m_ids->tracking->intervals)
            snapshot->m_samples.emplace_back(interval.elapsed, interval.end - 1);
    }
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

SnapshotObjectId HeapProfiler::GetObjectId(NativeObject value)
{
    auto it = m_ids->native.find(value);
    if (it != m_ids->native.end())
        return it->second;
    auto alias = m_ids->merged.find(value);
    return alias != m_ids->merged.end() && m_ids->alive(alias->second) ? alias->second.id : kUnknownObjectId;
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
    StopTrackingHeapObjects();
    m_ids->objects.clear();
    m_ids->native.clear();
    m_ids->merged.clear();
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

void HeapSnapshot::Serialize(OutputStream* stream, SerializationFormat format) const
{
    if (!stream || format != kJSON)
        return;
    detail::ProfilerStream out(stream);
    detail::ProfileWriter writer(out);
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
    writer.Uint64(m_traceFunctions.size());
    writer.Key("extra_native_bytes");
    writer.Uint64(m_extraNativeBytes);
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
        writer.Uint(node.m_traceNodeId);
        writer.Uint(static_cast<uint8_t>(node.m_detachedness));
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
    writer.Key("samples");
    writer.StartArray();
    for (auto sample : m_samples) {
        writer.Int64(sample.first);
        writer.Uint(sample.second);
    }
    writer.EndArray();
    writer.Key("trace_function_infos");
    writer.StartArray();
    for (const auto& function : m_traceFunctions) {
        if (out.aborted)
            return;
        writer.Uint(function.id);
        writer.Uint(function.name);
        writer.Uint(function.scriptName);
        writer.Int(function.scriptId);
        writer.Int(function.line);
        writer.Int(function.column);
    }
    writer.EndArray();
    writer.Key("trace_tree");
    writer.StartArray();
    // Trace IDs start at one, function table indices at zero. Each list
    // of siblings is a flat sequence with a nested array for each child list.
    auto emitTrace = [&](auto& emit, uint32_t id) -> void {
        const auto& node = m_traceNodes[id - 1];
        writer.Uint(id);
        writer.Uint(node.function);
        writer.Uint64(node.count);
        writer.Uint64(node.size);
        writer.StartArray();
        for (auto child : node.children) {
            if (out.aborted)
                return;
            emit(emit, child);
        }
        writer.EndArray();
    };
    if (!m_traceNodes.empty())
        emitTrace(emitTrace, 1);
    if (out.aborted)
        return;
    writer.EndArray();
    writer.Key("locations");
    writer.StartArray();
    for (const auto& location : m_locations) {
        if (out.aborted)
            return;
        writer.Uint64(static_cast<uint64_t>(location.index) * nodeFields.size());
        writer.Int(location.scriptId);
        writer.Int(location.line);
        writer.Int(location.column);
    }
    writer.EndArray();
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
                    detail::visitHeapObject(value->asObject(), *this);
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
