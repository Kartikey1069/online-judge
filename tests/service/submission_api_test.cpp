#include <gtest/gtest.h>

#include "api/submission_api.hpp"

namespace {

ApiResponse post(SubmissionApi& api, const std::string& body) {
    return api.handle("POST", "/submissions", "application/json", body);
}

}

TEST(SubmissionApi, AcceptsSubmissionAndReturnsLocationData) {
    SubmissionService service(4, 1);
    SubmissionApi api(service);

    const auto response = post(api, R"({"source_path":"/tmp/submission.cpp"})");

    EXPECT_EQ(response.status_code, 202);
    EXPECT_NE(response.body.find("submission-"), std::string::npos);
    EXPECT_NE(response.body.find("QUEUED"), std::string::npos);
}

TEST(SubmissionApi, RejectsMalformedAndWrongContentTypeRequests) {
    SubmissionService service(4, 1);
    SubmissionApi api(service);

    EXPECT_EQ(post(api, "not-json").status_code, 400);
    EXPECT_EQ(api.handle("POST", "/submissions", "text/plain", "{}").status_code, 415);
}

TEST(SubmissionApi, ReturnsStableNotFoundError) {
    SubmissionService service(4, 1);
    SubmissionApi api(service);

    const auto response = api.handle("GET", "/submissions/missing", "", "");

    EXPECT_EQ(response.status_code, 404);
    EXPECT_NE(response.body.find("not_found"), std::string::npos);
}

TEST(SubmissionApi, EnforcesPayloadLimit) {
    SubmissionService service(4, 1);
    SubmissionApi api(service, 4);

    const auto response = post(api, "12345");

    EXPECT_EQ(response.status_code, 413);
    EXPECT_NE(response.body.find("payload_too_large"), std::string::npos);
}