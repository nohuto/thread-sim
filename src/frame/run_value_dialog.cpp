// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/run_value_dialog.h"

#include "frame/formatting.h"
#include "resource.h"
#include "ui/controls.h"
#include "ui/dialog.h"

#include <string>

namespace thread_sim::frame
{

using namespace ui;

namespace
{

class RunValueDialog final : public win32ui::DialogWindow
{
  public:
    RunValueDialog(const engine::RunConfig& config, engine::Field field)
        : config_(config), field_(field)
    {
    }

    const engine::RunConfig& config() const
    {
        return config_;
    }

  protected:
    HWND initial_focus() const override
    {
        return edit_;
    }

    void OnCreate() override
    {
        edit_ = GetDlgItem(hwnd(), IDC_RUN_VALUE_EDIT);
        SetAccessibleName(edit_, field_ == engine::Field::kRunDuration ? L"Run duration seconds" : L"Sample interval milliseconds");
        loading_ = true;
        SetTextIfChanged(edit_, std::to_wstring(*Value()).c_str());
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
    uint32_t* Value()
    {
        if (field_ == engine::Field::kRunDuration)
        {
            if (!config_.duration_s)
            {
                config_.duration_s = 30;
            }
            return &*config_.duration_s;
        }
        return &config_.sample_interval_ms;
    }

    void Clamp()
    {
        const bool duration = field_ == engine::Field::kRunDuration;
        const uint32_t minimum = duration ? engine::kMinRunDurationS : engine::kMinSampleIntervalMs;
        const uint32_t maximum = duration ? engine::kMaxRunDurationS : engine::kMaxSampleIntervalMs;
        if (const auto value = ParseClamped(WindowText(edit_), minimum, maximum))
        {
            *Value() = *value;
        }
        loading_ = true;
        SetTextIfChanged(edit_, std::to_wstring(*Value()).c_str());
        loading_ = false;
    }

    engine::RunConfig config_;
    engine::Field field_;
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
    RunValueDialog dialog(*config, field);
    const INT_PTR result = dialog.RunModal(owner, MAKEINTRESOURCEW(duration ? IDD_RUN_DURATION : IDD_UPDATE_SPEED));
    if (result == -1)
    {
        ShowError(owner, duration ? L"Run duration" : L"Update speed", L"The dialog could not be shown.", platform::LastWin32Error(L"Create dialog"));
    }
    if (result != IDOK)
    {
        return false;
    }
    const engine::RunConfig& edited = dialog.config();
    const bool changed = edited.duration_s != config->duration_s || edited.sample_interval_ms != config->sample_interval_ms;
    config->duration_s = edited.duration_s;
    config->sample_interval_ms = edited.sample_interval_ms;
    return changed;
}

}
