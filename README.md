
# Online Judge

A Linux-based online judge and code-execution engine built in **Modern C++20**. The project focuses on the systems engineering behind safely compiling, running, and evaluating untrusted programs: process management, nonblocking I/O, resource limits, Linux isolation, bounded scheduling, and failure recovery.

> **Project scope:** This repository currently contains a C++ execution/judging engine and a minimal HTTP submission API. It is an engineering project, not yet a complete public competitive-programming platform with user accounts, problem management, persistent storage, or a production deployment stack.

## Highlights

- **Linux process execution:** `fork()`, `exec*()`, `waitpid()`/`wait4()`, signals, and explicit descriptor ownership.
- **Nonblocking standard I/O:** stdin, stdout, stderr, and sandbox control traffic are multiplexed using `poll()` to avoid pipe deadlocks.
- **Execution limits:** Configurable CPU and wall-clock limits, memory accounting/enforcement foundations, and structured termination results.
- **Linux sandbox:** User, mount, and PID namespaces; cgroup v2 containment; temporary execution root; `pivot_root()`; and `/proc` setup.
- **Supervisor separation:** A dedicated sandbox Supervisor controls the untrusted workload and remains outside its execution cgroup.
- **Submission pipeline:** Compilation, testcase execution, output judging, and fail-fast handling.
- **Bounded scheduling:** FIFO submission queue, backpressure on admission, and a configurable worker pool.
- **HTTP API:** Submit a source file and query submission lifecycle/results.
- **Test coverage:** GoogleTest/GoogleMock unit, integration, fixture-based, and end-to-end tests.

## Architecture

```text
                   HTTP Client
                       |
                       v
                HTTP Server :8080
                       |
                       v
                 Submission API
                       |
                       v
                SubmissionService
                 /             \
                v               v
        In-memory registry   Bounded FIFO queue
                                  |
                                  v
                              WorkerPool
                                  |
                                  v
                           Compiler (C++)
                                  |
                                  v
                              TestRunner
                              /        \
                             v          v
                       ProcessRunner   Judge
                             |
                             v
                       Sandbox Supervisor
                             |
                   +---------+---------+
                   |                   |
              Execution cgroup     Control IPC
                   |
                   v
          Untrusted program + descendants
```

### Component Responsibilities

| Component | Responsibility |
|---|---|
| `HttpServer` | Accepts local HTTP requests and passes them to the API layer. |
| `SubmissionApi` | Validates requests and maps them to service operations and HTTP responses. |
| `SubmissionService` | Owns the in-memory submission registry, bounded queue, state transitions, and evaluation pipeline. |
| `WorkerPool` | Runs background workers that dequeue and process submissions. |
| `Compiler` | Compiles submitted C++ source into an executable. |
| `TestRunner` | Runs a solution against testcases and stops after the first non-accepted result. |
| `ProcessRunner` | Owns process creation, I/O, monitoring, timing, resource information, termination, and reaping. |
| `Judge` | Interprets execution facts and compares output with expected output to produce a verdict. |
| `Sandbox Supervisor` | Sets up and controls the isolated execution environment. |

A deliberate design boundary separates **execution facts** from **judging semantics**: `ProcessRunner` reports what happened; `Judge` decides what that means.

## Sandbox Design

Submitted programs are not intended to execute directly inside the API process. The execution path uses a dedicated Supervisor and Linux isolation primitives.

- **Namespaces:** User, mount, and PID namespaces.
- **Filesystem isolation:** Per-execution temporary root, controlled runtime mounts, `pivot_root()`, and a sandbox-local `/proc`.
- **Cgroups:** Cgroup v2 execution groups contain the submission and its descendants. The Supervisor remains outside the workload cgroup so it can control cleanup.
- **Synchronization:** The child is held until its host PID has been attached to the execution cgroup.
- **Structured IPC:** The runner and Supervisor exchange typed messages for readiness, setup failures, termination, and control.
- **Lifecycle cleanup:** Child reaping, descriptor closure, process termination, cgroup cleanup, and rollback after partial setup.

The sandbox is Linux-specific. Some operations depend on kernel configuration, cgroup delegation, namespace support, and host privileges.

Running the application with elevated privileges during development does **not** mean submitted code should run as host root.

## Tech Stack

- **Language:** C++20
- **Build system:** CMake 3.20+
- **Operating system:** Linux
- **Concurrency:** C++ threads, mutexes, condition variables, atomics, bounded producer/consumer queue
- **Linux interfaces:** POSIX process APIs, pipes, `poll()`, signals, namespaces, cgroups v2, mount operations
- **Testing:** GoogleTest and GoogleMock (fetched by CMake)

## Getting Started

### Requirements

- Linux environment with a C++20 compiler (GCC or Clang)
- CMake 3.20+
- Git
- Network access on the first configure/build if GoogleTest is not already available, because CMake fetches GoogleTest 1.17.0
- For sandbox integration paths: a host with the required namespace and cgroup v2 capabilities/configuration

A Linux VM or suitable Linux host is recommended for validating privileged sandbox behavior. WSL may support ordinary development and many tests, but privileged cgroup operations can be host-dependent.

### Build

```bash
git clone https://github.com/Kartikey1069/online-judge.git
cd online-judge

cmake -S . -B build
cmake --build build -j
```

### Run Tests

```bash
ctest --test-dir build --output-on-failure
```

The test executable can also be run directly:

```bash
./build/oj_tests
```

### Run the HTTP Server

```bash
./build/oj_server
```

The server currently binds to:

```text
127.0.0.1:8080
```

It starts a worker pool with **2 workers** and a queue capacity of **64 pending submissions** in the current server entry point.

Stop it with `Ctrl+C` or `SIGTERM`.

## HTTP API

The current API is intentionally small.

### Submit a Source File

`POST /submissions`

Headers:

```http
Content-Type: application/json
```

Body:

```json
{
  "source_path": "/absolute/path/to/solution.cpp"
}
```

A successfully admitted submission returns **202 Accepted** with a submission record containing its ID and lifecycle state.

The API currently accepts a server-side filesystem path; it does not yet provide a source-code upload workflow.

### Query a Submission

`GET /submissions/{id}`

Returns the submission record, including its lifecycle state and (when completed) result information.

### Current Lifecycle States

- `QUEUED`
- `RUNNING`
- `COMPLETED`
- `FAILED`

A rejected admission is returned inline as an error response; `REJECTED` is not stored as a normal registry state.

### Current API Limitations

- The HTTP server binds to loopback (`127.0.0.1`), not a public interface.
- Submission input is a local `source_path`, not an uploaded source payload.
- The API currently constructs a placeholder testcase with empty input and expected output.
- Submission records and queue state are in memory; they do not survive process restarts.
- There is no authentication, authorization, user/problem model, persistent database, or public deployment configuration.
- The current HTTP server handles clients synchronously; it is not yet a high-concurrency production HTTP stack.

These limitations are important when interpreting performance results: benchmark the execution engine separately from the HTTP/API layer.

## Testing and Validation

The repository includes tests for:

- Process creation, exit codes, signals, and lifecycle handling.
- stdin/stdout/stderr, large I/O, binary output, and simultaneous streams.
- Execution scheduling and cancellation-related behavior.
- Queue capacity, blocking dequeue, shutdown, and worker lifecycle.
- Submission admission ordering and lifecycle transitions.
- Concurrent submissions and concurrent lookup.
- HTTP server and submission API behavior.
- End-to-end worker-to-submission execution.

The repository's existing README records a WSL validation snapshot of **12 ProcessRunner tests (11 passed, 1 skipped)** and **1/1 CTest suite passed**.

The skipped test requires a privileged cgroup signal operation and is host-capability-gated. Treat these as previously documented validation results, not as a fresh test run on every machine.

Run the test commands above to obtain the current result in your environment.

## Benchmarking and Performance Metrics

No throughput, latency, or concurrency benchmark results are currently published in this repository.

Do not claim a submissions-per-second figure until it has been measured on a documented machine and workload.

An online judge should be benchmarked at multiple layers rather than using one headline number.

### 1. Execution Performance

| Metric | What it measures |
|---|---|
| Submission throughput | Completed submissions per second |
| Queue wait time | Time from admission to worker start |
| End-to-end latency | Time from submission admission to terminal result |
| Compilation latency | Time spent compiling source |
| Execution latency | Runtime of submitted programs, excluding compilation |
| Sandbox startup overhead | Time to create namespaces, cgroup, filesystem, and start workload |
| CPU overhead | CPU consumed by judge infrastructure versus workload |
| Memory overhead | Peak resident memory of judge/worker and workload |

### 2. Concurrency and Scalability

Benchmark different worker configurations:

| Workers | Experiment |
|---|---|
| 1 | Single-worker baseline |
| 2 | Default configuration |
| 4 | Moderate concurrency |
| 8 | Higher concurrency |

Measure:

- Throughput (submissions/second).
- p50, p95 and p99 submission latency.
- Queue waiting time.
- CPU utilization.
- Memory consumption.
- Queue rejection rate.

### 3. Reliability

Measure:

- Number of zombie processes.
- File descriptor leaks.
- Cgroup cleanup success rate.
- Failed submission recovery.
- Worker crashes.
- Timeout enforcement correctness.

### 4. Security

Test whether:

- A program can escape its filesystem namespace.
- A program can access host processes.
- A program can fork indefinitely.
- A program can exhaust memory.
- A program can access forbidden syscalls.
- Descendants are killed when execution terminates.

### 5. Stress Testing

| Experiment | Workload |
|---|---|
| Baseline | 1 submission |
| Moderate | 10 concurrent submissions |
| Heavy | 50 concurrent submissions |
| Stress | 100 concurrent submissions |
| Soak | Continuous submissions for 30 minutes |
| I/O stress | Large stdin/stdout/stderr |
| CPU stress | CPU-intensive programs |
| Memory stress | Memory-intensive programs |

These are proposed workloads, not claims that the current implementation has already passed them.

### Benchmark Report Template

Publish benchmark results with the hardware and software environment:

```text
Host CPU:
Logical cores:
RAM:
Kernel:
Distribution:
Compiler + version:
Build type:
Worker count:
Queue capacity:
CPU / wall / memory limits:
Workload mix:
Number of submissions:

Throughput (submissions/s):
Queue wait p50 / p95 / p99:
End-to-end p50 / p95 / p99:
Compile p50 / p95 / p99:
Execution p50 / p95 / p99:
Peak memory:
CPU utilization:
Accepted / rejected:
Timeouts / runtime errors:
Leaked processes / cgroups / FDs:
```

### External Comparison

Compare against your own baseline first:

- Worker count 1 vs 2 vs 4.
- Sandbox enabled vs a controlled unsandboxed test harness.
- Before/after changes to the runner.
- Different testcase sizes and execution profiles.

For external comparisons, systems such as [Judge0](https://github.com/judge0/judge0) and [DOMjudge](https://github.com/DOMjudge/domjudge) can serve as architectural references.

Their published performance numbers are not directly comparable unless the hardware, language, compiler flags, limits, and workload are equivalent.

## Current Status and Roadmap

The repository has a meaningful foundation in process execution, sandboxing, judging, bounded scheduling, worker orchestration, and a minimal HTTP interface.

High-value next steps:

1. Add a proper problem/testcase model and support multiple testcases through the API.
2. Accept source uploads or use an isolated, validated source-storage mechanism instead of arbitrary server filesystem paths.
3. Add persistence for submissions and results.
4. Add authentication, authorization, request validation, and API-level rate limits.
5. Harden the sandbox further: verify seccomp policy, network isolation, output limits, capability minimization, and crash recovery.
6. Add structured logs and metrics for queue, compiler, runner, sandbox, and worker lifecycle.
7. Build a reproducible benchmark harness and publish measured results.
8. Validate privileged cgroup and signal paths on a capable Linux host.

## Documentation

- [Architecture](docs/architecture.md)
- [Engineering Context](docs/context.md)

## Contributing

Contributions and engineering feedback are welcome.

For changes to process execution or sandboxing, include tests for normal behavior, failure paths, resource cleanup, and host-capability-dependent behavior.

