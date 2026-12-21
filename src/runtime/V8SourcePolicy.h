/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_SOURCE_POLICY_H
#define ESCARGOT_V8_SOURCE_POLICY_H

namespace Escargot {

class V8SourcePolicy {
public:
    static void inheritImportOptions(ExecutionState& state, Script* script);
    static bool isCodeLike(const Value& value);
    static Value check(ExecutionState& state, const Value& input, bool function, bool codeLike = false);
};

} // namespace Escargot
#endif
