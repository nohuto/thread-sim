// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <win32ui/theme/preset_editor.h>
#include <win32ui/theme/theme_presets.h>

#include <windows.h>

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
    void Load(std::wstring* active_name);
    void ShowProblems(HWND owner);
    DWORD Edit(HWND owner, const std::wstring& active_name, const win32ui::ApplyThemePreset& apply);

    const std::vector<win32ui::ThemePreset>& list() const noexcept
    {
        return theme_presets_;
    }

  private:
    std::wstring path_;
    std::vector<win32ui::ThemePreset> theme_presets_;
    win32ui::ThemePresetResult problem_;
};

} // namespace thread_sim::frame
