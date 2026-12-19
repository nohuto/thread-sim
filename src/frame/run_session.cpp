// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "frame/run_session.h"

#include "frame/window_detail.h"

namespace thread_sim::frame
{

using namespace window_detail;

void RunSession::Create(const engine::WorkloadOptions& workload)
{
    controller_ = std::make_unique<engine::RunController>([workload] { return engine::MakeWorkloadBackend(workload); }, this);
}

void RunSession::Shutdown()
{
    SetPostTarget(nullptr);
    // after this no run calls back into the window
    controller_.reset();
}

bool RunSession::NotifySnapshotReady() noexcept
{
    // engine thread must use the atomic copy, not hwnd_
    const HWND target = post_target_.load(std::memory_order_acquire);
    return target && PostMessageW(target, kSnapshotMessage, 0, 0) != FALSE;
}

uint64_t RunSession::CommitGeneration() noexcept
{
    ui_generation_ = controller_->current_generation();
    return ui_generation_;
}

std::shared_ptr<const engine::RunSnapshot> RunSession::TakeLatest(bool& wrong_generation)
{
    wrong_generation = false;
    std::shared_ptr<const engine::RunSnapshot> snapshot = controller_->TakeLatest();
    if (!snapshot)
    {
        return {};
    }
    if (snapshot->generation != ui_generation_)
    {
        wrong_generation = true;
        return {};
    }
    return snapshot;
}

}
