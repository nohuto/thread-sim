// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "platform/environment.h"

#include "platform/text.h"

#include <win32ui/system/process_token.h>
#include <win32ui/system/registry_value.h>
#include <win32ui/system/strings.h>
#include <win32ui/system_api.h>

#include <intrin.h>

#include <algorithm>
#include <cstdio>

namespace thread_sim::platform
{

namespace
{

std::wstring RegistryString(HKEY root, const wchar_t* path, const wchar_t* name)
{
    std::wstring value;
    win32ui::ReadRegistryString(root, path, name, &value);
    return win32ui::TrimWhitespace(value);
}

const PriorityClassInfo* FindPriorityClass(uint32_t priority_class)
{
    const auto* name = std::ranges::find(kPriorityClasses, priority_class, &PriorityClassInfo::value);
    return name != std::end(kPriorityClasses) ? name : nullptr;
}

} // namespace

Environment QueryEnvironment()
{
    Environment environment;
    const auto& version = win32ui::OsVersion();
    if (version.dwMajorVersion != 0)
    {
        DWORD ubr = 0;
        wchar_t buffer[64] = {};
        if (win32ui::ReadRegistryDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", &ubr) == ERROR_SUCCESS)
        {
            swprintf_s(buffer, L"%lu.%lu.%lu.%lu", version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber, ubr);
        }
        else
        {
            swprintf_s(buffer, L"%lu.%lu.%lu", version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
        }
        environment.windows_version = buffer;
        environment.windows_build = version.dwBuildNumber;
    }
    environment.windows_display = RegistryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion");
    environment.processor_name = RegistryString(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");

    SYSTEM_INFO info = {};
    GetNativeSystemInfo(&info);
    switch (info.wProcessorArchitecture)
    {
    case PROCESSOR_ARCHITECTURE_AMD64:
        environment.architecture = L"x64";
        break;
    case PROCESSOR_ARCHITECTURE_ARM64:
        environment.architecture = L"arm64";
        break;
    default:
        environment.architecture = L"other";
        break;
    }

    environment.process_id = GetCurrentProcessId();
    const DWORD priority_class = GetPriorityClass(GetCurrentProcess());
    if (priority_class != 0)
    {
        environment.priority_class = priority_class;
    }
    SYSTEM_POWER_STATUS power = {};
    if (GetSystemPowerStatus(&power) && power.ACLineStatus != 255)
    {
        environment.on_ac_power = power.ACLineStatus == 1;
    }
    DWORD_PTR process_mask = 0;
    DWORD_PTR system_mask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask))
    {
        environment.process_affinity_mask = process_mask;
        environment.system_affinity_mask = system_mask;
    }
    USHORT groups[64] = {};
    USHORT group_count = static_cast<USHORT>(std::size(groups));
    if (GetProcessGroupAffinity(GetCurrentProcess(), &group_count, groups))
    {
        environment.process_group_count = group_count;
    }
    int registers[4] = {};
    __cpuid(registers, 1);
    environment.hypervisor_present_cpuid = (static_cast<unsigned>(registers[2]) & (1u << 31)) != 0;

    if (const std::wstring& name = win32ui::ComputerName(); !name.empty())
    {
        uint64_t hash = kHashBasis;
        for (const wchar_t character : name)
        {
            hash = HashStep(hash, static_cast<uint16_t>(character));
        }
        environment.computer_name_hash = win32ui::FormatHex(hash, 16);
    }
    return environment;
}

const wchar_t* PriorityClassKey(uint32_t priority_class)
{
    const auto* name = FindPriorityClass(priority_class);
    return name ? name->key : L"unknown";
}

std::wstring PriorityClassLabel(uint32_t priority_class)
{
    const auto* name = FindPriorityClass(priority_class);
    if (name)
    {
        return name->label;
    }
    return priority_class ? L"Class " + std::to_wstring(priority_class) : L"Unknown";
}

} // namespace thread_sim::platform
