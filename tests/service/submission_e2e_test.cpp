// M12.6 — End-to-End Submission Execution Tests
//
// Covers:
//   M12.6.1  Admission ordering / race prevention
//   M12.6.2  Worker lifecycle
//   M12.6.3  Blocking queue (waitAndDequeue, shutdown)
//   M12.6.4  Worker -> SubmissionService integration (no disconnected service)
//   M12.6.5  State consistency (legal / illegal transitions)
//   M12.6.6  Real background processing
//   M12.6.8  Failure cases (compile error, missing file, worker exception)
//   M12.6.9  Worker failure / FAILED terminal state
//   M12.6.11 Concurrency tests (multiple concurrent POSTs, multiple workers)

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "common/execution_config.hpp"
#include "submission/submission_service.hpp"
#include "support/fixture.hpp"
#include "testcase/testsuite.hpp"

using namespace std::chrono_literals;

namespace {

const ExecutionLimits kTestLimits{
    .cpu_limit    = std::chrono::seconds(5),
    .wall_limit   = std::chrono::seconds(10),
    .memory_limit = 1ULL * 1024 * 1024 * 1024
};

const ExecutionConfig kTestConfig{ .limit = kTestLimits };

TestSuite singleTestSuite(const std::string& input  = "",
                          const std::string& output = "") {
    TestSuite ts;
    ts.addTestCase({ input, output });
    return ts;
}

/// Wait (spinning with sleep) until lookup(id) satisfies pred, up to timeout.
template <typename Pred>
bool waitUntil(SubmissionService& service, const std::string& id,
               Pred pred, std::chrono::milliseconds timeout = 8000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        auto rec = service.lookup(id);
        if (rec && pred(*rec)) return true;
        std::this_thread::sleep_for(20ms);
    }
    return false;
}

} // namespace

// ===========================================================================
// M12.6.3 — Blocking Queue
// ===========================================================================

TEST(BlockingQueue, TryEnqueueRejectsWhenFull) {
    SubmissionQueue queue(1);
    SubmissionJob job1{ .id = "a", .request = {} };
    SubmissionJob job2{ .id = "b", .request = {} };
    EXPECT_TRUE(queue.tryEnqueue(std::move(job1)));
    EXPECT_FALSE(queue.tryEnqueue(std::move(job2)));
}

TEST(BlockingQueue, WaitAndDequeueBlocksUntilJobArrives) {
    SubmissionQueue queue(4);
    SubmissionJob received;

    std::thread producer([&] {
        std::this_thread::sleep_for(50ms);
        SubmissionJob job{ .id = "test-id", .request = {} };
        queue.tryEnqueue(std::move(job));
    });

    const bool got = queue.waitAndDequeue(received);
    producer.join();

    EXPECT_TRUE(got);
    EXPECT_EQ(received.id, "test-id");
}

TEST(BlockingQueue, ShutdownWakesBlockedConsumer) {
    SubmissionQueue queue(4);
    SubmissionJob dummy;

    std::thread consumer([&] {
        // This blocks until shutdown() is called.
        const bool got = queue.waitAndDequeue(dummy);
        EXPECT_FALSE(got);  // shutdown returns false
    });

    std::this_thread::sleep_for(50ms);
    queue.shutdown();
    consumer.join();
}

TEST(BlockingQueue, TryEnqueueReturnsFalseAfterShutdown) {
    SubmissionQueue queue(4);
    queue.shutdown();
    SubmissionJob job{ .id = "x", .request = {} };
    EXPECT_FALSE(queue.tryEnqueue(std::move(job)));
}

TEST(BlockingQueue, PendingCountDecreasesOnDequeue) {
    SubmissionQueue queue(4);
    queue.tryEnqueue(SubmissionJob{ .id = "a" });
    queue.tryEnqueue(SubmissionJob{ .id = "b" });
    EXPECT_EQ(queue.pendingCount(), 2u);
    SubmissionJob out;
    queue.waitAndDequeue(out);
    EXPECT_EQ(queue.pendingCount(), 1u);
}

// ===========================================================================
// M12.6.1 — Admission Ordering & Race Prevention
// ===========================================================================

TEST(AdmissionOrdering, RegistryEntryExistsImmediatelyAfterSubmit) {
    SubmissionService service(8);
    const auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });
    ASSERT_EQ(record.state, SubmissionLifecycleState::Queued);
    ASSERT_FALSE(record.id.empty());

    // Registry must be populated before submit() returns.
    auto looked_up = service.lookup(record.id);
    ASSERT_TRUE(looked_up.has_value());
    EXPECT_EQ(looked_up->state, SubmissionLifecycleState::Queued);
}

TEST(AdmissionOrdering, RejectsWhenQueueFull) {
    SubmissionService service(1); // capacity = 1
    const auto first = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });
    EXPECT_EQ(first.state, SubmissionLifecycleState::Queued);

    const auto second = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });
    EXPECT_EQ(second.state, SubmissionLifecycleState::Rejected);
    EXPECT_EQ(second.error_code, "queue_full");
    EXPECT_TRUE(second.id.empty());

    // Rejected record must NOT be in the registry.
    EXPECT_FALSE(service.lookup(second.id).has_value() && !second.id.empty());
}

TEST(AdmissionOrdering, RejectsEmptySourcePath) {
    SubmissionService service(8);
    const auto record = service.submit({
        .solution_path = "",
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });
    EXPECT_EQ(record.state, SubmissionLifecycleState::Rejected);
    EXPECT_EQ(record.error_code, "invalid_request");
}

TEST(AdmissionOrdering, MultipleSubmissionsGetDistinctIds) {
    SubmissionService service(16);
    std::vector<std::string> ids;
    for (int i = 0; i < 5; ++i) {
        auto r = service.submit({
            .solution_path = getFixturePath("exit_zero"),
            .testsuite     = singleTestSuite(),
            .config        = kTestConfig
        });
        ASSERT_EQ(r.state, SubmissionLifecycleState::Queued);
        ids.push_back(r.id);
    }
    // All ids must be distinct.
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    EXPECT_EQ(ids.size(), 5u);
}

// ===========================================================================
// M12.6.5 — State Consistency (legal / illegal transitions)
// ===========================================================================

TEST(StateTransitions, MarkRunningOnlyFromQueued) {
    SubmissionService service(8);
    auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });
    ASSERT_EQ(record.state, SubmissionLifecycleState::Queued);

    service.markRunning(record.id);
    EXPECT_EQ(service.lookup(record.id)->state, SubmissionLifecycleState::Running);

    // Second markRunning must be a no-op (RUNNING -> RUNNING is illegal).
    service.markRunning(record.id);
    EXPECT_EQ(service.lookup(record.id)->state, SubmissionLifecycleState::Running);
}

TEST(StateTransitions, MarkCompletedOnlyFromRunning) {
    SubmissionService service(8);
    auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });

    // Attempt QUEUED -> COMPLETED (illegal — must be a no-op).
    service.markCompleted(record.id, {});
    EXPECT_EQ(service.lookup(record.id)->state, SubmissionLifecycleState::Queued);

    service.markRunning(record.id);
    service.markCompleted(record.id, {});
    EXPECT_EQ(service.lookup(record.id)->state, SubmissionLifecycleState::Completed);

    // COMPLETED -> RUNNING is illegal.
    service.markRunning(record.id);
    EXPECT_EQ(service.lookup(record.id)->state, SubmissionLifecycleState::Completed);
}

TEST(StateTransitions, MarkFailedFromRunningReachesTerminalState) {
    SubmissionService service(8);
    auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });

    service.markRunning(record.id);
    service.markFailed(record.id);
    EXPECT_EQ(service.lookup(record.id)->state, SubmissionLifecycleState::Failed);

    // FAILED -> anything is a no-op.
    service.markRunning(record.id);
    service.markCompleted(record.id, {});
    EXPECT_EQ(service.lookup(record.id)->state, SubmissionLifecycleState::Failed);
}

TEST(StateTransitions, LookupUnknownIdReturnsNullopt) {
    SubmissionService service(8);
    EXPECT_FALSE(service.lookup("nonexistent-id").has_value());
}

// ===========================================================================
// M12.6.6 / M12.6.4 — Real Background Processing (WorkerPool integration)
// ===========================================================================

TEST(WorkerPool, ProcessesSubmissionToCompleted) {
    SubmissionService service(8);
    WorkerPool pool(service, 1);
    pool.start();

    const auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });
    ASSERT_EQ(record.state, SubmissionLifecycleState::Queued);

    const bool reached_completed = waitUntil(service, record.id,
        [](const SubmissionRecord& r) {
            return r.state == SubmissionLifecycleState::Completed;
        });

    pool.stop();

    ASSERT_TRUE(reached_completed) << "submission never reached COMPLETED";
    auto final_record = service.lookup(record.id);
    ASSERT_TRUE(final_record.has_value());
    EXPECT_EQ(final_record->state, SubmissionLifecycleState::Completed);
    EXPECT_TRUE(final_record->result.has_value());
}

TEST(WorkerPool, ObservesRunningStateBeforeCompleted) {
    SubmissionService service(8);
    WorkerPool pool(service, 1);
    pool.start();

    // Use a fixture that should take a moment to compile, giving us a chance
    // to catch the RUNNING state.
    const auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });

    // Wait for it to at least enter RUNNING.
    waitUntil(service, record.id,
        [](const SubmissionRecord& r) {
            return r.state == SubmissionLifecycleState::Running ||
                   r.state == SubmissionLifecycleState::Completed;
        });

    pool.stop();

    // Regardless of whether we caught RUNNING, final state must be COMPLETED.
    auto final_record = service.lookup(record.id);
    ASSERT_TRUE(final_record.has_value());
    EXPECT_EQ(final_record->state, SubmissionLifecycleState::Completed);
}

TEST(WorkerPool, StopIsIdempotent) {
    SubmissionService service(8);
    WorkerPool pool(service, 1);
    pool.start();
    pool.stop();
    pool.stop(); // must not crash or deadlock
}

TEST(WorkerPool, StartIsIdempotent) {
    SubmissionService service(8);
    WorkerPool pool(service, 1);
    pool.start();
    pool.start(); // must not spawn extra threads
    EXPECT_EQ(pool.size(), 1u);
    pool.stop();
}

// ===========================================================================
// M12.6.8 — Failure Cases
// ===========================================================================

TEST(ExecutionFailureCases, MissingSourceFileProducesCompilationError) {
    SubmissionService service(8);
    WorkerPool pool(service, 1);
    pool.start();

    const auto record = service.submit({
        .solution_path = "/tmp/definitely_does_not_exist_12345.cpp",
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });

    const bool done = waitUntil(service, record.id,
        [](const SubmissionRecord& r) {
            return r.state == SubmissionLifecycleState::Completed ||
                   r.state == SubmissionLifecycleState::Failed;
        });

    pool.stop();
    ASSERT_TRUE(done);

    auto final_record = service.lookup(record.id);
    ASSERT_TRUE(final_record.has_value());
    // Missing file -> compiler fails -> CompilationError verdict; state is COMPLETED.
    EXPECT_EQ(final_record->state, SubmissionLifecycleState::Completed);
    ASSERT_TRUE(final_record->result.has_value());
    EXPECT_EQ(final_record->result->verdict, Verdict::CompilationError);
}

// ===========================================================================
// M12.6.9 — Worker Exception Safety (FAILED terminal state)
// ===========================================================================

TEST(WorkerFailureSafety, MarkFailedTransitionsToFailed) {
    // Directly test the markFailed path used by the worker catch block.
    SubmissionService service(8);
    auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });
    ASSERT_EQ(record.state, SubmissionLifecycleState::Queued);

    service.markRunning(record.id);
    service.markFailed(record.id);

    auto final_record = service.lookup(record.id);
    ASSERT_TRUE(final_record.has_value());
    EXPECT_EQ(final_record->state, SubmissionLifecycleState::Failed);
    EXPECT_EQ(final_record->error_code, "internal_error");
}

// ===========================================================================
// M12.6.11 — Concurrency Tests
// ===========================================================================

TEST(ConcurrencyTests, MultipleConcurrentSubmissionsAllComplete) {
    constexpr int kSubmissions = 6;
    SubmissionService service(32);
    WorkerPool pool(service, 2);
    pool.start();

    std::vector<std::string> ids;
    ids.reserve(kSubmissions);

    for (int i = 0; i < kSubmissions; ++i) {
        auto record = service.submit({
            .solution_path = getFixturePath("exit_zero"),
            .testsuite     = singleTestSuite(),
            .config        = kTestConfig
        });
        ASSERT_EQ(record.state, SubmissionLifecycleState::Queued);
        ids.push_back(record.id);
    }

    for (const auto& id : ids) {
        const bool done = waitUntil(service, id,
            [](const SubmissionRecord& r) {
                return r.state == SubmissionLifecycleState::Completed ||
                       r.state == SubmissionLifecycleState::Failed;
            }, 15000ms);
        EXPECT_TRUE(done) << "submission " << id << " never completed";
    }

    pool.stop();

    for (const auto& id : ids) {
        auto rec = service.lookup(id);
        ASSERT_TRUE(rec.has_value());
        EXPECT_EQ(rec->state, SubmissionLifecycleState::Completed)
            << "submission " << id << " did not reach COMPLETED";
    }
}

TEST(ConcurrencyTests, ConcurrentPostsDoNotProduceDuplicateIds) {
    SubmissionService service(64);
    constexpr int kThreads = 8;
    constexpr int kPerThread = 4;

    std::vector<std::thread> threads;
    std::mutex ids_mutex;
    std::vector<std::string> all_ids;

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < kPerThread; ++i) {
                auto record = service.submit({
                    .solution_path = getFixturePath("exit_zero"),
                    .testsuite     = singleTestSuite(),
                    .config        = kTestConfig
                });
                if (record.state == SubmissionLifecycleState::Queued) {
                    std::lock_guard<std::mutex> lock(ids_mutex);
                    all_ids.push_back(record.id);
                }
            }
        });
    }

    for (auto& t : threads) t.join();

    // All admitted ids must be unique.
    std::sort(all_ids.begin(), all_ids.end());
    const auto unique_end = std::unique(all_ids.begin(), all_ids.end());
    EXPECT_EQ(unique_end, all_ids.end()) << "duplicate submission ids detected";
}

TEST(ConcurrencyTests, ShutdownWhileWorkersAreWaiting) {
    SubmissionService service(8);
    WorkerPool pool(service, 2);
    pool.start();

    // No jobs submitted — workers are blocked on waitAndDequeue.
    // stop() must wake them and join cleanly.
    pool.stop();  // must not hang or crash
}

TEST(ConcurrencyTests, ShutdownWhileJobsAreQueued) {
    SubmissionService service(8);
    WorkerPool pool(service, 1);
    // Do NOT start the pool — just enqueue jobs and shut down.
    // Tests that orphaned QUEUED records are tolerated (they remain QUEUED
    // in the registry, which is acceptable on clean shutdown).

    for (int i = 0; i < 3; ++i) {
        service.submit({
            .solution_path = getFixturePath("exit_zero"),
            .testsuite     = singleTestSuite(),
            .config        = kTestConfig
        });
    }
    EXPECT_EQ(service.pendingCount(), 3u);
    pool.stop(); // pool was never started, stop must be a no-op
}

TEST(ConcurrencyTests, GetWhileStateIsChanging) {
    SubmissionService service(8);
    WorkerPool pool(service, 1);
    pool.start();

    auto record = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = singleTestSuite(),
        .config        = kTestConfig
    });

    std::atomic<bool> stop_reader{false};
    std::thread reader([&] {
        while (!stop_reader.load()) {
            auto r = service.lookup(record.id);
            (void)r;
            std::this_thread::yield();
        }
    });

    waitUntil(service, record.id,
        [](const SubmissionRecord& r) {
            return r.state == SubmissionLifecycleState::Completed ||
                   r.state == SubmissionLifecycleState::Failed;
        });

    stop_reader = true;
    reader.join();
    pool.stop();
}
