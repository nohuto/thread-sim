// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/run_controller.h"
#include "engine/snapshot.h"
#include "engine/workload_backend.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <memory>

namespace thread_sim::frame
{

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
    uint64_t CommitGeneration() noexcept;
    std::shared_ptr<const engine::RunSnapshot> TakeLatest(bool& wrong_generation);
    uint64_t generation() const noexcept
    {
        return ui_generation_;
    }
    engine::RunController& controller() const noexcept
    {
        return *controller_;
    }

  private:
    uint64_t ui_generation_ = 0;
    std::atomic<HWND> post_target_{nullptr};
    std::unique_ptr<engine::RunController> controller_;
};

}
