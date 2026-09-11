#include <csignal>
#include <iostream>

#include "api/http_server.hpp"

namespace {
HttpServer* active_server = nullptr;
void handleSignal(int) { if (active_server != nullptr) active_server->stop(); }
}

int main() {
    SubmissionService service(64, 1);
    SubmissionApi api(service);
    HttpServer server(api);
    active_server = &server;
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    if (!server.start()) {
        std::cerr << "failed to start HTTP server\n";
        return 1;
    }
    std::cout << "online judge API listening on 127.0.0.1:8080\n";
    server.run();
    active_server = nullptr;
}