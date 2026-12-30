/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_PLATFORM_LIFECYCLE_H
#define ESCARGOT_PLATFORM_LIFECYCLE_H

#include "../EscargotPublic.h"

namespace Escargot {

// Bindings with a process-wide platform and independent VM threads serialize
// these calls. Only the binding that installed the platform may release it,
// after all its VM threads have called Globals::finalizeThread().
class ESCARGOT_EXPORT PlatformLifecycle {
public:
    static bool initializeIfNeeded(PlatformRef* (*createPlatform)());
    static void finalize();
};

} // namespace Escargot

#endif
