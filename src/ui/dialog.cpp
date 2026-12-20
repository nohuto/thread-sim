// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "ui/dialog.h"

#include "platform/error.h"
#include "ui/dialog_ids.h"

#include <win32ui/dialog/message_dialog.h>

namespace thread_sim::ui
{

static_assert(ids::kDialogMessage == win32ui::kMessageTextId && ids::kDialogDetails == win32ui::kMessageDetailsId && ids::kDialogCopy == win32ui::kMessageCopyId && ids::kAboutLineFirst == win32ui::kAboutFirstRowId);

void ShowError(HWND owner, std::wstring_view title, std::wstring_view summary, const platform::Error& error)
{
    win32ui::MessageSpec spec;
    spec.title = title;
    spec.message = summary;
    spec.details = error.Describe();
    spec.copy_text = L"&Copy details";
    spec.wrap_details = true;
    spec.buttons = {{IDOK, L"OK"}};
    spec.cancel_id = IDOK;
    win32ui::ShowMessage(owner, spec);
}

} // namespace thread_sim::ui
