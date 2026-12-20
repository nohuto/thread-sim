// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace thread_sim::platform
{
struct ProcessSettings;
struct ProcessorNumber;
struct Topology;
} // namespace thread_sim::platform

namespace thread_sim::engine
{

struct ActivityConfig;
struct RunConfig;
struct ThreadAffinityConfig;

enum class IssueSeverity : uint8_t
{
    kError = 0,
    kWarning,
};

enum class Field : uint16_t
{
    kNone = 0,
    kRunDuration,
    kSampleInterval,
    kThreadCount,
    kThreadActive,
    kThreadName,
    kRelativePriority,
    kGroupAffinityGroup,
    kGroupAffinityMask,
    kSelectedCpuSets,
    kProcessDefaultCpuSets,
    kIdealProcessor,
    kPeriod,
    kWorkPercent,
    kWaitableTimerKind,
    kStartDelay,
    kWakeSource,
    kSharedMutex,
};

struct ValidationIssue
{
    IssueSeverity severity = IssueSeverity::kError;
    int thread = -1;
    Field field = Field::kNone;
    std::wstring message;
};

struct ValidationResult
{
    std::vector<ValidationIssue> issues;

    bool HasErrors() const noexcept;
    size_t ErrorCount() const noexcept;
};

ValidationResult Validate(const RunConfig& run, const platform::Topology& topology, const platform::ProcessSettings& process);
bool InProcessAffinity(const platform::ProcessSettings& process, platform::ProcessorNumber processor);
bool InThreadAffinity(const ThreadAffinityConfig& affinity, platform::ProcessorNumber processor, const platform::Topology& topology);

struct ActivityRelevance
{
    bool period = false;
    bool waitable_timer_kind = false;
    bool wake_source = false;
};

ActivityRelevance RelevanceOf(const ActivityConfig& activity, bool uses_shared_mutex);

} // namespace thread_sim::engine
