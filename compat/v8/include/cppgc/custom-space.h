/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_CUSTOM_SPACE_H
#define ESCARGOT_CPPGC_CUSTOM_SPACE_H

#include <cstddef>

namespace cppgc {
struct CustomSpaceIndex {
    constexpr CustomSpaceIndex(size_t index)
        : value(index)
    {
    }
    size_t value;
};

class CustomSpaceBase {
public:
    virtual ~CustomSpaceBase() = default;
    virtual CustomSpaceIndex GetCustomSpaceIndex() const = 0;
    virtual bool IsCompactable() const = 0;
};

template <typename T>
class CustomSpace : public CustomSpaceBase {
public:
    static constexpr bool kSupportsCompaction = false;

    CustomSpaceIndex GetCustomSpaceIndex() const final { return T::kSpaceIndex; }
    bool IsCompactable() const final { return T::kSupportsCompaction; }
};

template <typename T, typename = void>
struct SpaceTrait {
    using Space = void;
};
} // namespace cppgc
#endif
