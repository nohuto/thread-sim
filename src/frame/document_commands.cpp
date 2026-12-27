// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/main_window.h"

#include "engine/config_io.h"
#include "engine/results_export.h"
#include "engine/run_controller.h"
#include "engine/snapshot.h"
#include "frame/window_detail.h"
#include "platform/error.h"
#include "platform/file_io.h"
#include "ui/dialog.h"

#include <win32ui/dialog/file_dialog.h>
#include <win32ui/dialog/message_dialog.h>
#include <win32ui/system/paths.h>
#include <win32ui/system/process_launch.h>
#include <win32ui/system/strings.h>

namespace thread_sim::frame
{

using namespace ui;
using namespace window_detail;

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
    table_.FinishRename();
    if (!close_pending_ && !ConfirmDiscard())
    {
        updates_.DropSetup();
        switch_data_ = false;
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
    FinishClose();
}

void MainWindow::FinishClose()
{
    // one run end can get here twice, the setup ends the session before it closes the app
    if (updates_.SetupRunning() && !end_session_pending_)
    {
        return;
    }
    SaveSettings();
    if (switch_data_ && !SwitchDataDirectory())
    {
        switch_data_ = close_pending_ = false;
        UpdateCommandStates();
        UpdateStatus();
        return;
    }
    if (updates_.SetupPending())
    {
        close_pending_ = updates_.StartSetup();
        if (close_pending_)
        {
            EnableWindow(hwnd_, FALSE);
            return;
        }
        if (!updates_.SetupRunning())
        {
            UpdateCommandStates();
            UpdateStatus();
            return;
        }
    }
    DestroyWindow(hwnd_);
}

bool MainWindow::DataNextToExe() const
{
    return win32ui::EqualsInsensitive(environment_.data_dir, environment_.portable_dir);
}

void MainWindow::AskSwitchData()
{
    win32ui::MessageSpec spec;
    spec.title = L"Data folder";
    spec.message = L"Restart ThreadSim with the data in this folder? Nothing is copied.";
    spec.details = DataNextToExe() ? platform::DefaultDataDirectory() : environment_.portable_dir;
    spec.buttons = {{IDYES, L"Restart"}, {IDCANCEL, L"Cancel"}};
    spec.default_id = IDYES;
    spec.cancel_id = IDCANCEL;
    if (win32ui::ShowMessage(hwnd_, spec) == IDYES && hwnd_)
    {
        switch_data_ = PostMessageW(hwnd_, WM_CLOSE, 0, 0) != FALSE;
    }
}

bool MainWindow::SwitchDataDirectory()
{
    if (const platform::Status saved = SaveDataChoice(environment_.portable_dir, !DataNextToExe()); !saved)
    {
        ShowError(hwnd_, L"Data folder", L"The data folder could not be used.", saved.error());
        return false;
    }
    const DWORD error = win32ui::LaunchProcess(hwnd_, win32ui::ModulePath().c_str(), L"");
    if (error != ERROR_SUCCESS)
    {
        ShowError(hwnd_, L"Data folder", L"ThreadSim could not be restarted.", platform::Win32Error(error, L"Start process"));
    }
    return error == ERROR_SUCCESS;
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
        if (!win32ui::ChooseFileToSave(hwnd_, {.filters = kConfigFilter, .title = L"Save config", .initial_name = suggested, .folder = settings_.last_directory}, &path))
        {
            return false;
        }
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
    const std::wstring suggested = L"thread-sim-" + run_.snapshot()->run_id + L".csv";
    static constexpr COMDLG_FILTERSPEC kResultsFilter[] = {{L"CSV results (*.csv)", L"*.csv"}, {L"All files", L"*.*"}};
    std::wstring base;
    if (!win32ui::ChooseFileToSave(hwnd_, {.filters = kResultsFilter, .title = L"Export results", .initial_name = suggested, .folder = settings_.last_directory, .overwrite_prompt = false}, &base))
    {
        return;
    }
    if (win32ui::HasFileExtension(base, L".csv"))
    {
        base.resize(base.size() - 4);
    }
    const std::wstring csv = base + L".csv";
    const std::wstring json = base + L".json";
    if (!CheckDocumentPath(json))
    {
        return;
    }
    engine::ExportInput input;
    input.replace_csv = !win32ui::IsMissing(csv.c_str());
    input.replace_json = !win32ui::IsMissing(json.c_str());
    if (input.replace_csv || input.replace_json)
    {
        win32ui::MessageSpec spec;
        spec.title = L"Export results";
        spec.message = L"Replace existing results?";
        spec.details = input.replace_csv ? csv : json;
        if (input.replace_csv && input.replace_json)
        {
            spec.details += L"\n" + json;
        }
        spec.buttons = {{IDYES, L"&Replace"}, {IDCANCEL, L"Cancel"}};
        spec.default_id = IDCANCEL;
        spec.cancel_id = IDCANCEL;
        if (win32ui::ShowMessage(hwnd_, spec) != IDYES || !hwnd_)
        {
            return;
        }
    }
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

} // namespace thread_sim::frame
