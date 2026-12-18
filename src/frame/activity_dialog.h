// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/validation.h"

#include <windows.h>

#include <cstdint>
#include <vector>

namespace thread_sim::engine
{
struct RunConfig;
}

namespace thread_sim::frame
{

bool ShowActivityDialog(HWND owner, engine::RunConfig* config, const std::vector<uint32_t>& threads, int focused, engine::Field focus);

}
