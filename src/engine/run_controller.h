// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#pragma once

#include "engine/config.h"
#include "engine/snapshot.h"
#include "platform/environment.h"
#include "platform/error.h"

#include <win32ui/handle_owner.h>

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace thread_sim::platform
{
struct Topology;
}

namespace thread_sim::engine
{

class NotificationSink
{
  public:
    // engine threads call this, must be cheap, thread safe and nonblocking
    virtual bool NotifySnapshotReady() noexcept = 0;

  protected:
    ~NotificationSink() = default;
};

// single replaceable slot, a publish notifies again after a take or a failed notification
class SnapshotMailbox
{
  public:
    explicit SnapshotMailbox(NotificationSink* sink);
    void Publish(std::shared_ptr<const RunSnapshot> snapshot);
    std::shared_ptr<const RunSnapshot> Take();
    void DisconnectSink();

  private:
    NotificationSink* sink_;
    std::mutex sink_mutex_;
    std::mutex mutex_;
    std::shared_ptr<const RunSnapshot> latest_;
    std::atomic<bool> pending_{false};
#if defined(THREAD_SIM_DEV)
    std::atomic<uint64_t> published_{0};
    std::atomic<uint64_t> notified_{0};

  public:
    uint64_t published() const noexcept
    {
        return published_.load(std::memory_order_relaxed);
    }

    uint64_t notified() const noexcept
    {
        return notified_.load(std::memory_order_relaxed);
    }
#endif
};

enum class ThreadRequest : uint8_t
{
    kRun = 0,
    kSuspend,
    kStop,
};

// topology and environment captured at Start, shared with every snapshot
struct RunPlan
{
    uint64_t generation = 0;
    std::wstring run_id;
    std::wstring started_utc;
    int64_t start_qpc = 0;
    RunConfig config;
    std::shared_ptr<const platform::Topology> topology;
    std::shared_ptr<const platform::Environment> environment;
};

struct ThreadPolicyRequest
{
    uint32_t thread = 0;
    SchedulingConfig scheduling;
    ThreadAffinityConfig affinity;
    bool apply_group_affinity = false;
};

// shared by ui, coordinator and workers
class RunContext
{
  public:
    RunContext(const RunPlan& plan, SnapshotMailbox* mailbox, std::shared_ptr<const std::atomic<bool>> sample_other_threads = {});
    RunContext(const RunContext&) = delete;
    RunContext& operator=(const RunContext&) = delete;

    const RunPlan& plan() const noexcept
    {
        return plan_;
    }

    HANDLE stop_event() const noexcept
    {
        return stop_event_.get();
    }

    HANDLE request_event() const noexcept
    {
        return request_event_.get();
    }

    HANDLE ThreadEvent(size_t thread) const noexcept;

    bool stop_requested() const noexcept
    {
        return stop_all_.load(std::memory_order_acquire);
    }

    ThreadRequest Desired(size_t thread) const noexcept;
    void SetRunOrigin(int64_t qpc) noexcept;

    int64_t run_origin() const noexcept
    {
        return origin_qpc_.load(std::memory_order_acquire);
    }

    int64_t ElapsedSinceOriginUs(int64_t qpc) const noexcept;

    bool sample_other_threads() const noexcept
    {
        return sample_other_threads_ && sample_other_threads_->load(std::memory_order_relaxed);
    }

    void Publish(RunSnapshot snapshot);

    bool published_final() const noexcept
    {
        return published_final_;
    }

    std::shared_ptr<const RunSnapshot> last_published() const noexcept
    {
        return last_;
    }

    void RequestStopAll();
    void RequestThreads(std::span<const uint32_t> threads, ThreadRequest request);
    bool QueueThreadPolicy(ThreadPolicyRequest request);
    std::vector<ThreadPolicyRequest> TakeThreadPolicies(bool close);
    void RecordLiveChange(LiveChange change);
    // setter runs under the log lock, so a change is either logged or made after the log closed, value is read after it to name what Windows applied
    platform::Status ApplyProcessChange(std::wstring setting, const std::function<std::wstring()>& value, const std::function<platform::Status()>& apply);
    platform::Status Initialize();

  private:
    void AppendLiveChange(LiveChange change);

    const RunPlan& plan_;
    SnapshotMailbox* mailbox_;
    std::shared_ptr<const std::atomic<bool>> sample_other_threads_;
    win32ui::UniqueHandle stop_event_;
    win32ui::UniqueHandle request_event_;
    std::vector<win32ui::UniqueHandle> thread_events_;
    std::atomic<bool> stop_all_{false};
    std::unique_ptr<std::atomic<uint8_t>[]> desired_;
    std::atomic<int64_t> origin_qpc_{0};
    uint64_t sequence_ = 0;
    bool published_final_ = false;
    std::shared_ptr<const RunSnapshot> last_;
    std::mutex policy_mutex_;
    std::vector<ThreadPolicyRequest> policy_requests_;
    std::deque<LiveChange> live_changes_;
    uint64_t live_changes_dropped_ = 0;
    std::shared_ptr<const std::vector<LiveChange>> published_changes_;
    std::vector<uint64_t> live_change_counts_;
    bool live_changes_closed_ = false;
};

class Backend
{
  public:
    // must not throw, destroyed on the coordinator after Run or in Start when no coordinator starts
    virtual ~Backend() = default;
    // runs on the coordinator, honors stop promptly, joins every thread, ends completed or failed
    virtual void Run(RunContext& context) = 0;
};

using BackendFactory = std::function<std::unique_ptr<Backend>()>;

class RunController
{
  public:
    RunController(BackendFactory factory, NotificationSink* sink);
    ~RunController();
    RunController(const RunController&) = delete;
    RunController& operator=(const RunController&) = delete;

    platform::Status Start(const RunConfig& config, const platform::Topology& topology, platform::Environment environment = {});
    void RequestThreads(std::span<const uint32_t> threads, ThreadRequest request);
    void RequestStopAll();

    bool ApplyThreadPolicy(uint32_t thread, const SchedulingConfig& scheduling, const ThreadAffinityConfig& affinity, bool apply_group_affinity = false);
    platform::Status ApplyProcessChange(std::wstring setting, const std::function<std::wstring()>& value, const std::function<platform::Status()>& apply);

    void SetSampleOtherThreads(bool enabled) noexcept;
    void RequestSample();

    std::shared_ptr<const RunSnapshot> TakeLatest();

    uint64_t current_generation() const noexcept
    {
        return generation_;
    }

    bool busy() const noexcept
    {
        return static_cast<bool>(coordinator_);
    }

    bool TryReap();
#if defined(THREAD_SIM_DEV)
    bool WaitIdle(uint32_t timeout_ms);

    const SnapshotMailbox& mailbox() const noexcept
    {
        return *mailbox_;
    }
#endif

  private:
    static unsigned __stdcall CoordinatorEntry(void* parameter);
    struct CoordinatorState;
    static void Coordinate(CoordinatorState& state);

    BackendFactory factory_;
    std::shared_ptr<SnapshotMailbox> mailbox_;
    std::shared_ptr<std::atomic<bool>> sample_other_threads_;
    uint64_t generation_ = 0;
    std::unique_ptr<CoordinatorState> state_;
    win32ui::UniqueHandle coordinator_;
};

std::wstring UtcNowIso8601();

} // namespace thread_sim::engine
