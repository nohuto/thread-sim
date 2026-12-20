// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "platform/error.h"

#include <win32ui/system/error_text.h>
#include <win32ui/system/strings.h>

namespace thread_sim::platform
{

namespace
{

Error Make(ErrorDomain domain, int64_t code, std::wstring_view operation, std::wstring_view detail = {})
{
    Error error;
    error.domain = domain;
    error.code = code;
    error.operation = operation;
    error.detail = detail;
    return error;
}

} // namespace

std::wstring Error::CodeText() const
{
    switch (domain)
    {
    case ErrorDomain::kWin32:
        return L"Win32 " + std::to_wstring(code);
    case ErrorDomain::kHResult:
        return L"HRESULT " + win32ui::FormatHex(static_cast<unsigned>(code), 8);
    case ErrorDomain::kNtStatus:
        return L"NTSTATUS " + win32ui::FormatHex(static_cast<unsigned>(code), 8);
    case ErrorDomain::kCrt:
        return L"errno " + std::to_wstring(code);
    default:
        return {};
    }
}

std::wstring Error::Describe() const
{
    std::wstring text;
    if (!context.empty())
    {
        text += context;
        text += L": ";
    }
    if (!operation.empty())
    {
        text += operation;
        text += L" failed";
    }
    std::wstring system;
    if (domain == ErrorDomain::kWin32 || domain == ErrorDomain::kHResult)
    {
        system = win32ui::FormatWin32Error(static_cast<DWORD>(code));
        if (domain == ErrorDomain::kHResult)
        {
            const std::wstring suffix = L"\n" + win32ui::FormatHex(static_cast<DWORD>(code), 8);
            if (system.ends_with(suffix))
            {
                system.erase(system.size() - suffix.size());
            }
        }
    }
    else if (domain == ErrorDomain::kNtStatus)
    {
        system = win32ui::FormatModuleError(static_cast<DWORD>(code), L"ntdll.dll");
    }
    const std::wstring& explanation = detail.empty() ? system : detail;
    if (!explanation.empty())
    {
        text += operation.empty() ? L"" : L": ";
        text += explanation;
    }
    std::wstring code_text = CodeText();
    if (!detail.empty() && !system.empty())
    {
        code_text += L": " + system;
    }
    if (!code_text.empty())
    {
        text += L" (";
        text += code_text;
        text += L")";
    }
    return text;
}

Error& Error::WithContext(std::wstring_view text) &
{
    context = text;
    return *this;
}

Error&& Error::WithContext(std::wstring_view text) &&
{
    context = text;
    return std::move(*this);
}

Error Win32Error(DWORD code, std::wstring_view operation)
{
    return Make(ErrorDomain::kWin32, code, operation);
}

Error LastWin32Error(std::wstring_view operation)
{
    const DWORD code = GetLastError();
    return Make(ErrorDomain::kWin32, code, operation);
}

Error HResultError(HRESULT hr, std::wstring_view operation)
{
    return Make(ErrorDomain::kHResult, static_cast<int64_t>(static_cast<uint32_t>(hr)), operation);
}

Error NtStatusError(LONG status, std::wstring_view operation)
{
    return Make(ErrorDomain::kNtStatus, static_cast<int64_t>(static_cast<uint32_t>(status)), operation);
}

Error CrtError(int error_number, std::wstring_view operation)
{
    return Make(ErrorDomain::kCrt, error_number, operation);
}

Error ValidationError(std::wstring_view operation, std::wstring_view detail)
{
    return Make(ErrorDomain::kValidation, 0, operation, detail);
}

Error FormatError(std::wstring_view operation, std::wstring_view detail)
{
    return Make(ErrorDomain::kFormat, 0, operation, detail);
}

Error UnsupportedError(std::wstring_view operation, std::wstring_view detail)
{
    return Make(ErrorDomain::kUnsupported, 0, operation, detail);
}

Error InternalError(std::wstring_view operation, std::wstring_view detail)
{
    return Make(ErrorDomain::kInternal, 0, operation, detail);
}

} // namespace thread_sim::platform
