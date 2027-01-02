// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/formatting.h"

#include "engine/config.h"
#include "engine/snapshot.h"
#include "engine/validation.h"
#include "platform/error.h"
#include "platform/topology.h"

#include <win32ui/system/strings.h>

#include <algorithm>

namespace thread_sim::frame
{

std::wstring ThreadStateText(const engine::ThreadSnapshot& thread)
{
    if (!thread.active)
    {
        return L"Inactive";
    }
    switch (thread.state)
    {
    case engine::ThreadRunState::kPending:
    case engine::ThreadRunState::kStopped:
    case engine::ThreadRunState::kFailed:
        return engine::ThreadRunStateLabel(thread.state);
    default:
        return thread.sample && !thread.sample->previous && !thread.sample->error ? engine::DescribeThreadState(*thread.sample) : engine::ThreadRunStateLabel(thread.state);
    }
}

std::wstring DescribeStatusError(std::wstring text, const platform::Error& error)
{
    const auto code = error.CodeText();
    if (!code.empty())
    {
        text += L" (" + code + L")";
    }
    return text;
}

std::wstring DescribeActivity(const engine::ActivityConfig& activity, bool uses_shared_mutex)
{
    std::wstring text = engine::LabelOf(engine::kActivityLevelNames, engine::ActivityLevelOf(activity));
    const engine::ActivityRelevance relevance = engine::RelevanceOf(activity, uses_shared_mutex);
    if (relevance.period)
    {
        text += L", " + std::to_wstring(activity.work_percent) + L" % of " + std::to_wstring(activity.period_ms) + L" ms";
    }
    if (relevance.wake_source && activity.wake_source != engine::WakeSource::kTimer)
    {
        text += activity.wake_source == engine::WakeSource::kEvent ? L", event wake" : L", window message wake";
    }
    if (activity.start_delay_ms > 0)
    {
        text += L", starts after " + std::to_wstring(activity.start_delay_ms) + L" ms";
    }
    return text;
}

std::wstring DescribeDuration(uint32_t seconds)
{
    if (seconds > 0 && seconds % 3600 == 0)
    {
        return std::to_wstring(seconds / 3600) + L" h";
    }
    if (seconds > 0 && seconds % 60 == 0)
    {
        return std::to_wstring(seconds / 60) + L" min";
    }
    return std::to_wstring(seconds) + L" s";
}

std::wstring DescribeInterval(uint32_t milliseconds)
{
    if (milliseconds > 0 && milliseconds % 1000 == 0)
    {
        return std::to_wstring(milliseconds / 1000) + L" s";
    }
    return std::to_wstring(milliseconds) + L" ms";
}

std::wstring DescribeRange(uint32_t minimum, uint32_t maximum, std::wstring_view unit)
{
    return std::to_wstring(minimum).append(L" to ").append(std::to_wstring(maximum)).append(L" ").append(unit);
}

std::wstring DescribeCpuSetIds(const std::vector<uint32_t>& ids)
{
    std::wstring text;
    for (size_t index = 0; index < ids.size(); ++index)
    {
        text += (index ? L", " : L"") + win32ui::FormatHex(ids[index]);
    }
    return text;
}

std::wstring DescribeSampleValue(const engine::ThreadSample& sample, int64_t value)
{
    return std::to_wstring(value) + (sample.previous ? L" (last)" : L"");
}

// GetThreadGroupAffinity reports only the primary group, on Windows 11 the thread can run in other groups too
std::wstring DescribeAffinityReadback(const platform::GroupAffinity& affinity)
{
    return L"Primary group " + std::to_wstring(affinity.group) + L", mask " + win32ui::FormatHex(affinity.mask, 16);
}

std::optional<uint32_t> ParseClamped(std::wstring_view text, uint32_t minimum, uint32_t maximum)
{
    if (const auto parsed = win32ui::ParseUnsigned(text))
    {
        return static_cast<uint32_t>(std::clamp<uint64_t>(*parsed, minimum, maximum));
    }
    const std::wstring_view digits = win32ui::TrimView(text);
    if (!digits.empty() && std::ranges::all_of(digits, [](wchar_t digit) { return win32ui::ParseUnsigned(std::wstring_view(&digit, 1)).has_value(); }))
    {
        return maximum;
    }
    return std::nullopt;
}

} // namespace thread_sim::frame
