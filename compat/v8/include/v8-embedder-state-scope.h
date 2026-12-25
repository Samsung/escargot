/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_EMBEDDER_STATE_SCOPE_H
#define ESCARGOT_V8_EMBEDDER_STATE_SCOPE_H

#include "v8.h"

namespace v8 {

enum class EmbedderStateTag : uint8_t { EMPTY = 0,
                                        OTHER = 1 };

class EmbedderStateScope {
public:
    EmbedderStateScope(Isolate* isolate, Local<Context> context, EmbedderStateTag tag);
    ~EmbedderStateScope();
    EmbedderStateScope(const EmbedderStateScope&) = delete;
    EmbedderStateScope& operator=(const EmbedderStateScope&) = delete;

private:
    friend struct detail::CpuProfiles;
    detail::CpuProfiles& m_profiles;
    Local<Context> m_context;
    EmbedderStateTag m_tag;
    Optional<EmbedderStateScope*> m_previous;
};

} // namespace v8

#endif
