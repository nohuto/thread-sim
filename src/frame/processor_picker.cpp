// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/processor_picker.h"

#include "platform/text.h"
#include "resource.h"
#include "ui/controls.h"
#include "ui/dialog.h"

#include <win32ui/dialog/combo_box.h>
#include <win32ui/dialog/dialog_layout.h>
#include <win32ui/dialog/dialog_metrics.h>
#include <win32ui/list_view/list_view.h>
#include <win32ui/list_view/sort.h>
#include <win32ui/theme/theme.h>

#include <algorithm>

namespace thread_sim::frame
{

using namespace ui;

namespace
{

constexpr UINT_PTR kRunStateTimer = 1;

std::wstring IndexText(uint32_t value)
{
    return value == platform::kUnknownIndex ? std::wstring() : std::to_wstring(value);
}

int TextHeight(HWND control, HFONT font, int width)
{
    const std::wstring text = WindowText(control);
    return text.empty() || width <= 0 ? 0 : win32ui::TextHeight(control, font, text, width, DT_WORDBREAK);
}

class PickerDialog final : public win32ui::DialogWindow
{
  public:
    PickerDialog(const PickerOptions& options, const platform::Topology& topology, const PickerSelection& initial)
        : options_(options), mode_(options.mode), topology_(topology), selection_(initial)
    {
    }

    PickerSelection selection() const
    {
        return selection_;
    }

  protected:
    void OnCreate() override
    {
        min_width_dip_ = fonts().Grow(480);
        min_height_dip_ = fonts().Grow(300);
        SetWindowTextW(hwnd(), options_.title.c_str());
        const bool multi = mode_ == PickerMode::kGroupAffinity || mode_ == PickerMode::kCpuSets;
        const auto keep = [&](int id, bool used) {
            HWND control = GetDlgItem(hwnd(), id);
            if (!used)
            {
                DestroyWindow(control);
                return HWND{};
            }
            return control;
        };
        const bool groups = mode_ == PickerMode::kGroupAffinity && topology_.groups.size() > 1;
        group_label_ = keep(IDC_PICKER_GROUP_LABEL, groups);
        group_ = keep(IDC_PICKER_GROUP_COMBO, groups);
        if (group_)
        {
            SetAccessibleName(group_, L"Processor group");
            std::vector<std::wstring> texts;
            for (const auto& group : topology_.groups)
            {
                texts.push_back(L"Group " + std::to_wstring(group.index) + L", " + std::to_wstring(group.active_processor_count) + L" active processors");
            }
            win32ui::SetComboItems(group_, texts);
        }
        list_ = GetDlgItem(hwnd(), IDC_PICKER_LIST);
        if (!multi)
        {
            SetWindowLongPtrW(list_, GWL_STYLE, GetWindowLongPtrW(list_, GWL_STYLE) | LVS_SINGLESEL);
        }
        win32ui::SetupDialogList(list_, nullptr, multi ? LVS_EX_CHECKBOXES : 0, PickerColumns());
        errors_ = GetDlgItem(hwnd(), IDC_PICKER_VALIDATION);
        win32ui::SetTextRole(errors_, win32ui::TextRole::kError);
        warnings_ = GetDlgItem(hwnd(), IDC_PICKER_WARNINGS);
        select_all_ = keep(IDC_PICKER_SELECT_ALL, multi);
        clear_ = keep(IDC_PICKER_CLEAR, multi || mode_ == PickerMode::kSingleProcessor);
        ok_ = GetDlgItem(hwnd(), IDOK);
        cancel_ = keep(IDCANCEL, mode_ != PickerMode::kBrowse);
        if (mode_ == PickerMode::kBrowse)
        {
            SetWindowTextW(ok_, L"Close");
        }
        const auto& all = topology_.groups;
        const auto shown = std::find_if(all.begin(), all.end(), [&](const platform::ProcessorGroupInfo& group) { return group.index == selection_.group; });
        if (mode_ == PickerMode::kGroupAffinity && shown == all.end() && !all.empty())
        {
            selection_.group = all.front().index;
            selection_.mask = 0;
        }
        win32ui::SetComboIndex(group_, shown == all.end() ? 0 : static_cast<int>(shown - all.begin()));
        Populate();
        if (live_)
        {
            SetTimer(hwnd(), kRunStateTimer, 250, nullptr);
        }
    }

    // the run can end while the dialog is open
    bool OnMessage(UINT message, WPARAM, LPARAM, LRESULT* result) override
    {
        if (message != WM_TIMER || !live_ || options_.run_live())
        {
            return false;
        }
        KillTimer(hwnd(), kRunStateTimer);
        Collect();
        *result = 0;
        return true;
    }

    void OnLayout(int width, int height) override
    {
        using namespace win32ui::metrics;
        const int margin = Px(kDialogContentMargin);
        const int control = TextPx(kControlHeight);
        const int gap = Px(kOptionGap);
        int top = margin;
        if (group_)
        {
            const int label = win32ui::TextFitWidth(group_label_);
            win32ui::Place(group_label_, margin, top + (control - TextPx(kDetailLineHeight)) / 2, label, TextPx(kDetailLineHeight));
            win32ui::Place(group_, margin + label + gap, top, std::max(Px(240), win32ui::ComboFitWidth(group_)), Px(300));
            top += control + gap;
        }
        const int button_height = TextPx(kButtonHeight);
        const int buttons_top = height - Px(kDialogButtonBottomMargin) - button_height;
        const int text_width = width - 2 * margin;
        int bottom = buttons_top - Px(kBlockGap);
        // long validation output is clipped to half of the list area
        const int room = std::max(0, bottom - top) / 2;
        const int error_height = std::min(TextHeight(errors_, fonts().ui(), text_width), room);
        const int warning_height = std::min(TextHeight(warnings_, fonts().ui(), text_width), room - error_height);
        if (warning_height > 0)
        {
            bottom -= warning_height;
            win32ui::Place(warnings_, margin, bottom, text_width, warning_height);
            bottom -= Px(kRowGap);
        }
        SetVisible(warnings_, warning_height > 0);
        if (error_height > 0)
        {
            bottom -= error_height;
            win32ui::Place(errors_, margin, bottom, text_width, error_height);
            bottom -= Px(kRowGap);
        }
        SetVisible(errors_, error_height > 0);
        bottom -= gap;
        win32ui::Place(list_, margin, top, text_width, std::max<int>(Px(60), bottom - top));
        int x = margin;
        for (HWND button : {select_all_, clear_})
        {
            if (button)
            {
                const int button_width = std::max(Px(kButtonMinWidth), win32ui::TextFitWidth(button));
                win32ui::Place(button, x, buttons_top, button_width, button_height);
                x += button_width + Px(kButtonGap);
            }
        }
        win32ui::PlaceButtonRow({ok_, cancel_}, width - Px(kDialogButtonRightMargin), buttons_top, Px(kButtonMinWidth), button_height, Px(kButtonGap));
    }

    bool OnCommand(int id, int code, HWND) override
    {
        switch (id)
        {
        case IDC_PICKER_GROUP_COMBO:
            if (code == CBN_SELCHANGE)
            {
                const int index = static_cast<int>(SendMessageW(group_, CB_GETCURSEL, 0, 0));
                if (index >= 0)
                {
                    selection_.group = topology_.groups[static_cast<size_t>(index)].index;
                    selection_.mask = 0;
                    Populate();
                }
            }
            return true;
        case IDC_PICKER_SELECT_ALL:
        case IDC_PICKER_CLEAR:
            if (code == BN_CLICKED)
            {
                updating_ = true;
                if (mode_ == PickerMode::kSingleProcessor)
                {
                    ListView_SetItemState(list_, -1, 0, LVIS_SELECTED);
                }
                const int count = mode_ == PickerMode::kSingleProcessor ? 0 : ListView_GetItemCount(list_);
                for (int row = 0; row < count; ++row)
                {
                    ListView_SetCheckState(list_, row, id == IDC_PICKER_SELECT_ALL);
                }
                updating_ = false;
                Collect();
            }
            return true;
        case IDOK:
            if (code == BN_CLICKED && Collect())
            {
                End(IDOK);
            }
            return true;
        default:
            return false;
        }
    }

    LRESULT OnNotify(NMHDR* header, bool* handled) override
    {
        *handled = false;
        if (header->hwndFrom != list_)
        {
            return 0;
        }
        if (header->code == LVN_ITEMCHANGED && !updating_)
        {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(header);
            const UINT relevant = mode_ == PickerMode::kSingleProcessor ? LVIS_SELECTED : mode_ == PickerMode::kBrowse ? 0
                                                                                                                       : LVIS_STATEIMAGEMASK;
            if ((change->uChanged & LVIF_STATE) && ((change->uNewState ^ change->uOldState) & relevant))
            {
                Collect();
            }
        }
        else if (header->code == LVN_COLUMNCLICK)
        {
            win32ui::SortListViewItems(list_, reinterpret_cast<NMLISTVIEW*>(header)->iSubItem, true, &sort_column_, &sort_ascending_, &sort_earlier_, win32ui::CompareTextRows, &cells_);
            *handled = true;
        }
        else if (header->code == NM_DBLCLK && mode_ == PickerMode::kSingleProcessor)
        {
            if (Collect() && selection_.has_processor)
            {
                End(IDOK);
            }
            *handled = true;
        }
        return 0;
    }

  private:
    std::vector<win32ui::ListColumn> PickerColumns() const
    {
        const auto column = [](const wchar_t* title, int width) { return win32ui::ListColumn{title, width, width}; };
        if (mode_ == PickerMode::kCpuSets)
        {
            return {column(L"CPU Set ID", 90), column(L"Processor", 130), column(L"Core", 50), column(L"Last level cache", 100), column(L"NUMA node", 76), column(L"Efficiency class", 100), column(L"Scheduling class", 104), column(L"Flags", 180)};
        }
        return {column(L"Processor", 130), column(L"Core", 50), column(L"SMT", 44), column(L"L2 cache", 64), column(L"L3 cache", 64), column(L"NUMA node", 76), column(L"Efficiency class", 100), column(L"CPU Set ID", 84)};
    }

    size_t SourceOf(int row) const
    {
        LPARAM data = 0;
        return win32ui::ListViewItemData(list_, row, &data) ? source_[static_cast<size_t>(data)] : 0;
    }

    std::wstring CpuSetFlags(const platform::CpuSetInfo& set) const
    {
        std::wstring flags;
        auto add = [&](const wchar_t* flag) { flags += (flags.empty() ? L"" : L", ") + std::wstring(flag); };
        if (set.parked)
        {
            add(L"Parked");
        }
        if (set.allocated)
        {
            add(set.allocated_to_target_process ? L"AllocatedToTargetProcess" : L"Allocated");
        }
        if (set.realtime)
        {
            add(L"RealTime");
        }
        if (std::find(topology_.process_default_cpu_set_ids.begin(), topology_.process_default_cpu_set_ids.end(), set.id) != topology_.process_default_cpu_set_ids.end())
        {
            add(L"process default");
        }
        return flags;
    }

    void Populate()
    {
        updating_ = true;
        cells_.clear();
        source_.clear();
        sort_column_ = -1;
        sort_earlier_.clear();
        win32ui::UpdateListViewSort(list_, -1, true);
        if (mode_ == PickerMode::kCpuSets)
        {
            for (size_t index = 0; index < topology_.cpu_sets.size(); ++index)
            {
                const auto& set = topology_.cpu_sets[index];
                cells_.push_back({platform::FormatHex(set.id), platform::DescribeProcessor({set.group, set.logical_processor_index}), std::to_wstring(set.core_index), std::to_wstring(set.last_level_cache_index), std::to_wstring(set.numa_node_index), std::to_wstring(set.efficiency_class), std::to_wstring(set.scheduling_class), CpuSetFlags(set)});
                source_.push_back(index);
            }
        }
        else
        {
            for (size_t index = 0; index < topology_.processors.size(); ++index)
            {
                const auto& processor = topology_.processors[index];
                if (mode_ == PickerMode::kGroupAffinity && processor.id.group != selection_.group)
                {
                    continue;
                }
                const platform::CoreInfo* core = processor.core_record_index != platform::kUnknownIndex && processor.core_record_index < topology_.cores.size() ? &topology_.cores[processor.core_record_index] : nullptr;
                cells_.push_back({platform::DescribeProcessor(processor.id), IndexText(processor.core_record_index), core ? (core->smt ? L"Yes" : L"No") : L"", IndexText(processor.l2_cache_record_index), IndexText(processor.l3_cache_record_index), IndexText(processor.numa_node_number), core ? std::to_wstring(core->efficiency_class) : L"", processor.has_cpu_set ? platform::FormatHex(processor.cpu_set_id) : L""});
                source_.push_back(index);
            }
        }
        win32ui::SetListRows(list_, cells_);
        for (size_t row = 0; row < source_.size(); ++row)
        {
            const int item = static_cast<int>(row);
            if (mode_ == PickerMode::kCpuSets)
            {
                const auto& ids = selection_.selected_cpu_set_ids;
                ListView_SetCheckState(list_, item, std::find(ids.begin(), ids.end(), topology_.cpu_sets[source_[row]].id) != ids.end());
                continue;
            }
            const auto& processor = topology_.processors[source_[row]];
            if (mode_ == PickerMode::kGroupAffinity)
            {
                ListView_SetCheckState(list_, item, (selection_.mask & (1ull << processor.id.number)) != 0);
            }
            else if (mode_ == PickerMode::kSingleProcessor && selection_.has_processor && processor.id == selection_.processor)
            {
                win32ui::SelectOnlyListRow(list_, item);
            }
        }
        // sized once, a group switch keeps the widths the user set
        if (!fitted_)
        {
            fitted_ = true;
            const std::vector<win32ui::ListColumn> columns = win32ui::ListColumns(list_);
            for (size_t column = 0; column < columns.size(); ++column)
            {
                if (columns[column].visible)
                {
                    win32ui::FitListColumn(list_, static_cast<int>(column));
                }
            }
        }
        updating_ = false;
        Collect();
    }

    bool Collect()
    {
        const int count = ListView_GetItemCount(list_);
        if (mode_ == PickerMode::kGroupAffinity)
        {
            uint64_t mask = 0;
            for (int row = 0; row < count; ++row)
            {
                if (ListView_GetCheckState(list_, row))
                {
                    mask |= 1ull << topology_.processors[SourceOf(row)].id.number;
                }
            }
            selection_.mask = mask;
        }
        else if (mode_ == PickerMode::kCpuSets)
        {
            selection_.selected_cpu_set_ids.clear();
            for (int row = 0; row < count; ++row)
            {
                if (ListView_GetCheckState(list_, row))
                {
                    selection_.selected_cpu_set_ids.push_back(topology_.cpu_sets[SourceOf(row)].id);
                }
            }
            std::sort(selection_.selected_cpu_set_ids.begin(), selection_.selected_cpu_set_ids.end());
        }
        else if (mode_ == PickerMode::kSingleProcessor)
        {
            const int row = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
            selection_.has_processor = row >= 0;
            if (row >= 0)
            {
                selection_.processor = topology_.processors[SourceOf(row)].id;
            }
        }
        std::wstring errors;
        std::wstring warnings;
        if (options_.validate && mode_ != PickerMode::kBrowse)
        {
            for (const PickerMessage& message : options_.validate(selection_))
            {
                std::wstring& target = message.error ? errors : warnings;
                target += (target.empty() ? L"" : L"\n") + message.text;
            }
        }
        live_ = options_.run_live && options_.run_live();
        // a running thread always keeps an ideal processor
        const bool complete = mode_ != PickerMode::kSingleProcessor || selection_.has_processor || !live_;
        const bool accept = complete && (errors.empty() || !live_);
        EnableWindow(ok_, accept);
        if (mode_ == PickerMode::kSingleProcessor)
        {
            EnableWindow(clear_, !live_);
        }
        const bool errors_changed = SetTextIfChanged(errors_, errors.c_str());
        const bool warnings_changed = SetTextIfChanged(warnings_, warnings.c_str());
        if (errors_changed || warnings_changed)
        {
            Relayout();
        }
        return accept;
    }

    PickerOptions options_;
    PickerMode mode_;
    const platform::Topology& topology_;
    PickerSelection selection_;
    HWND group_label_ = nullptr;
    HWND group_ = nullptr;
    HWND list_ = nullptr;
    HWND errors_ = nullptr;
    HWND warnings_ = nullptr;
    HWND select_all_ = nullptr;
    HWND clear_ = nullptr;
    HWND ok_ = nullptr;
    HWND cancel_ = nullptr;
    bool updating_ = false;
    bool live_ = false;
    bool fitted_ = false;
    win32ui::TextRows cells_;
    std::vector<size_t> source_;
    int sort_column_ = -1;
    bool sort_ascending_ = true;
    win32ui::SortKeys sort_earlier_;
};

}

#if defined(THREAD_SIM_DEV)
namespace
{
uint16_t g_dev_groups = 0;
}

void SetDevProcessorGroups(uint16_t count)
{
    g_dev_groups = count;
}
#endif

std::optional<PickerSelection> ShowProcessorPicker(HWND owner, const PickerOptions& options, const platform::Topology& topology, const PickerSelection& initial)
{
#if defined(THREAD_SIM_DEV)
    platform::Topology shown = topology;
    for (uint16_t group = static_cast<uint16_t>(topology.groups.size()); group < g_dev_groups && !topology.groups.empty(); ++group)
    {
        platform::ProcessorGroupInfo copy = topology.groups.front();
        copy.index = group;
        shown.groups.push_back(copy);
        for (const platform::LogicalProcessorInfo& processor : topology.processors)
        {
            if (processor.id.group == topology.groups.front().index)
            {
                platform::LogicalProcessorInfo added = processor;
                added.id.group = group;
                shown.processors.push_back(added);
            }
        }
    }
    PickerDialog dialog(options, shown, initial);
#else
    PickerDialog dialog(options, topology, initial);
#endif
    const INT_PTR result = dialog.RunModal(owner, MAKEINTRESOURCEW(IDD_PROCESSOR_PICKER));
    if (result == -1)
    {
        ShowError(owner, options.title, L"The dialog could not be shown.", platform::LastWin32Error(L"Create dialog"));
    }
    if (result != IDOK || options.mode == PickerMode::kBrowse)
    {
        return std::nullopt;
    }
    return dialog.selection();
}

}
