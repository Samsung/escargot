/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_LIBPLATFORM_COMPAT_H
#define ESCARGOT_V8_LIBPLATFORM_COMPAT_H

#include <v8-platform.h>

namespace v8 {
namespace platform {

namespace tracing {
class TracingController;
}

enum class IdleTaskSupport { kDisabled,
                             kEnabled };
enum class InProcessStackDumping { kDisabled,
                                   kEnabled };

enum class PriorityMode : bool { kDontApply,
                                 kApply };

enum class MessageLoopBehavior { kDoNotWait,
                                 kWaitForWork };
bool PumpMessageLoop(Platform* platform, Isolate* isolate,
                     MessageLoopBehavior behavior = MessageLoopBehavior::kDoNotWait);
void RunIdleTasks(Platform* platform, Isolate* isolate, double idleTimeInSeconds);
// The default platform assumes ownership of the controller.
void SetTracingController(Platform* platform, tracing::TracingController* controller);
void NotifyIsolateShutdown(Platform* platform, Isolate* isolate);

std::unique_ptr<Platform> NewDefaultPlatform(
    int threadPoolSize = 0,
    IdleTaskSupport idleTaskSupport = IdleTaskSupport::kDisabled,
    InProcessStackDumping stackDumping = InProcessStackDumping::kDisabled,
    std::unique_ptr<TracingController> tracingController = nullptr,
    PriorityMode priorityMode = PriorityMode::kDontApply);

std::unique_ptr<Platform> NewSingleThreadedDefaultPlatform(
    IdleTaskSupport idleTaskSupport = IdleTaskSupport::kDisabled,
    InProcessStackDumping stackDumping = InProcessStackDumping::kDisabled,
    std::unique_ptr<TracingController> tracingController = nullptr);

inline Platform* CreateDefaultPlatform(int threadPoolSize = 0)
{
    return NewDefaultPlatform(threadPoolSize).release();
}

std::unique_ptr<JobHandle> NewDefaultJobHandle(
    Platform* platform, TaskPriority priority,
    std::unique_ptr<JobTask> task, size_t workerCount);

} // namespace platform
} // namespace v8

#endif // ESCARGOT_V8_LIBPLATFORM_COMPAT_H
