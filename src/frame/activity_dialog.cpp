// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/activity_dialog.h"

#include "engine/validation.h"
#include "frame/formatting.h"
#include "resource.h"
#include "ui/controls.h"
#include "ui/dialog.h"

#include <win32ui/dialog/combo_box.h>
#include <win32ui/dialog/dialog_layout.h>
#include <win32ui/theme/theme.h>

#include <windowsx.h>

#include <algorithm>
#include <set>
#include <string>
#include <tuple>

namespace thread_sim::frame
{

using namespace ui;

namespace
{

class ActivityDialog final : public win32ui::DialogWindow
{
  public:
    // period applies to every selected thread when any of them uses the shared mutex
    ActivityDialog(const engine::RunConfig& config, int focused, bool any_shared_mutex, engine::Field focus, std::wstring title)
        : activity_(config.threads[static_cast<size_t>(focused)].activity), uses_shared_mutex_(any_shared_mutex), focus_(focus), title_(std::move(title))
    {
    }

    engine::ActivityConfig Apply(engine::ActivityConfig activity) const
    {
        activity.work_percent = edited_.contains(work_) ? activity_.work_percent : activity.work_percent;
        activity.period_ms = edited_.contains(period_) ? activity_.period_ms : activity.period_ms;
        activity.waitable_timer_kind = edited_.contains(timer_) ? activity_.waitable_timer_kind : activity.waitable_timer_kind;
        activity.start_delay_ms = edited_.contains(delay_) ? activity_.start_delay_ms : activity.start_delay_ms;
        activity.wake_source = edited_.contains(wake_) ? activity_.wake_source : activity.wake_source;
        return activity;
    }

  protected:
    HWND initial_focus() const override
    {
        return FieldControl(focus_);
    }

    void OnCreate() override
    {
        SetWindowTextW(hwnd(), title_.c_str());
        work_ = GetDlgItem(hwnd(), IDC_ACTIVITY_WORK_EDIT);
        period_label_ = GetDlgItem(hwnd(), IDC_ACTIVITY_PERIOD_LABEL);
        period_ = GetDlgItem(hwnd(), IDC_ACTIVITY_PERIOD_EDIT);
        timer_label_ = GetDlgItem(hwnd(), IDC_ACTIVITY_TIMER_LABEL);
        timer_ = GetDlgItem(hwnd(), IDC_ACTIVITY_TIMER_COMBO);
        delay_ = GetDlgItem(hwnd(), IDC_ACTIVITY_DELAY_EDIT);
        wake_label_ = GetDlgItem(hwnd(), IDC_ACTIVITY_WAKE_LABEL);
        wake_ = GetDlgItem(hwnd(), IDC_ACTIVITY_WAKE_COMBO);
        SetAccessibleName(work_, L"Work percent of each period");
        SetAccessibleName(period_, L"Period milliseconds");
        SetAccessibleName(timer_, L"Waitable timer kind");
        SetAccessibleName(delay_, L"Start delay milliseconds");
        SetAccessibleName(wake_, L"Wake source");
        win32ui::SetComboItems(wake_, {engine::WakeSourceLabel(engine::WakeSource::kTimer), engine::WakeSourceLabel(engine::WakeSource::kEvent), engine::WakeSourceLabel(engine::WakeSource::kWindowMessage)});
        win32ui::SetComboItems(timer_, {engine::WaitableTimerKindLabel(engine::WaitableTimerKind::kDefault), engine::WaitableTimerKindLabel(engine::WaitableTimerKind::kHighResolution)});
        RECT combo = {};
        GetWindowRect(timer_, &combo);
        const int width = std::max({static_cast<int>(combo.right - combo.left), win32ui::ComboFitWidth(timer_), win32ui::ComboFitWidth(wake_)});
        SetWindowPos(timer_, nullptr, 0, 0, width, combo.bottom - combo.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(wake_, nullptr, 0, 0, width, combo.bottom - combo.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        loading_ = true;
        SetTextIfChanged(work_, std::to_wstring(activity_.work_percent).c_str());
        SetTextIfChanged(period_, std::to_wstring(activity_.period_ms).c_str());
        SetTextIfChanged(delay_, std::to_wstring(activity_.start_delay_ms).c_str());
        win32ui::SetComboIndex(timer_, static_cast<int>(activity_.waitable_timer_kind));
        win32ui::SetComboIndex(wake_, static_cast<int>(activity_.wake_source));
        loading_ = false;
        UpdateRelevance();
    }

    void OnLayout(int, int) override
    {
        win32ui::MatchComboHeights(work_, {timer_, wake_});
    }

    bool OnCommand(int id, int code, HWND control) override
    {
        if (loading_)
        {
            return false;
        }
        switch (id)
        {
        case IDC_ACTIVITY_WORK_EDIT:
            return Number(code, control, &activity_.work_percent, engine::kMinWorkPercent, engine::kMaxWorkPercent);
        case IDC_ACTIVITY_PERIOD_EDIT:
            return Number(code, control, &activity_.period_ms, engine::kMinPeriodMs, engine::kMaxPeriodMs);
        case IDC_ACTIVITY_DELAY_EDIT:
            return Number(code, control, &activity_.start_delay_ms, 0, engine::kMaxStartDelayMs);
        case IDC_ACTIVITY_TIMER_COMBO:
            if (code == CBN_SELCHANGE && ComboBox_GetCurSel(control) >= 0)
            {
                activity_.waitable_timer_kind = static_cast<engine::WaitableTimerKind>(ComboBox_GetCurSel(control));
                edited_.insert(control);
            }
            return true;
        case IDC_ACTIVITY_WAKE_COMBO:
            if (code == CBN_SELCHANGE && ComboBox_GetCurSel(control) >= 0)
            {
                activity_.wake_source = static_cast<engine::WakeSource>(ComboBox_GetCurSel(control));
                edited_.insert(control);
                UpdateRelevance();
            }
            return true;
        case IDOK:
            if (code == BN_CLICKED)
            {
                // enter leaves focus in the field, so clamp here too
                Number(EN_KILLFOCUS, work_, &activity_.work_percent, engine::kMinWorkPercent, engine::kMaxWorkPercent);
                Number(EN_KILLFOCUS, period_, &activity_.period_ms, engine::kMinPeriodMs, engine::kMaxPeriodMs);
                Number(EN_KILLFOCUS, delay_, &activity_.start_delay_ms, 0, engine::kMaxStartDelayMs);
                End(IDOK);
            }
            return true;
        default:
            return false;
        }
    }

  private:
    bool Number(int code, HWND control, uint32_t* target, uint32_t minimum, uint32_t maximum)
    {
        if (code != EN_CHANGE && code != EN_KILLFOCUS)
        {
            return true;
        }
        if (code == EN_CHANGE)
        {
            edited_.insert(control);
        }
        if (const auto value = ParseClamped(WindowText(control), minimum, maximum))
        {
            *target = *value;
        }
        if (code == EN_KILLFOCUS)
        {
            loading_ = true;
            SetTextIfChanged(control, std::to_wstring(*target).c_str());
            loading_ = false;
        }
        UpdateRelevance();
        return true;
    }

    void UpdateRelevance()
    {
        const engine::ActivityRelevance relevance = engine::RelevanceOf(activity_, uses_shared_mutex_);
        for (auto [label, field, relevant] : {std::tuple{period_label_, period_, relevance.period}, std::tuple{wake_label_, wake_, relevance.wake_source}, std::tuple{timer_label_, timer_, relevance.waitable_timer_kind}})
        {
            SetEnabled(field, relevant);
            win32ui::SetTextRole(label, relevant ? win32ui::TextRole::kNormal : win32ui::TextRole::kDisabled);
        }
    }

    HWND FieldControl(engine::Field field) const
    {
        switch (field)
        {
        case engine::Field::kWorkPercent:
            return work_;
        case engine::Field::kPeriod:
            return period_;
        case engine::Field::kWaitableTimerKind:
            return timer_;
        case engine::Field::kStartDelay:
            return delay_;
        case engine::Field::kWakeSource:
            return wake_;
        default:
            return nullptr;
        }
    }

    engine::ActivityConfig activity_;
    bool uses_shared_mutex_ = false;
    engine::Field focus_;
    std::wstring title_;
    HWND work_ = nullptr;
    HWND period_label_ = nullptr, period_ = nullptr;
    HWND timer_label_ = nullptr, timer_ = nullptr;
    HWND delay_ = nullptr;
    HWND wake_label_ = nullptr, wake_ = nullptr;
    std::set<HWND> edited_;
    bool loading_ = false;
};

}

bool ShowActivityDialog(HWND owner, engine::RunConfig* config, const std::vector<uint32_t>& threads, int focused, engine::Field focus)
{
    if (threads.empty() || focused < 0 || static_cast<size_t>(focused) >= config->threads.size())
    {
        return false;
    }
    const std::wstring scope = threads.size() == 1 ? config->threads[static_cast<size_t>(focused)].name : std::to_wstring(threads.size()) + L" threads";
    const bool any_shared_mutex = std::any_of(threads.begin(), threads.end(), [&](uint32_t thread) { return config->threads[thread].uses_shared_mutex; });
    ActivityDialog dialog(*config, focused, any_shared_mutex, focus, L"Activity of " + scope);
    const INT_PTR result = dialog.RunModal(owner, MAKEINTRESOURCEW(IDD_ACTIVITY));
    if (result == -1)
    {
        ShowError(owner, L"Activity", L"The dialog could not be shown.", platform::LastWin32Error(L"Create dialog"));
    }
    if (result != IDOK)
    {
        return false;
    }
    bool changed = false;
    for (uint32_t thread : threads)
    {
        const engine::ActivityConfig activity = dialog.Apply(config->threads[thread].activity);
        changed = changed || config->threads[thread].activity != activity;
        config->threads[thread].activity = activity;
    }
    return changed;
}

}
