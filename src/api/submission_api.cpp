#include "api/submission_api.hpp"

#include <cctype>
#include <string_view>

namespace {

std::string stateName(SubmissionLifecycleState state) {
    switch (state) {
    case SubmissionLifecycleState::Queued: return "QUEUED";
    case SubmissionLifecycleState::Running: return "RUNNING";
    case SubmissionLifecycleState::Completed: return "COMPLETED";
    case SubmissionLifecycleState::Failed: return "FAILED";
    case SubmissionLifecycleState::Rejected: return "REJECTED";
    case SubmissionLifecycleState::Cancelled: return "CANCELLED";
    }
    return "FAILED";
}

bool isWhitespace(char value) {
    return std::isspace(static_cast<unsigned char>(value)) != 0;
}

}

ApiResponse SubmissionApi::error(int status_code, const std::string& code, const std::string& message) {
    return ApiResponse{
        .status_code = status_code,
        .body = "{\"error\":{\"code\":\"" + jsonEscape(code) +
            "\",\"message\":\"" + jsonEscape(message) + "\"}}"
    };
}

std::string SubmissionApi::jsonEscape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (const char character : value) {
        switch (character) {
        case '\\': escaped += "\\\\"; break;
        case '"': escaped += "\\\""; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default: escaped += character; break;
        }
    }
    return escaped;
}

std::string SubmissionApi::recordJson(const SubmissionRecord& record) {
    std::string response = "{\"id\":\"" + jsonEscape(record.id) +
        "\",\"state\":\"" + stateName(record.state) + "\"";
    if (!record.error_code.empty()) {
        response += ",\"error_code\":\"" + jsonEscape(record.error_code) + "\"";
    }
    if (record.result.has_value()) {
        response += ",\"verdict\":\"" + jsonEscape(to_string(record.result->verdict)) + "\"";
    }
    return response + "}";
}

bool SubmissionApi::readJsonString(const std::string& body, const std::string& key, std::string& value) {
    const std::string marker = "\"" + key + "\"";
    const std::size_t marker_position = body.find(marker);
    if (marker_position == std::string::npos) {
        return false;
    }

    std::size_t position = marker_position + marker.size();
    while (position < body.size() && isWhitespace(body[position])) {
        ++position;
    }
    if (position >= body.size() || body[position] != ':') {
        return false;
    }
    ++position;
    while (position < body.size() && isWhitespace(body[position])) {
        ++position;
    }
    if (position >= body.size() || body[position] != '"') {
        return false;
    }

    ++position;
    value.clear();
    while (position < body.size()) {
        const char character = body[position++];
        if (character == '"') {
            return true;
        }
        if (character == '\\' && position < body.size()) {
            const char escaped = body[position++];
            if (escaped == 'n') value += '\n';
            else if (escaped == 'r') value += '\r';
            else if (escaped == 't') value += '\t';
            else if (escaped == '"' || escaped == '\\') value += escaped;
            else return false;
        } else {
            value += character;
        }
    }
    return false;
}

ApiResponse SubmissionApi::handle(
    const std::string& method,
    const std::string& path,
    const std::string& content_type,
    const std::string& body
) {
    if (service_ == nullptr) {
        return error(500, "internal_error", "service unavailable");
    }
    if (body.size() > max_body_bytes_) {
        return error(413, "payload_too_large", "request body exceeds the configured limit");
    }

    if (method == "POST" && path == "/submissions") {
        if (content_type != "application/json") {
            return error(415, "unsupported_media_type", "content type must be application/json");
        }
        std::string solution_path;
        if (body.empty() || body.front() != '{' || body.back() != '}' ||
            !readJsonString(body, "source_path", solution_path) || solution_path.empty()) {
            return error(400, "invalid_request", "source_path is required");
        }

        TestSuite testsuite;
        testsuite.addTestCase({"", ""});
        const SubmissionRecord record = service_->submit({
            .solution_path = solution_path,
            .testsuite = testsuite,
            .config = {}
        });
        if (record.state == SubmissionLifecycleState::Rejected) {
            return error(503, record.error_code, "submission was not admitted");
        }
        return ApiResponse{.status_code = 202, .body = recordJson(record)};
    }

    constexpr std::string_view prefix = "/submissions/";
    if (method == "GET" && path.starts_with(prefix)) {
        const std::string id = path.substr(prefix.size());
        if (id.empty() || id.find('/') != std::string::npos) {
            return error(404, "not_found", "submission not found");
        }
        const auto record = service_->lookup(id);
        if (!record.has_value()) {
            return error(404, "not_found", "submission not found");
        }
        return ApiResponse{.status_code = 200, .body = recordJson(*record)};
    }

    return error(404, "not_found", "endpoint not found");
}