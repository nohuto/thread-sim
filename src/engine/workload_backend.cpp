// Copyright (C) 2026 nohuto
// SPDX-License-Identifier: AGPL-3.0-or-later

#include "engine/workload_backend.h"

#include "engine/process_threads.h"
#include "engine/workload_metrics.h"
#include "platform/clock.h"
#include "platform/system_threads.h"

#include <win32ui/system/worker.h>

#include <intrin.h>
#include <process.h>

#include <algorithm>
#include <array>
#include <cerrno>

namespace thread_sim::engine
{

namespace
{

using platform::QpcClock;

struct alignas(64) ThreadCounters
{
    std::atomic<ThreadRunState> state{ThreadRunState::kPending};
    std::array<std::byte, 7> counter_padding{};
    std::atomic<uint64_t> batches{0};
    std::atomic<uint64_t> checksum{0};
    std::atomic<uint64_t> missed{0};
    std::atomic<uint64_t> overruns{0};
    LatencyHistogram wake;
    LatencyHistogram mutex;
    std::array<std::atomic<uint64_t>, 32> priority_reads{};
    std::array<std::atomic<uint64_t>, 32> priority_offsets{};
    WriteVersion priority_version;
    std::atomic<bool> priority_measured{false};
    std::array<std::byte, 19> tail_padding{};
};

static_assert(alignof(ThreadCounters) == 64);
static_assert(sizeof(ThreadCounters) % 64 == 0);

class Execution;

struct Thread
{
    ThreadCounters counters;
    Execution* owner = nullptr;
    size_t index = 0;
    win32ui::UniqueHandle handle;
    win32ui::UniqueHandle timer;
    win32ui::UniqueHandle wake_event;
    uint32_t id = 0;
    SchedulingConfig requested_scheduling;
    ThreadAffinityConfig requested_affinity;
    GROUP_AFFINITY initial_affinity{};
    bool suspended = false;
    std::atomic<bool> parked{false};
    std::atomic<DWORD> park_error{ERROR_SUCCESS};
    bool joined = false;
    bool final_times = false;
    std::atomic<bool> finished{false};
    std::atomic<bool> wake_posted{false};
    std::optional<platform::Error> error;
    std::optional<std::wstring> warning;
    std::optional<uint64_t> last_cycles;
};

class CoordinatorPriority
{
  public:
    CoordinatorPriority()
        : previous_(GetThreadPriority(GetCurrentThread()))
    {
    }
    CoordinatorPriority(const CoordinatorPriority&) = delete;
    CoordinatorPriority& operator=(const CoordinatorPriority&) = delete;
    platform::Status Raise()
    {
        if (previous_ == THREAD_PRIORITY_ERROR_RETURN)
        {
            return platform::LastWin32Error(L"GetThreadPriority (coordinator)");
        }
        if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL))
        {
            return platform::LastWin32Error(L"SetThreadPriority (coordinator)");
        }
        raised_ = true;
        return platform::Status::Ok();
    }
    ~CoordinatorPriority()
    {
        if (raised_)
        {
            SetThreadPriority(GetCurrentThread(), previous_);
        }
    }

  private:
    int previous_;
    bool raised_ = false;
};

// new threads take the process boost flag, the toggle also reaches existing threads, so the ones read before get their own flag back
class ProcessBoost
{
  public:
    ProcessBoost()
    {
        BOOL disabled = FALSE;
        if (GetProcessPriorityBoost(GetCurrentProcess(), &disabled))
        {
            original_ = disabled != FALSE;
            current_ = *original_;
        }
        else
        {
            error_ = platform::LastWin32Error(L"GetProcessPriorityBoost");
        }
    }
    ProcessBoost(const ProcessBoost&) = delete;
    ProcessBoost& operator=(const ProcessBoost&) = delete;
    ~ProcessBoost()
    {
        (void)Restore();
    }
    bool changed() const noexcept
    {
        return changed_;
    }
    platform::Status Prepare(bool boosts_off, platform::SystemThreadQuery& query)
    {
        if (!original_)
        {
            return boosts_off ? platform::Status(*error_) : platform::Status::Ok();
        }
        const bool disabled = boosts_off || *original_;
        if (disabled == current_)
        {
            return platform::Status::Ok();
        }
        if (!changed_)
        {
            changed_ = true;
            const auto threads = query.Query(GetCurrentProcessId());
            if (!threads)
            {
                Unread(threads.error());
            }
            else
            {
                for (const auto& thread : threads.value())
                {
                    win32ui::UniqueHandle handle(OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_LIMITED_INFORMATION, FALSE, thread.thread_id));
                    if (!handle)
                    {
                        // a thread that exited after the query has no flag to restore
                        if (GetLastError() != ERROR_INVALID_PARAMETER)
                        {
                            Unread(platform::LastWin32Error(L"OpenThread (other thread)"));
                        }
                        continue;
                    }
                    FILETIME created{}, exited{}, kernel{}, user{};
                    if (!GetThreadTimes(handle.get(), &created, &exited, &kernel, &user))
                    {
                        Unread(platform::LastWin32Error(L"GetThreadTimes (other thread)"));
                        continue;
                    }
                    // a recycled id can name a thread of another process
                    if (win32ui::FileTimeTicks(created) != static_cast<uint64_t>(thread.create_time))
                    {
                        continue;
                    }
                    BOOL own = FALSE;
                    if (!GetThreadPriorityBoost(handle.get(), &own))
                    {
                        Unread(platform::LastWin32Error(L"GetThreadPriorityBoost (other thread)"));
                        continue;
                    }
                    if ((own != FALSE) != *original_)
                    {
                        kept_.push_back({std::move(handle), own != FALSE});
                    }
                }
            }
        }
        if (!SetProcessPriorityBoost(GetCurrentProcess(), disabled))
        {
            return platform::LastWin32Error(L"SetProcessPriorityBoost");
        }
        current_ = disabled;
        return platform::Status::Ok();
    }
    platform::Status Restore()
    {
        if (!changed_ || restored_)
        {
            return platform::Status::Ok();
        }
        restored_ = true;
        if (!SetProcessPriorityBoost(GetCurrentProcess(), *original_))
        {
            return platform::LastWin32Error(L"SetProcessPriorityBoost (restore)");
        }
        std::optional<platform::Error> failure;
        for (const auto& thread : kept_)
        {
            if (!SetThreadPriorityBoost(thread.handle.get(), thread.disabled) && !failure)
            {
                failure = platform::LastWin32Error(L"SetThreadPriorityBoost (restore other thread)");
            }
        }
        kept_.clear();
        failure = failure ? failure : unread_;
        return failure ? platform::Status(*failure) : platform::Status::Ok();
    }

  private:
    struct Kept
    {
        win32ui::UniqueHandle handle;
        bool disabled = false;
    };

    void Unread(platform::Error error)
    {
        if (!unread_)
        {
            error.detail = L"The priority boost setting of other threads could not be read. Threads with their own setting may now use the process setting.";
            unread_ = std::move(error);
        }
    }

    std::optional<bool> original_;
    std::optional<platform::Error> error_;
    std::optional<platform::Error> unread_;
    bool current_ = false;
    bool changed_ = false;
    bool restored_ = false;
    std::vector<Kept> kept_;
};

class Execution
{
  public:
    Execution(RunContext& context, const WorkloadOptions& options)
        : context_(context), options_(options), invariant_counter_(platform::InvariantTimeStampCounter())
    {
#if defined(THREAD_SIM_DEV)
        invariant_counter_ = invariant_counter_ && !options.force_variable_counter;
#endif
        const auto& plan = context.plan();
        base_.run_id = plan.run_id;
        base_.started_utc = plan.started_utc;
        base_.requested_duration_s = plan.config.duration_s;
        base_.sample_interval_ms = plan.config.sample_interval_ms;
        base_.qpc_frequency = QpcClock::Frequency();
        base_.threads.resize(plan.config.threads.size());
        threads_.reserve(plan.config.threads.size());
        for (size_t index = 0; index < plan.config.threads.size(); ++index)
        {
            auto thread = std::make_unique<Thread>();
            thread->owner = this;
            thread->index = index;
            thread->requested_scheduling = plan.config.threads[index].scheduling;
            thread->requested_affinity = plan.config.threads[index].affinity;
            if (plan.config.threads[index].active)
            {
                ++active_;
            }
            threads_.push_back(std::move(thread));
        }
    }

    ~Execution()
    {
        End();
        for (;;)
        {
            bool pending = waker_ && WaitForSingleObject(waker_.get(), 0) != WAIT_OBJECT_0;
            for (auto& thread : threads_)
            {
                if (!thread->handle || WaitForSingleObject(thread->handle.get(), 0) == WAIT_OBJECT_0)
                {
                    continue;
                }
                pending = true;
                if (thread->suspended && ResumeThread(thread->handle.get()) != static_cast<DWORD>(-1))
                {
                    thread->suspended = false;
                }
                if (!thread->suspended)
                {
                    thread->parked.store(false, std::memory_order_release);
                    SetEvent(context_.ThreadEvent(thread->index));
                }
            }
            if (!pending)
            {
                return;
            }
            WaitForSingleObject(changed_.get(), 20);
        }
    }

    void Abort(const platform::Error& error)
    {
#if defined(THREAD_SIM_DEV)
        observer_enabled_ = false;
#endif
        base_.failure = error;
        End();
        for (auto& thread : threads_)
        {
            if (thread->handle)
            {
                Resume(*thread);
            }
        }
        base_.state = RunState::kStopping;
        Join();
        if (context_.run_origin())
        {
            Sample();
        }
        Finish(RunState::kFailed);
    }

    void Run()
    {
        auto raised = priority_.Raise();
        if (!raised)
        {
            base_.failure = raised.error();
            Finish(RunState::kFailed);
            return;
        }
        base_.coordinator_time_critical = true;
        if (!CreateEvents())
        {
            Finish(RunState::kFailed);
            return;
        }
#if defined(THREAD_SIM_DEV)
        if (options_.setup_delay_ms)
        {
            WaitForSingleObject(context_.stop_event(), options_.setup_delay_ms);
        }
#endif
        ProcessBoost process_boost;
        bool stopped = false;
        bool created = true;
        for (auto& thread : threads_)
        {
            stopped = context_.stop_requested();
            if (stopped)
            {
                break;
            }
            if (!Config(*thread).active)
            {
                continue;
            }
            if (const auto prepared = process_boost.Prepare(!Config(*thread).scheduling.priority_boost_enabled, system_query_); !prepared)
            {
                base_.threads[thread->index].warning = platform::Error(prepared.error()).WithContext(ThreadContext(thread->index, Config(*thread))).Describe();
            }
            created = Setup(*thread);
            if (!created)
            {
                break;
            }
        }
        if (const auto restored = process_boost.Restore(); !restored)
        {
            base_.notices.push_back(restored.error().Describe());
        }
        if (stopped || !created)
        {
            AbortSetup(!created);
            return;
        }
        for (auto& thread : threads_)
        {
            if (!thread->handle || !process_boost.changed())
            {
                continue;
            }
            auto& observed = base_.threads[thread->index];
            if (!SetThreadPriorityBoost(thread->handle.get(), !Config(*thread).scheduling.priority_boost_enabled))
            {
                observed.applied.priority_boost.succeeded = false;
                observed.applied.priority_boost.error = platform::LastWin32Error(L"SetThreadPriorityBoost").WithContext(ThreadContext(thread->index, Config(*thread)));
                observed.error = observed.applied.priority_boost.error;
                ReadThreadPolicy(thread->handle.get(), observed.applied);
                observed.state = ThreadRunState::kFailed;
                base_.failure = *observed.error;
                AbortSetup(true);
                return;
            }
            ReadThreadPolicy(thread->handle.get(), observed.applied);
        }
        base_.state = RunState::kStarting;
        Publish();
        for (auto& thread : threads_)
        {
            if (thread->handle && !Resume(*thread))
            {
                AbortSetup(true);
                return;
            }
        }
        const HANDLE ready_handles[] = {context_.stop_event(), ready_.get(), end_event_.get()};
        const DWORD ready = WaitForMultipleObjects(3, ready_handles, FALSE, INFINITE);
        if (ready != WAIT_OBJECT_0 + 1 || context_.stop_requested())
        {
            if (ready == WAIT_FAILED)
            {
                base_.failure = platform::LastWin32Error(L"WaitForMultipleObjects (start gate)");
            }
            {
                std::lock_guard lock(status_mutex_);
                if (failure_)
                {
                    base_.failure = failure_;
                }
            }
            AbortSetup(base_.failure.has_value());
            return;
        }
        context_.SetRunOrigin(QpcClock::Now());
        SetEvent(gate_.get());
        if (!StartWaker())
        {
            AbortSetup(true);
            return;
        }
        ApplyPendingPolicies();
        Baseline();
        base_.state = RunState::kActive;
        Sample();
        Publish();
        Coordinate();
    }

  private:
    const ThreadConfig& Config(const Thread& thread) const
    {
        return context_.plan().config.threads[thread.index];
    }

    bool CreateEvents()
    {
        for (auto* event : {&gate_, &ready_, &end_event_, &changed_})
        {
            event->reset(CreateEventW(nullptr, event == &changed_ ? FALSE : TRUE, FALSE, nullptr));
            if (!*event)
            {
                base_.failure = platform::LastWin32Error(L"CreateEventW (workload)");
                return false;
            }
        }
        if (std::any_of(context_.plan().config.threads.begin(), context_.plan().config.threads.end(), [](const ThreadConfig& thread) {
                return thread.active && thread.uses_shared_mutex;
            }))
        {
            mutex_.reset(CreateMutexW(nullptr, FALSE, nullptr));
            if (!mutex_)
            {
                base_.failure = platform::LastWin32Error(L"CreateMutexW (shared mutex)");
                return false;
            }
        }
        return true;
    }

    bool Setup(Thread& thread)
    {
        auto& observed = base_.threads[thread.index];
        const auto& config = Config(thread);
        const auto identity = ThreadContext(thread.index, config);
        if (config.activity.work_percent < 100 && config.activity.wake_source == WakeSource::kEvent)
        {
            thread.wake_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            if (!thread.wake_event)
            {
                observed.error = platform::LastWin32Error(L"CreateEventW (activity wake)").WithContext(identity);
                observed.state = ThreadRunState::kFailed;
                base_.failure = observed.error;
                return false;
            }
        }
        if (config.activity.work_percent < 100 && config.activity.wake_source == WakeSource::kTimer)
        {
            auto& outcome = observed.applied.waitable_timer;
            outcome.attempted = true;
            const bool high = config.activity.waitable_timer_kind == WaitableTimerKind::kHighResolution;
#if defined(THREAD_SIM_DEV)
            const bool forced = high && options_.force_high_resolution_fallback;
#else
            const bool forced = false;
#endif
            if (!forced)
            {
                thread.timer.reset(CreateWaitableTimerExW(nullptr, nullptr, high ? CREATE_WAITABLE_TIMER_HIGH_RESOLUTION : 0, TIMER_ALL_ACCESS));
            }
            const DWORD error = forced ? ERROR_INVALID_PARAMETER : GetLastError();
            if (!thread.timer && high && error == ERROR_INVALID_PARAMETER)
            {
                outcome.error = platform::Win32Error(error, L"CreateWaitableTimerExW (high resolution)").WithContext(identity);
                outcome.error->detail = L"High resolution timer unavailable. Using a default timer.";
                thread.timer.reset(CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS));
                if (thread.timer)
                {
                    observed.applied.obtained_waitable_timer_kind = WaitableTimerKind::kDefault;
                    observed.warning = outcome.error->detail;
                }
            }
            if (!thread.timer)
            {
                outcome.error = platform::LastWin32Error(L"CreateWaitableTimerExW").WithContext(identity);
                observed.error = outcome.error;
                observed.state = ThreadRunState::kFailed;
                base_.failure = outcome.error;
                return false;
            }
            outcome.succeeded = true;
            if (!observed.applied.obtained_waitable_timer_kind)
            {
                observed.applied.obtained_waitable_timer_kind = config.activity.waitable_timer_kind;
            }
        }
        unsigned id = 0;
        const uintptr_t created = _beginthreadex(nullptr, 256 * 1024, &Execution::ThreadEntry, &thread, CREATE_SUSPENDED | STACK_SIZE_PARAM_IS_A_RESERVATION, &id);
        if (!created)
        {
            observed.error = platform::CrtError(errno, L"_beginthreadex (thread)").WithContext(identity);
            observed.state = ThreadRunState::kFailed;
            base_.failure = observed.error;
            return false;
        }
        thread.handle.reset(reinterpret_cast<HANDLE>(created));
        // clearing a group affinity goes back to this group, a failed read leaves an empty mask that refuses the clear
        if (!GetThreadGroupAffinity(thread.handle.get(), &thread.initial_affinity))
        {
            thread.initial_affinity = {};
        }
        thread.suspended = true;
        observed.thread_id = id;
        thread.id = id;
        const std::wstring name = L"WorkerThread " + std::to_wstring(thread.index + 1) + L": " + config.name;
        const DWORD named = win32ui::NameThread(thread.handle.get(), name.c_str());
        if (named != ERROR_SUCCESS)
        {
            observed.warning = platform::Win32Error(named, L"SetThreadDescription").WithContext(identity).Describe();
        }
        std::optional<PolicySetting> force_failure;
#if defined(THREAD_SIM_DEV)
        if (options_.force_setter_failure_thread == thread.index)
        {
            force_failure = options_.forced_setting;
        }
#endif
        auto policy = ApplyThreadPolicy(thread.handle.get(), config, thread.index, observed.applied, force_failure);
        if (!policy)
        {
            base_.failure = policy.error();
            observed.state = ThreadRunState::kFailed;
            const auto& applied = observed.applied;
            for (const auto* outcome : {&applied.group_affinity, &applied.selected_cpu_sets, &applied.ideal_processor, &applied.relative_priority, &applied.priority_boost})
            {
                if (outcome->attempted && !outcome->succeeded)
                {
                    observed.error = outcome->error;
                    break;
                }
            }
            return false;
        }
        return true;
    }

    bool UsesWaker(const Thread& thread) const
    {
        const auto& config = Config(thread);
        return config.active && config.activity.work_percent < 100 && config.activity.wake_source != WakeSource::kTimer;
    }

    bool StartWaker()
    {
        if (std::none_of(threads_.begin(), threads_.end(), [&](const auto& thread) { return UsesWaker(*thread); }))
        {
            return true;
        }
#if defined(THREAD_SIM_DEV)
        const bool forced = options_.force_high_resolution_fallback;
#else
        const bool forced = false;
#endif
        if (!forced)
        {
            waker_timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
        }
        const DWORD high_error = forced ? ERROR_INVALID_PARAMETER : GetLastError();
        if (!waker_timer_)
        {
            auto error = platform::Win32Error(high_error, L"CreateWaitableTimerExW (waker high resolution)");
            waker_timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS));
            if (!waker_timer_)
            {
                base_.failure = platform::LastWin32Error(L"CreateWaitableTimerExW (waker)");
            }
            else
            {
                error.detail = L"High resolution waker timer unavailable. Using a default timer.";
            }
            for (auto& thread : threads_)
            {
                if (UsesWaker(*thread))
                {
                    Warn(*thread, error);
                }
            }
            if (!waker_timer_)
            {
                return false;
            }
        }
        const uintptr_t created = _beginthreadex(nullptr, 0, &Execution::WakerEntry, this, 0, nullptr);
        if (!created)
        {
            base_.failure = platform::CrtError(errno, L"_beginthreadex (waker)");
            return false;
        }
        waker_.reset(reinterpret_cast<HANDLE>(created));
        base_.notices.push_back(L"WakerThread runs at Time critical thread priority with priority boosts off and no explicit affinity.");
        return true;
    }

    void FailWaker(platform::Error error)
    {
        {
            std::lock_guard lock(status_mutex_);
            if (!failure_)
            {
                failure_ = std::move(error);
            }
        }
        End();
        SetEvent(changed_.get());
    }

    static unsigned __stdcall WakerEntry(void* parameter)
    {
        auto& execution = *static_cast<Execution*>(parameter);
        try
        {
            execution.WakeWorkers();
        }
        catch (...)
        {
            execution.FailWaker(platform::InternalError(L"Waker", L"An exception interrupted the waker."));
        }
        SetEvent(execution.changed_.get());
        return 0;
    }

    void WakeWorkers()
    {
        const DWORD named = win32ui::NameThread(GetCurrentThread(), L"WakerThread");
        if (named != ERROR_SUCCESS)
        {
            FailWaker(platform::Win32Error(named, L"SetThreadDescription (waker)"));
            return;
        }
        if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL))
        {
            FailWaker(platform::LastWin32Error(L"SetThreadPriority (waker)"));
            return;
        }
        if (!SetThreadPriorityBoost(GetCurrentThread(), TRUE))
        {
            FailWaker(platform::LastWin32Error(L"SetThreadPriorityBoost (waker)"));
            return;
        }
        struct WakeSchedule
        {
            Thread* thread;
            PeriodSchedule schedule;
            uint64_t next = 0;
        };
        std::vector<WakeSchedule> schedules;
        for (auto& thread : threads_)
        {
            if (UsesWaker(*thread))
            {
                schedules.push_back({thread.get(), PeriodSchedule(context_.run_origin(), QpcClock::Frequency(), Config(*thread).activity)});
            }
        }
        const HANDLE handles[] = {context_.stop_event(), end_event_.get(), waker_timer_.get()};
        while (!context_.stop_requested() && !end_.load(std::memory_order_relaxed))
        {
            const int64_t now = QpcClock::Now();
            std::optional<int64_t> earliest;
            for (auto& entry : schedules)
            {
                auto& thread = *entry.thread;
                if (thread.finished.load(std::memory_order_acquire) || context_.Desired(thread.index) == ThreadRequest::kStop)
                {
                    continue;
                }
                // posted wakes would pile up in the queue of a suspended or pending worker
                const ThreadRunState state = thread.counters.state.load(std::memory_order_relaxed);
                const bool takes_wake = context_.Desired(thread.index) != ThreadRequest::kSuspend && state != ThreadRunState::kPending && state != ThreadRunState::kSuspending;
                if (now >= entry.schedule.Boundary(entry.next))
                {
                    const uint64_t due = entry.next;
                    entry.next = entry.schedule.Containing(now) + 1;
                    const bool event = Config(thread).activity.wake_source == WakeSource::kEvent;
                    if (takes_wake && event && !SetEvent(thread.wake_event.get()))
                    {
                        Warn(thread, platform::LastWin32Error(L"SetEvent (activity wake)"));
                    }
                    else if (takes_wake && !event && !thread.wake_posted.exchange(true, std::memory_order_acq_rel) &&
                             !PostThreadMessageW(thread.id, WM_APP, static_cast<WPARAM>(due), 0))
                    {
                        thread.wake_posted.store(false, std::memory_order_release);
                        Warn(thread, platform::LastWin32Error(L"PostThreadMessageW (activity wake)"));
                    }
                }
                const int64_t boundary = entry.schedule.Boundary(entry.next);
                earliest = earliest ? std::min(*earliest, boundary) : boundary;
            }
            if (!earliest)
            {
                return;
            }
            const uint64_t difference = static_cast<uint64_t>(std::max<int64_t>(1, *earliest - QpcClock::Now()));
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<int64_t>(std::max<uint64_t>(1, MultiplyDivide(difference, 10'000'000, static_cast<uint64_t>(QpcClock::Frequency()))));
            if (!SetWaitableTimer(waker_timer_.get(), &due, 0, nullptr, nullptr, FALSE))
            {
                FailWaker(platform::LastWin32Error(L"SetWaitableTimer (waker)"));
                return;
            }
            const DWORD wait = WaitForMultipleObjects(3, handles, FALSE, INFINITE);
            if (wait == WAIT_FAILED)
            {
                FailWaker(platform::LastWin32Error(L"WaitForMultipleObjects (waker)"));
                return;
            }
            if (wait != WAIT_OBJECT_0 + 2)
            {
                return;
            }
        }
    }

    bool Resume(Thread& thread)
    {
        if (thread.suspended)
        {
#if defined(THREAD_SIM_DEV)
            if (!resume_failure_forced_ && thread.parked.load(std::memory_order_acquire) && options_.force_resume_failure_thread == thread.index)
            {
                resume_failure_forced_ = true;
                Fail(thread, platform::Win32Error(ERROR_GEN_FAILURE, L"ResumeThread"));
                return false;
            }
#endif
            const DWORD previous = ResumeThread(thread.handle.get());
            if (previous == static_cast<DWORD>(-1))
            {
                Fail(thread, platform::LastWin32Error(L"ResumeThread"));
                return false;
            }
            thread.suspended = false;
            // the app releases only its own count
            if (previous > 1)
            {
                Warn(thread, platform::InternalError(L"Resume thread", L"Another suspension keeps the thread suspended, suspend count " + std::to_wstring(previous - 1) + L"."));
            }
        }
        if (thread.parked.exchange(false, std::memory_order_acq_rel))
        {
            SetEvent(context_.ThreadEvent(thread.index));
        }
        return true;
    }

    void End() noexcept
    {
        end_.store(true, std::memory_order_relaxed);
        if (end_event_)
        {
            SetEvent(end_event_.get());
        }
    }

    void AbortSetup(bool failed)
    {
        End();
        for (auto& thread : threads_)
        {
            if (thread->handle)
            {
                Resume(*thread);
            }
        }
        Join();
        for (auto& observed : base_.threads)
        {
            if (observed.state != ThreadRunState::kFailed)
            {
                observed.state = ThreadRunState::kStopped;
            }
        }
        Finish(failed ? RunState::kFailed : RunState::kCompleted);
    }

    static unsigned __stdcall ThreadEntry(void* parameter)
    {
        auto& thread = *static_cast<Thread*>(parameter);
        try
        {
            thread.owner->Work(thread);
        }
        catch (...)
        {
            thread.owner->Fail(thread, platform::InternalError(L"Thread workload", L"An exception interrupted the thread."));
        }
        // this wake follows the last access to the thread
        thread.finished.store(true, std::memory_order_release);
        SetEvent(thread.owner->changed_.get());
        return 0;
    }

    void State(Thread& thread, ThreadRunState state)
    {
        // only acknowledgements wake the coordinator, short periods switch too often to sample each change
        const ThreadRunState previous = thread.counters.state.exchange(state, std::memory_order_relaxed);
        if (previous != state && (state == ThreadRunState::kSuspending || state == ThreadRunState::kStopped || state == ThreadRunState::kFailed || previous == ThreadRunState::kSuspending))
        {
            SetEvent(changed_.get());
        }
    }

    void Warn(Thread& thread, platform::Error error)
    {
        error.WithContext(ThreadContext(thread.index, Config(thread)));
        std::lock_guard lock(status_mutex_);
        thread.warning = error.Describe();
    }

    void Fail(Thread& thread, platform::Error error)
    {
        error.WithContext(ThreadContext(thread.index, Config(thread)));
        {
            std::lock_guard lock(status_mutex_);
            thread.error = error;
            if (!failure_)
            {
                failure_ = error;
            }
        }
        State(thread, ThreadRunState::kFailed);
        End();
    }

    bool Release(Thread& thread, bool& owns)
    {
        if (!owns)
        {
            return true;
        }
        owns = false;
        if (!ReleaseMutex(mutex_.get()))
        {
            Fail(thread, platform::LastWin32Error(L"ReleaseMutex"));
            return false;
        }
        return true;
    }

    bool Checkpoint(Thread& thread, bool& owns, bool& resumed)
    {
        auto request = context_.Desired(thread.index);
        if (end_.load(std::memory_order_relaxed) || request == ThreadRequest::kStop)
        {
            if (Release(thread, owns))
            {
                State(thread, ThreadRunState::kStopped);
            }
            return false;
        }
        if (request != ThreadRequest::kSuspend)
        {
            return true;
        }
        thread.parked.store(true, std::memory_order_release);
        State(thread, ThreadRunState::kSuspending);
        SetEvent(changed_.get());
        while (thread.parked.load(std::memory_order_acquire))
        {
            if (WaitForSingleObject(context_.ThreadEvent(thread.index), INFINITE) == WAIT_FAILED)
            {
                thread.park_error.store(GetLastError(), std::memory_order_release);
                SetEvent(changed_.get());
            }
        }
        const DWORD park_error = thread.park_error.load(std::memory_order_acquire);
        if (park_error != ERROR_SUCCESS)
        {
            Fail(thread, platform::Win32Error(park_error, L"WaitForSingleObject (suspend)"));
            return false;
        }
        request = context_.Desired(thread.index);
        if (end_.load(std::memory_order_relaxed) || request == ThreadRequest::kStop)
        {
            if (Release(thread, owns))
            {
                State(thread, ThreadRunState::kStopped);
            }
            return false;
        }
        resumed = true;
        return true;
    }

    bool Acquire(Thread& thread, bool& owns)
    {
        const int64_t requested = QpcClock::Now();
        const HANDLE handles[] = {mutex_.get(), context_.stop_event(), context_.ThreadEvent(thread.index), end_event_.get()};
        const DWORD wait = WaitForMultipleObjects(4, handles, FALSE, INFINITE);
        if (wait == WAIT_FAILED)
        {
            Fail(thread, platform::LastWin32Error(L"WaitForMultipleObjects (shared mutex)"));
            return false;
        }
        const int64_t acquired = QpcClock::Now();
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED_0)
        {
            owns = true;
            thread.counters.mutex.Record(static_cast<uint64_t>(QpcClock::TicksToMicroseconds(acquired - requested)));
            if (wait == WAIT_ABANDONED_0)
            {
                std::lock_guard lock(status_mutex_);
                thread.warning = L"Shared mutex abandoned. Ownership obtained.";
            }
            return true;
        }
        return true;
    }

    bool Rest(Thread& thread, int64_t boundary, uint64_t period)
    {
        const WakeSource source = Config(thread).activity.wake_source;
        if (source != WakeSource::kTimer)
        {
            DWORD wait = WAIT_FAILED;
            if (source == WakeSource::kEvent)
            {
                const HANDLE handles[] = {thread.wake_event.get(), context_.stop_event(), context_.ThreadEvent(thread.index), end_event_.get()};
                wait = WaitForMultipleObjects(4, handles, FALSE, INFINITE);
            }
            else
            {
                const HANDLE handles[] = {context_.stop_event(), context_.ThreadEvent(thread.index), end_event_.get()};
                wait = MsgWaitForMultipleObjectsEx(3, handles, INFINITE, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
            }
            if (wait == WAIT_FAILED)
            {
                Fail(thread, platform::LastWin32Error(source == WakeSource::kEvent ? L"WaitForMultipleObjects (activity event)" : L"MsgWaitForMultipleObjectsEx (activity messages)"));
                return false;
            }
            const int64_t woke = QpcClock::Now();
            bool signaled = source == WakeSource::kEvent && wait == WAIT_OBJECT_0;
            if (source == WakeSource::kWindowMessage && wait == WAIT_OBJECT_0 + 3)
            {
                thread.wake_posted.store(false, std::memory_order_release);
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                {
                    signaled = signaled || (message.message == WM_APP && message.wParam == period);
                }
            }
            // signal left from a boundary the thread worked through ends the wait early and is not a wake
            if (signaled && woke >= boundary)
            {
                thread.counters.wake.Record(static_cast<uint64_t>(QpcClock::TicksToMicroseconds(woke - boundary)));
            }
            return true;
        }
#if defined(THREAD_SIM_DEV)
        if (options_.force_timer_failure_thread == thread.index)
        {
            Fail(thread, platform::Win32Error(ERROR_GEN_FAILURE, L"SetWaitableTimer"));
            return false;
        }
#endif
        const int64_t now = QpcClock::Now();
        const uint64_t difference = static_cast<uint64_t>(std::max<int64_t>(1, boundary - now));
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<int64_t>(std::max<uint64_t>(1, MultiplyDivide(difference, 10'000'000, static_cast<uint64_t>(QpcClock::Frequency()))));
        if (!SetWaitableTimer(thread.timer.get(), &due, 0, nullptr, nullptr, FALSE))
        {
            Fail(thread, platform::LastWin32Error(L"SetWaitableTimer"));
            return false;
        }
        const HANDLE handles[] = {thread.timer.get(), context_.stop_event(), context_.ThreadEvent(thread.index), end_event_.get()};
        const DWORD wait = WaitForMultipleObjects(4, handles, FALSE, INFINITE);
        if (wait == WAIT_FAILED)
        {
            Fail(thread, platform::LastWin32Error(L"WaitForMultipleObjects (activity timer)"));
            return false;
        }
        if (wait == WAIT_OBJECT_0)
        {
            thread.counters.wake.Record(static_cast<uint64_t>(std::max<int64_t>(0, QpcClock::TicksToMicroseconds(QpcClock::Now() - boundary))));
        }
        return true;
    }

    void ReadPriority(Thread& thread, int64_t now, int64_t window_start, int64_t& next)
    {
        if (now < next)
        {
            return;
        }
        next = now + std::max<int64_t>(1, QpcClock::Frequency() / 1000);
        auto priority = platform::QueryRunningThreadPriority();
        if (priority)
        {
            const size_t level = static_cast<size_t>(std::clamp(priority.value(), 0, 31));
            thread.counters.priority_version.Begin();
            thread.counters.priority_reads[level].fetch_add(1, std::memory_order_relaxed);
            if (Config(thread).activity.work_percent < 100)
            {
                thread.counters.priority_offsets[level].fetch_add(static_cast<uint64_t>(QpcClock::TicksToMicroseconds(now - window_start)), std::memory_order_relaxed);
            }
            thread.counters.priority_version.End();
            thread.counters.priority_measured.store(true, std::memory_order_relaxed);
        }
    }

    void Work(Thread& thread)
    {
        if (Config(thread).activity.wake_source == WakeSource::kWindowMessage)
        {
            MSG message{};
            PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
        }
        if (ready_count_.fetch_add(1, std::memory_order_relaxed) + 1 == active_)
        {
            SetEvent(ready_.get());
        }
        const HANDLE gate_handles[] = {context_.stop_event(), end_event_.get(), gate_.get()};
        const DWORD gate = WaitForMultipleObjects(3, gate_handles, FALSE, INFINITE);
        if (gate == WAIT_FAILED)
        {
            Fail(thread, platform::LastWin32Error(L"WaitForMultipleObjects (thread gate)"));
            return;
        }
        if (gate != WAIT_OBJECT_0 + 2 || end_.load(std::memory_order_relaxed))
        {
            State(thread, ThreadRunState::kStopped);
            return;
        }
        const auto& config = Config(thread);
        const bool continuous = config.activity.work_percent == 100;
        const PeriodSchedule schedule(context_.run_origin(), QpcClock::Frequency(), config.activity);
        bool owns = false;
        class Ownership
        {
          public:
            Ownership(HANDLE mutex, bool& owned)
                : mutex_(mutex), owns_(owned)
            {
            }
            Ownership(const Ownership&) = delete;
            Ownership& operator=(const Ownership&) = delete;
            ~Ownership()
            {
                if (owns_)
                {
                    ReleaseMutex(mutex_);
                }
            }

          private:
            HANDLE mutex_;
            bool& owns_;
        } ownership(mutex_.get(), owns);
        uint64_t expected = 0;
        if (config.activity.start_delay_ms > 0)
        {
            const int64_t release = context_.run_origin() + static_cast<int64_t>(MultiplyDivide(config.activity.start_delay_ms, static_cast<uint64_t>(QpcClock::Frequency()), 1000));
            const HANDLE handles[] = {context_.stop_event(), end_event_.get(), context_.ThreadEvent(thread.index)};
            for (;;)
            {
                bool resumed = false;
                if (!Checkpoint(thread, owns, resumed))
                {
                    return;
                }
                State(thread, ThreadRunState::kPending);
                const int64_t now = QpcClock::Now();
                if (now >= release)
                {
                    // work window that ended during the delay is not a missed period
                    expected = schedule.Containing(now);
                    if (now >= schedule.WorkEnd(expected))
                    {
                        ++expected;
                    }
                    break;
                }
                const uint64_t remaining_ms = MultiplyDivide(static_cast<uint64_t>(release - now), 1000, static_cast<uint64_t>(QpcClock::Frequency()));
                const DWORD wait = WaitForMultipleObjects(3, handles, FALSE, static_cast<DWORD>(std::max<uint64_t>(1, remaining_ms)));
                if (wait == WAIT_OBJECT_0 || wait == WAIT_OBJECT_0 + 1)
                {
                    State(thread, ThreadRunState::kStopped);
                    return;
                }
                if (wait == WAIT_FAILED)
                {
                    Fail(thread, platform::LastWin32Error(L"WaitForMultipleObjects (start delay)"));
                    return;
                }
            }
        }
        uint64_t checksum = static_cast<uint64_t>(QpcClock::Now()) ^ ((thread.index + 1) * 0x9E3779B97F4A7C15ull);
        for (;;)
        {
            bool resumed = false;
            if (!Checkpoint(thread, owns, resumed))
            {
                return;
            }
            int64_t now = QpcClock::Now();
            if (resumed)
            {
                expected = schedule.Containing(now);
            }
            uint64_t period = 0;
            if (!continuous || config.uses_shared_mutex)
            {
                const auto decision = schedule.Next(now, expected);
                if (!continuous)
                {
                    thread.counters.missed.fetch_add(decision.missed, std::memory_order_relaxed);
                }
                expected = decision.period;
                if (!decision.work)
                {
                    State(thread, ThreadRunState::kResting);
                    if (!Rest(thread, schedule.Boundary(expected), expected))
                    {
                        return;
                    }
                    continue;
                }
                period = decision.period;
            }
            State(thread, ThreadRunState::kWorking);
            if (config.uses_shared_mutex)
            {
                if (!Acquire(thread, owns))
                {
                    return;
                }
                if (!owns)
                {
                    continue;
                }
            }
            const int64_t window_start = QpcClock::Now();
            const std::optional<int64_t> work_end = !continuous || config.uses_shared_mutex ? std::optional(schedule.WorkEnd(period)) : std::nullopt;
            int64_t next_priority = window_start;
            bool realign = false;
            bool worked = false;
            for (;;)
            {
                bool inner_resumed = false;
                if (!Checkpoint(thread, owns, inner_resumed))
                {
                    return;
                }
                now = QpcClock::Now();
                if (inner_resumed)
                {
                    expected = schedule.Containing(now);
                    realign = true;
                    break;
                }
                if (work_end && now >= *work_end)
                {
                    break;
                }
                ReadPriority(thread, now, window_start, next_priority);
                if (work_end)
                {
                    now = QpcClock::Now();
                    if (now >= *work_end)
                    {
                        break;
                    }
                }
                checksum = WorkloadBatch(checksum);
                thread.counters.checksum.store(checksum, std::memory_order_relaxed);
                thread.counters.batches.fetch_add(1, std::memory_order_relaxed);
                worked = true;
            }
            if (!Release(thread, owns))
            {
                return;
            }
            if (!realign)
            {
                // mutex waits past the work window count as missed periods
                if (!continuous && !worked)
                {
                    thread.counters.missed.fetch_add(1, std::memory_order_relaxed);
                }
                else if (!continuous && schedule.Overran(period, now))
                {
                    thread.counters.overruns.fetch_add(1, std::memory_order_relaxed);
                }
                expected = period + 1;
            }
        }
    }

    void Baseline()
    {
        if (!invariant_counter_)
        {
            base_.notices.push_back(L"Time stamp counter is not invariant. CPU time from cycles is unavailable.");
        }
        rate_qpc_ = QpcClock::Now();
        rate_tsc_ = __rdtsc();
    }

    // cycles are tsc ticks measured against qpc for cpu time estimates, thread times miss short bursts
    void MeasureCycleRate()
    {
        const int64_t now = QpcClock::Now();
        const uint64_t tsc = __rdtsc();
        if (invariant_counter_ && rate_qpc_ && now > rate_qpc_ && tsc > rate_tsc_)
        {
            const double rate = static_cast<double>(tsc - rate_tsc_) * static_cast<double>(QpcClock::Frequency()) / static_cast<double>(now - rate_qpc_);
            if (rate >= 100'000'000.0 && rate <= 10'000'000'000.0)
            {
                base_.cycle_counter_hz = rate;
            }
        }
    }

    void Sample()
    {
        const int64_t started = QpcClock::Now();
        const auto system = system_query_.Query(GetCurrentProcessId());
        const int64_t queried = QpcClock::Now();
        MeasureCycleRate();
        // cpu values move together, at least 50 ms apart, the join keeps the last live interval
        const auto system_cycles = system ? system_query_.system_cycles() : std::nullopt;
        const bool advance = system_cycles && !joining_ && (!cpu_system_cycles_ || started - cpu_qpc_ >= QpcClock::Frequency() / 20);
        const uint64_t system_delta = advance && cpu_system_cycles_ ? *system_cycles - *cpu_system_cycles_ : 0;
        const uint32_t processors = system_query_.processor_count();
        const auto track = [&](std::optional<uint64_t>& last, std::optional<uint64_t> cycles, std::optional<double>& percent, std::optional<uint64_t>* delta) {
            if (!cycles || !system_cycles)
            {
                percent.reset();
                if (delta)
                {
                    delta->reset();
                }
                last = system_cycles ? cycles : last;
            }
            else if (advance)
            {
                percent = last && system_delta ? CpuPercent(*last, *cycles, system_delta, processors) : std::nullopt;
                if (delta)
                {
                    *delta = last && *cycles >= *last ? std::optional(*cycles - *last) : std::nullopt;
                }
                last = cycles;
            }
        };
        if (!system_cycles)
        {
            base_.last_sample_interval_us.reset();
        }
        else if (advance)
        {
            base_.last_sample_interval_us = cpu_system_cycles_ ? std::optional(QpcClock::TicksToMicroseconds(started - cpu_qpc_)) : std::nullopt;
        }
        if (!base_.process)
        {
            base_.process.emplace();
        }
        auto& process = *base_.process;
        process.thread_count.reset();
        process.base_priority.reset();
        std::optional<uint64_t> process_cycles;
        if (system_query_.process())
        {
            process.thread_count = system_query_.process()->thread_count;
            process.base_priority = system_query_.process()->base_priority;
            process_cycles = system_query_.process()->cycle_time;
        }
        track(process_cycles_, process_cycles, process.cpu_percent_one_logical_processor, nullptr);
#if defined(THREAD_SIM_DEV)
        size_t sampled = 0;
        int64_t readback_ticks = 0;
#endif
        for (auto& owner : threads_)
        {
            auto& thread = *owner;
            if (!thread.handle)
            {
                continue;
            }
            auto& observed = base_.threads[thread.index];
            const bool exited = WaitForSingleObject(thread.handle.get(), 0) == WAIT_OBJECT_0;
            const auto& config = Config(thread);
            observed.state = thread.suspended ? ThreadRunState::kSuspended : thread.counters.state.load(std::memory_order_relaxed);
            if (!exited)
            {
#if defined(THREAD_SIM_DEV)
                ++sampled;
                const int64_t read_started = QpcClock::Now();
#endif
                ReadThreadPolicy(thread.handle.get(), observed.applied);
#if defined(THREAD_SIM_DEV)
                readback_ticks += QpcClock::Now() - read_started;
#endif
            }
            if (context_.Desired(thread.index) == ThreadRequest::kSuspend && observed.state != ThreadRunState::kSuspended &&
                observed.state != ThreadRunState::kStopped && observed.state != ThreadRunState::kFailed)
            {
                observed.state = ThreadRunState::kSuspending;
            }
            observed.work_batches = thread.counters.batches.load(std::memory_order_relaxed);
            if (config.activity.work_percent < 100)
            {
                observed.missed_periods = static_cast<uint32_t>(std::min<uint64_t>(UINT32_MAX, thread.counters.missed.load(std::memory_order_relaxed)));
                observed.overruns = static_cast<uint32_t>(std::min<uint64_t>(UINT32_MAX, thread.counters.overruns.load(std::memory_order_relaxed)));
                if (auto summary = thread.counters.wake.Summarize())
                {
                    observed.wake_lateness = summary;
                }
            }
            if (config.uses_shared_mutex)
            {
                if (auto summary = thread.counters.mutex.Summarize())
                {
                    observed.mutex_wait = summary;
                }
            }
            if (thread.counters.priority_measured.load(std::memory_order_relaxed))
            {
                RunningPriority priority;
                const bool consistent = thread.counters.priority_version.Read([&] {
                    for (size_t index = 0; index < priority.reads.size(); ++index)
                    {
                        priority.reads[index] = thread.counters.priority_reads[index].load(std::memory_order_relaxed);
                        priority.window_offset_us_sum[index] = thread.counters.priority_offsets[index].load(std::memory_order_relaxed);
                    }
                });
                if (consistent)
                {
                    observed.running_priority = priority;
                }
            }
            if (!thread.final_times)
            {
                FILETIME created{}, exit{}, kernel{}, user{};
                const bool times = GetThreadTimes(thread.handle.get(), &created, &exit, &kernel, &user) != FALSE;
                if (times)
                {
                    observed.kernel_time_100ns = platform::FileTimeTicks(kernel);
                    observed.user_time_100ns = platform::FileTimeTicks(user);
                }
                else
                {
                    observed.warning = platform::LastWin32Error(L"GetThreadTimes").WithContext(ThreadContext(thread.index, config)).Describe();
                    observed.kernel_time_100ns.reset();
                    observed.user_time_100ns.reset();
                }
                ULONG64 cycles = 0;
                if (QueryThreadCycleTime(thread.handle.get(), &cycles))
                {
                    observed.cycles_total = cycles;
                }
                else
                {
                    observed.warning = platform::LastWin32Error(L"QueryThreadCycleTime").WithContext(ThreadContext(thread.index, config)).Describe();
                    observed.cycles_total.reset();
                }
                thread.final_times = exited && times && observed.cycles_total;
            }
            track(thread.last_cycles, observed.cycles_total, observed.cpu_percent_one_logical_processor, &observed.cycles_delta);
            if (exited && observed.sample)
            {
                observed.sample->previous = true;
            }
            else
            {
                ThreadSample sample;
                sample.sample_qpc = queried;
                sample.previous = exited;
                if (!system)
                {
                    sample.error = system.error();
                }
                else
                {
                    const auto found = std::find_if(system->begin(), system->end(), [&](const platform::SystemThread& entry) { return entry.thread_id == observed.thread_id; });
                    if (found != system->end())
                    {
                        sample.thread_state = found->state;
                        if (found->state == kThreadStateWaiting)
                        {
                            sample.wait_reason = found->wait_reason;
                        }
                        sample.base_priority = found->base_priority;
                        sample.current_priority = found->priority;
                        sample.context_switches = found->context_switches;
                    }
                    else
                    {
                        sample.error = platform::InternalError(L"Sample thread", L"The thread was absent from the system sample.");
                    }
                }
                observed.sample = std::move(sample);
            }
        }
        if (context_.sample_other_threads())
        {
            if (!other_sampler_)
            {
                other_sampler_ = std::make_unique<ProcessThreadSampler>();
                other_exclude_.reserve(threads_.size());
            }
            other_exclude_.clear();
            for (const auto& thread : base_.threads)
            {
                if (thread.thread_id)
                {
                    other_exclude_.push_back(thread.thread_id);
                }
            }
            if (system)
            {
                base_.other_threads = other_sampler_->SampleFromSystemThreads(other_exclude_, system.value(), queried, system_query_, advance);
                base_.other_threads_error.reset();
            }
            else
            {
                base_.other_threads_error = system.error();
            }
        }
        else
        {
            base_.other_threads.reset();
            base_.other_threads_error.reset();
            other_sampler_.reset();
        }
        if (advance)
        {
            cpu_system_cycles_ = system_cycles;
            cpu_qpc_ = started;
        }
        CollectStatus();
#if defined(THREAD_SIM_DEV)
        if (observer_enabled_ && options_.sample_observer)
        {
            options_.sample_observer({sampled, QpcClock::Now() - started, readback_ticks});
        }
#endif
    }

    void CollectStatus()
    {
        std::lock_guard lock(status_mutex_);
        for (size_t index = 0; index < threads_.size(); ++index)
        {
            auto& observed = base_.threads[index];
            if (threads_[index]->error)
            {
                observed.error = threads_[index]->error;
                observed.state = ThreadRunState::kFailed;
            }
            if (threads_[index]->warning)
            {
                observed.warning = std::move(threads_[index]->warning);
                threads_[index]->warning.reset();
            }
        }
        if (failure_)
        {
            base_.failure = failure_;
        }
    }

    void ApplyPendingPolicies(bool close = false)
    {
        for (const auto& request : context_.TakeThreadPolicies(close))
        {
            ApplyPolicyRequest(request);
        }
    }

    void ApplyPolicyRequest(const ThreadPolicyRequest& request)
    {
        Thread* thread = request.thread < threads_.size() ? threads_[request.thread].get() : nullptr;
        const SchedulingConfig previous_scheduling = thread ? thread->requested_scheduling : SchedulingConfig{};
        const ThreadAffinityConfig previous_affinity = thread ? thread->requested_affinity : ThreadAffinityConfig{};
        AppliedSettings* applied = thread ? &base_.threads[request.thread].applied : nullptr;
        std::optional<platform::Error> unavailable;
        if (!thread || !Config(*thread).active || !thread->handle || end_.load(std::memory_order_relaxed) ||
            context_.Desired(request.thread) == ThreadRequest::kStop || thread->finished.load(std::memory_order_acquire) ||
            thread->counters.state.load(std::memory_order_relaxed) == ThreadRunState::kFailed ||
            thread->counters.state.load(std::memory_order_relaxed) == ThreadRunState::kStopped)
        {
            unavailable = platform::Win32Error(ERROR_INVALID_THREAD_ID, L"Apply live thread policy");
            unavailable->detail = L"The requested thread is not running. It is inactive, stopped, failed or unavailable.";
        }
        else
        {
            const DWORD wait = WaitForSingleObject(thread->handle.get(), 0);
            if (wait == WAIT_OBJECT_0)
            {
                unavailable = platform::Win32Error(ERROR_INVALID_THREAD_ID, L"Apply live thread policy");
                unavailable->detail = L"The requested thread has stopped.";
            }
            else if (wait == WAIT_FAILED)
            {
                unavailable = platform::LastWin32Error(L"WaitForSingleObject (live thread policy)");
            }
        }
        bool attempted = false;
        std::vector<std::wstring_view> failed;
        auto set = [&](const wchar_t* setting, const std::wstring& value, SettingOutcome* outcome, auto setter) {
            attempted = true;
            const platform::Status status = unavailable ? platform::Status(*unavailable) : setter();
            if (!status)
            {
                failed.push_back(setting);
            }
            LiveChange change;
            change.thread_index = request.thread;
            change.setting = setting;
            change.value = value;
            change.succeeded = status.ok();
            if (!status)
            {
                change.error = status.error();
                if (thread)
                {
                    change.error->WithContext(ThreadContext(thread->index, Config(*thread)));
                    Warn(*thread, *change.error);
                }
            }
            if (outcome)
            {
                *outcome = {true, change.succeeded, change.error};
            }
            context_.RecordLiveChange(std::move(change));
            return status.ok();
        };
        auto status = [](BOOL succeeded, const wchar_t* operation) {
            return succeeded ? platform::Status::Ok() : platform::Status(platform::LastWin32Error(operation));
        };
        auto group_value = [](const platform::GroupAffinity& group) {
            return L"group " + std::to_wstring(group.group) + L": " + platform::FormatMaskList(group.mask);
        };
        const auto& affinity = request.affinity;
        auto set_cpu_sets = [&](std::span<const uint32_t> selected) {
            const std::vector<ULONG> ids(selected.begin(), selected.end());
            std::wstring value;
            for (ULONG id : ids)
            {
                value += (value.empty() ? L"" : L",") + std::to_wstring(id);
            }
            return set(L"selected_cpu_sets", value, applied ? &applied->selected_cpu_sets : nullptr, [&] {
                return status(SetThreadSelectedCpuSets(thread->handle.get(), ids.empty() ? nullptr : ids.data(), static_cast<ULONG>(ids.size())), L"SetThreadSelectedCpuSets");
            });
        };
        AffinityMode placed = previous_affinity.mode;
        bool placement_failed = false;
        if (previous_affinity.mode == AffinityMode::kGroupAffinity && affinity.mode != AffinityMode::kGroupAffinity)
        {
            std::wstring value = AffinityModeKey(AffinityMode::kDefault);
            const bool cleared = set(L"group_affinity", value, applied ? &applied->group_affinity : nullptr, [&] {
                // one group affinity cannot restore a thread that may run in several groups
                if (GetActiveProcessorGroupCount() > 1 || !thread->initial_affinity.Mask)
                {
                    platform::Error error = platform::Win32Error(ERROR_NOT_SUPPORTED, L"Clear thread group affinity");
                    error.detail = L"The thread placement before the group affinity cannot be restored. The change applies to the next run.";
                    return platform::Status(error);
                }
                DWORD_PTR process_mask = 0, system_mask = 0;
                if (!GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask))
                {
                    return platform::Status(platform::LastWin32Error(L"GetProcessAffinityMask"));
                }
                GROUP_AFFINITY group = thread->initial_affinity;
                group.Mask = process_mask ? process_mask : group.Mask;
                value = group_value({group.Group, group.Mask});
                return status(SetThreadGroupAffinity(thread->handle.get(), &group, nullptr), L"SetThreadGroupAffinity");
            });
            placed = cleared ? AffinityMode::kDefault : placed;
            placement_failed = !cleared;
        }
        else if (previous_affinity.mode == AffinityMode::kCpuSets && affinity.mode != AffinityMode::kCpuSets)
        {
            placed = set_cpu_sets({}) ? AffinityMode::kDefault : placed;
            placement_failed = placed != AffinityMode::kDefault;
        }
        if (!placement_failed && affinity.mode == AffinityMode::kGroupAffinity &&
            (previous_affinity.mode != affinity.mode || previous_affinity.group_affinity != affinity.group_affinity))
        {
            placement_failed = !set(L"group_affinity", group_value(affinity.group_affinity), applied ? &applied->group_affinity : nullptr, [&] {
                GROUP_AFFINITY group{};
                group.Group = affinity.group_affinity.group;
                group.Mask = affinity.group_affinity.mask;
                return status(SetThreadGroupAffinity(thread->handle.get(), &group, nullptr), L"SetThreadGroupAffinity");
            });
        }
        else if (!placement_failed && affinity.mode == AffinityMode::kCpuSets &&
                 (previous_affinity.mode != affinity.mode || previous_affinity.selected_cpu_set_ids != affinity.selected_cpu_set_ids))
        {
            placement_failed = !set_cpu_sets(affinity.selected_cpu_set_ids);
        }
        if (affinity.ideal_processor_enabled &&
            (!previous_affinity.ideal_processor_enabled || previous_affinity.ideal_processor != affinity.ideal_processor))
        {
            const std::wstring value = L"group " + std::to_wstring(affinity.ideal_processor.group) + L" processor " + std::to_wstring(affinity.ideal_processor.number);
            set(L"ideal_processor", value, applied ? &applied->ideal_processor : nullptr, [&] {
                PROCESSOR_NUMBER processor{affinity.ideal_processor.group, affinity.ideal_processor.number, 0};
                return status(SetThreadIdealProcessorEx(thread->handle.get(), &processor, nullptr), L"SetThreadIdealProcessorEx");
            });
        }
        if (request.scheduling.relative_priority != previous_scheduling.relative_priority)
        {
            set(L"relative_priority", RelativeThreadPriorityKey(request.scheduling.relative_priority), applied ? &applied->relative_priority : nullptr, [&] {
                return status(SetThreadPriority(thread->handle.get(), static_cast<int>(request.scheduling.relative_priority)), L"SetThreadPriority");
            });
        }
        if (request.scheduling.priority_boost_enabled != previous_scheduling.priority_boost_enabled)
        {
            set(L"priority_boost", request.scheduling.priority_boost_enabled ? L"on" : L"off", applied ? &applied->priority_boost : nullptr, [&] {
                return status(SetThreadPriorityBoost(thread->handle.get(), !request.scheduling.priority_boost_enabled), L"SetThreadPriorityBoost");
            });
        }
        if (unavailable && !attempted)
        {
            set(L"relative_priority", RelativeThreadPriorityKey(request.scheduling.relative_priority), applied ? &applied->relative_priority : nullptr, [] { return platform::Status::Ok(); });
        }
        if (thread)
        {
            // failed settings revert so the same request retries them
            const auto failed_setting = [&](std::wstring_view setting) { return std::find(failed.begin(), failed.end(), setting) != failed.end(); };
            thread->requested_scheduling = request.scheduling;
            thread->requested_affinity = affinity;
            if (placement_failed)
            {
                thread->requested_affinity.mode = placed;
                thread->requested_affinity.group_affinity = previous_affinity.group_affinity;
                thread->requested_affinity.selected_cpu_set_ids = previous_affinity.selected_cpu_set_ids;
            }
            if (failed_setting(L"ideal_processor"))
            {
                thread->requested_affinity.ideal_processor_enabled = previous_affinity.ideal_processor_enabled;
                thread->requested_affinity.ideal_processor = previous_affinity.ideal_processor;
            }
            if (failed_setting(L"relative_priority"))
            {
                thread->requested_scheduling.relative_priority = previous_scheduling.relative_priority;
            }
            if (failed_setting(L"priority_boost"))
            {
                thread->requested_scheduling.priority_boost_enabled = previous_scheduling.priority_boost_enabled;
            }
            if (!unavailable)
            {
                ReadThreadPolicy(thread->handle.get(), *applied);
            }
        }
    }

    void UpdateSuspension()
    {
        for (auto& owner : threads_)
        {
            auto& thread = *owner;
            if (!thread.handle || !thread.parked.load(std::memory_order_acquire))
            {
                continue;
            }
            if (context_.Desired(thread.index) != ThreadRequest::kSuspend || end_.load(std::memory_order_relaxed) ||
                thread.park_error.load(std::memory_order_acquire) != ERROR_SUCCESS)
            {
                Resume(thread);
            }
            else if (!thread.suspended)
            {
#if defined(THREAD_SIM_DEV)
                if (options_.force_suspend_failure_thread == thread.index)
                {
                    Fail(thread, platform::Win32Error(ERROR_GEN_FAILURE, L"SuspendThread"));
                    Resume(thread);
                    continue;
                }
#endif
                if (SuspendThread(thread.handle.get()) == static_cast<DWORD>(-1))
                {
                    Fail(thread, platform::LastWin32Error(L"SuspendThread"));
                    Resume(thread);
                }
                else
                {
                    thread.suspended = true;
                }
            }
        }
    }

    void Coordinate()
    {
        const uint64_t frequency = static_cast<uint64_t>(QpcClock::Frequency());
        const uint64_t interval_us = static_cast<uint64_t>(context_.plan().config.sample_interval_ms) * 1000;
        const auto duration = context_.plan().config.duration_s;
        const std::optional<int64_t> deadline = duration ? std::optional(context_.run_origin() + static_cast<int64_t>(*duration * frequency)) : std::nullopt;
        uint64_t sample_number = 1;
        for (;;)
        {
            UpdateSuspension();
            const int64_t now = QpcClock::Now();
            const bool stop = context_.stop_requested() || (deadline && now >= *deadline) || end_.load(std::memory_order_relaxed);
            if (stop || AllExited())
            {
                // join samples do not advance, so the final cpu interval ends here
                Sample();
                if (stop)
                {
                    base_.state = RunState::kStopping;
                    End();
                    Publish();
                }
                break;
            }
            const int64_t next_sample = context_.run_origin() + static_cast<int64_t>(MultiplyDivide(sample_number * interval_us, frequency, 1'000'000));
            const int64_t until = std::max<int64_t>(0, (deadline ? std::min(next_sample, *deadline) : next_sample) - now);
            const uint64_t milliseconds = MultiplyDivide(static_cast<uint64_t>(until), 1000, frequency);
            const DWORD timeout = static_cast<DWORD>(std::min<uint64_t>(MAXDWORD - 1, milliseconds + (until > 0 ? 1 : 0)));
            const HANDLE handles[] = {context_.stop_event(), context_.request_event(), changed_.get(), end_event_.get()};
            const DWORD wait = WaitForMultipleObjects(4, handles, FALSE, timeout);
            if (wait == WAIT_FAILED)
            {
                base_.failure = platform::LastWin32Error(L"WaitForMultipleObjects (coordinator)");
                End();
            }
            if (context_.stop_requested() || (deadline && QpcClock::Now() >= *deadline) || end_.load(std::memory_order_relaxed))
            {
                continue;
            }
            UpdateSuspension();
            ApplyPendingPolicies();
            Sample();
            Publish();
            if (AllExited())
            {
                break;
            }
            const uint64_t elapsed_us = static_cast<uint64_t>(std::max<int64_t>(0, context_.ElapsedSinceOriginUs(QpcClock::Now())));
            sample_number = elapsed_us / interval_us + 1;
        }
        Join();
        Sample();
        Finish(base_.failure ? RunState::kFailed : RunState::kCompleted);
    }

    bool AllExited() const
    {
        return std::all_of(threads_.begin(), threads_.end(), [](const auto& thread) {
            return !thread->handle || thread->finished.load(std::memory_order_acquire) || WaitForSingleObject(thread->handle.get(), 0) == WAIT_OBJECT_0;
        });
    }

    void Join()
    {
        End();
        joining_ = true;
        for (auto& thread : threads_)
        {
            if (thread->handle)
            {
                Resume(*thread);
            }
        }
        for (;;)
        {
            for (auto& thread : threads_)
            {
                if (thread->handle && (thread->suspended || thread->parked.load(std::memory_order_acquire)))
                {
                    Resume(*thread);
                }
            }
            std::array<HANDLE, MAXIMUM_WAIT_OBJECTS> handles{};
            DWORD count = 0;
            bool pending = false;
            if (waker_ && WaitForSingleObject(waker_.get(), 0) != WAIT_OBJECT_0)
            {
                handles[count++] = waker_.get();
                pending = true;
            }
            for (auto& thread : threads_)
            {
                if (!thread->handle || thread->joined)
                {
                    continue;
                }
                if (WaitForSingleObject(thread->handle.get(), 0) == WAIT_OBJECT_0)
                {
                    thread->joined = true;
                    continue;
                }
                pending = true;
                handles[count++] = thread->handle.get();
                if (count == MAXIMUM_WAIT_OBJECTS)
                {
                    break;
                }
            }
            if (!pending)
            {
                return;
            }
            const DWORD wait = WaitForMultipleObjects(count, handles.data(), TRUE, 20);
            if (wait == WAIT_FAILED)
            {
                base_.failure = platform::LastWin32Error(L"WaitForMultipleObjects (join)");
                End();
            }
            if (context_.run_origin())
            {
                Sample();
                Publish();
            }
        }
    }

    void Publish()
    {
        base_.elapsed_us = context_.ElapsedSinceOriginUs(QpcClock::Now());
        context_.Publish(base_);
    }

    void Finish(RunState state)
    {
        End();
        ApplyPendingPolicies(true);
        CollectStatus();
        base_.state = state;
        base_.ended_utc = UtcNowIso8601();
        for (auto& observed : base_.threads)
        {
            if (observed.state != ThreadRunState::kFailed)
            {
                observed.state = ThreadRunState::kStopped;
            }
        }
        Publish();
    }

    RunContext& context_;
    const WorkloadOptions& options_;
    CoordinatorPriority priority_;
    RunSnapshot base_;
    std::vector<std::unique_ptr<Thread>> threads_;
    size_t active_ = 0;
    std::atomic<size_t> ready_count_{0};
    std::atomic<bool> end_{false};
    win32ui::UniqueHandle gate_;
    win32ui::UniqueHandle ready_;
    win32ui::UniqueHandle end_event_;
    win32ui::UniqueHandle changed_;
    win32ui::UniqueHandle mutex_;
    win32ui::UniqueHandle waker_;
    win32ui::UniqueHandle waker_timer_;
    std::mutex status_mutex_;
    std::optional<platform::Error> failure_;
    platform::SystemThreadQuery system_query_;
    std::unique_ptr<ProcessThreadSampler> other_sampler_;
    std::vector<uint32_t> other_exclude_;
    std::optional<uint64_t> process_cycles_;
    std::optional<uint64_t> cpu_system_cycles_;
    int64_t cpu_qpc_ = 0;
    int64_t rate_qpc_ = 0;
    uint64_t rate_tsc_ = 0;
    bool invariant_counter_ = false;
    bool joining_ = false;
#if defined(THREAD_SIM_DEV)
    bool observer_enabled_ = true;
    bool resume_failure_forced_ = false;
#endif
};

class WorkloadBackend final : public Backend
{
  public:
    explicit WorkloadBackend(WorkloadOptions options)
        : options_(std::move(options))
    {
    }
    void Run(RunContext& context) override
    {
        Execution execution(context, options_);
        try
        {
            execution.Run();
        }
        catch (...)
        {
            execution.Abort(platform::InternalError(L"Run workload", L"An exception interrupted the workload engine."));
        }
    }

  private:
    WorkloadOptions options_;
};

}

std::unique_ptr<Backend> MakeWorkloadBackend(const WorkloadOptions& options)
{
    return std::make_unique<WorkloadBackend>(options);
}

}
