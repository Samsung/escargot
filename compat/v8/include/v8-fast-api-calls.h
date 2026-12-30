/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_FAST_API_CALLS_H
#define ESCARGOT_V8_FAST_API_CALLS_H

#include "v8.h"
#include <tuple>

namespace v8 {

// Hosts use these descriptors to register the same callback in optimized
// and interpreted builds. Escargot always invokes the FunctionCallback.
class CTypeInfo {
public:
    enum class Type : uint8_t { kVoid,
                                kBool,
                                kUint8,
                                kInt32,
                                kUint32,
                                kInt64,
                                kUint64,
                                kFloat32,
                                kFloat64,
                                kPointer,
                                kV8Value,
                                kSeqOneByteString,
                                kApiObject,
                                kAny };
    enum class SequenceType : uint8_t { kScalar,
                                        kIsSequence,
                                        kIsArrayBuffer };
    enum class ArgFlags : uint8_t { kNone = 0,
                                    kIsArrayBit = 1 };
    enum class Flags : uint8_t { kNone = 0,
                                 kAllowSharedBit = 1,
                                 kEnforceRangeBit = 2,
                                 kClampBit = 4,
                                 kIsRestrictedBit = 8 };
    using Identifier = uint32_t;
    static constexpr Type kCallbackOptionsType = static_cast<Type>(255);

    static constexpr CTypeInfo FromCType(Type type, ArgFlags flags = ArgFlags::kNone)
    {
        return CTypeInfo(type, flags == ArgFlags::kIsArrayBit ? SequenceType::kIsSequence : SequenceType::kScalar);
    }
    static constexpr CTypeInfo FromWrapperType(ArgFlags flags = ArgFlags::kNone)
    {
        return FromCType(Type::kV8Value, flags);
    }
    // V8 8.8's wrapper constructor carries an array flag but no embedder data.
    const void* GetWrapperInfo() const { return nullptr; }
    constexpr bool IsArray() const { return m_sequence == SequenceType::kIsSequence; }
    static const CTypeInfo& Invalid()
    {
        static const CTypeInfo invalid(Type::kVoid);
        return invalid;
    }

    explicit constexpr CTypeInfo(Type type, Flags flags = Flags::kNone)
        : CTypeInfo(type, SequenceType::kScalar, flags)
    {
    }
    constexpr CTypeInfo(Type type, SequenceType sequence, Flags flags = Flags::kNone)
        : m_type(type)
        , m_sequence(sequence)
        , m_flags(flags)
    {
    }
    explicit constexpr CTypeInfo(Identifier id)
        : CTypeInfo(static_cast<Type>(id >> 16), static_cast<SequenceType>(id >> 8), static_cast<Flags>(id))
    {
    }
    constexpr Identifier GetId() const
    {
        return (static_cast<Identifier>(m_type) << 16) | (static_cast<Identifier>(m_sequence) << 8) | static_cast<Identifier>(m_flags);
    }
    constexpr Type GetType() const { return m_type; }
    constexpr SequenceType GetSequenceType() const { return m_sequence; }
    constexpr Flags GetFlags() const { return m_flags; }
    static constexpr bool IsIntegralType(Type type) { return Type::kUint8 <= type && type <= Type::kUint64; }
    static constexpr bool IsFloatingPointType(Type type) { return type == Type::kFloat32 || type == Type::kFloat64; }
    static constexpr bool IsPrimitive(Type type) { return type == Type::kBool || IsIntegralType(type) || IsFloatingPointType(type); }

private:
    Type m_type;
    SequenceType m_sequence;
    Flags m_flags;
};

struct ApiObject {
    uintptr_t address;
};

struct FastOneByteString {
    const char* data;
    uint32_t length;
};

struct FastApiCallbackOptions {
    static FastApiCallbackOptions CreateForTesting(Isolate*) { return {}; }
    detail::PointerField<Isolate> isolate;
    Local<Value> data;
    bool fallback = false;
};

union AnyCType {
    bool bool_value;
    int32_t int32_value;
    uint32_t uint32_value;
    int64_t int64_value;
    uint64_t uint64_value;
    float float_value;
    double double_value;
    internal::Optional<void*> pointer_value;
    Local<Object> object_value;
    Local<Array> sequence_value;
    internal::Optional<const FastOneByteString*> string_value;
    internal::Optional<FastApiCallbackOptions*> options_value;
    AnyCType()
        : int64_value(0)
    {
    }
};

class CFunctionInfo {
public:
    enum class Int64Representation : uint8_t { kNumber,
                                               kBigInt };
    CFunctionInfo() = default;
    virtual ~CFunctionInfo() = default;
    CFunctionInfo(const CTypeInfo& result, unsigned count, const CTypeInfo* arguments, Int64Representation representation = Int64Representation::kNumber)
        : m_result(result)
        , m_arguments(arguments, count)
        , m_representation(representation)
    {
    }
    bool HasOptions() const { return !m_arguments.empty() && m_arguments[m_arguments.size() - 1].GetType() == CTypeInfo::kCallbackOptionsType; }
    virtual unsigned ArgumentCount() const { return static_cast<unsigned>(m_arguments.size()) - HasOptions(); }
    virtual const CTypeInfo& ArgumentInfo(unsigned index) const { return index < m_arguments.size() && index < ArgumentCount() ? m_arguments[index] : CTypeInfo::Invalid(); }
    virtual const CTypeInfo& ReturnInfo() const { return m_result; }
    Int64Representation GetInt64Representation() const { return m_representation; }

private:
    CTypeInfo m_result{ CTypeInfo::Type::kVoid };
    MemorySpan<const CTypeInfo> m_arguments;
    Int64Representation m_representation = Int64Representation::kNumber;
};
class CFunction {
public:
    using Int64Representation = CFunctionInfo::Int64Representation;
    enum class OverloadResolution { kImpossible,
                                    kAtRuntime,
                                    kAtCompileTime };
    constexpr CFunction() = default;
    CFunction(const void* address, const CFunctionInfo* info)
        : m_address(address)
        , m_info(info)
    {
    }
    const void* GetAddress() const { return m_address.unwrap(); }
    const CFunctionInfo* GetTypeInfo() const { return m_info.unwrap(); }
    unsigned ArgumentCount() const { return GetTypeInfo()->ArgumentCount(); }
    const CTypeInfo& ArgumentInfo(unsigned index) const { return GetTypeInfo()->ArgumentInfo(index); }
    const CTypeInfo& ReturnInfo() const { return GetTypeInfo()->ReturnInfo(); }
    Int64Representation GetInt64Representation() const { return GetTypeInfo()->GetInt64Representation(); }

    template <typename F>
    static CFunction Make(F* fn, Int64Representation representation = Int64Representation::kNumber);
    template <typename F>
    static CFunction Make(F* fn, const CFunctionInfo* info)
    {
        return CFunction(reinterpret_cast<const void*>(fn), info);
    }
    template <typename F>
    static CFunction MakeWithFallbackSupport(F* fn);
    template <typename R, typename... Args, typename S, typename... Other>
    static CFunction Make(R (*fn)(Args...), S (*patch)(Other...), Int64Representation representation = Int64Representation::kNumber)
    {
        static_assert(sizeof...(Args) == sizeof...(Other), "Patching must preserve the number of arguments");
        return CFunction(reinterpret_cast<const void*>(patch), Make(fn, representation).GetTypeInfo());
    }

private:
    internal::Optional<const void*> m_address;
    internal::Optional<const CFunctionInfo*> m_info;
};

template <typename T, CTypeInfo::Flags... Flags>
class CTypeInfoBuilder {
public:
    using BaseType = T;
    static constexpr CTypeInfo Build()
    {
        using Type = CTypeInfo::Type;
        constexpr auto flags = static_cast<CTypeInfo::Flags>((0 | ... | static_cast<unsigned>(Flags)));
        if constexpr (std::is_same_v<T, void>)
            return CTypeInfo(Type::kVoid, flags);
        else if constexpr (std::is_same_v<T, bool>)
            return CTypeInfo(Type::kBool, flags);
        else if constexpr (std::is_same_v<T, uint8_t>)
            return CTypeInfo(Type::kUint8, flags);
        else if constexpr (std::is_same_v<T, int32_t>)
            return CTypeInfo(Type::kInt32, flags);
        else if constexpr (std::is_same_v<T, uint32_t>)
            return CTypeInfo(Type::kUint32, flags);
        else if constexpr (std::is_same_v<T, int64_t>)
            return CTypeInfo(Type::kInt64, flags);
        else if constexpr (std::is_same_v<T, uint64_t>)
            return CTypeInfo(Type::kUint64, flags);
        else if constexpr (std::is_same_v<T, float>)
            return CTypeInfo(Type::kFloat32, flags);
        else if constexpr (std::is_same_v<T, double>)
            return CTypeInfo(Type::kFloat64, flags);
        else if constexpr (std::is_same_v<T, void*>)
            return CTypeInfo(Type::kPointer, flags);
        else if constexpr (std::is_same_v<T, Local<Value>>)
            return CTypeInfo(Type::kV8Value, flags);
        else if constexpr (std::is_same_v<T, Local<Object>>)
            return CTypeInfo(Type::kV8Value, flags);
        else if constexpr (std::is_same_v<T, Local<Array>>)
            return CTypeInfo(Type::kV8Value, flags);
        else if constexpr (std::is_same_v<T, AnyCType>)
            return CTypeInfo(Type::kAny, flags);
        else if constexpr (std::is_same_v<T, const FastOneByteString&>)
            return CTypeInfo(Type::kSeqOneByteString, flags);
        else if constexpr (std::is_same_v<T, FastApiCallbackOptions&> || std::is_same_v<T, FastApiCallbackOptions*>)
            return CTypeInfo(CTypeInfo::kCallbackOptionsType, flags);
        else if constexpr (std::is_same_v<T, ApiObject> || std::is_pointer_v<T>)
            return CTypeInfo::FromWrapperType(std::is_pointer_v<std::remove_pointer_t<T>> ? CTypeInfo::ArgFlags::kIsArrayBit : CTypeInfo::ArgFlags::kNone);
        else
            static_assert(!std::is_same_v<T, T>, "Unsupported C function type");
    }
};

namespace internal {
template <typename Result, typename... Params>
class FastSignature {
public:
    explicit constexpr FastSignature(const void* address)
        : m_address(address)
    {
    }
    template <CTypeInfo::Flags... Flags>
    constexpr auto Ret() const
    {
        return FastSignature<CTypeInfoBuilder<typename Result::BaseType, Flags...>, Params...>(m_address);
    }
    template <unsigned N, CTypeInfo::Flags... Flags>
    constexpr auto Arg() const
    {
        static_assert(N < sizeof...(Params), "Invalid C argument index");
        using Builder = std::tuple_element_t<N, std::tuple<Params...>>;
        using Replacement = CTypeInfoBuilder<typename Builder::BaseType, Builder::Build().GetFlags(), Flags...>;
        return replace<N, Replacement>(std::index_sequence_for<Params...>{});
    }
    auto WithFallback() const
    {
        static_assert(sizeof...(Params) >= 2, "The receiver or fallback argument is missing");
        return replace<sizeof...(Params) - 1, CTypeInfoBuilder<FastApiCallbackOptions&>>(std::index_sequence_for<Params...>{});
    }
    template <typename R, typename... Args>
    auto Patch(R (*fn)(Args...))
    {
        static_assert(sizeof...(Args) == sizeof...(Params), "Patching must preserve the number of arguments");
        m_address = reinterpret_cast<const void*>(fn);
        return *this;
    }
    template <CFunctionInfo::Int64Representation Mode = CFunctionInfo::Int64Representation::kNumber>
    CFunction Build() const
    {
        static constexpr std::array<CTypeInfo, sizeof...(Params)> args{ Params::Build()... };
        static const CFunctionInfo info(Result::Build(), sizeof...(Params), args.data(), Mode);
        return CFunction(m_address, &info);
    }

private:
    template <unsigned N, typename Replacement, size_t... Index>
    constexpr auto replace(std::index_sequence<Index...>) const
    {
        return FastSignature<Result, std::conditional_t<Index == N, Replacement, Params>...>(m_address);
    }
    const void* m_address;
};
} // namespace internal

class CFunctionBuilder {
public:
    template <typename R, typename... Args>
    auto Fn(R (*fn)(Args...)) const
    {
        return internal::FastSignature<CTypeInfoBuilder<R>, CTypeInfoBuilder<Args>...>(reinterpret_cast<const void*>(fn));
    }
};

template <typename F>
CFunction CFunction::Make(F* fn, Int64Representation representation)
{
    auto builder = CFunctionBuilder().Fn(fn);
    return representation == Int64Representation::kBigInt
        ? builder.template Build<Int64Representation::kBigInt>()
        : builder.Build();
}

template <typename F>
CFunction CFunction::MakeWithFallbackSupport(F* fn)
{
    return CFunctionBuilder().Fn(fn).WithFallback().Build();
}

constexpr CTypeInfo kTypeInfoInt32(CTypeInfo::Type::kInt32);
constexpr CTypeInfo kTypeInfoFloat64(CTypeInfo::Type::kFloat64);

namespace detail {
bool copyNumericArray(Local<Array> source, void* destination, uint32_t maxLength, CTypeInfo::Type type);
} // namespace detail

template <CTypeInfo::Identifier Id, typename T>
[[nodiscard]] bool TryToCopyAndConvertArrayToCppBuffer(Local<Array> source, T* destination, uint32_t maxLength)
{
    static_assert(std::is_same_v<T, int32_t> || std::is_same_v<T, uint32_t> || std::is_same_v<T, float> || std::is_same_v<T, double>, "Unsupported numeric buffer type");
    static_assert(Id == CTypeInfoBuilder<T>::Build().GetId(), "Invalid numeric buffer type");
    return detail::copyNumericArray(source, destination, maxLength, CTypeInfo(Id).GetType());
}

} // namespace v8
#endif
