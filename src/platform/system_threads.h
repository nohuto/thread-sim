// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/error.h"

#include <win32ui/handle_owner.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace thread_sim::platform
{

struct SystemThread
{
    uint32_t thread_id = 0;
    uint32_t state = 0;
    uint32_t wait_reason = 0;
    int32_t base_priority = 0;
    int32_t priority = 0;
    uint32_t context_switches = 0;
    int64_t create_time = 0;
};

struct SystemProcess
{
    uint32_t thread_count = 0;
    int32_t base_priority = 0;
    uint64_t cycle_time = 0;
};

struct ProcessCycles
{
    uint32_t process_id = 0;
    int64_t create_time = 0;
    uint64_t cycle_time = 0;
    uint32_t thread_count = 0;
    win32ui::UniqueHandle handle;
};

Result<std::vector<SystemThread>> ParseSystemThreads(std::span<const std::byte> buffer, uint32_t process_id, SystemProcess* summary = nullptr, std::vector<ProcessCycles>* cycles = nullptr);

#if defined(THREAD_SIM_DEV)
struct SystemThreadQueryOptions
{
    std::function<LONG(ULONG, PVOID, ULONG, PULONG)> query_system_information;
};
#endif

class SystemThreadQuery
{
  public:
    SystemThreadQuery() = default;
    Result<std::vector<SystemThread>> Query(uint32_t process_id);
    const std::optional<SystemProcess>& process() const noexcept
    {
        return process_;
    }
    // only differences between queries are cpu time, the first query counts the lifetime cycles of every process
    std::optional<uint64_t> system_cycles() const noexcept
    {
        return system_cycles_;
    }
    uint32_t processor_count() const noexcept
    {
        return processor_count_;
    }

  private:
    void AddSystemCycles();

    std::optional<SystemProcess> process_;
    std::vector<std::byte> buffer_;
    std::vector<ProcessCycles> cycles_;
    std::vector<ProcessCycles> previous_cycles_;
    std::vector<uint64_t> processor_cycles_;
    std::optional<uint64_t> interrupt_cycles_;
    std::optional<uint64_t> system_cycles_;
    uint32_t processor_count_ = 0;
#if defined(THREAD_SIM_DEV)
    SystemThreadQueryOptions options_;
    size_t returned_size_ = 0;
    int64_t last_call_ticks_ = 0;

  public:
    explicit SystemThreadQuery(SystemThreadQueryOptions options)
        : options_(std::move(options))
    {
    }
    size_t buffer_size() const noexcept
    {
        return buffer_.size();
    }
    size_t returned_size() const noexcept
    {
        return returned_size_;
    }
    int64_t last_call_ticks() const noexcept
    {
        return last_call_ticks_;
    }
#endif
};

Result<int32_t> QueryRunningThreadPriority();
Result<uintptr_t> QueryThreadStartAddress(HANDLE thread);

}
