#pragma once

#include <chrono>
#include <cstddef>
#include <memory>
#include <stop_token>
#include <string_view>

namespace sbk::edge::platform::linux {

inline constexpr std::size_t max_stdout_payload_bytes = 2 * 1024 * 1024;

// Own on the initial thread, before creating runtime workers; destroy on that
// same thread after they stop. Signals are synchronously consumed, not handled
// by an async handler. finish() restores the caller's original signal mask.
class ProcessSignalBridge final {
public:
    ProcessSignalBridge();
    ~ProcessSignalBridge();
    ProcessSignalBridge(const ProcessSignalBridge&) = delete;
    ProcessSignalBridge& operator=(const ProcessSignalBridge&) = delete;
    [[nodiscard]] std::stop_token cancellation() const noexcept;
    [[nodiscard]] int received_signal() const noexcept;
    [[nodiscard]] int error_number() const noexcept;
    void wait_until(std::chrono::steady_clock::time_point deadline);
    [[nodiscard]] bool finish();
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Single writer, no threads or children may share/change stdout while active.
// Restores stdout flags and SIGPIPE disposition on finish/destruction.
// Deadline bounds nonblocking pipe/socket waits, not kernel filesystem latency.
class BoundedStdout final {
public:
    BoundedStdout();
    ~BoundedStdout();
    BoundedStdout(const BoundedStdout&) = delete;
    BoundedStdout& operator=(const BoundedStdout&) = delete;
    [[nodiscard]] bool ready() const noexcept;
    // Bounded raw payload for non-lab JSON/text. Does not append a newline.
    [[nodiscard]] bool write_payload(std::string_view payload);
    [[nodiscard]] bool write_line(std::string_view line);
    [[nodiscard]] bool finish() noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sbk::edge::platform::linux
