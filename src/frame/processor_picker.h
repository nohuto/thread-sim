// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/topology.h"

#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace thread_sim::frame
{

enum class PickerMode
{
    kGroupAffinity,
    kCpuSets,
    kSingleProcessor,
    kBrowse,
};

struct PickerSelection
{
    uint16_t group = 0;
    uint64_t mask = 0;
    std::vector<uint32_t> selected_cpu_set_ids;
    platform::ProcessorNumber processor;
    bool has_processor = true;
};

struct PickerOptions
{
    PickerMode mode = PickerMode::kBrowse;
    std::wstring title;
    std::function<bool(platform::ProcessorNumber)> include_processor;
    bool has_ideal = false;
    // while true, OK validates the selection and the single processor cannot be cleared
    std::function<bool()> run_live;
    std::function<std::vector<std::wstring>(const PickerSelection&)> validate;
};

std::optional<PickerSelection> ShowProcessorPicker(HWND owner, const PickerOptions& options, const platform::Topology& topology, const PickerSelection& initial);
#if defined(THREAD_SIM_DEV)
void SetDevProcessorGroups(uint16_t count);
#endif

} // namespace thread_sim::frame
