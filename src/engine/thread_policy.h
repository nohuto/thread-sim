// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/snapshot.h"

#include <string_view>

namespace thread_sim::engine
{

enum class PolicySetting
{
    kGroupAffinity,
    kSelectedCpuSets,
    kIdealProcessor,
    kRelativePriority,
    kPriorityBoost,
};

void ReadThreadPolicy(HANDLE handle, AppliedSettings& applied);

std::wstring ThreadContext(size_t index, const ThreadConfig& thread);
platform::Status ApplyThreadPolicy(HANDLE handle, const ThreadConfig& thread, std::wstring_view context, AppliedSettings& applied, std::optional<PolicySetting> force_failure, std::optional<platform::Error>* first_error);

}
