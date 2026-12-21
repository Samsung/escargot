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

class OutputStream {
public:
    enum WriteResult { kContinue,
                       kAbort };
    virtual ~OutputStream() = default;
    virtual void EndOfStream() = 0;
    virtual int GetChunkSize() { return 1024; }
    virtual WriteResult WriteAsciiChunk(char* data, int size) = 0;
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
    std::vector<HeapGraphNode> m_nodes;
    std::vector<std::string> m_strings;
};

class HeapProfiler {
public:
    ~HeapProfiler();
    static constexpr SnapshotObjectId kUnknownObjectId = 0;
    int GetSnapshotCount() { return static_cast<int>(m_snapshots.size()); }
    const HeapSnapshot* GetHeapSnapshot(int index);
    const HeapSnapshot* TakeHeapSnapshot();
    void DeleteAllHeapSnapshots();
    SnapshotObjectId GetObjectId(Local<Value> value);
    Local<Value> FindObjectById(SnapshotObjectId id);
    void ClearObjectIds();

private:
    friend class Isolate;
    friend class HeapSnapshot;
    friend class HeapSnapshotBuilder;
    friend class HeapGraphEdge;
    explicit HeapProfiler(Isolate* isolate);
    struct IdTable;
    Isolate* m_isolate;
    std::unique_ptr<IdTable> m_ids;
    std::vector<std::unique_ptr<HeapSnapshot>> m_snapshots;
};

} // namespace v8

#endif
