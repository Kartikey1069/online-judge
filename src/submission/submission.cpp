#include "submission/submission_service.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>

#include "compiler/compiler.hpp"
#include "judge/judge.hpp"
#include "runner/process_runner.hpp"

// ---------------------------------------------------------------------------
// Utilities
// ---------------------------------------------------------------------------

namespace {
/// Generate a unique submission id using an atomic counter + steady clock.
/// The counter is the primary uniqueness source; the clock term provides
/// additional entropy across restarts.
std::string generateId() {
    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
    const std::uint64_t ts  = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return "submission-" + std::to_string(seq ^ ts);
}
} // namespace

// ---------------------------------------------------------------------------
// SubmissionService
// ---------------------------------------------------------------------------

SubmissionService::SubmissionService(std::size_t queue_capacity)
    : queue_(queue_capacity) {}

std::string SubmissionService::makeSubmissionId() {
    return generateId();
}

// M12.6.1 — safe admission ordering
//   1. capacity check (inside tryEnqueue, before registry insert)
//   2. build record in QUEUED state
//   3. insert into registry  <- workers cannot see this job yet
//   4. push job to queue     <- now workers can see it
//   5. return record
SubmissionRecord SubmissionService::submit(const SubmissionRequest& request) {
    // Basic validation.
    if (request.solution_path.empty()) {
        return SubmissionRecord{
            .id         = {},
            .state      = SubmissionLifecycleState::Rejected,
            .result     = std::nullopt,
            .error_code = "invalid_request"
        };
    }

    const std::string id = makeSubmissionId();
    SubmissionJob job{ .id = id, .request = request };

    // Build the registry record first so any observer always finds it.
    SubmissionRecord record{
        .id         = id,
        .state      = SubmissionLifecycleState::Queued,
        .result     = std::nullopt,
        .error_code = {}
    };

    // Insert into registry while holding the write lock.
    {
        std::unique_lock<std::shared_mutex> lock(records_mutex_);
        records_[id] = record;
    }

    // Now attempt to push the job. If the queue is full or shut down we must
    // remove the orphaned registry record — otherwise it stays QUEUED forever.
    if (!queue_.tryEnqueue(std::move(job))) {
        {
            std::unique_lock<std::shared_mutex> lock(records_mutex_);
            records_.erase(id);
        }
        return SubmissionRecord{
            .id         = {},
            .state      = SubmissionLifecycleState::Rejected,
            .result     = std::nullopt,
            .error_code = "queue_full"
        };
    }

    return record;
}

std::optional<SubmissionRecord> SubmissionService::lookup(const std::string& id) const {
    std::shared_lock<std::shared_mutex> lock(records_mutex_);
    const auto it = records_.find(id);
    if (it == records_.end()) return std::nullopt;
    return it->second;
}

// ---------------------------------------------------------------------------
// State transitions — called only by WorkerPool threads
// ---------------------------------------------------------------------------

void SubmissionService::markRunning(const std::string& id) {
    std::unique_lock<std::shared_mutex> lock(records_mutex_);
    auto it = records_.find(id);
    if (it == records_.end()) return;
    // Enforce legal transitions: only QUEUED -> RUNNING is permitted.
    if (it->second.state != SubmissionLifecycleState::Queued) return;
    it->second.state = SubmissionLifecycleState::Running;
}

void SubmissionService::markCompleted(const std::string& id, const SubmissionResult& result) {
    std::unique_lock<std::shared_mutex> lock(records_mutex_);
    auto it = records_.find(id);
    if (it == records_.end()) return;
    // Enforce legal transitions: only RUNNING -> COMPLETED is permitted.
    if (it->second.state != SubmissionLifecycleState::Running) return;
    it->second.state  = SubmissionLifecycleState::Completed;
    it->second.result = result;
}

void SubmissionService::markFailed(const std::string& id) {
    std::unique_lock<std::shared_mutex> lock(records_mutex_);
    auto it = records_.find(id);
    if (it == records_.end()) return;
    // Accept QUEUED -> FAILED and RUNNING -> FAILED (worker may fail early).
    if (it->second.state == SubmissionLifecycleState::Completed ||
        it->second.state == SubmissionLifecycleState::Failed) {
        return;
    }
    it->second.state      = SubmissionLifecycleState::Failed;
    it->second.error_code = "internal_error";
}

// ---------------------------------------------------------------------------
// evaluate() — execution pipeline
// ---------------------------------------------------------------------------

SubmissionResult SubmissionService::evaluate(
    const std::string& solution_path,
    const TestSuite& testsuite,
    const ExecutionConfig& config
) {
    ProcessRunner runner;
    Judge judge;
    Compiler compiler;
    TestRunner testrunner(runner, judge);
    SubmissionResult result;

    const std::filesystem::path source  = solution_path;
    const std::filesystem::path binary  = source.parent_path() / "solution_exec";

    const CompileResult compile_result = compiler.compile(solution_path, binary.string());
    result.compile_result = compile_result;

    if (compile_result.exit_code != 0) {
        result.verdict = Verdict::CompilationError;
        return result;
    }

    const TestRunnerResult runner_result = testrunner.run(binary.string(), testsuite, config);
    result.test_runner_result = runner_result;

    if (runner_result.failed_test_index.has_value()) {
        result.verdict = runner_result.failed_judge_result->verdict;
    } else {
        result.verdict = Verdict::Accepted;
    }

    return result;
}

// ---------------------------------------------------------------------------
// WorkerPool
// ---------------------------------------------------------------------------

WorkerPool::WorkerPool(SubmissionService& service, std::size_t worker_count)
    : service_(service), worker_count_(worker_count) {}

WorkerPool::~WorkerPool() {
    stop();
}

void WorkerPool::start() {
    if (running_.exchange(true)) return; // idempotent
    workers_.reserve(worker_count_);
    for (std::size_t i = 0; i < worker_count_; ++i) {
        workers_.emplace_back([this] { workerLoop(); });
    }
}

void WorkerPool::stop() {
    if (!running_.exchange(false)) return; // idempotent
    // Wake all blocked workers.
    service_.queue().shutdown();
    // Join threads.
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
}

/// Main loop for a single worker thread.
///
/// M12.6.4 — worker drives the service, never touches records_ directly.
/// M12.6.9 — try/catch ensures every dequeued job reaches a terminal state.
void WorkerPool::workerLoop() {
    SubmissionJob job;
    while (service_.queue().waitAndDequeue(job)) {
        const std::string& id = job.id;
        service_.markRunning(id);
        try {
            SubmissionResult result = service_.evaluate(
                job.request.solution_path,
                job.request.testsuite,
                job.request.config
            );
            service_.markCompleted(id, result);
        } catch (...) {
            // Infrastructure failure: mark FAILED so the submission never
            // stays permanently RUNNING.
            service_.markFailed(id);
        }
    }
    // waitAndDequeue returned false -> shutdown was signalled.
}