#pragma once

#include <cstddef>
#include <string>

#include "submission/submission_service.hpp"

struct ApiResponse {
    int status_code = 500;
    std::string body;
    std::string content_type = "application/json";
};

class SubmissionApi {
public:
    explicit SubmissionApi(SubmissionService& service, std::size_t max_body_bytes = 64 * 1024)
        : service_(&service), max_body_bytes_(max_body_bytes) {}

    ApiResponse handle(
        const std::string& method,
        const std::string& path,
        const std::string& content_type,
        const std::string& body
    );

private:
    static ApiResponse error(int status_code, const std::string& code, const std::string& message);
    static std::string jsonEscape(const std::string& value);
    static std::string recordJson(const SubmissionRecord& record);
    static bool readJsonString(const std::string& body, const std::string& key, std::string& value);

    SubmissionService* service_;
    std::size_t max_body_bytes_;
};