// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "platform/topology.h"

#include <win32ui/system/strings.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <ranges>

namespace thread_sim::platform
{

namespace
{

static_assert(sizeof(KAFFINITY) == sizeof(uint64_t), "Topology parsing assumes x64 64-bit group masks.");

constexpr size_t kInfoHeaderSize = offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor);
constexpr size_t kProcessorFixedSize = offsetof(PROCESSOR_RELATIONSHIP, GroupMask);
constexpr size_t kNumaFixedSize = offsetof(NUMA_NODE_RELATIONSHIP, GroupMask);
constexpr size_t kCacheFixedSize = offsetof(CACHE_RELATIONSHIP, GroupMask);
constexpr size_t kGroupFixedSize = offsetof(GROUP_RELATIONSHIP, GroupInfo);
constexpr size_t kCpuSetHeaderSize = offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet);
constexpr size_t kCpuSetRecordSize = sizeof(SYSTEM_CPU_SET_INFORMATION);
constexpr size_t kMaxGroupProcessors = 64;
constexpr int kQueryAttempts = 4;
constexpr wchar_t kParseOperation[] = L"ParseTopology";

static_assert(kInfoHeaderSize == 8 && kProcessorFixedSize == 24 && kNumaFixedSize == 24 && kCacheFixedSize == 32 && kGroupFixedSize == 24);
static_assert(sizeof(GROUP_AFFINITY) == 16 && sizeof(PROCESSOR_GROUP_INFO) == 48 && kCpuSetRecordSize == 32);

struct RecordLayout
{
    std::wstring_view kind;
    size_t type_offset;
    size_t size_offset;
    size_t header_size;
};

constexpr RecordLayout kInfoLayout = {L"Logical processor record", offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Relationship), offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Size), kInfoHeaderSize};
constexpr RecordLayout kCpuSetLayout = {L"CPU Set record", offsetof(SYSTEM_CPU_SET_INFORMATION, Type), offsetof(SYSTEM_CPU_SET_INFORMATION, Size), kCpuSetHeaderSize};

struct RawRecord
{
    size_t offset = 0;
    DWORD type = 0;
    std::span<const std::byte> bytes;
};

template <typename T>
T Load(std::span<const std::byte> bytes, size_t offset) noexcept
{
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

Error RecordError(std::wstring_view kind, size_t offset, std::wstring_view detail)
{
    std::wstring text(kind);
    text += L" at offset " + std::to_wstring(offset) + L": ";
    text += detail;
    return FormatError(kParseOperation, text);
}

Result<std::vector<RawRecord>> SplitRecords(std::span<const std::byte> buffer, const RecordLayout& layout)
{
    std::vector<RawRecord> records;
    size_t offset = 0;
    while (offset < buffer.size())
    {
        const size_t remaining = buffer.size() - offset;
        if (remaining < layout.header_size)
        {
            return RecordError(layout.kind, offset, L"only " + std::to_wstring(remaining) + L" bytes remain for a " + std::to_wstring(layout.header_size) + L"-byte header.");
        }
        const auto tail = buffer.subspan(offset);
        const DWORD size = Load<DWORD>(tail, layout.size_offset);
        if (size < layout.header_size)
        {
            return RecordError(layout.kind, offset, L"Size " + std::to_wstring(size) + L" is smaller than the " + std::to_wstring(layout.header_size) + L"-byte header.");
        }
        if (size > remaining)
        {
            return RecordError(layout.kind, offset, L"Size " + std::to_wstring(size) + L" extends past the end of the buffer (" + std::to_wstring(remaining) + L" bytes remain).");
        }
        records.push_back({offset, Load<DWORD>(tail, layout.type_offset), tail.first(size)});
        offset += size;
    }
    return records;
}

Status RequireBodySize(const RawRecord& record, size_t fixed_size, std::wstring_view what)
{
    if (record.bytes.size() < kInfoHeaderSize + fixed_size)
    {
        return RecordError(kInfoLayout.kind, record.offset, L"Size " + std::to_wstring(record.bytes.size()) + L" is smaller than the " + std::to_wstring(kInfoHeaderSize + fixed_size) + L" bytes required for " + std::wstring(what) + L".");
    }
    return Status::Ok();
}

Result<std::vector<GroupAffinity>> ReadGroupAffinities(const RawRecord& record, size_t body_offset, size_t count)
{
    const size_t begin = kInfoHeaderSize + body_offset;
    const size_t needed = begin + count * sizeof(GROUP_AFFINITY);
    if (needed > record.bytes.size())
    {
        return RecordError(kInfoLayout.kind, record.offset, std::to_wstring(count) + L" group mask(s) need " + std::to_wstring(needed) + L" bytes but Size is " + std::to_wstring(record.bytes.size()) + L".");
    }
    std::vector<GroupAffinity> masks;
    masks.reserve(count);
    for (size_t index = 0; index < count; ++index)
    {
        const size_t entry = begin + index * sizeof(GROUP_AFFINITY);
        masks.push_back({Load<WORD>(record.bytes, entry + offsetof(GROUP_AFFINITY, Group)), Load<uint64_t>(record.bytes, entry + offsetof(GROUP_AFFINITY, Mask))});
    }
    return masks;
}

Status ParseCoreRecord(const RawRecord& record, Topology& topology)
{
    if (Status status = RequireBodySize(record, kProcessorFixedSize, L"PROCESSOR_RELATIONSHIP"); !status)
    {
        return status;
    }
    const BYTE flags = Load<BYTE>(record.bytes, kInfoHeaderSize + offsetof(PROCESSOR_RELATIONSHIP, Flags));
    const BYTE efficiency_class = Load<BYTE>(record.bytes, kInfoHeaderSize + offsetof(PROCESSOR_RELATIONSHIP, EfficiencyClass));
    const WORD group_count = Load<WORD>(record.bytes, kInfoHeaderSize + offsetof(PROCESSOR_RELATIONSHIP, GroupCount));
    auto masks = ReadGroupAffinities(record, kProcessorFixedSize, group_count);
    if (!masks)
    {
        return masks.error();
    }
    if (group_count != 1)
    {
        return RecordError(kInfoLayout.kind, record.offset, L"a processor core must report exactly one group mask, not " + std::to_wstring(group_count) + L".");
    }
    topology.cores.push_back({masks->front(), efficiency_class, (flags & LTP_PC_SMT) != 0});
    return Status::Ok();
}

void MergeMasks(std::vector<GroupAffinity>& target, const std::vector<GroupAffinity>& source)
{
    for (const auto& mask : source)
    {
        const auto existing = std::ranges::find(target, mask.group, &GroupAffinity::group);
        if (existing != target.end())
        {
            existing->mask |= mask.mask;
        }
        else
        {
            target.push_back(mask);
        }
    }
}

Status ParseNumaRecord(const RawRecord& record, Topology& topology)
{
    if (Status status = RequireBodySize(record, kNumaFixedSize, L"NUMA_NODE_RELATIONSHIP"); !status)
    {
        return status;
    }
    const DWORD node_number = Load<DWORD>(record.bytes, kInfoHeaderSize + offsetof(NUMA_NODE_RELATIONSHIP, NodeNumber));
    const WORD group_count = Load<WORD>(record.bytes, kInfoHeaderSize + offsetof(NUMA_NODE_RELATIONSHIP, GroupCount));
    // zero group count indicates the single mask layout used before windows 11
    auto masks = ReadGroupAffinities(record, kNumaFixedSize, group_count == 0 ? 1 : group_count);
    if (!masks)
    {
        return masks.error();
    }
    const auto existing = std::ranges::find(topology.numa_nodes, node_number, &NumaNodeInfo::node_number);
    if (existing != topology.numa_nodes.end())
    {
        MergeMasks(existing->processors, masks.value());
    }
    else
    {
        topology.numa_nodes.push_back({node_number, std::move(masks).value()});
    }
    return Status::Ok();
}

Status ParseCacheRecord(const RawRecord& record, Topology& topology)
{
    if (Status status = RequireBodySize(record, kCacheFixedSize, L"CACHE_RELATIONSHIP"); !status)
    {
        return status;
    }
    const size_t body = kInfoHeaderSize;
    const WORD group_count = Load<WORD>(record.bytes, body + offsetof(CACHE_RELATIONSHIP, GroupCount));
    auto masks = ReadGroupAffinities(record, kCacheFixedSize, group_count == 0 ? 1 : group_count);
    if (!masks)
    {
        return masks.error();
    }
    CacheInfo cache;
    cache.level = Load<BYTE>(record.bytes, body + offsetof(CACHE_RELATIONSHIP, Level));
    cache.type = static_cast<uint8_t>(Load<DWORD>(record.bytes, body + offsetof(CACHE_RELATIONSHIP, Type)));
    cache.processors = std::move(masks).value();
    topology.caches.push_back(std::move(cache));
    return Status::Ok();
}

Status ParseGroupRecord(const RawRecord& record, Topology& topology)
{
    if (!topology.groups.empty())
    {
        return RecordError(kInfoLayout.kind, record.offset, L"duplicate RelationGroup record.");
    }
    if (Status status = RequireBodySize(record, kGroupFixedSize, L"GROUP_RELATIONSHIP"); !status)
    {
        return status;
    }
    const size_t body = kInfoHeaderSize;
    const WORD active_groups = Load<WORD>(record.bytes, body + offsetof(GROUP_RELATIONSHIP, ActiveGroupCount));
    if (active_groups == 0)
    {
        return RecordError(kInfoLayout.kind, record.offset, L"RelationGroup reports no active groups.");
    }
    const size_t needed = body + kGroupFixedSize + static_cast<size_t>(active_groups) * sizeof(PROCESSOR_GROUP_INFO);
    if (needed > record.bytes.size())
    {
        return RecordError(kInfoLayout.kind, record.offset, L"ActiveGroupCount " + std::to_wstring(active_groups) + L" needs " + std::to_wstring(needed) + L" bytes but Size is " + std::to_wstring(record.bytes.size()) + L".");
    }
    for (WORD index = 0; index < active_groups; ++index)
    {
        const size_t entry = body + kGroupFixedSize + static_cast<size_t>(index) * sizeof(PROCESSOR_GROUP_INFO);
        ProcessorGroupInfo group;
        group.index = index;
        group.maximum_processor_count = Load<BYTE>(record.bytes, entry + offsetof(PROCESSOR_GROUP_INFO, MaximumProcessorCount));
        group.active_processor_count = Load<BYTE>(record.bytes, entry + offsetof(PROCESSOR_GROUP_INFO, ActiveProcessorCount));
        group.active_processor_mask = Load<uint64_t>(record.bytes, entry + offsetof(PROCESSOR_GROUP_INFO, ActiveProcessorMask));
        if (group.maximum_processor_count > kMaxGroupProcessors)
        {
            return RecordError(kInfoLayout.kind, record.offset, L"Group " + std::to_wstring(index) + L" reports MaximumProcessorCount " + std::to_wstring(group.maximum_processor_count) + L", above 64.");
        }
        topology.groups.push_back(group);
    }
    return Status::Ok();
}

Status ParseLogicalProcessorRecords(std::span<const std::byte> buffer, Topology& topology)
{
    auto records = SplitRecords(buffer, kInfoLayout);
    if (!records)
    {
        return records.error();
    }
    for (const auto& record : records.value())
    {
        Status status;
        switch (record.type)
        {
        case RelationProcessorCore:
            status = ParseCoreRecord(record, topology);
            break;
        case RelationNumaNode:
            status = ParseNumaRecord(record, topology);
            break;
        case RelationCache:
            status = ParseCacheRecord(record, topology);
            break;
        case RelationGroup:
            status = ParseGroupRecord(record, topology);
            break;
        }
        if (!status)
        {
            return status;
        }
    }
    if (topology.groups.empty())
    {
        return FormatError(kParseOperation, L"No RelationGroup record. Processors cannot be enumerated.");
    }
    std::sort(topology.numa_nodes.begin(), topology.numa_nodes.end(), [](const NumaNodeInfo& left, const NumaNodeInfo& right) { return left.node_number < right.node_number; });
    return Status::Ok();
}

template <typename Processors>
auto FindProcessorIn(Processors& processors, ProcessorNumber id) noexcept
{
    const auto it = std::lower_bound(processors.begin(), processors.end(), id, [](const LogicalProcessorInfo& processor, ProcessorNumber value) { return processor.id < value; });
    return it != processors.end() && it->id == id ? &*it : nullptr;
}

template <typename Fn>
void ForEachMaskProcessor(std::vector<LogicalProcessorInfo>& processors, std::span<const GroupAffinity> masks, Fn&& apply)
{
    for (const auto& mask : masks)
    {
        for (uint64_t bits = mask.mask; bits != 0; bits &= bits - 1)
        {
            if (auto* processor = FindProcessorIn(processors, {mask.group, static_cast<uint8_t>(std::countr_zero(bits))}))
            {
                apply(*processor);
            }
        }
    }
}

void AssignIndex(Topology& topology, std::span<const GroupAffinity> masks, uint32_t LogicalProcessorInfo::* field, uint32_t value)
{
    ForEachMaskProcessor(topology.processors, masks, [&](LogicalProcessorInfo& processor) {
        if (processor.*field == kUnknownIndex)
        {
            processor.*field = value;
        }
    });
}

void BuildProcessors(Topology& topology)
{
    for (const auto& group : topology.groups)
    {
        for (uint64_t bits = group.active_processor_mask; bits != 0; bits &= bits - 1)
        {
            LogicalProcessorInfo processor;
            processor.id = {group.index, static_cast<uint8_t>(std::countr_zero(bits))};
            topology.processors.push_back(processor);
        }
    }
    for (uint32_t index = 0; index < topology.cores.size(); ++index)
    {
        AssignIndex(topology, std::span(&topology.cores[index].processors, 1), &LogicalProcessorInfo::core_record_index, index);
    }
    for (const auto& node : topology.numa_nodes)
    {
        AssignIndex(topology, node.processors, &LogicalProcessorInfo::numa_node_number, node.node_number);
    }
    for (uint32_t index = 0; index < topology.caches.size(); ++index)
    {
        const CacheInfo& cache = topology.caches[index];
        if (cache.level != 2 && cache.level != 3)
        {
            continue;
        }
        const auto field = cache.level == 2 ? &LogicalProcessorInfo::l2_cache_record_index : &LogicalProcessorInfo::l3_cache_record_index;
        ForEachMaskProcessor(topology.processors, cache.processors, [&](LogicalProcessorInfo& processor) {
            uint32_t& slot = processor.*field;
            if (slot == kUnknownIndex || (topology.caches[slot].type == CacheInstruction && cache.type != CacheInstruction))
            {
                slot = index;
            }
        });
    }
}

Status ParseCpuSetRecords(std::span<const std::byte> buffer, Topology& topology)
{
    auto records = SplitRecords(buffer, kCpuSetLayout);
    if (!records)
    {
        return records.error();
    }
    for (const auto& record : records.value())
    {
        if (record.type != CpuSetInformation)
        {
            continue;
        }
        if (record.bytes.size() < kCpuSetRecordSize)
        {
            return RecordError(kCpuSetLayout.kind, record.offset, L"Size " + std::to_wstring(record.bytes.size()) + L" is smaller than the " + std::to_wstring(kCpuSetRecordSize) + L" bytes required for CpuSetInformation.");
        }
        const auto& bytes = record.bytes;
        CpuSetInfo set;
        set.id = Load<DWORD>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.Id));
        set.group = Load<WORD>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.Group));
        set.logical_processor_index = Load<BYTE>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.LogicalProcessorIndex));
        set.core_index = Load<BYTE>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.CoreIndex));
        set.last_level_cache_index = Load<BYTE>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.LastLevelCacheIndex));
        set.numa_node_index = Load<BYTE>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.NumaNodeIndex));
        set.efficiency_class = Load<BYTE>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.EfficiencyClass));
        set.scheduling_class = Load<BYTE>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.SchedulingClass));
        const BYTE flags = Load<BYTE>(bytes, offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.AllFlags));
        set.parked = (flags & SYSTEM_CPU_SET_INFORMATION_PARKED) != 0;
        set.allocated = (flags & SYSTEM_CPU_SET_INFORMATION_ALLOCATED) != 0;
        set.allocated_to_target_process = (flags & SYSTEM_CPU_SET_INFORMATION_ALLOCATED_TO_TARGET_PROCESS) != 0;
        set.realtime = (flags & SYSTEM_CPU_SET_INFORMATION_REALTIME) != 0;
        if (!topology.FindCpuSet(set.id))
        {
            topology.cpu_sets.push_back(set);
        }
    }
    return Status::Ok();
}

void MapCpuSets(Topology& topology)
{
    for (const auto& set : topology.cpu_sets)
    {
        LogicalProcessorInfo* processor = FindProcessorIn(topology.processors, {set.group, set.logical_processor_index});
        if (processor && !processor->cpu_set_id)
        {
            processor->cpu_set_id = set.id;
        }
    }
}

uint64_t RangeMask(unsigned first, unsigned last) noexcept
{
    const unsigned count = last - first + 1;
    return (count >= 64 ? ~0ull : (1ull << count) - 1) << first;
}

template <typename T = std::byte, typename Query>
Result<std::vector<T>> QueryRecords(std::wstring_view operation, Query query)
{
    std::vector<T> buffer;
    for (int attempt = 0; attempt < kQueryAttempts; ++attempt)
    {
        DWORD length = static_cast<DWORD>(buffer.size());
        if (query(buffer.empty() ? nullptr : buffer.data(), &length))
        {
            if (length > buffer.size())
            {
                return InternalError(operation, L"Returned length exceeds the buffer.");
            }
            buffer.resize(length);
            return buffer;
        }
        Error error = LastWin32Error(operation);
        if (error.code != ERROR_INSUFFICIENT_BUFFER || length == 0)
        {
            return error;
        }
        buffer.resize(length);
    }
    return InternalError(operation, L"Required length kept growing across retries.");
}

} // namespace

Result<std::vector<uint32_t>> QueryProcessDefaultCpuSets()
{
    auto ids = QueryRecords<ULONG>(L"GetProcessDefaultCpuSets", [](ULONG* data, DWORD* length) {
        const ULONG capacity = *length;
        *length = 0;
        return GetProcessDefaultCpuSets(GetCurrentProcess(), data, capacity, length);
    });
    if (!ids)
    {
        return std::move(ids).error();
    }
    return std::vector<uint32_t>(ids->begin(), ids->end());
}

const LogicalProcessorInfo* Topology::FindProcessor(ProcessorNumber id) const noexcept
{
    return FindProcessorIn(processors, id);
}

const CpuSetInfo* Topology::FindCpuSet(uint32_t id) const noexcept
{
    const auto set = std::ranges::find(cpu_sets, id, &CpuSetInfo::id);
    return set == cpu_sets.end() ? nullptr : &*set;
}

const ProcessorGroupInfo* Topology::FindGroup(uint16_t group) const noexcept
{
    const auto info = std::ranges::find(groups, group, &ProcessorGroupInfo::index);
    return info == groups.end() ? nullptr : &*info;
}

#if defined(THREAD_SIM_DEV)
std::vector<uint8_t> Topology::EfficiencyClasses() const
{
    std::vector<uint8_t> classes;
    for (const auto& core : cores)
    {
        classes.push_back(core.efficiency_class);
    }
    for (const auto& set : cpu_sets)
    {
        classes.push_back(set.efficiency_class);
    }
    std::sort(classes.begin(), classes.end());
    classes.erase(std::unique(classes.begin(), classes.end()), classes.end());
    return classes;
}
#endif

Result<Topology> QueryTopology()
{
    auto information = QueryRecords(L"GetLogicalProcessorInformationEx", [](std::byte* data, DWORD* length) {
        return GetLogicalProcessorInformationEx(RelationAll, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(data), length);
    });
    if (!information)
    {
        return std::move(information).error();
    }
    const auto cpu_sets = QueryRecords(L"GetSystemCpuSetInformation", [](std::byte* data, DWORD* length) {
        // passing the current process lets the query identify its cpu set reservations
        return GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(data), *length, length, GetCurrentProcess(), 0);
    });
    const auto defaults = QueryProcessDefaultCpuSets();
    auto topology = ParseTopology(information.value(), cpu_sets ? std::optional(std::span(cpu_sets.value())) : std::nullopt, defaults ? std::optional(std::span(defaults.value())) : std::nullopt);
    if (!topology)
    {
        return std::move(topology).error().WithContext(L"live topology");
    }
    topology->source_label = L"live";
    return topology;
}

Result<Topology> ParseTopology(std::span<const std::byte> logical_processor_information_ex, std::optional<std::span<const std::byte>> cpu_set_information, std::optional<std::span<const uint32_t>> process_default_cpu_set_ids)
{
    Topology topology;
    if (Status status = ParseLogicalProcessorRecords(logical_processor_information_ex, topology); !status)
    {
        return status.error();
    }
    BuildProcessors(topology);
    if (cpu_set_information)
    {
        topology.cpu_sets_known = true;
        if (Status status = ParseCpuSetRecords(*cpu_set_information, topology); !status)
        {
            return status.error();
        }
        MapCpuSets(topology);
    }
    if (process_default_cpu_set_ids)
    {
        topology.process_default_cpu_set_ids_known = true;
        topology.process_default_cpu_set_ids.assign(process_default_cpu_set_ids->begin(), process_default_cpu_set_ids->end());
    }
    return topology;
}

std::wstring FormatProcessorNumber(ProcessorNumber id)
{
    return L"G" + std::to_wstring(id.group) + L":LP" + std::to_wstring(id.number);
}

std::wstring DescribeProcessor(ProcessorNumber id)
{
    return L"Group " + std::to_wstring(id.group) + L", processor " + std::to_wstring(id.number);
}

std::wstring DescribeGroupAffinity(uint16_t group, uint64_t mask)
{
    return L"Group " + std::to_wstring(group) + L", mask " + win32ui::FormatHex(mask, 16);
}

std::wstring FormatMaskList(uint64_t mask)
{
    std::wstring text;
    unsigned bit = 0;
    while (bit < 64 && (mask >> bit) != 0)
    {
        bit += std::countr_zero(mask >> bit);
        const unsigned last = bit + std::countr_one(mask >> bit) - 1;
        if (!text.empty())
        {
            text += L',';
        }
        text += std::to_wstring(bit);
        if (last > bit)
        {
            text += L'-';
            text += std::to_wstring(last);
        }
        bit = last + 1;
    }
    return text;
}

std::optional<uint64_t> ParseMaskList(std::wstring_view text)
{
    if (text.empty())
    {
        return std::nullopt;
    }
    uint64_t mask = 0;
    for (const auto part : std::views::split(text, L','))
    {
        const std::wstring_view item(part.begin(), part.end());
        const size_t dash = item.find(L'-');
        const auto first = win32ui::ParseUnsigned(item.substr(0, dash));
        const auto last = dash == std::wstring_view::npos ? first : win32ui::ParseUnsigned(item.substr(dash + 1));
        if (!first || !last || *first > *last || *last >= kMaxGroupProcessors)
        {
            return std::nullopt;
        }
        mask |= RangeMask(static_cast<unsigned>(*first), static_cast<unsigned>(*last));
    }
    return mask;
}

} // namespace thread_sim::platform
