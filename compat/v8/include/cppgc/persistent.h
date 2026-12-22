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
#include <memory>
#include <type_traits>

namespace cppgc {
namespace internal {
struct PersistentSlot;
class PersistentBase {
protected:
    PersistentBase();
    PersistentBase(PersistentBase&&) noexcept;
    PersistentBase& operator=(PersistentBase&&) noexcept;
    ~PersistentBase();
    void assign(v8::internal::Optional<const void*> value, bool weak);
    v8::internal::Optional<void*> get() const;

private:
    std::unique_ptr<PersistentSlot> m_slot;
};

template <typename T, bool Weak>
class BasicPersistent : private PersistentBase {
public:
    BasicPersistent() = default;
    BasicPersistent(std::nullptr_t) {}
    BasicPersistent(T* value) { *this = value; }
    BasicPersistent(T& value)
        : BasicPersistent(&value)
    {
    }
    BasicPersistent(const BasicPersistent& other)
        : BasicPersistent(other.Get())
    {
    }
    template <typename U, bool OtherWeak, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    BasicPersistent(const BasicPersistent<U, OtherWeak>& other)
        : BasicPersistent(other.Get())
    {
    }
    template <typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    BasicPersistent(const Member<U>& other)
        : BasicPersistent(other.Get())
    {
    }
    BasicPersistent(BasicPersistent&&) noexcept = default;
    BasicPersistent& operator=(BasicPersistent&&) noexcept = default;
    BasicPersistent& operator=(const BasicPersistent& other)
    {
        return *this = other.Get();
    }
    template <typename U, bool OtherWeak, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    BasicPersistent& operator=(const BasicPersistent<U, OtherWeak>& other)
    {
        return *this = other.Get();
    }
    template <typename U, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    BasicPersistent& operator=(const Member<U>& other)
    {
        return *this = other.Get();
    }
    BasicPersistent& operator=(T* value)
    {
        assign(v8::internal::Optional<const void*>(value), Weak);
        return *this;
    }
    BasicPersistent& operator=(std::nullptr_t)
    {
        Clear();
        return *this;
    }

    explicit operator bool() const { return Get() != nullptr; }
    operator T*() const { return Get(); }
    T* Get() const { return static_cast<T*>(get().unwrap()); }
    T* operator->() const { return Get(); }
    T& operator*() const { return *Get(); }
    void Clear() { assign({}, Weak); }
    T* Release()
    {
        v8::internal::Optional<T*> result(Get());
        Clear();
        return result.unwrap();
    }
    template <typename U>
    BasicPersistent<U, Weak> To() const
    {
        return static_cast<U*>(Get());
    }
};
} // namespace internal

template <typename T>
using Persistent = internal::BasicPersistent<T, false>;
template <typename T>
using WeakPersistent = internal::BasicPersistent<T, true>;
} // namespace cppgc
#endif
