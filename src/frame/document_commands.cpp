// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/main_window.h"

#include "engine/config_io.h"
#include "engine/results_export.h"
#include "engine/run_controller.h"
#include "engine/snapshot.h"
#include "frame/window_detail.h"
#include "platform/error.h"
#include "ui/dialog.h"

#include <win32ui/dialog/file_dialog.h>
#include <win32ui/dialog/message_dialog.h>
#include <win32ui/system/paths.h>
#include <win32ui/system/strings.h>

namespace thread_sim::frame
{

using namespace ui;
using namespace window_detail;

std::optional<std::wstring> window_detail::FileDialog(HWND owner, bool save, const wchar_t* title, std::span<const COMDLG_FILTERSPEC> filters, std::wstring_view initial_name, std::wstring_view folder)
{
    std::wstring path;
    const win32ui::FileDialogSpec spec = {.filters = filters, .title = title, .initial_name = initial_name, .folder = folder};
    const DWORD error = save ? win32ui::ChooseFileToSave(owner, spec, &path) : win32ui::ChooseFileToOpen(owner, spec, &path);
    if (error == ERROR_SUCCESS)
    {
        return path;
    }
    if (error != ERROR_CANCELLED)
    {
        // errors outside the win32 facility retain their hresult bits
        ShowError(owner, title, L"The file dialog could not be shown.", (error & 0x80000000u) ? platform::HResultError(static_cast<HRESULT>(error), L"File dialog") : platform::Win32Error(error, L"File dialog"));
    }
    return std::nullopt;
}

bool MainWindow::ConfirmDiscard()
{
    if (config_ == saved_config_)
    {
        return true;
    }
    win32ui::MessageSpec spec;
    spec.title = L"ThreadSim";
    spec.message = L"Save changes to " + DocumentName() + L"?";
    spec.buttons = {{IDYES, L"&Save"}, {IDNO, L"Do&n't save"}, {IDCANCEL, L"Cancel"}};
    spec.default_id = IDYES;
    spec.cancel_id = IDCANCEL;
    const INT_PTR choice = win32ui::ShowMessage(hwnd_, spec);
    if (choice == IDYES)
    {
        return SaveDocument(false);
    }
    return choice == IDNO;
}

void MainWindow::RequestClose()
{
    if (InModalLoop())
    {
        CancelModal();
        close_retry_ = SetTimer(hwnd_, kCloseRetryTimer, 50, nullptr) != 0;
        if (!close_retry_)
        {
            close_retry_ = PostMessageW(hwnd_, WM_CLOSE, 0, 0) != FALSE;
        }
        return;
    }
    if (close_retry_)
    {
        KillTimer(hwnd_, kCloseRetryTimer);
        close_retry_ = false;
    }
    if (!close_pending_ && !ConfirmDiscard())
    {
        return;
    }
    if (run_.controller().busy())
    {
        if (!close_pending_)
        {
            close_pending_ = true;
            run_.controller().RequestStopAll();
            UpdateStatus();
            SetTimer(hwnd_, kReapTimer, 20, nullptr);
        }
        return;
    }
    SaveSettings();
    DestroyWindow(hwnd_);
}

void MainWindow::NewDocument()
{
    if (!ConfirmDiscard())
    {
        return;
    }
    config_ = engine::MakeDefaultRun();
    saved_config_ = config_;
    document_path_.clear();
    ResetThreadKeys();
    OnConfigChanged(true);
    table_.SelectThread(0, true);
}

void MainWindow::OpenDocument(const std::wstring& path)
{
    auto loaded = engine::LoadRunConfig(path);
    if (!loaded)
    {
        ShowError(hwnd_, L"Open config", L"The config could not be opened.", loaded.error());
        return;
    }
    config_ = loaded->config;
    saved_config_ = config_;
    document_path_ = path;
    settings_.last_directory = win32ui::ParentDirectory(path);
    ResetThreadKeys();
    OnConfigChanged(true);
    table_.SelectThread(0, true);
    std::wstring notes;
    for (const auto& warning : loaded->warnings)
    {
        notes += warning + L"\n";
    }
    if (loaded->saved_topology && !(*loaded->saved_topology == engine::FingerprintOf(environment_.topology)))
    {
        notes += L"The config was saved on a machine with another processor topology, check its processor numbers and CPU Set IDs.\n";
    }
    if (!notes.empty())
    {
        win32ui::MessageSpec spec;
        spec.title = L"Open config";
        spec.message = L"Opened with notes.";
        spec.details = notes;
        spec.copy_text = L"&Copy details";
        spec.buttons = {{IDOK, L"OK"}};
        win32ui::ShowMessage(hwnd_, spec);
    }
    SetStatusMessage(L"Opened " + win32ui::FileName(path));
}

bool MainWindow::SaveDocument(bool save_as)
{
    std::wstring path = document_path_;
    if (save_as || path.empty())
    {
        const std::wstring name = win32ui::SafeFileName(config_.name);
        const std::wstring suggested = (name.empty() ? std::wstring(L"thread-sim-run") : name) + L".jsonc";
        static constexpr COMDLG_FILTERSPEC kConfigFilter[] = {{L"ThreadSim config (*.jsonc)", L"*.jsonc"}, {L"All files", L"*.*"}};
        const auto chosen = FileDialog(hwnd_, true, L"Save config", kConfigFilter, suggested, settings_.last_directory);
        if (!chosen)
        {
            return false;
        }
        path = *chosen;
    }
    if (!CheckDocumentPath(path))
    {
        return false;
    }
    const platform::Status status = engine::SaveRunConfig(path, config_, environment_.topology);
    if (!status)
    {
        ShowError(hwnd_, L"Save config", L"The config could not be saved.", status.error());
        return false;
    }
    document_path_ = path;
    saved_config_ = config_;
    settings_.last_directory = win32ui::ParentDirectory(path);
    UpdateTitle();
    SetStatusMessage(L"Saved " + win32ui::FileName(path));
    return true;
}

void MainWindow::ExportResults()
{
    if (!run_.snapshot() || !engine::IsTerminal(run_.snapshot()->state))
    {
        return;
    }
    const std::wstring suggested = L"thread-sim-" + run_.snapshot()->run_id + L".csv";
    static constexpr COMDLG_FILTERSPEC kResultsFilter[] = {{L"CSV results (*.csv)", L"*.csv"}, {L"All files", L"*.*"}};
    const auto chosen = FileDialog(hwnd_, true, L"Export results", kResultsFilter, suggested, settings_.last_directory);
    if (!chosen)
    {
        return;
    }
    std::wstring base = *chosen;
    if (win32ui::HasFileExtension(base, L".csv"))
    {
        base.resize(base.size() - 4);
    }
    if (!CheckDocumentPath(base + L".json"))
    {
        return;
    }
    std::wstring existing;
    std::wstring missing;
    for (const std::wstring& path : {base + L".csv", base + L".json"})
    {
        if (win32ui::IsMissing(path.c_str()))
        {
            missing = path;
        }
        else if (!win32ui::EqualsInsensitive(path, *chosen))
        {
            existing += (existing.empty() ? L"" : L"\n") + path;
        }
    }
    if (!existing.empty())
    {
        win32ui::MessageSpec spec;
        spec.title = L"Export results";
        spec.message = L"Replace existing results?";
        spec.details = existing;
        spec.buttons = {{IDYES, L"&Replace"}, {IDCANCEL, L"Cancel"}};
        spec.default_id = IDCANCEL;
        spec.cancel_id = IDCANCEL;
        if (win32ui::ShowMessage(hwnd_, spec) != IDYES || !hwnd_)
        {
            return;
        }
        if (!missing.empty() && !win32ui::IsMissing(missing.c_str()))
        {
            ShowError(hwnd_, L"Export results", L"A file appeared while confirming the export. Try again.", platform::Win32Error(ERROR_FILE_EXISTS, L"Write file").WithContext(missing));
            return;
        }
    }
    engine::ExportInput input;
    input.config = &run_.run_config();
    input.snapshot = run_.snapshot().get();
    input.app_version = THREAD_SIM_VERSION_TEXT;
    const auto exported = engine::ExportResults(base, input);
    if (!exported)
    {
        ShowError(hwnd_, L"Export results", L"The results could not be exported.", exported.error());
        return;
    }
    settings_.last_directory = win32ui::ParentDirectory(base);
    SetStatusMessage(L"Exported " + win32ui::FileName(base) + L".csv and .json");
    if (exported.value())
    {
        ShowError(hwnd_, L"Export results", L"The results were exported, the previous CSV could not be deleted.", *exported.value());
    }
}

}
