// M12.6.6 / M12.6.10 — Real background processing + graceful shutdown.
//
// Startup sequence:
//   1. Construct SubmissionService (registry + queue)
//   2. Construct WorkerPool (holds reference to service)
//   3. Construct SubmissionApi (holds reference to service)
//   4. Construct HttpServer (holds reference to api)
//   5. Install signal handlers
//   6. Start workers  <- background threads begin blocking on queue
//   7. Start + run HTTP server (blocks until stop() is called)
//
// Shutdown sequence (SIGINT / SIGTERM):
//   1. server.stop()       <- close listening socket; accept loop exits
//   2. workers.stop()      <- queue.shutdown() -> notify_all -> join threads
//   3. process returns

#include <csignal>
#include <iostream>

#include "api/http_server.hpp"
#include "submission/submission_service.hpp"

namespace {

struct ServerContext {
    HttpServer*  server  = nullptr;
    WorkerPool*  workers = nullptr;
};

ServerContext g_ctx;

void handleSignal(int) {
    // Order matters: stop accepting new HTTP requests first, then stop workers.
    if (g_ctx.server  != nullptr) g_ctx.server->stop();
    if (g_ctx.workers != nullptr) g_ctx.workers->stop();
}

} // namespace

int main() {
    // Queue capacity: 64 pending submissions.
    // Worker count:   2 background threads.
    SubmissionService service(64);
    WorkerPool workers(service, 2);
    SubmissionApi api(service);
    HttpServer server(api);

    g_ctx.server  = &server;
    g_ctx.workers = &workers;

    std::signal(SIGINT,  handleSignal);
    std::signal(SIGTERM, handleSignal);

    // Start workers before opening the HTTP port so the first admitted
    // submission has a worker ready immediately.
    workers.start();

    if (!server.start()) {
        std::cerr << "failed to start HTTP server\n";
        workers.stop();
        return 1;
    }

    std::cout << "online judge API listening on 127.0.0.1:8080\n";
    std::cout << "worker pool started with " << workers.size() << " thread(s)\n";

    server.run(); // blocks until stop() is called

    // server.run() has returned; now drain/stop the worker pool.
    workers.stop();

    g_ctx.server  = nullptr;
    g_ctx.workers = nullptr;

    std::cout << "online judge server stopped cleanly\n";
    return 0;
}