// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/theme_presets.h"

#include "frame/main_window.h"
#include "frame/window_detail.h"
#include "platform/error.h"
#include "ui/dialog.h"

#include <win32ui/dialog/message_dialog.h>
#include <win32ui/system/paths.h>
#include <win32ui/theme/preset_editor.h>

#include <utility>

namespace thread_sim::frame
{

using namespace window_detail;

ThemePresets::ThemePresets(std::wstring_view data_dir)
    : path_(data_dir.empty() ? std::wstring() : win32ui::JoinPath(data_dir, kPresetFile))
{
}

void ThemePresets::Load(std::wstring* active_name)
{
    if (!theme_presets_.empty())
    {
        return;
    }
    if (path_.empty())
    {
        theme_presets_ = win32ui::BuiltInThemePresets();
        return;
    }
    auto active = *active_name;
    const win32ui::ThemePresetLoad load = win32ui::LoadThemePresetFile(path_, &theme_presets_, &active);
    if (load.result.error != win32ui::ThemePresetError::kNone)
    {
        theme_presets_.clear();
        problem_ = {L"The theme presets file could not be read.", load.result};
        return;
    }
    active_name->swap(active);
    if (load.save_needed)
    {
        Save(theme_presets_);
    }
}

void ThemePresets::ShowProblems(HWND owner)
{
    if (const auto problem = std::exchange(problem_, std::nullopt))
    {
        const std::wstring text = win32ui::ThemePresetErrorText(problem->result);
        win32ui::MessageSpec spec;
        spec.title = L"ThreadSim";
        spec.message = problem->message;
        spec.details = (text.empty() ? std::wstring() : text + L"\n\n") + L"File: " + path_;
        spec.copy_text = L"&Copy details";
        spec.buttons = {{IDOK, L"OK"}};
        spec.cancel_id = IDOK;
        spec.icon = IDI_WARNING;
        win32ui::ShowMessage(owner, spec);
    }
}

bool ThemePresets::Save(const std::vector<win32ui::ThemePreset>& presets)
{
    const win32ui::ThemePresetResult result = win32ui::WriteThemePresets(path_, presets);
    if (result.error == win32ui::ThemePresetError::kNone)
    {
        return true;
    }
    problem_ = {L"The theme presets could not be saved.", result};
    return false;
}

bool ThemePresets::Replace(HWND owner, const std::vector<win32ui::ThemePreset>& presets)
{
    if (path_.empty())
    {
        ui::ShowError(owner, L"Theme presets", L"No save location is available for theme presets.", {});
        return false;
    }
    if (!Save(presets))
    {
        ShowProblems(owner);
        return false;
    }
    theme_presets_ = presets;
    return true;
}

void MainWindow::ApplyThemePreset(const std::wstring& name)
{
    presets_.Load(&settings_.theme_preset);
    const win32ui::ThemePreset* preset = win32ui::FindThemePreset(presets_.list(), name);
    settings_.theme = win32ui::ThemeMode::kCustom;
    settings_.theme_preset = preset ? preset->name : name;
    win32ui::SetThemeMode(win32ui::ThemeMode::kCustom, preset ? &preset->colors : nullptr);
    ApplyTheme();
    presets_.ShowProblems(hwnd_);
}

void MainWindow::ShowThemePresets()
{
    presets_.Load(&settings_.theme_preset);
    presets_.ShowProblems(hwnd_);
    if (presets_.list().empty())
    {
        return;
    }
    const auto apply = [this](const std::vector<win32ui::ThemePreset>& presets, const std::wstring& active_name) {
        if (!presets_.Replace(hwnd_, presets))
        {
            return false;
        }
        ApplyThemePreset(active_name);
        SaveSettings();
        return true;
    };
    if (const DWORD error = win32ui::ShowThemePresetEditor(hwnd_, presets_.list(), settings_.theme_preset, apply); error != 0)
    {
        ui::ShowError(hwnd_, L"Theme presets", L"The dialog could not be shown.", platform::Win32Error(error, L"Create dialog"));
    }
}

} // namespace thread_sim::frame
