/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_USE_COUNTER_H
#define ESCARGOT_V8_USE_COUNTER_H

#if defined(ESCARGOT_V8_COMPAT)
namespace Escargot {

class Context;
class ExecutionState;
class InterpretedCodeBlock;

class V8UseCounter {
public:
    enum Feature {
#include "../../compat/v8/include/v8-use-counter.inc"
    };

    static void count(ExecutionState& state, Feature feature);
    static void countParse(Context* context, InterpretedCodeBlock* block);
};

} // namespace Escargot
#define ESCARGOT_COUNT_FEATURE(state, feature) V8UseCounter::count(state, V8UseCounter::feature)
#else
#define ESCARGOT_COUNT_FEATURE(state, feature) ((void)0)
#endif

#endif
