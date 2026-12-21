/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_PLATFORM_COMPAT_H
#define ESCARGOT_V8_PLATFORM_COMPAT_H

#include "v8-source-location.h"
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
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    virtual void PostTask(std::unique_ptr<Task> task) = 0;
    virtual void PostDelayedTask(std::unique_ptr<Task> task, double delay) = 0;
    virtual void PostIdleTask(std::unique_ptr<IdleTask> task) = 0;
#else
    virtual void PostTask(std::unique_ptr<Task> task) { PostTaskImpl(std::move(task), SourceLocation::Current()); }
    virtual void PostDelayedTask(std::unique_ptr<Task> task, double delay)
    {
        PostDelayedTaskImpl(std::move(task), delay, SourceLocation::Current());
    }
    virtual void PostIdleTask(std::unique_ptr<IdleTask> task)
    {
        PostIdleTaskImpl(std::move(task), SourceLocation::Current());
    }
#endif
    virtual void PostNonNestableTask(std::unique_ptr<Task> task)
    {
        PostNonNestableTaskImpl(std::move(task), SourceLocation::Current());
    }
    virtual void PostNonNestableDelayedTask(std::unique_ptr<Task> task, double delay)
    {
        PostNonNestableDelayedTaskImpl(std::move(task), delay, SourceLocation::Current());
    }
    virtual bool IdleTasksEnabled() = 0;
    virtual bool NonNestableTasksEnabled() const { return true; }
    virtual bool NonNestableDelayedTasksEnabled() const { return true; }

    void PostTask(std::unique_ptr<Task> task, const SourceLocation& location)
    {
        PostTaskImpl(std::move(task), location);
    }
    void PostDelayedTask(std::unique_ptr<Task> task, double delay, const SourceLocation& location)
    {
        PostDelayedTaskImpl(std::move(task), delay, location);
    }
    void PostIdleTask(std::unique_ptr<IdleTask> task, const SourceLocation& location)
    {
        PostIdleTaskImpl(std::move(task), location);
    }
    void PostNonNestableTask(std::unique_ptr<Task> task, const SourceLocation& location)
    {
        PostNonNestableTaskImpl(std::move(task), location);
    }
    void PostNonNestableDelayedTask(std::unique_ptr<Task> task, double delay, const SourceLocation& location)
    {
        PostNonNestableDelayedTaskImpl(std::move(task), delay, location);
    }

protected:
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    virtual void PostTaskImpl(std::unique_ptr<Task> task, const SourceLocation&) { PostTask(std::move(task)); }
    virtual void PostDelayedTaskImpl(std::unique_ptr<Task> task, double delay, const SourceLocation&) { PostDelayedTask(std::move(task), delay); }
    virtual void PostIdleTaskImpl(std::unique_ptr<IdleTask> task, const SourceLocation&) { PostIdleTask(std::move(task)); }
#else
    virtual void PostTaskImpl(std::unique_ptr<Task>, const SourceLocation&) = 0;
    virtual void PostDelayedTaskImpl(std::unique_ptr<Task>, double, const SourceLocation&) = 0;
    virtual void PostIdleTaskImpl(std::unique_ptr<IdleTask>, const SourceLocation&) = 0;
#endif
    virtual void PostNonNestableTaskImpl(std::unique_ptr<Task> task, const SourceLocation&)
    {
        PostTask(std::move(task));
    }
    virtual void PostNonNestableDelayedTaskImpl(std::unique_ptr<Task> task, double delay, const SourceLocation&)
    {
        PostDelayedTask(std::move(task), delay);
    }
};

class PageAllocator {
public:
    enum Permission { kNoAccess,
                      kRead,
                      kReadWrite,
                      kReadWriteExecute,
                      kReadExecute,
                      kNoAccessWillJitLater };

    virtual ~PageAllocator() = default;
    virtual size_t AllocatePageSize() = 0;
    virtual size_t CommitPageSize() = 0;
    virtual void SetRandomMmapSeed(int64_t seed) = 0;
    virtual void* GetRandomMmapAddr() = 0;
    virtual void* AllocatePages(void* address, size_t length, size_t alignment, Permission permissions) = 0;
    virtual bool FreePages(void* address, size_t length) = 0;
    virtual bool ReleasePages(void* address, size_t length, size_t newLength) = 0;
    virtual bool SetPermissions(void* address, size_t length, Permission permissions) = 0;
    virtual bool RecommitPages(void* address, size_t length, Permission permissions)
    {
        return SetPermissions(address, length, permissions);
    }
    virtual bool DiscardSystemPages(void*, size_t) { return false; }
    virtual bool DecommitPages(void* address, size_t length)
    {
        return SetPermissions(address, length, kNoAccess) && DiscardSystemPages(address, length);
    }
    virtual bool SealPages(void*, size_t) { return false; }

    class SharedMemoryMapping {
    public:
        virtual ~SharedMemoryMapping() = default;
        virtual void* GetMemory() const = 0;
    };
    class SharedMemory {
    public:
        virtual ~SharedMemory() = default;
        virtual std::unique_ptr<SharedMemoryMapping> RemapTo(void* address) const = 0;
        virtual void* GetMemory() const = 0;
        virtual size_t GetSize() const = 0;
    };
    virtual bool ReserveForSharedMemoryMapping(void*, size_t) { return false; }
    virtual std::unique_ptr<SharedMemory> AllocateSharedPages(size_t, const void*) { return {}; }
    virtual bool CanAllocateSharedPages() { return false; }
};

enum class TaskPriority { kBestEffort,
                          kUserVisible,
                          kUserBlocking };

class JobDelegate {
public:
    virtual ~JobDelegate() = default;
    virtual bool ShouldYield() = 0;
    virtual bool IsJoiningThread() const { return false; }
    virtual void NotifyConcurrencyIncrease() {}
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
    virtual void CancelAndDetach() { Cancel(); }
    virtual bool IsCompleted() { return !IsActive(); }
    virtual bool IsRunning() { return IsValid(); }
    virtual bool UpdatePriorityEnabled() const { return false; }
    virtual void UpdatePriority(TaskPriority) {}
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
    virtual PageAllocator* GetPageAllocator() { return nullptr; }
    virtual void OnCriticalMemoryPressure() {}
    virtual bool OnCriticalMemoryPressure(size_t) { return false; }
    virtual int NumberOfWorkerThreads() = 0;
    virtual std::shared_ptr<TaskRunner> GetForegroundTaskRunner(Isolate* isolate)
    {
        return GetForegroundTaskRunner(isolate, TaskPriority::kUserBlocking);
    }
    virtual std::shared_ptr<TaskRunner> GetForegroundTaskRunner(Isolate*, TaskPriority) { return {}; }

    virtual std::unique_ptr<JobHandle> PostJob(TaskPriority priority, std::unique_ptr<JobTask> task)
    {
        return PostJob(priority, std::move(task), SourceLocation::Current());
    }
    std::unique_ptr<JobHandle> PostJob(TaskPriority priority, std::unique_ptr<JobTask> task, const SourceLocation& location)
    {
        auto job = CreateJob(priority, std::move(task), location);
        job->NotifyConcurrencyIncrease();
        return job;
    }
    std::unique_ptr<JobHandle> CreateJob(TaskPriority priority, std::unique_ptr<JobTask> task,
                                         const SourceLocation& location = SourceLocation::Current())
    {
        return CreateJobImpl(priority, std::move(task), location);
    }
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    virtual void CallOnWorkerThread(std::unique_ptr<Task> task) = 0;
#else
    virtual void CallOnWorkerThread(std::unique_ptr<Task> task)
    {
        PostTaskOnWorkerThreadImpl(TaskPriority::kUserVisible, std::move(task), SourceLocation::Current());
    }
#endif
    virtual void CallBlockingTaskOnWorkerThread(std::unique_ptr<Task> task)
    {
        PostTaskOnWorkerThreadImpl(TaskPriority::kUserBlocking, std::move(task), SourceLocation::Current());
    }
    virtual void CallLowPriorityTaskOnWorkerThread(std::unique_ptr<Task> task)
    {
        PostTaskOnWorkerThreadImpl(TaskPriority::kBestEffort, std::move(task), SourceLocation::Current());
    }
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    virtual void CallDelayedOnWorkerThread(std::unique_ptr<Task> task, double delay) = 0;
#else
    virtual void CallDelayedOnWorkerThread(std::unique_ptr<Task> task, double delay)
    {
        PostDelayedTaskOnWorkerThreadImpl(TaskPriority::kUserVisible, std::move(task), delay, SourceLocation::Current());
    }
#endif
    void PostTaskOnWorkerThread(TaskPriority priority, std::unique_ptr<Task> task,
                                const SourceLocation& location = SourceLocation::Current())
    {
        PostTaskOnWorkerThreadImpl(priority, std::move(task), location);
    }
    void PostDelayedTaskOnWorkerThread(TaskPriority priority, std::unique_ptr<Task> task, double delay,
                                       const SourceLocation& location = SourceLocation::Current())
    {
        PostDelayedTaskOnWorkerThreadImpl(priority, std::move(task), delay, location);
    }

    virtual bool IdleTasksEnabled(Isolate* isolate) = 0;
    virtual double MonotonicallyIncreasingTime() = 0;
    virtual double CurrentClockTimeMillis() = 0;
    virtual int64_t CurrentClockTimeMilliseconds() { return static_cast<int64_t>(CurrentClockTimeMillis()); }
    virtual double CurrentClockTimeMillisecondsHighResolution() { return CurrentClockTimeMillis(); }
    virtual TracingController* GetTracingController() = 0;
    using StackTracePrinter = void (*)();
    virtual StackTracePrinter GetStackTracePrinter() { return nullptr; }
    virtual void DumpWithoutCrashing() {}

protected:
    virtual std::unique_ptr<JobHandle> CreateJobImpl(TaskPriority priority, std::unique_ptr<JobTask> task, const SourceLocation& location);
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    virtual void PostTaskOnWorkerThreadImpl(TaskPriority, std::unique_ptr<Task> task, const SourceLocation&)
    {
        CallOnWorkerThread(std::move(task));
    }
    virtual void PostDelayedTaskOnWorkerThreadImpl(TaskPriority, std::unique_ptr<Task> task, double delay, const SourceLocation&)
    {
        CallDelayedOnWorkerThread(std::move(task), delay);
    }
#else
    virtual void PostTaskOnWorkerThreadImpl(TaskPriority, std::unique_ptr<Task>, const SourceLocation&) = 0;
    virtual void PostDelayedTaskOnWorkerThreadImpl(TaskPriority, std::unique_ptr<Task>, double, const SourceLocation&) = 0;
#endif
};

} // namespace v8

#endif // ESCARGOT_V8_PLATFORM_COMPAT_H
