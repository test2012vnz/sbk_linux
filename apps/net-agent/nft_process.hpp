#pragma once

#include <sbk_edge/net_agent/network_apply.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace sbk::edge::net_agent::nft {
using namespace std::chrono_literals;
inline constexpr std::size_t batch_bytes = 64U * 1024U;
inline constexpr std::size_t output_bytes = 256U * 1024U;
inline constexpr std::size_t stderr_bytes = 4U * 1024U;

class Fd {
public:
    explicit Fd(int value = -1) : value_(value) {}
    ~Fd() { close(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const noexcept { return value_; }
    void close() noexcept { if (value_ >= 0) { ::close(std::exchange(value_, -1)); } }
private:
    int value_;
};

inline bool write_bytes(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        auto n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) { continue; }
        if (n <= 0) { return false; }
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

class NftProcess {
public:
    NftProcess(std::filesystem::path binary, const std::filesystem::path& library_directory, std::chrono::milliseconds budget,
               std::string read_table = {})
        : binary_(std::move(binary)), library_environment_("LD_LIBRARY_PATH=" + library_directory.string()),
          budget_(budget), read_table_(std::move(read_table)) {}

    NftProcess(const NftProcess&) = delete;
    NftProcess& operator=(const NftProcess&) = delete;
    ~NftProcess() { (void)reap(); }

    std::optional<std::string> run(bool write, std::string_view input, const OperationWindow& window,
                                   std::size_t output_limit = output_bytes) {
        if (input.size() > batch_bytes || !window.live() || !reap()) { return {}; }
        const auto deadline = std::min(window.deadline, Clock::now() + budget_);
        const auto alive = [&] { return window.live() && Clock::now() < deadline; };
        const Fd data(::memfd_create("sbk-nft", MFD_CLOEXEC | MFD_ALLOW_SEALING));
        if (data.get() < 0 || !write_bytes(data.get(), input) || ::lseek(data.get(), 0, SEEK_SET) < 0 ||
            ::fcntl(data.get(), F_ADD_SEALS, F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE) < 0) { return {}; }
        std::array<int, 2> out{}, err{};
        if (::pipe2(out.data(), O_CLOEXEC) != 0) { return {}; }
        Fd out_read(out[0]), out_write(out[1]);
        if (::pipe2(err.data(), O_CLOEXEC) != 0) { return {}; }
        Fd err_read(err[0]), err_write(err[1]);
        if (::fcntl(out_read.get(), F_SETFL, O_NONBLOCK) < 0 || ::fcntl(err_read.get(), F_SETFL, O_NONBLOCK) < 0 ||
            !alive() || !spawn(write, data.get(), out_write.get(), err_write.get())) { return {}; }
        out_write.close();
        err_write.close();
        std::string output;
        std::size_t errors{};
        try {
            while (alive()) {
                if (!drain(out_read, output, errors, false, output_limit) ||
                    !drain(err_read, output, errors, true, output_limit)) { break; }
                if (reap() && out_read.get() < 0 && err_read.get() < 0) {
                    return status_ == 0 && alive() ? std::optional{std::move(output)} : std::nullopt;
                }
                const auto pending = std::max(0ms, std::min(10ms, std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now())));
                std::array<pollfd, 2> wait{{{out_read.get(), POLLIN, 0}, {err_read.get(), POLLIN, 0}}};
                if (::poll(wait.data(), wait.size(), static_cast<int>(pending.count())) < 0 && errno != EINTR) { break; }
            }
        } catch (...) {
            cancel();
            throw;
        }
        cancel();
        return {};
    }

private:
    bool spawn(bool write, int input, int output, int error) {
        // The fixture provides trusted absolute executable and optional absolute library directory.
        std::array write_args{const_cast<char*>(binary_.c_str()), const_cast<char*>("-f"), const_cast<char*>("-"),
                              static_cast<char*>(nullptr)};
        std::array read_args{const_cast<char*>(binary_.c_str()), const_cast<char*>("-j"), const_cast<char*>("-s"),
            const_cast<char*>("-n"), const_cast<char*>("list"), const_cast<char*>("ruleset"), static_cast<char*>(nullptr)};
        std::array table_args{const_cast<char*>(binary_.c_str()), const_cast<char*>("-j"), const_cast<char*>("-s"),
            const_cast<char*>("-n"), const_cast<char*>("list"), const_cast<char*>("table"), const_cast<char*>("inet"),
            read_table_.data(), static_cast<char*>(nullptr)};
        auto* argv = write ? write_args.data() : (read_table_.empty() ? read_args.data() : table_args.data());
        std::array env{const_cast<char*>("LC_ALL=C"), library_environment_.size() > std::string_view("LD_LIBRARY_PATH=").size()
            ? library_environment_.data() : nullptr, static_cast<char*>(nullptr)};
        posix_spawn_file_actions_t actions;
        if (::posix_spawn_file_actions_init(&actions) != 0) { return false; }
        const bool valid = input > 2 && output > 2 && error > 2 &&
            ::posix_spawn_file_actions_adddup2(&actions, input, STDIN_FILENO) == 0 &&
            ::posix_spawn_file_actions_adddup2(&actions, output, STDOUT_FILENO) == 0 &&
            ::posix_spawn_file_actions_adddup2(&actions, error, STDERR_FILENO) == 0 &&
            ::posix_spawn_file_actions_addclosefrom_np(&actions, 3) == 0;
        const bool spawned = valid && ::posix_spawn(&pid_, binary_.c_str(), &actions, nullptr,
                                                   argv, env.data()) == 0;
        ::posix_spawn_file_actions_destroy(&actions);
        if (!spawned) { pid_ = -1; }
        return spawned;
    }

    bool reap() noexcept {
        if (pid_ < 0) { return true; }
        const auto n = ::waitpid(pid_, &status_, WNOHANG);
        if (n == 0 || (n < 0 && errno == EINTR)) { return false; }
        pid_ = -1;
        if (n < 0) { status_ = -1; }
        return true;
    }

    void cancel() noexcept {
        if (reap()) { return; }
        (void)::kill(pid_, SIGKILL);
        const auto deadline = Clock::now() + 25ms;
        while (!reap() && Clock::now() < deadline) { std::this_thread::sleep_for(1ms); }
    }

    static bool drain(Fd& fd, std::string& output, std::size_t& errors, bool error, std::size_t output_limit) {
        if (fd.get() < 0) { return true; }
        std::array<char, 4096> buffer{};
        for (int i = 0; i < 8; ++i) {
            const auto n = ::read(fd.get(), buffer.data(), buffer.size());
            if (n == 0) { fd.close(); return true; }
            if (n < 0) { return errno == EAGAIN || errno == EINTR; }
            const auto bytes = static_cast<std::size_t>(n);
            if (error) {
                errors += bytes;
                if (errors > stderr_bytes) { return false; }
            } else {
                if (bytes > output_limit - output.size()) { return false; }
                output.append(buffer.data(), bytes);
            }
        }
        return true;
    }

    std::filesystem::path binary_;
    std::string library_environment_;
    std::chrono::milliseconds budget_;
    std::string read_table_;
    pid_t pid_{-1};
    int status_{};
};

}  // namespace sbk::edge::net_agent::nft
