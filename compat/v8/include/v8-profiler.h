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

namespace v8 {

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
    HeapProfiler* m_profiler;
    SnapshotObjectId m_maxId = 1;
    size_t m_extraNativeBytes = 0;
    std::vector<HeapGraphNode> m_nodes;
    std::vector<std::string> m_strings;
    std::vector<std::pair<int64_t, SnapshotObjectId>> m_samples;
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
    class ReachableObjects;
    Isolate* m_isolate;
    std::unique_ptr<IdTable> m_ids;
    Optional<HeapSnapshotBuilder*> m_builder;
    std::vector<std::unique_ptr<HeapSnapshot>> m_snapshots;
};

} // namespace v8

#endif
