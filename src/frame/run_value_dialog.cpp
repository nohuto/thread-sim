// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/run_value_dialog.h"

#include "frame/formatting.h"
#include "resource.h"
#include "ui/controls.h"
#include "ui/dialog.h"

#include <win32ui/dialog/dialog_window.h>

#include <string>
#include <utility>

namespace thread_sim::frame
{

using namespace ui;

namespace
{

class RunValueDialog final : public win32ui::DialogWindow
{
  public:
    RunValueDialog(uint32_t& value, bool duration)
        : value_(value), duration_(duration)
    {
    }

  protected:
    HWND initial_focus() const override
    {
        return edit_;
    }

    void OnCreate() override
    {
        edit_ = GetDlgItem(hwnd(), IDC_RUN_VALUE_EDIT);
        SetAccessibleName(edit_, duration_ ? L"Run duration seconds" : L"Sample interval milliseconds");
        loading_ = true;
        SetTextIfChanged(edit_, std::to_wstring(value_).c_str());
        loading_ = false;
        SendMessageW(edit_, EM_SETSEL, 0, -1);
    }

    void OnLayout(int, int) override
    {
    }

    bool OnCommand(int id, int code, HWND) override
    {
        if (loading_)
        {
            return false;
        }
        switch (id)
        {
        case IDC_RUN_VALUE_EDIT:
            if (code == EN_KILLFOCUS)
            {
                Clamp();
            }
            return true;
        case IDOK:
            if (code == BN_CLICKED)
            {
                Clamp();
                End(IDOK);
            }
            return true;
        default:
            return false;
        }
    }

  private:
    void Clamp()
    {
        const uint32_t minimum = duration_ ? engine::kMinRunDurationS : engine::kMinSampleIntervalMs;
        const uint32_t maximum = duration_ ? engine::kMaxRunDurationS : engine::kMaxSampleIntervalMs;
        if (const auto value = ParseClamped(WindowText(edit_), minimum, maximum))
        {
            value_ = *value;
        }
        loading_ = true;
        SetTextIfChanged(edit_, std::to_wstring(value_).c_str());
        loading_ = false;
    }

    uint32_t& value_;
    bool duration_;
    HWND edit_ = nullptr;
    bool loading_ = false;
};

}

bool ShowRunValueDialog(HWND owner, engine::RunConfig* config, engine::Field field)
{
    if (field != engine::Field::kRunDuration && field != engine::Field::kSampleInterval)
    {
        return false;
    }
    const bool duration = field == engine::Field::kRunDuration;
    uint32_t value = duration ? config->duration_s.value_or(30) : config->sample_interval_ms;
    RunValueDialog dialog(value, duration);
    const INT_PTR result = dialog.RunModal(owner, MAKEINTRESOURCEW(duration ? IDD_RUN_DURATION : IDD_UPDATE_SPEED));
    if (result == -1)
    {
        ShowError(owner, duration ? L"Run duration" : L"Update speed", L"The dialog could not be shown.", platform::LastWin32Error(L"Create dialog"));
    }
    if (result != IDOK)
    {
        return false;
    }
    if (duration)
    {
        return std::exchange(config->duration_s, value) != value;
    }
    return std::exchange(config->sample_interval_ms, value) != value;
}

}
