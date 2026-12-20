// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <win32ui/theme/theme_presets.h>

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace thread_sim::frame
{

inline constexpr wchar_t kPresetFile[] = L"theme_presets.rktheme";

class ThemePresets
{
  public:
    explicit ThemePresets(std::wstring_view data_dir);
    void Load(HWND owner, std::wstring* active_name);
    void ShowProblems(HWND owner);
    bool Replace(HWND owner, const std::vector<win32ui::ThemePreset>& presets);

    const std::vector<win32ui::ThemePreset>& list() const noexcept
    {
        return theme_presets_;
    }

  private:
    bool Save(HWND owner, const std::vector<win32ui::ThemePreset>& presets);

    std::wstring path_;
    std::vector<win32ui::ThemePreset> theme_presets_;
    std::optional<win32ui::ThemePresetResult> presets_problem_;
    std::optional<win32ui::ThemePresetResult> presets_save_problem_;
};

} // namespace thread_sim::frame
