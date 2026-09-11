#include "submission/submission_service.hpp"
#include <iostream>
#include "judge/judge.hpp"
#include "runner/process_runner.hpp"
#include "compiler/compiler.hpp"
#include <filesystem>

SubmissionService::SubmissionService(std::size_t queue_capacity, std::size_t worker_count)
    : queue_(queue_capacity), worker_count_(worker_count) {}

std::string SubmissionService::makeSubmissionId(std::uint64_t numeric_id) {
    return "submission-" + std::to_string(numeric_id);
}

SubmissionRecord SubmissionService::submit(const SubmissionRequest& request) {
    if (request.solution_path.empty()) {
        return SubmissionRecord{
            .id = {},
            .state = SubmissionLifecycleState::Rejected,
            .result = std::nullopt,
            .error_code = "invalid_request"
        };
    }

    const auto job = queue_.tryEnqueue(request);
    if (!job.has_value()) {
        return SubmissionRecord{
            .id = {},
            .state = SubmissionLifecycleState::Rejected,
            .result = std::nullopt,
            .error_code = "queue_full"
        };
    }

    SubmissionRecord record{
        .id = makeSubmissionId(job->submission_id),
        .state = SubmissionLifecycleState::Queued,
        .result = std::nullopt,
        .error_code = {}
    };
    std::lock_guard<std::mutex> lock(records_mutex_);
    records_[record.id] = record;
    return record;
}

std::optional<SubmissionRecord> SubmissionService::lookup(const std::string& submission_id) const {
    std::lock_guard<std::mutex> lock(records_mutex_);
    const auto iterator = records_.find(submission_id);
    if (iterator == records_.end()) {
        return std::nullopt;
    }
    return iterator->second;
}

bool SubmissionService::processNext() {
    SubmissionJob job{};
    if (!queue_.tryDequeue(job)) {
        return false;
    }

    const std::string id = makeSubmissionId(job.submission_id);
    {
        std::lock_guard<std::mutex> lock(records_mutex_);
        auto iterator = records_.find(id);
        if (iterator != records_.end()) {
            iterator->second.state = SubmissionLifecycleState::Running;
        }
    }

    job.result = evaluate(
        job.request.solution_path,
        job.request.testsuite,
        job.request.config
    );
    job.state = ExecutionState::Finished;
    queue_.complete(job);

    {
        std::lock_guard<std::mutex> lock(records_mutex_);
        auto iterator = records_.find(id);
        if (iterator != records_.end()) {
            iterator->second.state = SubmissionLifecycleState::Completed;
            iterator->second.result = job.result;
        }
    }
    return true;
}

std::size_t SubmissionService::pendingCount() const {
    return queue_.pendingCount();
}

SubmissionResult SubmissionService::evaluate(
    const std::string& solution_path,
    const TestSuite& testsuite,
    const ExecutionConfig& config
) {
    ProcessRunner runner;
    Judge judge;
    Compiler compiler;
    SubmissionResult result;
    TestRunner testrunner(runner,judge);
    TestRunnerResult runner_result;

    const std::filesystem::path source_path = solution_path;
    const std::filesystem::path output_file = source_path.parent_path() / "solution_exec";

    CompileResult compile_result = compiler.compile(solution_path, output_file.string());
    result.compile_result = compile_result;

    if(compile_result.exit_code == 0){
        runner_result = testrunner.run(output_file.string(), testsuite, config);
        result.test_runner_result = runner_result;
        if(runner_result.failed_test_index.has_value()){
           result.verdict = runner_result.failed_judge_result->verdict;
        }
        else{
            result.verdict = Verdict::Accepted;
        }
    }
    else{
        std::cout << "compilation failed\n";
        std::cout << compile_result.stderr_output;
        result.compile_result = compile_result;
        result.verdict = Verdict::CompilationError;
        return result;
    }

    return result;
}