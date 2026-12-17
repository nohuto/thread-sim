// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/error.h"

#include <win32ui/dialog/dialog_window.h>
#include <win32ui/dialog/message_dialog.h>

#include <windows.h>
#include <commctrl.h>

#include <string>
#include <string_view>
#include <vector>

namespace thread_sim::ui
{

void ShowError(HWND owner, std::wstring_view title, std::wstring_view summary, const platform::Error& error);

}
