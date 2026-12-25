/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef __EscargotJobQueueRef__
#define __EscargotJobQueueRef__

#include "../EscargotPublic.h"

namespace Escargot {

// The adapter selects the queue independently of the callback's creation
// context. Promise jobs continue to use their native context.
class ESCARGOT_EXPORT JobQueueRef {
public:
    static JobQueueRef* create();
    static JobQueueRef* defaultQueue(VMInstanceRef* vm);
    static void setContextQueue(ContextRef* context, OptionalRef<JobQueueRef> queue);
    void enqueue(ContextRef* context, VMInstanceRef::EvaluateJobCallback callback, void* data);
    bool hasNextJob();
    Evaluator::EvaluatorResult executeNext(VMInstanceRef* vm);
    void discardMicrotasks();
};

} // namespace Escargot

#endif
