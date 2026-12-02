#include <sbk_edge/platform/linux/runtime_sources.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include "update_file_support.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <poll.h>
#include <set>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/vfs.h>
#ifdef __GLIBC__
#include <gnu/libc-version.h>
#endif

namespace sbk::edge::platform::linux {
namespace {
using namespace update_file_detail;
constexpr std::size_t memory_input_limit = 16U * 1024U;
std::string_view trim(std::string_view value) {
    const auto begin = value.find_first_not_of(" \t\r");
    if (begin == value.npos) { return {}; }
    return value.substr(begin, value.find_last_not_of(" \t\r") - begin + 1);
}
std::string memory_text(Guard& guard, const Window& window) {
    guard.live(window);
    Fd fd(::open("/proc/meminfo", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    struct statfs type{};
    need(fd.get() >= 0 && !::fstatfs(fd.get(), &type) && type.f_type == PROC_SUPER_MAGIC, Error::io);
    std::string text; std::array<char, 4096> bytes{};
    for (;;) {
        guard.live(window);
        const auto count = ::read(fd.get(), bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR) { continue; }
        need(count >= 0, Error::io); if (!count) { break; }
        need(static_cast<std::size_t>(count) <= memory_input_limit - text.size(), Error::limit);
        text.append(bytes.data(), static_cast<std::size_t>(count));
    }
    return text;
}
struct Sample {
    LinuxSystemFacts facts;
    Fd executable;
    struct stat stamp{};
};
Sample measure(Guard& guard, const Window& window) {
    guard.live(window); const auto host = LinuxHostClock{}.sample();
    need(host && host->monotonic_before_ns >= 0 && host->monotonic_after_ns >= host->monotonic_before_ns &&
        host->monotonic_after_ns - host->monotonic_before_ns <= 5'000'000 && host->boottime_ns >= 0, Error::window_closed);
    const update::ClockPair actual{(host->monotonic_before_ns + (host->monotonic_after_ns - host->monotonic_before_ns) / 2) / 1'000'000,
        host->boottime_ns / 1'000'000};
    need(window.contains(actual), Error::window_closed);
    Sample result; auto& out = result.facts;
    out.boot = host->boot; out.time_namespace_device = host->namespace_device; out.time_namespace_inode = host->namespace_inode;
    struct stat mount{};
    need(!::stat("/proc/self/ns/mnt", &mount) && mount.st_ino != 0, Error::io);
    out.mount_namespace_device = mount.st_dev; out.mount_namespace_inode = mount.st_ino;
    struct stat pid_namespace{};
    need(!::stat("/proc/self/ns/pid", &pid_namespace) && pid_namespace.st_ino != 0, Error::io);
    out.pid_namespace_device = pid_namespace.st_dev; out.pid_namespace_inode = pid_namespace.st_ino;
    struct utsname kernel{}; need(!::uname(&kernel), Error::io);
    out.kernel_release = kernel.release; out.kernel_machine = kernel.machine;
    // Intentional kernel magic link, not a configurable filesystem pathname.
    result.executable = Fd(::open("/proc/self/exe", O_RDONLY | O_CLOEXEC));
    need(result.executable.get() >= 0 && !::fstat(result.executable.get(), &result.stamp), Error::io);
    out.executable = file_identity(result.stamp);
    std::array<unsigned char, sizeof(Elf64_Ehdr)> elf{}; std::size_t offset{};
    while (offset < elf.size()) {
        guard.live(window);
        const auto size = ::pread(result.executable.get(), elf.data() + offset, elf.size() - offset, static_cast<off_t>(offset));
        if (size < 0 && errno == EINTR) { continue; }
        need(size > 0, Error::io); offset += static_cast<std::size_t>(size);
    }
    need(elf[0] == 0x7f && elf[1] == 'E' && elf[2] == 'L' && elf[3] == 'F' && elf[EI_CLASS] == ELFCLASS64 &&
        elf[EI_DATA] == ELFDATA2LSB && elf[EI_VERSION] == EV_CURRENT, Error::io);
    out.elf_machine = static_cast<std::uint16_t>(elf[18] | (static_cast<unsigned>(elf[19]) << 8U));
#ifdef __GLIBC__
    const char* version = ::gnu_get_libc_version(); need(version != nullptr, Error::io);
    const auto length = ::strnlen(version, 64); need(length > 0 && length < 64, Error::io);
    const std::string_view value(version, length);
    need(std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || c == '.'; }), Error::io);
    out.libc = "glibc-" + std::string(value);
    if (out.elf_machine == EM_AARCH64) { out.abi = "aarch64-linux-gnu"; }
    else if (out.elf_machine == EM_X86_64) { out.abi = "x86_64-linux-gnu"; }
#endif
    const auto memory = parse_kernel_memory(memory_text(guard, window)); need(memory.has_value(), Error::io); out.memory = *memory;
    guard.live(window); return result;
}
bool same(const LinuxSystemFacts& a, const LinuxSystemFacts& b) {
    return a.boot == b.boot && a.time_namespace_device == b.time_namespace_device && a.time_namespace_inode == b.time_namespace_inode &&
        a.mount_namespace_device == b.mount_namespace_device && a.mount_namespace_inode == b.mount_namespace_inode &&
        a.pid_namespace_device == b.pid_namespace_device && a.pid_namespace_inode == b.pid_namespace_inode &&
        a.kernel_release == b.kernel_release && a.kernel_machine == b.kernel_machine && a.abi == b.abi && a.libc == b.libc &&
        a.elf_machine == b.elf_machine && a.executable == b.executable && a.memory.total_kib == b.memory.total_kib;
}
bool same_executable(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size && a.st_uid == b.st_uid && a.st_gid == b.st_gid &&
        a.st_mode == b.st_mode && a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
        a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
}
std::optional<KernelMemory> parse_kernel_memory(std::string_view text) noexcept {
    if (text.empty() || text.size() > memory_input_limit || text.find('\0') != text.npos) { return {}; }
    KernelMemory out; bool total = false, available = false;
    while (!text.empty()) {
        const auto newline = text.find('\n'); const auto line = text.substr(0, newline);
        text = newline == text.npos ? std::string_view{} : text.substr(newline + 1);
        const auto colon = line.find(':'); if (colon == line.npos) { continue; }
        const auto key = line.substr(0, colon); if (key != "MemTotal" && key != "MemAvailable") { continue; }
        auto value = trim(line.substr(colon + 1)); std::uint64_t kib{};
        if (value.empty()) { return {}; }
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), kib);
        if (parsed.ec != std::errc{} || trim(value.substr(static_cast<std::size_t>(parsed.ptr - value.data()))) != "kB") { return {}; }
        if (key == "MemTotal") { if (total || !kib) { return {}; } total = true; out.total_kib = kib; }
        else { if (available) { return {}; } available = true; out.available_kib = kib; }
    }
    return total && (!out.available_kib || *out.available_kib <= out.total_kib) ? std::optional(out) : std::nullopt;
}
struct ObservedLinuxSystem::Impl {
    Sample sample;
    mutable Guard guard;
    mutable Error fenced{Error::none};
    explicit Impl(const Window& window) : guard(window, 500) { sample = measure(guard, window); }
};
ObservedLinuxSystem::ObservedLinuxSystem(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
ObservedLinuxSystem::~ObservedLinuxSystem() = default;
const LinuxSystemFacts& ObservedLinuxSystem::facts() const noexcept { return impl_->sample.facts; }
std::int64_t ObservedLinuxSystem::valid_until_ms() const noexcept { return impl_->guard.expiry; }
Error ObservedLinuxSystem::check(const Window& window) const noexcept {
    auto& p = *impl_; if (p.fenced != Error::none) { return p.fenced; }
    try {
        const auto current = measure(p.guard, window); struct stat pinned{};
        need(!::fstat(p.sample.executable.get(), &pinned), Error::io);
        need(same(p.sample.facts, current.facts) && same_executable(p.sample.stamp, current.stamp) && same_executable(p.sample.stamp, pinned), Error::changed);
        p.guard.live(window); return Error::none;
    } catch (const Fault& f) { p.fenced = f.error; } catch (...) { p.fenced = Error::io; } return p.fenced;
}
LinuxSystemResult capture_linux_system(const Window& window) noexcept {
    try {
        auto p = std::make_unique<ObservedLinuxSystem::Impl>(window); p->guard.finish(window);
        auto view = std::shared_ptr<const ObservedLinuxSystem>(new ObservedLinuxSystem(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
std::optional<ProcessBirth> parse_process_birth(std::string_view text) noexcept {
    if (text.empty() || text.size() > 4096 || text.find('\0') != text.npos) { return {}; }
    const auto opening = text.find(" ("), closing = text.rfind(')');
    if (opening == text.npos || closing == text.npos || closing <= opening || closing + 2 >= text.size() || text[closing + 1] != ' ') { return {}; }
    ProcessBirth out; const auto first = std::from_chars(text.data(), text.data() + opening, out.pid);
    if (first.ec != std::errc{} || first.ptr != text.data() + opening || !out.pid || out.pid > 2147483647U) { return {}; }
    auto fields = text.substr(closing + 2);
    for (unsigned index = 0; index <= 19; ++index) {
        fields = trim(fields); const auto end = fields.find_first_of(" \t\r\n"); const auto token = fields.substr(0, end);
        if (token.empty()) { return {}; }
        if (index == 0 && (token.size() != 1 || std::string_view("RSDTtWPI").find(token[0]) == std::string_view::npos)) { return {}; }
        if (index == 19) {
            const auto value = std::from_chars(token.data(), token.data() + token.size(), out.start_ticks);
            if (value.ec != std::errc{} || value.ptr != token.data() + token.size() || !out.start_ticks) { return {}; }
            return out;
        }
        if (end == fields.npos) { return {}; } fields.remove_prefix(end + 1);
    }
    return {};
}
namespace {
ProcessBirth read_birth(std::uint32_t pid, Guard& guard, const Window& window) {
    guard.live(window); const auto path = "/proc/" + std::to_string(pid) + "/stat";
    Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)); struct statfs type{};
    need(fd.get() >= 0 && !::fstatfs(fd.get(), &type) && type.f_type == PROC_SUPER_MAGIC, Error::process_unavailable);
    std::string text; std::array<char, 1024> bytes{};
    for (;;) {
        guard.live(window); const auto size = ::read(fd.get(), bytes.data(), bytes.size());
        if (size < 0 && errno == EINTR) { continue; } need(size >= 0, Error::process_unavailable); if (!size) { break; }
        need(static_cast<std::size_t>(size) <= 4096 - text.size(), Error::limit); text.append(bytes.data(), static_cast<std::size_t>(size));
    }
    const auto identity = parse_process_birth(text); need(identity && identity->pid == pid, Error::process_unavailable); return *identity;
}
void live_pidfd(int descriptor, Guard& guard, const Window& window) {
    for (;;) {
        guard.live(window); pollfd process{descriptor, POLLIN, 0}; const auto result = ::poll(&process, 1, 0);
        if (result < 0 && errno == EINTR) { continue; }
        need(result == 0, Error::process_unavailable); return;
    }
}
}
struct LiveProcessSet::Impl {
    std::vector<ProcessBirth> births;
    std::vector<Fd> pins;
    mutable Guard guard;
    mutable Error fenced{Error::none};
    explicit Impl(const Window& window) : guard(window, 500) {}
};
LiveProcessSet::LiveProcessSet(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
LiveProcessSet::~LiveProcessSet() = default;
std::span<const ProcessBirth> LiveProcessSet::births() const noexcept { return impl_->births; }
std::int64_t LiveProcessSet::valid_until_ms() const noexcept { return impl_->guard.expiry; }
Error LiveProcessSet::check(const Window& window) const noexcept {
    auto& p = *impl_; if (p.fenced != Error::none) { return p.fenced; }
    try {
        for (std::size_t i = 0; i < p.births.size(); ++i) {
            live_pidfd(p.pins[i].get(), p.guard, window);
            need(read_birth(p.births[i].pid, p.guard, window) == p.births[i], Error::process_identity_mismatch);
            live_pidfd(p.pins[i].get(), p.guard, window);
        }
        p.guard.live(window); return Error::none;
    } catch (const Fault& f) { p.fenced = f.error; } catch (...) { p.fenced = Error::io; } return p.fenced;
}
ProcessSetResult pin_live_processes(std::span<const ProcessBirth> births, const Window& window) noexcept {
    try {
        need(!births.empty() && births.size() <= 9, Error::invalid_policy);
        auto p = std::make_unique<LiveProcessSet::Impl>(window); std::set<std::uint32_t> unique;
        for (const auto& birth : births) {
            need(birth.pid > 0 && birth.pid <= 2147483647U && birth.start_ticks > 0 && unique.insert(birth.pid).second, Error::invalid_policy);
            need(read_birth(birth.pid, p->guard, window) == birth, Error::process_identity_mismatch);
#ifdef SYS_pidfd_open
            Fd fd(static_cast<int>(::syscall(SYS_pidfd_open, birth.pid, 0)));
#else
            Fd fd;
#endif
            need(fd.get() >= 0, Error::process_unavailable); live_pidfd(fd.get(), p->guard, window);
            need(read_birth(birth.pid, p->guard, window) == birth, Error::process_identity_mismatch);
            p->births.push_back(birth); p->pins.push_back(std::move(fd));
        }
        p->guard.finish(window);
        auto view = std::shared_ptr<const LiveProcessSet>(new LiveProcessSet(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const Fault& f) { return {f.error, {}}; }
      catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
}  // namespace sbk::edge::platform::linux
