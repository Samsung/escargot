/*
 * Copyright (c) 2017-present Samsung Electronics Co., Ltd
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301
 *  USA
 */

#ifndef __EscargotJobQueue__
#define __EscargotJobQueue__

#include "Job.h"

namespace Escargot {

class ExecutionState;

class JobQueue : public gc {
public:
    JobQueue()
        : m_jobsFromFinalizers(nullptr)
    {
    }
    void enqueueJob(Job* job);
    // A GC finalizer can run at any allocation, including one that m_jobs makes
    // while it is being resized, so a job enqueued from a finalizer goes on a
    // list that is linked without allocating, and joins m_jobs later.
    void enqueueJobFromFinalizer(FinalizationRegistryCleanupJob* job)
    {
        job->m_nextJobFromFinalizer = m_jobsFromFinalizers;
        m_jobsFromFinalizers = job;
    }
#if defined(ESCARGOT_V8_COMPAT)
    void discardMicrotasks();
#endif
    void clearJobRelatedWithSpecificContext(Context* context);
    bool hasNextJob()
    {
        return !m_jobs.empty() || m_jobsFromFinalizers;
    }

    Job* nextJob()
    {
        moveJobsFromFinalizers();
        ASSERT(!m_jobs.empty());
        Job* job = *m_jobs.begin();
        m_jobs.erase(0);
        return job;
    }

private:
    void moveJobsFromFinalizers();

    Vector<Job*, gc_allocator<Job*>> m_jobs;
    // newest first
    FinalizationRegistryCleanupJob* m_jobsFromFinalizers;
};
} // namespace Escargot
#endif // __EscargotJobQueue__
