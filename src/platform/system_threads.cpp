// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "platform/system_threads.h"

#include <win32ui/system/clock.h>
#include <win32ui/system/date_time.h>
#include <win32ui/system_api.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>

namespace thread_sim::platform
{

namespace
{

struct ClientId
{
    HANDLE process;
    HANDLE thread;
};

struct SystemThreadInformation
{
    LARGE_INTEGER kernel_time;
    LARGE_INTEGER user_time;
    LARGE_INTEGER create_time;
    ULONG wait_time;
    void* start_address;
    ClientId client_id;
    LONG priority;
    LONG base_priority;
    ULONG context_switches;
    ULONG thread_state;
    ULONG wait_reason;
};

struct SystemProcessInformation
{
    ULONG next_entry_offset;
    ULONG number_of_threads;
    std::byte reserved1[16];
    ULONGLONG cycle_time;
    LARGE_INTEGER create_time;
    std::byte reserved2[32];
    LONG base_priority;
    ULONG padding;
    HANDLE process_id;
    std::byte reserved3[168];
};

struct ThreadBasicInformation
{
    LONG exit_status;
    void* teb;
    ClientId client_id;
    ULONG_PTR affinity;
    LONG priority;
    LONG base_priority;
};

static_assert(sizeof(SystemProcessInformation) == 256);
static_assert(offsetof(SystemProcessInformation, next_entry_offset) == 0);
static_assert(offsetof(SystemProcessInformation, number_of_threads) == 4);
static_assert(offsetof(SystemProcessInformation, cycle_time) == 24);
static_assert(offsetof(SystemProcessInformation, create_time) == 32);
static_assert(offsetof(SystemProcessInformation, process_id) == 80);
static_assert(offsetof(SystemProcessInformation, base_priority) == 72);
static_assert(sizeof(SystemThreadInformation) == 80);
static_assert(offsetof(ClientId, thread) == 8);
static_assert(offsetof(SystemThreadInformation, client_id) == 40);
static_assert(offsetof(SystemThreadInformation, priority) == 56);
static_assert(offsetof(SystemThreadInformation, base_priority) == 60);
static_assert(offsetof(SystemThreadInformation, context_switches) == 64);
static_assert(offsetof(SystemThreadInformation, thread_state) == 68);
static_assert(offsetof(SystemThreadInformation, wait_reason) == 72);
static_assert(sizeof(ThreadBasicInformation) == 48);
static_assert(offsetof(ThreadBasicInformation, priority) == 40);

constexpr ULONG kSystemProcessInformation = 5;
constexpr ULONG kSystemProcessorCycleTimeInformation = 108;
constexpr ULONG kThreadBasicInformation = 0;
constexpr ULONG kThreadQuerySetWin32StartAddress = 9;
constexpr LONG kStatusInfoLengthMismatch = static_cast<LONG>(0xC0000004u);

Status QueryThreadInformation(HANDLE thread, ULONG information_class, void* buffer, ULONG size, std::wstring_view operation)
{
    using QueryFunction = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static const auto query = win32ui::ImportProc<QueryFunction>(L"ntdll.dll", "NtQueryInformationThread");
    if (!query)
    {
        return UnsupportedError(L"NtQueryInformationThread", L"The thread query is unavailable.");
    }
    const LONG status = query(thread, information_class, buffer, size, nullptr);
    if (status < 0)
    {
        return NtStatusError(status, operation);
    }
    return Status::Ok();
}

uint64_t FinalCycles(const ProcessCycles& process)
{
    ULONG64 cycles = 0;
    if (!process.handle || !QueryProcessCycleTime(process.handle.get(), &cycles) || cycles < process.cycle_time)
    {
        return 0;
    }
    return cycles - process.cycle_time;
}

} // namespace

Result<std::vector<SystemThread>> ParseSystemThreads(std::span<const std::byte> buffer, uint32_t process_id, SystemProcess* summary, std::vector<ProcessCycles>* cycles)
{
    std::vector<SystemThread> result;
    std::optional<SystemProcess> matched;
    size_t offset = 0;
    for (;;)
    {
        if (offset > buffer.size() || buffer.size() - offset < sizeof(SystemProcessInformation))
        {
            return FormatError(L"Parse system threads", L"The process record is truncated.");
        }
        SystemProcessInformation process;
        std::memcpy(&process, buffer.data() + offset, sizeof(process));
        const size_t remaining = buffer.size() - offset;
        const size_t record_size = process.next_entry_offset ? process.next_entry_offset : remaining;
        if (record_size < sizeof(process) || record_size > remaining ||
            (process.next_entry_offset && (process.next_entry_offset % alignof(SystemProcessInformation) != 0 || remaining - record_size < sizeof(process))) ||
            process.number_of_threads > (record_size - sizeof(process)) / sizeof(SystemThreadInformation))
        {
            return FormatError(L"Parse system threads", L"The process offsets or thread count are invalid.");
        }
        if (cycles)
        {
            cycles->push_back({static_cast<uint32_t>(reinterpret_cast<uintptr_t>(process.process_id)), process.create_time.QuadPart, process.cycle_time, process.number_of_threads});
        }
        if (reinterpret_cast<uintptr_t>(process.process_id) == process_id)
        {
            matched = SystemProcess{process.number_of_threads, process.base_priority, process.cycle_time};
            result.reserve(process.number_of_threads);
            for (size_t index = 0; index < process.number_of_threads; ++index)
            {
                SystemThreadInformation thread;
                std::memcpy(&thread, buffer.data() + offset + sizeof(process) + index * sizeof(thread), sizeof(thread));
                result.push_back({static_cast<uint32_t>(reinterpret_cast<uintptr_t>(thread.client_id.thread)), thread.thread_state, thread.wait_reason, thread.base_priority, thread.priority, thread.context_switches, thread.create_time.QuadPart});
            }
        }
        if (!process.next_entry_offset)
        {
            break;
        }
        offset += process.next_entry_offset;
    }
    if (!matched)
    {
        return InternalError(L"Query system threads", L"The process was absent from the system sample.");
    }
    if (summary)
    {
        *summary = *matched;
    }
    return result;
}

Result<std::vector<SystemThread>> SystemThreadQuery::Query(uint32_t process_id)
{
    process_.reset();
    using QueryFunction = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    static const auto query = win32ui::ImportProc<QueryFunction>(L"ntdll.dll", "NtQuerySystemInformation");
    if (!query)
    {
        return UnsupportedError(L"NtQuerySystemInformation", L"The system query is unavailable.");
    }
    if (buffer_.empty())
    {
        buffer_.resize(256 * 1024);
    }
    for (unsigned attempt = 0; attempt < 16; ++attempt)
    {
        ULONG returned = 0;
#if defined(THREAD_SIM_DEV)
        const int64_t started = win32ui::QpcClock::Now();
        const LONG status = query_system_information_
                                ? query_system_information_(kSystemProcessInformation, buffer_.data(), static_cast<ULONG>(buffer_.size()), &returned)
                                : query(kSystemProcessInformation, buffer_.data(), static_cast<ULONG>(buffer_.size()), &returned);
        last_call_ticks_ = win32ui::QpcClock::Now() - started;
        returned_size_ = returned;
#else
        const LONG status = query(kSystemProcessInformation, buffer_.data(), static_cast<ULONG>(buffer_.size()), &returned);
#endif
        if (status == kStatusInfoLengthMismatch)
        {
            const size_t needed = std::max<size_t>(returned, buffer_.size());
            const size_t grown = needed + needed / 4 + 65536;
            if (grown > std::numeric_limits<ULONG>::max())
            {
                return InternalError(L"NtQuerySystemInformation", L"The system sample exceeds the buffer limit.");
            }
            buffer_.resize(grown);
            continue;
        }
        if (status < 0)
        {
            return NtStatusError(status, L"NtQuerySystemInformation");
        }
        if (returned > buffer_.size())
        {
            return FormatError(L"NtQuerySystemInformation", L"The returned size exceeds the buffer.");
        }
        SystemProcess summary;
        cycles_.clear();
        auto threads = ParseSystemThreads(std::span<const std::byte>(buffer_.data(), returned), process_id, &summary, &cycles_);
        if (threads)
        {
            process_ = summary;
            AddSystemCycles();
        }
        return threads;
    }
    return InternalError(L"NtQuerySystemInformation", L"The system sample kept growing during the query.");
}

void SystemThreadQuery::AddSystemCycles()
{
    // keep handles between listings to query cycles after exit
    std::sort(cycles_.begin(), cycles_.end(), [](const auto& left, const auto& right) { return left.process_id < right.process_id; });
    uint64_t total = system_cycles_.value_or(0);
    auto previous = previous_cycles_.begin();
    for (auto& process : cycles_)
    {
        for (; previous != previous_cycles_.end() && previous->process_id < process.process_id; ++previous)
        {
            total += FinalCycles(*previous);
        }
        if (previous != previous_cycles_.end() && previous->process_id == process.process_id)
        {
            if (previous->create_time == process.create_time)
            {
                total += process.cycle_time > previous->cycle_time ? process.cycle_time - previous->cycle_time : 0;
                process.handle = std::move(previous->handle);
                ++previous;
                continue;
            }
            total += FinalCycles(*previous);
            ++previous;
        }
        total += process.cycle_time;
        // snapshot processes have no threads and never exit while a handle is open
        if (process.thread_count)
        {
            process.handle.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process.process_id));
            // the pid may name a newer process than the listed one
            FILETIME created{}, exited{}, kernel{}, user{};
            if (process.handle && (!GetProcessTimes(process.handle.get(), &created, &exited, &kernel, &user) || win32ui::FileTimeTicks(created) != static_cast<uint64_t>(process.create_time)))
            {
                process.handle.reset();
            }
        }
    }
    for (; previous != previous_cycles_.end(); ++previous)
    {
        total += FinalCycles(*previous);
    }
    previous_cycles_.swap(cycles_);
    cycles_.clear();
    // interrupt and dpc cycles belong to no process
    using QueryFunction = LONG(NTAPI*)(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);
    static const auto query = win32ui::ImportProc<QueryFunction>(L"ntdll.dll", "NtQuerySystemInformationEx");
    uint64_t interrupts = 0;
    bool counted = query != nullptr;
    processor_count_ = 0;
    for (USHORT group = 0, groups = GetActiveProcessorGroupCount(); group < groups; ++group)
    {
        processor_cycles_.assign(GetActiveProcessorCount(group), 0);
        processor_count_ += static_cast<uint32_t>(processor_cycles_.size());
        counted = counted && query(kSystemProcessorCycleTimeInformation, &group, sizeof(group), processor_cycles_.data(), static_cast<ULONG>(processor_cycles_.size() * sizeof(uint64_t)), nullptr) >= 0;
        for (uint64_t cycles : processor_cycles_)
        {
            interrupts += cycles;
        }
    }
    if (counted)
    {
        if (interrupt_cycles_ && interrupts > *interrupt_cycles_)
        {
            total += interrupts - *interrupt_cycles_;
        }
        interrupt_cycles_ = interrupts;
    }
    system_cycles_ = total;
}

Result<int32_t> QueryRunningThreadPriority()
{
    ThreadBasicInformation information{};
    if (Status status = QueryThreadInformation(GetCurrentThread(), kThreadBasicInformation, &information, sizeof(information), L"NtQueryInformationThread"); !status)
    {
        return status.error();
    }
    return information.priority;
}

Result<uintptr_t> QueryThreadStartAddress(HANDLE thread)
{
    void* address = nullptr;
    if (Status status = QueryThreadInformation(thread, kThreadQuerySetWin32StartAddress, &address, sizeof(address), L"NtQueryInformationThread (start address)"); !status)
    {
        return status.error();
    }
    return reinterpret_cast<uintptr_t>(address);
}

} // namespace thread_sim::platform
