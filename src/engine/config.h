// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/topology.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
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

const wchar_t* RelativeThreadPriorityKey(RelativeThreadPriority value);
const wchar_t* AffinityModeKey(AffinityMode value);
const wchar_t* WaitableTimerKindLabel(WaitableTimerKind value);
const wchar_t* WaitableTimerKindKey(WaitableTimerKind value);
const wchar_t* WakeSourceLabel(WakeSource value);
const wchar_t* WakeSourceKey(WakeSource value);
ActivityLevel ActivityLevelOf(const ActivityConfig& activity);
uint32_t ActivityLevelWork(ActivityLevel value);
const wchar_t* ActivityLevelLabel(ActivityLevel value);
const wchar_t* ActivityLevelKey(ActivityLevel value);

bool ParseRelativeThreadPriorityKey(std::wstring_view key, RelativeThreadPriority* out);
bool ParseAffinityModeKey(std::wstring_view key, AffinityMode* out);
bool ParseWaitableTimerKindKey(std::wstring_view key, WaitableTimerKind* out);
bool ParseWakeSourceKey(std::wstring_view key, WakeSource* out);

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

ThreadConfig MakeDefaultThread(size_t index);
RunConfig MakeDefaultRun();
std::wstring NextThreadName(const RunConfig& run);

} // namespace thread_sim::engine
