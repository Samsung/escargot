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
#include <cstdlib>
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

using PlatformSharedMemoryHandle = intptr_t;
constexpr PlatformSharedMemoryHandle kInvalidSharedMemoryHandle = -1;

#if defined(_WIN32)
inline PlatformSharedMemoryHandle SharedMemoryHandleFromFileMapping(void* mapping) { return reinterpret_cast<intptr_t>(mapping); }
inline void* FileMappingFromSharedMemoryHandle(PlatformSharedMemoryHandle handle) { return reinterpret_cast<void*>(handle); }
#elif defined(__APPLE__)
inline PlatformSharedMemoryHandle SharedMemoryHandleFromMachMemoryEntry(unsigned int entry) { return static_cast<intptr_t>(entry); }
inline unsigned int MachMemoryEntryFromSharedMemoryHandle(PlatformSharedMemoryHandle handle) { return static_cast<unsigned int>(handle); }
#elif defined(__Fuchsia__)
inline PlatformSharedMemoryHandle SharedMemoryHandleFromVMO(uint32_t vmo) { return static_cast<intptr_t>(vmo); }
inline uint32_t VMOFromSharedMemoryHandle(PlatformSharedMemoryHandle handle) { return static_cast<uint32_t>(handle); }
#else
inline PlatformSharedMemoryHandle SharedMemoryHandleFromFileDescriptor(int fd) { return fd; }
inline int FileDescriptorFromSharedMemoryHandle(PlatformSharedMemoryHandle handle) { return static_cast<int>(handle); }
#endif

enum class PagePermissions {
    kNoAccess,
    kRead,
    kReadWrite,
    kReadWriteExecute,
    kReadExecute
};

// The embedder supplies the mapping operations and owns its address spaces.
class VirtualAddressSpace {
public:
    using Address = uintptr_t;
    static constexpr Address kNoHint = 0;

    VirtualAddressSpace(size_t pageSize, size_t granularity, Address base, size_t length, PagePermissions permissions)
        : m_pageSize(pageSize)
        , m_granularity(granularity)
        , m_base(base)
        , m_length(length)
        , m_permissions(permissions)
    {
    }
    virtual ~VirtualAddressSpace() = default;
    size_t page_size() const { return m_pageSize; }
    size_t allocation_granularity() const { return m_granularity; }
    Address base() const { return m_base; }
    size_t size() const { return m_length; }
    PagePermissions max_page_permissions() const { return m_permissions; }
    bool Contains(Address address) const { return address >= m_base && address - m_base < m_length; }

    virtual void SetRandomSeed(int64_t seed) = 0;
    virtual Address RandomPageAddress() = 0;
    virtual Address AllocatePages(Address hint, size_t size, size_t alignment, PagePermissions permissions) = 0;
    virtual void FreePages(Address address, size_t size) = 0;
    virtual bool SetPagePermissions(Address address, size_t size, PagePermissions permissions) = 0;
    virtual bool AllocateGuardRegion(Address address, size_t size) = 0;
    virtual void FreeGuardRegion(Address address, size_t size) = 0;
    virtual Address AllocateSharedPages(Address hint, size_t size, PagePermissions permissions,
                                        PlatformSharedMemoryHandle handle, uint64_t offset)
        = 0;
    virtual void FreeSharedPages(Address address, size_t size) = 0;
    virtual bool CanAllocateSubspaces() = 0;
    virtual std::unique_ptr<VirtualAddressSpace> AllocateSubspace(Address hint, size_t size, size_t alignment,
                                                                  PagePermissions permissions)
        = 0;
    virtual bool RecommitPages(Address address, size_t size, PagePermissions permissions) = 0;
    virtual bool DiscardSystemPages(Address, size_t) { return true; }
    virtual bool DecommitPages(Address address, size_t size) = 0;

private:
    const size_t m_pageSize;
    const size_t m_granularity;
    const Address m_base;
    const size_t m_length;
    const PagePermissions m_permissions;
};

class ZoneBackingAllocator {
public:
    using MallocFn = void* (*)(size_t);
    using FreeFn = void (*)(void*);
    virtual MallocFn GetMallocFn() const { return std::malloc; }
    virtual FreeFn GetFreeFn() const { return std::free; }
};

class ThreadIsolatedAllocator {
public:
    enum class Type { kPkey };
    virtual ~ThreadIsolatedAllocator() = default;
    virtual void* Allocate(size_t size) = 0;
    virtual void Free(void* object) = 0;
    virtual Type Type() const = 0;
    virtual int Pkey() const { return -1; }
};

enum class BlockingType { kMayBlock,
                          kWillBlock };

class ScopedBlockingCall {
public:
    virtual ~ScopedBlockingCall() = default;
};

class HighAllocationThroughputObserver {
public:
    virtual void EnterSection() {}
    virtual void LeaveSection() {}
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
    virtual size_t GetMaxConcurrency() const { return GetMaxConcurrency(0); }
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
    virtual ZoneBackingAllocator* GetZoneBackingAllocator()
    {
        static ZoneBackingAllocator allocator;
        return &allocator;
    }
    virtual ThreadIsolatedAllocator* GetThreadIsolatedAllocator() { return nullptr; }
    virtual std::unique_ptr<ScopedBlockingCall> CreateBlockingScope(BlockingType) { return {}; }
    virtual HighAllocationThroughputObserver* GetHighAllocationThroughputObserver()
    {
        static HighAllocationThroughputObserver observer;
        return &observer;
    }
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
    void CallOnWorkerThread(std::unique_ptr<Task> task, const SourceLocation& location)
    {
        PostTaskOnWorkerThreadImpl(TaskPriority::kUserVisible, std::move(task), location);
    }
    void CallBlockingTaskOnWorkerThread(std::unique_ptr<Task> task, const SourceLocation& location)
    {
        PostTaskOnWorkerThreadImpl(TaskPriority::kUserBlocking, std::move(task), location);
    }
    void CallLowPriorityTaskOnWorkerThread(std::unique_ptr<Task> task, const SourceLocation& location)
    {
        PostTaskOnWorkerThreadImpl(TaskPriority::kBestEffort, std::move(task), location);
    }
    void CallDelayedOnWorkerThread(std::unique_ptr<Task> task, double delay, const SourceLocation& location)
    {
        PostDelayedTaskOnWorkerThreadImpl(TaskPriority::kUserVisible, std::move(task), delay, location);
    }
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
