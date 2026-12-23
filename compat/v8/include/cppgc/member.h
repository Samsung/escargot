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

#include <memory>
#include <type_traits>
#include <utility>

namespace cppgc {
namespace internal {
enum class HandleKind { Member,
                        WeakMember,
                        Persistent,
                        WeakPersistent };

struct PersistentSlot;
class PersistentBase {
    template <typename, HandleKind>
    friend class BasicHandle;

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

// Only a strong member may hold a direct pointer in a conservatively
// scanned object. Weak members and persistent handles keep the target in
// a separate slot so the collector can clear it or treat it as a root.
template <typename T, HandleKind Kind>
class BasicHandle {
    static constexpr bool isDirect = Kind == HandleKind::Member;
    static constexpr bool isMember = isDirect || Kind == HandleKind::WeakMember;
    static constexpr bool isWeak = Kind == HandleKind::WeakMember || Kind == HandleKind::WeakPersistent;

    // Converting moves between members clear the source. Converting a
    // persistent handle to a member (or vice versa) leaves it intact.
    template <typename U, HandleKind Other>
    using EnableMemberMove = std::enable_if_t<isMember && BasicHandle<U, Other>::isMember && std::is_convertible_v<U*, T*>>;

public:
    BasicHandle() = default;
    BasicHandle(std::nullptr_t) {}
    BasicHandle(T* value) { *this = value; }
    BasicHandle(T& value)
        : BasicHandle(&value)
    {
    }
    BasicHandle(const BasicHandle& other)
        : BasicHandle(other.Get())
    {
    }
    BasicHandle(BasicHandle&& other) noexcept
        : m_pointer(std::move(other.m_pointer))
    {
        if constexpr (isDirect)
            other.Clear();
    }
    template <typename U, HandleKind Other, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    BasicHandle(const BasicHandle<U, Other>& other)
        : BasicHandle(other.Get())
    {
    }
    template <typename U, HandleKind Other, typename = EnableMemberMove<U, Other>>
    BasicHandle(BasicHandle<U, Other>&& other)
        : BasicHandle(other.Release())
    {
    }

    BasicHandle& operator=(const BasicHandle& other)
    {
        return *this = other.Get();
    }
    BasicHandle& operator=(BasicHandle&& other) noexcept
    {
        m_pointer = std::move(other.m_pointer);
        if constexpr (isDirect)
            other.Clear();
        return *this;
    }
    template <typename U, HandleKind Other, typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    BasicHandle& operator=(const BasicHandle<U, Other>& other)
    {
        return *this = other.Get();
    }
    template <typename U, HandleKind Other, typename = EnableMemberMove<U, Other>>
    BasicHandle& operator=(BasicHandle<U, Other>&& other)
    {
        return *this = other.Release();
    }
    BasicHandle& operator=(T* value)
    {
        if constexpr (isDirect)
            m_pointer = v8::internal::Optional<T*>(value);
        else
            m_pointer.assign(v8::internal::Optional<const void*>(value), isWeak);
        return *this;
    }
    BasicHandle& operator=(std::nullptr_t)
    {
        Clear();
        return *this;
    }

    explicit operator bool() const { return Get() != nullptr; }
    operator T*() const { return Get(); }
    T* Get() const
    {
        if constexpr (isDirect)
            return m_pointer.unwrap();
        else
            return static_cast<T*>(m_pointer.get().unwrap());
    }
    T* operator->() const { return Get(); }
    T& operator*() const { return *Get(); }
    void Clear() { *this = static_cast<T*>(nullptr); }
    T* Release()
    {
        v8::internal::Optional<T*> result(Get());
        Clear();
        return result.unwrap();
    }
    template <HandleKind Other, typename = std::enable_if_t<isMember && BasicHandle<T, Other>::isMember>>
    void Swap(BasicHandle<T, Other>& other)
    {
        v8::internal::Optional<T*> saved(Get());
        *this = other.Get();
        other = saved.unwrap();
    }
    template <typename U, typename = std::enable_if_t<!BasicHandle<U, Kind>::isMember>>
    BasicHandle<U, Kind> To() const
    {
        return static_cast<U*>(Get());
    }

private:
    template <typename, HandleKind>
    friend class BasicHandle;
    std::conditional_t<isDirect, v8::internal::Optional<T*>, PersistentBase> m_pointer;
};
} // namespace internal

template <typename T>
using Member = internal::BasicHandle<T, internal::HandleKind::Member>;
template <typename T>
using WeakMember = internal::BasicHandle<T, internal::HandleKind::WeakMember>;
} // namespace cppgc
#endif
