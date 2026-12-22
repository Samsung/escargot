/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_MEMBER_H
#define ESCARGOT_CPPGC_MEMBER_H

#include "../v8-source-location.h"

namespace cppgc {
template <class T>
class Member {
public:
    Member() = default;
    Member(std::nullptr_t) {}
    Member(T* ptr)
        : m_pointer(ptr)
    {
    }

    Member(T& value)
        : Member(&value)
    {
    }

    T* Get() const { return m_pointer.unwrap(); }
    T* operator->() const { return Get(); }
    T& operator*() const { return *Get(); }
    operator T*() const { return Get(); }
    void Clear() { m_pointer = {}; }
    T* Release()
    {
        auto result = m_pointer;
        Clear();
        return result.unwrap();
    }

private:
    v8::internal::Optional<T*> m_pointer;
};
} // namespace cppgc
#endif
