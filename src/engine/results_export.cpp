// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/results_export.h"

#include "engine/config.h"
#include "engine/config_io.h"
#include "engine/snapshot.h"
#include "engine/validation.h"
#include "platform/file_io.h"
#include "platform/topology.h"

#include <win32ui/handle_owner.h>
#include <win32ui/json/writer.h>
#include <win32ui/system/file_io.h>
#include <win32ui/system/paths.h>
#include <win32ui/system/strings.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <vector>

namespace thread_sim::engine
{

namespace
{

// column names and units are stable
constexpr const wchar_t* kColumns[] = {
    L"run_id",
    L"requested_duration_s",
    L"thread_index",
    L"thread_name",
    L"active",
    L"thread_id",
    L"final_thread_state",
    L"thread_state",
    L"thread_state_name",
    L"wait_reason",
    L"wait_reason_name",
    L"base_priority",
    L"current_priority",
    L"context_switches",
    L"sample_is_previous",
    L"sample_error",
    L"requested_relative_priority",
    L"requested_relative_priority_value",
    L"relative_priority_set_status",
    L"relative_priority_readback_value",
    L"requested_priority_boost_enabled",
    L"priority_boost_set_status",
    L"priority_boost_disabled_readback",
    L"requested_affinity_mode",
    L"requested_group_affinity_group",
    L"requested_group_affinity_mask",
    L"requested_group_affinity_processors",
    L"requested_selected_cpu_set_ids",
    L"group_affinity_set_status",
    L"selected_cpu_sets_set_status",
    L"group_affinity_readback_group",
    L"group_affinity_readback_mask",
    L"group_affinity_readback_processors",
    L"selected_cpu_set_ids_readback",
    L"requested_ideal_processor_group",
    L"requested_ideal_processor_number",
    L"ideal_processor_set_status",
    L"ideal_processor_readback_group",
    L"ideal_processor_readback_number",
    L"requested_activity_level",
    L"requested_work_percent",
    L"requested_period_ms",
    L"requested_waitable_timer_kind",
    L"requested_start_delay_ms",
    L"requested_wake_source",
    L"obtained_waitable_timer_kind",
    L"cpu_user_100ns",
    L"cpu_kernel_100ns",
    L"cpu_user_s",
    L"cpu_kernel_s",
    L"cpu_s_from_cycles",
    L"cpu_percent_one_logical_processor_last_interval",
    L"cycles_total",
    L"cycles_last_interval",
    L"work_batches",
    L"missed_periods",
    L"overruns",
    L"wake_lateness_count",
    L"wake_lateness_p50_us",
    L"wake_lateness_p99_us",
    L"wake_lateness_max_us",
    L"requested_shared_mutex",
    L"mutex_wait_count",
    L"mutex_wait_p50_us",
    L"mutex_wait_p99_us",
    L"mutex_wait_max_us",
    L"running_priority_reads",
    L"running_priority_min",
    L"running_priority_max",
    L"running_priority_levels",
    L"readback_error",
    L"warning",
    L"error",
    L"live_change_count",
};

struct PrioritySummary
{
    std::optional<uint64_t> reads;
    std::optional<uint32_t> min;
    std::optional<uint32_t> max;
    std::wstring levels;
};

PrioritySummary SummarizePriority(const std::optional<RunningPriority>& priority)
{
    PrioritySummary result;
    if (!priority)
    {
        return result;
    }
    for (uint32_t level = 0; level < priority->reads.size(); ++level)
    {
        const uint64_t reads = priority->reads[level];
        if (reads)
        {
            result.reads = result.reads.value_or(0) + reads;
            if (!result.min)
            {
                result.min = level;
            }
            result.max = level;
            result.levels += (result.levels.empty() ? L"" : L" ") + std::to_wstring(level) + L":" + std::to_wstring(reads);
        }
    }
    return result;
}

std::wstring OkText(const SettingOutcome& outcome)
{
    if (!outcome.attempted)
    {
        return L"not_attempted";
    }
    return outcome.succeeded ? L"ok" : L"failed";
}

std::wstring Ids(const std::vector<uint32_t>& ids)
{
    std::wstring text;
    for (size_t index = 0; index < ids.size(); ++index)
    {
        text += (index ? L" " : L"") + std::to_wstring(ids[index]);
    }
    return text;
}

std::wstring Seconds100ns(const std::optional<uint64_t>& value)
{
    return value ? win32ui::FormatFixed(static_cast<double>(*value) / 10'000'000.0, 6) : L"";
}

template <typename T>
std::wstring Number(const std::optional<T>& value)
{
    return value ? std::to_wstring(*value) : L"";
}

template <typename T>
void WriteOptional(win32ui::JsonWriter& writer, std::wstring_view key, const std::optional<T>& value)
{
    if (!value)
    {
        writer.Null(key);
    }
    else if constexpr (std::is_same_v<T, bool>)
    {
        writer.Bool(key, *value);
    }
    else if constexpr (std::is_signed_v<T>)
    {
        writer.Signed(key, *value);
    }
    else
    {
        writer.Unsigned(key, *value);
    }
}

void AppendLatency(std::vector<std::wstring>& row, const std::optional<LatencySummary>& latency)
{
    row.push_back(latency ? std::to_wstring(latency->count) : L"");
    const bool measured = latency && latency->count > 0;
    row.push_back(measured ? std::to_wstring(latency->p50_us) : L"");
    row.push_back(measured ? std::to_wstring(latency->p99_us) : L"");
    row.push_back(measured ? std::to_wstring(latency->max_us) : L"");
}

void WriteLatency(win32ui::JsonWriter& writer, const std::wstring& prefix, const std::optional<LatencySummary>& latency)
{
    latency ? writer.Unsigned(prefix + L"_count", latency->count) : writer.Null(prefix + L"_count");
    const bool measured = latency && latency->count > 0;
    measured ? writer.Signed(prefix + L"_p50_us", latency->p50_us) : writer.Null(prefix + L"_p50_us");
    measured ? writer.Signed(prefix + L"_p99_us", latency->p99_us) : writer.Null(prefix + L"_p99_us");
    measured ? writer.Signed(prefix + L"_max_us", latency->max_us) : writer.Null(prefix + L"_max_us");
}

void WriteError(win32ui::JsonWriter& writer, std::wstring_view key, const std::optional<platform::Error>& error);

void WriteOutcome(win32ui::JsonWriter& writer, std::wstring_view key, const SettingOutcome& outcome)
{
    writer.BeginObject(key);
    writer.Bool(L"attempted", outcome.attempted);
    writer.Bool(L"succeeded", outcome.succeeded);
    WriteError(writer, L"error", outcome.error);
    writer.End();
}

void WriteError(win32ui::JsonWriter& writer, std::wstring_view key, const std::optional<platform::Error>& error)
{
    if (!error)
    {
        writer.Null(key);
        return;
    }
    writer.BeginObject(key);
    writer.String(L"operation", error->operation);
    writer.String(L"context", error->context);
    writer.String(L"code", error->CodeText());
    writer.String(L"description", error->Describe());
    writer.End();
}

void WriteLiveChange(win32ui::JsonWriter& writer, const LiveChange& change)
{
    writer.BeginObject();
    writer.Number(L"elapsed_s", static_cast<double>(change.elapsed_us) / 1e6, 6);
    WriteOptional(writer, L"thread_index", change.thread_index);
    writer.String(L"setting", change.setting);
    writer.String(L"value", change.value);
    writer.Bool(L"succeeded", change.succeeded);
    WriteError(writer, L"error", change.error);
    writer.End();
}

}

void LiveChangeLog::Append(std::span<const LiveChange> changes)
{
    if (error)
    {
        return;
    }
    if (!file)
    {
        std::wstring folder;
        error = win32ui::TempDirectory(&folder);
        if (error)
        {
            return;
        }
        const auto path = win32ui::JoinPath(win32ui::ExtendedPath(folder.c_str()), win32ui::RandomFileSuffix(L".tmp"));
        file.reset(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        if (!file)
        {
            error = GetLastError();
            return;
        }
    }
    std::wstring block;
    for (const auto& change : changes)
    {
        win32ui::JsonWriter writer;
        WriteLiveChange(writer, change);
        block += writer.Take();
        block += L',';
    }
    const size_t bytes = block.size() * sizeof(wchar_t);
    DWORD written = 0;
    if (bytes > MAXDWORD)
    {
        error = ERROR_FILE_TOO_LARGE;
    }
    else if (!WriteFile(file.get(), block.data(), static_cast<DWORD>(bytes), &written, nullptr))
    {
        error = GetLastError();
    }
    else if (written != bytes)
    {
        error = ERROR_WRITE_FAULT;
    }
    length += block.size();
}

std::wstring BuildThreadResultsCsv(const ExportInput& input)
{
    std::wstring csv;
    for (size_t index = 0; index < std::size(kColumns); ++index)
    {
        csv += (index ? L"," : L"") + std::wstring(kColumns[index]);
    }
    csv += L"\r\n";
    if (!input.config || !input.snapshot)
    {
        return csv;
    }
    const RunConfig& config = *input.config;
    const RunSnapshot& snapshot = *input.snapshot;
    const uint32_t build = snapshot.environment ? snapshot.environment->windows_build : input.environment.windows_build;
    for (size_t index = 0; index < config.threads.size(); ++index)
    {
        const ThreadConfig& thread = config.threads[index];
        const ThreadSnapshot* observed = thread.active && index < snapshot.threads.size() && snapshot.threads[index].active ? &snapshot.threads[index] : nullptr;
        const ThreadAffinityConfig& affinity_config = thread.affinity;
        const ActivityRelevance relevance = RelevanceOf(thread.activity, thread.uses_shared_mutex);
        std::vector<std::wstring> row;
        row.push_back(snapshot.run_id);
        row.push_back(Number(snapshot.requested_duration_s));
        row.push_back(std::to_wstring(index));
        row.push_back(thread.name);
        row.push_back(thread.active ? L"true" : L"false");
        const ThreadSample* sample = observed && observed->sample ? &*observed->sample : nullptr;
        const AppliedSettings* applied = observed ? &observed->applied : nullptr;
        const wchar_t* state_name = sample && sample->thread_state ? ThreadStateName(*sample->thread_state) : nullptr;
        const wchar_t* reason_name = sample && sample->wait_reason ? WaitReasonName(*sample->wait_reason, build) : nullptr;
        row.push_back(observed && observed->thread_id ? std::to_wstring(observed->thread_id) : L"");
        row.push_back(observed ? ThreadRunStateKey(observed->state) : L"");
        row.push_back(sample ? Number(sample->thread_state) : L"");
        row.push_back(state_name ? state_name : L"");
        row.push_back(sample ? Number(sample->wait_reason) : L"");
        row.push_back(reason_name ? reason_name : L"");
        row.push_back(sample ? Number(sample->base_priority) : L"");
        row.push_back(sample ? Number(sample->current_priority) : L"");
        row.push_back(sample ? Number(sample->context_switches) : L"");
        row.push_back(sample ? (sample->previous ? L"true" : L"false") : L"");
        row.push_back(sample && sample->error ? sample->error->Describe() : L"");
        row.push_back(RelativeThreadPriorityKey(thread.scheduling.relative_priority));
        row.push_back(std::to_wstring(static_cast<int32_t>(thread.scheduling.relative_priority)));
        row.push_back(applied ? OkText(applied->relative_priority) : L"");
        row.push_back(applied ? Number(applied->relative_priority_readback) : L"");
        row.push_back(thread.scheduling.priority_boost_enabled ? L"true" : L"false");
        row.push_back(applied ? OkText(applied->priority_boost) : L"");
        row.push_back(applied && applied->priority_boost_disabled_readback ? (*applied->priority_boost_disabled_readback ? L"true" : L"false") : L"");
        row.push_back(AffinityModeKey(affinity_config.mode));
        const bool affinity = affinity_config.mode == AffinityMode::kGroupAffinity;
        row.push_back(affinity ? std::to_wstring(affinity_config.group_affinity.group) : L"");
        row.push_back(affinity ? win32ui::FormatHex(affinity_config.group_affinity.mask, 16) : L"");
        row.push_back(affinity ? platform::FormatMaskList(affinity_config.group_affinity.mask) : L"");
        row.push_back(affinity_config.mode == AffinityMode::kCpuSets ? Ids(affinity_config.selected_cpu_set_ids) : L"");
        row.push_back(applied ? OkText(applied->group_affinity) : L"");
        row.push_back(applied ? OkText(applied->selected_cpu_sets) : L"");
        const bool group_affinity_readback = applied && applied->group_affinity_readback;
        row.push_back(group_affinity_readback ? std::to_wstring(applied->group_affinity_readback->group) : L"");
        row.push_back(group_affinity_readback ? win32ui::FormatHex(applied->group_affinity_readback->mask, 16) : L"");
        row.push_back(group_affinity_readback ? platform::FormatMaskList(applied->group_affinity_readback->mask) : L"");
        row.push_back(applied && applied->selected_cpu_set_ids_readback ? Ids(*applied->selected_cpu_set_ids_readback) : L"");
        row.push_back(affinity_config.ideal_processor_enabled ? std::to_wstring(affinity_config.ideal_processor.group) : L"");
        row.push_back(affinity_config.ideal_processor_enabled ? std::to_wstring(affinity_config.ideal_processor.number) : L"");
        row.push_back(applied ? OkText(applied->ideal_processor) : L"");
        row.push_back(applied && applied->ideal_processor_readback ? std::to_wstring(applied->ideal_processor_readback->group) : L"");
        row.push_back(applied && applied->ideal_processor_readback ? std::to_wstring(applied->ideal_processor_readback->number) : L"");
        row.push_back(ActivityLevelKey(ActivityLevelOf(thread.activity)));
        row.push_back(std::to_wstring(thread.activity.work_percent));
        row.push_back(relevance.period ? std::to_wstring(thread.activity.period_ms) : L"");
        row.push_back(relevance.waitable_timer_kind ? WaitableTimerKindKey(thread.activity.waitable_timer_kind) : L"");
        row.push_back(std::to_wstring(thread.activity.start_delay_ms));
        row.push_back(relevance.wake_source ? WakeSourceKey(thread.activity.wake_source) : L"");
        row.push_back(applied && applied->obtained_waitable_timer_kind ? WaitableTimerKindKey(*applied->obtained_waitable_timer_kind) : L"");
        row.push_back(observed ? Number(observed->user_time_100ns) : L"");
        row.push_back(observed ? Number(observed->kernel_time_100ns) : L"");
        row.push_back(observed ? Seconds100ns(observed->user_time_100ns) : L"");
        row.push_back(observed ? Seconds100ns(observed->kernel_time_100ns) : L"");
        const std::optional<double> cycle_seconds = observed ? CpuSecondsFromCycles(snapshot, *observed) : std::nullopt;
        row.push_back(cycle_seconds ? win32ui::FormatFixed(*cycle_seconds, 6) : L"");
        row.push_back(observed && observed->cpu_percent_one_logical_processor ? win32ui::FormatFixed(*observed->cpu_percent_one_logical_processor, 2) : L"");
        row.push_back(observed ? Number(observed->cycles_total) : L"");
        row.push_back(observed ? Number(observed->cycles_delta) : L"");
        row.push_back(observed ? Number(observed->work_batches) : L"");
        row.push_back(observed ? Number(observed->missed_periods) : L"");
        row.push_back(observed ? Number(observed->overruns) : L"");
        AppendLatency(row, observed ? observed->wake_lateness : std::nullopt);
        row.push_back(thread.uses_shared_mutex ? L"true" : L"false");
        AppendLatency(row, observed ? observed->mutex_wait : std::nullopt);
        const auto priority = SummarizePriority(observed ? observed->running_priority : std::nullopt);
        row.push_back(Number(priority.reads));
        row.push_back(Number(priority.min));
        row.push_back(Number(priority.max));
        row.push_back(priority.levels);
        row.push_back(applied && applied->readback_error ? applied->readback_error->Describe() : L"");
        row.push_back(observed && observed->warning ? *observed->warning : L"");
        row.push_back(observed && observed->error ? observed->error->Describe() : L"");
        row.push_back(observed ? std::to_wstring(observed->live_change_count) : L"");
        for (size_t column = 0; column < row.size(); ++column)
        {
            csv += (column ? L"," : L"") + win32ui::CsvField(row[column]);
        }
        csv += L"\r\n";
    }
    return csv;
}

std::wstring BuildRunMetadataJson(const ExportInput& input)
{
    win32ui::JsonWriter writer;
    writer.BeginObject();
    writer.String(L"format", L"thread-sim.run-metadata");
    writer.String(L"app_version", input.app_version);
    writer.BeginArray(L"live_changes");
    if (input.snapshot && input.snapshot->live_changes)
    {
        for (const auto& change : *input.snapshot->live_changes)
        {
            WriteLiveChange(writer, change);
        }
    }
    writer.End();
    if (input.snapshot)
    {
        const RunSnapshot& snapshot = *input.snapshot;
        const uint32_t build = snapshot.environment ? snapshot.environment->windows_build : input.environment.windows_build;
        snapshot.coordinator_time_critical ? writer.String(L"coordinator_thread_priority", L"time_critical") : writer.Null(L"coordinator_thread_priority");
        writer.String(L"run_id", snapshot.run_id);
        writer.String(L"state", RunStateKey(snapshot.state));
        writer.String(L"started_utc", snapshot.started_utc);
        writer.String(L"ended_utc", snapshot.ended_utc);
        writer.Number(L"elapsed_s", static_cast<double>(snapshot.elapsed_us) / 1e6, 6);
        WriteOptional(writer, L"requested_duration_s", snapshot.requested_duration_s);
        writer.Unsigned(L"requested_sample_interval_ms", snapshot.sample_interval_ms);
        WriteOptional(writer, L"last_sample_interval_us", snapshot.last_sample_interval_us);
        writer.Signed(L"qpc_frequency_hz", snapshot.qpc_frequency);
        if (snapshot.cycle_counter_hz)
        {
            writer.Number(L"cycle_counter_hz", *snapshot.cycle_counter_hz, 0);
        }
        writer.Signed(L"origin_qpc", snapshot.origin_qpc);
        writer.Signed(L"end_qpc", snapshot.end_qpc);
        writer.String(L"clock_note", L"QPC origin is the start gate release. Elapsed times are relative to it. UTC timestamps are wall clock correlation only.");
        writer.String(L"cpu_note", L"CPU percent is the cycle share of all processors in the last interval, 100 is one busy logical processor. cpu_s_from_cycles is an estimate, cycles divided by cycle_counter_hz.");
        WriteError(writer, L"failure", snapshot.failure);
        writer.BeginArray(L"threads");
        for (const auto& thread : snapshot.threads)
        {
            writer.BeginObject();
            writer.Unsigned(L"thread_index", thread.index);
            writer.Bool(L"active", thread.active);
            writer.Unsigned(L"live_change_count", thread.live_change_count);
            thread.thread_id ? writer.Unsigned(L"thread_id", thread.thread_id) : writer.Null(L"thread_id");
            writer.String(L"final_thread_state", ThreadRunStateKey(thread.state));
            if (thread.sample)
            {
                const ThreadSample& sample = *thread.sample;
                writer.BeginObject(L"sample");
                writer.Signed(L"sample_qpc", sample.sample_qpc);
                WriteOptional(writer, L"thread_state", sample.thread_state);
                const wchar_t* state_name = sample.thread_state ? ThreadStateName(*sample.thread_state) : nullptr;
                state_name ? writer.String(L"thread_state_name", state_name) : writer.Null(L"thread_state_name");
                WriteOptional(writer, L"wait_reason", sample.wait_reason);
                const wchar_t* reason_name = sample.wait_reason ? WaitReasonName(*sample.wait_reason, build) : nullptr;
                reason_name ? writer.String(L"wait_reason_name", reason_name) : writer.Null(L"wait_reason_name");
                WriteOptional(writer, L"base_priority", sample.base_priority);
                WriteOptional(writer, L"current_priority", sample.current_priority);
                WriteOptional(writer, L"context_switches", sample.context_switches);
                writer.Bool(L"previous", sample.previous);
                WriteError(writer, L"error", sample.error);
                writer.End();
            }
            else
            {
                writer.Null(L"sample");
            }
            writer.BeginObject(L"readback");
            WriteOptional(writer, L"relative_priority_value", thread.applied.relative_priority_readback);
            WriteOptional(writer, L"priority_boost_disabled", thread.applied.priority_boost_disabled_readback);
            if (thread.applied.group_affinity_readback)
            {
                writer.Unsigned(L"group_affinity_group", thread.applied.group_affinity_readback->group);
                writer.String(L"group_affinity_mask", win32ui::FormatHex(thread.applied.group_affinity_readback->mask, 16));
            }
            if (thread.applied.selected_cpu_set_ids_readback)
            {
                writer.BeginArray(L"selected_cpu_set_ids");
                for (uint32_t id : *thread.applied.selected_cpu_set_ids_readback)
                {
                    writer.Unsigned({}, id);
                }
                writer.End();
            }
            if (thread.applied.ideal_processor_readback)
            {
                writer.Unsigned(L"ideal_processor_group", thread.applied.ideal_processor_readback->group);
                writer.Unsigned(L"ideal_processor_number", thread.applied.ideal_processor_readback->number);
            }
            writer.End();
            WriteOptional(writer, L"cpu_user_100ns", thread.user_time_100ns);
            WriteOptional(writer, L"cpu_kernel_100ns", thread.kernel_time_100ns);
            thread.cpu_percent_one_logical_processor ? writer.Number(L"cpu_percent_one_logical_processor_last_interval", *thread.cpu_percent_one_logical_processor, 2) : writer.Null(L"cpu_percent_one_logical_processor_last_interval");
            WriteOptional(writer, L"cycles_total", thread.cycles_total);
            WriteOptional(writer, L"cycles_delta", thread.cycles_delta);
            WriteOptional(writer, L"work_batches", thread.work_batches);
            WriteOptional(writer, L"missed_periods", thread.missed_periods);
            WriteOptional(writer, L"overruns", thread.overruns);
            WriteLatency(writer, L"wake_lateness", thread.wake_lateness);
            const bool configured = input.config && thread.index < input.config->threads.size();
            const auto shared_mutex = configured ? std::optional(input.config->threads[thread.index].uses_shared_mutex) : std::nullopt;
            WriteOptional(writer, L"requested_shared_mutex", shared_mutex);
            WriteLatency(writer, L"mutex_wait", thread.mutex_wait);
            const auto priority = SummarizePriority(thread.running_priority);
            WriteOptional(writer, L"running_priority_reads", priority.reads);
            WriteOptional(writer, L"running_priority_min", priority.min);
            WriteOptional(writer, L"running_priority_max", priority.max);
            priority.reads ? writer.String(L"running_priority_levels", priority.levels) : writer.Null(L"running_priority_levels");
            writer.BeginObject(L"applied");
            WriteOutcome(writer, L"relative_priority", thread.applied.relative_priority);
            WriteOutcome(writer, L"priority_boost", thread.applied.priority_boost);
            WriteOutcome(writer, L"group_affinity", thread.applied.group_affinity);
            WriteOutcome(writer, L"selected_cpu_sets", thread.applied.selected_cpu_sets);
            WriteOutcome(writer, L"ideal_processor", thread.applied.ideal_processor);
            WriteOutcome(writer, L"waitable_timer", thread.applied.waitable_timer);
            writer.End();
            thread.applied.obtained_waitable_timer_kind ? writer.String(L"obtained_waitable_timer_kind", WaitableTimerKindKey(*thread.applied.obtained_waitable_timer_kind)) : writer.Null(L"obtained_waitable_timer_kind");
            WriteError(writer, L"readback_error", thread.applied.readback_error);
            thread.warning ? writer.String(L"warning", *thread.warning) : writer.Null(L"warning");
            WriteError(writer, L"error", thread.error);
            writer.End();
        }
        writer.End();
        writer.BeginArray(L"notices");
        for (const auto& notice : snapshot.notices)
        {
            writer.String({}, notice);
        }
        writer.End();
        if (snapshot.process)
        {
            writer.BeginObject(L"process");
            const auto& process = *snapshot.process;
            process.cpu_percent_one_logical_processor ? writer.Number(L"cpu_percent_one_logical_processor", *process.cpu_percent_one_logical_processor, 2) : writer.Null(L"cpu_percent_one_logical_processor");
            WriteOptional(writer, L"thread_count", process.thread_count);
            WriteOptional(writer, L"base_priority", process.base_priority);
            writer.End();
        }
        else
        {
            writer.Null(L"process");
        }
    }

    const platform::Environment& environment = input.snapshot && input.snapshot->environment ? *input.snapshot->environment : input.environment;
    const platform::Topology* run_topology = input.snapshot && input.snapshot->topology ? input.snapshot->topology.get() : input.topology;
    writer.BeginObject(L"environment");
    writer.String(L"windows_version", environment.windows_version);
    writer.Unsigned(L"windows_build", environment.windows_build);
    writer.String(L"windows_display_version", environment.windows_display);
    writer.String(L"architecture", environment.architecture);
    writer.String(L"processor_name", environment.processor_name);
    writer.Unsigned(L"process_id", environment.process_id);
    writer.String(L"process_priority_class", environment.priority_class ? platform::PriorityClassKey(*environment.priority_class) : L"unknown");
    WriteOptional(writer, L"on_ac_power", environment.on_ac_power);
    WriteOptional(writer, L"hypervisor_present_cpuid", environment.hypervisor_present_cpuid);
    writer.String(L"hypervisor_note", L"CPUID hypervisor-present bit, also set on bare metal when virtualization-based security is enabled.");
    if (environment.process_affinity_mask && environment.system_affinity_mask)
    {
        writer.String(L"process_affinity_primary_group", platform::FormatMaskList(*environment.process_affinity_mask));
        writer.String(L"system_affinity_primary_group", platform::FormatMaskList(*environment.system_affinity_mask));
    }
    environment.process_group_count ? writer.Unsigned(L"process_group_count", *environment.process_group_count) : writer.Null(L"process_group_count");
    writer.String(L"computer_name_hash", environment.computer_name_hash);
    writer.End();
    if (run_topology)
    {
        const platform::Topology& topology = *run_topology;
        writer.BeginObject(L"topology");
        writer.String(L"source", topology.source_label);
        writer.BeginArray(L"groups");
        for (const auto& group : topology.groups)
        {
            writer.BeginObject();
            writer.Unsigned(L"group", group.index);
            writer.Unsigned(L"active_processor_count", group.active_processor_count);
            writer.Unsigned(L"maximum_processor_count", group.maximum_processor_count);
            writer.String(L"active_processor_list", platform::FormatMaskList(group.active_processor_mask));
            writer.End();
        }
        writer.End();
        writer.BeginArray(L"logical_processors");
        for (const auto& processor : topology.processors)
        {
            writer.BeginObject();
            writer.Unsigned(L"group", processor.id.group);
            writer.Unsigned(L"number", processor.id.number);
            processor.core_record_index == platform::kUnknownIndex ? writer.Null(L"core_record_index") : writer.Unsigned(L"core_record_index", processor.core_record_index);
            processor.l3_cache_record_index == platform::kUnknownIndex ? writer.Null(L"l3_cache_record_index") : writer.Unsigned(L"l3_cache_record_index", processor.l3_cache_record_index);
            processor.numa_node_number == platform::kUnknownIndex ? writer.Null(L"numa_node_number") : writer.Unsigned(L"numa_node_number", processor.numa_node_number);
            WriteOptional(writer, L"cpu_set_id", processor.cpu_set_id);
            writer.End();
        }
        writer.End();
        writer.Bool(L"cpu_sets_known", topology.cpu_sets_known);
        writer.BeginArray(L"process_default_cpu_set_ids");
        for (uint32_t id : topology.process_default_cpu_set_ids)
        {
            writer.Unsigned({}, id);
        }
        writer.End();
        writer.Bool(L"process_default_cpu_set_ids_known", topology.process_default_cpu_set_ids_known);
        writer.End();
    }
    if (input.config && run_topology)
    {
        WriteRunConfigObject(writer, L"configuration", *input.config, *run_topology);
    }
    writer.End();
    std::wstring json = writer.Take();
    if (input.snapshot && input.snapshot->older_changes)
    {
        const auto& log = *input.snapshot->older_changes;
        if (log.error)
        {
            SetLastError(log.error);
            return {};
        }
        // each saved block ends with a comma, the recent entries always follow
        const size_t start = json.find(L'[', json.find(L"\"live_changes\"")) + 1;
        json.insert(start, log.length, L' ');
        auto bytes = std::as_writable_bytes(std::span(json).subspan(start, log.length));
        OVERLAPPED offset{};
        while (!bytes.empty())
        {
            DWORD read = 0;
            if (!ReadFile(log.file.get(), bytes.data(), static_cast<DWORD>(std::min<size_t>(bytes.size(), MAXDWORD)), &read, &offset))
            {
                return {};
            }
            if (!read)
            {
                SetLastError(ERROR_HANDLE_EOF);
                return {};
            }
            bytes = bytes.subspan(read);
            const uint64_t position = log.length * sizeof(wchar_t) - bytes.size();
            offset.Offset = static_cast<DWORD>(position);
            offset.OffsetHigh = static_cast<DWORD>(position >> 32);
        }
    }
    return json;
}

platform::Result<std::optional<platform::Error>> ExportResults(const std::wstring& base_path, const ExportInput& input)
{
    const std::wstring csv_path = win32ui::ExtendedPath((base_path + L".csv").c_str());
    const std::wstring json_path = win32ui::ExtendedPath((base_path + L".json").c_str());
    const std::wstring lock_path = win32ui::ExtendedPath((base_path + L".lck").c_str());
    win32ui::UniqueFile lock(CreateFileW(lock_path.c_str(), DELETE, 0, nullptr, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (!lock)
    {
        return platform::LastWin32Error(L"Lock results").WithContext(lock_path);
    }
    const DWORD attributes = GetFileAttributesW(csv_path.c_str());
    const bool replace = attributes != INVALID_FILE_ATTRIBUTES;
    if (!replace && GetLastError() != ERROR_FILE_NOT_FOUND)
    {
        return platform::LastWin32Error(L"Write file").WithContext(csv_path);
    }
    if (replace && (attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        return platform::Win32Error(ERROR_ACCESS_DENIED, L"Write file").WithContext(csv_path);
    }
    if (replace && !input.replace_csv)
    {
        return platform::Win32Error(ERROR_FILE_EXISTS, L"Write file").WithContext(csv_path);
    }
    const std::wstring metadata = BuildRunMetadataJson(input);
    if (metadata.empty())
    {
        return platform::LastWin32Error(L"Read live changes");
    }
    const std::wstring folder = win32ui::ParentDirectory(csv_path);
    const std::wstring staged = win32ui::JoinPath(folder, win32ui::RandomFileSuffix(L".tmp"));
    const std::wstring aside = win32ui::JoinPath(folder, win32ui::RandomFileSuffix(L".bak"));
    platform::Status status = platform::WriteUtf8FileAtomic(staged, BuildThreadResultsCsv(input), true);
    if (!status)
    {
        return status.error();
    }
    const auto cleanup_failed = [&](std::wstring_view operation, const std::wstring& path) {
        const platform::Error cleanup = platform::LastWin32Error(operation).WithContext(path);
        platform::Error error = status.error();
        error.detail += (error.detail.empty() ? L"" : L"\n") + cleanup.Describe();
        status = std::move(error);
    };
    win32ui::UniqueFile csv(CreateFileW(staged.c_str(), DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    const auto rename_csv = [&](const std::wstring& path) {
        const DWORD bytes = static_cast<DWORD>(path.size() * sizeof(wchar_t));
        std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO) + bytes);
        auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        info->FileNameLength = bytes;
        std::memcpy(info->FileName, path.data(), bytes);
        return SetFileInformationByHandle(csv.get(), FileRenameInfo, info, static_cast<DWORD>(buffer.size()));
    };
    bool backed_up = false;
    if (!csv)
    {
        status = platform::LastWin32Error(L"Open temporary CSV").WithContext(staged);
    }
    else if (replace && !MoveFileExW(csv_path.c_str(), aside.c_str(), 0))
    {
        status = platform::LastWin32Error(L"Write file").WithContext(csv_path);
    }
    else
    {
        backed_up = replace;
        if (!rename_csv(csv_path))
        {
            status = platform::LastWin32Error(L"Write file").WithContext(csv_path);
        }
    }
    if (status)
    {
        const std::wstring target = input.replace_json ? json_path : win32ui::JoinPath(folder, win32ui::RandomFileSuffix(L".tmp"));
        status = platform::WriteUtf8FileAtomic(target, metadata);
        if (status && !input.replace_json && !MoveFileExW(target.c_str(), json_path.c_str(), MOVEFILE_WRITE_THROUGH))
        {
            status = platform::LastWin32Error(L"Write file").WithContext(json_path);
            if (!DeleteFileW(target.c_str()))
            {
                cleanup_failed(L"Delete the temporary JSON", target);
            }
        }
        if (status)
        {
            if (backed_up && !DeleteFileW(aside.c_str()))
            {
                return std::optional(platform::LastWin32Error(L"Delete the previous CSV").WithContext(aside));
            }
            return std::optional<platform::Error>();
        }
        // a reader sharing delete can keep the name occupied until its handle closes
        if (!rename_csv(staged))
        {
            cleanup_failed(backed_up ? L"Restore the previous CSV" : L"Remove the new CSV", backed_up ? aside : csv_path);
            return status.error();
        }
    }
    if (backed_up && !MoveFileExW(aside.c_str(), csv_path.c_str(), 0))
    {
        cleanup_failed(L"Restore the previous CSV", aside);
    }
    FILE_DISPOSITION_INFO dispose{TRUE};
    const BOOL deleted = csv ? SetFileInformationByHandle(csv.get(), FileDispositionInfo, &dispose, sizeof(dispose)) : DeleteFileW(staged.c_str());
    if (!deleted)
    {
        cleanup_failed(L"Delete the temporary CSV", staged);
    }
    return status.error();
}

}
