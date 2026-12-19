// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/run_controller.h"

#include "engine/results_export.h"
#include "engine/validation.h"
#include "platform/process_settings.h"
#include "platform/topology.h"

#include <win32ui/system/clock.h>
#include <win32ui/system/worker.h>

#include <bcrypt.h>
#include <process.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <exception>

namespace thread_sim::engine
{

SnapshotMailbox::SnapshotMailbox(NotificationSink* sink)
    : sink_(sink)
{
}

void SnapshotMailbox::Publish(std::shared_ptr<const RunSnapshot> snapshot)
{
    {
        std::lock_guard lock(mutex_);
        latest_ = std::move(snapshot);
    }
#if defined(THREAD_SIM_DEV)
    published_.fetch_add(1, std::memory_order_relaxed);
#endif
    if (!pending_.exchange(true, std::memory_order_acq_rel))
    {
#if defined(THREAD_SIM_DEV)
        notified_.fetch_add(1, std::memory_order_relaxed);
#endif
        std::lock_guard sink_lock(sink_mutex_);
        if (!sink_ || !sink_->NotifySnapshotReady())
        {
            // consumer polling recovers lost notifications during a run
            pending_.store(false, std::memory_order_release);
        }
    }
}

void SnapshotMailbox::DisconnectSink()
{
    std::lock_guard lock(sink_mutex_);
    sink_ = nullptr;
}

std::shared_ptr<const RunSnapshot> SnapshotMailbox::Take()
{
    // clear before reading so the next publish can request a notification
    pending_.store(false, std::memory_order_release);
    std::lock_guard lock(mutex_);
    return latest_;
}

RunContext::RunContext(const RunPlan& plan, SnapshotMailbox* mailbox, std::shared_ptr<const std::atomic<bool>> sample_other_threads)
    : plan_(plan), mailbox_(mailbox), sample_other_threads_(std::move(sample_other_threads))
{
}

platform::Status RunContext::Initialize()
{
    stop_event_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stop_event_)
    {
        return platform::LastWin32Error(L"CreateEventW (stop)");
    }
    request_event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!request_event_)
    {
        return platform::LastWin32Error(L"CreateEventW (requests)");
    }
    const size_t count = plan_.config.threads.size();
    thread_events_.resize(count);
    for (auto& event : thread_events_)
    {
        event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!event)
        {
            return platform::LastWin32Error(L"CreateEventW (thread request)");
        }
    }
    static_assert(static_cast<uint8_t>(ThreadRequest::kRun) == 0);
    desired_ = std::make_unique<std::atomic<uint8_t>[]>(count);
    live_change_counts_.resize(count);
    return platform::Status::Ok();
}

HANDLE RunContext::ThreadEvent(size_t thread) const noexcept
{
    return thread < thread_events_.size() ? thread_events_[thread].get() : nullptr;
}

ThreadRequest RunContext::Desired(size_t thread) const noexcept
{
    if (stop_all_.load(std::memory_order_acquire))
    {
        return ThreadRequest::kStop;
    }
    if (thread >= plan_.config.threads.size())
    {
        return ThreadRequest::kStop;
    }
    return static_cast<ThreadRequest>(desired_[thread].load(std::memory_order_acquire));
}

void RunContext::SetRunOrigin(int64_t qpc) noexcept
{
    origin_qpc_.store(qpc, std::memory_order_release);
}

int64_t RunContext::ElapsedSinceOriginUs(int64_t qpc) const noexcept
{
    const int64_t origin = origin_qpc_.load(std::memory_order_acquire);
    return win32ui::QpcClock::TicksToMicroseconds(qpc - (origin ? origin : plan_.start_qpc));
}

void RunContext::Publish(RunSnapshot snapshot)
{
    if (snapshot.other_threads && !sample_other_threads())
    {
        snapshot.other_threads.reset();
    }
    snapshot.generation = plan_.generation;
    snapshot.sequence = ++sequence_;
    snapshot.threads.resize(plan_.config.threads.size());
    const bool final = IsTerminal(snapshot.state);
    {
        std::lock_guard lock(policy_mutex_);
        if (final)
        {
            published_changes_ = std::make_shared<const std::vector<LiveChange>>(std::move(live_changes_));
            snapshot.older_changes = std::move(older_changes_);
        }
        else if (!published_changes_)
        {
            // only the final export needs the whole log
            const auto recent = std::span(live_changes_).last(std::min(live_changes_.size(), kMaxThreads));
            published_changes_ = std::make_shared<const std::vector<LiveChange>>(recent.begin(), recent.end());
        }
        snapshot.live_changes = published_changes_;
        for (size_t index = 0; index < snapshot.threads.size(); ++index)
        {
            auto& thread = snapshot.threads[index];
            if (!plan_.config.threads[index].active)
            {
                thread = ThreadSnapshot{};
            }
            thread.index = static_cast<uint32_t>(index);
            thread.active = plan_.config.threads[index].active;
            thread.live_change_count = index < live_change_counts_.size() ? live_change_counts_[index] : 0;
        }
    }
    snapshot.topology = plan_.topology;
    snapshot.environment = plan_.environment;
    if (snapshot.origin_qpc == 0)
    {
        snapshot.origin_qpc = origin_qpc_.load(std::memory_order_acquire);
    }
    if (final && snapshot.end_qpc == 0)
    {
        snapshot.end_qpc = win32ui::QpcClock::Now();
    }
    auto shared = std::make_shared<const RunSnapshot>(std::move(snapshot));
    last_ = shared;
    mailbox_->Publish(std::move(shared));
    published_final_ = published_final_ || final;
}

void RunContext::RequestStopAll()
{
    if (stop_all_.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }
    SetEvent(stop_event_.get());
    SetEvent(request_event_.get());
}

void RunContext::RequestThreads(std::span<const uint32_t> threads, ThreadRequest request)
{
    bool changed = false;
    for (uint32_t thread : threads)
    {
        if (thread >= plan_.config.threads.size() || !plan_.config.threads[thread].active || stop_requested())
        {
            continue;
        }
        auto current = desired_[thread].load(std::memory_order_acquire);
        while (current != static_cast<uint8_t>(ThreadRequest::kStop) && current != static_cast<uint8_t>(request))
        {
            if (desired_[thread].compare_exchange_weak(current, static_cast<uint8_t>(request), std::memory_order_acq_rel))
            {
                SetEvent(ThreadEvent(thread));
                changed = true;
                break;
            }
        }
    }
    if (changed)
    {
        SetEvent(request_event_.get());
    }
}

bool RunContext::QueueThreadPolicy(ThreadPolicyRequest request)
{
    {
        std::lock_guard lock(policy_mutex_);
        if (live_changes_closed_)
        {
            return false;
        }
        policy_requests_.push_back(std::move(request));
    }
    SetEvent(request_event_.get());
    return true;
}

std::vector<ThreadPolicyRequest> RunContext::TakeThreadPolicies(bool close)
{
    std::vector<ThreadPolicyRequest> requests;
    std::lock_guard lock(policy_mutex_);
    live_changes_closed_ = live_changes_closed_ || close;
    requests.swap(policy_requests_);
    return requests;
}

void RunContext::RecordLiveChange(LiveChange change)
{
    std::lock_guard lock(policy_mutex_);
    AppendLiveChange(std::move(change));
}

void RunContext::AppendLiveChange(LiveChange change)
{
    change.elapsed_us = run_origin() ? ElapsedSinceOriginUs(win32ui::QpcClock::Now()) : 0;
    if (change.thread_index && *change.thread_index < live_change_counts_.size() && live_change_counts_[*change.thread_index] < UINT32_MAX)
    {
        ++live_change_counts_[*change.thread_index];
    }
    live_changes_.push_back(std::move(change));
    if (live_changes_.size() == 2 * kMaxThreads)
    {
        if (!older_changes_)
        {
            older_changes_ = std::make_shared<LiveChangeLog>();
        }
        older_changes_->Append(std::span(live_changes_).first(kMaxThreads));
        live_changes_.erase(live_changes_.begin(), live_changes_.begin() + kMaxThreads);
    }
    published_changes_.reset();
}

platform::Status RunContext::ApplyProcessChange(std::wstring setting, const std::function<std::wstring()>& value, const std::function<platform::Status()>& apply)
{
    platform::Status status;
    {
        std::lock_guard lock(policy_mutex_);
        status = apply();
        if (live_changes_closed_)
        {
            return status;
        }
        LiveChange change;
        change.setting = std::move(setting);
        change.value = value();
        change.succeeded = status.ok();
        if (!status)
        {
            change.error = status.error();
        }
        AppendLiveChange(std::move(change));
    }
    SetEvent(request_event_.get());
    return status;
}

namespace
{

std::wstring ExceptionText(const std::exception& exception)
{
    std::wstring text;
    for (const char* ch = exception.what(); ch && *ch; ++ch)
    {
        text.push_back(static_cast<unsigned char>(*ch));
    }
    return text;
}

std::wstring MakeRunId()
{
    SYSTEMTIME time = {};
    GetSystemTime(&time);
    uint32_t random = 0;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&random), sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
    {
        const uint64_t mix = static_cast<uint64_t>(win32ui::QpcClock::Now()) ^ (static_cast<uint64_t>(GetCurrentProcessId()) * 2654435761ull);
        random = static_cast<uint32_t>(mix ^ (mix >> 32));
    }
    wchar_t buffer[48] = {};
    swprintf_s(buffer, L"%04u%02u%02u-%02u%02u%02u-%08X", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, random);
    return buffer;
}

}

struct RunController::CoordinatorState
{
    explicit CoordinatorState(const RunController& controller)
        : mailbox(controller.mailbox_), context(plan, mailbox.get(), controller.sample_other_threads_)
    {
    }

    std::shared_ptr<SnapshotMailbox> mailbox;
    RunPlan plan;
    std::unique_ptr<Backend> backend;
    RunContext context;
    // first side to let go sets it, the second deletes, the controller lets go only after the stop timeout
    std::atomic<bool> released{false};
};

RunController::RunController(BackendFactory factory, NotificationSink* sink)
    : factory_(std::move(factory)), mailbox_(std::make_shared<SnapshotMailbox>(sink)), sample_other_threads_(std::make_shared<std::atomic<bool>>(false))
{
}

RunController::~RunController()
{
    if (coordinator_)
    {
        RequestStopAll();
        if (WaitForSingleObject(coordinator_.get(), 5000) != WAIT_OBJECT_0)
        {
            mailbox_->DisconnectSink();
            if (!state_->released.exchange(true, std::memory_order_acq_rel))
            {
                state_.release();
            }
        }
    }
}

platform::Status RunController::Start(const RunConfig& config, const platform::Topology& topology, platform::Environment environment)
{
    if (!TryReap())
    {
        return platform::ValidationError(L"Start run", L"The previous run is still stopping.");
    }
    const auto process = platform::QueryProcessSettings();
    if (!process)
    {
        return process.error();
    }
    const ValidationResult validation = Validate(config, topology, process.value());
    const size_t errors = validation.ErrorCount();
    if (errors)
    {
        const auto first = std::ranges::find(validation.issues, IssueSeverity::kError, &ValidationIssue::severity);
        std::wstring detail = first->message;
        if (errors > 1)
        {
            detail += L" (" + std::to_wstring(errors - 1) + L" more)";
        }
        return platform::ValidationError(L"Start run", detail);
    }

    auto state = std::make_unique<CoordinatorState>(*this);
    RunPlan& plan = state->plan;
    plan.generation = generation_ + 1;
    plan.run_id = MakeRunId();
    plan.started_utc = UtcNowIso8601();
    plan.start_qpc = win32ui::QpcClock::Now();
    plan.config = config;
    plan.topology = std::make_shared<const platform::Topology>(topology);
    plan.environment = std::make_shared<const platform::Environment>(std::move(environment));
    state->backend = factory_ ? factory_() : nullptr;
    if (!state->backend)
    {
        return platform::InternalError(L"Start run", L"No execution backend is available.");
    }
    if (auto status = state->context.Initialize(); !status)
    {
        return status;
    }

    generation_ = plan.generation;
    state_ = std::move(state);

    // publish before coordinator creation to fix sequence order without suspending it
    RunSnapshot starting;
    starting.state = RunState::kStarting;
    starting.run_id = plan.run_id;
    starting.started_utc = plan.started_utc;
    starting.requested_duration_s = config.duration_s;
    starting.sample_interval_ms = config.sample_interval_ms;
    starting.qpc_frequency = win32ui::QpcClock::Frequency();
    state_->context.Publish(std::move(starting));

    const uintptr_t thread = _beginthreadex(nullptr, 0, &RunController::CoordinatorEntry, state_.get(), 0, nullptr);
    if (thread == 0)
    {
        const platform::Error error = platform::CrtError(errno, L"_beginthreadex (run coordinator)");
        RunSnapshot failed = *state_->context.last_published();
        failed.state = RunState::kFailed;
        failed.ended_utc = UtcNowIso8601();
        failed.failure = error;
        state_->context.Publish(std::move(failed));
        state_->backend.reset();
        state_.reset();
        return error;
    }
    coordinator_.reset(reinterpret_cast<HANDLE>(thread));
    return platform::Status::Ok();
}

unsigned __stdcall RunController::CoordinatorEntry(void* parameter)
{
    auto* state = static_cast<CoordinatorState*>(parameter);
    Coordinate(*state);
    if (state->released.exchange(true, std::memory_order_acq_rel))
    {
        delete state;
    }
    return 0;
}

void RunController::Coordinate(CoordinatorState& state)
{
    win32ui::NameThread(GetCurrentThread(), L"CoordThread");
    std::optional<platform::Error> fault;
    try
    {
        state.backend->Run(state.context);
    }
    catch (const std::bad_alloc&)
    {
        fault = platform::InternalError(L"Run backend", L"Out of memory.");
    }
    catch (const std::exception& exception)
    {
        fault = platform::InternalError(L"Run backend", ExceptionText(exception));
    }
    catch (...)
    {
        fault = platform::InternalError(L"Run backend", L"An unknown exception interrupted the backend.");
    }
    // destroy on the coordinator so backend destructor joins cannot block the ui
    state.backend.reset();
    if (!state.context.published_final())
    {
        RunSnapshot failed = *state.context.last_published();
        failed.state = RunState::kFailed;
        failed.run_id = state.plan.run_id;
        failed.started_utc = state.plan.started_utc;
        failed.ended_utc = UtcNowIso8601();
        failed.failure = fault ? *fault : platform::InternalError(L"Run backend", L"The backend returned without a final state.");
        state.context.TakeThreadPolicies(true);
        state.context.Publish(std::move(failed));
    }
}

void RunController::RequestThreads(std::span<const uint32_t> threads, ThreadRequest request)
{
    if (state_)
    {
        state_->context.RequestThreads(threads, request);
    }
}

void RunController::RequestStopAll()
{
    if (state_)
    {
        state_->context.RequestStopAll();
    }
}

bool RunController::ApplyThreadPolicy(uint32_t thread, const SchedulingConfig& scheduling, const ThreadAffinityConfig& affinity, bool apply_group_affinity)
{
    return state_ && state_->context.QueueThreadPolicy({thread, scheduling, affinity, apply_group_affinity});
}

platform::Status RunController::ApplyProcessChange(std::wstring setting, const std::function<std::wstring()>& value, const std::function<platform::Status()>& apply)
{
    return state_ ? state_->context.ApplyProcessChange(std::move(setting), value, apply) : apply();
}

void RunController::SetSampleOtherThreads(bool enabled) noexcept
{
    sample_other_threads_->store(enabled, std::memory_order_relaxed);
}

void RunController::RequestSample()
{
    if (coordinator_)
    {
        SetEvent(state_->context.request_event());
    }
}

std::shared_ptr<const RunSnapshot> RunController::TakeLatest()
{
    return mailbox_->Take();
}

bool RunController::TryReap()
{
    if (!coordinator_)
    {
        return true;
    }
    if (WaitForSingleObject(coordinator_.get(), 0) != WAIT_OBJECT_0)
    {
        return false;
    }
    coordinator_.reset();
    state_.reset();
    return true;
}

#if defined(THREAD_SIM_DEV)
bool RunController::WaitIdle(uint32_t timeout_ms)
{
    if (!coordinator_)
    {
        return true;
    }
    WaitForSingleObject(coordinator_.get(), timeout_ms);
    return TryReap();
}
#endif

std::wstring UtcNowIso8601()
{
    SYSTEMTIME time = {};
    GetSystemTime(&time);
    wchar_t buffer[40] = {};
    swprintf_s(buffer, L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
    return buffer;
}

}
