// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/config_io.h"

#include "platform/file_io.h"
#include "platform/text.h"
#include "platform/topology.h"

#include <win32ui/json/reader.h>
#include <win32ui/json/writer.h>
#include <win32ui/system/file_io.h>
#include <win32ui/system/strings.h>

#include <windows.h>

#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace thread_sim::engine
{

namespace
{

constexpr wchar_t kFormatName[] = L"thread-sim.run-config";
constexpr size_t kMaxCpuSetIds = 4096;

void WriteActivity(win32ui::JsonWriter& writer, const ActivityConfig& activity)
{
    writer.BeginObject(L"activity");
    writer.Unsigned(L"work_percent", activity.work_percent);
    writer.Unsigned(L"period_ms", activity.period_ms);
    writer.String(L"waitable_timer_kind", KeyOf(kWaitableTimerKindNames, activity.waitable_timer_kind));
    writer.Unsigned(L"start_delay_ms", activity.start_delay_ms);
    writer.String(L"wake_source", KeyOf(kWakeSourceNames, activity.wake_source));
    writer.End();
}

void WriteThread(win32ui::JsonWriter& writer, const ThreadConfig& thread)
{
    writer.BeginObject();
    writer.String(L"name", thread.name);
    writer.Bool(L"active", thread.active);
    writer.Bool(L"shared_mutex", thread.uses_shared_mutex);
    writer.BeginObject(L"scheduling");
    writer.String(L"relative_priority", KeyOf(kRelativeThreadPriorityNames, thread.scheduling.relative_priority));
    writer.Bool(L"priority_boost_enabled", thread.scheduling.priority_boost_enabled);
    writer.End();
    writer.BeginObject(L"affinity");
    writer.String(L"mode", KeyOf(kAffinityModeNames, thread.affinity.mode));
    writer.Unsigned(L"group_affinity_group", thread.affinity.group_affinity.group);
    writer.BeginArray(L"group_affinity_processors");
    for (uint32_t bit = 0; bit < 64; ++bit)
    {
        if (thread.affinity.group_affinity.mask & (1ull << bit))
        {
            writer.Unsigned({}, bit);
        }
    }
    writer.End();
    writer.BeginArray(L"selected_cpu_set_ids");
    for (uint32_t id : thread.affinity.selected_cpu_set_ids)
    {
        writer.Unsigned({}, id);
    }
    writer.End();
    if (thread.affinity.ideal_processor_enabled)
    {
        writer.BeginObject(L"ideal_processor");
        writer.Unsigned(L"group", thread.affinity.ideal_processor.group);
        writer.Unsigned(L"number", thread.affinity.ideal_processor.number);
        writer.End();
    }
    else
    {
        writer.Null(L"ideal_processor");
    }
    writer.End();
    WriteActivity(writer, thread.activity);
    writer.End();
}

class ConfigParser
{
  public:
    ConfigParser(std::wstring_view text, std::wstring* error, LoadedConfig& loaded)
        : reader_(text, error), loaded_(loaded)
    {
    }

    bool Parse()
    {
        std::wstring format;
        RunConfig& run = loaded_.config;
        const bool ok = Object(L"document", {L"name", L"duration_s", L"sample_interval_ms", L"threads"}, [&](const std::wstring& key) -> std::optional<bool> {
            if (key == L"format")
            {
                if (!reader_.String(&format, 64))
                {
                    return false;
                }
                if (format != kFormatName)
                {
                    return reader_.Fail(L"This is not a ThreadSim run config.");
                }
                return true;
            }
            if (key == L"name")
            {
                return reader_.String(&run.name, 256);
            }
            if (key == L"duration_s")
            {
                if (reader_.Next() == L'n')
                {
                    return reader_.Skip();
                }
                uint32_t duration = 0;
                if (!Unsigned(&duration))
                {
                    return false;
                }
                run.duration_s = duration;
                return true;
            }
            if (key == L"sample_interval_ms")
            {
                return Unsigned(&run.sample_interval_ms);
            }
            if (key == L"threads")
            {
                return reader_.Array([&] {
                    if (run.threads.size() >= kMaxThreads)
                    {
                        return reader_.Fail(L"The config has more threads than ThreadSim supports.");
                    }
                    run.threads.emplace_back();
                    return Thread(&run.threads.back());
                });
            }
            if (key == L"saved_topology")
            {
                TopologyFingerprint fingerprint;
                if (!Fingerprint(&fingerprint))
                {
                    return false;
                }
                loaded_.saved_topology = std::move(fingerprint);
                return true;
            }
            return std::nullopt;
        });
        if (!ok || !reader_.End())
        {
            return false;
        }
        if (format.empty())
        {
            return reader_.Fail(L"The config is missing its format.");
        }
        return true;
    }

  private:
    template <typename Handler>
    bool Object(std::wstring_view path, std::initializer_list<std::wstring_view> required, const Handler& handler)
    {
        const std::wstring where(path);
        if (reader_.Next() != L'{')
        {
            return reader_.Fail(L"An object was expected for " + where + L".");
        }
        std::set<std::wstring> seen;
        std::wstring first_unknown;
        size_t unknown = 0;
        const bool ok = reader_.Object([&](const std::wstring& key) {
            if (seen.contains(key))
            {
                return reader_.Fail(L"Duplicate key \"" + key + L"\" in " + where + L".");
            }
            const auto parsed = handler(key);
            if (!parsed.has_value())
            {
                if (unknown++ == 0)
                {
                    first_unknown = key;
                }
                return reader_.Skip();
            }
            if (!*parsed)
            {
                return false;
            }
            seen.insert(key);
            return true;
        });
        if (!ok)
        {
            return false;
        }
        // even small files can contain thousands of unknown keys
        if (unknown == 1)
        {
            loaded_.warnings.push_back(L"Ignored unknown key \"" + first_unknown + L"\" in " + where + L".");
        }
        else if (unknown > 1)
        {
            loaded_.warnings.push_back(L"Ignored " + std::to_wstring(unknown) + L" unknown keys in " + where + L", the first is \"" + first_unknown + L"\".");
        }
        for (std::wstring_view key : required)
        {
            if (!seen.contains(std::wstring(key)))
            {
                loaded_.warnings.push_back(L"Key \"" + std::wstring(key) + L"\" is missing in " + where + L". The default value was used.");
            }
        }
        return true;
    }

    template <typename T>
    bool Unsigned(T* out)
    {
        uint64_t value = 0;
        if (!reader_.Unsigned(&value))
        {
            return false;
        }
        if (!std::in_range<T>(value))
        {
            return reader_.Fail(L"A number is out of range.");
        }
        *out = static_cast<T>(value);
        return true;
    }

    template <typename Enum, size_t N>
    bool Key(Enum* out, const Names<Enum> (&names)[N], std::wstring_view what)
    {
        std::wstring key;
        if (!reader_.String(&key, 64))
        {
            return false;
        }
        const auto* name = std::ranges::find(names, std::wstring_view(key), &Names<Enum>::key);
        if (name == std::end(names))
        {
            return reader_.Fail(std::wstring(L"Unknown ").append(what).append(L" \"").append(key).append(L"\"."));
        }
        *out = name->value;
        return true;
    }

    bool Processor(ProcessorNumber* out)
    {
        return Object(L"processor", {L"group", L"number"}, [&](const std::wstring& key) -> std::optional<bool> {
            if (key == L"group")
            {
                return Unsigned(&out->group);
            }
            if (key == L"number")
            {
                return Unsigned(&out->number);
            }
            return std::nullopt;
        });
    }

    bool Activity(ActivityConfig* out)
    {
        return Object(L"activity", {L"work_percent", L"period_ms", L"waitable_timer_kind"}, [&](const std::wstring& key) -> std::optional<bool> {
            if (key == L"work_percent")
            {
                return Unsigned(&out->work_percent);
            }
            if (key == L"period_ms")
            {
                return Unsigned(&out->period_ms);
            }
            if (key == L"waitable_timer_kind")
            {
                return Key(&out->waitable_timer_kind, kWaitableTimerKindNames, L"waitable timer kind");
            }
            if (key == L"start_delay_ms")
            {
                return Unsigned(&out->start_delay_ms);
            }
            if (key == L"wake_source")
            {
                return Key(&out->wake_source, kWakeSourceNames, L"wake source");
            }
            return std::nullopt;
        });
    }

    bool ThreadAffinity(ThreadAffinityConfig* out)
    {
        return Object(L"affinity", {L"mode", L"group_affinity_group", L"group_affinity_processors", L"selected_cpu_set_ids", L"ideal_processor"}, [&](const std::wstring& key) -> std::optional<bool> {
            if (key == L"mode")
            {
                return Key(&out->mode, kAffinityModeNames, L"affinity mode");
            }
            if (key == L"group_affinity_group")
            {
                return Unsigned(&out->group_affinity.group);
            }
            if (key == L"group_affinity_processors")
            {
                return reader_.Array([&] {
                    uint8_t number = 0;
                    if (!Unsigned(&number))
                    {
                        return false;
                    }
                    if (number >= 64)
                    {
                        return reader_.Fail(L"A group-relative processor number must be below 64.");
                    }
                    out->group_affinity.mask |= 1ull << number;
                    return true;
                });
            }
            if (key == L"selected_cpu_set_ids")
            {
                return reader_.Array([&] {
                    if (out->selected_cpu_set_ids.size() >= kMaxCpuSetIds)
                    {
                        return reader_.Fail(L"Too many CPU Set IDs.");
                    }
                    uint32_t id = 0;
                    if (!Unsigned(&id))
                    {
                        return false;
                    }
                    out->selected_cpu_set_ids.push_back(id);
                    return true;
                });
            }
            if (key == L"ideal_processor")
            {
                if (reader_.Next() == L'n')
                {
                    return reader_.Skip();
                }
                out->ideal_processor_enabled = true;
                return Processor(&out->ideal_processor);
            }
            return std::nullopt;
        });
    }

    bool Thread(ThreadConfig* out)
    {
        return Object(L"thread", {L"name", L"active", L"shared_mutex", L"scheduling", L"affinity", L"activity"}, [&](const std::wstring& key) -> std::optional<bool> {
            if (key == L"name")
            {
                return reader_.String(&out->name, 256);
            }
            if (key == L"active")
            {
                return reader_.Bool(&out->active);
            }
            if (key == L"shared_mutex")
            {
                return reader_.Bool(&out->uses_shared_mutex);
            }
            if (key == L"scheduling")
            {
                return Object(L"scheduling", {L"relative_priority", L"priority_boost_enabled"}, [&](const std::wstring& inner) -> std::optional<bool> {
                    if (inner == L"relative_priority")
                    {
                        return Key(&out->scheduling.relative_priority, kRelativeThreadPriorityNames, L"relative priority");
                    }
                    if (inner == L"priority_boost_enabled")
                    {
                        return reader_.Bool(&out->scheduling.priority_boost_enabled);
                    }
                    return std::nullopt;
                });
            }
            if (key == L"affinity")
            {
                return ThreadAffinity(&out->affinity);
            }
            if (key == L"activity")
            {
                return Activity(&out->activity);
            }
            return std::nullopt;
        });
    }

    bool Fingerprint(TopologyFingerprint* out)
    {
        return Object(L"saved_topology", {}, [&](const std::wstring& key) -> std::optional<bool> {
            if (key == L"group_masks")
            {
                return reader_.Array([&] {
                    if (out->group_masks.size() >= 1024)
                    {
                        return reader_.Fail(L"Too many processor groups.");
                    }
                    std::wstring text;
                    if (!reader_.String(&text, 256))
                    {
                        return false;
                    }
                    uint64_t mask = 0;
                    if (!text.empty())
                    {
                        auto parsed = platform::ParseMaskList(text);
                        if (!parsed)
                        {
                            return reader_.Fail(L"A saved group mask is malformed.");
                        }
                        mask = *parsed;
                    }
                    out->group_masks.push_back(mask);
                    return true;
                });
            }
            if (key == L"cpu_set_count")
            {
                return Unsigned(&out->cpu_set_count);
            }
            if (key == L"cpu_set_hash")
            {
                std::wstring text;
                if (!reader_.String(&text, 32))
                {
                    return false;
                }
                const std::optional<uint64_t> hash = text.starts_with(L"0x") ? win32ui::ParseUnsigned(text, 16) : std::nullopt;
                if (!hash)
                {
                    return reader_.Fail(L"The saved CPU Set hash is malformed.");
                }
                out->cpu_set_hash = *hash;
                return true;
            }
            return std::nullopt;
        });
    }

    win32ui::JsonReader reader_;
    LoadedConfig& loaded_;
};

} // namespace

TopologyFingerprint FingerprintOf(const platform::Topology& topology)
{
    TopologyFingerprint fingerprint;
    for (const auto& group : topology.groups)
    {
        fingerprint.group_masks.push_back(group.active_processor_mask);
    }
    fingerprint.cpu_set_count = static_cast<uint32_t>(topology.cpu_sets.size());
    uint64_t hash = platform::kHashBasis;
    auto mix = [&](uint64_t value) {
        for (int byte = 0; byte < 8; ++byte)
        {
            hash = platform::HashStep(hash, (value >> (byte * 8)) & 0xFF);
        }
    };
    for (const auto& set : topology.cpu_sets)
    {
        mix(set.id);
        mix((static_cast<uint64_t>(set.group) << 8) | set.logical_processor_index);
    }
    fingerprint.cpu_set_hash = topology.cpu_sets.empty() ? 0 : hash;
    return fingerprint;
}

std::wstring SerializeRunConfig(const RunConfig& config, const platform::Topology& topology)
{
    win32ui::JsonWriter writer;
    WriteRunConfigObject(writer, {}, config, topology);
    return writer.Take();
}

void WriteRunConfigObject(win32ui::JsonWriter& writer, std::wstring_view key, const RunConfig& config, const platform::Topology& topology)
{
    writer.BeginObject(key);
    writer.String(L"format", kFormatName);
    writer.String(L"name", config.name);
    config.duration_s ? writer.Unsigned(L"duration_s", *config.duration_s) : writer.Null(L"duration_s");
    writer.Unsigned(L"sample_interval_ms", config.sample_interval_ms);
    writer.BeginArray(L"threads");
    for (const auto& thread : config.threads)
    {
        WriteThread(writer, thread);
    }
    writer.End();
    const TopologyFingerprint fingerprint = FingerprintOf(topology);
    writer.BeginObject(L"saved_topology");
    writer.BeginArray(L"group_masks");
    for (uint64_t mask : fingerprint.group_masks)
    {
        writer.String({}, platform::FormatMaskList(mask));
    }
    writer.End();
    writer.Unsigned(L"cpu_set_count", fingerprint.cpu_set_count);
    writer.String(L"cpu_set_hash", win32ui::FormatHex(fingerprint.cpu_set_hash, 16));
    writer.End();
    writer.End();
}

platform::Result<LoadedConfig> ParseRunConfig(std::wstring_view text)
{
    std::wstring error;
    LoadedConfig loaded;
    ConfigParser parser(text, &error, loaded);
    if (!parser.Parse())
    {
        return platform::FormatError(L"Read config", error);
    }
    return loaded;
}

platform::Status SaveRunConfig(const std::wstring& path, const RunConfig& config, const platform::Topology& topology)
{
    const std::wstring text = SerializeRunConfig(config, topology);
    const std::optional<std::string> bytes = win32ui::WideToUtf8(text);
    if (!bytes)
    {
        return platform::FormatError(L"Encode UTF-8", L"The text contains invalid UTF-16.").WithContext(path);
    }
    if (bytes->size() > platform::kMaxConfigFileBytes)
    {
        return platform::FormatError(L"Save config", L"The config is larger than the supported file size.").WithContext(path);
    }
    auto parsed = ParseRunConfig(text);
    if (!parsed)
    {
        platform::Error error = std::move(parsed).error();
        error.operation = L"Save config";
        error.context = path;
        return error;
    }
    if (const DWORD code = win32ui::WriteFileAtomic(path.c_str(), *bytes))
    {
        return platform::Win32Error(code, L"Write file").WithContext(path);
    }
    return platform::Status::Ok();
}

platform::Result<LoadedConfig> LoadRunConfig(const std::wstring& path)
{
    auto text = platform::ReadUtf8File(path);
    if (!text)
    {
        return std::move(text).error();
    }
    auto loaded = ParseRunConfig(text.value());
    if (!loaded)
    {
        platform::Error error = std::move(loaded).error();
        error.context = path;
        return error;
    }
    return loaded;
}

} // namespace thread_sim::engine
