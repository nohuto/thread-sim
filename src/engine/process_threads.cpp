// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/process_threads.h"

#include "engine/thread_policy.h"
#include "engine/workload_metrics.h"
#include "platform/clock.h"
#include "platform/text.h"

#include <win32ui/handle_owner.h>
#include <win32ui/system/paths.h>
#include <win32ui/system_api.h>

#include <algorithm>

namespace thread_sim::engine
{

namespace
{

std::wstring StartName(uintptr_t address)
{
    if (!address)
    {
        return {};
    }
    // a counted reference keeps the module loaded during the path lookup
    win32ui::UniqueNullable<HMODULE, decltype([](HMODULE loaded) { FreeLibrary(loaded); })> module;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(address), module.put()))
    {
        const std::wstring path = win32ui::ModulePath(module.get());
        if (!path.empty())
        {
            return win32ui::FileName(path) + L"+" + platform::FormatHex(address - reinterpret_cast<uintptr_t>(module.get()));
        }
    }
    return platform::FormatHex(address);
}

}

platform::Result<std::vector<OtherThreadSnapshot>> ProcessThreadSampler::Sample(std::span<const uint32_t> exclude)
{
    std::lock_guard lock(mutex_);
    const auto system = system_query_.Query(GetCurrentProcessId());
    const int64_t now = platform::QpcClock::Now();
    if (!system)
    {
        return system.error();
    }
    return SampleThreads(exclude, system.value(), now, system_query_, true);
}

std::vector<OtherThreadSnapshot> ProcessThreadSampler::SampleFromSystemThreads(std::span<const uint32_t> exclude, std::span<const platform::SystemThread> threads, int64_t sample_qpc, const platform::SystemThreadQuery& query, bool advance)
{
    std::lock_guard lock(mutex_);
    return SampleThreads(exclude, threads, sample_qpc, query, advance);
}

void ProcessThreadSampler::Reset()
{
    std::lock_guard lock(mutex_);
    cache_.clear();
    system_query_ = {};
}

#if defined(THREAD_SIM_DEV)
size_t ProcessThreadSampler::cached_handle_count() const
{
    std::lock_guard lock(mutex_);
    return static_cast<size_t>(std::count_if(cache_.begin(), cache_.end(), [](const auto& thread) { return static_cast<bool>(thread.handle); }));
}

int64_t ProcessThreadSampler::last_query_ticks() const
{
    std::lock_guard lock(mutex_);
    return system_query_.last_call_ticks();
}
#endif

std::vector<OtherThreadSnapshot> ProcessThreadSampler::SampleThreads(std::span<const uint32_t> exclude, std::span<const platform::SystemThread> threads, int64_t sample_qpc, const platform::SystemThreadQuery& query, bool advance)
{
    const auto excluded = [&](uint32_t id) { return std::find(exclude.begin(), exclude.end(), id) != exclude.end(); };
    std::erase_if(cache_, [&](const auto& cached) {
        return excluded(cached.thread_id) || std::none_of(threads.begin(), threads.end(), [&](const auto& thread) { return thread.thread_id == cached.thread_id; });
    });
    cache_.reserve(threads.size());
    std::vector<OtherThreadSnapshot> result;
    result.reserve(threads.size());
    for (const auto& thread : threads)
    {
        if (excluded(thread.thread_id))
        {
            continue;
        }
        auto found = std::find_if(cache_.begin(), cache_.end(), [&](const auto& cached) { return cached.thread_id == thread.thread_id; });
        if (found == cache_.end())
        {
            cache_.emplace_back();
            found = cache_.end() - 1;
        }
        else if (found->create_time != thread.create_time)
        {
            *found = CachedThread{};
        }
        found->thread_id = thread.thread_id;
        OtherThreadSnapshot snapshot;
        snapshot.thread_id = thread.thread_id;
        auto& sample = snapshot.sample.emplace();
        sample.sample_qpc = sample_qpc;
        sample.thread_state = thread.state;
        if (thread.state == kThreadStateWaiting)
        {
            sample.wait_reason = thread.wait_reason;
        }
        sample.base_priority = thread.base_priority;
        sample.current_priority = thread.priority;
        sample.context_switches = thread.context_switches;
        if (!found->handle)
        {
            found->handle.reset(OpenThread(THREAD_QUERY_INFORMATION | SYNCHRONIZE, FALSE, thread.thread_id));
            if (!found->handle)
            {
                snapshot.error = platform::LastWin32Error(L"OpenThread");
                cache_.erase(found);
                result.push_back(std::move(snapshot));
                continue;
            }
            FILETIME created{}, exited{}, kernel{}, user{};
            if (!GetThreadTimes(found->handle.get(), &created, &exited, &kernel, &user))
            {
                snapshot.error = platform::LastWin32Error(L"GetThreadTimes");
                cache_.erase(found);
                result.push_back(std::move(snapshot));
                continue;
            }
            // a recycled id can name a thread of another process
            if (platform::FileTimeTicks(created) != static_cast<uint64_t>(thread.create_time))
            {
                cache_.erase(found);
                continue;
            }
            found->create_time = thread.create_time;
        }
        // an exit code can equal STILL_ACTIVE, only the signaled state shows an exit
        const DWORD wait = WaitForSingleObject(found->handle.get(), 0);
        if (wait == WAIT_OBJECT_0)
        {
            cache_.erase(found);
            continue;
        }
        if (wait == WAIT_FAILED)
        {
            snapshot.error = platform::LastWin32Error(L"WaitForSingleObject");
            cache_.erase(found);
        }
        else
        {
            ReadName(*found, snapshot, sample_qpc);
            ReadThread(*found, snapshot, query, advance);
        }
        result.push_back(std::move(snapshot));
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) { return left.thread_id < right.thread_id; });
    return result;
}

void ProcessThreadSampler::ReadName(CachedThread& cached, OtherThreadSnapshot& snapshot, int64_t now)
{
    // Windows 10 1607 exports it from kernelbase only
    static const auto get_description = win32ui::ImportProc<HRESULT(WINAPI*)(HANDLE, PWSTR*)>(L"kernelbase.dll", "GetThreadDescription");
    if (get_description && (!cached.description_qpc || now - *cached.description_qpc >= 3 * platform::QpcClock::Frequency()))
    {
        win32ui::UniqueLocal<PWSTR> description;
        cached.description_hr = get_description(cached.handle.get(), description.put());
        if (SUCCEEDED(cached.description_hr))
        {
            cached.has_description = description && *description.get();
            cached.name = cached.has_description ? description.get() : L"";
        }
        cached.description_qpc = now;
    }
    if (FAILED(cached.description_hr))
    {
        snapshot.error = platform::HResultError(cached.description_hr, L"GetThreadDescription");
    }
    if (!cached.has_description)
    {
        if (!cached.queried_start)
        {
            const auto address = platform::QueryThreadStartAddress(cached.handle.get());
            if (address)
            {
                cached.start_name = StartName(address.value());
                cached.queried_start = true;
            }
            else if (!snapshot.error)
            {
                snapshot.error = address.error();
            }
        }
        cached.name = cached.start_name;
    }
    snapshot.name = cached.name;
}

void ProcessThreadSampler::ReadThread(CachedThread& cached, OtherThreadSnapshot& snapshot, const platform::SystemThreadQuery& query, bool advance)
{
    const HANDLE handle = cached.handle.get();
    AppliedSettings applied;
    ReadThreadPolicy(handle, applied);
    snapshot.relative_priority = applied.relative_priority_readback;
    snapshot.priority_boost_disabled = applied.priority_boost_disabled_readback;
    snapshot.group_affinity = applied.group_affinity_readback;
    snapshot.ideal_processor = applied.ideal_processor_readback;
    if (applied.selected_cpu_set_ids_readback)
    {
        snapshot.selected_cpu_set_ids = std::move(*applied.selected_cpu_set_ids_readback);
    }
    if (!snapshot.error)
    {
        snapshot.error = std::move(applied.readback_error);
    }
    const auto read_error = [&](const wchar_t* operation) {
        if (!snapshot.error)
        {
            snapshot.error = platform::LastWin32Error(operation);
        }
    };
    ULONG64 cycles = 0;
    if (QueryThreadCycleTime(handle, &cycles))
    {
        snapshot.cycles_total = cycles;
    }
    else
    {
        read_error(L"QueryThreadCycleTime");
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetThreadTimes(handle, &created, &exited, &kernel, &user))
    {
        snapshot.kernel_time_100ns = platform::FileTimeTicks(kernel);
        snapshot.user_time_100ns = platform::FileTimeTicks(user);
    }
    else
    {
        read_error(L"GetThreadTimes");
    }
    if (advance)
    {
        cached.cpu_percent.reset();
        if (snapshot.cycles_total && cached.cycles && cached.system_cycles && query.system_cycles())
        {
            cached.cpu_percent = CpuPercent(*cached.cycles, *snapshot.cycles_total, *query.system_cycles() - *cached.system_cycles, query.processor_count());
        }
        cached.cycles = snapshot.cycles_total;
        cached.system_cycles = query.system_cycles();
    }
    snapshot.cpu_percent_one_logical_processor = cached.cpu_percent;
}

}
