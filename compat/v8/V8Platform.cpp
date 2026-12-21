/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8.h"
#include <libplatform/libplatform.h>
#include <libplatform/v8-tracing.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <ostream>
#include <thread>
#include <vector>

namespace v8 {
namespace platform {
namespace {

using Clock = std::chrono::steady_clock;

class TaskQueue {
public:
    void post(std::unique_ptr<Task> task, double delay, bool nonNestable = false, TaskPriority priority = TaskPriority::kUserVisible)
    {
        if (!std::isfinite(delay) || delay < 0)
            delay = 0;
        auto due = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(std::min(delay, 1e9)));
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_stopped) {
            m_tasks.push_back({ due, std::move(task), nonNestable, priority });
            m_changed.notify_all();
        }
    }
    std::unique_ptr<Task> take(bool wait, bool nested = false)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            if (m_stopped)
                return {};
            auto now = Clock::now();
            auto next = m_tasks.end();
            for (auto it = m_tasks.begin(); it != m_tasks.end(); ++it) {
                if (nested && it->nonNestable)
                    continue;
                if (next == m_tasks.end() || (it->due < next->due && (next->due > now || it->priority == next->priority))
                    || (it->due <= now && next->due <= now && it->priority > next->priority))
                    next = it;
            }
            if (next != m_tasks.end() && next->due <= now) {
                auto task = std::move(next->task);
                m_tasks.erase(next);
                return task;
            }
            if (!wait)
                return {};
            if (next == m_tasks.end())
                m_changed.wait(lock);
            else {
                auto due = next->due;
                m_changed.wait_until(lock, due);
            }
        }
    }
    void shutdown()
    {
        std::vector<Entry> discarded;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stopped = true;
            discarded.swap(m_tasks);
        }
        m_changed.notify_all();
    }

private:
    struct Entry {
        Clock::time_point due;
        std::unique_ptr<Task> task;
        bool nonNestable;
        TaskPriority priority;
    };
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::vector<Entry> m_tasks;
    bool m_stopped = false;
};

class DefaultTaskRunner final : public TaskRunner {
public:
    DefaultTaskRunner(std::thread::id owner, bool idle)
        : m_owner(owner)
        , m_idle(idle)
    {
    }
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    void PostTask(std::unique_ptr<Task> task) override { PostTaskImpl(std::move(task), {}); }
    void PostDelayedTask(std::unique_ptr<Task> task, double delay) override { PostDelayedTaskImpl(std::move(task), delay, {}); }
    void PostIdleTask(std::unique_ptr<IdleTask> task) override { PostIdleTaskImpl(std::move(task), {}); }
#endif
    void PostTaskImpl(std::unique_ptr<Task> task, const SourceLocation&) override { m_queue.post(std::move(task), 0); }
    void PostDelayedTaskImpl(std::unique_ptr<Task> task, double delay, const SourceLocation&) override
    {
        m_queue.post(std::move(task), delay);
    }
    void PostNonNestableTaskImpl(std::unique_ptr<Task> task, const SourceLocation&) override
    {
        m_queue.post(std::move(task), 0, true);
    }
    void PostNonNestableDelayedTaskImpl(std::unique_ptr<Task> task, double delay, const SourceLocation&) override
    {
        m_queue.post(std::move(task), delay, true);
    }
    void PostIdleTaskImpl(std::unique_ptr<IdleTask> task, const SourceLocation&) override
    {
        std::lock_guard<std::mutex> lock(m_idleMutex);
        if (m_idle && !m_stopped)
            m_idleTasks.push_back(std::move(task));
    }
    bool IdleTasksEnabled() override { return m_idle; }
    bool pump(bool wait)
    {
        if (std::this_thread::get_id() != m_owner)
            return false;
        auto task = m_queue.take(wait, m_depth != 0);
        if (!task)
            return false;
        struct Scope {
            unsigned& depth;
            ~Scope() { --depth; }
        } scope{ m_depth };
        ++m_depth;
        task->Run();
        return true;
    }
    void runIdle(double seconds)
    {
        if (std::this_thread::get_id() != m_owner || !m_idle || seconds <= 0)
            return;
        double deadline = std::chrono::duration<double>(Clock::now().time_since_epoch()).count() + seconds;
        for (;;) {
            if (std::chrono::duration<double>(Clock::now().time_since_epoch()).count() >= deadline)
                return;
            std::unique_ptr<IdleTask> task;
            {
                std::lock_guard<std::mutex> lock(m_idleMutex);
                if (m_idleTasks.empty())
                    return;
                task = std::move(m_idleTasks.front());
                m_idleTasks.erase(m_idleTasks.begin());
            }
            task->Run(deadline);
        }
    }
    void shutdown()
    {
        m_queue.shutdown();
        std::vector<std::unique_ptr<IdleTask>> discarded;
        {
            std::lock_guard<std::mutex> lock(m_idleMutex);
            m_stopped = true;
            discarded.swap(m_idleTasks);
        }
    }

private:
    TaskQueue m_queue;
    std::thread::id m_owner;
    bool m_idle;
    bool m_stopped = false;
    unsigned m_depth = 0;
    std::mutex m_idleMutex;
    std::vector<std::unique_ptr<IdleTask>> m_idleTasks;
};

class DefaultTracingController final : public TracingController {
public:
    const uint8_t* GetCategoryGroupEnabled(const char*) override { return &m_disabled; }
    uint64_t AddTraceEvent(char, const uint8_t*, const char*, const char*,
                           uint64_t, uint64_t, int32_t, const char**,
                           const uint8_t*, const uint64_t*,
                           std::unique_ptr<ConvertableToTraceFormat>*,
                           unsigned int) override
    {
        return 0;
    }
    uint64_t AddTraceEventWithTimestamp(
        char, const uint8_t*, const char*, const char*, uint64_t, uint64_t,
        int32_t, const char**, const uint8_t*, const uint64_t*,
        std::unique_ptr<ConvertableToTraceFormat>*, unsigned int,
        int64_t) override
    {
        return 0;
    }
    void UpdateTraceEventDuration(const uint8_t*, const char*, uint64_t) override {}
    void AddTraceStateObserver(TraceStateObserver*) override {}
    void RemoveTraceStateObserver(TraceStateObserver*) override {}

private:
    uint8_t m_disabled = 0;
};

// A queued task holds only a weak reference. Once it starts, the worker
// owns the job until Run returns, even after CancelAndDetach drops the handle.
class JobState final : public std::enable_shared_from_this<JobState> {
    class Worker final : public Task {
    public:
        Worker(std::weak_ptr<JobState> job, size_t generation)
            : m_job(std::move(job))
            , m_generation(generation)
        {
        }

        void Run() override
        {
            if (auto job = m_job.lock())
                job->run(false, m_generation);
        }

    private:
        std::weak_ptr<JobState> m_job;
        size_t m_generation;
    };

    class Delegate final : public JobDelegate {
    public:
        Delegate(JobState& job, uint8_t id, bool joining)
            : m_job(job)
            , m_id(id)
            , m_joining(joining)
        {
        }
        bool ShouldYield() override { return m_job.m_cancelled; }
        uint8_t GetTaskId() override { return m_id; }
        bool IsJoiningThread() const override { return m_joining; }
        void NotifyConcurrencyIncrease() override { m_job.schedule(); }

    private:
        JobState& m_job;
        uint8_t m_id;
        bool m_joining;
    };

public:
    JobState(Platform* platform, TaskPriority priority, std::unique_ptr<JobTask> task, size_t workers)
        : m_platform(platform)
        , m_priority(priority)
        , m_task(std::move(task))
        , m_slots(std::min(workers, size_t(255)) + 1, false)
    {
    }

    bool active()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return !m_cancelled && (m_active || m_task->GetMaxConcurrency(0) != 0);
    }

    void schedule(Optional<TaskPriority> requested = {})
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_cancelled)
            return;
        if (requested && m_priority != requested.value()) {
            // The platform owns queued tasks. Invalidate just those that
            // have not started yet and re-post them with the new priority.
            m_priority = requested.value();
            ++m_generation;
            m_pending = 0;
        }
        size_t limit = std::min(m_slots.size() - 1 + size_t(m_joining), m_task->GetMaxConcurrency(m_active));
        m_changed.notify_all();
        if (limit <= m_active + m_pending)
            return;
        size_t count = limit - m_active - m_pending;
        m_pending += count;
        size_t generation = m_generation;
        TaskPriority priority = m_priority;
        lock.unlock();
        for (size_t i = 0; i < count; ++i)
            m_platform->PostTaskOnWorkerThread(priority, std::make_unique<Worker>(weak_from_this(), generation));
    }

    void join()
    {
        run(true, 0);
    }

    void cancel(bool wait)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cancelled = true;
        m_changed.notify_all();
        if (wait)
            m_changed.wait(lock, [this] { return !m_active; });
    }

private:
    void run(bool joining, size_t generation)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (joining) {
            m_joining = true;
        } else {
            if (generation != m_generation)
                return;
            --m_pending;
        }
        bool first = true;
        while (!m_cancelled) {
            if (m_active >= m_task->GetMaxConcurrency(m_active)) {
                if (!joining)
                    return;
                if (m_active == 0) {
                    m_cancelled = true;
                    return;
                }
                m_changed.wait(lock);
                continue;
            }
            size_t index = std::find(m_slots.begin(), m_slots.end(), false) - m_slots.begin();
            if (index == m_slots.size()) {
                if (!joining)
                    return;
                m_changed.wait(lock);
                continue;
            }
            m_slots[index] = true;
            ++m_active;
            lock.unlock();
            if (joining && first)
                schedule(TaskPriority::kUserBlocking);
            first = false;
            Delegate delegate(*this, static_cast<uint8_t>(index), joining);
            m_task->Run(&delegate);
            lock.lock();
            m_slots[index] = false;
            --m_active;
            m_changed.notify_all();
        }
    }

    Platform* m_platform;
    TaskPriority m_priority;
    std::unique_ptr<JobTask> m_task;
    std::vector<bool> m_slots;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::atomic<bool> m_cancelled{ false };
    size_t m_active = 0;
    size_t m_pending = 0;
    size_t m_generation = 0;
    bool m_joining = false;
};

class DefaultJobHandle final : public JobHandle {
public:
    DefaultJobHandle(Platform* platform, TaskPriority priority, std::unique_ptr<JobTask> task, size_t workerCount)
        : m_job(std::make_shared<JobState>(platform, priority, std::move(task), workerCount))
    {
    }
    ~DefaultJobHandle() override { Cancel(); }
    void NotifyConcurrencyIncrease() override
    {
        if (auto job = std::atomic_load(&m_job))
            job->schedule();
    }
    void Join() override
    {
        if (auto job = std::atomic_load(&m_job)) {
            job->join();
            release();
        }
    }
    void Cancel() override
    {
        if (auto job = release())
            job->cancel(true);
    }
    void CancelAndDetach() override
    {
        if (auto job = release())
            job->cancel(false);
    }
    bool IsActive() override
    {
        auto job = std::atomic_load(&m_job);
        return job && job->active();
    }
    bool IsValid() override { return !!std::atomic_load(&m_job); }
    bool UpdatePriorityEnabled() const override { return true; }
    void UpdatePriority(TaskPriority priority) override
    {
        if (auto job = std::atomic_load(&m_job))
            job->schedule(priority);
    }

private:
    std::shared_ptr<JobState> release()
    {
        return std::atomic_exchange(&m_job, std::shared_ptr<JobState>());
    }
    std::shared_ptr<JobState> m_job;
};

class DefaultPlatform;
std::mutex g_platformsMutex;
std::unordered_map<Platform*, DefaultPlatform*> g_platforms;

class DefaultPlatform final : public Platform {
public:
    DefaultPlatform(int workerCount, bool idle,
                    std::unique_ptr<TracingController> tracingController)
        : m_workerCount(std::clamp(workerCount, 1, 8))
        , m_tracingController(std::move(tracingController))
        , m_idle(idle)
    {
        if (!m_tracingController) {
            m_tracingController.reset(new DefaultTracingController());
        }
        for (int i = 0; i < m_workerCount; ++i) {
            m_workers.emplace_back([this] {
                while (auto task = m_workerQueue.take(true))
                    task->Run();
            });
        }
        std::lock_guard<std::mutex> lock(g_platformsMutex);
        g_platforms[this] = this;
    }
    ~DefaultPlatform() override
    {
        {
            std::lock_guard<std::mutex> lock(g_platformsMutex);
            g_platforms.erase(this);
        }
        m_workerQueue.shutdown();
        for (auto& worker : m_workers)
            worker.join();
        for (auto& entry : m_runners)
            entry.second->shutdown();
    }
    PageAllocator* GetPageAllocator() override { return nullptr; }
    int NumberOfWorkerThreads() override { return m_workerCount; }
    std::shared_ptr<DefaultTaskRunner> runner(Isolate* isolate)
    {
        std::lock_guard<std::mutex> lock(m_runnersMutex);
        auto& result = m_runners[isolate];
        if (!result)
            result = std::make_shared<DefaultTaskRunner>(isolate->ownerThread(), m_idle);
        return result;
    }
    std::shared_ptr<TaskRunner> GetForegroundTaskRunner(Isolate* isolate, TaskPriority) override
    {
        return runner(isolate);
    }
    void shutdownIsolate(Isolate* isolate)
    {
        std::shared_ptr<DefaultTaskRunner> removed;
        {
            std::lock_guard<std::mutex> lock(m_runnersMutex);
            auto found = m_runners.find(isolate);
            if (found == m_runners.end())
                return;
            removed = std::move(found->second);
            m_runners.erase(found);
        }
        removed->shutdown();
    }
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    void CallOnWorkerThread(std::unique_ptr<Task> task) override { m_workerQueue.post(std::move(task), 0); }
    void CallDelayedOnWorkerThread(std::unique_ptr<Task> task, double delay) override { m_workerQueue.post(std::move(task), delay); }
#endif
    void PostTaskOnWorkerThreadImpl(TaskPriority priority, std::unique_ptr<Task> task, const SourceLocation&) override
    {
        m_workerQueue.post(std::move(task), 0, false, priority);
    }
    void PostDelayedTaskOnWorkerThreadImpl(TaskPriority priority, std::unique_ptr<Task> task, double delay, const SourceLocation&) override
    {
        m_workerQueue.post(std::move(task), delay, false, priority);
    }
    bool IdleTasksEnabled(Isolate*) override { return m_idle; }
    double MonotonicallyIncreasingTime() override
    {
        return std::chrono::duration<double>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    double CurrentClockTimeMillis() override
    {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }
    TracingController* GetTracingController() override
    {
        return m_tracingController.get();
    }

private:
    int m_workerCount;
    std::unique_ptr<TracingController> m_tracingController;
    bool m_idle;
    TaskQueue m_workerQueue;
    std::vector<std::thread> m_workers;
    std::mutex m_runnersMutex;
    std::unordered_map<Isolate*, std::shared_ptr<DefaultTaskRunner>> m_runners;
};

} // namespace

std::unique_ptr<Platform> NewDefaultPlatform(
    int threadPoolSize, IdleTaskSupport idleTaskSupport, InProcessStackDumping,
    std::unique_ptr<TracingController> tracingController)
{
    return std::unique_ptr<Platform>(
        new DefaultPlatform(threadPoolSize == 0 ? 1 : threadPoolSize,
                            idleTaskSupport == IdleTaskSupport::kEnabled,
                            std::move(tracingController)));
}

std::unique_ptr<JobHandle> NewDefaultJobHandle(
    Platform* platform, TaskPriority priority, std::unique_ptr<JobTask> task, size_t workerCount)
{
    auto job = std::make_unique<DefaultJobHandle>(platform, priority, std::move(task), workerCount);
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    // Cobalt's V8 8.8 PostJob delegates directly to this factory.
    job->NotifyConcurrencyIncrease();
#endif
    return job;
}

bool PumpMessageLoop(Platform* platform, Isolate* isolate, MessageLoopBehavior behavior)
{
    std::shared_ptr<DefaultTaskRunner> runner;
    {
        std::lock_guard<std::mutex> lock(g_platformsMutex);
        auto found = g_platforms.find(platform);
        if (found == g_platforms.end())
            return false;
        runner = found->second->runner(isolate);
    }
    return runner->pump(behavior == MessageLoopBehavior::kWaitForWork);
}

void RunIdleTasks(Platform* platform, Isolate* isolate, double seconds)
{
    std::shared_ptr<DefaultTaskRunner> runner;
    {
        std::lock_guard<std::mutex> lock(g_platformsMutex);
        auto found = g_platforms.find(platform);
        if (found == g_platforms.end())
            return;
        runner = found->second->runner(isolate);
    }
    runner->runIdle(seconds);
}

void NotifyIsolateShutdown(Platform* platform, Isolate* isolate)
{
    Optional<DefaultPlatform*> owner;
    {
        std::lock_guard<std::mutex> lock(g_platformsMutex);
        auto found = g_platforms.find(platform);
        if (found != g_platforms.end())
            owner = found->second;
    }
    if (owner.has_value())
        owner.value()->shutdownIsolate(isolate);
}

namespace tracing {
namespace {

void writeEscaped(std::ostream& stream, const std::string& value)
{
    for (unsigned char character : value) {
        switch (character) {
        case '"':
            stream << "\\\"";
            break;
        case '\\':
            stream << "\\\\";
            break;
        case '\n':
            stream << "\\n";
            break;
        case '\r':
            stream << "\\r";
            break;
        case '\t':
            stream << "\\t";
            break;
        default:
            stream << static_cast<char>(character);
            break;
        }
    }
}

class JSONTraceWriter final : public TraceWriter {
public:
    explicit JSONTraceWriter(std::ostream& stream)
        : m_stream(stream)
    {
    }
    void AppendTraceEvent(TraceObject* event) override
    {
        m_stream << "{\"name\":\"";
        writeEscaped(m_stream, event->name);
        m_stream << "\",\"cat\":\"";
        writeEscaped(m_stream, event->category);
        m_stream << "\",\"ph\":\"" << event->phase << "\",\"id\":"
                 << event->id << ",\"ts\":" << event->timestamp << '}';
    }
    void Flush() override { m_stream.flush(); }

private:
    std::ostream& m_stream;
};

} // namespace

TraceWriter* TraceWriter::CreateJSONTraceWriter(std::ostream& stream)
{
    return new JSONTraceWriter(stream);
}

TraceBuffer* TraceBuffer::CreateTraceBufferRingBuffer(size_t,
                                                      TraceWriter* writer)
{
    return new TraceBuffer(writer);
}

TraceBuffer::TraceBuffer(TraceWriter* writer)
    : m_writer(writer)
{
}

void TraceBuffer::Add(TraceObject* event)
{
    if (m_writer) {
        m_writer->AppendTraceEvent(event);
    }
}

void TraceBuffer::Flush()
{
    if (m_writer) {
        m_writer->Flush();
    }
}

TraceConfig* TraceConfig::CreateDefaultTraceConfig()
{
    return new TraceConfig();
}

void TraceConfig::AddIncludedCategory(const char* category)
{
    if (category != nullptr) {
        m_categories.emplace_back(category);
    }
}

void TracingController::Initialize(TraceBuffer* buffer)
{
    m_buffer.reset(buffer);
}

void TracingController::StartTracing(TraceConfig* config)
{
    m_config.reset(config);
    m_enabled = 1;
    for (TraceStateObserver* observer : m_observers) {
        observer->OnTraceEnabled();
    }
}

void TracingController::StopTracing()
{
    m_enabled = 0;
    if (m_buffer) {
        m_buffer->Flush();
    }
    for (TraceStateObserver* observer : m_observers) {
        observer->OnTraceDisabled();
    }
}

const uint8_t* TracingController::GetCategoryGroupEnabled(const char* name)
{
    if (!m_config || name == nullptr
        || (std::find(m_config->categories().begin(),
                      m_config->categories().end(), name)
            == m_config->categories().end())) {
        static const uint8_t disabled = 0;
        return &disabled;
    }
    return &m_enabled;
}

uint64_t TracingController::AddTraceEvent(
    char phase, const uint8_t* enabled, const char* name, const char* scope,
    uint64_t id, uint64_t bindId, int32_t numArgs, const char** argNames,
    const uint8_t* argTypes, const uint64_t* argValues,
    std::unique_ptr<ConvertableToTraceFormat>* argConvertables,
    unsigned int flags)
{
    int64_t timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    return AddTraceEventWithTimestamp(
        phase, enabled, name, scope, id, bindId, numArgs, argNames,
        argTypes, argValues, argConvertables, flags, timestamp);
}

uint64_t TracingController::AddTraceEventWithTimestamp(
    char phase, const uint8_t* enabled, const char* name, const char* scope,
    uint64_t id, uint64_t, int32_t, const char**, const uint8_t*,
    const uint64_t*, std::unique_ptr<ConvertableToTraceFormat>*,
    unsigned int, int64_t timestamp)
{
    if (enabled == nullptr || *enabled == 0 || !m_buffer) {
        return 0;
    }
    TraceObject event;
    event.phase = phase;
    event.name = name == nullptr ? "" : name;
    event.category = scope == nullptr ? "" : scope;
    event.id = id;
    event.timestamp = timestamp;
    m_buffer->Add(&event);
    return m_nextHandle++;
}

void TracingController::UpdateTraceEventDuration(const uint8_t*,
                                                 const char*, uint64_t)
{
}

void TracingController::AddTraceStateObserver(TraceStateObserver* observer)
{
    m_observers.push_back(observer);
}

void TracingController::RemoveTraceStateObserver(TraceStateObserver* observer)
{
    m_observers.erase(std::remove(m_observers.begin(), m_observers.end(), observer),
                      m_observers.end());
}

} // namespace tracing

} // namespace platform

std::unique_ptr<JobHandle> Platform::CreateJobImpl(TaskPriority priority, std::unique_ptr<JobTask> task, const SourceLocation&)
{
    return std::make_unique<platform::DefaultJobHandle>(this, priority, std::move(task), std::max(NumberOfWorkerThreads(), 0));
}

} // namespace v8
