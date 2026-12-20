// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/theme_presets.h"

#include "frame/main_window.h"
#include "frame/window_detail.h"
#include "platform/error.h"
#include "ui/dialog.h"

#include <win32ui/dialog/message_dialog.h>
#include <win32ui/dialog/text_prompt.h>
#include <win32ui/system/paths.h>
#include <win32ui/theme/preset_editor.h>

#include <shtypes.h>

namespace thread_sim::frame
{

using namespace window_detail;

namespace
{

constexpr COMDLG_FILTERSPEC kPresetFilter[] = {{L"Theme presets", L"*.rktheme"}, {L"All files", L"*.*"}};

void ShowPresetProblem(HWND owner, std::wstring_view message, const std::wstring& path, const win32ui::ThemePresetResult& result)
{
    const std::wstring problem = win32ui::ThemePresetErrorText(result);
    win32ui::MessageSpec spec;
    spec.title = L"ThreadSim";
    spec.message = message;
    spec.details = (problem.empty() ? std::wstring() : problem + L"\n\n") + L"File: " + path;
    spec.copy_text = L"&Copy details";
    spec.buttons = {{IDOK, L"OK"}};
    spec.cancel_id = IDOK;
    spec.icon = IDI_WARNING;
    win32ui::ShowMessage(owner, spec);
}

} // namespace

ThemePresets::ThemePresets(std::wstring_view data_dir)
    : path_(data_dir.empty() ? std::wstring() : win32ui::JoinPath(data_dir, kPresetFile))
{
}

void ThemePresets::Load(HWND owner, std::wstring* active_name)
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
        presets_problem_ = load.result;
        return;
    }
    active_name->swap(active);
    if (load.save_needed)
    {
        Save(owner, theme_presets_);
    }
}

void ThemePresets::ShowProblems(HWND owner)
{
    if (owner && presets_problem_)
    {
        const win32ui::ThemePresetResult problem = *presets_problem_;
        presets_problem_.reset();
        ShowPresetProblem(owner, L"The theme presets file could not be read.", path_, problem);
    }
    if (owner && presets_save_problem_)
    {
        const win32ui::ThemePresetResult problem = *presets_save_problem_;
        presets_save_problem_.reset();
        ShowPresetProblem(owner, L"The theme presets could not be saved.", path_, problem);
    }
}

bool ThemePresets::Save(HWND owner, const std::vector<win32ui::ThemePreset>& presets)
{
    if (path_.empty())
    {
        ui::ShowError(owner, L"Theme presets", L"No save location is available for theme presets.", {});
        return false;
    }
    const win32ui::ThemePresetResult result = win32ui::WriteThemePresets(path_, presets);
    if (result.error == win32ui::ThemePresetError::kNone)
    {
        return true;
    }
    if (owner)
    {
        ShowPresetProblem(owner, L"The theme presets could not be saved.", path_, result);
    }
    else
    {
        presets_save_problem_ = result;
    }
    return false;
}

bool ThemePresets::Replace(HWND owner, const std::vector<win32ui::ThemePreset>& presets)
{
    if (!Save(owner, presets))
    {
        return false;
    }
    theme_presets_ = presets;
    return true;
}

void MainWindow::ApplyThemePreset(const std::wstring& name)
{
    presets_.Load(hwnd_, &settings_.theme_preset);
    const win32ui::ThemePreset* preset = win32ui::FindThemePreset(presets_.list(), name);
    settings_.theme = win32ui::ThemeMode::kCustom;
    settings_.theme_preset = preset ? preset->name : name;
    win32ui::SetThemeMode(win32ui::ThemeMode::kCustom, preset ? &preset->colors : nullptr);
    if (hwnd_)
    {
        ApplyTheme();
        presets_.ShowProblems(hwnd_);
    }
}

void MainWindow::ShowThemePresets()
{
    presets_.Load(hwnd_, &settings_.theme_preset);
    presets_.ShowProblems(hwnd_);
    if (presets_.list().empty())
    {
        return;
    }
    win32ui::PresetEditorHooks hooks;
    hooks.prompt_name = [](HWND owner, const wchar_t* title, const std::wstring& initial, std::wstring* name) {
        *name = initial;
        return win32ui::PromptText(owner, {.title = title, .label = L"Name"}, name) == 0;
    };
    hooks.confirm_delete = [](HWND owner, const std::wstring& name) {
        win32ui::MessageSpec spec;
        spec.title = L"ThreadSim";
        spec.message = L"Delete the theme preset " + name + L"?";
        spec.buttons = {{IDYES, L"&Delete"}, {IDCANCEL, L"Cancel"}};
        spec.default_id = IDCANCEL;
        spec.cancel_id = IDCANCEL;
        return win32ui::ShowMessage(owner, spec) == IDYES;
    };
    hooks.import_presets = [](HWND owner, std::vector<win32ui::ThemePreset>* presets) {
        const std::optional<std::wstring> path = FileDialog(owner, false, L"Import theme presets", kPresetFilter, L"", L"");
        if (!path)
        {
            return false;
        }
        const win32ui::ThemePresetResult result = win32ui::ReadThemePresets(*path, presets);
        if (result.error == win32ui::ThemePresetError::kNone && !presets->empty())
        {
            return true;
        }
        ShowPresetProblem(owner, L"The file has no theme presets ThreadSim can read.", *path, result);
        return false;
    };
    hooks.export_presets = [](HWND owner, const std::vector<win32ui::ThemePreset>& presets) {
        const std::optional<std::wstring> path = FileDialog(owner, true, L"Export theme presets", kPresetFilter, kPresetFile, L"");
        if (!path)
        {
            return;
        }
        if (const win32ui::ThemePresetResult result = win32ui::WriteThemePresets(*path, presets); result.error != win32ui::ThemePresetError::kNone)
        {
            ShowPresetProblem(owner, L"The theme presets could not be exported.", *path, result);
        }
    };
    hooks.apply = [](void* context, const std::vector<win32ui::ThemePreset>& presets, const std::wstring& active_name) {
        auto* window = static_cast<MainWindow*>(context);
        if (!window->presets_.Replace(window->hwnd_, presets))
        {
            return false;
        }
        window->ApplyThemePreset(active_name);
        window->SaveSettings();
        window->UpdateCommandStates();
        return true;
    };
    hooks.context = this;
    if (const DWORD error = win32ui::ShowThemePresetEditor(hwnd_, presets_.list(), settings_.theme_preset, &hooks); error != 0)
    {
        ui::ShowError(hwnd_, L"Theme presets", L"The dialog could not be shown.", platform::Win32Error(error, L"Create dialog"));
    }
}

} // namespace thread_sim::frame
