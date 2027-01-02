// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace thread_sim::engine
{
struct ActivityConfig;
struct ThreadSample;
struct ThreadSnapshot;
} // namespace thread_sim::engine

namespace thread_sim::platform
{
struct Error;
struct GroupAffinity;
} // namespace thread_sim::platform

namespace thread_sim::frame
{

std::wstring ThreadStateText(const engine::ThreadSnapshot& thread);
std::wstring DescribeStatusError(std::wstring text, const platform::Error& error);
std::wstring DescribeActivity(const engine::ActivityConfig& activity, bool uses_shared_mutex);
std::wstring DescribeDuration(uint32_t seconds);
std::wstring DescribeInterval(uint32_t milliseconds);
std::wstring DescribeRange(uint32_t minimum, uint32_t maximum, std::wstring_view unit);
std::wstring DescribeCpuSetIds(const std::vector<uint32_t>& ids);
std::wstring DescribeSampleValue(const engine::ThreadSample& sample, int64_t value);
std::wstring DescribeAffinityReadback(const platform::GroupAffinity& affinity);
std::optional<uint32_t> ParseClamped(std::wstring_view text, uint32_t minimum, uint32_t maximum);

} // namespace thread_sim::frame
