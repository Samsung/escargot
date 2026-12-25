/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_PERSISTENT_H
#define ESCARGOT_CPPGC_PERSISTENT_H

#include "member.h"

namespace cppgc {
template <typename T>
using Persistent = internal::BasicHandle<T, internal::HandleKind::Persistent>;
template <typename T>
using WeakPersistent = internal::BasicHandle<T, internal::HandleKind::WeakPersistent>;
} // namespace cppgc
#endif
