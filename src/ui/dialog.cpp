// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "ui/dialog.h"

#include "ui/dialog_ids.h"

namespace thread_sim::ui
{

static_assert(ids::kDialogMessage == win32ui::kMessageTextId && ids::kDialogDetails == win32ui::kMessageDetailsId && ids::kDialogCopy == win32ui::kMessageCopyId && ids::kAboutLineFirst == win32ui::kAboutFirstRowId);

INT_PTR ShowMessage(HWND owner, win32ui::MessageSpec spec)
{
    spec.copy_text = L"&Copy details";
    return win32ui::ShowMessage(owner, spec);
}

void ShowError(HWND owner, std::wstring_view title, std::wstring_view summary, const platform::Error& error)
{
    win32ui::MessageSpec spec;
    spec.title = title;
    spec.message = summary;
    spec.details = error.Describe();
    spec.wrap_details = true;
    spec.buttons = {{IDOK, L"OK"}};
    spec.default_id = IDOK;
    spec.cancel_id = IDOK;
    ui::ShowMessage(owner, std::move(spec));
}

}
