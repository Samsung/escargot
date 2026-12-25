/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_SOURCE_LOCATION_H
#define ESCARGOT_V8_SOURCE_LOCATION_H

#include <cstddef>
#include <optional>
#include <string>

namespace v8 {

template <typename T>
using Optional = std::optional<T>;

namespace internal {
// Node-API passes Locals through a single pointer-sized slot and copies the
// slot as bytes. A separate engagement flag would change that representation.
template <typename T>
class Optional;

template <typename T>
class Optional<T*> {
public:
    constexpr Optional() = default;
    constexpr explicit Optional(T* ptr)
        : m_ptr(ptr)
    {
    }
    constexpr T* unwrap() const { return m_ptr; }
    T** receive() { return &m_ptr; }

private:
    T* m_ptr = nullptr;
};
} // namespace internal

class SourceLocation final {
public:
    constexpr SourceLocation() = default;
#if defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 7)
    static constexpr SourceLocation Current(const char* function = __builtin_FUNCTION(), const char* file = __builtin_FILE(), size_t line = __builtin_LINE())
    {
        return SourceLocation(function, file, line);
    }
#else
    static constexpr SourceLocation Current() { return {}; }
#endif
    constexpr const char* Function() const { return m_function.value_or(nullptr); }
    constexpr const char* FileName() const { return m_file.value_or(nullptr); }
    constexpr size_t Line() const { return m_line; }
    std::string ToString() const
    {
        if (!m_file)
            return {};
        return std::string(m_function.value_or("")) + "@" + m_file.value() + ":" + std::to_string(m_line);
    }

private:
    constexpr SourceLocation(const char* function, const char* file, size_t line)
        : m_function(function ? Optional<const char*>(function) : std::nullopt)
        , m_file(file ? Optional<const char*>(file) : std::nullopt)
        , m_line(line)
    {
    }
    Optional<const char*> m_function;
    Optional<const char*> m_file;
    size_t m_line = 0;
};

} // namespace v8

#endif // ESCARGOT_V8_SOURCE_LOCATION_H
