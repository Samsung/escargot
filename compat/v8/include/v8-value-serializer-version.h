/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_VALUE_SERIALIZER_VERSION_H
#define ESCARGOT_V8_VALUE_SERIALIZER_VERSION_H

#include <cstdint>

namespace v8 {
constexpr uint32_t CurrentValueSerializerFormatVersion()
{
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    return 13;
#else
    return 15;
#endif
}
} // namespace v8

#endif
