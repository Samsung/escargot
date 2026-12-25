/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_TRACING_COMPAT_H
#define ESCARGOT_V8_TRACING_COMPAT_H

#include <v8-platform.h>

#include <array>
#include <atomic>
#include <mutex>
#include <ostream>
#include <string>
#include <vector>

namespace v8 {
namespace platform {
namespace tracing {

constexpr int kTraceMaxNumArgs = 2;

class TraceObject {
    // Trace arguments share a single 64-bit slot for scalars and pointers.
    template <typename T>
    struct Pointer {
        internal::Optional<T*> value;
        operator T*() const { return value.unwrap(); }
        Pointer& operator=(T* ptr)
        {
            value = internal::Optional<T*>(ptr);
            return *this;
        }
    };

public:
    union ArgValue {
        constexpr ArgValue()
            : as_uint(0)
        {
        }
        uint64_t as_uint;
        int64_t as_int;
        double as_double;
        Pointer<const void> as_pointer;
        Pointer<const char> as_string;
    };

    TraceObject() = default;
    TraceObject(const TraceObject&) = delete;
    TraceObject& operator=(const TraceObject&) = delete;

    void Initialize(char phase, const uint8_t* enabled, const char* name, const char* scope,
                    uint64_t id, uint64_t bindId, int count, const char** names, const uint8_t* types,
                    const uint64_t* values, std::unique_ptr<ConvertableToTraceFormat>* convertables,
                    unsigned flags, int64_t timestamp, int64_t cpuTimestamp);
    void InitializeForTesting(char phase, const uint8_t* enabled, const char* name, const char* scope,
                              uint64_t id, uint64_t bindId, int count, const char** names, const uint8_t* types,
                              const uint64_t* values, std::unique_ptr<ConvertableToTraceFormat>* convertables,
                              unsigned flags, int pid, int tid, int64_t ts, int64_t tts, uint64_t duration, uint64_t cpuDuration);
    void UpdateDuration(int64_t timestamp, int64_t cpuTimestamp);
    int pid() const { return m_pid; }
    int tid() const { return m_tid; }
    char phase() const { return m_phase; }
    const uint8_t* category_enabled_flag() const { return m_enabled.unwrap(); }
    const char* name() const { return m_name.load(std::memory_order_acquire).unwrap(); }
    const char* scope() const { return m_scope.unwrap(); }
    uint64_t id() const { return m_id; }
    uint64_t bind_id() const { return m_bindId; }
    int num_args() const { return m_count; }
    const char** arg_names() { return m_names.data(); }
    uint8_t* arg_types() { return m_types.data(); }
    ArgValue* arg_values() { return m_values.data(); }
    std::unique_ptr<ConvertableToTraceFormat>* arg_convertables() { return m_convertables.data(); }
    unsigned int flags() const { return m_flags; }
    int64_t ts() const { return m_timestamp; }
    int64_t tts() const { return m_cpuTimestamp; }
    uint64_t duration() const { return m_duration; }
    uint64_t cpu_duration() const { return m_cpuDuration; }

private:
    std::unique_ptr<char[]> m_copy;
    int m_pid = 0;
    int m_tid = 0;
    char m_phase = 0;
    internal::Optional<const uint8_t*> m_enabled;
    friend class TraceBufferChunk;
    std::atomic<internal::Optional<const char*>> m_name{};
    internal::Optional<const char*> m_scope;
    uint64_t m_id = 0;
    uint64_t m_bindId = 0;
    int m_count = 0;
    std::array<const char*, kTraceMaxNumArgs> m_names{ "", "" };
    std::array<uint8_t, kTraceMaxNumArgs> m_types{};
    std::array<ArgValue, kTraceMaxNumArgs> m_values{};
    std::array<std::unique_ptr<ConvertableToTraceFormat>, kTraceMaxNumArgs> m_convertables;
    unsigned m_flags = 0;
    int64_t m_timestamp = 0;
    int64_t m_cpuTimestamp = 0;
    uint64_t m_duration = 0;
    uint64_t m_cpuDuration = 0;
};

class TraceWriter {
public:
    virtual ~TraceWriter() = default;
    virtual void AppendTraceEvent(TraceObject* event) = 0;
    virtual void Flush() = 0;
    static TraceWriter* CreateJSONTraceWriter(std::ostream& stream);
    static TraceWriter* CreateJSONTraceWriter(std::ostream& stream, const std::string& tag);
};

class TraceBufferChunk {
public:
    static constexpr size_t kChunkSize = 64;
    explicit TraceBufferChunk(uint32_t seq)
        : m_seq(seq)
    {
    }
    void Reset(uint32_t seq);
    bool IsFull() const { return m_size == kChunkSize; }
    TraceObject* AddTraceEvent(size_t* index);
    TraceObject* GetEventAt(size_t index) { return index < m_size ? &m_events[index] : nullptr; }
    uint32_t seq() const { return m_seq; }
    size_t size() const { return m_size; }

private:
    std::array<TraceObject, kChunkSize> m_events;
    uint32_t m_seq;
    size_t m_size = 0;
};

class TraceBuffer {
public:
    static constexpr size_t kRingBufferChunks = 1024;
    static TraceBuffer* CreateTraceBufferRingBuffer(size_t chunks, TraceWriter* writer);
    virtual ~TraceBuffer() = default;
    virtual TraceObject* AddTraceEvent(uint64_t* handle) = 0;
    virtual TraceObject* GetEventByHandle(uint64_t handle) = 0;
    virtual bool Flush() = 0;
};

enum TraceRecordMode { RECORD_UNTIL_FULL,
                       RECORD_CONTINUOUSLY,
                       RECORD_AS_MUCH_AS_POSSIBLE,
                       ECHO_TO_CONSOLE };

class TraceConfig {
public:
    using StringList = std::vector<std::string>;
    static TraceConfig* CreateDefaultTraceConfig();
    TraceRecordMode GetTraceRecordMode() const { return m_mode; }
    void SetTraceRecordMode(TraceRecordMode mode) { m_mode = mode; }
    void EnableSystrace() { m_systrace = true; }
    void EnableArgumentFilter() { m_filter = true; }
    bool IsSystraceEnabled() const { return m_systrace; }
    bool IsArgumentFilterEnabled() const { return m_filter; }
    bool IsCategoryGroupEnabled(const char* group) const;
    void AddIncludedCategory(const char* category);
    const StringList& GetEnabledCategories() const { return m_categories; }

private:
    TraceRecordMode m_mode = RECORD_UNTIL_FULL;
    bool m_systrace = false;
    bool m_filter = false;
    StringList m_categories;
};

class TracingController : public v8::TracingController {
public:
    enum CategoryGroupEnabledFlags {
        ENABLED_FOR_RECORDING = 1 << 0,
        ENABLED_FOR_EVENT_CALLBACK = 1 << 2,
        ENABLED_FOR_ETW_EXPORT = 1 << 3
    };
    ~TracingController() override;
    static const char* GetCategoryGroupName(const uint8_t* enabled);
    void Initialize(TraceBuffer* buffer);
    void StartTracing(TraceConfig* config);
    void StopTracing();
    const uint8_t* GetCategoryGroupEnabled(const char* name) override;
    uint64_t AddTraceEvent(
        char phase, const uint8_t* categoryEnabledFlag, const char* name,
        const char* scope, uint64_t id, uint64_t bindId, int32_t numArgs,
        const char** argNames, const uint8_t* argTypes,
        const uint64_t* argValues,
        std::unique_ptr<ConvertableToTraceFormat>* argConvertables,
        unsigned int flags) override;
    uint64_t AddTraceEventWithTimestamp(
        char phase, const uint8_t* categoryEnabledFlag, const char* name,
        const char* scope, uint64_t id, uint64_t bindId, int32_t numArgs,
        const char** argNames, const uint8_t* argTypes,
        const uint64_t* argValues,
        std::unique_ptr<ConvertableToTraceFormat>* argConvertables,
        unsigned int flags, int64_t timestamp) override;
    void UpdateTraceEventDuration(const uint8_t* categoryEnabledFlag,
                                  const char* name, uint64_t handle) override;
    void AddTraceStateObserver(TraceStateObserver* observer) override;
    void RemoveTraceStateObserver(TraceStateObserver* observer) override;

protected:
    virtual int64_t CurrentTimestampMicroseconds();
    virtual int64_t CurrentCpuTimestampMicroseconds();

private:
    struct Category {
        std::string name;
        uint8_t enabled;
    };
    void updateCategory(Category& category);
    std::mutex m_mutex;
    std::vector<std::unique_ptr<Category>> m_categories;
    std::shared_ptr<TraceBuffer> m_buffer;
    std::unique_ptr<TraceConfig> m_config;
    std::vector<TraceStateObserver*> m_observers;
    bool m_recording = false;
};

} // namespace tracing
} // namespace platform
} // namespace v8

#endif // ESCARGOT_V8_TRACING_COMPAT_H
