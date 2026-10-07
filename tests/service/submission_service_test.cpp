// M12 Submission Service facade tests (updated for M12.6 API).
//
// processNext() has been removed from SubmissionService in M12.6 — it is
// now an implementation detail of WorkerPool::workerLoop().  These tests
// use WorkerPool directly where the old tests used processNext().

#include <gtest/gtest.h>

#include "common/execution_config.hpp"
#include "submission/submission_service.hpp"
#include "support/fixture.hpp"

namespace {
const ExecutionLimits test_limits{
    .cpu_limit    = std::chrono::seconds(5),
    .wall_limit   = std::chrono::milliseconds(10000),
    .memory_limit = 1ULL * 1024 * 1024 * 1024
};

const ExecutionConfig test_config{ .limit = test_limits };

/// Spin-wait helper: returns true when lookup(id) satisfies pred within timeout.
template <typename Pred>
bool waitUntil(SubmissionService& service, const std::string& id,
               Pred pred,
               std::chrono::milliseconds timeout = std::chrono::milliseconds(12000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        auto rec = service.lookup(id);
        if (rec && pred(*rec)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}
} // namespace

TEST(SubmissionServiceFacade, GeneratesStableSubmissionIdsAndTracksQueueAdmission) {
    SubmissionService service(8);
    TestSuite suite;
    suite.addTestCase({"", ""});

    const auto submission = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = suite,
        .config        = test_config
    });

    EXPECT_FALSE(submission.id.empty());
    EXPECT_EQ(submission.state, SubmissionLifecycleState::Queued);
    EXPECT_EQ(service.pendingCount(), 1u);
    EXPECT_TRUE(service.lookup(submission.id).has_value());
}

TEST(SubmissionServiceFacade, ReturnsQueueFullErrorForOverCapacityAdmission) {
    SubmissionService service(1);
    TestSuite suite;
    suite.addTestCase({"", ""});

    const auto first = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = suite,
        .config        = test_config
    });

    EXPECT_EQ(first.state, SubmissionLifecycleState::Queued);

    const auto second = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = suite,
        .config        = test_config
    });

    EXPECT_EQ(second.state, SubmissionLifecycleState::Rejected);
    EXPECT_EQ(second.error_code, "queue_full");
}

TEST(SubmissionServiceFacade, ResolvesCompletedSubmissionToFinalStatusViaWorker) {
    SubmissionService service(16);
    TestSuite suite;
    suite.addTestCase({"", ""});

    const auto submission = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite     = suite,
        .config        = test_config
    });

    EXPECT_EQ(service.pendingCount(), 1u);

    // Use a single worker to process the job.
    WorkerPool pool(service, 1);
    pool.start();

    const bool done = waitUntil(service, submission.id,
        [](const SubmissionRecord& r) {
            return r.state == SubmissionLifecycleState::Completed;
        });

    pool.stop();

    ASSERT_TRUE(done) << "submission never reached COMPLETED";
    EXPECT_EQ(service.pendingCount(), 0u);

    auto lookup = service.lookup(submission.id);
    ASSERT_TRUE(lookup.has_value());
    EXPECT_EQ(lookup->state, SubmissionLifecycleState::Completed);
    EXPECT_TRUE(lookup->result.has_value());
}

TEST(SubmissionServiceFacade, RejectsUnknownSubmissionLookup) {
    SubmissionService service(8);
    const auto lookup = service.lookup("missing-submission");
    EXPECT_FALSE(lookup.has_value());
}
