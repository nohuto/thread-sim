// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/snapshot.h"

#include <win32ui/system_api.h>

#include <algorithm>
#include <iterator>

namespace thread_sim::engine
{

namespace
{

struct StateName
{
    const wchar_t* key;
    const wchar_t* label;
};

constexpr StateName kRunStates[] = {
    {L"idle", L"Idle"},
    {L"starting", L"Starting"},
    {L"active", L"Active"},
    {L"stopping", L"Stopping"},
    {L"completed", L"Completed"},
    {L"failed", L"Failed"},
};
static_assert(std::size(kRunStates) == static_cast<size_t>(RunState::kFailed) + 1);

constexpr StateName kThreadRunStates[] = {
    {L"pending", L"Pending"},
    {L"working", L"Working"},
    {L"resting", L"Resting"},
    {L"suspending", L"Suspending"},
    {L"suspended", L"Suspended"},
    {L"stopped", L"Stopped"},
    {L"failed", L"Failed"},
};
static_assert(std::size(kThreadRunStates) == static_cast<size_t>(ThreadRunState::kFailed) + 1);

// kernel thread state and wait reason names in value order
constexpr const wchar_t* kThreadStates[] = {L"Initialized", L"Ready", L"Running", L"Standby", L"Terminated", L"Waiting", L"Transition", L"DeferredReady", L"GateWaitObsolete", L"WaitingForProcessInSwap"};
constexpr const wchar_t* kWaitReasons[] = {
    L"Executive",
    L"FreePage",
    L"PageIn",
    L"PoolAllocation",
    L"DelayExecution",
    L"Suspended",
    L"UserRequest",
    L"WrExecutive",
    L"WrFreePage",
    L"WrPageIn",
    L"WrPoolAllocation",
    L"WrDelayExecution",
    L"WrSuspended",
    L"WrUserRequest",
    L"WrSpare0",
    L"WrQueue",
    L"WrLpcReceive",
    L"WrLpcReply",
    L"WrVirtualMemory",
    L"WrPageOut",
    L"WrRendezvous",
    L"WrKeyedEvent",
    L"WrTerminated",
    L"WrProcessInSwap",
    L"WrCpuRateControl",
    L"WrCalloutStack",
    L"WrKernel",
    L"WrResource",
    L"WrPushLock",
    L"WrMutex",
    L"WrQuantumEnd",
    L"WrDispatchInt",
    L"WrPreempted",
    L"WrYieldExecution",
    L"WrFastMutex",
    L"WrGuardedMutex",
    L"WrRundown",
    L"WrAlertByThreadId",
    L"WrDeferredPreempt",
    L"WrPhysicalFault",
    L"WrIoRing",
    L"WrMdlCache",
    L"WrRcu",
};

// new reasons append to the list, moving MaximumWaitReason
uint32_t WaitReasonLimit(uint32_t build)
{
    if (build >= 26100)
    {
        return static_cast<uint32_t>(std::size(kWaitReasons));
    }
    if (build >= 22621)
    {
        return 42;
    }
    if (build >= 22000)
    {
        return 41;
    }
    if (build >= 16299)
    {
        return 40;
    }
    return 39;
}

} // namespace

const wchar_t* RunStateLabel(RunState state)
{
    const auto index = static_cast<size_t>(state);
    return index < std::size(kRunStates) ? kRunStates[index].label : L"Unknown";
}

const wchar_t* RunStateKey(RunState state)
{
    const auto index = static_cast<size_t>(state);
    return index < std::size(kRunStates) ? kRunStates[index].key : L"unknown";
}

const wchar_t* ThreadRunStateLabel(ThreadRunState state)
{
    const auto index = static_cast<size_t>(state);
    return index < std::size(kThreadRunStates) ? kThreadRunStates[index].label : L"Unknown";
}

const wchar_t* ThreadRunStateKey(ThreadRunState state)
{
    const auto index = static_cast<size_t>(state);
    return index < std::size(kThreadRunStates) ? kThreadRunStates[index].key : L"unknown";
}

bool IsTerminal(RunState state)
{
    return state == RunState::kCompleted || state == RunState::kFailed;
}

const wchar_t* ThreadStateName(uint32_t state)
{
    return state < std::size(kThreadStates) ? kThreadStates[state] : nullptr;
}

const wchar_t* WaitReasonName(uint32_t reason, uint32_t build)
{
    return reason < WaitReasonLimit(build) ? kWaitReasons[reason] : nullptr;
}

std::wstring DescribeThreadState(const ThreadSample& sample)
{
    if (!sample.thread_state)
    {
        return {};
    }
    const wchar_t* state = ThreadStateName(*sample.thread_state);
    std::wstring text = state ? std::wstring(state) : L"Unknown state (" + std::to_wstring(*sample.thread_state) + L")";
    if (*sample.thread_state == kThreadStateWaiting && sample.wait_reason)
    {
        const wchar_t* reason = WaitReasonName(*sample.wait_reason, win32ui::OsVersion().dwBuildNumber);
        text += reason ? L" (" + std::wstring(reason) + L")" : L" (unknown wait reason " + std::to_wstring(*sample.wait_reason) + L")";
    }
    return text;
}

std::wstring DescribeRelativePriority(int32_t value)
{
    const auto* priority = std::ranges::find(kRelativeThreadPriorityNames, value, [](const auto& entry) { return static_cast<int32_t>(entry.value); });
    if (priority == std::end(kRelativeThreadPriorityNames))
    {
        return std::to_wstring(value);
    }
    return std::wstring(priority->label) + L" (" + std::to_wstring(value) + L")";
}

std::optional<double> CpuSecondsFromCycles(const RunSnapshot& run, const ThreadSnapshot& thread)
{
    if (!run.cycle_counter_hz || *run.cycle_counter_hz <= 0 || !thread.cycles_total)
    {
        return std::nullopt;
    }
    return static_cast<double>(*thread.cycles_total) / *run.cycle_counter_hz;
}

} // namespace thread_sim::engine
