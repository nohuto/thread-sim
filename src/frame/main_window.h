// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/config.h"
#include "engine/process_threads.h"
#include "engine/run_controller.h"
#include "engine/validation.h"
#include "frame/details_window.h"
#include "frame/main_menu.h"
#include "frame/thread_table.h"
#include "frame/window_settings.h"
#include "platform/topology.h"

#include <win32ui/gdi/fonts.h>
#include <win32ui/status_bar/status_bar.h>
#include <win32ui/theme/theme_presets.h>
#include <win32ui/toolbar/toolbar.h>

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace thread_sim::engine
{
struct RunSnapshot;
}

namespace thread_sim::frame
{

struct AppOptions;

#if defined(THREAD_SIM_DEV)
double MsSinceProcessStart();

class PerfLog
{
  public:
    bool Open(const std::wstring& path);
    void Event(const char* name, double milliseconds, const char* detail_key = nullptr, long long detail = 0);
    void Raw(const std::string& line);

  private:
    std::unique_ptr<FILE, int (*)(FILE*)> file_{nullptr, fclose};
};
#endif

struct ApplicationEnvironment
{
    platform::Topology topology;
    std::wstring data_dir;
    std::wstring topology_warning;
};

class MainWindow final : public engine::NotificationSink
{
  public:
    MainWindow(HINSTANCE instance, ApplicationEnvironment environment);
    ~MainWindow();
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool Create(const AppOptions& options, int show_command);
    bool TakeDeferred(MSG* message);
    bool PreTranslate(MSG* message);

    bool NotifySnapshotReady() noexcept override;

  private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK TableProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data);
    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam);
    bool AttachTable(HWND list);
    bool InModalLoop() const;
    bool InputBlocked() const;
    void OnEnable(HWND owner, bool enabled);
    bool FilterInput(HWND target, UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result);
    void CancelModal();

    bool CreateChildren();
    void CreateToolbar();
    std::wstring ToolTipText(int command) const;
    void Layout();
    void ShowBars();
    void ApplyTheme();
    void ApplyFontsAndMetrics();
    void ReplaceFonts(UINT dpi);
    void OnDpiChanged(UINT dpi, const RECT* suggested);
    void OnCommand(int id);
    bool CommandEnabled(int id, const std::vector<uint32_t>& selected) const;
    bool CommandChecked(int id, const std::vector<uint32_t>& selected) const;
    std::wstring CommandText(int id) const;
    int RepresentativeThread(const std::vector<uint32_t>& selected) const;
    void UpdateCommandStates();
    void UpdateStatus();
    void UpdateTitle();
    void OnConfigChanged(bool structural);
    void Revalidate();
    void OnSelectionChanged();
    void ResetThreadKeys();
    void ShowDetails(int row);
    void UpdateDetails();
    DetailsContent DetailsContentOf(size_t index) const;
    std::wstring RunTipText() const;
    void OnSnapshotReady();
    void OnSnapshot();
    void OnRunFinished();
    void StartRun();
    void RequestClose();
    bool ConfirmDiscard();
    bool SaveDocument(bool save_as);
    void OpenDocument(const std::wstring& path);
    void NewDocument();
    void ExportResults();
    void AddThread(const std::vector<uint32_t>& selected, bool duplicate);
    void RemoveThreads(const std::vector<uint32_t>& selected);
    void MoveThread(uint32_t thread, int delta);
    void SetThreadRelativePriority(const std::vector<uint32_t>& selected, engine::RelativeThreadPriority relative_priority);
    void ToggleThreadPriorityBoost(const std::vector<uint32_t>& selected);
    void ToggleThreadSharedMutex(const std::vector<uint32_t>& selected);
    void ToggleThreadActive(const std::vector<uint32_t>& threads);
    void SetThreadActivityLevel(const std::vector<uint32_t>& selected, engine::ActivityLevel level);
    void EditThreadActivity(const std::vector<uint32_t>& selected, engine::Field focus = engine::Field::kNone);
    void EditThreadAffinity(const std::vector<uint32_t>& selected, int command);
    void RenameThread(int thread, std::wstring name);
    bool ThreadSettingEditable(const std::vector<uint32_t>& selected) const;
    bool ThreadPolicyEditable(const std::vector<uint32_t>& selected) const;
    bool RunLive() const;
    void ApplyLivePolicy(const std::vector<uint32_t>& threads);
    void FocusFirstIssue();
    void ShowContextMenu(POINT screen);
    void ShowDurationMenu(const RECT& button);
    void ShowAbout();
    void RefreshEnvironment();
    void ShowAllThreads(bool show);
    void SampleOtherThreads();
    void FollowSampleInterval();
    void SetProcessPriorityClass(DWORD priority_class);
    void EditProcessPlacement(int command);
    void SaveSettings(bool report_failure = true);
    std::wstring ThemePresetsPath() const;
    void LoadThemePresets();
    void ShowThemePresetsProblem();
    bool SaveThemePresets(const std::vector<win32ui::ThemePreset>& presets);
    void ApplyThemePreset(const std::wstring& name);
    void ShowThemePresets();
    void RestorePlacement(int show_command);
    std::wstring DocumentName() const;
    void SetStatusMessage(std::wstring_view text);

    ApplicationEnvironment environment_;
    HWND hwnd_ = nullptr;
    win32ui::FontSet fonts_;
    UINT dpi_ = 96;
    MainMenu menu_;
    HWND menu_owner_ = nullptr;
    bool popup_menu_ = false;
    UiSettings settings_;
    std::vector<win32ui::ThemePreset> theme_presets_;
    bool presets_loaded_ = false;
    std::optional<win32ui::ThemePresetResult> presets_problem_;
    std::optional<win32ui::ThemePresetResult> presets_save_problem_;

    // library retains a pointer to these hooks
    win32ui::ToolbarHooks toolbar_hooks_;
    HWND toolbar_ = nullptr;
    win32ui::StatusBarHooks status_hooks_;
    HWND status_ = nullptr;
    HWND last_focus_ = nullptr;
    ThreadTable table_;
    std::vector<std::unique_ptr<DetailsWindow>> details_;
    HWND modal_owner_ = nullptr;
    std::vector<HWND> disabled_windows_;
    std::deque<MSG> deferred_;

    engine::RunConfig config_;
    // keys follow config_ threads through reorders so earlier results stay with their thread
    std::vector<uint64_t> thread_keys_;
    std::vector<uint64_t> run_keys_;
    uint64_t next_thread_key_ = 1;
    engine::RunConfig saved_config_;
    std::wstring document_path_;
    engine::ValidationResult validation_;

    std::unique_ptr<engine::RunController> controller_;
    engine::ProcessThreadSampler other_sampler_;
    engine::RunConfig run_config_;
    std::shared_ptr<const engine::RunSnapshot> snapshot_;
    uint64_t ui_generation_ = 0;
    int64_t last_apply_qpc_ = 0;
    bool apply_timer_armed_ = false;
    std::atomic<HWND> post_target_{nullptr};
    bool results_stale_ = false;
    bool close_retry_ = false;
    bool close_pending_ = false;
    bool selection_update_pending_ = false;
    bool children_ready_ = false;
    bool laid_out_ = false;
    bool other_sampling_paused_ = false;
    uint32_t other_threads_interval_ms_ = 0;
#if defined(THREAD_SIM_DEV)
    PerfLog perf_;
    bool first_paint_logged_ = false;
    uint64_t snapshots_applied_ = 0;
    uint64_t snapshots_stale_ = 0;
    double snapshot_apply_max_ms_ = 0;

  public:
    PerfLog& perf() noexcept
    {
        return perf_;
    }
#endif
};

}
