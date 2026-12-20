// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include <win32ui/menu/menu_bar.h>
#include <win32ui/menu/shortcuts.h>

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace thread_sim::frame
{

const wchar_t* ShortcutText(int command);
void Append(HMENU menu, int command, const wchar_t* text);
HMENU BuildActivityMenu();
HMENU BuildPriorityMenu();

// duration presets in seconds, update speed presets in milliseconds
inline constexpr uint32_t kDurationPresets[] = {10, 30, 60, 300, 900, 3600};
inline constexpr uint32_t kUpdateSpeedPresets[] = {100, 250, 500, 1000, 2000, 5000};
std::wstring CustomValueMenuText(std::wstring_view value);

class MainMenu
{
  public:
    DWORD Build(HWND window);

    win32ui::MenuBar& bar() noexcept
    {
        return bar_;
    }

    const win32ui::ShortcutTable& shortcuts() const noexcept
    {
        return shortcuts_;
    }

    // run duration popup, also opened by the start button arrow
    HMENU duration_menu() const noexcept
    {
        return duration_;
    }

  private:
    win32ui::MenuBar bar_;
    win32ui::ShortcutTable shortcuts_;
    HMENU duration_ = nullptr;
};

} // namespace thread_sim::frame
