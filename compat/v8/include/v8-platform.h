/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_PLATFORM_COMPAT_H
#define ESCARGOT_V8_PLATFORM_COMPAT_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace v8 {

class Isolate;

class Task {
public:
    virtual ~Task() = default;
    virtual void Run() = 0;
};

class IdleTask {
public:
    virtual ~IdleTask() = default;
    virtual void Run(double deadlineInSeconds) = 0;
};

class TaskRunner {
public:
    virtual ~TaskRunner() = default;
    virtual void PostTask(std::unique_ptr<Task> task) = 0;
    virtual void PostDelayedTask(std::unique_ptr<Task> task,
                                 double delayInSeconds)
        = 0;
    virtual void PostIdleTask(std::unique_ptr<IdleTask> task) = 0;
    virtual bool IdleTasksEnabled() = 0;
    virtual void PostNonNestableTask(std::unique_ptr<Task> task)
    {
        PostTask(std::move(task));
    }
    virtual void PostNonNestableDelayedTask(std::unique_ptr<Task> task,
                                            double delayInSeconds)
    {
        PostDelayedTask(std::move(task), delayInSeconds);
    }
    virtual bool NonNestableTasksEnabled() const { return true; }
    virtual bool NonNestableDelayedTasksEnabled() const { return true; }
};

class PageAllocator {
public:
    virtual ~PageAllocator() = default;
};

enum class TaskPriority { kBestEffort,
                          kUserVisible,
                          kUserBlocking };

class JobDelegate {
public:
    virtual ~JobDelegate() = default;
    virtual bool ShouldYield() = 0;
    virtual uint8_t GetTaskId() = 0;
};

class JobTask {
public:
    virtual ~JobTask() = default;
    virtual void Run(JobDelegate* delegate) = 0;
    virtual size_t GetMaxConcurrency(size_t workerCount) const = 0;
};

class JobHandle {
public:
    virtual ~JobHandle() = default;
    virtual void NotifyConcurrencyIncrease() = 0;
    virtual void Join() = 0;
    virtual void Cancel() = 0;
    virtual bool IsActive() = 0;
    virtual bool IsValid() = 0;
};

class ConvertableToTraceFormat {
public:
    virtual ~ConvertableToTraceFormat() = default;
    virtual void AppendAsTraceFormat(std::string* out) const = 0;
};

class TracingController {
public:
    class TraceStateObserver {
    public:
        virtual ~TraceStateObserver() = default;
        virtual void OnTraceEnabled() = 0;
        virtual void OnTraceDisabled() = 0;
    };
    virtual ~TracingController() = default;
    virtual const uint8_t* GetCategoryGroupEnabled(const char* name) = 0;
    virtual uint64_t AddTraceEvent(
        char phase, const uint8_t* categoryEnabledFlag, const char* name,
        const char* scope, uint64_t id, uint64_t bindId, int32_t numArgs,
        const char** argNames, const uint8_t* argTypes,
        const uint64_t* argValues,
        std::unique_ptr<ConvertableToTraceFormat>* argConvertables,
        unsigned int flags)
        = 0;
    virtual uint64_t AddTraceEventWithTimestamp(
        char phase, const uint8_t* categoryEnabledFlag, const char* name,
        const char* scope, uint64_t id, uint64_t bindId, int32_t numArgs,
        const char** argNames, const uint8_t* argTypes,
        const uint64_t* argValues,
        std::unique_ptr<ConvertableToTraceFormat>* argConvertables,
        unsigned int flags, int64_t timestamp)
        = 0;
    virtual void UpdateTraceEventDuration(const uint8_t* categoryEnabledFlag,
                                          const char* name, uint64_t handle)
        = 0;
    virtual void AddTraceStateObserver(TraceStateObserver* observer) = 0;
    virtual void RemoveTraceStateObserver(TraceStateObserver* observer) = 0;
};

class Platform {
public:
    virtual ~Platform() = default;
    virtual PageAllocator* GetPageAllocator() = 0;
    virtual void OnCriticalMemoryPressure() {}
    virtual bool OnCriticalMemoryPressure(size_t) { return false; }
    virtual int NumberOfWorkerThreads() = 0;
    virtual std::shared_ptr<TaskRunner> GetForegroundTaskRunner(Isolate* isolate) = 0;
    virtual std::unique_ptr<JobHandle> PostJob(TaskPriority priority,
                                               std::unique_ptr<JobTask> task)
        = 0;
    virtual void CallOnWorkerThread(std::unique_ptr<Task> task) = 0;
    virtual void CallDelayedOnWorkerThread(std::unique_ptr<Task> task,
                                           double delayInSeconds)
        = 0;
    virtual bool IdleTasksEnabled(Isolate* isolate) = 0;
    virtual double MonotonicallyIncreasingTime() = 0;
    virtual double CurrentClockTimeMillis() = 0;
    virtual TracingController* GetTracingController() = 0;
};

} // namespace v8

#endif // ESCARGOT_V8_PLATFORM_COMPAT_H
