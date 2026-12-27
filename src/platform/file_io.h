// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "platform/error.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace thread_sim::platform
{

inline constexpr uint64_t kMaxConfigFileBytes = 4ull * 1024ull * 1024ull;

Result<std::wstring> ReadUtf8File(const std::wstring& path, uint64_t max_bytes = kMaxConfigFileBytes);
Status WriteUtf8FileAtomic(const std::wstring& path, std::wstring_view text, bool bom = false);
std::wstring DefaultDataDirectory();

inline constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\54994e2f-467a-4dcc-95ad-567b14d3bda6_is1";

} // namespace thread_sim::platform
