#include <sbk_edge/platform/linux/process_support.hpp>

#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
using namespace std::chrono_literals;
constexpr auto signal_wait_interval = 50ms;
constexpr auto output_timeout = 250ms;
constexpr std::size_t max_output_line_bytes = 64 * 1024;
constexpr unsigned max_pending_signal_drain = 16;
}

class ProcessSignalBridge::Impl {
public:
    Impl() {
        if (::sigemptyset(&signals_) != 0 || ::sigaddset(&signals_, SIGINT) != 0 ||
            ::sigaddset(&signals_, SIGTERM) != 0) { throw std::system_error(errno, std::generic_category()); }
        const auto result = ::pthread_sigmask(SIG_BLOCK, &signals_, &previous_);
        if (result != 0) { throw std::system_error(result, std::generic_category()); }
        try { waiter_ = std::jthread([this](std::stop_token stop) { receive(stop); }); }
        catch (...) {
            const auto restored = ::pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
            if (restored != 0) { throw std::system_error(restored, std::generic_category()); }
            throw;
        }
    }
    ~Impl() { (void)finish(); }
    bool finish() {
        if (finished_) { return error_.load() == 0; }
        waiter_.request_stop();
        if (waiter_.joinable()) { waiter_.join(); }
        // Consume already pending repeat signals before restoring the mask;
        // bounded so an external signal flood cannot hold teardown forever.
        const timespec immediate{};
        for (unsigned attempt = 0; attempt < max_pending_signal_drain; ++attempt) {
            const auto value = ::sigtimedwait(&signals_, nullptr, &immediate);
            if (value == SIGINT || value == SIGTERM) { observe(value); continue; }
            if (value == -1 && errno == EINTR) { continue; }
            if (value == -1 && errno != EAGAIN) { error_.store(errno); }
            break;
        }
        const auto restored = ::pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
        if (restored != 0) { error_.store(restored); }
        finished_ = true;
        return error_.load() == 0;
    }
    void wait_until(std::chrono::steady_clock::time_point deadline) {
        std::unique_lock lock(mutex_);
        wake_.wait_until(lock, deadline, [this] { return cancellation_.stop_requested(); });
    }
    std::stop_source cancellation_;
    std::atomic_int received_{0};
    std::atomic_int error_{0};
private:
    void observe(int value) noexcept {
        int empty = 0;
        received_.compare_exchange_strong(empty, value);
        cancellation_.request_stop();
        wake_.notify_all();
    }
    void receive(std::stop_token stop) noexcept {
        const timespec interval{0, std::chrono::duration_cast<std::chrono::nanoseconds>(signal_wait_interval).count()};
        while (!stop.stop_requested()) {
            const auto value = ::sigtimedwait(&signals_, nullptr, &interval);
            if (value == SIGINT || value == SIGTERM) { observe(value); }
            else if (value == -1 && errno != EINTR && errno != EAGAIN) {
                error_.store(errno);
                cancellation_.request_stop();
                wake_.notify_all();
                return;
            }
        }
    }
    sigset_t signals_{}, previous_{};
    std::mutex mutex_;
    std::condition_variable wake_;
    bool finished_{false};
    std::jthread waiter_;
};

ProcessSignalBridge::ProcessSignalBridge() : impl_(std::make_unique<Impl>()) {}
ProcessSignalBridge::~ProcessSignalBridge() = default;
std::stop_token ProcessSignalBridge::cancellation() const noexcept { return impl_->cancellation_.get_token(); }
int ProcessSignalBridge::received_signal() const noexcept { return impl_->received_.load(); }
int ProcessSignalBridge::error_number() const noexcept { return impl_->error_.load(); }
void ProcessSignalBridge::wait_until(std::chrono::steady_clock::time_point deadline) { impl_->wait_until(deadline); }
bool ProcessSignalBridge::finish() { return impl_->finish(); }

class BoundedStdout::Impl {
public:
    Impl() {
        flags_ = ::fcntl(STDOUT_FILENO, F_GETFL);
        if (flags_ == -1) { return; }
        struct sigaction ignored{};
        ignored.sa_handler = SIG_IGN;
        if (::sigemptyset(&ignored.sa_mask) != 0 || ::sigaction(SIGPIPE, &ignored, &previous_pipe_) != 0) { return; }
        pipe_changed_ = true;
        if (::fcntl(STDOUT_FILENO, F_SETFL, flags_ | O_NONBLOCK) == -1) { return; }
        flags_changed_ = true;
        ready_ = true;
    }
    ~Impl() { (void)finish(); }
    bool finish() noexcept {
        if (finished_) { return restored_; }
        if (flags_changed_ && ::fcntl(STDOUT_FILENO, F_SETFL, flags_) == -1) { restored_ = false; }
        if (pipe_changed_ && ::sigaction(SIGPIPE, &previous_pipe_, nullptr) != 0) { restored_ = false; }
        ready_ = false;
        finished_ = true;
        return restored_;
    }
    bool write_line(std::string_view line) {
        if (!ready_ || line.size() >= max_output_line_bytes) { return false; }
        std::string pending(line);
        pending.push_back('\n');
        return write_payload(pending);
    }
    bool write_payload(std::string_view payload) {
        if (!ready_ || payload.size() > max_stdout_payload_bytes) { return false; }
        const auto deadline = std::chrono::steady_clock::now() + output_timeout;
        std::size_t offset = 0;
        while (offset < payload.size()) {
            if (std::chrono::steady_clock::now() >= deadline) { return false; }
            const auto written = ::write(STDOUT_FILENO, payload.data() + offset, payload.size() - offset);
            if (written > 0) { offset += static_cast<std::size_t>(written); continue; }
            if (written == 0) { return false; }
            if (errno == EINTR) { continue; }
            if (errno != EAGAIN && errno != EWOULDBLOCK) { return false; }
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (remaining <= 0ms) { return false; }
            pollfd descriptor{STDOUT_FILENO, POLLOUT, 0};
            const auto polled = ::poll(&descriptor, 1, static_cast<int>(remaining.count()));
            if (polled == -1 && errno == EINTR) { continue; }
            if (polled <= 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) { return false; }
        }
        return true;
    }
    bool ready_{false};
private:
    int flags_{-1};
    struct sigaction previous_pipe_{};
    bool flags_changed_{false}, pipe_changed_{false}, finished_{false}, restored_{true};
};

BoundedStdout::BoundedStdout() : impl_(std::make_unique<Impl>()) {}
BoundedStdout::~BoundedStdout() = default;
bool BoundedStdout::ready() const noexcept { return impl_->ready_; }
bool BoundedStdout::write_payload(std::string_view payload) { return impl_->write_payload(payload); }
bool BoundedStdout::write_line(std::string_view line) { return impl_->write_line(line); }
bool BoundedStdout::finish() noexcept { return impl_->finish(); }

}  // namespace sbk::edge::platform::linux
