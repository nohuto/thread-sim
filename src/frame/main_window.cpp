// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/main_window.h"

#include "engine/snapshot.h"
#include "engine/workload_backend.h"
#include "frame/activity_dialog.h"
#include "frame/application.h"
#include "frame/control_ids.h"
#include "frame/formatting.h"
#include "frame/processor_picker.h"
#include "frame/run_value_dialog.h"
#include "frame/window_detail.h"
#include "platform/environment.h"
#include "platform/error.h"
#include "platform/process_settings.h"
#include "resource.h"
#include "ui/dialog.h"

#include <win32ui/dialog/dialog_window.h>
#include <win32ui/dialog/edit.h>
#include <win32ui/dialog/message_dialog.h>
#include <win32ui/focus.h>
#include <win32ui/gdi/buffered_paint.h>
#include <win32ui/list_view/list_view.h>
#include <win32ui/menu/popup_menu.h>
#include <win32ui/system/clock.h>
#include <win32ui/system/date_time.h>
#include <win32ui/system/paths.h>
#include <win32ui/system/process_token.h>
#include <win32ui/system/strings.h>
#include <win32ui/theme/theme.h>
#include <win32ui/theme/theme_presets.h>
#include <win32ui/window.h>
#include <win32ui/window_metrics.h>
#include <win32ui/window_placement.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <optional>
#include <ranges>
#include <utility>

namespace thread_sim::frame
{

using namespace ui;
using namespace window_detail;

namespace
{

constexpr wchar_t kMainWindowClass[] = L"thread-sim.MainWindow";
constexpr UINT kSnapshotMessage = WM_APP + 1;
const UINT kColumnsResized = RegisterWindowMessageW(L"win32ui.list_view.columns_resized");
constexpr wchar_t kCopyFailed[] = L"Could not copy to the clipboard";
constexpr wchar_t kSettingsFile[] = L"settings.json";

}

double window_detail::ElapsedMs(int64_t start)
{
    return static_cast<double>(win32ui::QpcClock::Now() - start) * 1000.0 / static_cast<double>(win32ui::QpcClock::Frequency());
}

#if defined(THREAD_SIM_DEV)
double MsSinceProcessStart()
{
    FILETIME creation = {}, exit = {}, kernel = {}, user = {};
    GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user);
    FILETIME now = {};
    GetSystemTimePreciseAsFileTime(&now);
    return static_cast<double>(win32ui::FileTimeTicks(now) - win32ui::FileTimeTicks(creation)) / 10000.0;
}

bool PerfLog::Open(const std::wstring& path)
{
    file_.reset(_wfsopen(path.c_str(), L"ab", _SH_DENYWR));
    return file_ != nullptr;
}

void PerfLog::Event(const char* name, double milliseconds, const char* detail_key, long long detail)
{
    if (!file_)
    {
        return;
    }
    char line[256] = {};
    if (detail_key)
    {
        _snprintf_s(line, _TRUNCATE, "{\"event\":\"%s\",\"ms\":%.4f,\"%s\":%lld}\n", name, milliseconds, detail_key, detail);
    }
    else
    {
        _snprintf_s(line, _TRUNCATE, "{\"event\":\"%s\",\"ms\":%.4f}\n", name, milliseconds);
    }
    fputs(line, file_.get());
    fflush(file_.get());
}

void PerfLog::Raw(const std::string& line)
{
    if (file_)
    {
        fputs(line.c_str(), file_.get());
        fputs("\n", file_.get());
        fflush(file_.get());
    }
}
#endif

MainWindow::MainWindow(HINSTANCE instance, ApplicationEnvironment environment)
    : environment_(std::move(environment)), presets_(environment_.data_dir), config_(engine::MakeDefaultRun()), saved_config_(config_)
{
    win32ui::RegisterWindowClass(instance, kMainWindowClass, &MainWindow::WindowProc, IDI_APPICON);
}

MainWindow::~MainWindow()
{
    post_target_.store(nullptr, std::memory_order_release);
    // after this no run calls back into the window
    controller_.reset();
}

bool MainWindow::Create(const AppOptions& options, int show_command)
{
    engine::WorkloadOptions workload;
#if defined(THREAD_SIM_DEV)
    workload.force_setter_failure_thread = options.dev_fail_setter;
#endif
    controller_ = std::make_unique<engine::RunController>([workload] { return engine::MakeWorkloadBackend(workload); }, this);
    std::optional<platform::Error> settings_problem;
    if (!environment_.data_dir.empty())
    {
        if (auto loaded = LoadUiSettings(win32ui::JoinPath(environment_.data_dir, kSettingsFile)))
        {
            settings_ = std::move(loaded).value();
        }
        else
        {
            settings_problem = std::move(loaded).error();
        }
    }
#if defined(THREAD_SIM_DEV)
    if (!options.dev_perf_log.empty())
    {
        perf_.Open(options.dev_perf_log);
    }
#endif
    const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    // set mode before creating windows for dark popup menus and scroll bars
    const win32ui::ThemePreset* preset = nullptr;
    if (settings_.theme == win32ui::ThemeMode::kCustom)
    {
        presets_.Load(hwnd_, &settings_.theme_preset);
        preset = win32ui::FindThemePreset(presets_.list(), settings_.theme_preset);
    }
    win32ui::SetThemeMode(settings_.theme, preset ? &preset->colors : nullptr);
    CreateWindowExW(WS_EX_CONTROLPARENT, kMainWindowClass, L"ThreadSim", style, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!hwnd_)
    {
        return false;
    }
    if (!options.config_path.empty())
    {
        OpenDocument(options.config_path);
    }
    BOOL cloak = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_CLOAK, &cloak, sizeof(cloak));
    RestorePlacement(show_command);
    UpdateWindow(hwnd_);
    cloak = FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_CLOAK, &cloak, sizeof(cloak));
    if (!environment_.topology_warning.empty())
    {
        SetStatusMessage(environment_.topology_warning);
    }
    if (settings_.show_all_threads)
    {
        ShowAllThreads(true);
    }
    SetFocus(table_.hwnd());
    if (settings_problem)
    {
        ShowError(hwnd_, L"Read settings", L"The settings file could not be read, the default settings are used.", *settings_problem);
    }
    presets_.ShowProblems(hwnd_);
    return true;
}

void MainWindow::RestorePlacement(int show_command)
{
    win32ui::RestoreNormalRect(hwnd_, settings_.has_window ? &settings_.window : nullptr, settings_.window_dpi, {1240, 780});
    int show = settings_.has_window && settings_.maximized ? SW_SHOWMAXIMIZED : (show_command == SW_SHOWMINIMIZED || show_command == SW_MINIMIZE ? SW_SHOWNORMAL : show_command);
    if (show == SW_SHOWDEFAULT || show == SW_HIDE)
    {
        show = SW_SHOWNORMAL;
    }
    ShowWindow(hwnd_, show);
}

LRESULT CALLBACK MainWindow::WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE)
    {
        auto* self = static_cast<MainWindow*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self)
    {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    if (message == WM_NCDESTROY)
    {
        self->post_target_.store(nullptr, std::memory_order_release);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->hwnd_ = nullptr;
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    return self->Handle(message, wparam, lparam);
}

bool MainWindow::NotifySnapshotReady() noexcept
{
    // engine thread must use the atomic copy, not hwnd_
    const HWND target = post_target_.load(std::memory_order_acquire);
    return target && PostMessageW(target, kSnapshotMessage, 0, 0) != FALSE;
}

bool MainWindow::InModalLoop() const
{
    return menu_owner_ || win32ui::ModalDepth() > 0;
}

bool MainWindow::InputBlocked() const
{
    return InModalLoop() || !IsWindowEnabled(hwnd_);
}

void MainWindow::OnEnable(HWND owner, bool enabled)
{
    if (enabled)
    {
        if (owner == modal_owner_)
        {
            modal_owner_ = nullptr;
            for (HWND window : std::exchange(disabled_windows_, {}))
            {
                EnableWindow(window, TRUE);
            }
        }
        return;
    }
    if (modal_owner_ || (owner != hwnd_ && !win32ui::ModalDepth()))
    {
        return;
    }
    modal_owner_ = owner;
    const auto disable = [this](HWND window) {
        if (win32ui::SetEnabled(window, false))
        {
            disabled_windows_.push_back(window);
        }
    };
    disable(hwnd_);
    for (const auto& detail : details_)
    {
        disable(detail->hwnd());
    }
}

bool MainWindow::TakeDeferred(MSG* message)
{
    if (deferred_.empty() || InputBlocked())
    {
        return false;
    }
    const auto next = std::ranges::find_if(deferred_, [this](const MSG& pending) {
        return !close_retry_ || pending.message != kRunFailedMessage;
    });
    if (next == deferred_.end())
    {
        return false;
    }
    *message = *next;
    deferred_.erase(next);
    return true;
}

bool MainWindow::FilterInput(HWND target, UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result)
{
    const bool run_failed = target == hwnd_ && message == kRunFailedMessage;
    if (!InputBlocked() && !(run_failed && close_retry_))
    {
        return false;
    }
    if ((kColumnsResized && message == kColumnsResized) || run_failed)
    {
        deferred_.push_back({target, message, 0, lparam});
        return true;
    }
    if (message == WM_CLOSE && target != hwnd_ && target == GetAncestor(target, GA_ROOT))
    {
        deferred_.push_back({target, WM_CLOSE});
        if (target == menu_owner_)
        {
            EndMenu();
        }
        return true;
    }
    if (message == WM_NOTIFY)
    {
        switch (reinterpret_cast<const NMHDR*>(lparam)->code)
        {
        case LVN_BEGINLABELEDITW:
        case HDN_BEGINTRACKW:
        case HDN_ENDTRACKW:
        case HDN_DIVIDERDBLCLICKW:
            *result = TRUE;
            return true;
        case LVN_ENDLABELEDITW:
        case LVN_COLUMNCLICK:
        case NM_DBLCLK:
        case TBN_DROPDOWN:
            return true;
        default:
            return false;
        }
    }
    if (message == WM_COMMAND)
    {
        return (target != table_.hwnd() && GetDlgCtrlID(target) != IDC_DETAILS_LIST) || !win32ui::IsListGridCommand(target, wparam, lparam);
    }
    const bool key = message >= WM_KEYFIRST && message <= WM_KEYLAST;
    const bool mouse = (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) || (message >= WM_NCMOUSEMOVE && message <= WM_NCXBUTTONDBLCLK);
    return key || mouse || message == WM_CONTEXTMENU || message == WM_SYSCOMMAND || message == WM_VSCROLL || message == WM_HSCROLL;
}

void MainWindow::CancelModal()
{
    // a dialog control can own the tracking menu on this thread
    EndMenu();
    // only the popup trackers contribute a menu scope
    if (win32ui::ModalDepth() <= (popup_menu_ ? 1 : 0))
    {
        return;
    }
    if (HWND popup = GetLastActivePopup(hwnd_); popup != hwnd_ && IsWindowEnabled(popup) && !IsWindowEnabled(GetWindow(popup, GW_OWNER)))
    {
        PostMessageW(popup, WM_CLOSE, 0, 0);
        return;
    }

    // preserve independent close requests before cancellation posts to registered dialogs
    MSG message = {};
    for (const auto& detail : details_)
    {
        const HWND window = detail->hwnd();
        while (window && PeekMessageW(&message, window, WM_CLOSE, WM_CLOSE, PM_REMOVE | PM_QS_POSTMESSAGE))
        {
            if (message.message == WM_QUIT)
            {
                PostQuitMessage(static_cast<int>(message.wParam));
                return;
            }
            deferred_.push_back(message);
        }
    }
    win32ui::CancelOpenDialogs();
    for (const auto& detail : details_)
    {
        if (detail->hwnd() && PeekMessageW(&message, detail->hwnd(), WM_CLOSE, WM_CLOSE, PM_REMOVE | PM_QS_POSTMESSAGE) && message.message == WM_QUIT)
        {
            PostQuitMessage(static_cast<int>(message.wParam));
            break;
        }
    }
}

LRESULT MainWindow::Handle(UINT message, WPARAM wparam, LPARAM lparam)
{
    if (LRESULT result = 0; FilterInput(hwnd_, message, wparam, lparam, &result))
    {
        return result;
    }
    switch (message)
    {
    case WM_CREATE:
        return CreateChildren() ? 0 : -1;
    case WM_SIZE:
        Layout();
        if ((wparam == SIZE_MINIMIZED) != other_sampling_paused_)
        {
            other_sampling_paused_ = wparam == SIZE_MINIMIZED;
            SampleOtherThreads();
        }
        return 0;
    case WM_GETMINMAXINFO:
        win32ui::RaiseMinTrackSize(hwnd_, reinterpret_cast<MINMAXINFO*>(lparam), {720, 520}, dpi_ ? dpi_ : win32ui::WindowDpi(hwnd_), false);
        return 0;
    case WM_ERASEBKGND:
    case WM_PRINTCLIENT:
        return win32ui::HandleFillPaint(hwnd_, message, wparam, win32ui::ThemeBrush(win32ui::ThemeFill::kBackground));
    case WM_PAINT:
        win32ui::PaintBuffered(hwnd_);
#if defined(THREAD_SIM_DEV)
        if (!first_paint_logged_)
        {
            first_paint_logged_ = true;
            perf_.Event("first_paint_since_process_start", MsSinceProcessStart());
        }
#endif
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
        return reinterpret_cast<LRESULT>(win32ui::ThemeControlColor(message, reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam)));
    case WM_NCPAINT:
    case WM_NCACTIVATE:
        {
            const LRESULT result = DefWindowProcW(hwnd_, message, wparam, lparam);
            menu_.bar().PaintSeparator();
            return result;
        }
    case WM_MEASUREITEM:
        if (menu_.bar().Measure(reinterpret_cast<MEASUREITEMSTRUCT*>(lparam)))
        {
            return TRUE;
        }
        break;
    case WM_DRAWITEM:
        if (menu_.bar().Draw(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam)))
        {
            return TRUE;
        }
        break;
    case WM_EXITMENULOOP:
        menu_owner_ = nullptr;
        popup_menu_ = false;
        break;
    case WM_ENABLE:
        OnEnable(hwnd_, wparam != 0);
        if (wparam)
        {
            break;
        }
        [[fallthrough]];
    case WM_ENTERMENULOOP:
    case WM_CANCELMODE:
        if (message == WM_ENTERMENULOOP)
        {
            menu_owner_ = lparam ? reinterpret_cast<HWND>(lparam) : hwnd_;
            popup_menu_ = wparam != 0;
        }
        if (HWND capture = GetCapture(); capture && InputBlocked())
        {
            const HWND root = GetAncestor(capture, GA_ROOT);
            if (capture != root && (root == hwnd_ || std::ranges::find(details_, root, &DetailsWindow::hwnd) != details_.end()))
            {
                SendMessageW(capture, WM_CANCELMODE, 0, 0);
            }
        }
        if (message == WM_CANCELMODE && InModalLoop() && ListView_GetEditControl(table_.hwnd()))
        {
            ListView_CancelEditLabel(table_.hwnd());
        }
        break;
    case WM_INITMENUPOPUP:
        {
            if (HIWORD(lparam))
            {
                break;
            }
            struct PopupState
            {
                const MainWindow* window;
                std::vector<uint32_t> selected;
            };
            PopupState state = {this, table_.SelectedThreads()};
            win32ui::MenuHooks hooks;
            hooks.context = &state;
            hooks.enabled = [](void* context, int id) {
                const auto* popup = static_cast<const PopupState*>(context);
                return popup->window->CommandEnabled(id, popup->selected);
            };
            hooks.checked = [](void* context, int id) {
                const auto* popup = static_cast<const PopupState*>(context);
                return popup->window->CommandChecked(id, popup->selected);
            };
            hooks.text = [](void* context, int id, std::wstring* text) {
                *text = static_cast<const PopupState*>(context)->window->CommandText(id);
                return !text->empty();
            };
            win32ui::UpdateMenuPopup(reinterpret_cast<HMENU>(wparam), hooks);
            return 0;
        }
    case WM_COMMAND:
        {
            const int id = LOWORD(wparam);
            if (id == IDOK || id == IDCANCEL)
            {
                return 0;
            }
            const bool from_accelerator = HIWORD(wparam) == 1 && lparam == 0;
            if (from_accelerator && (id == cmd::kThreadRemove || id == cmd::kThreadRename || id == cmd::kEditCopy || id == cmd::kEditSelectAll) && GetFocus() != table_.hwnd())
            {
                return 0;
            }
#if defined(THREAD_SIM_DEV)
            const int64_t start = win32ui::QpcClock::Now();
#endif
            OnCommand(id);
#if defined(THREAD_SIM_DEV)
            perf_.Event("command", ElapsedMs(start), "id", id);
#endif
            return 0;
        }
    case WM_NOTIFY:
        {
            auto* header = reinterpret_cast<NMHDR*>(lparam);
            LRESULT result = 0;
            if (table_.OnNotify(header, &result))
            {
                return result;
            }
            if (header->hwndFrom == table_.hwnd() && (header->code == LVN_ITEMCHANGED || header->code == LVN_ODSTATECHANGED))
            {
                UINT changed = 0;
                if (header->code == LVN_ITEMCHANGED)
                {
                    const auto* change = reinterpret_cast<NMLISTVIEW*>(lparam);
                    changed = (change->uChanged & LVIF_STATE) ? change->uOldState ^ change->uNewState : 0;
                }
                else
                {
                    const auto* change = reinterpret_cast<NMLVODSTATECHANGE*>(lparam);
                    changed = change->uOldState ^ change->uNewState;
                }
                if ((changed & (LVIS_SELECTED | LVIS_FOCUSED)) && !selection_update_pending_ && PostMessageW(hwnd_, kSelectionMessage, 0, 0))
                {
                    selection_update_pending_ = true;
                }
                return 0;
            }
            if (header->hwndFrom == table_.hwnd() && header->code == NM_DBLCLK)
            {
                if (const int thread = table_.ThreadAt(reinterpret_cast<NMITEMACTIVATE*>(lparam)->iItem); thread >= 0)
                {
                    ShowDetails(thread);
                }
                return 0;
            }
            if (header->hwndFrom == table_.hwnd() && header->code == LVN_BEGINLABELEDITW)
            {
                const int thread = table_.ThreadAt(reinterpret_cast<NMLVDISPINFOW*>(lparam)->item.iItem);
                const bool allowed = thread >= 0 && !controller_->busy();
                if (allowed)
                {
                    if (HWND edit = ListView_GetEditControl(table_.hwnd()))
                    {
                        SetWindowTextW(edit, config_.threads[static_cast<size_t>(thread)].name.c_str());
                        SendMessageW(edit, EM_SETSEL, 0, -1);
                        SendMessageW(edit, EM_LIMITTEXT, engine::kMaxNameLength, 0);
                        win32ui::AddSelectAllShortcut(edit);
                    }
                }
                return allowed ? FALSE : TRUE;
            }
            if (header->hwndFrom == table_.hwnd() && header->code == LVN_ENDLABELEDITW)
            {
                const auto* edit = reinterpret_cast<NMLVDISPINFOW*>(lparam);
                if (edit->item.pszText)
                {
                    RenameThread(table_.ThreadAt(edit->item.iItem), edit->item.pszText);
                }
                return FALSE;
            }
            if (LRESULT toolbar_result = 0; win32ui::ToolbarNotify(header, &toolbar_result))
            {
                return toolbar_result;
            }
            if (header->hwndFrom == status_ && header->code == NM_DBLCLK)
            {
                const auto* click = reinterpret_cast<NMMOUSE*>(lparam);
                if (click->dwItemSpec == 3)
                {
                    FocusFirstIssue();
                }
                return 0;
            }
            break;
        }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wparam) == table_.hwnd())
        {
            POINT point = {};
            win32ui::ContextMenuRow(table_.hwnd(), lparam, &point);
            ShowContextMenu(point);
            return 0;
        }
        break;
    case kSnapshotMessage:
        OnSnapshotReady();
        return 0;
    case WM_ENDSESSION:
        if (wparam)
        {
            SaveSettings(false);
        }
        return 0;
    case kSelectionMessage:
        if (selection_update_pending_)
        {
            OnSelectionChanged();
        }
        return 0;
    case kRunFailedMessage:
        if (!close_pending_ && snapshot_ && snapshot_->generation == static_cast<uint64_t>(lparam) && snapshot_->failure)
        {
            const platform::Error failure = *snapshot_->failure;
            ShowError(hwnd_, L"Run failed", L"The run failed.", failure);
        }
        return 0;
    case WM_TIMER:
        switch (wparam)
        {
        case kPollTimer:
            OnSnapshotReady();
            // if polling starts it can also reap on shutdown when the reap timer fails
            if (!controller_->busy() && !close_pending_)
            {
                KillTimer(hwnd_, kPollTimer);
                return 0;
            }
            if (controller_->busy() && (!snapshot_ || !engine::IsTerminal(snapshot_->state)))
            {
                return 0;
            }
            [[fallthrough]];
        case kReapTimer:
            if (controller_->TryReap())
            {
                if (close_pending_ && InModalLoop())
                {
                    CancelModal();
                    return 0;
                }
                KillTimer(hwnd_, kReapTimer);
                KillTimer(hwnd_, kPollTimer);
                if (close_pending_)
                {
                    SaveSettings();
                    DestroyWindow(hwnd_);
                    return 0;
                }
                SampleOtherThreads();
                UpdateCommandStates();
                UpdateStatus();
            }
            return 0;
        case kApplyTimer:
            KillTimer(hwnd_, kApplyTimer);
            apply_timer_armed_ = false;
            OnSnapshot();
            return 0;
        case kOtherThreadsTimer:
            SampleOtherThreads();
            return 0;
        case kCloseRetryTimer:
            if (!close_retry_)
            {
                return 0;
            }
            if (InModalLoop())
            {
                CancelModal();
            }
            else
            {
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            }
            return 0;
        }
        break;
    case WM_ACTIVATE:
        if (const HWND last = win32ui::ActivationFocus(hwnd_, wparam, &last_focus_))
        {
            SetFocus(last);
            return 0;
        }
        break;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        if (message == WM_SETTINGCHANGE && wparam == SPI_SETNONCLIENTMETRICS)
        {
            ReplaceFonts(dpi_);
            ApplyTheme();
            Layout();
        }
        else if (win32ui::ThemeMessage(message, lparam))
        {
            ApplyTheme();
        }
        break;
    case WM_DPICHANGED:
        if (!win32ui::DpiOverride())
        {
            OnDpiChanged(HIWORD(wparam), reinterpret_cast<const RECT*>(lparam));
        }
        return 0;
    case WM_CLOSE:
        RequestClose();
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd_, kReapTimer);
        KillTimer(hwnd_, kPollTimer);
        KillTimer(hwnd_, kApplyTimer);
        KillTimer(hwnd_, kCloseRetryTimer);
        KillTimer(hwnd_, kOtherThreadsTimer);
        win32ui::SetListGridChanged(nullptr, nullptr);
        post_target_.store(nullptr, std::memory_order_release);
#if defined(THREAD_SIM_DEV)
        perf_.Raw("{\"event\":\"exit\",\"snapshots_applied\":" + std::to_string(snapshots_applied_) + ",\"snapshots_stale\":" + std::to_string(snapshots_stale_) + ",\"published\":" + std::to_string(controller_->mailbox().published()) + ",\"notified\":" + std::to_string(controller_->mailbox().notified()) + ",\"max_apply_ms\":" + std::to_string(snapshot_apply_max_ms_) + "}");
#endif
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

bool MainWindow::CommandEnabled(int id, const std::vector<uint32_t>& selected) const
{
    const bool busy = controller_->busy();
    const bool active = RunLive();
    auto any_state = [&](std::initializer_list<engine::ThreadRunState> states) {
        if (!snapshot_)
        {
            return false;
        }
        return std::ranges::any_of(selected, [&](uint32_t thread) {
            return thread < snapshot_->threads.size() && std::ranges::find(states, snapshot_->threads[thread].state) != states.end();
        });
    };
    switch (id)
    {
    case cmd::kFileNew:
    case cmd::kFileOpen:
        return !busy;
    case cmd::kFileSave:
    case cmd::kFileSaveAs:
        return true;
    case cmd::kFileExport:
        return snapshot_ && engine::IsTerminal(snapshot_->state);
    case cmd::kEditCopy:
        return table_.SelectedCount() > 0;
    case cmd::kEditCopyIds:
    case cmd::kEditSelectAll:
        return !config_.threads.empty();
    case cmd::kThreadDetails:
        return !selected.empty();
    case cmd::kThreadAdd:
        return !busy && config_.threads.size() < engine::kMaxThreads;
    case cmd::kThreadDuplicate:
        return !busy && selected.size() == 1 && config_.threads.size() < engine::kMaxThreads;
    case cmd::kThreadRemove:
        return !busy && !selected.empty() && config_.threads.size() > selected.size();
    case cmd::kThreadMoveUp:
        return !busy && selected.size() == 1 && selected[0] > 0;
    case cmd::kThreadMoveDown:
        return !busy && selected.size() == 1 && selected[0] + 1 < config_.threads.size();
    case cmd::kThreadRename:
        return ThreadSettingEditable(selected) && selected.size() == 1;
    case cmd::kThreadActive:
    case cmd::kThreadActivityCustom:
    case cmd::kThreadSharedMutex:
        return ThreadSettingEditable(selected);
    case cmd::kThreadBoost:
    case cmd::kThreadAffinity:
    case cmd::kThreadIdeal:
        return ThreadPolicyEditable(selected);
    case cmd::kThreadCpuSets:
        return ThreadPolicyEditable(selected) && environment_.topology.cpu_sets_known;
    case cmd::kRunStart:
        return !busy && !validation_.HasErrors() && !config_.threads.empty();
    case cmd::kRunDurationUnlimited:
    case cmd::kRunDurationCustom:
    case cmd::kViewUpdateSpeedCustom:
        return !busy;
    case cmd::kProcessAffinity:
    case cmd::kProcessCpuSets:
        return !busy || active;
    case cmd::kRunSuspend:
        return active && any_state({engine::ThreadRunState::kPending, engine::ThreadRunState::kWorking, engine::ThreadRunState::kResting});
    case cmd::kRunResume:
        return active && any_state({engine::ThreadRunState::kSuspended, engine::ThreadRunState::kSuspending});
    case cmd::kRunStopSelected:
        return active && any_state({engine::ThreadRunState::kWorking, engine::ThreadRunState::kResting, engine::ThreadRunState::kSuspended, engine::ThreadRunState::kSuspending, engine::ThreadRunState::kPending});
    case cmd::kRunStopAll:
        return busy && !(snapshot_ && snapshot_->state == engine::RunState::kStopping);
    default:
        if (id >= cmd::kThreadPriorityFirst && id <= cmd::kThreadPriorityLast)
        {
            return ThreadPolicyEditable(selected);
        }
        if (id >= cmd::kThreadActivityFirst && id <= cmd::kThreadActivityLast)
        {
            return ThreadSettingEditable(selected);
        }
        if (id >= cmd::kProcessPriorityFirst && id <= cmd::kProcessPriorityLast)
        {
            return !busy || active;
        }
        if ((id >= cmd::kRunDurationFirst && id <= cmd::kRunDurationLast) || (id >= cmd::kViewUpdateSpeedFirst && id <= cmd::kViewUpdateSpeedLast))
        {
            return !busy;
        }
        return true;
    }
}

int MainWindow::RepresentativeThread(const std::vector<uint32_t>& selected) const
{
    const int focused = table_.FocusedThread();
    if (focused >= 0 && std::find(selected.begin(), selected.end(), static_cast<uint32_t>(focused)) != selected.end())
    {
        return focused;
    }
    return selected.empty() || selected.front() >= config_.threads.size() ? -1 : static_cast<int>(selected.front());
}

bool MainWindow::CommandChecked(int id, const std::vector<uint32_t>& selected) const
{
    const int representative = RepresentativeThread(selected);
    const engine::ThreadConfig* thread = representative >= 0 ? &config_.threads[static_cast<size_t>(representative)] : nullptr;
    if (id >= cmd::kThreadPriorityFirst && id <= cmd::kThreadPriorityLast)
    {
        return thread && thread->scheduling.relative_priority == engine::kRelativeThreadPriorityNames[id - cmd::kThreadPriorityFirst].value;
    }
    if (id >= cmd::kThreadActivityFirst && id <= cmd::kThreadActivityLast)
    {
        return thread && engine::ActivityLevelOf(thread->activity) == static_cast<engine::ActivityLevel>(id - cmd::kThreadActivityFirst);
    }
    if (id >= cmd::kRunDurationFirst && id <= cmd::kRunDurationLast)
    {
        return config_.duration_s == kDurationPresets[id - cmd::kRunDurationFirst];
    }
    if (id >= cmd::kProcessPriorityFirst && id <= cmd::kProcessPriorityLast)
    {
        return GetPriorityClass(GetCurrentProcess()) == platform::kPriorityClasses[id - cmd::kProcessPriorityFirst].value;
    }
    if (id >= cmd::kViewUpdateSpeedFirst && id <= cmd::kViewUpdateSpeedLast)
    {
        return config_.sample_interval_ms == kUpdateSpeedPresets[id - cmd::kViewUpdateSpeedFirst];
    }
    switch (id)
    {
    case cmd::kRunDurationUnlimited:
        return !config_.duration_s;
    case cmd::kRunDurationCustom:
        return config_.duration_s && std::ranges::find(kDurationPresets, *config_.duration_s) == std::end(kDurationPresets);
    case cmd::kViewUpdateSpeedCustom:
        return std::ranges::find(kUpdateSpeedPresets, config_.sample_interval_ms) == std::end(kUpdateSpeedPresets);
    case cmd::kThreadActive:
        return thread && thread->active;
    case cmd::kThreadActivityCustom:
        return thread && engine::ActivityLevelOf(thread->activity) == engine::ActivityLevel::kCustom;
    case cmd::kThreadBoost:
        return thread && thread->scheduling.priority_boost_enabled;
    case cmd::kThreadSharedMutex:
        return thread && thread->uses_shared_mutex;
    case cmd::kThreadAffinity:
        return thread && thread->affinity.mode == engine::AffinityMode::kGroupAffinity;
    case cmd::kThreadCpuSets:
        return thread && thread->affinity.mode == engine::AffinityMode::kCpuSets;
    case cmd::kThreadIdeal:
        return thread && thread->affinity.ideal_processor_enabled;
    case cmd::kThemeSystem:
        return win32ui::CurrentThemeMode() == win32ui::ThemeMode::kSystem;
    case cmd::kThemeLight:
        return win32ui::CurrentThemeMode() == win32ui::ThemeMode::kLight;
    case cmd::kThemeDark:
        return win32ui::CurrentThemeMode() == win32ui::ThemeMode::kDark;
    case cmd::kThemeCustom:
        return win32ui::CurrentThemeMode() == win32ui::ThemeMode::kCustom;
    case cmd::kViewShowAllThreads:
        return settings_.show_all_threads;
    case cmd::kViewGridLines:
        return win32ui::AllListGridLines();
    case cmd::kViewToolbar:
        return settings_.show_toolbar;
    case cmd::kViewStatusBar:
        return settings_.show_status_bar;
    default:
        return false;
    }
}

std::wstring MainWindow::CommandText(int id) const
{
    switch (id)
    {
    case cmd::kRunDurationCustom:
        return CustomValueMenuText(CommandChecked(id, {}) ? DescribeDuration(*config_.duration_s) : std::wstring());
    case cmd::kViewUpdateSpeedCustom:
        return CustomValueMenuText(CommandChecked(id, {}) ? DescribeInterval(config_.sample_interval_ms) : std::wstring());
    default:
        return {};
    }
}

void MainWindow::UpdateCommandStates()
{
    const std::vector<uint32_t> selected = table_.SelectedThreads();
    for (const auto& button : kToolButtons)
    {
        if (button.command)
        {
            win32ui::EnableToolbarButton(toolbar_, button.command, CommandEnabled(button.command, selected));
        }
    }
}

void MainWindow::SetStatusMessage(std::wstring_view text)
{
    win32ui::ShowStatusMessage(status_, text);
    UpdateStatus();
}

void MainWindow::UpdateStatus()
{
    std::wstring state = L"Idle";
    std::wstring process_cpu;
    if (snapshot_)
    {
        state = engine::RunStateLabel(snapshot_->state);
        const std::wstring elapsed = win32ui::FormatFixed(static_cast<double>(snapshot_->elapsed_us) / 1e6, 1);
        if (snapshot_->state == engine::RunState::kActive || snapshot_->state == engine::RunState::kStopping)
        {
            state += L" " + elapsed + (snapshot_->requested_duration_s ? L" of " + std::to_wstring(*snapshot_->requested_duration_s) : std::wstring()) + L" s";
            const uint32_t processors = snapshot_->topology ? snapshot_->topology->ActiveProcessorCount() : 0;
            if (snapshot_->process && snapshot_->process->cpu_percent_one_logical_processor && processors > 0)
            {
                process_cpu = L", CPU " + win32ui::FormatFixed(*snapshot_->process->cpu_percent_one_logical_processor / processors, 1) + L" %";
            }
        }
        // waker setup can fail after timing starts
        else if (engine::IsTerminal(snapshot_->state) && snapshot_->origin_qpc != 0 && snapshot_->elapsed_us > 0)
        {
            state += L" after " + elapsed + L" s";
        }
    }
    if (close_pending_)
    {
        state = L"Stopping before exit";
    }
    const size_t selected = table_.SelectedCount();
    const auto active = std::count_if(config_.threads.begin(), config_.threads.end(), [](const engine::ThreadConfig& thread) { return thread.active; });
    const size_t others = table_.OtherCount();
    const std::wstring threads = std::to_wstring(config_.threads.size()) + (config_.threads.size() == 1 ? L" thread, " : L" threads, ") + std::to_wstring(active) + L" active" +
                                 (others ? L", " + std::to_wstring(others) + L" other" : L"") + (selected > 1 ? L", " + std::to_wstring(selected) + L" selected" : L"");
    const std::wstring process = L"PID " + std::to_wstring(GetCurrentProcessId()) + L", " + platform::PriorityClassLabel(GetPriorityClass(GetCurrentProcess())) + process_cpu;
    std::wstring issues = win32ui::StatusMessage(status_);
    const size_t errors = validation_.ErrorCount();
    const size_t warnings = validation_.issues.size() - errors;
    if (errors == 1)
    {
        const auto error = std::ranges::find(validation_.issues, engine::IssueSeverity::kError, &engine::ValidationIssue::severity);
        const bool named = error->thread >= 0 && static_cast<size_t>(error->thread) < config_.threads.size();
        issues = (named ? config_.threads[static_cast<size_t>(error->thread)].name + L": " : std::wstring()) + error->message;
    }
    else if (errors > 1)
    {
        issues = std::to_wstring(errors) + L" errors block Start";
    }
    else if (warnings > 0 && issues.empty())
    {
        issues = std::to_wstring(warnings) + (warnings == 1 ? L" warning" : L" warnings");
    }
    if (win32ui::DpiOverride())
    {
        issues = L"Synthetic DPI " + std::to_wstring(win32ui::DpiOverride()) + (issues.empty() ? L"" : L", " + issues);
    }
    const std::wstring parts[] = {state, threads, process, issues};
    for (int index = 0; index < static_cast<int>(std::size(parts)); ++index)
    {
        win32ui::SetStatusText(status_, index, parts[index]);
    }
}

std::wstring MainWindow::DocumentName() const
{
    if (!document_path_.empty())
    {
        return win32ui::FileName(document_path_);
    }
    return config_.name.empty() ? L"Untitled" : config_.name;
}

void MainWindow::UpdateTitle()
{
    static const std::wstring app = [] {
        std::wstring text = L"ThreadSim V" THREAD_SIM_VERSION_TEXT;
        if (win32ui::IsProcessTrustedInstaller())
        {
            text += L" - [TrustedInstaller]";
        }
        else if (win32ui::IsProcessSystem())
        {
            text += L" - [SYSTEM]";
        }
        else if (win32ui::IsProcessElevated())
        {
            text += L" - [Administrator]";
        }
        return text;
    }();
    const std::wstring title = DocumentName() + (config_ == saved_config_ ? L"" : L"*") + L" - " + app;
    win32ui::SetTextIfChanged(hwnd_, title.c_str());
}

void MainWindow::Revalidate()
{
    const auto process = platform::QueryProcessSettings();
    validation_ = engine::Validate(config_, environment_.topology, process ? process.value() : platform::ProcessSettings{});
    if (!process)
    {
        validation_.issues.push_back({engine::IssueSeverity::kError, -1, engine::Field::kNone, process.error().Describe()});
    }
}

void MainWindow::OnConfigChanged(bool structural)
{
    Revalidate();
    if (snapshot_ && !controller_->busy())
    {
        results_stale_ = true;
    }
    table_.SetData(&config_, results_stale_ ? nullptr : snapshot_);
    if (structural)
    {
        table_.RefreshAll();
    }
    else
    {
        table_.RefreshVisible();
    }
    UpdateDetails();
    UpdateTitle();
    UpdateCommandStates();
    UpdateStatus();
    FollowSampleInterval();
}

void MainWindow::OnSelectionChanged()
{
    selection_update_pending_ = false;
    UpdateCommandStates();
    UpdateStatus();
}

void MainWindow::ResetThreadKeys()
{
    thread_keys_.clear();
    for (size_t index = 0; index < config_.threads.size(); ++index)
    {
        thread_keys_.push_back(next_thread_key_++);
    }
}

void MainWindow::ShowDetails(int row)
{
    if (row < 0 || static_cast<size_t>(row) >= thread_keys_.size())
    {
        return;
    }
    const uint64_t key = thread_keys_[static_cast<size_t>(row)];
    std::erase_if(details_, [](const auto& window) { return !window->hwnd(); });
    if (const auto found = std::ranges::find(details_, key, &DetailsWindow::thread_key); found != details_.end())
    {
        win32ui::BringToFront((*found)->hwnd());
        return;
    }
    auto window = std::make_unique<DetailsWindow>(key);
    if (!window->Open(hwnd_, DetailsContentOf(static_cast<size_t>(row))))
    {
        ShowError(hwnd_, L"Details", L"The dialog could not be shown.", platform::LastWin32Error(L"Create dialog"));
        return;
    }
    if (!AttachTable(GetDlgItem(window->hwnd(), IDC_DETAILS_LIST)) ||
        !SetWindowSubclass(window->hwnd(), TableProc, 1, reinterpret_cast<DWORD_PTR>(this)))
    {
        DestroyWindow(window->hwnd());
        ShowError(hwnd_, L"Details", L"The dialog could not be shown.", platform::InternalError(L"SetWindowSubclass", {}));
        return;
    }
    details_.push_back(std::move(window));
}

DetailsContent MainWindow::DetailsContentOf(size_t index) const
{
    const auto found = std::ranges::find(run_keys_, thread_keys_[index]);
    const size_t run_index = static_cast<size_t>(found - run_keys_.begin());
    if (!snapshot_ || found == run_keys_.end() || run_index >= snapshot_->threads.size() || run_index >= run_config_.threads.size())
    {
        return {&config_.threads[index]};
    }
    return {results_stale_ ? &run_config_.threads[run_index] : &config_.threads[index], snapshot_.get(), &snapshot_->threads[run_index]};
}

void MainWindow::UpdateDetails()
{
    std::erase_if(details_, [](const auto& window) { return !window->hwnd(); });
    for (auto& window : details_)
    {
        const auto row = std::ranges::find(thread_keys_, window->thread_key());
        if (row == thread_keys_.end())
        {
            DestroyWindow(window->hwnd());
            continue;
        }
        window->Show(DetailsContentOf(static_cast<size_t>(row - thread_keys_.begin())));
    }
    std::erase_if(details_, [](const auto& window) { return !window->hwnd(); });
}

std::wstring MainWindow::RunTipText() const
{
    if (!snapshot_ || snapshot_->run_id.empty())
    {
        return {};
    }
    const engine::RunSnapshot& run = *snapshot_;
    std::wstring text = L"Run " + run.run_id;
    if (!run.started_utc.empty())
    {
        text += L"\nStarted " + run.started_utc + (run.ended_utc.empty() ? L"" : L", ended " + run.ended_utc) + L" (UTC)";
    }
    text += L"\nSample interval " + std::to_wstring(run.sample_interval_ms) + L" ms";
    if (run.last_sample_interval_us)
    {
        text += L", last " + win32ui::FormatFixed(static_cast<double>(*run.last_sample_interval_us) / 1000.0, 1) + L" ms";
    }
    if (run.failure)
    {
        text += L"\nFailed: " + run.failure->Describe();
    }
    if (results_stale_)
    {
        text += L"\nThe config changed after this run, the table shows no results, Details keep the run's values";
    }
    return text;
}

bool MainWindow::PreTranslate(MSG* message)
{
    if (!hwnd_)
    {
        return false;
    }
    const HWND root = GetAncestor(message->hwnd, GA_ROOT);
    if (root != hwnd_ && std::ranges::find(details_, root, &DetailsWindow::hwnd) == details_.end())
    {
        return false;
    }
    if (LRESULT result = 0; FilterInput(message->hwnd, message->message, message->wParam, message->lParam, &result))
    {
        return true;
    }
    if (root != hwnd_)
    {
        return IsDialogMessageW(root, message) != FALSE;
    }

    if ((message->message == WM_LBUTTONDOWN || message->message == WM_LBUTTONDBLCLK) && message->hwnd == table_.hwnd())
    {
        const int thread = table_.CheckBoxAt({GET_X_LPARAM(message->lParam), GET_Y_LPARAM(message->lParam)});
        if (thread >= 0 && ThreadSettingEditable({static_cast<uint32_t>(thread)}))
        {
            SetFocus(table_.hwnd());
            ToggleThreadActive({static_cast<uint32_t>(thread)});
            return true;
        }
    }

    if (message->message == WM_KEYDOWN && message->wParam == VK_SPACE && message->hwnd == table_.hwnd() && !(GetKeyState(VK_CONTROL) & 0x8000) &&
        !(GetKeyState(VK_SHIFT) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000) && !win32ui::ListTypeSearchActive(table_.hwnd()))
    {
        OnCommand(cmd::kThreadActive);
        return true;
    }
    if (win32ui::TranslateShortcuts(hwnd_, menu_.shortcuts(), message, win32ui::TextInputOwnsKey))
    {
        return true;
    }

    if (message->message == WM_KEYDOWN && message->wParam == VK_F6 && !(GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000))
    {
        const HWND panes[] = {toolbar_, table_.hwnd()};
        if (const HWND next = win32ui::CyclePane(hwnd_, panes, !(GetKeyState(VK_SHIFT) & 0x8000)))
        {
            SetFocus(next);
        }
        return true;
    }
    if (message->message == WM_KEYDOWN && message->wParam == VK_TAB)
    {
        return IsDialogMessageW(hwnd_, message) != FALSE;
    }
    return false;
}

void MainWindow::OnCommand(int id)
{
    const auto selected = table_.SelectedThreads();
    if (!CommandEnabled(id, selected))
    {
        return;
    }
    switch (id)
    {
    case cmd::kFileNew:
        NewDocument();
        break;
    case cmd::kFileOpen:
        if (ConfirmDiscard())
        {
            static constexpr COMDLG_FILTERSPEC kConfigFilter[] = {{L"ThreadSim config (*.jsonc, *.json)", L"*.jsonc;*.json"}, {L"All files", L"*.*"}};
            if (const auto path = FileDialog(hwnd_, false, L"Open config", kConfigFilter, L"", settings_.last_directory))
            {
                OpenDocument(*path);
            }
        }
        break;
    case cmd::kFileSave:
    case cmd::kFileSaveAs:
        SaveDocument(id == cmd::kFileSaveAs);
        break;
    case cmd::kFileExport:
        ExportResults();
        break;
    case cmd::kFileExit:
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        break;
    case cmd::kEditCopy:
        {
            const size_t count = table_.SelectedCount();
            const bool copied = win32ui::CopyTextToClipboard(hwnd_, win32ui::SelectedRowsText(table_.hwnd()));
            SetStatusMessage(copied ? L"Copied " + std::to_wstring(count) + (count == 1 ? L" row" : L" rows") : std::wstring(kCopyFailed));
            break;
        }
    case cmd::kEditCopyIds:
        SetStatusMessage(win32ui::CopyTextToClipboard(hwnd_, table_.ThreadIdsText()) ? L"Copied TIDs" : kCopyFailed);
        break;
    case cmd::kEditSelectAll:
        win32ui::SelectAllListItems(table_.hwnd());
        break;
    case cmd::kThreadAdd:
    case cmd::kThreadDuplicate:
        AddThread(selected, id == cmd::kThreadDuplicate);
        break;
    case cmd::kThreadRemove:
        RemoveThreads(selected);
        break;
    case cmd::kThreadMoveUp:
    case cmd::kThreadMoveDown:
        MoveThread(selected.front(), id == cmd::kThreadMoveUp ? -1 : 1);
        break;
    case cmd::kThreadRename:
        table_.BeginRename(static_cast<int>(selected.front()));
        break;
    case cmd::kThreadActive:
        ToggleThreadActive(selected);
        break;
    case cmd::kThreadActivityCustom:
        EditThreadActivity(selected);
        break;
    case cmd::kThreadDetails:
        ShowDetails(RepresentativeThread(selected));
        break;
    case cmd::kThreadBoost:
        ToggleThreadPriorityBoost(selected);
        break;
    case cmd::kThreadSharedMutex:
        ToggleThreadSharedMutex(selected);
        break;
    case cmd::kThreadAffinity:
    case cmd::kThreadCpuSets:
    case cmd::kThreadIdeal:
        EditThreadAffinity(selected, id);
        break;
    case cmd::kRunStart:
        StartRun();
        break;
    case cmd::kRunSuspend:
        controller_->RequestThreads(selected, engine::ThreadRequest::kSuspend);
        break;
    case cmd::kRunResume:
        controller_->RequestThreads(selected, engine::ThreadRequest::kRun);
        break;
    case cmd::kRunStopSelected:
        controller_->RequestThreads(selected, engine::ThreadRequest::kStop);
        break;
    case cmd::kRunStopAll:
        controller_->RequestStopAll();
        SetStatusMessage(L"Stopping all threads");
        break;
    case cmd::kRunDurationCustom:
    case cmd::kViewUpdateSpeedCustom:
        if (ShowRunValueDialog(hwnd_, &config_, id == cmd::kRunDurationCustom) && hwnd_)
        {
            OnConfigChanged(false);
        }
        break;
    case cmd::kThemeSystem:
    case cmd::kThemeLight:
    case cmd::kThemeDark:
        settings_.theme = id == cmd::kThemeSystem ? win32ui::ThemeMode::kSystem : id == cmd::kThemeLight ? win32ui::ThemeMode::kLight
                                                                                                         : win32ui::ThemeMode::kDark;
        win32ui::SetThemeMode(settings_.theme);
        ApplyTheme();
        SaveSettings();
        break;
    case cmd::kThemeCustom:
        ApplyThemePreset(settings_.theme_preset);
        SaveSettings();
        break;
    case cmd::kThemePresets:
        ShowThemePresets();
        break;
    case cmd::kViewTopology:
        {
            PickerOptions options;
            options.title = L"Processor topology";
            ShowProcessorPicker(hwnd_, options, environment_.topology, {});
            break;
        }
    case cmd::kViewResetLayout:
        table_.ResetColumns(dpi_);
        Layout();
        break;
    case cmd::kViewRefresh:
        RefreshEnvironment();
        if (controller_->busy())
        {
            controller_->RequestSample();
        }
        else
        {
            SampleOtherThreads();
        }
        table_.RefreshAll();
        break;
    case cmd::kViewShowAllThreads:
        ShowAllThreads(!settings_.show_all_threads);
        SaveSettings();
        break;
    case cmd::kViewGridLines:
        win32ui::SetAllListGridLines(!win32ui::AllListGridLines());
        settings_.show_grid_lines = win32ui::AllListGridLines();
        SaveSettings();
        break;
    case cmd::kViewToolbar:
    case cmd::kViewStatusBar:
        {
            bool& shown = id == cmd::kViewToolbar ? settings_.show_toolbar : settings_.show_status_bar;
            shown = !shown;
            ShowBars();
            SaveSettings();
            break;
        }
    case cmd::kHelpAbout:
        ShowAbout();
        break;
    case cmd::kRunDurationUnlimited:
        config_.duration_s.reset();
        OnConfigChanged(false);
        break;
    case cmd::kProcessAffinity:
    case cmd::kProcessCpuSets:
        EditProcessPlacement(id);
        break;
    default:
        if (id >= cmd::kThreadPriorityFirst && id <= cmd::kThreadPriorityLast)
        {
            SetThreadRelativePriority(selected, engine::kRelativeThreadPriorityNames[id - cmd::kThreadPriorityFirst].value);
        }
        else if (id >= cmd::kThreadActivityFirst && id <= cmd::kThreadActivityLast)
        {
            SetThreadActivityLevel(selected, static_cast<engine::ActivityLevel>(id - cmd::kThreadActivityFirst));
        }
        else if (id >= cmd::kRunDurationFirst && id <= cmd::kRunDurationLast)
        {
            config_.duration_s = kDurationPresets[id - cmd::kRunDurationFirst];
            OnConfigChanged(false);
        }
        else if (id >= cmd::kViewUpdateSpeedFirst && id <= cmd::kViewUpdateSpeedLast)
        {
            config_.sample_interval_ms = kUpdateSpeedPresets[id - cmd::kViewUpdateSpeedFirst];
            OnConfigChanged(false);
        }
        else if (id >= cmd::kProcessPriorityFirst && id <= cmd::kProcessPriorityLast)
        {
            SetProcessPriorityClass(platform::kPriorityClasses[id - cmd::kProcessPriorityFirst].value);
        }
#if defined(THREAD_SIM_DEV)
        if (id >= cmd::kDevSimulateDpiFirst && id <= cmd::kDevSimulateDpiLast)
        {
            const UINT dpis[] = {96, 120, 144, 192};
            const UINT dpi = dpis[id - cmd::kDevSimulateDpiFirst];
            RECT window = {};
            GetWindowRect(hwnd_, &window);
            RECT suggested = {window.left, window.top, window.left + MulDiv(window.right - window.left, static_cast<int>(dpi), static_cast<int>(dpi_)), window.top + MulDiv(window.bottom - window.top, static_cast<int>(dpi), static_cast<int>(dpi_))};
            win32ui::ClampToWorkArea(&suggested);
            win32ui::SetDpiOverride(dpi);
            OnDpiChanged(dpi, &suggested);
            UpdateStatus();
        }
#endif
        break;
    }
    UpdateCommandStates();
    UpdateStatus();
}

void MainWindow::StartRun()
{
#if defined(THREAD_SIM_DEV)
    const int64_t start = win32ui::QpcClock::Now();
#endif
    RefreshEnvironment();
    platform::Environment environment = platform::QueryEnvironment();
    engine::RunConfig config = config_;
    const platform::Status status = controller_->Start(config, environment_.topology, std::move(environment));
    if (!status)
    {
        ShowError(hwnd_, L"Start run", L"The run could not be started.", status.error());
        return;
    }
    run_config_ = std::move(config);
    run_keys_ = thread_keys_;
    ui_generation_ = controller_->current_generation();
    results_stale_ = false;
    snapshot_.reset();
    // mailbox keeps the newest snapshot if notification is lost
    SetTimer(hwnd_, kPollTimer, 250, nullptr);
    // pauses idle sampling, its handles and cpu history would span the run
    SampleOtherThreads();
#if defined(THREAD_SIM_DEV)
    perf_.Event("start_request", ElapsedMs(start), "generation", static_cast<long long>(ui_generation_));
#endif
    UpdateCommandStates();
    UpdateStatus();
}

void MainWindow::OnSnapshotReady()
{
    // leaving the snapshot untaken suppresses notifications
    const double since = ElapsedMs(last_apply_qpc_);
    if (since >= kMinSnapshotApplyMs)
    {
        OnSnapshot();
    }
    else if (!apply_timer_armed_)
    {
        apply_timer_armed_ = SetTimer(hwnd_, kApplyTimer, static_cast<UINT>(kMinSnapshotApplyMs - since) + 1, nullptr) != 0;
    }
}

void MainWindow::OnSnapshot()
{
    const int64_t start = win32ui::QpcClock::Now();
    last_apply_qpc_ = start;
    std::shared_ptr<const engine::RunSnapshot> snapshot = controller_->TakeLatest();
    if (!snapshot)
    {
        return;
    }
    if (snapshot->generation != ui_generation_)
    {
#if defined(THREAD_SIM_DEV)
        ++snapshots_stale_;
#endif
        return;
    }
    if (snapshot->sequence <= (snapshot_ ? snapshot_->sequence : 0))
    {
        return;
    }
    const bool was_final = snapshot_ && engine::IsTerminal(snapshot_->state);
    snapshot_ = std::move(snapshot);
    table_.SetData(&config_, snapshot_);
    if (settings_.show_all_threads && snapshot_->other_threads)
    {
        table_.SetOtherThreads(std::shared_ptr<const std::vector<engine::OtherThreadSnapshot>>(snapshot_, &*snapshot_->other_threads));
    }
    if (settings_.show_all_threads && snapshot_->other_threads_error)
    {
        SetStatusMessage(L"The other threads could not be sampled: " + snapshot_->other_threads_error->Describe());
    }
    table_.RefreshVisible();
    UpdateDetails();
    if (engine::IsTerminal(snapshot_->state) && !was_final)
    {
        OnRunFinished();
    }
    UpdateCommandStates();
    UpdateStatus();
#if defined(THREAD_SIM_DEV)
    ++snapshots_applied_;
    const double elapsed = ElapsedMs(start);
    snapshot_apply_max_ms_ = std::max(snapshot_apply_max_ms_, elapsed);
    perf_.Event("snapshot_apply", elapsed, "rows", static_cast<long long>(snapshot_->threads.size()));
#endif
}

void MainWindow::OnRunFinished()
{
    if (!controller_->TryReap())
    {
        SetTimer(hwnd_, kReapTimer, 20, nullptr);
    }
    else if (close_pending_)
    {
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;
    }
    else
    {
        SampleOtherThreads();
    }
    if (!close_pending_ && snapshot_->state == engine::RunState::kFailed && snapshot_->failure)
    {
        SetStatusMessage(L"Run failed: " + snapshot_->failure->Describe());
        // avoid running a modal loop while applying the snapshot
        const auto generation = static_cast<LPARAM>(ui_generation_);
        if (!PostMessageW(hwnd_, kRunFailedMessage, 0, generation))
        {
            deferred_.push_back({hwnd_, kRunFailedMessage, 0, generation});
        }
    }
    else if (!close_pending_)
    {
        SetStatusMessage(L"Run " + snapshot_->run_id + L" completed");
    }
}

void MainWindow::AddThread(const std::vector<uint32_t>& selected, bool duplicate)
{
    engine::ThreadConfig thread = duplicate ? config_.threads[selected.front()] : engine::MakeDefaultThread(config_.threads.size());
    if (!duplicate)
    {
        thread.name = engine::NextThreadName(config_);
    }
    else
    {
        const std::wstring stem = thread.name;
        bool taken = true;
        for (int number = 1; taken; ++number)
        {
            const std::wstring suffix = number == 1 ? L" copy" : L" copy " + std::to_wstring(number);
            size_t keep = std::min(stem.size(), engine::kMaxNameLength - suffix.size());
            if (keep < stem.size() && IS_HIGH_SURROGATE(stem[keep - 1]))
            {
                --keep;
            }
            thread.name = stem.substr(0, keep) + suffix;
            // validation compares trimmed names
            const std::wstring trimmed = win32ui::TrimWhitespace(thread.name);
            taken = std::ranges::any_of(config_.threads, [&](const engine::ThreadConfig& other) { return win32ui::TrimWhitespace(other.name) == trimmed; });
        }
    }
    const size_t insert_at = duplicate ? selected.front() + 1 : config_.threads.size();
    config_.threads.insert(config_.threads.begin() + static_cast<ptrdiff_t>(insert_at), std::move(thread));
    thread_keys_.insert(thread_keys_.begin() + static_cast<ptrdiff_t>(insert_at), next_thread_key_++);
    OnConfigChanged(true);
    table_.SelectThread(static_cast<int>(insert_at), true);
    OnSelectionChanged();
}

void MainWindow::RemoveThreads(const std::vector<uint32_t>& selected)
{
    for (uint32_t thread : selected | std::views::reverse)
    {
        config_.threads.erase(config_.threads.begin() + thread);
        thread_keys_.erase(thread_keys_.begin() + thread);
    }
    OnConfigChanged(true);
    const int next = std::min<int>(static_cast<int>(selected.front()), static_cast<int>(config_.threads.size()) - 1);
    if (next >= 0)
    {
        table_.SelectThread(next, true);
    }
    OnSelectionChanged();
}

void MainWindow::MoveThread(uint32_t thread, int delta)
{
    const int from = static_cast<int>(thread);
    const int to = from + delta;
    std::swap(config_.threads[static_cast<size_t>(from)], config_.threads[static_cast<size_t>(to)]);
    std::swap(thread_keys_[static_cast<size_t>(from)], thread_keys_[static_cast<size_t>(to)]);
    OnConfigChanged(true);
    table_.SelectThread(to, true);
    OnSelectionChanged();
}

void MainWindow::ShowContextMenu(POINT screen)
{
    HMENU menu = CreatePopupMenu();
    Append(menu, cmd::kEditCopy, L"&Copy");
    Append(menu, cmd::kEditCopyIds, L"Copy &TIDs");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    Append(menu, cmd::kThreadRename, L"Re&name");
    Append(menu, cmd::kThreadActive, L"Activ&e");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(BuildActivityMenu()), L"Activit&y");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(BuildPriorityMenu()), L"&Priority");
    Append(menu, cmd::kThreadBoost, L"Priority &boost");
    Append(menu, cmd::kThreadSharedMutex, L"Shared mute&x");
    Append(menu, cmd::kThreadAffinity, L"A&ffinity...");
    Append(menu, cmd::kThreadCpuSets, L"CPU &Sets...");
    Append(menu, cmd::kThreadIdeal, L"&Ideal processor...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    Append(menu, cmd::kRunSuspend, L"S&uspend");
    Append(menu, cmd::kRunResume, L"&Resume");
    Append(menu, cmd::kRunStopSelected, L"St&op");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    Append(menu, cmd::kThreadAdd, L"&Add");
    Append(menu, cmd::kThreadDuplicate, L"Dup&licate");
    Append(menu, cmd::kThreadRemove, L"Re&move");
    Append(menu, cmd::kThreadMoveUp, L"Mo&ve up");
    Append(menu, cmd::kThreadMoveDown, L"Move do&wn");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    Append(menu, cmd::kThreadDetails, L"&Details");
    const int command = win32ui::TrackContextMenu(menu, screen, hwnd_);
    if (command && hwnd_)
    {
        OnCommand(command);
    }
}

std::wstring MainWindow::ToolTipText(int command) const
{
    if (command == cmd::kRunStart)
    {
        return L"Start, " + (config_.duration_s ? DescribeDuration(*config_.duration_s) : std::wstring(L"unlimited")) + L", samples every " + DescribeInterval(config_.sample_interval_ms);
    }
    const auto button = std::ranges::find(kToolButtons, command, &ToolButton::command);
    return button != std::end(kToolButtons) && button->tip ? button->tip : L"";
}

void MainWindow::ShowDurationMenu(const RECT& button)
{
    // menu bar owns the popup
    const int command = win32ui::TrackDropdownMenu(menu_.duration_menu(), button, hwnd_);
    if (command && hwnd_)
    {
        OnCommand(command);
    }
}

bool MainWindow::ThreadSettingEditable(const std::vector<uint32_t>& selected) const
{
    if (selected.empty() || controller_->busy())
    {
        return false;
    }
    return std::ranges::all_of(selected, [&](uint32_t thread) { return thread < config_.threads.size(); });
}

bool MainWindow::RunLive() const
{
    return snapshot_ && (snapshot_->state == engine::RunState::kStarting || snapshot_->state == engine::RunState::kActive);
}

bool MainWindow::ThreadPolicyEditable(const std::vector<uint32_t>& selected) const
{
    if (!controller_->busy())
    {
        return ThreadSettingEditable(selected);
    }
    // live changes use config order at start, independent of table sorting
    if (selected.empty() || !RunLive() || config_.threads.size() != run_config_.threads.size())
    {
        return false;
    }
    return std::ranges::all_of(selected, [&](uint32_t thread) {
        return thread < run_config_.threads.size() && run_config_.threads[thread].active;
    });
}

void MainWindow::ApplyLivePolicy(const std::vector<uint32_t>& threads)
{
    if (!RunLive())
    {
        return;
    }
    for (uint32_t thread : threads)
    {
        if (thread < config_.threads.size())
        {
            controller_->ApplyThreadPolicy(thread, config_.threads[thread].scheduling, config_.threads[thread].affinity);
        }
    }
    controller_->RequestSample();
}

void MainWindow::SetThreadRelativePriority(const std::vector<uint32_t>& selected, engine::RelativeThreadPriority relative_priority)
{
    for (uint32_t thread : selected)
    {
        config_.threads[thread].scheduling.relative_priority = relative_priority;
    }
    OnConfigChanged(false);
    ApplyLivePolicy(selected);
}

void MainWindow::ToggleThreadPriorityBoost(const std::vector<uint32_t>& selected)
{
    const int lead = RepresentativeThread(selected);
    const bool enable = lead < 0 || !config_.threads[static_cast<size_t>(lead)].scheduling.priority_boost_enabled;
    for (uint32_t thread : selected)
    {
        config_.threads[thread].scheduling.priority_boost_enabled = enable;
    }
    OnConfigChanged(false);
    ApplyLivePolicy(selected);
}

void MainWindow::ToggleThreadSharedMutex(const std::vector<uint32_t>& selected)
{
    const int lead = RepresentativeThread(selected);
    const bool use = lead < 0 || !config_.threads[static_cast<size_t>(lead)].uses_shared_mutex;
    for (uint32_t thread : selected)
    {
        config_.threads[thread].uses_shared_mutex = use;
    }
    OnConfigChanged(false);
}

void MainWindow::ToggleThreadActive(const std::vector<uint32_t>& threads)
{
    if (threads.empty())
    {
        return;
    }
    const int lead = RepresentativeThread(threads);
    if (lead < 0)
    {
        return;
    }
    const bool active = !config_.threads[static_cast<size_t>(lead)].active;
    for (uint32_t thread : threads)
    {
        config_.threads[thread].active = active;
    }
    table_.RedrawCheckBoxes(threads);
    OnConfigChanged(false);
}

void MainWindow::SetThreadActivityLevel(const std::vector<uint32_t>& selected, engine::ActivityLevel level)
{
    for (uint32_t thread : selected)
    {
        config_.threads[thread].activity.work_percent = engine::ActivityLevelWork(level);
    }
    OnConfigChanged(false);
}

void MainWindow::EditThreadActivity(const std::vector<uint32_t>& selected, engine::Field focus)
{
    const int focused = RepresentativeThread(selected);
    if (ShowActivityDialog(hwnd_, &config_, selected, focused, focus) && hwnd_)
    {
        OnConfigChanged(false);
    }
}

void MainWindow::RenameThread(int thread, std::wstring name)
{
    if (thread < 0 || static_cast<size_t>(thread) >= config_.threads.size() || controller_->busy())
    {
        return;
    }
    name = win32ui::TrimWhitespace(name);
    if (name.empty() || name == config_.threads[static_cast<size_t>(thread)].name)
    {
        return;
    }
    config_.threads[static_cast<size_t>(thread)].name = std::move(name);
    OnConfigChanged(false);
}

void MainWindow::EditThreadAffinity(const std::vector<uint32_t>& selected, int command)
{
    const int focused = RepresentativeThread(selected);
    if (focused < 0)
    {
        return;
    }
    const engine::ThreadAffinityConfig& current = config_.threads[static_cast<size_t>(focused)].affinity;
    PickerOptions options;
    options.mode = command == cmd::kThreadAffinity ? PickerMode::kGroupAffinity : command == cmd::kThreadCpuSets ? PickerMode::kCpuSets
                                                                                                                 : PickerMode::kSingleProcessor;
    const std::wstring scope = selected.size() == 1 ? config_.threads[static_cast<size_t>(focused)].name : std::to_wstring(selected.size()) + L" threads";
    options.title = (command == cmd::kThreadAffinity ? L"Affinity of " : command == cmd::kThreadCpuSets ? L"CPU Sets of "
                                                                                                        : L"Ideal processor of ") +
                    scope;
    options.run_live = [this] { return RunLive(); };
    PickerSelection initial;
    initial.group = current.group_affinity.group;
    initial.mask = current.mode == engine::AffinityMode::kGroupAffinity ? current.group_affinity.mask : 0;
    initial.selected_cpu_set_ids = current.mode == engine::AffinityMode::kCpuSets ? current.selected_cpu_set_ids : std::vector<uint32_t>{};
    // the picker would preserve unlisted cpu set ids
    std::erase_if(initial.selected_cpu_set_ids, [this](uint32_t id) { return environment_.topology.FindCpuSet(id) == nullptr; });
    initial.processor = current.ideal_processor;
    initial.has_processor = current.ideal_processor_enabled;
    auto apply = [command, selected](engine::RunConfig& config, const PickerSelection& picked) {
        for (uint32_t thread : selected)
        {
            engine::ThreadAffinityConfig& affinity_config = config.threads[thread].affinity;
            if (command == cmd::kThreadAffinity)
            {
                affinity_config.group_affinity.group = picked.group;
                affinity_config.group_affinity.mask = picked.mask;
                if (picked.mask != 0)
                {
                    affinity_config.mode = engine::AffinityMode::kGroupAffinity;
                }
                else if (affinity_config.mode == engine::AffinityMode::kGroupAffinity)
                {
                    affinity_config.mode = engine::AffinityMode::kDefault;
                }
            }
            else if (command == cmd::kThreadCpuSets)
            {
                affinity_config.selected_cpu_set_ids = picked.selected_cpu_set_ids;
                if (!picked.selected_cpu_set_ids.empty())
                {
                    affinity_config.mode = engine::AffinityMode::kCpuSets;
                }
                else if (affinity_config.mode == engine::AffinityMode::kCpuSets)
                {
                    affinity_config.mode = engine::AffinityMode::kDefault;
                }
            }
            else
            {
                affinity_config.ideal_processor_enabled = picked.has_processor;
                if (picked.has_processor)
                {
                    affinity_config.ideal_processor = picked.processor;
                }
            }
        }
    };
    options.validate = [this, apply, selected](const PickerSelection& picked) {
        engine::RunConfig copy = config_;
        apply(copy, picked);
        std::vector<std::wstring> errors;
        const auto process = platform::QueryProcessSettings();
        for (const auto& issue : engine::Validate(copy, environment_.topology, process ? process.value() : platform::ProcessSettings{}).issues)
        {
            if (issue.severity != engine::IssueSeverity::kError || issue.thread < 0 || std::ranges::find(selected, static_cast<uint32_t>(issue.thread)) == selected.end())
            {
                continue;
            }
            switch (issue.field)
            {
            case engine::Field::kGroupAffinityGroup:
            case engine::Field::kGroupAffinityMask:
            case engine::Field::kSelectedCpuSets:
            case engine::Field::kIdealProcessor:
                break;
            default:
                continue;
            }
            const std::wstring text = (selected.size() > 1 ? copy.threads[static_cast<size_t>(issue.thread)].name + L": " : L"") + issue.message;
            if (std::ranges::find(errors, text) == errors.end())
            {
                errors.push_back(text);
            }
        }
        return errors;
    };
    const auto picked = ShowProcessorPicker(hwnd_, options, environment_.topology, initial);
    if (!picked || !hwnd_)
    {
        return;
    }
    apply(config_, *picked);
    OnConfigChanged(false);
    ApplyLivePolicy(selected);
}

void MainWindow::FocusFirstIssue()
{
    const auto entry = std::ranges::find(validation_.issues, engine::IssueSeverity::kError, &engine::ValidationIssue::severity);
    if (entry == validation_.issues.end())
    {
        return;
    }
    // a selection notification can finish a rename and replace the issues
    const int thread = entry->thread;
    const engine::Field field = entry->field;
    if (thread < 0)
    {
        if (field == engine::Field::kRunDuration || field == engine::Field::kSampleInterval)
        {
            OnCommand(field == engine::Field::kRunDuration ? cmd::kRunDurationCustom : cmd::kViewUpdateSpeedCustom);
        }
        else if (field == engine::Field::kThreadActive)
        {
            const int selected = RepresentativeThread(table_.SelectedThreads());
            table_.SelectThread(selected >= 0 ? selected : 0, selected < 0);
            SetFocus(table_.hwnd());
        }
        return;
    }
    table_.SelectThread(thread, true);
    OnSelectionChanged();
    switch (field)
    {
    case engine::Field::kThreadName:
        table_.BeginRename(thread);
        return;
    case engine::Field::kGroupAffinityGroup:
    case engine::Field::kGroupAffinityMask:
        EditThreadAffinity(table_.SelectedThreads(), cmd::kThreadAffinity);
        return;
    case engine::Field::kSelectedCpuSets:
        EditThreadAffinity(table_.SelectedThreads(), cmd::kThreadCpuSets);
        return;
    case engine::Field::kIdealProcessor:
        EditThreadAffinity(table_.SelectedThreads(), cmd::kThreadIdeal);
        return;
    case engine::Field::kWorkPercent:
    case engine::Field::kPeriod:
    case engine::Field::kWaitableTimerKind:
        EditThreadActivity(table_.SelectedThreads(), field);
        return;
    default:
        return;
    }
}

void MainWindow::ShowAbout()
{
    win32ui::AboutSpec spec;
    spec.title = L"About ThreadSim";
    spec.rows = {
        L"\u00a9 nohuto 2026",
        L"Repository: <a href=\"https://github.com/nohuto/thread-sim\">https://github.com/nohuto/thread-sim</a>",
        L"Discord: <a href=\"https://discord.noverse.dev\">https://discord.noverse.dev</a>",
        L"Website: <a href=\"https://www.noverse.dev/\">https://www.noverse.dev/</a>",
        L"Email: <a href=\"mailto:contact@noverse.dev\">contact@noverse.dev</a>",
    };
    if (const DWORD error = win32ui::ShowAbout(hwnd_, spec); error != 0)
    {
        ShowError(hwnd_, L"About", L"The dialog could not be shown.", platform::Win32Error(error, L"Create dialog"));
    }
}

void MainWindow::SetProcessPriorityClass(DWORD priority_class)
{
    platform::Result<DWORD> applied = priority_class;
    const auto apply = [&] { return platform::SetProcessPriorityClassValue(priority_class, &applied); };
    const auto value = [&] { return applied ? platform::PriorityClassLabel(applied.value()) : L"Unknown, " + applied.error().Describe(); };
    const platform::Status status = RunLive() ? controller_->ApplyProcessChange(L"priority_class", value, apply) : apply();
    if (!status)
    {
        ShowError(hwnd_, L"Priority Class", L"The priority class could not be set.", status.error());
        return;
    }
    if (!applied)
    {
        SetStatusMessage(L"Priority class set, reading it back failed: " + applied.error().Describe());
    }
    else if (applied.value() != priority_class)
    {
        SetStatusMessage(L"Windows set " + platform::PriorityClassLabel(applied.value()) + L", " + platform::PriorityClassLabel(priority_class) + L" needs SeIncreaseBasePriorityPrivilege");
    }
}

void MainWindow::EditProcessPlacement(int command)
{
    const auto current = platform::QueryProcessSettings();
    const bool affinity = command == cmd::kProcessAffinity;
    const wchar_t* title = affinity ? L"Process affinity" : L"Process CPU Sets";
    if (!current)
    {
        ShowError(hwnd_, title, L"The process settings could not be read.", current.error());
        return;
    }
    PickerOptions options;
    options.mode = affinity ? PickerMode::kGroupAffinity : PickerMode::kCpuSets;
    options.title = title;
    PickerSelection initial;
    initial.group = current->group;
    initial.mask = current->affinity;
    initial.selected_cpu_set_ids = current->default_cpu_set_ids;
    const auto picked = ShowProcessorPicker(hwnd_, options, environment_.topology, initial);
    if (!picked || !hwnd_)
    {
        return;
    }
    platform::Status status;
    if (affinity)
    {
        if (picked->group != current->group)
        {
            SetStatusMessage(L"The process affinity applies to its primary group " + std::to_wstring(current->group));
            return;
        }
        const uint64_t mask = picked->mask ? picked->mask : current->system_affinity;
        // with the full mask already read the default multigroup state stays untouched
        if (mask == current->affinity)
        {
            return;
        }
        const auto apply = [&] { return platform::SetProcessAffinity(mask); };
        status = RunLive() ? controller_->ApplyProcessChange(L"process_affinity", [&] { return platform::DescribeGroupAffinity(current->group, mask); }, apply) : apply();
    }
    else
    {
        const std::vector<uint32_t>& ids = picked->selected_cpu_set_ids;
        std::vector<uint32_t> assigned = current->default_cpu_set_ids;
        std::ranges::sort(assigned);
        if (ids == assigned)
        {
            return;
        }
        const auto apply = [&] { return platform::SetProcessDefaultCpuSetIds(ids); };
        status = RunLive() ? controller_->ApplyProcessChange(L"process_default_cpu_sets", [&] { return DescribeCpuSetIds(ids); }, apply) : apply();
    }
    if (!status)
    {
        ShowError(hwnd_, title, L"The setting could not be applied.", status.error());
        return;
    }
    if (affinity && !picked->mask)
    {
        SetStatusMessage(L"The process affinity is set to all processors of group " + std::to_wstring(current->group));
    }
    RefreshEnvironment();
}

void MainWindow::RefreshEnvironment()
{
    if (auto fresh = platform::QueryTopology())
    {
        environment_.topology = std::move(fresh).value();
    }
    Revalidate();
}

void MainWindow::ShowAllThreads(bool show)
{
    settings_.show_all_threads = show;
    controller_->SetSampleOtherThreads(show);
    if (show && controller_->busy())
    {
        controller_->RequestSample();
        return;
    }
    SampleOtherThreads();
    if (!show)
    {
        table_.SetOtherThreads(nullptr);
        table_.RefreshVisible();
        UpdateStatus();
    }
}

void MainWindow::SampleOtherThreads()
{
    if (!settings_.show_all_threads || controller_->busy() || other_sampling_paused_)
    {
        KillTimer(hwnd_, kOtherThreadsTimer);
        other_threads_interval_ms_ = 0;
        // cached handles keep exited thread objects alive
        other_sampler_.Reset();
        return;
    }
#if defined(THREAD_SIM_DEV)
    const int64_t start = win32ui::QpcClock::Now();
#endif
    if (auto sampled = other_sampler_.Sample({}))
    {
#if defined(THREAD_SIM_DEV)
        perf_.Event("other_threads_query", ElapsedMs(start), "nt_query_us", win32ui::QpcClock::TicksToMicroseconds(other_sampler_.last_query_ticks()));
#endif
        table_.SetOtherThreads(std::make_shared<const std::vector<engine::OtherThreadSnapshot>>(std::move(sampled).value()));
        table_.RefreshVisible(true);
        UpdateStatus();
#if defined(THREAD_SIM_DEV)
        perf_.Event("other_threads_sample", ElapsedMs(start));
#endif
    }
    else
    {
        SetStatusMessage(L"The other threads could not be sampled: " + sampled.error().Describe());
    }
    other_threads_interval_ms_ = std::max(config_.sample_interval_ms, kIdleOtherThreadsMs);
    SetTimer(hwnd_, kOtherThreadsTimer, other_threads_interval_ms_, nullptr);
}

void MainWindow::FollowSampleInterval()
{
    if (other_threads_interval_ms_ != 0 && other_threads_interval_ms_ != std::max(config_.sample_interval_ms, kIdleOtherThreadsMs))
    {
        SampleOtherThreads();
    }
}

void MainWindow::SaveSettings(bool report_failure)
{
    if (environment_.data_dir.empty() || !hwnd_)
    {
        return;
    }
    bool maximized = false;
    // session end can arrive during a startup dialog before the frame is shown
    if (IsWindowVisible(hwnd_) && win32ui::CaptureNormalRect(hwnd_, &settings_.window, &maximized))
    {
        settings_.has_window = true;
        settings_.window_dpi = win32ui::DpiOverride() ? GetDpiForWindow(hwnd_) : dpi_;
        settings_.maximized = maximized;
    }
    if (!win32ui::DpiOverride())
    {
        settings_.column_widths_dip = table_.ColumnWidthsDip(dpi_);
    }
    const platform::Status status = SaveUiSettings(win32ui::JoinPath(environment_.data_dir, kSettingsFile), settings_);
    if (!status && report_failure)
    {
        ShowError(hwnd_, L"Save settings", L"The settings could not be saved.", status.error());
    }
}

}
