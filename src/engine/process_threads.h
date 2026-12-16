// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/snapshot.h"
#include "platform/system_threads.h"

#include <win32ui/handle_owner.h>

#include <mutex>
#include <span>

namespace thread_sim::engine
{

// the query passed in must be the one that listed the threads, its system cycles are the cpu denominator
class ProcessThreadSampler
{
  public:
    platform::Result<std::vector<OtherThreadSnapshot>> Sample(std::span<const uint32_t> exclude);
    std::vector<OtherThreadSnapshot> SampleFromSystemThreads(std::span<const uint32_t> exclude, std::span<const platform::SystemThread> threads, int64_t sample_qpc, const platform::SystemThreadQuery& query, bool advance);
    void Reset();
#if defined(THREAD_SIM_DEV)
    size_t cached_handle_count() const;
    int64_t last_query_ticks() const;
#endif

  private:
    struct CachedThread
    {
        uint32_t thread_id = 0;
        int64_t create_time = 0;
        win32ui::UniqueHandle handle;
        std::wstring name;
        std::wstring start_name;
        bool has_description = false;
        bool queried_start = false;
        HRESULT description_hr = S_OK;
        std::optional<int64_t> description_qpc;
        std::optional<uint64_t> cycles;
        std::optional<uint64_t> system_cycles;
        std::optional<double> cpu_percent;
    };

    std::vector<OtherThreadSnapshot> SampleThreads(std::span<const uint32_t> exclude, std::span<const platform::SystemThread> threads, int64_t sample_qpc, const platform::SystemThreadQuery& query, bool advance);
    static void ReadName(CachedThread& cached, OtherThreadSnapshot& snapshot, int64_t now);
    void ReadThread(CachedThread& cached, OtherThreadSnapshot& snapshot, const platform::SystemThreadQuery& query, bool advance);

    mutable std::mutex mutex_;
    platform::SystemThreadQuery system_query_;
    std::vector<CachedThread> cache_;
};

}
