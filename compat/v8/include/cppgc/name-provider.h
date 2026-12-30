/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_NAME_PROVIDER_H
#define ESCARGOT_CPPGC_NAME_PROVIDER_H

namespace cppgc {
class NameProvider {
public:
    static constexpr const char kHiddenName[] = "InternalNode";
    static constexpr const char kNoNameDeducible[] = "<No name>";
    static constexpr bool SupportsCppClassNamesAsObjectNames()
    {
#if defined(CPPGC_SUPPORTS_OBJECT_NAMES) && CPPGC_SUPPORTS_OBJECT_NAMES
        return true;
#else
        return false;
#endif
    }
    virtual ~NameProvider() = default;
    virtual const char* GetHumanReadableName() const = 0;
};
} // namespace cppgc

#endif
