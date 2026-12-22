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
        if (reference.Get()) {
            visit(reference.Get());
        }
    }

    void Trace(const v8::TracedGlobalBase& reference)
    {
        visit(reference);
    }

protected:
    virtual ~Visitor() = default;
    virtual void visit(const void* object) = 0;
    virtual void visit(const v8::TracedGlobalBase& reference) = 0;
};
} // namespace cppgc
#endif
