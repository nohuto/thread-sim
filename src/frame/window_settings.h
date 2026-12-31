// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/error.h"

#include <win32ui/theme/palette.h>

#include <optional>
#include <string>
#include <vector>

namespace thread_sim::frame
{

inline constexpr wchar_t kSettingsFile[] = L"settings.json";

inline constexpr int kMaxFontSize = 72;

struct UiSettings
{
    win32ui::ThemeMode theme = win32ui::ThemeMode::kSystem;
    std::wstring theme_preset;
    std::optional<LOGFONTW> font;
    bool has_window = false;
    RECT window = {};
    UINT window_dpi = 96;
    bool maximized = false;
    std::vector<int> column_widths_dip;
    std::wstring last_directory;
    bool show_all_threads = true;
    bool show_grid_lines = false;
    bool show_toolbar = true;
    bool show_status_bar = true;
    bool auto_check_updates = false;
    // only counts in the settings file next to the exe
    bool data_next_to_exe = true;
};

platform::Result<UiSettings> LoadUiSettings(const std::wstring& path);
platform::Status SaveUiSettings(const std::wstring& path, const UiSettings& settings);
std::wstring FindDataDirectory(const std::wstring& portable);
platform::Status SaveDataChoice(const std::wstring& portable, bool next_to_exe);

} // namespace thread_sim::frame
