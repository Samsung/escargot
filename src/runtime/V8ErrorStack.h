/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_ERROR_STACK_H
#define ESCARGOT_V8_ERROR_STACK_H

namespace Escargot {

class V8ErrorStack {
public:
    static void install(ExecutionState& state, Object* target, Optional<FunctionObject*> skip = nullptr);
    static Value capture(ExecutionState&, Value, size_t, Value*, Optional<Object*>);
};

} // namespace Escargot
#endif
