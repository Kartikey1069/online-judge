#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "api/submission_api.hpp"

class HttpServer {
public:
    HttpServer(SubmissionApi& api, std::uint16_t port = 8080, std::size_t max_request_bytes = 64 * 1024);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    bool start();
    void run();
    void stop();
    bool isRunning() const;

private:
    void handleClient(int client_fd);

    SubmissionApi* api_;
    std::uint16_t port_;
    std::size_t max_request_bytes_;
    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
};