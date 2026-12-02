#include <sbk_edge/platform/linux/time_source.hpp>
#include <array>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <linux/rtc.h>
#include <poll.h>
#include <spawn.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/timex.h>
#include <sys/wait.h>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
using Clock = std::chrono::steady_clock;
struct Fd { int value{-1}; ~Fd() { if (value >= 0) { ::close(value); } } };
struct Child {
    pid_t value;
    ~Child() {
        if (value <= 0) { return; }
        (void)::kill(value, SIGKILL);
        int status{};
        while (::waitpid(value, &status, 0) < 0 && errno == EINTR) {}
    }
};
std::optional<std::int64_t> clock_ms(clockid_t id) {
    timespec value{};
    if (::clock_gettime(id, &value) || value.tv_sec < 0 || value.tv_sec > INT64_MAX / 1000 - 1000 || value.tv_nsec < 0 || value.tv_nsec >= 1000000000) { return {}; }
    return static_cast<std::int64_t>(value.tv_sec) * 1000 + value.tv_nsec / 1000000;
}
std::optional<std::string> tracking(const TimeSourceConfig& config) {
    struct stat info{};
    if (!config.chronyc.is_absolute() || config.chronyc != config.chronyc.lexically_normal() ||
        ::lstat(config.chronyc.c_str(), &info) || !S_ISREG(info.st_mode) || (info.st_mode & 0022U) ||
        (info.st_uid != 0 && info.st_uid != ::geteuid())) { return {}; }
    int pipe[2];
    if (::pipe2(pipe, O_CLOEXEC)) { return {}; }
    Fd input{pipe[0]}, output{pipe[1]}, null{::open("/dev/null", O_RDWR | O_CLOEXEC)};
    if (null.value < 0 || ::fcntl(input.value, F_SETFL, O_NONBLOCK)) { return {}; }
    posix_spawn_file_actions_t files;
    if (::posix_spawn_file_actions_init(&files)) { return {}; }
    struct Files { posix_spawn_file_actions_t* value; ~Files() { ::posix_spawn_file_actions_destroy(value); } } cleanup{&files};
    if (::posix_spawn_file_actions_adddup2(&files, output.value, STDOUT_FILENO) ||
        ::posix_spawn_file_actions_adddup2(&files, null.value, STDIN_FILENO) ||
        ::posix_spawn_file_actions_adddup2(&files, null.value, STDERR_FILENO)) { return {}; }
    auto program = config.chronyc.string(), port = std::to_string(config.monitor_port);
    std::array<char*, 10> arguments{program.data(), const_cast<char*>("-n"), const_cast<char*>("-c"),
        const_cast<char*>("-h"), const_cast<char*>("127.0.0.1"), const_cast<char*>("-p"), port.data(),
        const_cast<char*>("tracking"), nullptr, nullptr};
    std::array<char*, 3> environment{const_cast<char*>("LC_ALL=C"), const_cast<char*>("PATH=/usr/bin:/bin"), nullptr};
    pid_t child{};
    posix_spawnattr_t attributes;
    if (::posix_spawnattr_init(&attributes)) { return {}; }
    struct Attributes { posix_spawnattr_t* value; ~Attributes() { ::posix_spawnattr_destroy(value); } } attr_cleanup{&attributes};
    sigset_t mask, defaults;
    ::sigemptyset(&mask); ::sigemptyset(&defaults);
    ::sigaddset(&defaults, SIGINT); ::sigaddset(&defaults, SIGTERM); ::sigaddset(&defaults, SIGPIPE);
    if (::posix_spawnattr_setsigmask(&attributes, &mask) || ::posix_spawnattr_setsigdefault(&attributes, &defaults) ||
        ::posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF) ||
        ::posix_spawn(&child, program.c_str(), &files, &attributes, arguments.data(), environment.data())) { return {}; }
    Child reap{child};
    ::close(output.value); output.value = -1;
    const auto deadline = Clock::now() + std::chrono::milliseconds(300);
    std::string bytes;
    bool closed = false;
    int status{};
    for (;;) {
        std::array<char, 512> buffer{};
        const auto count = ::read(input.value, buffer.data(), buffer.size());
        if (count > 0) { bytes.append(buffer.data(), static_cast<std::size_t>(count)); }
        else if (count == 0) { closed = true; }
        else if (errno != EAGAIN && errno != EINTR) { break; }
        const auto reaped = ::waitpid(child, &status, WNOHANG);
        if (reaped == child) {
            reap.value = -1;
            // Drain the bounded final stdout after exit.
            while (!closed && bytes.size() <= 2048) {
                const auto remaining = ::read(input.value, buffer.data(), buffer.size());
                if (remaining <= 0) { break; }
                bytes.append(buffer.data(), static_cast<std::size_t>(remaining));
            }
            return WIFEXITED(status) && WEXITSTATUS(status) == 0 && bytes.size() <= 2048 ? std::optional{bytes} : std::nullopt;
        }
        if (reaped < 0 && errno != EINTR) { reap.value = -1; return {}; }
        if (bytes.size() > 2048 || Clock::now() >= deadline) { break; }
        pollfd ready{input.value, POLLIN, 0}; (void)::poll(&ready, 1, 10);
    }
    return {};
}
}
time::Observation LinuxTimeSource::sample() const {
    time::Observation sample;
    if (const auto text = tracking(config_)) { sample.ntp = time::parse_chrony_tracking(*text); }
    timex state{};
    const auto code = ::adjtimex(&state); // modes == 0: query only.
    sample.kernel_synchronized = code >= 0 && code < TIME_ERROR && !(state.status & (STA_UNSYNC | STA_CLOCKERR));
    if (!config_.rtc.empty() && config_.rtc.is_absolute()) {
        Fd rtc{::open(config_.rtc.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW)};
        struct stat info{}; rtc_time value{}; unsigned voltage{};
        if (rtc.value >= 0 && !::fstat(rtc.value, &info) && S_ISCHR(info.st_mode) && !::ioctl(rtc.value, RTC_RD_TIME, &value) &&
            value.tm_year >= 100 && value.tm_year < 200 && value.tm_mon >= 0 && value.tm_mon < 12) {
            const auto year = std::chrono::year{value.tm_year + 1900};
            const auto date = std::chrono::year_month_day{year, std::chrono::month{static_cast<unsigned>(value.tm_mon + 1)},
                std::chrono::day{static_cast<unsigned>(value.tm_mday)}};
            if (value.tm_year >= 100 && value.tm_year < 200 && date.ok() && value.tm_hour >= 0 && value.tm_hour < 24 &&
                value.tm_min >= 0 && value.tm_min < 60 && value.tm_sec >= 0 && value.tm_sec < 60) {
                sample.rtc_utc_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::sys_days{date}.time_since_epoch()).count() +
                    static_cast<std::int64_t>(value.tm_hour * 3600 + value.tm_min * 60 + value.tm_sec) * 1000;
                sample.rtc_voltage_ok = ::ioctl(rtc.value, RTC_VL_READ, &voltage) == 0 && voltage == 0;
            }
        }
    }
    const auto before = clock_ms(CLOCK_MONOTONIC), boot = clock_ms(CLOCK_BOOTTIME), utc = clock_ms(CLOCK_REALTIME), after = clock_ms(CLOCK_MONOTONIC);
    if (before && boot && utc && after && *after >= *before && *after - *before <= 5) {
        sample.monotonic_ms = *after; sample.boottime_ms = *boot; sample.utc_ms = *utc; sample.clock_ok = true;
    }
    return sample;
}
}  // namespace sbk::edge::platform::linux
