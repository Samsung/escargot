/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include <libplatform/v8-tracing.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <locale>
#include <map>
#include <new>
#include <sstream>
#include <string_view>
#include <thread>
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace v8 {
namespace platform {
namespace tracing {

namespace {
enum ArgType : uint8_t { Bool = 1,
                         Unsigned,
                         Signed,
                         Double,
                         PointerArg,
                         String,
                         CopyString,
                         Convertable };
constexpr unsigned kCopy = 1;
constexpr unsigned kHasId = 1 << 1;
constexpr unsigned kFlowIn = 1 << 7;
constexpr unsigned kFlowOut = 1 << 8;
} // namespace

void TraceObject::Initialize(char phase, const uint8_t* enabled, const char* name, const char* scope,
                             uint64_t id, uint64_t bindId, int count, const char** names,
                             const uint8_t* types, const uint64_t* values,
                             std::unique_ptr<ConvertableToTraceFormat>* convertables, unsigned flags,
                             int64_t timestamp, int64_t cpuTimestamp)
{
#if defined(__linux__)
    int pid = getpid();
    int tid = static_cast<int>(syscall(SYS_gettid));
#else
    int pid = 0;
    int tid = static_cast<int>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
    InitializeForTesting(phase, enabled, name, scope, id, bindId, count, names, types, values, convertables,
                         flags, pid, tid, timestamp, cpuTimestamp, 0, 0);
}

void TraceObject::InitializeForTesting(char phase, const uint8_t* enabled, const char* name, const char* scope,
                                       uint64_t id, uint64_t bindId, int count, const char** names,
                                       const uint8_t* types, const uint64_t* values,
                                       std::unique_ptr<ConvertableToTraceFormat>* convertables, unsigned flags,
                                       int pid, int tid, int64_t ts, int64_t tts, uint64_t duration, uint64_t cpuDuration)
{
    m_pid = pid;
    m_tid = tid;
    m_phase = phase;
    m_enabled = internal::Optional<const uint8_t*>(enabled);
    m_name.store({}, std::memory_order_relaxed);
    m_scope = internal::Optional<const char*>(scope);
    m_id = id;
    m_bindId = bindId;
    m_count = names && types && values ? std::clamp(count, 0, kTraceMaxNumArgs) : 0;
    m_flags = flags;
    m_timestamp = ts;
    m_cpuTimestamp = tts;
    m_duration = duration;
    m_cpuDuration = cpuDuration;
    m_convertables = {};
    bool copy = flags & kCopy;
    size_t bytes = copy ? (name ? strlen(name) + 1 : 0) + (scope ? strlen(scope) + 1 : 0) : 0;
    for (int i = 0; i < m_count; ++i) {
        m_names[i] = names[i] ? names[i] : "";
        m_types[i] = copy && types[i] == String ? static_cast<uint8_t>(CopyString) : types[i];
        m_values[i].as_uint = values[i];
        if (m_types[i] == Convertable && convertables)
            m_convertables[i] = std::move(convertables[i]);
        if (copy)
            bytes += strlen(m_names[i]) + 1;
        if (m_types[i] == CopyString && values[i])
            bytes += strlen(reinterpret_cast<const char*>(values[i])) + 1;
    }

    // A single owned block keeps copied names, the optional scope and all
    // string arguments valid until the ring buffer recycles this event.
    auto storage = bytes ? std::make_unique<char[]>(bytes) : std::unique_ptr<char[]>();
    size_t offset = 0;
    auto retain = [&](const char* text) {
        size_t length = strlen(text) + 1;
        auto* result = storage.get() + offset;
        std::memcpy(result, text, length);
        offset += length;
        return result;
    };
    if (copy) {
        if (name)
            name = retain(name);
        if (scope)
            m_scope = internal::Optional<const char*>(retain(scope));
    }
    for (int i = 0; i < m_count; ++i) {
        if (copy)
            m_names[i] = retain(m_names[i]);
        if (m_types[i] == CopyString || m_types[i] == String) {
            auto* text = reinterpret_cast<const char*>(values[i]);
            auto* stored = text && m_types[i] == CopyString ? retain(text) : text;
            new (&m_values[i].as_string) Pointer<const char>{ internal::Optional<const char*>(stored) };
        } else if (m_types[i] == PointerArg) {
            new (&m_values[i].as_pointer) Pointer<const void>{ internal::Optional<const void*>(reinterpret_cast<const void*>(values[i])) };
        }
    }
    m_copy = std::move(storage);
    // Node's asynchronous trace buffer checks name() to skip a slot
    // that a producer has reserved but has not finished initializing.
    m_name.store(internal::Optional<const char*>(name), std::memory_order_release);
}

void TraceObject::UpdateDuration(int64_t timestamp, int64_t cpuTimestamp)
{
    m_duration = static_cast<uint64_t>(timestamp) - static_cast<uint64_t>(m_timestamp);
    m_cpuDuration = static_cast<uint64_t>(cpuTimestamp) - static_cast<uint64_t>(m_cpuTimestamp);
}

void TraceBufferChunk::Reset(uint32_t seq)
{
    m_seq = seq;
    m_size = 0;
}

TraceObject* TraceBufferChunk::AddTraceEvent(size_t* index)
{
    if (!index || IsFull())
        return nullptr;
    *index = m_size++;
    m_events[*index].m_name.store({}, std::memory_order_relaxed);
    return &m_events[*index];
}

namespace {
class RingBuffer final : public TraceBuffer {
public:
    RingBuffer(size_t count, TraceWriter* writer)
        : m_writer(writer)
        , m_chunks(std::max<size_t>(1, count))
    {
    }

    TraceObject* AddTraceEvent(uint64_t* handle) override
    {
        if (!handle)
            return nullptr;
        std::lock_guard<std::mutex> lock(m_lock);
        if (!m_count || m_chunks[m_current]->IsFull()) {
            m_current = m_count ? (m_current + 1) % m_chunks.size() : 0;
            m_count = std::min(m_count + 1, m_chunks.size());
            auto& chunk = m_chunks[m_current];
            if (chunk)
                chunk->Reset(m_next++);
            else
                chunk = std::make_unique<TraceBufferChunk>(m_next++);
        }
        auto& chunk = m_chunks[m_current];
        size_t index = 0;
        auto* event = chunk->AddTraceEvent(&index);
        *handle = (static_cast<uint64_t>(chunk->seq()) * m_chunks.size() + m_current) * TraceBufferChunk::kChunkSize + index;
        return event;
    }

    TraceObject* GetEventByHandle(uint64_t handle) override
    {
        std::lock_guard<std::mutex> lock(m_lock);
        auto serial = handle / TraceBufferChunk::kChunkSize;
        auto& chunk = m_chunks[serial % m_chunks.size()];
        if (!chunk || serial / m_chunks.size() != chunk->seq())
            return nullptr;
        return chunk->GetEventAt(handle % TraceBufferChunk::kChunkSize);
    }

    bool Flush() override
    {
        std::lock_guard<std::mutex> lock(m_lock);
        if (!m_writer)
            return false;
        size_t index = (m_current + 1 + m_chunks.size() - m_count) % m_chunks.size();
        for (size_t n = 0; n < m_count; ++n) {
            auto& chunk = m_chunks[index];
            for (size_t i = 0; i < chunk->size(); ++i)
                m_writer->AppendTraceEvent(chunk->GetEventAt(i));
            index = (index + 1) % m_chunks.size();
        }
        m_count = 0;
        m_writer->Flush();
        return true;
    }

private:
    std::mutex m_lock;
    std::unique_ptr<TraceWriter> m_writer;
    std::vector<std::unique_ptr<TraceBufferChunk>> m_chunks;
    size_t m_count = 0;
    size_t m_current = 0;
    uint32_t m_next = 1;
};
} // namespace

TraceBuffer* TraceBuffer::CreateTraceBufferRingBuffer(size_t chunks, TraceWriter* writer)
{
    return new RingBuffer(chunks, writer);
}

TraceConfig* TraceConfig::CreateDefaultTraceConfig()
{
    auto* config = new TraceConfig;
    config->AddIncludedCategory("v8");
    return config;
}

void TraceConfig::AddIncludedCategory(const char* category)
{
    if (category && *category)
        m_categories.emplace_back(category);
}

bool TraceConfig::IsCategoryGroupEnabled(const char* group) const
{
    if (!group)
        return false;
    std::string_view pending(group);
    while (!pending.empty()) {
        auto end = pending.find(',');
        auto name = pending.substr(0, end);
        if (std::find(m_categories.begin(), m_categories.end(), name) != m_categories.end())
            return true;
        if (end == std::string_view::npos)
            break;
        pending.remove_prefix(end + 1);
    }
    return false;
}


namespace {

void quote(std::ostream& out, const char* text)
{
    out.put('"');
    for (; *text; ++text) {
        auto c = static_cast<unsigned char>(*text);
        switch (c) {
        case '"':
            out << "\\\"";
            break;
        case '\\':
            out << "\\\\";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        case '\b':
            out << "\\b";
            break;
        case '\f':
            out << "\\f";
            break;
        default:
            if (c < 32) {
                constexpr char digits[] = "0123456789abcdef";
                out << "\\u00" << digits[c >> 4] << digits[c & 15];
            } else {
                out.put(*text);
            }
        }
    }
    out.put('"');
}

void argument(std::ostream& out, TraceObject& event, int index)
{
    const auto& value = event.arg_values()[index];
    switch (event.arg_types()[index]) {
    case Bool:
        out << (value.as_uint ? "true" : "false");
        break;
    case Unsigned:
        out << value.as_uint;
        break;
    case Signed:
        out << value.as_int;
        break;
    case Double: {
        double number = value.as_double;
        if (!std::isfinite(number)) {
            quote(out, std::isnan(number) ? "NaN" : (number < 0 ? "-Infinity" : "Infinity"));
            break;
        }
        std::ostringstream real;
        real.imbue(std::locale::classic());
        real << number;
        auto digits = real.str();
        out << digits;
        if (digits.find_first_of("eE.") == std::string::npos)
            out << ".0";
        break;
    }
    case PointerArg:
        out << '"' << static_cast<const void*>(value.as_pointer) << '"';
        break;
    case String:
    case CopyString: {
        const char* text = value.as_string;
        quote(out, text ? text : "nullptr");
        break;
    }
    case Convertable: {
        std::string json;
        if (auto& payload = event.arg_convertables()[index])
            payload->AppendAsTraceFormat(&json);
        out << (json.empty() ? "null" : json);
        break;
    }
    default:
        out << "null";
    }
}

class JSONTraceWriter final : public TraceWriter {
public:
    JSONTraceWriter(std::ostream& stream, const std::string& tag)
        : m_stream(stream)
    {
        m_stream << '{';
        quote(m_stream, tag.c_str());
        m_stream << ":[";
    }

    ~JSONTraceWriter() override { m_stream << "]}"; }

    void AppendTraceEvent(TraceObject* event) override
    {
        if (!event || !event->name())
            return;
        // Keep numbers independent of any formatting or locale set by
        // the owner of the output stream.
        std::ostringstream out;
        out.imbue(std::locale::classic());
        if (m_hasEvent)
            out << ',';
        m_hasEvent = true;
        out << "{\"pid\":" << event->pid() << ",\"tid\":" << event->tid()
            << ",\"ts\":" << event->ts() << ",\"tts\":" << event->tts() << ",\"ph\":";
        char phase[] = { event->phase(), 0 };
        quote(out, phase);
        out << ",\"cat\":";
        quote(out, TracingController::GetCategoryGroupName(event->category_enabled_flag()));
        out << ",\"name\":";
        quote(out, event->name());
        out << ",\"dur\":" << event->duration() << ",\"tdur\":" << event->cpu_duration();
        if (event->flags() & (kFlowIn | kFlowOut)) {
            out << ",\"bind_id\":\"0x" << std::hex << event->bind_id() << std::dec << '"';
            if (event->flags() & kFlowIn)
                out << ",\"flow_in\":true";
            if (event->flags() & kFlowOut)
                out << ",\"flow_out\":true";
        }
        if (event->flags() & kHasId) {
            if (auto* scope = event->scope()) {
                out << ",\"scope\":";
                quote(out, scope);
            }
            out << ",\"id\":\"0x" << std::hex << event->id() << std::dec << '"';
        }
        out << ",\"args\":{";
        for (int i = 0; i < event->num_args(); ++i) {
            if (i)
                out << ',';
            quote(out, event->arg_names()[i]);
            out << ':';
            argument(out, *event, i);
        }
        out << "}}";
        m_stream << out.str();
    }

    void Flush() override { m_stream.flush(); }

private:
    std::ostream& m_stream;
    bool m_hasEvent = false;
};

} // namespace

TraceWriter* TraceWriter::CreateJSONTraceWriter(std::ostream& stream)
{
    return CreateJSONTraceWriter(stream, "traceEvents");
}

TraceWriter* TraceWriter::CreateJSONTraceWriter(std::ostream& stream, const std::string& tag)
{
    return new JSONTraceWriter(stream, tag);
}


namespace {
std::mutex g_namesLock;
std::map<const uint8_t*, const char*> g_categoryNames;
} // namespace

TracingController::~TracingController()
{
    StopTracing();
    std::lock_guard<std::mutex> lock(g_namesLock);
    for (const auto& category : m_categories)
        g_categoryNames.erase(&category->enabled);
}

void TracingController::Initialize(TraceBuffer* buffer)
{
    std::shared_ptr<TraceBuffer> owned(buffer);
    std::lock_guard<std::mutex> lock(m_mutex);
    owned.swap(m_buffer);
}

void TracingController::updateCategory(Category& category)
{
    // Instrumentation caches the flag address before tracing starts.
    uint8_t value = m_recording && (category.name == "__metadata" || m_config->IsCategoryGroupEnabled(category.name.c_str()))
        ? ENABLED_FOR_RECORDING
        : 0;
#if defined(__GNUC__)
    __atomic_store_n(&category.enabled, value, __ATOMIC_RELAXED);
#else
    category.enabled = value;
#endif
}

const uint8_t* TracingController::GetCategoryGroupEnabled(const char* name)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!name)
        name = "";
    for (const auto& item : m_categories) {
        if (item->name == name)
            return &item->enabled;
    }
    auto category = std::make_unique<Category>();
    category->name = name;
    updateCategory(*category);
    auto* flag = &category->enabled;
    std::lock_guard<std::mutex> names(g_namesLock);
    g_categoryNames.emplace(flag, category->name.c_str());
    m_categories.push_back(std::move(category));
    return flag;
}

const char* TracingController::GetCategoryGroupName(const uint8_t* enabled)
{
    std::lock_guard<std::mutex> lock(g_namesLock);
    auto it = g_categoryNames.find(enabled);
    return it == g_categoryNames.end() ? "" : it->second;
}

void TracingController::StartTracing(TraceConfig* config)
{
    std::vector<TraceStateObserver*> observers;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_config.reset(config ? config : TraceConfig::CreateDefaultTraceConfig());
        m_recording = true;
        for (const auto& category : m_categories)
            updateCategory(*category);
        observers = m_observers;
    }
    for (auto* observer : observers)
        observer->OnTraceEnabled();
}

void TracingController::StopTracing()
{
    std::shared_ptr<TraceBuffer> buffer;
    std::vector<TraceStateObserver*> observers;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_recording)
            return;
        m_recording = false;
        for (const auto& category : m_categories)
            updateCategory(*category);
        buffer = m_buffer;
        observers = m_observers;
    }
    for (auto* observer : observers)
        observer->OnTraceDisabled();
    if (buffer)
        buffer->Flush();
}

void TracingController::AddTraceStateObserver(TraceStateObserver* observer)
{
    if (!observer)
        return;
    bool active = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (std::find(m_observers.begin(), m_observers.end(), observer) == m_observers.end())
            m_observers.push_back(observer);
        active = m_recording;
    }
    if (active)
        observer->OnTraceEnabled();
}

void TracingController::RemoveTraceStateObserver(TraceStateObserver* observer)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_observers.erase(std::remove(m_observers.begin(), m_observers.end(), observer), m_observers.end());
}

int64_t TracingController::CurrentTimestampMicroseconds()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int64_t TracingController::CurrentCpuTimestampMicroseconds()
{
#if defined(CLOCK_THREAD_CPUTIME_ID)
    timespec sample{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &sample) == 0)
        return static_cast<int64_t>(sample.tv_sec) * 1000000 + sample.tv_nsec / 1000;
#endif
    return static_cast<int64_t>(std::clock() * (1000000.0 / CLOCKS_PER_SEC));
}


uint64_t TracingController::AddTraceEvent(
    char phase, const uint8_t* enabled, const char* name, const char* scope,
    uint64_t id, uint64_t bindId, int32_t numArgs, const char** argNames,
    const uint8_t* argTypes, const uint64_t* argValues,
    std::unique_ptr<ConvertableToTraceFormat>* argConvertables, unsigned flags)
{
    return AddTraceEventWithTimestamp(phase, enabled, name, scope, id, bindId, numArgs, argNames,
                                      argTypes, argValues, argConvertables, flags, CurrentTimestampMicroseconds());
}

uint64_t TracingController::AddTraceEventWithTimestamp(
    char phase, const uint8_t* enabled, const char* name, const char* scope,
    uint64_t id, uint64_t bindId, int32_t numArgs, const char** argNames,
    const uint8_t* argTypes, const uint64_t* argValues,
    std::unique_ptr<ConvertableToTraceFormat>* argConvertables, unsigned flags, int64_t timestamp)
{
    auto cpu = CurrentCpuTimestampMicroseconds();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_recording || !m_buffer)
        return 0;
    uint64_t handle = 0;
    auto* event = m_buffer->AddTraceEvent(&handle);
    if (!event)
        return 0;
    event->Initialize(phase, enabled, name, scope, id, bindId, numArgs, argNames, argTypes,
                      argValues, argConvertables, flags, timestamp, cpu);
    return handle;
}

void TracingController::UpdateTraceEventDuration(const uint8_t*, const char*, uint64_t handle)
{
    auto now = CurrentTimestampMicroseconds();
    auto cpu = CurrentCpuTimestampMicroseconds();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_recording && m_buffer) {
        if (auto* event = m_buffer->GetEventByHandle(handle))
            event->UpdateDuration(now, cpu);
    }
}


} // namespace tracing
} // namespace platform
} // namespace v8
