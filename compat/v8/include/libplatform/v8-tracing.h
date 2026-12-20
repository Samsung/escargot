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

#include <ostream>
#include <string>
#include <vector>

namespace v8 {
namespace platform {
namespace tracing {

class TraceObject {
public:
    char phase = 0;
    std::string name;
    std::string category;
    uint64_t id = 0;
    int64_t timestamp = 0;
};

class TraceWriter {
public:
    virtual ~TraceWriter() = default;
    virtual void AppendTraceEvent(TraceObject* event) = 0;
    virtual void Flush() = 0;
    static TraceWriter* CreateJSONTraceWriter(std::ostream& stream);
};

class TraceBuffer {
public:
    static constexpr size_t kRingBufferChunks = 4;
    static TraceBuffer* CreateTraceBufferRingBuffer(size_t chunks,
                                                    TraceWriter* writer);
    explicit TraceBuffer(TraceWriter* writer);
    void Add(TraceObject* event);
    void Flush();

private:
    std::unique_ptr<TraceWriter> m_writer;
};

class TraceConfig {
public:
    static TraceConfig* CreateDefaultTraceConfig();
    void AddIncludedCategory(const char* category);
    const std::vector<std::string>& categories() const { return m_categories; }

private:
    std::vector<std::string> m_categories;
};

class TracingController final : public v8::TracingController {
public:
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

private:
    std::unique_ptr<TraceBuffer> m_buffer;
    std::unique_ptr<TraceConfig> m_config;
    std::vector<TraceStateObserver*> m_observers;
    uint8_t m_enabled = 0;
    uint64_t m_nextHandle = 1;
};

} // namespace tracing
} // namespace platform
} // namespace v8

#endif // ESCARGOT_V8_TRACING_COMPAT_H
