// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/config.h"

#include <algorithm>

namespace thread_sim::engine
{

namespace
{

template <typename Enum>
struct Names
{
    Enum value;
    const wchar_t* key;
    const wchar_t* label;
};

constexpr Names<RelativeThreadPriority> kRelativeThreadPriorityNames[] = {
    {RelativeThreadPriority::kIdle, L"idle", L"Idle"},
    {RelativeThreadPriority::kLowest, L"lowest", L"Lowest"},
    {RelativeThreadPriority::kBelowNormal, L"below_normal", L"Below normal"},
    {RelativeThreadPriority::kNormal, L"normal", L"Normal"},
    {RelativeThreadPriority::kAboveNormal, L"above_normal", L"Above normal"},
    {RelativeThreadPriority::kHighest, L"highest", L"Highest"},
    {RelativeThreadPriority::kTimeCritical, L"time_critical", L"Time critical"},
};

constexpr Names<AffinityMode> kAffinityModeNames[] = {
    {AffinityMode::kDefault, L"os_default"},
    {AffinityMode::kGroupAffinity, L"group_affinity"},
    {AffinityMode::kCpuSets, L"cpu_sets"},
};

constexpr Names<WaitableTimerKind> kWaitableTimerKindNames[] = {
    {WaitableTimerKind::kDefault, L"default", L"Default waitable timer"},
    {WaitableTimerKind::kHighResolution, L"high_resolution", L"High-resolution waitable timer"},
};

constexpr Names<WakeSource> kWakeSourceNames[] = {
    {WakeSource::kTimer, L"timer", L"Waitable timer"},
    {WakeSource::kEvent, L"event", L"Event"},
    {WakeSource::kWindowMessage, L"window_message", L"Window message"},
};

constexpr Names<ActivityLevel> kActivityLevelNames[] = {
    {ActivityLevel::kLow, L"low", L"Low"},
    {ActivityLevel::kMedium, L"medium", L"Medium"},
    {ActivityLevel::kBusy, L"busy", L"Busy"},
    {ActivityLevel::kMaximum, L"maximum", L"Maximum"},
    {ActivityLevel::kCustom, L"custom", L"Custom"},
};

constexpr uint32_t kActivityLevelWork[] = {25, 50, 75, 100};

template <typename Enum, size_t N>
const Names<Enum>* Find(const Names<Enum> (&table)[N], Enum value)
{
    const auto* entry = std::ranges::find(table, value, &Names<Enum>::value);
    return entry == std::end(table) ? nullptr : entry;
}

template <typename Enum, size_t N>
bool ParseKey(const Names<Enum> (&table)[N], std::wstring_view key, Enum* out)
{
    const auto* entry = std::ranges::find(table, key, &Names<Enum>::key);
    if (entry == std::end(table))
    {
        return false;
    }
    *out = entry->value;
    return true;
}

template <typename Enum, size_t N>
const wchar_t* KeyOf(const Names<Enum> (&table)[N], Enum value)
{
    const auto* entry = Find(table, value);
    return entry ? entry->key : L"unknown";
}

template <typename Enum, size_t N>
const wchar_t* LabelOf(const Names<Enum> (&table)[N], Enum value)
{
    const auto* entry = Find(table, value);
    return entry ? entry->label : L"Unknown";
}

}

const wchar_t* RelativeThreadPriorityLabel(RelativeThreadPriority value)
{
    return LabelOf(kRelativeThreadPriorityNames, value);
}

const wchar_t* RelativeThreadPriorityKey(RelativeThreadPriority value)
{
    return KeyOf(kRelativeThreadPriorityNames, value);
}

const wchar_t* AffinityModeKey(AffinityMode value)
{
    return KeyOf(kAffinityModeNames, value);
}

const wchar_t* WaitableTimerKindLabel(WaitableTimerKind value)
{
    return LabelOf(kWaitableTimerKindNames, value);
}

const wchar_t* WaitableTimerKindKey(WaitableTimerKind value)
{
    return KeyOf(kWaitableTimerKindNames, value);
}

const wchar_t* WakeSourceLabel(WakeSource value)
{
    return LabelOf(kWakeSourceNames, value);
}

const wchar_t* WakeSourceKey(WakeSource value)
{
    return KeyOf(kWakeSourceNames, value);
}

ActivityLevel ActivityLevelOf(const ActivityConfig& activity)
{
    const auto* level = std::ranges::find(kActivityLevelWork, activity.work_percent);
    return level == std::end(kActivityLevelWork) ? ActivityLevel::kCustom : static_cast<ActivityLevel>(level - std::begin(kActivityLevelWork));
}

uint32_t ActivityLevelWork(ActivityLevel value)
{
    const size_t index = static_cast<size_t>(value);
    return index < std::size(kActivityLevelWork) ? kActivityLevelWork[index] : 0;
}

const wchar_t* ActivityLevelLabel(ActivityLevel value)
{
    return LabelOf(kActivityLevelNames, value);
}

const wchar_t* ActivityLevelKey(ActivityLevel value)
{
    return KeyOf(kActivityLevelNames, value);
}

bool ParseRelativeThreadPriorityKey(std::wstring_view key, RelativeThreadPriority* out)
{
    return ParseKey(kRelativeThreadPriorityNames, key, out);
}

bool ParseAffinityModeKey(std::wstring_view key, AffinityMode* out)
{
    return ParseKey(kAffinityModeNames, key, out);
}

bool ParseWaitableTimerKindKey(std::wstring_view key, WaitableTimerKind* out)
{
    return ParseKey(kWaitableTimerKindNames, key, out);
}

bool ParseWakeSourceKey(std::wstring_view key, WakeSource* out)
{
    return ParseKey(kWakeSourceNames, key, out);
}

ThreadConfig MakeDefaultThread(size_t index)
{
    ThreadConfig thread;
    thread.name = L"Thread " + std::to_wstring(index + 1);
    return thread;
}

RunConfig MakeDefaultRun()
{
    RunConfig run;
    for (size_t index = 0; index < 2; ++index)
    {
        run.threads.push_back(MakeDefaultThread(index));
    }
    return run;
}

std::wstring NextThreadName(const RunConfig& run)
{
    for (size_t candidate = run.threads.size() + 1;; ++candidate)
    {
        std::wstring name = L"Thread " + std::to_wstring(candidate);
        if (std::ranges::find(run.threads, name, &ThreadConfig::name) == run.threads.end())
        {
            return name;
        }
    }
}

}
