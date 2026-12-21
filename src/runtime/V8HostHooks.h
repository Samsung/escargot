/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_HOST_HOOKS_H
#define ESCARGOT_V8_HOST_HOOKS_H

namespace Escargot {

class V8HostHooks {
public:
    static Context* createShadowRealm(ExecutionState& state);
    static bool isWrapperError(ExecutionState& state, Object* object);
};

} // namespace Escargot
#endif
