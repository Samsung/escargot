/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_SANDBOX_H
#define ESCARGOT_V8_SANDBOX_H

#include <cstdint>

namespace v8 {

enum class CppHeapPointerTag : uint16_t {
    kFirstTag = 0,
    kNullTag = 0,
    kDefaultTag = 0x7000,
    kZappedEntryTag = 0x7ffd,
    kEvacuationEntryTag = 0x7ffe,
    kFreeEntryTag = 0x7fff,
    kLastTag = 0x7fff
};

struct CppHeapPointerTagRange {
    constexpr CppHeapPointerTagRange(CppHeapPointerTag lower, CppHeapPointerTag upper)
        : lower_bound(lower)
        , upper_bound(upper)
    {
    }
    constexpr bool CheckTagOf(uint64_t entry) const
    {
        // V8 encodes the tag above the mark bit in the low 16 bits.
        auto tag = static_cast<CppHeapPointerTag>(static_cast<uint16_t>(entry) >> 1);
        return lower_bound <= tag && tag <= upper_bound;
    }
    CppHeapPointerTag lower_bound;
    CppHeapPointerTag upper_bound;
};

constexpr CppHeapPointerTagRange kAnyCppHeapPointer(CppHeapPointerTag::kFirstTag, CppHeapPointerTag::kLastTag);

} // namespace v8

#endif
