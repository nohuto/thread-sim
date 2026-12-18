// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/application.h"

#include "frame/main_window.h"
#include "frame/processor_picker.h"
#include "platform/file_io.h"
#include "resource.h"

#include <win32ui/dialog/dialog_window.h>
#include <win32ui/gdi/fonts.h>
#include <win32ui/system/app_runtime.h>
#include <win32ui/system/paths.h>
#include <win32ui/system/worker.h>
#include <win32ui/theme/theme.h>
#include <win32ui/window_metrics.h>

#include <commctrl.h>

namespace thread_sim::frame
{

namespace
{

int Fail(const std::wstring& text)
{
    MessageBoxW(nullptr, text.c_str(), L"ThreadSim", MB_OK | MB_ICONERROR);
    return 3;
}

LRESULT CALLBACK DialogMenuProc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR)
{
    if (message == WM_NCDESTROY)
    {
        RemoveWindowSubclass(dialog, DialogMenuProc, id);
    }
    else if (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)
    {
        GUITHREADINFO info = {sizeof(info)};
        if (GetGUIThreadInfo(GetCurrentThreadId(), &info) && GetAncestor(info.hwndMenuOwner, GA_ROOT) == dialog)
        {
            EndMenu();
        }
    }
    return DefSubclassProc(dialog, message, wparam, lparam);
}

void PrepareDialog(HWND dialog)
{
    if (!win32ui::ModalDepth() || !FindWindowExW(dialog, nullptr, WC_LISTVIEWW, nullptr))
    {
        return;
    }
    if (!SetWindowSubclass(dialog, DialogMenuProc, 1, 0))
    {
        SetLastError(ERROR_FUNCTION_FAILED);
        win32ui::EndDialogWindow(dialog, -1);
    }
}

}

int RunApplication(HINSTANCE instance, const AppOptions& options, int show_command)
{
    win32ui::NameThread(GetCurrentThread(), L"GUIThread");
    const win32ui::GuiRuntime runtime;
    if (!runtime.com_ok())
    {
        return Fail(L"COM initialization failed.");
    }

    ApplicationEnvironment environment;
    environment.data_dir = options.data_dir.empty() ? platform::DefaultDataDirectory() : options.data_dir;
    if (!environment.data_dir.empty())
    {
        if (const DWORD code = win32ui::EnsureDirectory(environment.data_dir.c_str()); code != ERROR_SUCCESS)
        {
            if (!options.data_dir.empty())
            {
                auto error = code == ERROR_ALREADY_EXISTS ? platform::ValidationError(L"Create directory", L"The path exists but is not a directory.")
                                                          : platform::Win32Error(code, L"Create directory");
                return Fail(L"The data directory cannot be used:\n" + error.WithContext(environment.data_dir).Describe());
            }
            environment.data_dir.clear();
        }
    }

#if defined(THREAD_SIM_DEV)
    if (options.dev_dpi)
    {
        win32ui::SetDpiOverride(options.dev_dpi);
    }
    if (options.dev_font_points)
    {
        LOGFONTW font = win32ui::MessageFontLogFont(0);
        font.lfHeight = win32ui::FontHeight(options.dev_font_points);
        win32ui::SetCustomFont(&font);
    }
    SetDevProcessorGroups(options.dev_groups);
#endif
    if (auto topology = platform::QueryTopology())
    {
        environment.topology = std::move(topology).value();
    }
    else
    {
        // without topology, affinities cannot be validated, keep the app open and report it
        environment.topology_warning = L"Processor topology query failed: " + topology.error().Describe();
        environment.topology.source_label = L"unavailable";
    }

    static auto theme = *win32ui::ThemeDialogHooks();
    theme.prepare = PrepareDialog;
    win32ui::RegisterDialogClass(instance, L"thread-sim.Dialog", &theme, IDI_APPICON);
    MainWindow window(instance, std::move(environment));
    if (!window.Create(options, show_command))
    {
        // a queued quit message from failed creation would close the error box unseen
        MSG quit;
        PeekMessageW(&quit, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE);
        return Fail(L"The main window could not be created.");
    }
#if defined(THREAD_SIM_DEV)
    bool idle_logged = false;
#endif
    MSG message = {};
    for (;;)
    {
        // peek can dispatch a sent message that runs a modal loop and leaves the queue empty
        if (!window.TakeDeferred(&message) && !PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) && !window.TakeDeferred(&message))
        {
#if defined(THREAD_SIM_DEV)
            if (!idle_logged)
            {
                idle_logged = true;
                window.perf().Event("first_idle_since_process_start", MsSinceProcessStart());
            }
#endif
            WaitMessage();
            continue;
        }
        if (message.message == WM_QUIT)
        {
            return static_cast<int>(message.wParam);
        }
        if (window.PreTranslate(&message))
        {
            continue;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

}
