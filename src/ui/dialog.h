// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <windows.h>

#include <string_view>

namespace thread_sim::platform
{
struct Error;
}

namespace thread_sim::ui
{

void ShowError(HWND owner, std::wstring_view title, std::wstring_view summary, const platform::Error& error);

}
