// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/main_menu.h"

#include "engine/config.h"
#include "engine/snapshot.h"
#include "frame/control_ids.h"
#include "frame/formatting.h"
#include "platform/environment.h"

#include <win32ui/main_window.h>
#include <win32ui/menu/popup_menu.h>

namespace thread_sim::frame
{

void Append(HMENU menu, int command, const wchar_t* text)
{
    win32ui::AppendMenuItem(menu, MF_STRING, static_cast<UINT_PTR>(command), text, ShortcutText(command));
}

namespace
{

void Separator(HMENU menu)
{
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
}

void AppendRadio(HMENU menu, int command, const std::wstring& text)
{
    win32ui::AppendRadioItem(menu, static_cast<UINT_PTR>(command), text.c_str());
}

constexpr win32ui::Shortcut kShortcuts[] = {
    {cmd::kFileNew, FCONTROL, 'N', L"Ctrl+N"},
    {cmd::kFileOpen, FCONTROL, 'O', L"Ctrl+O"},
    {cmd::kFileSave, FCONTROL, 'S', L"Ctrl+S"},
    {cmd::kFileSaveAs, FCONTROL | FSHIFT, 'S', L"Ctrl+Shift+S"},
    {cmd::kFileExport, FCONTROL, 'E', L"Ctrl+E"},
    {cmd::kEditCopy, FCONTROL, 'C', L"Ctrl+C"},
    {cmd::kEditCopyIds, FCONTROL | FSHIFT, 'C', L"Ctrl+Shift+C"},
    {cmd::kEditSelectAll, FCONTROL, 'A', L"Ctrl+A"},
    {cmd::kThreadAdd, 0, VK_INSERT, L"Ins"},
    {cmd::kThreadDuplicate, FCONTROL, 'D', L"Ctrl+D"},
    {cmd::kThreadRemove, 0, VK_DELETE, L"Del"},
    {cmd::kThreadMoveUp, FALT, VK_UP, L"Alt+Up"},
    {cmd::kThreadMoveDown, FALT, VK_DOWN, L"Alt+Down"},
    {cmd::kThreadRename, 0, VK_F2, L"F2"},
    // no accelerator, the incremental list search needs space
    {cmd::kThreadActive, 0, 0, L"Space"},
    {cmd::kThreadDetails, FALT, VK_RETURN, L"Alt+Enter"},
    {cmd::kViewRefresh, 0, VK_F5, L"F5"},
    {cmd::kRunStart, FCONTROL, VK_F5, L"Ctrl+F5"},
    {cmd::kRunSuspend, 0, VK_F7, L"F7"},
    {cmd::kRunResume, 0, VK_F8, L"F8"},
    {cmd::kRunStopSelected, FCONTROL | FSHIFT, VK_F5, L"Ctrl+Shift+F5"},
    {cmd::kRunStopAll, FSHIFT, VK_F5, L"Shift+F5"},
};

} // namespace

const wchar_t* ShortcutText(int command)
{
    return win32ui::ShortcutText(kShortcuts, command);
}

std::wstring CustomValueMenuText(std::wstring_view value)
{
    if (value.empty())
    {
        return L"&Custom...";
    }
    std::wstring text = L"&Custom (";
    text.append(value).append(L")...");
    return text;
}

HMENU BuildActivityMenu()
{
    constexpr const wchar_t* kTexts[] = {L"&Low", L"&Medium", L"&Busy", L"Ma&ximum"};
    HMENU menu = CreatePopupMenu();
    for (int command = cmd::kThreadActivityFirst; command <= cmd::kThreadActivityLast; ++command)
    {
        const int index = command - cmd::kThreadActivityFirst;
        const auto work = engine::ActivityLevelWork(static_cast<engine::ActivityLevel>(index));
        AppendRadio(menu, command, std::wstring(kTexts[index]) + L" (" + std::to_wstring(work) + L" %)");
    }
    Separator(menu);
    AppendRadio(menu, cmd::kThreadActivityCustom, L"&Custom...");
    return menu;
}

HMENU BuildPriorityMenu()
{
    HMENU menu = CreatePopupMenu();
    int command = cmd::kThreadPriorityFirst;
    for (const auto& priority : engine::kRelativeThreadPriorityNames)
    {
        AppendRadio(menu, command++, engine::DescribeRelativePriority(static_cast<int32_t>(priority.value)));
    }
    return menu;
}

DWORD MainMenu::Build(HWND window, bool portable)
{
    HMENU bar = CreateMenu();
    HMENU file = CreatePopupMenu();
    Append(file, cmd::kFileNew, L"&New");
    Append(file, cmd::kFileOpen, L"&Open...");
    Append(file, cmd::kFileSave, L"&Save");
    Append(file, cmd::kFileSaveAs, L"Save &as...");
    Separator(file);
    Append(file, cmd::kFileExport, L"&Export results...");
    Separator(file);
    if (portable)
    {
        Append(file, cmd::kFilePortableData, L"Store &data next to ThreadSim");
        Separator(file);
    }
    Append(file, cmd::kFileExit, L"E&xit");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"&File");

    HMENU edit = CreatePopupMenu();
    Append(edit, cmd::kEditCopy, L"&Copy");
    Append(edit, cmd::kEditCopyIds, L"Copy &TIDs");
    Append(edit, cmd::kEditSelectAll, L"Select &all");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(edit), L"&Edit");

    HMENU threads = CreatePopupMenu();
    Append(threads, cmd::kThreadAdd, L"&Add");
    Append(threads, cmd::kThreadDuplicate, L"&Duplicate");
    Append(threads, cmd::kThreadRemove, L"&Remove");
    Separator(threads);
    Append(threads, cmd::kThreadMoveUp, L"Move &up");
    Append(threads, cmd::kThreadMoveDown, L"Move do&wn");
    Separator(threads);
    Append(threads, cmd::kThreadRename, L"Re&name");
    Append(threads, cmd::kThreadActive, L"Activ&e");
    AppendMenuW(threads, MF_POPUP, reinterpret_cast<UINT_PTR>(BuildActivityMenu()), L"Activit&y");
    AppendMenuW(threads, MF_POPUP, reinterpret_cast<UINT_PTR>(BuildPriorityMenu()), L"&Priority");
    Append(threads, cmd::kThreadBoost, L"Priority &boost");
    Append(threads, cmd::kThreadSharedMutex, L"Shared &mutex");
    Append(threads, cmd::kThreadAffinity, L"A&ffinity...");
    Append(threads, cmd::kThreadCpuSets, L"CPU &Sets...");
    Append(threads, cmd::kThreadIdeal, L"&Ideal processor...");
    Separator(threads);
    Append(threads, cmd::kThreadDetails, L"De&tails");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(threads), L"&Threads");

    HMENU run = CreatePopupMenu();
    Append(run, cmd::kRunStart, L"&Start");
    Append(run, cmd::kRunSuspend, L"S&uspend");
    Append(run, cmd::kRunResume, L"&Resume");
    Append(run, cmd::kRunStopSelected, L"S&top");
    Append(run, cmd::kRunStopAll, L"Stop &all");
    Separator(run);
    static_assert(std::size(kDurationPresets) == cmd::kRunDurationLast - cmd::kRunDurationFirst + 1);
    duration_ = CreatePopupMenu();
    AppendRadio(duration_, cmd::kRunDurationUnlimited, L"&Unlimited");
    for (size_t index = 0; index < std::size(kDurationPresets); ++index)
    {
        AppendRadio(duration_, cmd::kRunDurationFirst + static_cast<int>(index), DescribeDuration(kDurationPresets[index]));
    }
    Separator(duration_);
    AppendRadio(duration_, cmd::kRunDurationCustom, CustomValueMenuText({}));
    AppendMenuW(run, MF_POPUP, reinterpret_cast<UINT_PTR>(duration_), L"&Duration");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(run), L"&Run");

    HMENU process = CreatePopupMenu();
    HMENU priority_class = CreatePopupMenu();
    static_assert(std::size(platform::kPriorityClasses) == cmd::kProcessPriorityLast - cmd::kProcessPriorityFirst + 1);
    for (int index = 0; index < static_cast<int>(std::size(platform::kPriorityClasses)); ++index)
    {
        AppendRadio(priority_class, cmd::kProcessPriorityFirst + index, L"&" + std::wstring(platform::kPriorityClasses[index].label));
    }
    AppendMenuW(process, MF_POPUP, reinterpret_cast<UINT_PTR>(priority_class), L"&Priority Class");
    Append(process, cmd::kProcessAffinity, L"&Affinity...");
    Append(process, cmd::kProcessCpuSets, L"CPU &Sets...");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(process), L"&Process");

    HMENU view = CreatePopupMenu();
    Append(view, cmd::kViewRefresh, L"Re&fresh");
    Append(view, cmd::kViewShowAllThreads, L"Show &all threads");
    Append(view, cmd::kViewGridLines, L"&Grid lines");
    Append(view, cmd::kViewToolbar, L"Tool&bar");
    Append(view, cmd::kViewStatusBar, L"&Status bar");
    Separator(view);
    HMENU theme = CreatePopupMenu();
    AppendRadio(theme, cmd::kThemeSystem, L"&System");
    AppendRadio(theme, cmd::kThemeLight, L"&Light");
    AppendRadio(theme, cmd::kThemeDark, L"&Dark");
    AppendRadio(theme, cmd::kThemeCustom, L"&Custom");
    Separator(theme);
    Append(theme, cmd::kThemePresets, L"Theme &presets...");
    AppendMenuW(view, MF_POPUP, reinterpret_cast<UINT_PTR>(theme), L"&Theme");
    Append(view, cmd::kViewFont, L"Fo&nt...");
    static_assert(std::size(kUpdateSpeedPresets) == cmd::kViewUpdateSpeedLast - cmd::kViewUpdateSpeedFirst + 1);
    HMENU speed = CreatePopupMenu();
    for (size_t index = 0; index < std::size(kUpdateSpeedPresets); ++index)
    {
        AppendRadio(speed, cmd::kViewUpdateSpeedFirst + static_cast<int>(index), DescribeInterval(kUpdateSpeedPresets[index]));
    }
    Separator(speed);
    AppendRadio(speed, cmd::kViewUpdateSpeedCustom, CustomValueMenuText({}));
    AppendMenuW(view, MF_POPUP, reinterpret_cast<UINT_PTR>(speed), L"&Update speed");
    Append(view, cmd::kViewTopology, L"T&opology...");
    Separator(view);
    Append(view, cmd::kViewResetLayout, L"&Reset layout");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"&View");

    HMENU help = CreatePopupMenu();
    Append(help, cmd::kHelpCheckUpdates, L"Check &for updates");
    Append(help, cmd::kHelpAutoCheckUpdates, L"&Check for updates automatically");
    Separator(help);
    Append(help, cmd::kHelpAbout, L"&About ThreadSim");
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(help), L"&Help");

#if defined(THREAD_SIM_DEV)
    {
        HMENU dev = CreatePopupMenu();
        HMENU dpi = CreatePopupMenu();
        const wchar_t* dpi_names[] = {L"96 (100%)", L"120 (125%)", L"144 (150%)", L"192 (200%)"};
        for (int index = 0; index < 4; ++index)
        {
            AppendMenuW(dpi, MF_STRING, static_cast<UINT_PTR>(cmd::kDevSimulateDpiFirst + index), dpi_names[index]);
        }
        AppendMenuW(dev, MF_POPUP, reinterpret_cast<UINT_PTR>(dpi), L"Simulate &DPI");
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(dev), L"&Dev");
    }
#endif

    if (!win32ui::SetMainMenu(window, bar))
    {
        return ERROR_INVALID_MENU_HANDLE;
    }
    return shortcuts_.Create(kShortcuts);
}

} // namespace thread_sim::frame
