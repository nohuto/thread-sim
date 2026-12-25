// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/error.h"

#if defined(THREAD_SIM_DEV)
#include <functional>
#endif
#include <optional>
#include <string>

namespace thread_sim::engine
{

struct RunConfig;
struct RunSnapshot;

struct ExportInput
{
    const RunConfig* config = nullptr;
    const RunSnapshot* snapshot = nullptr;
    std::wstring app_version;
    bool replace_csv = true;
    bool replace_json = true;
#if defined(THREAD_SIM_DEV)
    std::function<void(const std::wstring&)> before_csv_rename;
#endif
};

std::wstring BuildThreadResultsCsv(const ExportInput& input);
std::wstring BuildRunMetadataJson(const ExportInput& input);

// on success, the error of a previous CSV that could not be deleted
platform::Result<std::optional<platform::Error>> ExportResults(const std::wstring& base_path, const ExportInput& input);

} // namespace thread_sim::engine
