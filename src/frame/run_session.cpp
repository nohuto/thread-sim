// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/run_session.h"

#include "engine/snapshot.h"
#include "engine/workload_backend.h"
#include "frame/details_window.h"
#include "frame/window_detail.h"

#include <win32ui/system/strings.h>

#include <algorithm>
#include <utility>

namespace thread_sim::frame
{

using namespace window_detail;

void RunSession::Create(const engine::WorkloadOptions& workload)
{
    controller_ = std::make_unique<engine::RunController>([options = workload] { return engine::MakeWorkloadBackend(options); }, this);
}

void RunSession::Shutdown()
{
    SetPostTarget(nullptr);
    controller_.reset();
}

bool RunSession::NotifySnapshotReady() noexcept
{
    const HWND target = post_target_.load(std::memory_order_acquire);
    return target && PostMessageW(target, kSnapshotMessage, 0, 0) != FALSE;
}

platform::Status RunSession::Start(engine::RunConfig&& config, const std::vector<uint64_t>& thread_keys, const platform::Topology& topology, platform::Environment&& environment)
{
    platform::Status status = controller_->Start(config, topology, std::move(environment));
    if (!status)
    {
        return status;
    }
    run_config_ = std::move(config);
    run_keys_ = thread_keys;
    ui_generation_ = controller_->current_generation();
    results_stale_ = false;
    snapshot_.reset();
    return status;
}

bool RunSession::ApplyDue(HWND hwnd)
{
    // taking the snapshot would clear the mailbox pending flag
    const double since = ElapsedMs(last_apply_qpc_);
    if (since >= kMinSnapshotApplyMs)
    {
        return true;
    }
    if (!apply_timer_armed_)
    {
        apply_timer_armed_ = SetTimer(hwnd, kApplyTimer, static_cast<UINT>(kMinSnapshotApplyMs - since) + 1, nullptr) != 0;
    }
    return false;
}

void RunSession::EndApplyTimer(HWND hwnd)
{
    KillTimer(hwnd, kApplyTimer);
    apply_timer_armed_ = false;
}

bool RunSession::ApplyLatest(int64_t start, bool& was_final, bool& wrong_generation)
{
    last_apply_qpc_ = start;
    std::shared_ptr<const engine::RunSnapshot> snapshot = controller_->TakeLatest();
    wrong_generation = snapshot && snapshot->generation != ui_generation_;
    if (!snapshot || wrong_generation || snapshot->sequence <= (snapshot_ ? snapshot_->sequence : 0))
    {
        return false;
    }
    was_final = snapshot_ && engine::IsTerminal(snapshot_->state);
    snapshot_ = std::move(snapshot);
    return true;
}

void RunSession::ApplyThreadPolicy(uint32_t index, const engine::ThreadConfig& thread, bool changed, bool apply_group_affinity)
{
    const bool accepted = live() && controller_->ApplyThreadPolicy(index, thread.scheduling, thread.affinity, apply_group_affinity);
    if (changed && !accepted)
    {
        InvalidateResults();
    }
}

bool RunSession::live() const
{
    return snapshot_ && (snapshot_->state == engine::RunState::kStarting || snapshot_->state == engine::RunState::kActive);
}

bool RunSession::LivePolicyEditable(size_t thread_count, const std::vector<uint32_t>& selected) const
{
    // live changes use config order at start, independent of table sorting
    if (selected.empty() || !live() || thread_count != run_config_.threads.size())
    {
        return false;
    }
    return std::ranges::all_of(selected, [&](uint32_t thread) { return run_config_.threads[thread].active; });
}

DetailsContent RunSession::DetailsOf(const engine::ThreadConfig& current, uint64_t key) const
{
    const auto found = std::ranges::find(run_keys_, key);
    if (!snapshot_ || found == run_keys_.end())
    {
        return {&current};
    }
    const size_t run_index = static_cast<size_t>(found - run_keys_.begin());
    return {results_stale_ ? &run_config_.threads[run_index] : &current, snapshot_.get(), &snapshot_->threads[run_index]};
}

std::wstring RunSession::TipText() const
{
    if (!snapshot_)
    {
        return {};
    }
    const engine::RunSnapshot& run = *snapshot_;
    std::wstring text = L"Run " + run.run_id + L"\nStarted " + run.started_utc + (run.ended_utc.empty() ? L"" : L", ended " + run.ended_utc) + L" (UTC)";
    text += L"\nSample interval " + std::to_wstring(run.sample_interval_ms) + L" ms";
    if (run.last_sample_interval_us)
    {
        text += L", last " + win32ui::FormatFixed(static_cast<double>(*run.last_sample_interval_us) / 1000.0, 1) + L" ms";
    }
    if (run.failure)
    {
        text += L"\nFailed: " + run.failure->Describe();
    }
    if (results_stale_)
    {
        text += L"\nThe config changed after this run, the table shows no results, Details keep the run's values";
    }
    return text;
}

} // namespace thread_sim::frame
