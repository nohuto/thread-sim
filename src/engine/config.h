// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/topology.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace thread_sim::engine
{

using platform::ProcessorNumber;

inline constexpr size_t kMaxThreads = 256;
inline constexpr size_t kMaxNameLength = 64;
inline constexpr uint32_t kMinRunDurationS = 1;
inline constexpr uint32_t kMaxRunDurationS = 86400;
inline constexpr uint32_t kMinSampleIntervalMs = 100;
inline constexpr uint32_t kMaxSampleIntervalMs = 5000;
inline constexpr uint32_t kMinWorkPercent = 1;
inline constexpr uint32_t kMaxWorkPercent = 100;
inline constexpr uint32_t kMinPeriodMs = 1;
inline constexpr uint32_t kMaxPeriodMs = 10000;
inline constexpr uint32_t kMaxStartDelayMs = 60000;

enum class RelativeThreadPriority : int8_t
{
    kIdle = -15,
    kLowest = -2,
    kBelowNormal = -1,
    kNormal = 0,
    kAboveNormal = 1,
    kHighest = 2,
    kTimeCritical = 15,
};

enum class AffinityMode : uint8_t
{
    kDefault = 0,
    kGroupAffinity,
    kCpuSets,
};

enum class WaitableTimerKind : uint8_t
{
    kDefault = 0,
    kHighResolution,
};

enum class WakeSource : uint8_t
{
    kTimer = 0,
    kEvent,
    kWindowMessage,
};

enum class ActivityLevel : uint8_t
{
    kLow,
    kMedium,
    kBusy,
    kMaximum,
    kCustom,
};

// periods count from the run origin, a delayed thread starts in the period of its release
struct ActivityConfig
{
    uint32_t work_percent = 100;
    uint32_t period_ms = 100;
    WaitableTimerKind waitable_timer_kind = WaitableTimerKind::kDefault;
    uint32_t start_delay_ms = 0;
    WakeSource wake_source = WakeSource::kTimer;

    bool operator==(const ActivityConfig&) const = default;
};

struct SchedulingConfig
{
    RelativeThreadPriority relative_priority = RelativeThreadPriority::kNormal;
    bool priority_boost_enabled = true;

    bool operator==(const SchedulingConfig&) const = default;
};

// ideal processor preference is independent of group affinity and CPU Sets
struct ThreadAffinityConfig
{
    AffinityMode mode = AffinityMode::kDefault;
    platform::GroupAffinity group_affinity;
    std::vector<uint32_t> selected_cpu_set_ids; // opaque IDs from GetSystemCpuSetInformation
    bool ideal_processor_enabled = false;
    ProcessorNumber ideal_processor;

    bool operator==(const ThreadAffinityConfig&) const = default;
};

struct ThreadConfig
{
    std::wstring name;
    bool active = true;
    bool uses_shared_mutex = false;
    SchedulingConfig scheduling;
    ThreadAffinityConfig affinity;
    ActivityConfig activity;

    bool operator==(const ThreadConfig&) const = default;
};

struct RunConfig
{
    std::wstring name;
    std::optional<uint32_t> duration_s;
    uint32_t sample_interval_ms = 500;
    std::vector<ThreadConfig> threads;

    bool operator==(const RunConfig&) const = default;
};

ActivityLevel ActivityLevelOf(const ActivityConfig& activity);
uint32_t ActivityLevelWork(ActivityLevel value);

template <typename Enum>
struct Names
{
    Enum value;
    const wchar_t* key;
    const wchar_t* label;
};

inline constexpr Names<RelativeThreadPriority> kRelativeThreadPriorityNames[] = {
    {RelativeThreadPriority::kIdle, L"idle", L"Idle"},
    {RelativeThreadPriority::kLowest, L"lowest", L"Lowest"},
    {RelativeThreadPriority::kBelowNormal, L"below_normal", L"Below normal"},
    {RelativeThreadPriority::kNormal, L"normal", L"Normal"},
    {RelativeThreadPriority::kAboveNormal, L"above_normal", L"Above normal"},
    {RelativeThreadPriority::kHighest, L"highest", L"Highest"},
    {RelativeThreadPriority::kTimeCritical, L"time_critical", L"Time critical"},
};

inline constexpr Names<AffinityMode> kAffinityModeNames[] = {
    {AffinityMode::kDefault, L"os_default"},
    {AffinityMode::kGroupAffinity, L"group_affinity"},
    {AffinityMode::kCpuSets, L"cpu_sets"},
};

inline constexpr Names<WaitableTimerKind> kWaitableTimerKindNames[] = {
    {WaitableTimerKind::kDefault, L"default", L"Default waitable timer"},
    {WaitableTimerKind::kHighResolution, L"high_resolution", L"High-resolution waitable timer"},
};

inline constexpr Names<WakeSource> kWakeSourceNames[] = {
    {WakeSource::kTimer, L"timer", L"Waitable timer"},
    {WakeSource::kEvent, L"event", L"Event"},
    {WakeSource::kWindowMessage, L"window_message", L"Window message"},
};

inline constexpr Names<ActivityLevel> kActivityLevelNames[] = {
    {ActivityLevel::kLow, L"low", L"Low"},
    {ActivityLevel::kMedium, L"medium", L"Medium"},
    {ActivityLevel::kBusy, L"busy", L"Busy"},
    {ActivityLevel::kMaximum, L"maximum", L"Maximum"},
    {ActivityLevel::kCustom, L"custom", L"Custom"},
};

// every table lists all values of its enum
template <typename Enum, size_t N>
const wchar_t* KeyOf(const Names<Enum> (&table)[N], Enum value)
{
    return std::ranges::find(table, value, &Names<Enum>::value)->key;
}

template <typename Enum, size_t N>
const wchar_t* LabelOf(const Names<Enum> (&table)[N], Enum value)
{
    return std::ranges::find(table, value, &Names<Enum>::value)->label;
}

ThreadConfig MakeDefaultThread(size_t index);
RunConfig MakeDefaultRun();
std::wstring NextThreadName(const RunConfig& run);

} // namespace thread_sim::engine
