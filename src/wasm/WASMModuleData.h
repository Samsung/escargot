/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_WASM_MODULE_DATA_H
#define ESCARGOT_WASM_MODULE_DATA_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Escargot {

// The C API gives us compiled modules, but cannot enumerate custom sections.
// Read the validated wire bytes without interpreting or copying code sections.
struct WASMModuleData {
    struct Span {
        const uint8_t* bytes;
        size_t size;

        bool readByte(uint8_t& result)
        {
            if (!size)
                return false;
            result = *bytes++;
            --size;
            return true;
        }

        bool readUint32(uint32_t& result)
        {
            result = 0;
            for (unsigned shift = 0; shift < 32; shift += 7) {
                uint8_t byte;
                if (!readByte(byte) || (shift == 28 && byte > 15))
                    return false;
                result |= static_cast<uint32_t>(byte & 127) << shift;
                if (!(byte & 128))
                    return true;
            }
            return false;
        }

        // Section payloads and UTF-8 names both start with a u32 LEB128 size.
        bool readPayload(Span& result)
        {
            uint32_t length;
            if (!readUint32(length) || length > size)
                return false;
            result = { bytes, length };
            bytes += length;
            size -= length;
            return true;
        }
    };

    // Count defined functions in the validated function section. Imported
    // functions are reported separately when an instance is created.
    static size_t definedFunctionCount(Span module)
    {
        if (module.size <= headerSize)
            return 0;
        Span input{ module.bytes + headerSize, module.size - headerSize };
        uint8_t kind;
        Span section = input;
        while (input.readByte(kind) && input.readPayload(section)) {
            if (kind == 3) {
                uint32_t count;
                return section.readUint32(count) ? count : 0;
            }
        }
        return 0;
    }

    template <typename Visitor>
    static void visitCustomSections(Span input, Visitor visit)
    {
        uint8_t kind;
        while (input.size) {
            const uint8_t* start = input.bytes;
            Span section = input;
            if (!input.readByte(kind) || !input.readPayload(section))
                return;
            if (kind != 0)
                continue;
            Span name = section;
            if (!section.readPayload(name) || !visit(name, section, Span{ start, static_cast<size_t>(input.bytes - start) }))
                return;
        }
    }

    template <typename Visitor>
    void visitCustomSections(Visitor visit) const
    {
        const size_t skip = customSectionsOnly ? 0 : headerSize;
        if (bytes.size() > skip)
            visitCustomSections(Span{ bytes.data() + skip, bytes.size() - skip }, visit);
    }

    static constexpr size_t headerSize = 8;
    std::vector<uint8_t> bytes;
    std::string url;
    bool customSectionsOnly = false;
};
} // namespace Escargot

#endif
