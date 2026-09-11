#include "api/http_server.hpp"

#include <string>
#include <stdexcept>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

namespace {
std::string statusText(int status_code) {
    switch (status_code) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 503: return "Service Unavailable";
    default: return "Internal Server Error";
    }
}

std::string headerValue(const std::string& headers, const std::string& name) {
    const std::string marker = name + ":";
    const std::size_t position = headers.find(marker);
    if (position == std::string::npos) return {};
    const std::size_t value_start = headers.find_first_not_of(' ', position + marker.size());
    const std::size_t value_end = headers.find("\r\n", value_start);
    return headers.substr(value_start, value_end - value_start);
}
}

HttpServer::HttpServer(SubmissionApi& api, std::uint16_t port, std::size_t max_request_bytes)
    : api_(&api), port_(port), max_request_bytes_(max_request_bytes) {}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start() {
    if (running_.exchange(true)) return true;
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        running_ = false;
        return false;
    }
    int reuse = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port_);
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
        ::listen(listen_fd_, 64) < 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        running_ = false;
        return false;
    }
    return true;
}

void HttpServer::run() {
    while (running_) {
        const int client_fd = ::accept(listen_fd_, nullptr, nullptr);
        if (client_fd < 0) continue;
        handleClient(client_fd);
        ::close(client_fd);
    }
}

void HttpServer::stop() {
    if (!running_.exchange(false)) return;
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

bool HttpServer::isRunning() const { return running_.load(); }

void HttpServer::handleClient(int client_fd) {
    std::string request;
    char buffer[4096];
    while (request.find("\r\n\r\n") == std::string::npos && request.size() <= max_request_bytes_) {
        const ssize_t received = ::recv(client_fd, buffer, sizeof(buffer), 0);
        if (received <= 0) return;
        request.append(buffer, static_cast<std::size_t>(received));
    }
    const std::size_t header_end = request.find("\r\n\r\n");
    if (header_end == std::string::npos || request.size() > max_request_bytes_) return;

    const std::string headers = request.substr(0, header_end);
    const std::size_t first_space = headers.find(' ');
    const std::size_t second_space = headers.find(' ', first_space + 1);
    if (first_space == std::string::npos || second_space == std::string::npos) return;
    const std::string method = headers.substr(0, first_space);
    const std::string path = headers.substr(first_space + 1, second_space - first_space - 1);
    const std::string length_text = headerValue(headers, "Content-Length");
    std::size_t content_length = 0;
    try {
        content_length = length_text.empty() ? 0 : std::stoull(length_text);
    } catch (const std::exception&) {
        return;
    }
    if (content_length > max_request_bytes_) return;
    while (request.size() < header_end + 4 + content_length && request.size() <= max_request_bytes_) {
        const ssize_t received = ::recv(client_fd, buffer, sizeof(buffer), 0);
        if (received <= 0) return;
        request.append(buffer, static_cast<std::size_t>(received));
    }
    if (request.size() < header_end + 4 + content_length || request.size() > max_request_bytes_) return;

    const ApiResponse response = api_->handle(
        method, path, headerValue(headers, "Content-Type"), request.substr(header_end + 4, content_length));
    const std::string wire = "HTTP/1.1 " + std::to_string(response.status_code) + " " + statusText(response.status_code) +
        "\r\nContent-Type: " + response.content_type + "\r\nContent-Length: " + std::to_string(response.body.size()) +
        "\r\nConnection: close\r\n\r\n" + response.body;
    ::send(client_fd, wire.data(), wire.size(), MSG_NOSIGNAL);
}