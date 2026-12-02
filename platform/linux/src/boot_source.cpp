#include <sbk_edge/platform/linux/boot_source.hpp>
#include "update_file_support.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <filesystem>
#include <fcntl.h>
#include <linux/magic.h>
#include <mtd/mtd-user.h>
#include <new>
#include <set>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <utility>

namespace sbk::edge::platform::linux {
namespace {
using namespace update_file_detail;
constexpr std::size_t environment_limit = 256U * 1024U;
bool slot_id(std::string_view text) {
    return !text.empty() && text.size() <= 16 && text.front() >= 'A' && text.front() <= 'Z' &&
        std::all_of(text.begin(), text.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; });
}
bool token(std::string_view text, std::size_t maximum) {
    return !text.empty() && text.size() <= maximum && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}
bool canonical_slot_id(std::string_view text) {
    return token(text, 64) && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    }) && ((text.front() >= 'a' && text.front() <= 'z') || (text.front() >= '0' && text.front() <= '9'));
}
std::uint32_t crc32(std::string_view data) {
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> result{};
        for (std::uint32_t i = 0; i < result.size(); ++i) {
            auto value = i;
            for (unsigned bit = 0; bit < 8; ++bit) { value = (value >> 1U) ^ ((value & 1U) ? 0xedb88320U : 0U); }
            result[i] = value;
        }
        return result;
    }();
    std::uint32_t value = 0xffffffffU;
    for (char raw : data) { const auto byte = static_cast<unsigned char>(raw); value = (value >> 8U) ^ table[(value ^ byte) & 0xffU]; }
    return value ^ 0xffffffffU;
}
std::string_view trim(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n"); if (begin == text.npos) { return {}; }
    return text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}
std::uint64_t decimal(std::string_view text) {
    std::uint64_t value{}; text = trim(text);
    need(!text.empty(), Error::invalid_document);
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    need(!text.empty() && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(), Error::invalid_document); return value;
}
std::string kernel_text(const std::filesystem::path& path, std::size_t limit, long magic, Guard& guard, const Window& window) {
    guard.live(window); Fd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)); struct statfs fs{};
    need(fd.get() >= 0 && !::fstatfs(fd.get(), &fs) && fs.f_type == magic, Error::io);
    std::string text; std::array<char, 512> block{};
    for (;;) {
        guard.live(window); const auto count = ::read(fd.get(), block.data(), block.size());
        if (count < 0 && errno == EINTR) { continue; }
        need(count >= 0, Error::io); if (!count) { break; }
        need(static_cast<std::size_t>(count) <= limit - text.size(), Error::limit); text.append(block.data(), static_cast<std::size_t>(count));
    }
    need(text.find('\0') == text.npos, Error::invalid_document); return text;
}
std::pair<std::uint32_t, std::uint32_t> device_numbers(std::string_view text) {
    text = trim(text); const auto colon = text.find(':'); need(colon != text.npos, Error::invalid_document);
    const auto first = decimal(text.substr(0, colon)), second = decimal(text.substr(colon + 1));
    need(first <= 0xfffff && second <= 0xfffff, Error::limit);
    return {static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(second)};
}
struct Measurement { LinuxBootFacts facts; update::Digest environment{}; std::string device; };
std::string read_environment(int descriptor, const NorBootPolicy& policy, Guard& guard, const Window& window) {
    struct mtd_info_user info{}; guard.live(window);
    need(!::ioctl(descriptor, MEMGETINFO, &info) && info.type == MTD_NORFLASH && info.size == policy.mtd_bytes &&
        info.erasesize == policy.erase_bytes && info.writesize == 1, Error::startup_mismatch);
    std::string bytes(policy.environment_bytes, '\0'); std::size_t offset{};
    while (offset < bytes.size()) {
        guard.live(window);
        const auto count = ::pread(descriptor, bytes.data() + offset, bytes.size() - offset, static_cast<off_t>(policy.environment_offset + offset));
        if (count < 0 && errno == EINTR) { continue; }
        need(count > 0, Error::io); offset += static_cast<std::size_t>(count);
    }
    guard.live(window); return bytes;
}
Measurement measure(const NorBootPolicy& policy, int descriptor, const std::string& device, Guard& guard, const Window& window) {
    Measurement out; auto& facts = out.facts; facts.sampled_ms = guard.previous.monotonic_ms; out.device = device;
    const auto cmdline = kernel_text("/proc/cmdline", 8192, PROC_SUPER_MAGIC, guard, window);
    std::string_view rest = cmdline;
    while (!rest.empty()) {
        rest = trim(rest); const auto end = rest.find_first_of(" \t\r\n"); const auto word = rest.substr(0, end);
        if (word.starts_with("rauc.slot=")) {
            need(facts.current_bootname.empty(), Error::startup_mismatch); facts.current_bootname = word.substr(10);
        }
        rest = end == rest.npos ? std::string_view{} : rest.substr(end + 1);
    }
    const auto selected = std::find_if(policy.slots.begin(), policy.slots.end(), [&](const auto& slot) { return slot.bootname == facts.current_bootname; });
    need(selected != policy.slots.end(), Error::startup_mismatch);
    facts.current_slot = selected->id;
    struct stat root{}; need(!::stat("/", &root), Error::io);
    facts.root_major = ::major(root.st_dev); facts.root_minor = ::minor(root.st_dev);
    const auto block = std::filesystem::path("/sys/dev/block") / (std::to_string(facts.root_major) + ":" + std::to_string(facts.root_minor));
    std::error_code ec; const auto direct = block / "serial";
    const auto serial = std::filesystem::exists(direct, ec) ? direct : block / "device/serial"; need(!ec, Error::io);
    const auto serial_text = kernel_text(serial, 128, SYSFS_MAGIC, guard, window); facts.root_serial = trim(serial_text);
    need(facts.root_serial == selected->serial, Error::startup_mismatch);
    const auto sysfs = std::filesystem::path("/sys/class/mtd") / device;
    const auto name = kernel_text(sysfs / "name", 128, SYSFS_MAGIC, guard, window);
    need(trim(name) == policy.mtd_name && trim(kernel_text(sysfs / "type", 32, SYSFS_MAGIC, guard, window)) == "nor" &&
        decimal(kernel_text(sysfs / "size", 32, SYSFS_MAGIC, guard, window)) == policy.mtd_bytes &&
        decimal(kernel_text(sysfs / "erasesize", 32, SYSFS_MAGIC, guard, window)) == policy.erase_bytes, Error::startup_mismatch);
    const auto dev = device_numbers(kernel_text(sysfs / "dev", 32, SYSFS_MAGIC, guard, window));
    struct stat stamp{}, current{};
    need(!::fstat(descriptor, &stamp) && !::lstat(("/dev/" + device).c_str(), &current) && S_ISCHR(stamp.st_mode) &&
        stamp.st_uid == 0 && !(stamp.st_mode & 0022) && stamp.st_nlink == 1 && stamp.st_rdev == current.st_rdev && stamp.st_ino == current.st_ino &&
        stamp.st_dev == current.st_dev && ::major(stamp.st_rdev) == dev.first && ::minor(stamp.st_rdev) == dev.second, Error::unsafe);
    facts.mtd_major = dev.first; facts.mtd_minor = dev.second; facts.mtd_name = policy.mtd_name;
    facts.mtd_bytes = policy.mtd_bytes; facts.erase_bytes = policy.erase_bytes; facts.environment_bytes = policy.environment_bytes; facts.environment_offset = policy.environment_offset;
    const auto bytes = read_environment(descriptor, policy, guard, window);
    std::vector<std::string> slots; for (const auto& slot : policy.slots) { slots.push_back(slot.bootname); }
    const auto variables = parse_uboot_environment(bytes, slots, policy.maximum_attempts); need(variables.has_value(), Error::invalid_document);
    facts.order = variables->order; facts.attempts = variables->attempts;
    unsigned size{}; need(::EVP_Digest(bytes.data(), bytes.size(), out.environment.data(), &size, ::EVP_sha256(), nullptr) == 1 && size == out.environment.size(), Error::io);
    guard.live(window); return out;
}
}
std::optional<UBootVariables> parse_uboot_environment(std::string_view bytes, std::span<const std::string> slots, std::uint32_t maximum) noexcept {
    try {
        if (bytes.size() < 128 || bytes.size() > environment_limit || !std::has_single_bit(bytes.size()) || slots.empty() || slots.size() > 8 || !maximum || maximum > 255) { return {}; }
        std::set<std::string_view> expected;
        for (const auto& slot : slots) { if (!slot_id(slot) || !expected.insert(slot).second) { return {}; } }
        std::uint32_t stored{}; for (unsigned i = 0; i < 4; ++i) { stored |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << (8U * i); }
        const auto body = bytes.substr(4); if (stored != crc32(body)) { return {}; }
        const auto end = body.find(std::string_view("\0\0", 2));
        if (end == body.npos || std::any_of(body.begin() + static_cast<std::ptrdiff_t>(end + 2), body.end(), [](char c) { return c != '\0'; })) { return {}; }
        auto rest = body.substr(0, end); std::set<std::string_view> keys; std::string_view order; bool have_order = false;
        std::vector<BootAttempt> attempts;
        while (!rest.empty()) {
            const auto next = rest.find('\0'); const auto entry = rest.substr(0, next); const auto equal = entry.find('=');
            if (equal == entry.npos || !equal || equal > 64 || entry.size() - equal - 1 > 4096 || keys.size() >= 512 || !keys.insert(entry.substr(0, equal)).second) { return {}; }
            const auto key = entry.substr(0, equal), value = entry.substr(equal + 1);
            if (key == "BOOT_ORDER") { order = value; have_order = true; }
            for (const auto& slot : slots) {
                if (key == "BOOT_" + slot + "_LEFT") {
                    std::uint32_t count{}; const auto parsed = std::from_chars(value.data(), value.data() + value.size(), count, 16);
                    if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || count > maximum) { return {}; }
                    attempts.push_back({slot, count});
                }
            }
            rest = next == rest.npos ? std::string_view{} : rest.substr(next + 1);
        }
        if (!have_order || attempts.size() != slots.size()) { return {}; }
        UBootVariables result; std::set<std::string_view> seen;
        for (const auto& slot : slots) {
            const auto found = std::find_if(attempts.begin(), attempts.end(), [&](const auto& value) { return value.bootname == slot; });
            result.attempts.push_back(*found);
        }
        while (!order.empty()) {
            const auto space = order.find(' '); const auto slot = order.substr(0, space);
            if (!expected.contains(slot) || !seen.insert(slot).second) { return {}; }
            result.order.emplace_back(slot); order = space == order.npos ? std::string_view{} : order.substr(space + 1);
            if (space != std::string_view::npos && order.empty()) { return {}; }
        }
        return result;
    } catch (...) { return {}; }
}
bool valid_nor_boot_policy(const NorBootPolicy& policy) noexcept {
    if (!token(policy.mtd_name, 64) || !policy.mtd_bytes || !std::has_single_bit(policy.erase_bytes) ||
        policy.environment_bytes < 128 || policy.environment_bytes > environment_limit || !std::has_single_bit(policy.environment_bytes) ||
        policy.environment_bytes > policy.erase_bytes || policy.mtd_bytes % policy.erase_bytes || policy.environment_offset % policy.erase_bytes ||
        policy.environment_offset >= policy.mtd_bytes || policy.environment_bytes > policy.mtd_bytes - policy.environment_offset ||
        !policy.maximum_attempts || policy.maximum_attempts > 255 || policy.slots.empty() || policy.slots.size() > 8) { return false; }
    for (std::size_t i = 0; i < policy.slots.size(); ++i) {
        if (!canonical_slot_id(policy.slots[i].id) || !slot_id(policy.slots[i].bootname) || !token(policy.slots[i].serial, 128)) { return false; }
        for (std::size_t j = 0; j < i; ++j) {
            if (policy.slots[j].id == policy.slots[i].id || policy.slots[j].bootname == policy.slots[i].bootname || policy.slots[j].serial == policy.slots[i].serial) { return false; }
        }
    }
    return true;
}
struct ObservedLinuxBoot::Impl {
    NorBootPolicy policy;
    std::shared_ptr<const ObservedLinuxSystem> system;
    Fd descriptor;
    Measurement sample;
    mutable Guard guard;
    mutable Error fenced{Error::none};
    Impl(NorBootPolicy value, const Window& window) : policy(std::move(value)), guard(window, 500) {
        auto actual = capture_linux_system(window); need(actual.system != nullptr, actual.error == Error::none ? Error::io : actual.error); system = std::move(actual.system);
        const std::filesystem::path root("/sys/class/mtd"); std::error_code ec; std::string device; std::size_t count{};
        std::filesystem::directory_iterator iterator(root, ec); need(!ec, Error::io);
        for (const auto& entry : iterator) {
            guard.live(window); need(++count <= 128, Error::limit); const auto name = entry.path().filename().string();
            if (!name.starts_with("mtd") || name.size() <= 3 || !std::all_of(name.begin() + 3, name.end(), [](char c) { return c >= '0' && c <= '9'; })) { continue; }
            const auto label = kernel_text(entry.path() / "name", 128, SYSFS_MAGIC, guard, window);
            if (trim(label) == policy.mtd_name) { need(device.empty(), Error::startup_mismatch); device = name; }
        }
        need(!device.empty(), Error::io); descriptor = Fd(::open(("/dev/" + device).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        need(descriptor.get() >= 0, Error::io); sample = measure(policy, descriptor.get(), device, guard, window); sample.facts.boot = system->facts().boot;
        need(system->check(window) == Error::none, Error::changed); guard.finish(window);
    }
};
ObservedLinuxBoot::ObservedLinuxBoot(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ObservedLinuxBoot::~ObservedLinuxBoot() = default;
const LinuxBootFacts& ObservedLinuxBoot::facts() const noexcept { return impl_->sample.facts; }
std::int64_t ObservedLinuxBoot::valid_until_ms() const noexcept { return std::min(impl_->guard.expiry, impl_->system->valid_until_ms()); }
ReleaseFilesError ObservedLinuxBoot::check(const update::UpdateWindow& window) const noexcept {
    auto& value = *impl_; if (value.fenced != Error::none) { return value.fenced; }
    try {
        value.guard.live(window); need(value.system->check(window) == Error::none, Error::changed);
        const auto current = measure(value.policy, value.descriptor.get(), value.sample.device, value.guard, window);
        const auto& old = value.sample.facts; const auto& now = current.facts;
        need(current.environment == value.sample.environment && now.current_slot == old.current_slot && now.current_bootname == old.current_bootname && now.root_serial == old.root_serial &&
            now.root_major == old.root_major && now.root_minor == old.root_minor && now.mtd_major == old.mtd_major && now.mtd_minor == old.mtd_minor, Error::changed);
        value.guard.live(window); return Error::none;
    } catch (const Fault& fault) { value.fenced = fault.error; } catch (...) { value.fenced = Error::io; }
    return value.fenced;
}
LinuxBootResult capture_linux_nor_boot(const NorBootPolicy& policy, const update::UpdateWindow& window) noexcept {
    try {
        if (!valid_nor_boot_policy(policy)) { return {Error::invalid_policy, {}}; }
        auto impl = std::make_unique<ObservedLinuxBoot::Impl>(policy, window);
        auto result = std::shared_ptr<const ObservedLinuxBoot>(new ObservedLinuxBoot(std::move(impl)));
        const auto checked = result->check(window); if (checked != Error::none) { return {checked, {}}; }
        return {Error::none, std::move(result)};
    } catch (const Fault& fault) { return {fault.error, {}}; } catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::io, {}}; }
}
}  // namespace sbk::edge::platform::linux
