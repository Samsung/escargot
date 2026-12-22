/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_CPPGC_H
#define ESCARGOT_V8_CPPGC_H

#include "cppgc/heap.h"
#include "v8.h"

namespace v8 {

struct CppHeapCreateParams {
    explicit CppHeapCreateParams(std::vector<std::unique_ptr<cppgc::CustomSpaceBase>> spaces)
        : custom_spaces(std::move(spaces))
    {
    }
    CppHeapCreateParams(const CppHeapCreateParams&) = delete;
    CppHeapCreateParams& operator=(const CppHeapCreateParams&) = delete;
    std::vector<std::unique_ptr<cppgc::CustomSpaceBase>> custom_spaces;
};

class CppHeap {
public:
    static std::unique_ptr<CppHeap> Create(Platform* platform, const CppHeapCreateParams& params);
    virtual ~CppHeap();
    cppgc::AllocationHandle& GetAllocationHandle() { return m_allocation; }
    cppgc::HeapHandle& GetHeapHandle() { return m_handle; }
    void Terminate();

private:
    friend class Isolate;
    friend class cppgc::AllocationHandle;
    CppHeap();
    bool canAttach() const;
    void markStart();
    void trace(Escargot::Memory::GCMarkingContext& context);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    cppgc::AllocationHandle m_allocation;
    cppgc::HeapHandle m_handle;
    bool contains(const void* address) const;
    void published(const void* address, size_t size, size_t registrations);
    size_t m_registrations = 0;
    Optional<Isolate*> m_isolate;
};
} // namespace v8
#endif
