#pragma once
#include <sbk_edge/platform/linux/release_files.hpp>
#include <algorithm>
#include <chrono>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace sbk::edge::platform::linux::update_file_detail {
using Error = ReleaseFilesError;
using Window = update::UpdateWindow;
using Clock = std::chrono::steady_clock;
struct Fault { Error error; };
inline void need(bool value, Error error) { if (!value) { throw Fault{error}; } }
inline ExecutableFileIdentity file_identity(const struct stat& stamp) {
    return {stamp.st_dev, stamp.st_ino, static_cast<std::uint64_t>(stamp.st_size), stamp.st_uid, stamp.st_gid,
        stamp.st_mode, static_cast<std::uint32_t>(stamp.st_nlink), stamp.st_mtim.tv_sec, stamp.st_ctim.tv_sec,
        static_cast<std::uint32_t>(stamp.st_mtim.tv_nsec), static_cast<std::uint32_t>(stamp.st_ctim.tv_nsec)};
}
class Fd {
public:
    explicit Fd(int value = -1) : value_(value) {}
    ~Fd() { if (value_ >= 0) { (void)::close(value_); } }
    Fd(const Fd&) = delete; Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(std::exchange(other.value_, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { if (value_ >= 0) { (void)::close(value_); } value_ = std::exchange(other.value_, -1); } return *this;
    }
    int get() const noexcept { return value_; }
private:
    int value_;
};
struct Guard {
    const update::UpdateClock* clock;
    update::ClockPair issued, previous;
    std::int64_t deadline, suspend;
    std::stop_token stop;
    Clock::time_point wall_end;
    std::int64_t expiry;
    explicit Guard(const Window& window, std::int64_t wall_ms) : clock(&window.clock), issued(window.issued), previous(window.issued),
        deadline(window.deadline_ms), suspend(window.suspend_ms), stop(window.stop), wall_end(Clock::now() + std::chrono::milliseconds(wall_ms)), expiry(window.deadline_ms) {
        live(window);
    }
    void live(const Window& window) {
        need(&window.clock == clock && Clock::now() < wall_end && !stop.stop_requested(), Error::window_closed);
        const auto sampled = window.sample();
        need(sampled && Window{*clock, issued, deadline, suspend, stop}.contains(*sampled) &&
            Window{*clock, previous, deadline, suspend, stop}.contains(*sampled) && sampled->monotonic_ms < expiry &&
            Clock::now() < wall_end, Error::window_closed);
        previous = *sampled;
    }
    void finish(const Window& window) {
        live(window);
        need(previous.monotonic_ms <= std::numeric_limits<std::int64_t>::max() - 500, Error::window_closed);
        expiry = std::min(deadline, previous.monotonic_ms + 500);
        live(window);
    }
};
}  // namespace sbk::edge::platform::linux::update_file_detail
