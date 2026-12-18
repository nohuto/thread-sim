// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/main_window.h"

#include "frame/window_detail.h"
#include "platform/clock.h"
#include "resource.h"

#include <win32ui/gdi/fonts.h>
#include <win32ui/gdi/icon_loader.h>
#include <win32ui/list_view/list_view.h>
#include <win32ui/theme/theme.h>
#include <win32ui/window.h>
#include <win32ui/window_metrics.h>

#include <algorithm>

namespace thread_sim::frame
{

using namespace window_detail;

LRESULT CALLBACK MainWindow::TableProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data)
{
    const auto* window = reinterpret_cast<const MainWindow*>(data);
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(hwnd, TableProc, id);
    }
    else if (hwnd != window->table_.hwnd())
    {
        if (message == WM_CONTEXTMENU && window->InputBlocked())
        {
            return 0;
        }
    }
    else if (message == WM_ENTERMENULOOP || message == WM_EXITMENULOOP)
    {
        // the list owns the header popup, the frame handles close
        SendMessageW(window->hwnd_, message, wparam, lparam);
    }
    else if (message == WM_NOTIFY)
    {
        const auto* header = reinterpret_cast<const NMHDR*>(lparam);
        const bool divider = header->code == HDN_BEGINTRACKW || header->code == HDN_ENDTRACKW || header->code == HDN_DIVIDERDBLCLICKW;
        if (divider && window->InputBlocked() && header->hwndFrom == ListView_GetHeader(hwnd))
        {
            return TRUE;
        }
    }
    else if (message == WM_COMMAND && lparam && window->InputBlocked())
    {
        const HWND button = reinterpret_cast<HWND>(lparam);
        // grid is the only toolbar without a control id, it toggles before notification
        if (button == GetDlgItem(window->hwnd_, 0) && win32ui::ClassIs(button, TOOLBARCLASSNAMEW) &&
            SendMessageW(button, TB_COMMANDTOINDEX, LOWORD(wparam), 0) == 0)
        {
            SendMessageW(button, TB_CHECKBUTTON, LOWORD(wparam), MAKELPARAM(win32ui::AllListGridLines(), 0));
            return 0;
        }
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

bool MainWindow::CreateChildren()
{
    dpi_ = win32ui::WindowDpi(hwnd_);
    fonts_.Create(dpi_);
    if (menu_.Build(hwnd_) != ERROR_SUCCESS)
    {
        return false;
    }
    CreateToolbar();
    win32ui::SetAllListGridLines(settings_.show_grid_lines);
    win32ui::SetListGridIcons(IDI_LIST_GRID_DARK, IDI_LIST_GRID_LIGHT);
    win32ui::SetListGridChanged([](void* context, bool shown) {
        auto* window = static_cast<MainWindow*>(context);
        window->settings_.show_grid_lines = shown;
        window->SaveSettings();
    },
                                this);
    if (!table_.Create(hwnd_, ids::kThreadTable))
    {
        return false;
    }
    for (HWND control : {table_.hwnd(), ListView_GetHeader(table_.hwnd())})
    {
        if (!SetWindowSubclass(control, TableProc, 1, reinterpret_cast<DWORD_PTR>(this)))
        {
            return false;
        }
    }
    status_hooks_.frame = win32ui::ThemeDialogHooks();
    status_hooks_.context = this;
    // other parts show their full text when truncated
    status_hooks_.part_tip = [](void* context, int part) { return part == 0 ? static_cast<const MainWindow*>(context)->RunTipText() : std::wstring(); };
    status_hooks_.message_ended = [](void* context) { static_cast<MainWindow*>(context)->UpdateStatus(); };
    status_ = win32ui::CreateStatusBar(hwnd_, ids::kStatusBar, L"Status", &status_hooks_);
    win32ui::SetStatusParts(status_, {{L"Stopping 99999.9 of 86400 s"}, {L"256 threads, 256 active, 256 selected"}, {L"PID 999999, Below normal, CPU 9999.9 %"}, {L"", 0, true}});

    children_ready_ = true;
    ShowBars();
    ApplyFontsAndMetrics();
    table_.SetColumnWidths(settings_.column_widths_dip, dpi_);
    ApplyTheme();
    post_target_.store(hwnd_, std::memory_order_release);

    Revalidate();
    ResetThreadKeys();
    table_.SetData(&config_, nullptr);
    table_.RefreshAll();
    table_.SelectThread(0, true);
    UpdateTitle();
    OnSelectionChanged();
    return true;
}

void MainWindow::CreateToolbar()
{
    toolbar_hooks_.frame = win32ui::ThemeDialogHooks();
    toolbar_hooks_.context = this;
    toolbar_hooks_.icon = [](void*, int command, UINT dpi) -> HICON {
        const auto button = std::ranges::find(kToolButtons, command, &ToolButton::command);
        return button != std::end(kToolButtons) ? win32ui::LoadIconResource(button->icon, dpi) : nullptr;
    };
    toolbar_hooks_.tip = [](void* context, int command) { return static_cast<const MainWindow*>(context)->ToolTipText(command); };
    toolbar_hooks_.shortcut = ShortcutText;
    toolbar_hooks_.dropdown = [](void* context, int command, RECT button) {
        if (command == cmd::kRunStart)
        {
            static_cast<MainWindow*>(context)->ShowDurationMenu(button);
        }
    };
    std::vector<win32ui::ToolbarButton> buttons;
    for (const auto& button : kToolButtons)
    {
        buttons.push_back({button.command, button.text ? button.text : L"", button.command == cmd::kRunStart});
    }
    toolbar_ = win32ui::CreateToolbar(hwnd_, ids::kToolbar, L"Toolbar", &toolbar_hooks_, buttons);
}

void MainWindow::ReplaceFonts(UINT dpi)
{
    win32ui::FontSet next;
    next.Create(dpi);
    std::swap(fonts_, next);
    ApplyFontsAndMetrics();
}

void MainWindow::ApplyFontsAndMetrics()
{
    win32ui::ReapplyFonts(hwnd_, fonts_.ui());
    menu_.bar().ApplyTheme();
}

void MainWindow::ApplyTheme()
{
#if defined(THREAD_SIM_DEV)
    const int64_t start = platform::QpcClock::Now();
#endif
    menu_.bar().ApplyTheme();
    win32ui::ReapplyTheme(hwnd_);
#if defined(THREAD_SIM_DEV)
    perf_.Event("theme_apply", ElapsedMs(start), "dark", win32ui::ThemeDark() ? 1 : 0);
#endif
}

void MainWindow::Layout()
{
    if (!hwnd_ || !children_ready_ || IsIconic(hwnd_))
    {
        return;
    }
    RECT client = {};
    GetClientRect(hwnd_, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    laid_out_ = true;
    // toolbar and table move without redraw, so no pixels are copied from moved siblings
    const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW;
    const int toolbar_height = settings_.show_toolbar ? win32ui::ToolbarHeight(toolbar_) : 0;
    SetWindowPos(toolbar_, nullptr, 0, 0, width, toolbar_height, flags);
    SendMessageW(status_, WM_SIZE, 0, 0);
    RECT status_rect = {};
    GetWindowRect(status_, &status_rect);
    const int status_height = settings_.show_status_bar ? status_rect.bottom - status_rect.top : 0;
    SetWindowPos(table_.hwnd(), nullptr, 0, toolbar_height, width, std::max(0, height - status_height - toolbar_height), flags);
    UpdateStatus();
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_UPDATENOW);
}

void MainWindow::ShowBars()
{
    if (!settings_.show_toolbar && GetFocus() == toolbar_)
    {
        SetFocus(table_.hwnd());
    }
    ShowWindow(toolbar_, settings_.show_toolbar ? SW_SHOWNA : SW_HIDE);
    ShowWindow(status_, settings_.show_status_bar ? SW_SHOWNA : SW_HIDE);
    Layout();
}

void MainWindow::OnDpiChanged(UINT dpi, const RECT* suggested)
{
    dpi_ = dpi;
    ReplaceFonts(dpi_);
    laid_out_ = false;
    win32ui::ApplySuggestedRect(hwnd_, suggested);
    if (!laid_out_)
    {
        Layout();
    }
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

}
