#include <gtest/gtest.h>

#include "common/execution_config.hpp"
#include "runner/execution_scheduler.hpp"
#include "submission/submission_service.hpp"
#include "support/fixture.hpp"

namespace {
const ExecutionLimits test_limits{
    .cpu_limit = std::chrono::seconds(1),
    .wall_limit = std::chrono::milliseconds(1500),
    .memory_limit = 1ULL * 1024 * 1024 * 1024
};

const ExecutionConfig test_config{ .limit = test_limits };
}

TEST(SubmissionServiceFacade, GeneratesStableSubmissionIdsAndTracksQueueAdmission) {
    SubmissionService service(8, 2);
    TestSuite suite;
    suite.addTestCase({"", ""});

    const auto submission = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite = suite,
        .config = test_config
    });

    EXPECT_FALSE(submission.id.empty());
    EXPECT_EQ(submission.state, SubmissionLifecycleState::Queued);
    EXPECT_EQ(service.pendingCount(), 1u);
    EXPECT_TRUE(service.lookup(submission.id).has_value());
}

TEST(SubmissionServiceFacade, ReturnsQueueFullErrorForOverCapacityAdmission) {
    SubmissionService service(1, 0);
    TestSuite suite;
    suite.addTestCase({"", ""});

    const auto first = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite = suite,
        .config = test_config
    });

    EXPECT_EQ(first.state, SubmissionLifecycleState::Queued);

    const auto second = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite = suite,
        .config = test_config
    });

    EXPECT_EQ(second.state, SubmissionLifecycleState::Rejected);
    EXPECT_TRUE(second.error_code == "queue_full");
}

TEST(SubmissionServiceFacade, ResolvesCompletedSubmissionToFinalStatus) {
    SubmissionService service(16, 1);
    TestSuite suite;
    suite.addTestCase({"", ""});

    const auto submission = service.submit({
        .solution_path = getFixturePath("exit_zero"),
        .testsuite = suite,
        .config = test_config
    });

    EXPECT_EQ(service.pendingCount(), 1u);
    EXPECT_TRUE(service.processNext());
    EXPECT_EQ(service.pendingCount(), 0u);

    auto lookup = service.lookup(submission.id);
    ASSERT_TRUE(lookup.has_value());
    EXPECT_EQ(lookup->state, SubmissionLifecycleState::Completed);
    EXPECT_TRUE(lookup->result.has_value());
}

TEST(SubmissionServiceFacade, RejectsUnknownSubmissionLookup) {
    SubmissionService service(8, 1);
    const auto lookup = service.lookup("missing-submission");
    EXPECT_FALSE(lookup.has_value());
}
