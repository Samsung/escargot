/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_PROFILER_H
#define ESCARGOT_V8_PROFILER_H

#include "v8.h"
#include "v8-embedder-state-scope.h"
#include "v8-unwinder.h"
#include <climits>

namespace v8 {

#define CODE_EVENTS_LIST(V) \
    V(Builtin)              \
    V(Callback)             \
    V(Eval)                 \
    V(Function)             \
    V(InterpretedFunction)  \
    V(Handler)              \
    V(BytecodeHandler)      \
    V(LazyCompile)          \
    V(RegExp)               \
    V(Script)               \
    V(Stub)                 \
    V(Relocation)

enum CodeEventType {
    kUnknownType = 0,
#define V(Name) k##Name##Type,
    CODE_EVENTS_LIST(V)
#undef V
};

class CodeEvent {
public:
    uintptr_t GetCodeStartAddress() { return m_address; }
    size_t GetCodeSize() { return m_size; }
    Local<String> GetFunctionName() { return m_name; }
    Local<String> GetScriptName() { return m_script; }
    int GetScriptLine() { return m_line; }
    int GetScriptColumn() { return m_column; }
    CodeEventType GetCodeType() { return m_type; }
    const char* GetComment() { return ""; }
    static const char* GetCodeEventTypeName(CodeEventType type);
    // Escargot's bytecode is not relocated.
    uintptr_t GetPreviousCodeStartAddress() { return 0; }

private:
    friend struct detail::CodeListeners;
    uintptr_t m_address;
    size_t m_size;
    Local<String> m_name;
    Local<String> m_script;
    int m_line;
    int m_column;
    CodeEventType m_type;
};

class CodeEventHandler {
public:
    explicit CodeEventHandler(Isolate* isolate);
    virtual ~CodeEventHandler();
    CodeEventHandler(const CodeEventHandler&) = delete;
    CodeEventHandler& operator=(const CodeEventHandler&) = delete;
    virtual void Handle(CodeEvent* event) = 0;
    void Enable();
    void Disable();

private:
    std::weak_ptr<detail::CodeListeners> m_listeners;
    uint64_t m_id = 0;
};

using SnapshotObjectId = uint32_t;
using NativeObject = void*;

struct HeapStatsUpdate {
    HeapStatsUpdate(uint32_t index, uint32_t count, uint32_t size)
        : index(index)
        , count(count)
        , size(size)
    {
    }
    uint32_t index;
    uint32_t count;
    uint32_t size;
};

class ActivityControl {
public:
    enum ControlOption { kContinue,
                         kAbort };
    virtual ~ActivityControl() = default;
    virtual ControlOption ReportProgressValue(uint32_t done, uint32_t total) = 0;
};

class QueryObjectPredicate {
public:
    virtual ~QueryObjectPredicate() = default;
    virtual bool Filter(Local<Object> object) = 0;
};

class OutputStream {
public:
    enum WriteResult { kContinue,
                       kAbort };
    virtual ~OutputStream() = default;
    virtual void EndOfStream() = 0;
    virtual int GetChunkSize() { return 1024; }
    virtual WriteResult WriteAsciiChunk(char* data, int size) = 0;
    virtual WriteResult WriteHeapStatsChunk(HeapStatsUpdate*, int) { return kAbort; }
};

using ProfilerId = uint32_t;

struct CpuProfileDeoptFrame {
    int script_id;
    size_t position;
};

struct CpuProfileDeoptInfo {
    const char* deopt_reason;
    std::vector<CpuProfileDeoptFrame> stack;
};

enum CpuProfilingMode { kLeafNodeLineNumbers,
                        kCallerLineNumbers };
enum CpuProfilingNamingMode { kStandardNaming,
                              kDebugNaming };
enum CpuProfilingLoggingMode { kLazyLogging,
                               kEagerLogging };
enum class CpuProfilingStatus { kStarted,
                                kAlreadyStarted,
                                kErrorTooManyProfilers };

struct CpuProfilingResult {
    const ProfilerId id;
    const CpuProfilingStatus status;
};

class DiscardedSamplesDelegate {
public:
    virtual ~DiscardedSamplesDelegate() = default;
    virtual void Notify() = 0;
    ProfilerId GetId() const { return m_id; }

private:
    friend class CpuProfiler;
    ProfilerId m_id = 0;
};

class CpuProfilingOptions {
public:
    static constexpr unsigned kNoSampleLimit = UINT_MAX;
    CpuProfilingOptions(CpuProfilingMode mode = kLeafNodeLineNumbers, unsigned maxSamples = kNoSampleLimit,
                        int interval = 0, MaybeLocal<Context> filter = {});
    CpuProfilingMode mode() const { return m_mode; }
    unsigned max_samples() const { return m_maxSamples; }
    int sampling_interval_us() const { return m_interval; }

private:
    friend struct detail::CpuProfiles;
    CpuProfilingMode m_mode;
    unsigned m_maxSamples;
    int m_interval;
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    // V8 8.8 embedders pass profiling options by copy. Each copy must
    // retain its own context handle if a filter was supplied.
    Persistent<Context, CopyablePersistentTraits<Context>> m_filter;
#else
    Global<Context> m_filter;
#endif
};

class CpuProfileNode {
public:
    struct LineTick {
        int line;
        unsigned hit_count;
    };
    enum SourceType { kScript,
                      kBuiltin,
                      kCallback,
                      kInternal,
                      kUnresolved };
    static constexpr int kNoLineNumberInfo = Message::kNoLineNumberInfo;
    static constexpr int kNoColumnNumberInfo = Message::kNoColumnInfo;

    Local<String> GetFunctionName() const;
    const char* GetFunctionNameStr() const { return m_name.c_str(); }
    int GetScriptId() const { return m_scriptId; }
    Local<String> GetScriptResourceName() const;
    const char* GetScriptResourceNameStr() const { return m_resource.c_str(); }
    bool IsScriptSharedCrossOrigin() const { return m_shared; }
    int GetLineNumber() const { return m_line; }
    int GetColumnNumber() const { return m_column; }
    unsigned GetHitLineCount() const { return static_cast<unsigned>(m_ticks.size()); }
    bool GetLineTicks(LineTick* entries, unsigned length) const;
    const char* GetBailoutReason() const { return ""; }
    unsigned GetHitCount() const { return m_hits; }
    unsigned GetNodeId() const { return m_id; }
    SourceType GetSourceType() const { return m_type; }
    int GetChildrenCount() const { return static_cast<int>(m_children.size()); }
    const CpuProfileNode* GetChild(int index) const;
    const CpuProfileNode* GetParent() const { return m_parent.value_or(nullptr); }
    const std::vector<CpuProfileDeoptInfo>& GetDeoptInfos() const;

private:
    friend class CpuProfile;
    friend struct detail::CpuProfiles;
    CpuProfileNode(Isolate* isolate, unsigned id, Optional<CpuProfileNode*> parent)
        : m_isolate(isolate)
        , m_id(id)
        , m_parent(parent)
    {
    }

    Isolate* m_isolate;
    unsigned m_id;
    Optional<CpuProfileNode*> m_parent;
    std::vector<CpuProfileNode*> m_children;
    std::vector<LineTick> m_ticks;
    std::string m_name;
    std::string m_resource;
    int m_scriptId = 0;
    int m_line = kNoLineNumberInfo;
    int m_column = kNoColumnNumberInfo;
    int m_definitionLine = kNoLineNumberInfo;
    SourceType m_type = kInternal;
    bool m_shared = false;
    unsigned m_hits = 0;
};

class CpuProfiler;

class CpuProfile {
public:
    enum SerializationFormat { kJSON };
    Local<String> GetTitle() const;
    const CpuProfileNode* GetTopDownRoot() const { return m_nodes.front().get(); }
    int GetSamplesCount() const { return static_cast<int>(m_samples.size()); }
    const CpuProfileNode* GetSample(int index) const;
    int64_t GetSampleTimestamp(int index) const;
    int64_t GetStartTime() const { return m_start; }
    int64_t GetEndTime() const { return m_end; }
    StateTag GetSampleState(int index) const;
    EmbedderStateTag GetSampleEmbedderState(int index) const;
    void Serialize(OutputStream* stream, SerializationFormat format = kJSON) const;
    void Delete();

private:
    friend class CpuProfiler;
    friend struct detail::CpuProfiles;
    CpuProfile(CpuProfiler* profiler, ProfilerId id, std::string title, CpuProfilingOptions options,
               std::unique_ptr<DiscardedSamplesDelegate> delegate);

    struct Sample {
        CpuProfileNode* node;
        int64_t time;
        StateTag state;
        EmbedderStateTag embedderState;
        std::optional<uint64_t> traceId;
    };
    CpuProfiler* m_profiler;
    ProfilerId m_id;
    std::string m_title;
    CpuProfilingOptions m_options;
    std::unique_ptr<DiscardedSamplesDelegate> m_delegate;
    int64_t m_start;
    int64_t m_end = 0;
    int64_t m_nextSample;
    int m_interval;
    std::vector<std::unique_ptr<CpuProfileNode>> m_nodes;
    std::vector<Sample> m_samples;
};

class CpuProfiler {
public:
    static CpuProfiler* New(Isolate* isolate, CpuProfilingNamingMode naming = kDebugNaming, CpuProfilingLoggingMode logging = kLazyLogging);
    static void CollectSample(Isolate* isolate, std::optional<uint64_t> traceId = std::nullopt);
    static void UseDetailedSourcePositionsForProfiling(Isolate* isolate);
    void Dispose();
    void SetSamplingInterval(int us);
    void SetUsePreciseSampling(bool precise);
    CpuProfilingResult Start(CpuProfilingOptions options, std::unique_ptr<DiscardedSamplesDelegate> delegate = {});
    CpuProfilingResult Start(Local<String> title, CpuProfilingOptions options, std::unique_ptr<DiscardedSamplesDelegate> delegate = {});
    CpuProfilingResult Start(Local<String> title, CpuProfilingMode mode, bool recordSamples = false, unsigned maxSamples = CpuProfilingOptions::kNoSampleLimit);
    CpuProfilingResult Start(Local<String> title, bool recordSamples = false);
    CpuProfilingStatus StartProfiling(Local<String> title, CpuProfilingOptions options, std::unique_ptr<DiscardedSamplesDelegate> delegate = {});
    CpuProfilingStatus StartProfiling(Local<String> title, CpuProfilingMode mode, bool recordSamples = false, unsigned maxSamples = CpuProfilingOptions::kNoSampleLimit);
    CpuProfilingStatus StartProfiling(Local<String> title, bool recordSamples = false);
    CpuProfile* Stop(ProfilerId id);
    CpuProfile* StopProfiling(Local<String> title);

private:
    friend class CpuProfile;
    friend struct detail::CpuProfiles;
    CpuProfiler(Isolate* isolate, CpuProfilingNamingMode naming, CpuProfilingLoggingMode logging);
    ~CpuProfiler() = default;
    bool recording() const;
    void sampleBoundary(CpuProfile* profile);

    Isolate* m_isolate;
    CpuProfilingNamingMode m_naming;
    CpuProfilingLoggingMode m_logging;
    int m_interval = 1000;
    bool m_precise = true;
    std::vector<std::unique_ptr<CpuProfile>> m_profiles;
};

class EmbedderGraph {
public:
    class Node {
    public:
        enum class Detachedness : uint8_t { kUnknown,
                                            kAttached,
                                            kDetached };
        Node() = default;
        virtual ~Node() = default;
        Node(const Node&) = delete;
        Node& operator=(const Node&) = delete;
        virtual const char* Name() = 0;
        virtual size_t SizeInBytes() = 0;
        virtual Node* WrapperNode() { return nullptr; }
        virtual bool IsRootNode() { return false; }
        virtual bool IsEmbedderNode() { return true; }
        virtual const char* NamePrefix() { return nullptr; }
        virtual NativeObject GetNativeObject() { return nullptr; }
        virtual Detachedness GetDetachedness() { return Detachedness::kUnknown; }
        virtual const void* GetAddress() { return nullptr; }
    };

    virtual ~EmbedderGraph() = default;
    virtual Node* V8Node(const Local<Value>& value) = 0;
    virtual Node* V8Node(const Local<Data>& data);
    virtual Node* AddNode(std::unique_ptr<Node> node) = 0;
    virtual void AddEdge(Node* from, Node* to, const char* name = nullptr) = 0;
    virtual void AddNativeSize(size_t size) {}
};

class HeapGraphNode;
class HeapSnapshot;
class HeapSnapshotBuilder;

class HeapGraphEdge {
public:
    enum Type { kContextVariable,
                kElement,
                kProperty,
                kInternal,
                kHidden,
                kShortcut,
                kWeak };
    Type GetType() const { return m_type; }
    Local<Value> GetName() const;
    const HeapGraphNode* GetFromNode() const;
    const HeapGraphNode* GetToNode() const;

private:
    friend class HeapSnapshot;
    friend class HeapSnapshotBuilder;
    HeapGraphEdge(HeapSnapshot* snapshot, Type type, uint32_t from, uint32_t to, uint32_t name)
        : m_snapshot(snapshot)
        , m_type(type)
        , m_from(from)
        , m_to(to)
        , m_name(name)
    {
    }
    HeapSnapshot* m_snapshot;
    Type m_type;
    uint32_t m_from;
    uint32_t m_to;
    uint32_t m_name;
};

class HeapGraphNode {
public:
    enum Type {
        kHidden,
        kArray,
        kString,
        kObject,
        kCode,
        kClosure,
        kRegExp,
        kHeapNumber,
        kNative,
        kSynthetic,
        kConsString,
        kSlicedString,
        kSymbol,
        kBigInt,
        kObjectShape
    };
    Type GetType() const { return m_type; }
    Local<String> GetName() const;
    SnapshotObjectId GetId() const { return m_id; }
    size_t GetShallowSize() const { return m_size; }
    int GetChildrenCount() const { return static_cast<int>(m_edges.size()); }
    const HeapGraphEdge* GetChild(int index) const;

private:
    friend class HeapSnapshot;
    friend class HeapSnapshotBuilder;
    HeapGraphNode(HeapSnapshot* snapshot, Type type, SnapshotObjectId id, uint32_t name, size_t size)
        : m_snapshot(snapshot)
        , m_type(type)
        , m_id(id)
        , m_name(name)
        , m_size(size)
    {
    }
    HeapSnapshot* m_snapshot;
    Type m_type;
    SnapshotObjectId m_id;
    uint32_t m_name;
    size_t m_size;
    uint32_t m_traceNodeId = 0;
    EmbedderGraph::Node::Detachedness m_detachedness = EmbedderGraph::Node::Detachedness::kUnknown;
    std::vector<HeapGraphEdge> m_edges;
};

class HeapSnapshot {
public:
    enum SerializationFormat { kJSON };
    const HeapGraphNode* GetRoot() const { return GetNode(0); }
    const HeapGraphNode* GetNodeById(SnapshotObjectId id) const;
    int GetNodesCount() const { return static_cast<int>(m_nodes.size()); }
    const HeapGraphNode* GetNode(int index) const;
    SnapshotObjectId GetMaxSnapshotJSObjectId() const { return m_maxId; }
    void Serialize(OutputStream* stream, SerializationFormat format = kJSON) const;
    void Delete();

private:
    friend class HeapProfiler;
    friend class HeapSnapshotBuilder;
    friend class HeapGraphEdge;
    friend class HeapGraphNode;
    explicit HeapSnapshot(HeapProfiler* profiler)
        : m_profiler(profiler)
    {
    }
    Local<String> stringAt(uint32_t index) const;
    struct TraceFunction {
        SnapshotObjectId id;
        uint32_t name;
        uint32_t scriptName;
        int scriptId;
        int line;
        int column;
    };
    struct TraceNode {
        uint32_t function;
        uint64_t count;
        uint64_t size;
        std::vector<uint32_t> children;
    };
    struct Location {
        uint32_t index;
        int scriptId;
        int line;
        int column;
    };
    HeapProfiler* m_profiler;
    SnapshotObjectId m_maxId = 1;
    size_t m_extraNativeBytes = 0;
    std::vector<HeapGraphNode> m_nodes;
    std::vector<std::string> m_strings;
    std::vector<std::pair<int64_t, SnapshotObjectId>> m_samples;
    std::vector<TraceFunction> m_traceFunctions;
    std::vector<TraceNode> m_traceNodes;
    std::vector<Location> m_locations;
};

class AllocationProfile {
public:
    struct Allocation {
        size_t size;
        unsigned count;
    };
    struct Node {
        Local<String> name;
        Local<String> script_name;
        int script_id;
        int start_position;
        int line_number;
        int column_number;
        uint32_t node_id;
        std::vector<Node*> children;
        std::vector<Allocation> allocations;
    };
    struct Sample {
        uint32_t node_id;
        size_t size;
        unsigned count;
        uint64_t sample_id;
    };
    virtual Node* GetRootNode() = 0;
    virtual const std::vector<Sample>& GetSamples() = 0;
    virtual ~AllocationProfile() = default;
};

class HeapProfiler {
public:
    ~HeapProfiler();
    static constexpr SnapshotObjectId kUnknownObjectId = 0;
    static constexpr uint16_t kPersistentHandleNoClassId = 0;
    using BuildEmbedderGraphCallback = void (*)(Isolate*, EmbedderGraph*, void*);
    using GetDetachednessCallback = EmbedderGraph::Node::Detachedness (*)(Isolate*, const Local<Value>&, uint16_t, void*);
    void AddBuildEmbedderGraphCallback(BuildEmbedderGraphCallback callback, void* data);
    void RemoveBuildEmbedderGraphCallback(BuildEmbedderGraphCallback callback, void* data);
    void SetGetDetachednessCallback(GetDetachednessCallback callback, void* data);
    std::vector<Local<Value>> GetDetachedJSWrapperObjects();
    void QueryObjects(Local<Context> context, QueryObjectPredicate* predicate, std::vector<Global<Object>>* objects);
    void StartTrackingHeapObjects(bool trackAllocations = false);
    SnapshotObjectId GetHeapStats(OutputStream* stream, int64_t* timestampUs = nullptr);
    void StopTrackingHeapObjects();
    enum SamplingFlags {
        kSamplingNoFlags = 0,
        kSamplingForceGC = 1 << 0,
        kSamplingIncludeObjectsCollectedByMajorGC = 1 << 1,
        kSamplingIncludeObjectsCollectedByMinorGC = 1 << 2,
    };
    bool StartSamplingHeapProfiler(uint64_t sampleInterval = 512 * 1024, int stackDepth = 16,
                                   SamplingFlags flags = kSamplingNoFlags);
    void StopSamplingHeapProfiler();
    AllocationProfile* GetAllocationProfile();
    int GetSnapshotCount() { return static_cast<int>(m_snapshots.size()); }
    const HeapSnapshot* GetHeapSnapshot(int index);
    class ObjectNameResolver {
    public:
        virtual const char* GetName(Local<Object> object) = 0;

    protected:
        virtual ~ObjectNameResolver() = default;
    };
    enum class HeapSnapshotMode { kRegular,
                                  kExposeInternals };
    enum class NumericsMode { kHideNumericValues,
                              kExposeNumericValues };
    struct HeapSnapshotOptions {
        HeapSnapshotOptions() {}
        detail::PointerField<ActivityControl> control;
        detail::PointerField<ObjectNameResolver> global_object_name_resolver;
        HeapSnapshotMode snapshot_mode = HeapSnapshotMode::kRegular;
        NumericsMode numerics_mode = NumericsMode::kHideNumericValues;
        StackState stack_state = StackState::kMayContainHeapPointers;
    };
    const HeapSnapshot* TakeHeapSnapshot(const HeapSnapshotOptions& options = HeapSnapshotOptions());
    const HeapSnapshot* TakeHeapSnapshot(ActivityControl* control, ObjectNameResolver* resolver = nullptr,
                                         bool hideInternals = true, bool captureNumericValue = false);
    bool IsTakingSnapshot();
    const char* CopyNameForHeapSnapshot(const char* name);
    void DeleteAllHeapSnapshots();
    SnapshotObjectId GetObjectId(Local<Value> value);
    SnapshotObjectId GetObjectId(NativeObject value);
    Local<Value> FindObjectById(SnapshotObjectId id);
    void ClearObjectIds();

private:
    friend class Isolate;
    friend class HeapSnapshot;
    friend class HeapSnapshotBuilder;
    friend class HeapGraphEdge;
    explicit HeapProfiler(Isolate* isolate);
    struct IdTable;
    struct Sampler;
    void updateAllocationSampler();
    class ReachableObjects;
    Isolate* m_isolate;
    std::unique_ptr<IdTable> m_ids;
    std::shared_ptr<Sampler> m_sampler;
    std::shared_ptr<Sampler> m_tracker;
    Optional<HeapSnapshotBuilder*> m_builder;
    std::vector<std::unique_ptr<HeapSnapshot>> m_snapshots;
};

} // namespace v8

#endif
