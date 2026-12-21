/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_UNWINDER_H
#define ESCARGOT_V8_UNWINDER_H

#include <cstdint>

namespace v8 {

enum StateTag : uint16_t { JS,
                           GC,
                           PARSER,
                           BYTECODE_COMPILER,
                           COMPILER,
                           OTHER,
                           EXTERNAL,
                           ATOMICS_WAIT,
                           IDLE,
                           LOGGING };

} // namespace v8

#endif
