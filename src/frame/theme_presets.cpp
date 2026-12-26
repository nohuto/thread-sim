// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/theme_presets.h"

#include "frame/main_window.h"
#include "frame/window_detail.h"
#include "platform/error.h"
#include "ui/dialog.h"

#include <win32ui/dialog/message_dialog.h>
#include <win32ui/system/paths.h>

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
    problem_ = win32ui::LoadThemePresetFile(path_, &theme_presets_, active_name);
}

void ThemePresets::ShowProblems(HWND owner)
{
    if (const auto problem = std::exchange(problem_, {}); problem.error != win32ui::ThemePresetError::kNone)
    {
        const std::wstring text = win32ui::ThemePresetErrorText(problem);
        win32ui::MessageSpec spec;
        spec.title = L"ThreadSim";
        spec.message = problem.error == win32ui::ThemePresetError::kWriteFailed ? L"The theme presets could not be saved." : L"The theme presets file could not be read.";
        spec.details = (text.empty() ? std::wstring() : text + L"\n\n") + L"File: " + path_;
        spec.icon = IDI_WARNING;
        win32ui::ShowMessage(owner, spec);
    }
}

DWORD ThemePresets::Edit(HWND owner, const std::wstring& active_name, const win32ui::ApplyThemePreset& apply)
{
    return win32ui::ShowThemePresetEditor(owner, path_, &theme_presets_, active_name, apply);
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
    const auto apply = [this](const std::wstring& active_name) {
        ApplyThemePreset(active_name);
        SaveSettings();
    };
    if (const DWORD error = presets_.Edit(hwnd_, settings_.theme_preset, apply); error != 0)
    {
        ui::ShowError(hwnd_, L"Theme presets", L"The dialog could not be shown.", platform::Win32Error(error, L"Create dialog"));
    }
}

} // namespace thread_sim::frame
