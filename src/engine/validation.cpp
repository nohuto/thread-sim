// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/validation.h"

#include "engine/config.h"
#include "platform/process_settings.h"
#include "platform/topology.h"

#include <win32ui/system/strings.h>

#include <algorithm>
#include <iterator>
#include <set>
#include <unordered_map>

namespace thread_sim::engine
{

namespace
{

void AddIssue(ValidationResult& out, int thread, Field field, std::wstring message, IssueSeverity severity = IssueSeverity::kError)
{
    out.issues.push_back({severity, thread, field, std::move(message)});
}

using CpuSetIndex = std::unordered_map<uint32_t, const platform::CpuSetInfo*>;

// a process mask below its whole group pins every thread there, an explicit full group mask reads like the multigroup default
bool RestrictedAffinity(const platform::ProcessSettings& process)
{
    return process.affinity && process.affinity != process.system_affinity;
}

bool Contains(const platform::GroupAffinity& affinity, ProcessorNumber processor)
{
    return processor.group == affinity.group && processor.number < 64 && (affinity.mask & (1ull << processor.number)) != 0;
}

// listing every distinct id could put thousands of entries in one message
void AddCpuSetIssue(ValidationResult& out, int thread, const std::set<uint32_t>& ids, const wchar_t* reason, IssueSeverity severity)
{
    if (ids.empty())
    {
        return;
    }
    std::wstring text = reason;
    text += (ids.size() == 1 ? L" CPU Set " : L" CPU Sets ") + win32ui::FormatHex(*ids.begin());
    if (ids.size() > 1)
    {
        text += L" and " + std::to_wstring(ids.size() - 1) + L" more";
    }
    AddIssue(out, thread, Field::kSelectedCpuSets, std::move(text), severity);
}

struct AffinityConflict
{
    std::wstring text;
    bool none_inside = false;
};

// hard affinity wins over cpu sets, an empty intersection falls back to the hard affinity
AffinityConflict HardAffinityConflict(const std::vector<uint32_t>& ids, const CpuSetIndex& cpu_sets, const platform::GroupAffinity& hard, const wchar_t* scope, const wchar_t* what)
{
    uint64_t inside = 0;
    bool outside = false;
    for (uint32_t id : ids)
    {
        const auto found = cpu_sets.find(id);
        if (found == cpu_sets.end())
        {
            continue;
        }
        const platform::CpuSetInfo& set = *found->second;
        if (Contains(hard, {set.group, set.logical_processor_index}))
        {
            inside |= 1ull << set.logical_processor_index;
        }
        else
        {
            outside = true;
        }
    }
    if (!outside)
    {
        return {};
    }
    if (!inside)
    {
        return {std::wstring(scope) + L" overrides " + what, true};
    }
    return {std::wstring(scope) + L" limits " + what + L" to G" + std::to_wstring(hard.group) + L":{" + platform::FormatMaskList(inside) + L"}"};
}

void ValidateThreadAffinity(size_t index, const ThreadAffinityConfig& affinity_config, const platform::Topology& topology, const CpuSetIndex& cpu_sets, const platform::ProcessSettings& process, ValidationResult& out)
{
    const int thread = static_cast<int>(index);
    const bool restricted = RestrictedAffinity(process);
    bool selected_ignored = false;
    switch (affinity_config.mode)
    {
    case AffinityMode::kDefault:
        break;
    case AffinityMode::kGroupAffinity:
        {
            const auto* group = topology.FindGroup(affinity_config.group_affinity.group);
            if (!group)
            {
                AddIssue(out, thread, Field::kGroupAffinityGroup, L"Unknown processor group " + std::to_wstring(affinity_config.group_affinity.group));
                break;
            }
            if (affinity_config.group_affinity.mask == 0)
            {
                AddIssue(out, thread, Field::kGroupAffinityMask, L"Select at least one processor");
                break;
            }
            if (restricted && (affinity_config.group_affinity.group != process.group || (affinity_config.group_affinity.mask & ~process.affinity) != 0))
            {
                AddIssue(out, thread, Field::kGroupAffinityMask, L"Outside the process affinity.");
            }
            const uint64_t outside = affinity_config.group_affinity.mask & ~group->active_processor_mask;
            if (outside != 0)
            {
                AddIssue(out, thread, Field::kGroupAffinityMask, L"Inactive processors in G" + std::to_wstring(group->index) + L":{" + platform::FormatMaskList(outside) + L"}");
            }
            AffinityConflict conflict = HardAffinityConflict(process.default_cpu_set_ids, cpu_sets, affinity_config.group_affinity, L"Group mask", L"default CPU Sets");
            if (!conflict.text.empty())
            {
                AddIssue(out, thread, Field::kGroupAffinityMask, std::move(conflict.text), IssueSeverity::kWarning);
            }
            break;
        }
    case AffinityMode::kCpuSets:
        {
            if (!topology.cpu_sets_known)
            {
                AddIssue(out, thread, Field::kSelectedCpuSets, L"CPU Set information unavailable");
                break;
            }
            if (affinity_config.selected_cpu_set_ids.empty())
            {
                AddIssue(out, thread, Field::kSelectedCpuSets, L"Select a CPU Set or use OS default");
                break;
            }
            std::set<uint32_t> seen, stale, repeated, reserved, parked;
            for (uint32_t id : affinity_config.selected_cpu_set_ids)
            {
                const auto found = cpu_sets.find(id);
                if (!seen.insert(id).second)
                {
                    repeated.insert(id);
                }
                else if (found == cpu_sets.end())
                {
                    stale.insert(id);
                }
                else
                {
                    if (found->second->allocated && !found->second->allocated_to_target_process)
                    {
                        reserved.insert(id);
                    }
                    if (found->second->parked)
                    {
                        parked.insert(id);
                    }
                }
            }
            AddCpuSetIssue(out, thread, stale, L"Missing", IssueSeverity::kError);
            AddCpuSetIssue(out, thread, repeated, L"Duplicate", IssueSeverity::kError);
            AddCpuSetIssue(out, thread, reserved, L"Reserved", IssueSeverity::kWarning);
            AddCpuSetIssue(out, thread, parked, L"Parked", IssueSeverity::kWarning);
            if (restricted)
            {
                AffinityConflict conflict = HardAffinityConflict(affinity_config.selected_cpu_set_ids, cpu_sets, {process.group, process.affinity}, L"Process mask", L"CPU Sets");
                selected_ignored = conflict.none_inside;
                if (!conflict.text.empty())
                {
                    AddIssue(out, thread, Field::kSelectedCpuSets, std::move(conflict.text), IssueSeverity::kWarning);
                }
            }
            break;
        }
    }

    if (affinity_config.ideal_processor_enabled)
    {
        const ProcessorNumber ideal = affinity_config.ideal_processor;
        if (!topology.FindGroup(ideal.group))
        {
            AddIssue(out, thread, Field::kIdealProcessor, L"Unknown ideal processor group " + std::to_wstring(ideal.group));
        }
        else if (!topology.FindProcessor(ideal))
        {
            AddIssue(out, thread, Field::kIdealProcessor, L"Inactive ideal processor " + platform::FormatProcessorNumber(ideal));
        }
        else if (!selected_ignored && !InThreadAffinity(affinity_config, ideal, topology))
        {
            AddIssue(out, thread, Field::kIdealProcessor, affinity_config.mode == AffinityMode::kGroupAffinity ? L"Ideal processor outside the affinity mask" : L"Ideal processor outside selected CPU Sets");
        }
        else if (!InProcessAffinity(process, ideal))
        {
            AddIssue(out, thread, Field::kIdealProcessor, L"Ideal processor outside process affinity");
        }
    }
}

void ValidateActivity(size_t index, const ActivityConfig& activity, ValidationResult& out)
{
    const int thread = static_cast<int>(index);
    if (activity.work_percent < kMinWorkPercent || activity.work_percent > kMaxWorkPercent)
    {
        AddIssue(out, thread, Field::kWorkPercent, L"Work must be " + std::to_wstring(kMinWorkPercent) + L"-" + std::to_wstring(kMaxWorkPercent) + L" %");
    }
    if (activity.period_ms < kMinPeriodMs || activity.period_ms > kMaxPeriodMs)
    {
        AddIssue(out, thread, Field::kPeriod, L"Period must be " + std::to_wstring(kMinPeriodMs) + L"-" + std::to_wstring(kMaxPeriodMs) + L" ms");
    }
    if (activity.waitable_timer_kind != WaitableTimerKind::kDefault && activity.waitable_timer_kind != WaitableTimerKind::kHighResolution)
    {
        AddIssue(out, thread, Field::kWaitableTimerKind, L"Select a valid waitable timer kind.");
    }
    if (activity.start_delay_ms > kMaxStartDelayMs)
    {
        AddIssue(out, thread, Field::kStartDelay, L"Start delay must be 0-" + std::to_wstring(kMaxStartDelayMs) + L" ms");
    }
    if (activity.wake_source != WakeSource::kTimer && activity.wake_source != WakeSource::kEvent && activity.wake_source != WakeSource::kWindowMessage)
    {
        AddIssue(out, thread, Field::kWakeSource, L"Select a valid wake source.");
    }
}

} // namespace

bool InProcessAffinity(const platform::ProcessSettings& process, ProcessorNumber processor)
{
    return !RestrictedAffinity(process) || Contains({process.group, process.affinity}, processor);
}

bool InThreadAffinity(const ThreadAffinityConfig& affinity, ProcessorNumber processor, const platform::Topology& topology)
{
    if (affinity.mode == AffinityMode::kGroupAffinity)
    {
        return Contains(affinity.group_affinity, processor);
    }
    if (affinity.mode == AffinityMode::kCpuSets)
    {
        const auto& ids = affinity.selected_cpu_set_ids;
        return std::ranges::any_of(topology.cpu_sets, [&](const platform::CpuSetInfo& set) {
            return set.group == processor.group && set.logical_processor_index == processor.number && std::ranges::find(ids, set.id) != ids.end();
        });
    }
    return true;
}

bool ValidationResult::HasErrors() const noexcept
{
    return ErrorCount() > 0;
}

size_t ValidationResult::ErrorCount() const noexcept
{
    return static_cast<size_t>(std::ranges::count(issues, IssueSeverity::kError, &ValidationIssue::severity));
}

ActivityRelevance RelevanceOf(const ActivityConfig& activity, bool uses_shared_mutex)
{
    return {activity.work_percent < 100 || uses_shared_mutex, activity.work_percent < 100 && activity.wake_source == WakeSource::kTimer, activity.work_percent < 100};
}

ValidationResult Validate(const RunConfig& run, const platform::Topology& topology, const platform::ProcessSettings& process)
{
    ValidationResult result;

    if (run.duration_s && (*run.duration_s < kMinRunDurationS || *run.duration_s > kMaxRunDurationS))
    {
        AddIssue(result, -1, Field::kRunDuration, L"Run duration must be 1 s to 24 h");
    }
    if (run.sample_interval_ms < kMinSampleIntervalMs || run.sample_interval_ms > kMaxSampleIntervalMs)
    {
        AddIssue(result, -1, Field::kSampleInterval, L"Sample interval must be " + std::to_wstring(kMinSampleIntervalMs) + L"-" + std::to_wstring(kMaxSampleIntervalMs) + L" ms");
    }
    if (std::none_of(run.threads.begin(), run.threads.end(), [](const ThreadConfig& thread) { return thread.active; }))
    {
        AddIssue(result, -1, Field::kThreadActive, L"No thread is active.");
    }
    if (run.threads.empty())
    {
        AddIssue(result, -1, Field::kThreadCount, L"Add at least one thread.");
    }
    if (run.threads.size() > kMaxThreads)
    {
        AddIssue(result, -1, Field::kThreadCount, L"At most " + std::to_wstring(kMaxThreads) + L" threads are supported.");
    }

    if (std::count_if(run.threads.begin(), run.threads.end(), [](const ThreadConfig& thread) { return thread.active && thread.uses_shared_mutex; }) == 1)
    {
        AddIssue(result, -1, Field::kSharedMutex, L"Only one active thread uses the shared mutex", IssueSeverity::kWarning);
    }

    CpuSetIndex cpu_sets;
    cpu_sets.reserve(topology.cpu_sets.size());
    for (const auto& set : topology.cpu_sets)
    {
        cpu_sets.emplace(set.id, &set);
    }
    if (RestrictedAffinity(process))
    {
        AffinityConflict conflict = HardAffinityConflict(process.default_cpu_set_ids, cpu_sets, {process.group, process.affinity}, L"Process mask", L"default CPU Sets");
        if (!conflict.text.empty())
        {
            AddIssue(result, -1, Field::kProcessDefaultCpuSets, std::move(conflict.text), IssueSeverity::kWarning);
        }
    }
    std::set<std::wstring> names;
    for (size_t index = 0; index < run.threads.size() && index < kMaxThreads; ++index)
    {
        const auto& thread = run.threads[index];
        const int number = static_cast<int>(index);
        const std::wstring name = win32ui::TrimWhitespace(thread.name);
        if (name.empty())
        {
            AddIssue(result, number, Field::kThreadName, L"Enter a thread name.");
        }
        else if (thread.name.size() > kMaxNameLength)
        {
            AddIssue(result, number, Field::kThreadName, L"Thread name exceeds " + std::to_wstring(kMaxNameLength) + L" characters");
        }
        else if (std::any_of(thread.name.begin(), thread.name.end(), [](wchar_t ch) { return ch < 0x20; }))
        {
            AddIssue(result, number, Field::kThreadName, L"Control character in thread name");
        }
        else if (!win32ui::WideToUtf8(thread.name))
        {
            AddIssue(result, number, Field::kThreadName, L"Unpaired surrogate in thread name");
        }
        else if (!names.insert(name).second)
        {
            AddIssue(result, number, Field::kThreadName, L"Duplicate thread name in results", IssueSeverity::kWarning);
        }
        ValidateThreadAffinity(index, thread.affinity, topology, cpu_sets, process, result);
        if (std::ranges::find(kRelativeThreadPriorityNames, thread.scheduling.relative_priority, &Names<RelativeThreadPriority>::value) == std::end(kRelativeThreadPriorityNames))
        {
            AddIssue(result, number, Field::kRelativePriority, L"Select a valid relative thread priority.");
        }
        ValidateActivity(index, thread.activity, result);
    }
    return result;
}

} // namespace thread_sim::engine
