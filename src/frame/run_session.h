// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/config.h"
#include "engine/run_controller.h"
#include "platform/environment.h"
#include "platform/error.h"
#include "platform/topology.h"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace thread_sim::engine
{
struct RunSnapshot;
struct WorkloadOptions;
} // namespace thread_sim::engine

namespace thread_sim::frame
{

struct DetailsContent;

class RunSession final : public engine::NotificationSink
{
  public:
    void Create(const engine::WorkloadOptions& workload);
    void Shutdown();

    void SetPostTarget(HWND target) noexcept
    {
        post_target_.store(target, std::memory_order_release);
    }

    bool NotifySnapshotReady() noexcept override;
    platform::Result<uint64_t> Start(engine::RunConfig&& config, const std::vector<uint64_t>& thread_keys, const platform::Topology& topology, platform::Environment&& environment);
    bool ApplyDue(HWND hwnd);
    void EndApplyTimer(HWND hwnd);
    bool ApplyLatest(int64_t start, bool& was_final, bool& wrong_generation);

    void InvalidateResults()
    {
        results_stale_ = snapshot_ != nullptr;
    }

    void ApplyThreadPolicy(uint32_t index, const engine::ThreadConfig& thread, bool changed, bool apply_group_affinity = false);

    std::shared_ptr<const engine::RunSnapshot> table_snapshot() const
    {
        return results_stale_ ? nullptr : snapshot_;
    }

    bool live() const;
    bool LivePolicyEditable(size_t thread_count, const std::vector<uint32_t>& selected) const;
    DetailsContent DetailsOf(const engine::ThreadConfig& current, uint64_t key) const;
    std::wstring TipText() const;

    const std::shared_ptr<const engine::RunSnapshot>& snapshot() const noexcept
    {
        return snapshot_;
    }

    const engine::RunConfig& run_config() const noexcept
    {
        return run_config_;
    }

    uint64_t generation() const noexcept
    {
        return ui_generation_;
    }

    engine::RunController& controller() const noexcept
    {
        return *controller_;
    }

  private:
    std::shared_ptr<const engine::RunSnapshot> TakeLatest(bool& wrong_generation);

    std::vector<uint64_t> run_keys_;
    engine::RunConfig run_config_;
    std::shared_ptr<const engine::RunSnapshot> snapshot_;
    uint64_t ui_generation_ = 0;
    int64_t last_apply_qpc_ = 0;
    bool apply_timer_armed_ = false;
    bool results_stale_ = false;
    std::atomic<HWND> post_target_{nullptr};
    std::unique_ptr<engine::RunController> controller_;
};

} // namespace thread_sim::frame
