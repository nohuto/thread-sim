// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/environment.h"
#include "platform/error.h"

#include <win32ui/handle_owner.h>

#include <optional>
#include <span>
#include <string>

namespace thread_sim::platform
{
struct Topology;
}

namespace thread_sim::engine
{

struct LiveChange;
struct RunConfig;
struct RunSnapshot;

struct LiveChangeLog
{
    win32ui::UniqueFile file;
    DWORD error = ERROR_SUCCESS;
    size_t length = 0;

    void Append(std::span<const LiveChange> changes);
};

struct ExportInput
{
    const RunConfig* config = nullptr;
    const RunSnapshot* snapshot = nullptr;
    const platform::Topology* topology = nullptr;
    platform::Environment environment;
    std::wstring app_version;
    bool replace_csv = true;
    bool replace_json = true;
};

std::wstring BuildThreadResultsCsv(const ExportInput& input);
std::wstring BuildRunMetadataJson(const ExportInput& input);

// on success, the error of a previous CSV that could not be deleted
platform::Result<std::optional<platform::Error>> ExportResults(const std::wstring& base_path, const ExportInput& input);

}
