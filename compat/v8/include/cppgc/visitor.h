/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_VISITOR_H
#define ESCARGOT_CPPGC_VISITOR_H

#include "garbage-collected.h"
#include "member.h"

namespace v8 {
class TracedGlobalBase;
}

namespace cppgc {
class Visitor {
public:
    template <class T>
    void Trace(const Member<T>& reference)
    {
        traceMember(reference);
    }

    template <class T>
    void Trace(const WeakMember<T>&)
    {
        // The collector already watches the member's disappearing link.
    }

    template <class T>
    void TraceStrongly(const WeakMember<T>& reference)
    {
        traceMember(reference);
    }

    template <class T>
    auto Trace(const T& object) -> decltype(object.Trace(this), void())
    {
        object.Trace(this);
    }

    template <class T>
    void TraceMultiple(const T* start, size_t length)
    {
        for (size_t i = 0; i < length; ++i)
            Trace(start[i]);
    }

    void Trace(const v8::TracedGlobalBase& reference)
    {
        visit(reference);
    }

protected:
    virtual ~Visitor() = default;
    virtual void visit(const void* object) = 0;
    virtual void visit(const v8::TracedGlobalBase& reference) = 0;

private:
    template <class T>
    void traceMember(const T& reference)
    {
        v8::internal::Optional<const void*> target(reference.Get());
        if (target.unwrap())
            visit(target.unwrap());
    }
};
} // namespace cppgc
#endif
