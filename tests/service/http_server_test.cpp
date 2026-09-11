#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include "api/http_server.hpp"

TEST(HttpServer, ServesSubmissionRequestAndStopsCleanly) {
    SubmissionService service(4, 1);
    SubmissionApi api(service);
    HttpServer server(api, 18080);
    ASSERT_TRUE(server.start());
    std::thread server_thread([&server] { server.run(); });

    const int client = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(client, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(18080);
    ASSERT_EQ(::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr), 1);
    ASSERT_EQ(::connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);

    const std::string body = R"({"source_path":"/tmp/submission.cpp"})";
    const std::string request = "POST /submissions HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    ASSERT_EQ(::send(client, request.data(), request.size(), 0), static_cast<ssize_t>(request.size()));

    std::string response;
    char buffer[1024];
    ssize_t received = 0;
    while ((received = ::recv(client, buffer, sizeof(buffer), 0)) > 0) {
        response.append(buffer, static_cast<std::size_t>(received));
    }
    ::close(client);

    EXPECT_NE(response.find("HTTP/1.1 202 Accepted"), std::string::npos);
    EXPECT_NE(response.find("submission-"), std::string::npos);

    server.stop();
    server_thread.join();
    EXPECT_FALSE(server.isRunning());
}