// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>

namespace thread_sim::platform
{

struct Environment
{
    std::wstring windows_version;
    std::wstring windows_display;
    uint32_t windows_build = 0;
    std::wstring architecture;
    std::wstring processor_name;
    uint32_t process_id = 0;
    std::optional<uint32_t> priority_class;
    std::optional<bool> on_ac_power;
    std::optional<bool> hypervisor_present_cpuid; // CPUID hypervisor present bit, also set under VBS
    std::optional<uint64_t> process_affinity_mask;
    std::optional<uint64_t> system_affinity_mask;
    std::optional<uint16_t> process_group_count;
    std::wstring computer_name_hash;
};

struct PriorityClassInfo
{
    DWORD value;
    const wchar_t* key;
    const wchar_t* label;
};

inline constexpr PriorityClassInfo kPriorityClasses[] = {
    {IDLE_PRIORITY_CLASS, L"idle", L"Idle"},
    {BELOW_NORMAL_PRIORITY_CLASS, L"below_normal", L"Below normal"},
    {NORMAL_PRIORITY_CLASS, L"normal", L"Normal"},
    {ABOVE_NORMAL_PRIORITY_CLASS, L"above_normal", L"Above normal"},
    {HIGH_PRIORITY_CLASS, L"high", L"High"},
    {REALTIME_PRIORITY_CLASS, L"realtime", L"Realtime"},
};

Environment QueryEnvironment();
const wchar_t* PriorityClassKey(uint32_t priority_class);
std::wstring PriorityClassLabel(uint32_t priority_class);

} // namespace thread_sim::platform
