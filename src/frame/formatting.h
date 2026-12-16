// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/config.h"
#include "engine/snapshot.h"

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace thread_sim::frame
{

std::wstring ThreadStateText(const engine::ThreadSnapshot& thread, uint32_t windows_build);
std::wstring DescribeActivity(const engine::ActivityConfig& activity, bool uses_shared_mutex);
std::wstring DescribeDuration(uint32_t seconds);
inline std::wstring DescribeDuration(std::optional<uint32_t> seconds)
{
    return seconds ? DescribeDuration(*seconds) : L"Unlimited";
}

std::wstring DescribeInterval(uint32_t milliseconds);
std::wstring DescribeCpuSetIds(const std::vector<uint32_t>& ids);
std::wstring DescribeSampleValue(const engine::ThreadSample& sample, int64_t value);
std::wstring DescribeAffinityReadback(const platform::GroupAffinity& affinity);
std::optional<uint32_t> ParseClamped(std::wstring_view text, uint32_t minimum, uint32_t maximum);

}
