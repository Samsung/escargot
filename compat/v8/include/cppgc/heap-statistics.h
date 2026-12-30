/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_CPPGC_HEAP_STATISTICS_H
#define ESCARGOT_CPPGC_HEAP_STATISTICS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cppgc {
struct HeapStatistics final {
    enum DetailLevel : uint8_t { kBrief,
                                 kDetailed };
    struct ObjectStatsEntry {
        size_t allocated_bytes = 0;
        size_t object_count = 0;
    };
    struct PageStatistics {
        size_t committed_size_bytes = 0;
        size_t resident_size_bytes = 0;
        size_t used_size_bytes = 0;
        std::vector<ObjectStatsEntry> object_statistics;
    };
    struct FreeListStatistics {
        std::vector<size_t> bucket_size;
        std::vector<size_t> free_count;
        std::vector<size_t> free_size;
    };
    struct SpaceStatistics {
        std::string name;
        size_t committed_size_bytes = 0;
        size_t resident_size_bytes = 0;
        size_t used_size_bytes = 0;
        std::vector<PageStatistics> page_stats;
        FreeListStatistics free_list_stats;
    };
    size_t committed_size_bytes = 0;
    size_t resident_size_bytes = 0;
    size_t used_size_bytes = 0;
    size_t pooled_memory_size_bytes = 0;
    DetailLevel detail_level = kBrief;
    std::vector<SpaceStatistics> space_stats;
    std::vector<std::string> type_names;
};
} // namespace cppgc

#endif
