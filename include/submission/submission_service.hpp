#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "common/execution_config.hpp"
#include "common/execution_result.hpp"
#include "submission/submission_result.hpp"
#include "testcase/testsuite.hpp"

// ---------------------------------------------------------------------------
// Domain types
// ---------------------------------------------------------------------------

struct SubmissionRequest {
    std::string solution_path;
    TestSuite testsuite;
    ExecutionConfig config;
};

/// Internal queue job.  Carries the request and a pre-formed string id so that
/// the worker never needs to call makeSubmissionId() itself.
struct SubmissionJob {
    std::string id;               // "submission-<numeric>"
    SubmissionRequest request;
};

/// The lifecycle state observable through GET /submissions/{id}.
///
/// Legal transitions:
///   (insert) -> QUEUED -> RUNNING -> COMPLETED
///                                 -> FAILED      (worker exception)
///
/// REJECTED is never inserted into the registry.  It is returned inline by
/// submit() as a sentinel so the HTTP layer can map it to 503.
enum class SubmissionLifecycleState {
    Queued,
    Running,
    Completed,
    Failed,
    Rejected   // sentinel only — never stored in registry
};

/// The registry record visible through the API.
struct SubmissionRecord {
    std::string id;
    SubmissionLifecycleState state = SubmissionLifecycleState::Queued;
    std::optional<SubmissionResult> result;
    std::string error_code;
};

// ---------------------------------------------------------------------------
// SubmissionQueue  (M12.6.3 — blocking queue)
// ---------------------------------------------------------------------------

/// Thread-safe, bounded, blocking FIFO queue for submission jobs.
///
/// Blocking dequeue:
///   waitAndDequeue() blocks until a job is available or shutdown() is called.
///
/// Bounded admission:
///   tryEnqueue() returns false when capacity is exhausted.
///
/// Shutdown:
///   shutdown() wakes all blocked waitAndDequeue() callers so that worker
///   threads can observe the stop flag and exit their loops.
class SubmissionQueue {
public:
    explicit SubmissionQueue(std::size_t max_pending = 0)
        : max_pending_(max_pending) {}

    // Non-copyable, non-movable (condition_variable is not movable).
    SubmissionQueue(const SubmissionQueue&) = delete;
    SubmissionQueue& operator=(const SubmissionQueue&) = delete;

    /// Attempt to enqueue a job.  Returns false if the queue is full.
    /// Notifies one waiting worker on success.
    bool tryEnqueue(SubmissionJob job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shutdown_) return false;
            if (max_pending_ != 0 && queue_.size() >= max_pending_) {
                return false;
            }
            queue_.push_back(std::move(job));
        }
        cv_.notify_one();
        return true;
    }

    /// Block until a job is available or shutdown is requested.
    ///
    /// Returns true and writes the job into |out| when work is available.
    /// Returns false when shutdown has been requested (|out| is unmodified).
    bool waitAndDequeue(SubmissionJob& out) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return !queue_.empty() || shutdown_; });
        if (queue_.empty()) {
            // shutdown_ is set and queue is drained
            return false;
        }
        out = std::move(queue_.front());
        queue_.pop_front();
        return true;
    }

    /// Signal all blocked workers to wake up and check the shutdown flag.
    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            shutdown_ = true;
        }
        cv_.notify_all();
    }

    bool isShutdown() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return shutdown_;
    }

    std::size_t pendingCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<SubmissionJob> queue_;
    std::size_t max_pending_;
    bool shutdown_ = false;
};

// ---------------------------------------------------------------------------
// SubmissionService  (M12.6.4 — registry owner, state-transition authority)
// ---------------------------------------------------------------------------

/// Central service owning:
///   - the in-memory submission registry
///   - the bounded job queue
///   - the evaluate() execution pipeline
///
/// State transitions are centralised here so that no other component mutates
/// records_ directly.
///
/// The worker pool is NOT owned by SubmissionService.  It is constructed by
/// the server entry-point and receives a reference to the service.
class SubmissionService {
public:
    explicit SubmissionService(std::size_t queue_capacity = 64);

    // Execution pipeline (called by workers, may be called directly in tests).
    SubmissionResult evaluate(
        const std::string& solution_path,
        const TestSuite& testsuite,
        const ExecutionConfig& config
    );

    // Admission — M12.6.1 safe ordering: registry insert before queue push.
    SubmissionRecord submit(const SubmissionRequest& request);

    // Registry read (thread-safe).
    std::optional<SubmissionRecord> lookup(const std::string& id) const;

    // State-transition methods — called exclusively by workers.
    // (M12.6.4 — workers must not touch records_ directly)
    void markRunning(const std::string& id);
    void markCompleted(const std::string& id, const SubmissionResult& result);
    void markFailed(const std::string& id);

    // Queue accessors used by WorkerPool.
    SubmissionQueue& queue() { return queue_; }
    std::size_t pendingCount() const { return queue_.pendingCount(); }

private:
    static std::string makeSubmissionId();

    SubmissionQueue queue_;
    mutable std::shared_mutex records_mutex_;
    std::unordered_map<std::string, SubmissionRecord> records_;
};

// ---------------------------------------------------------------------------
// WorkerPool  (M12.6.2 / M12.6.6 — real background threads)
// ---------------------------------------------------------------------------

/// Manages a pool of background worker threads that each loop on
/// queue.waitAndDequeue() and drive the full execution pipeline through
/// SubmissionService.
///
/// Lifecycle:
///   WorkerPool pool(service, N);
///   pool.start();            // spawns N threads
///   ...
///   pool.stop();             // shutdown queue, join all threads
///
/// Workers are joined before stop() returns, ensuring no thread accesses the
/// service after the pool is destroyed.
class WorkerPool {
public:
    explicit WorkerPool(SubmissionService& service, std::size_t worker_count = 2);

    // Non-copyable.
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    ~WorkerPool();

    /// Spawn worker threads.  Must be called exactly once.
    void start();

    /// Signal shutdown, wake all blocked workers, join all threads.
    /// Idempotent.
    void stop();

    std::size_t size() const { return workers_.size(); }
    bool isRunning() const { return running_.load(); }

private:
    /// The function executed by each worker thread.
    void workerLoop();

    SubmissionService& service_;
    std::size_t worker_count_;
    std::vector<std::thread> workers_;
    std::atomic<bool> running_{false};
};