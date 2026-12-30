/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_PROFILER_STREAM_H
#define ESCARGOT_V8_PROFILER_STREAM_H

#include "v8-profiler.h"
#include <algorithm>
#include <rapidjson/writer.h>

namespace v8 {

namespace detail {
class ProfilerStream {
public:
    using Ch = char;
    explicit ProfilerStream(OutputStream* out)
        : m_output(out)
        , m_buffer(std::max(1, out->GetChunkSize()))
    {
    }
    void Put(char ch)
    {
        if (aborted)
            return;
        m_buffer[m_used++] = ch;
        if (m_used == m_buffer.size())
            Flush();
    }
    void Flush()
    {
        if (m_used && !aborted) {
            aborted = m_output->WriteAsciiChunk(m_buffer.data(), static_cast<int>(m_used)) == OutputStream::kAbort;
            m_used = 0;
        }
    }
    bool aborted = false;

private:
    OutputStream* m_output;
    std::vector<char> m_buffer;
    size_t m_used = 0;
};
using ProfileWriter = rapidjson::Writer<ProfilerStream, rapidjson::UTF8<>, rapidjson::ASCII<>>;
} // namespace detail

} // namespace v8

#endif
