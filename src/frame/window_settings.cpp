// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/window_settings.h"

#include "platform/file_io.h"

#include <win32ui/gdi/fonts.h>
#include <win32ui/json/reader.h>
#include <win32ui/json/writer.h>
#include <win32ui/system/file_io.h>
#include <win32ui/system/paths.h>

#include <algorithm>
#include <set>
#include <string_view>

namespace thread_sim::frame
{

namespace
{

constexpr wchar_t kFormat[] = L"thread-sim.ui-settings";
// preset name can fill its 4 MB file, escaping can double it
constexpr size_t kMaxSettingsBytes = 9 * 1024 * 1024;
constexpr size_t kMaxLastDirectory = 4096;
constexpr int kMaxColumnWidthDip = 4000;

bool ReadInt(win32ui::JsonReader& reader, int* out, int64_t low, int64_t high)
{
    int64_t value = 0;
    if (!reader.Signed(&value))
    {
        return false;
    }
    if (value < low || value > high)
    {
        return reader.Fail(L"A layout value is out of range.");
    }
    *out = static_cast<int>(value);
    return true;
}

} // namespace

platform::Result<UiSettings> LoadUiSettings(const std::wstring& path)
{
    auto text = platform::ReadUtf8File(path, kMaxSettingsBytes);
    if (!text)
    {
        const platform::Error& failure = text.error();
        if (failure.domain == platform::ErrorDomain::kWin32 && (failure.code == ERROR_FILE_NOT_FOUND || failure.code == ERROR_PATH_NOT_FOUND))
        {
            return UiSettings{};
        }
        return std::move(text).error();
    }
    UiSettings settings;
    if (text.value().empty())
    {
        return settings;
    }
    std::wstring error;
    win32ui::JsonReader reader(text.value(), &error);
    std::wstring format;
    std::set<std::wstring> seen;
    const bool ok = reader.Object([&](const std::wstring& key) {
        if (!seen.insert(key).second)
        {
            return reader.Fail(L"Duplicate key.");
        }
        if (key == L"format")
        {
            return reader.String(&format, 64);
        }
        if (key == L"theme")
        {
            std::wstring mode;
            if (!reader.String(&mode, 16))
            {
                return false;
            }
            win32ui::ParseThemeMode(mode, &settings.theme);
            return true;
        }
        if (key == L"theme_preset")
        {
            return reader.String(&settings.theme_preset);
        }
        if (key == L"font")
        {
            LOGFONTW& font = settings.font.emplace(win32ui::MessageFontLogFont(0));
            font.lfCharSet = DEFAULT_CHARSET;
            return reader.Object([&](const std::wstring& field) {
                int value = 0;
                if (field == L"face")
                {
                    std::wstring face;
                    const bool read = reader.String(&face, LF_FACESIZE - 1);
                    font.lfFaceName[face.copy(font.lfFaceName, LF_FACESIZE - 1)] = L'\0';
                    return read;
                }
                if (field == L"size")
                {
                    const bool read = ReadInt(reader, &value, 1, kMaxFontSize);
                    font.lfHeight = win32ui::FontHeight(value);
                    return read;
                }
                if (field == L"weight")
                {
                    const bool read = ReadInt(reader, &value, 1, 1000);
                    font.lfWeight = value;
                    return read;
                }
                if (field == L"italic")
                {
                    bool italic = false;
                    const bool read = reader.Bool(&italic);
                    font.lfItalic = italic;
                    return read;
                }
                return reader.Skip();
            });
        }
        if (key == L"window")
        {
            std::set<std::wstring> fields;
            const bool read = reader.Object([&](const std::wstring& field) {
                if (!fields.insert(field).second)
                {
                    return reader.Fail(L"Duplicate key.");
                }
                int value = 0;
                if (field == L"left" || field == L"top" || field == L"right" || field == L"bottom")
                {
                    if (!ReadInt(reader, &value, -100000, 100000))
                    {
                        return false;
                    }
                    (field == L"left" ? settings.window.left : field == L"top" ? settings.window.top
                                                           : field == L"right" ? settings.window.right
                                                                               : settings.window.bottom) = value;
                    return true;
                }
                if (field == L"dpi")
                {
                    if (!ReadInt(reader, &value, 48, 960))
                    {
                        return false;
                    }
                    settings.window_dpi = static_cast<UINT>(value);
                    return true;
                }
                if (field == L"maximized")
                {
                    return reader.Bool(&settings.maximized);
                }
                return reader.Skip();
            });
            settings.has_window = fields.contains(L"left") && fields.contains(L"top") && fields.contains(L"right") && fields.contains(L"bottom");
            return read;
        }
        if (key == L"last_directory")
        {
            return reader.String(&settings.last_directory, kMaxLastDirectory);
        }
        if (key == L"show_all_threads")
        {
            return reader.Bool(&settings.show_all_threads);
        }
        if (key == L"show_grid_lines")
        {
            return reader.Bool(&settings.show_grid_lines);
        }
        if (key == L"show_toolbar")
        {
            return reader.Bool(&settings.show_toolbar);
        }
        if (key == L"show_status_bar")
        {
            return reader.Bool(&settings.show_status_bar);
        }
        if (key == L"auto_check_updates")
        {
            return reader.Bool(&settings.auto_check_updates);
        }
        if (key == L"data_next_to_exe")
        {
            return reader.Bool(&settings.data_next_to_exe);
        }
        if (key == L"column_widths_dip")
        {
            return reader.Array([&] {
                if (settings.column_widths_dip.size() >= 64)
                {
                    return reader.Fail(L"Too many columns.");
                }
                int width = 0;
                if (!ReadInt(reader, &width, 0, kMaxColumnWidthDip))
                {
                    return false;
                }
                settings.column_widths_dip.push_back(width);
                return true;
            });
        }
        return reader.Skip();
    });
    if (!ok || !reader.End())
    {
        return platform::FormatError(L"Read UI settings", error).WithContext(path);
    }
    if (format != kFormat)
    {
        return platform::FormatError(L"Read UI settings", L"The file is not a ThreadSim settings file.").WithContext(path);
    }
    if (settings.has_window && (settings.window.right - settings.window.left < 100 || settings.window.bottom - settings.window.top < 100))
    {
        settings.has_window = false;
    }
    return settings;
}

platform::Status SaveUiSettings(const std::wstring& path, const UiSettings& settings)
{
    // another instance can have saved a run document here, dont overwrite it
    if (auto current = LoadUiSettings(path); !current)
    {
        return std::move(current).error();
    }
    win32ui::JsonWriter writer;
    writer.BeginObject();
    writer.String(L"format", kFormat);
    writer.String(L"theme", win32ui::ThemeModeName(settings.theme));
    writer.String(L"theme_preset", settings.theme_preset);
    if (settings.font)
    {
        writer.BeginObject(L"font");
        writer.String(L"face", settings.font->lfFaceName);
        writer.Signed(L"size", win32ui::FontPointSize(*settings.font, 9));
        writer.Signed(L"weight", settings.font->lfWeight);
        writer.Bool(L"italic", settings.font->lfItalic != FALSE);
        writer.End();
    }
    if (settings.has_window)
    {
        writer.BeginObject(L"window");
        writer.Signed(L"left", settings.window.left);
        writer.Signed(L"top", settings.window.top);
        writer.Signed(L"right", settings.window.right);
        writer.Signed(L"bottom", settings.window.bottom);
        writer.Unsigned(L"dpi", settings.window_dpi);
        writer.Bool(L"maximized", settings.maximized);
        writer.End();
    }
    writer.BeginArray(L"column_widths_dip");
    for (int width : settings.column_widths_dip)
    {
        writer.Signed({}, std::clamp(width, 0, kMaxColumnWidthDip));
    }
    writer.End();
    writer.String(L"last_directory", settings.last_directory.size() <= kMaxLastDirectory ? settings.last_directory : std::wstring_view());
    writer.Bool(L"show_all_threads", settings.show_all_threads);
    writer.Bool(L"show_grid_lines", settings.show_grid_lines);
    writer.Bool(L"show_toolbar", settings.show_toolbar);
    writer.Bool(L"show_status_bar", settings.show_status_bar);
    writer.Bool(L"auto_check_updates", settings.auto_check_updates);
    writer.Bool(L"data_next_to_exe", settings.data_next_to_exe);
    writer.End();
    return platform::WriteUtf8FileAtomic(path, writer.Take());
}

std::wstring FindDataDirectory(const std::wstring& portable)
{
    if (!portable.empty())
    {
        const auto settings = LoadUiSettings(win32ui::JoinPath(portable, kSettingsFile));
        if ((!settings || settings.value().data_next_to_exe) && win32ui::IsWritableDirectory(portable.c_str()))
        {
            return portable;
        }
    }
    return platform::DefaultDataDirectory();
}

platform::Status SaveDataChoice(const std::wstring& portable, bool next_to_exe)
{
    win32ui::EnsureDirectory(portable.c_str());
    const std::wstring path = win32ui::JoinPath(portable, kSettingsFile);
    auto settings = LoadUiSettings(path);
    if (!settings)
    {
        return std::move(settings).error();
    }
    settings.value().data_next_to_exe = next_to_exe;
    return SaveUiSettings(path, settings.value());
}

} // namespace thread_sim::frame
