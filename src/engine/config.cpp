// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/config.h"

#include <algorithm>

namespace thread_sim::engine
{

constexpr uint32_t kActivityLevelWork[] = {25, 50, 75, 100};

ActivityLevel ActivityLevelOf(const ActivityConfig& activity)
{
    const auto* level = std::ranges::find(kActivityLevelWork, activity.work_percent);
    return level == std::end(kActivityLevelWork) ? ActivityLevel::kCustom : static_cast<ActivityLevel>(level - std::begin(kActivityLevelWork));
}

uint32_t ActivityLevelWork(ActivityLevel value)
{
    const size_t index = static_cast<size_t>(value);
    return index < std::size(kActivityLevelWork) ? kActivityLevelWork[index] : 0;
}

ThreadConfig MakeDefaultThread(size_t index)
{
    ThreadConfig thread;
    thread.name = L"Thread " + std::to_wstring(index + 1);
    return thread;
}

RunConfig MakeDefaultRun()
{
    RunConfig run;
    for (size_t index = 0; index < 2; ++index)
    {
        run.threads.push_back(MakeDefaultThread(index));
    }
    return run;
}

std::wstring NextThreadName(const RunConfig& run)
{
    for (size_t candidate = run.threads.size() + 1;; ++candidate)
    {
        std::wstring name = L"Thread " + std::to_wstring(candidate);
        if (std::ranges::find(run.threads, name, &ThreadConfig::name) == run.threads.end())
        {
            return name;
        }
    }
}

} // namespace thread_sim::engine
