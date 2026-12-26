#include <sbk_edge/platform/linux/boot_source.hpp>
#include "emmc_slot_image.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <filesystem>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <mtd/mtd-user.h>
#include <new>
#include <set>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <sys/statvfs.h>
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

struct EmmcDisk {
    std::filesystem::path sysfs;
    std::string name;
    std::string cid;
    ConfigBranchSlotDevice root;
};

EmmcDisk emmc_disk(Guard& guard, const Window& window) {
    struct stat root{};
    struct statfs root_fs{};
    struct statvfs mount{};
    guard.live(window);
    need(!::stat("/", &root) && !::statfs("/", &root_fs) && !::statvfs("/", &mount), Error::io);
    need(root_fs.f_type == SQUASHFS_MAGIC && (mount.f_flag & ST_RDONLY) != 0, Error::startup_mismatch);
    const ConfigBranchSlotDevice root_device{::major(root.st_dev), ::minor(root.st_dev)};
    const auto root_link = std::filesystem::path("/sys/dev/block") /
        (std::to_string(root_device.major) + ":" + std::to_string(root_device.minor));
    std::error_code ec;
    const auto root_node = std::filesystem::canonical(root_link, ec);
    need(!ec, Error::startup_mismatch);
    const auto parent = root_node.parent_path();
    auto name = parent.filename().string();
    const auto unit = std::string_view(name).substr(std::min<std::size_t>(name.size(), 6));
    need(name.starts_with("mmcblk") && !unit.empty() && unit.size() <= 5 &&
        std::all_of(unit.begin(), unit.end(), [](char ch) { return ch >= '0' && ch <= '9'; }), Error::startup_mismatch);
    need(trim(kernel_text(parent / "device/type", 40, SYSFS_MAGIC, guard, window)) == "MMC", Error::startup_mismatch);
    auto cid = std::string(trim(kernel_text(parent / "device/cid", 64, SYSFS_MAGIC, guard, window)));
    need(cid.size() == 32 && std::all_of(cid.begin(), cid.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    }), Error::startup_mismatch);
    return {parent, std::move(name), std::move(cid), root_device};
}

std::string partition_name(const EmmcDisk& disk, const EmmcBootPartition& part) {
    return disk.name + 'p' + std::to_string(part.number);
}

ConfigBranchSlotDevice emmc_partition(const EmmcDisk& disk, const EmmcBootPartition& part,
                                       Guard& guard, const Window& window) {
    const auto name = partition_name(disk, part);
    const auto sysfs = disk.sysfs / name;
    need(decimal(kernel_text(sysfs / "partition", 24, SYSFS_MAGIC, guard, window)) == part.number &&
        decimal(kernel_text(sysfs / "start", 32, SYSFS_MAGIC, guard, window)) == part.start_sector &&
        decimal(kernel_text(sysfs / "size", 32, SYSFS_MAGIC, guard, window)) == part.sectors, Error::startup_mismatch);
    const auto dev = device_numbers(kernel_text(sysfs / "dev", 32, SYSFS_MAGIC, guard, window));
    struct stat stamp{};
    need(!::lstat(("/dev/" + name).c_str(), &stamp) && S_ISBLK(stamp.st_mode) && stamp.st_uid == 0 &&
        !(stamp.st_mode & 0002) && stamp.st_nlink == 1 && ::major(stamp.st_rdev) == dev.first &&
        ::minor(stamp.st_rdev) == dev.second, Error::unsafe);
    return {dev.first, dev.second};
}

Measurement measure_emmc(const EmmcBootPolicy& policy, int fd, Guard& guard, const Window& window) {
    const auto disk = emmc_disk(guard, window);
    const auto selected = parse_emmc_boot_selection(kernel_text("/proc/cmdline", 8192, PROC_SUPER_MAGIC, guard, window));
    need(selected.has_value(), Error::startup_mismatch);
    Measurement out;
    out.device = partition_name(disk, policy.misc);
    EmmcBootFacts physical{};
    physical.selection = *selected;
    physical.disk_name = disk.name;
    physical.slots = policy.slots;
    physical.misc = emmc_partition(disk, policy.misc, guard, window);
    struct stat misc{}, current{};
    std::uint64_t bytes{};
    need(!::fstat(fd, &misc) && !::lstat(("/dev/" + out.device).c_str(), &current) && S_ISBLK(misc.st_mode) &&
        misc.st_dev == current.st_dev && misc.st_ino == current.st_ino && misc.st_rdev == current.st_rdev &&
        ::major(misc.st_rdev) == physical.misc.major && ::minor(misc.st_rdev) == physical.misc.minor &&
        !::ioctl(fd, BLKGETSIZE64, &bytes) && bytes == policy.misc.sectors * emmc_boot_sector_bytes, Error::startup_mismatch);
    for (std::size_t index = 0; index < policy.slots.size(); ++index) {
        physical.fit[index] = emmc_partition(disk, policy.slots[index].fit, guard, window);
        physical.rootfs[index] = emmc_partition(disk, policy.slots[index].rootfs, guard, window);
    }
    const auto slot_index = selected->slot == EmmcBootSlot::a ? 0U : 1U;
    need(physical.rootfs[slot_index] == disk.root, Error::startup_mismatch);
    const auto journal = emmc_image_detail::read_boot_journal(fd, guard, window);
    const auto state = decode_emmc_boot_journal(journal);
    need(state && emmc_boot_selection_matches(*selected, *state), Error::startup_mismatch);
    physical.state = *state;
    physical.journal_sha256 = emmc_image_detail::hash_boot_journal(journal);
    auto& facts = out.facts;
    facts.current_slot = policy.slots[slot_index].id;
    facts.current_bootname = emmc_boot_name(selected->slot);
    facts.root_serial = disk.cid;
    facts.root_major = disk.root.major;
    facts.root_minor = disk.root.minor;
    facts.order = {std::string(emmc_boot_name(state->stable.slot)), std::string(emmc_boot_name(emmc_other_slot(state->stable.slot)))};
    for (const auto slot : {EmmcBootSlot::a, EmmcBootSlot::b}) {
        facts.attempts.push_back({std::string(emmc_boot_name(slot)), slot == state->stable.slot ? 0U : state->remaining_trials});
    }
    facts.sampled_ms = guard.previous.monotonic_ms;
    facts.emmc = physical;
    guard.live(window);
    return out;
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
bool valid_emmc_boot_policy(const EmmcBootPolicy& policy) noexcept {
    constexpr std::uint64_t maximum_sector = 0xffffffffU;
    const std::array<EmmcBootPartition, 5> parts{
        policy.misc, policy.slots[0].fit, policy.slots[0].rootfs, policy.slots[1].fit, policy.slots[1].rootfs};
    if (!canonical_slot_id(policy.slots[0].id) || !canonical_slot_id(policy.slots[1].id) ||
        policy.slots[0].id == policy.slots[1].id ||
        policy.misc.sectors < (emmc_boot_record_count * emmc_boot_record_spacing / emmc_boot_sector_bytes) + 1) { return false; }
    for (std::size_t index = 0; index < parts.size(); ++index) {
        const auto& part = parts[index];
        if (part.number == 0 || part.number > 128 || part.start_sector == 0 || part.start_sector > maximum_sector ||
            part.sectors == 0 || part.sectors > maximum_sector - part.start_sector) { return false; }
        for (std::size_t previous = 0; previous < index; ++previous) {
            const auto& other = parts[previous];
            if (part.number == other.number || (part.start_sector < other.start_sector + other.sectors &&
                other.start_sector < part.start_sector + part.sectors)) { return false; }
        }
    }
    return true;
}
struct ObservedLinuxBoot::Impl {
    NorBootPolicy policy;
    std::optional<EmmcBootPolicy> emmc;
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
    Impl(EmmcBootPolicy value, const Window& window) : emmc(std::move(value)), guard(window, 500) {
        auto actual = capture_linux_system(window);
        need(actual.system != nullptr, actual.error == Error::none ? Error::io : actual.error);
        system = std::move(actual.system);
        const auto name = partition_name(emmc_disk(guard, window), emmc->misc);
        descriptor = Fd(::open(("/dev/" + name).c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        need(descriptor.get() >= 0, Error::io);
        sample = measure_emmc(*emmc, descriptor.get(), guard, window);
        sample.facts.boot = system->facts().boot;
        need(system->check(window) == Error::none, Error::changed);
        guard.finish(window);
    }
};
ObservedLinuxBoot::ObservedLinuxBoot(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ObservedLinuxBoot::~ObservedLinuxBoot() = default;
const LinuxBootFacts& ObservedLinuxBoot::facts() const noexcept { return impl_->sample.facts; }
std::int64_t ObservedLinuxBoot::valid_until_ms() const noexcept { return std::min(impl_->guard.expiry, impl_->system->valid_until_ms()); }
ReleaseFilesError ObservedLinuxBoot::check_slot_device(std::string_view id, ConfigBranchSlotDevice device, const update::UpdateWindow& window) const noexcept {
    try {
        const std::array<BootSlotDevice,1> devices{{{std::string(id),device}}};
        return check_slot_devices(devices,window);
    } catch (...) { return Error::io; }
}
ReleaseFilesError ObservedLinuxBoot::check_slot_devices(std::span<const BootSlotDevice> devices, const update::UpdateWindow& window) const noexcept {
    if (const auto error = check(window); error != Error::none) { return error; }
    try {
        auto& value = *impl_;
        const auto count = value.emmc ? value.emmc->slots.size() : value.policy.slots.size();
        need(!devices.empty() && devices.size() <= count, Error::installation_pair);
        for(std::size_t index=0;index<devices.size();++index){
        const auto& [id,device]=devices[index];
        for(std::size_t previous=0;previous<index;++previous){
            need(devices[previous].slot!=id&&
                (devices[previous].device.major!=device.major||devices[previous].device.minor!=device.minor),Error::installation_pair);
        }
        if (value.emmc) {
            const auto& slots = value.emmc->slots;
            const auto it = std::ranges::find(slots, id, &EmmcSlotLayout::id);
            need(it != slots.end() && facts().emmc->rootfs[static_cast<std::size_t>(it - slots.begin())] == device,
                Error::installation_pair);
            continue;
        }
        const auto slot = std::find_if(value.policy.slots.begin(), value.policy.slots.end(),
            [&](const auto& found) { return found.id == id; });
        need(slot != value.policy.slots.end() && device.major, Error::installation_pair);
        const bool current = device.major == facts().root_major && device.minor == facts().root_minor;
        need(current == (id == facts().current_slot), Error::installation_pair);
        const auto root = std::filesystem::path("/sys/dev/block") /
            (std::to_string(device.major) + ":" + std::to_string(device.minor));
        std::error_code ec;
        const auto direct = root / "serial";
        const auto location = std::filesystem::exists(direct, ec) ? direct : root / "device/serial";
        need(!ec, Error::io);
        const auto serial = kernel_text(location, 128, SYSFS_MAGIC, value.guard, window);
        need(trim(serial) == slot->serial, Error::installation_pair);
        }
        return check(window);
    } catch (const Fault& failure) { return failure.error; }
    catch (...) { return Error::io; }
}
ReleaseFilesError ObservedLinuxBoot::check(const update::UpdateWindow& window) const noexcept {
    auto& value = *impl_; if (value.fenced != Error::none) { return value.fenced; }
    try {
        value.guard.live(window); need(value.system->check(window) == Error::none, Error::changed);
        const auto current = value.emmc ? measure_emmc(*value.emmc, value.descriptor.get(), value.guard, window) :
            measure(value.policy, value.descriptor.get(), value.sample.device, value.guard, window);
        const auto& old = value.sample.facts; const auto& now = current.facts;
        need(current.environment == value.sample.environment && now.current_slot == old.current_slot && now.current_bootname == old.current_bootname && now.root_serial == old.root_serial &&
            now.root_major == old.root_major && now.root_minor == old.root_minor && now.mtd_major == old.mtd_major && now.mtd_minor == old.mtd_minor, Error::changed);
        if (old.emmc) {
            need(now.emmc && now.emmc->journal_sha256 == old.emmc->journal_sha256 && now.emmc->selection == old.emmc->selection &&
                now.emmc->misc == old.emmc->misc && now.emmc->fit == old.emmc->fit && now.emmc->rootfs == old.emmc->rootfs &&
                now.emmc->disk_name == old.emmc->disk_name, Error::changed);
        }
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
LinuxBootResult capture_linux_emmc_boot(const EmmcBootPolicy& policy, const update::UpdateWindow& window) noexcept {
    try {
        if (!valid_emmc_boot_policy(policy)) { return {Error::invalid_policy, {}}; }
        auto impl = std::make_unique<ObservedLinuxBoot::Impl>(policy, window);
        auto result = std::shared_ptr<const ObservedLinuxBoot>(new ObservedLinuxBoot(std::move(impl)));
        const auto checked = result->check(window);
        if (checked != Error::none) { return {checked, {}}; }
        return {Error::none, std::move(result)};
    } catch (const Fault& fault) { return {fault.error, {}}; }
    catch (const std::bad_alloc&) { return {Error::capacity, {}}; }
    catch (...) { return {Error::io, {}}; }
}

bool check_emmc_storage_volume(const ObservedLinuxBoot& boot, const EmmcStorageVolume& volume,
                               const update::UpdateWindow& window) noexcept {
    try {
        const auto& mount = volume.mount;
        if (!mount.is_absolute() || mount != mount.lexically_normal() || mount == "/" ||
            !boot.facts().emmc || boot.check(window) != Error::none) { return false; }
        Guard guard(window, 500);
        const auto disk = emmc_disk(guard, window);
        if (disk.cid != boot.facts().root_serial || disk.name != boot.facts().emmc->disk_name) { return false; }
        const auto actual = emmc_partition(disk, volume.partition, guard, window);
        const auto& media = *boot.facts().emmc;
        if (actual == media.misc || std::ranges::find(media.fit, actual) != media.fit.end() ||
            std::ranges::find(media.rootfs, actual) != media.rootfs.end()) { return false; }
        Fd fd(::open(mount.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        struct stat entry{}, named{};
        struct statfs type{};
        struct statvfs flags{};
        constexpr unsigned long isolation = ST_NOSUID | ST_NODEV | ST_NOEXEC;
        return fd.get() >= 0 && !::fstat(fd.get(), &entry) && !::lstat(mount.c_str(), &named) &&
            entry.st_dev == named.st_dev && entry.st_ino == named.st_ino && entry.st_ino == 2 &&
            entry.st_uid == 0 && !(entry.st_mode & 0022U) && ::major(entry.st_dev) == actual.major &&
            ::minor(entry.st_dev) == actual.minor && !::fstatfs(fd.get(), &type) && type.f_type == EXT4_SUPER_MAGIC &&
            !::fstatvfs(fd.get(), &flags) && (flags.f_flag & (isolation | ST_RDONLY)) == isolation &&
            boot.check(window) == Error::none;
    } catch (...) {
        return false;
    }
}

std::optional<EmmcArchiveIdentity> capture_emmc_archive_identity(const ObservedLinuxBoot& boot,
    const EmmcStorageVolume& volume, std::string_view uuid, const update::UpdateWindow& window) noexcept {
    try {
        constexpr std::string_view digits = "0123456789abcdef";
        std::array<unsigned char, 16> expected{};
        std::size_t nibble = 0;
        if (uuid.size() != 36 || !boot.facts().emmc || volume.partition.number != 10) { return {}; }
        for (std::size_t i = 0; i < uuid.size(); ++i) {
            if (i == 8 || i == 13 || i == 18 || i == 23) {
                if (uuid[i] != '-') { return {}; }
                continue;
            }
            const auto value = digits.find(uuid[i]);
            if (value == digits.npos) { return {}; }
            expected[nibble / 2] = static_cast<unsigned char>((static_cast<std::size_t>(expected[nibble / 2]) << 4U) | value);
            ++nibble;
        }
        if (std::ranges::all_of(expected, [](auto value) { return value == 0; }) ||
            !check_emmc_storage_volume(boot, volume, window)) { return {}; }

        Fd mount(::open(volume.mount.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        const auto node = "/dev/" + boot.facts().emmc->disk_name + 'p' + std::to_string(volume.partition.number);
        const auto uuid_link = std::filesystem::path("/dev/disk/by-partuuid") / uuid;
        Fd block(::open(node.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
        struct stat directory{}, device{}, link{};
        struct statx pinned{};
        if (mount.get() < 0 || block.get() < 0 || ::fstat(mount.get(), &directory) ||
            ::fstat(block.get(), &device) || ::stat(uuid_link.c_str(), &link) ||
            !S_ISBLK(device.st_mode) || device.st_uid != 0 || (device.st_mode & 0002U) ||
            device.st_nlink != 1 || device.st_ino != link.st_ino || device.st_dev != link.st_dev ||
            device.st_rdev != directory.st_dev || directory.st_ino != 2 ||
            ::statx(mount.get(), "", AT_EMPTY_PATH, STATX_MNT_ID, &pinned) ||
            !(pinned.stx_mask & STATX_MNT_ID)) { return {}; }
        // The ext4 superblock starts at 1024. Use its on-media UUID to
        // distinguish the provisioned filesystem from a reformatted p10.
        constexpr off_t superblock_offset = 1024;
        constexpr std::size_t magic_offset = 56, uuid_offset = 104;
        std::array<unsigned char, 1024> superblock{};
        Guard guard(window, 500);
        ssize_t bytes{};
        do {
            guard.live(window);
            bytes = ::pread(block.get(), superblock.data(), superblock.size(), superblock_offset);
        } while (bytes < 0 && errno == EINTR);
        struct statx named{};
        if (bytes != static_cast<ssize_t>(superblock.size()) || superblock[magic_offset] != 0x53 ||
            superblock[magic_offset + 1] != 0xef ||
            !std::ranges::equal(expected, std::span{superblock}.subspan(uuid_offset, expected.size())) ||
            !check_emmc_storage_volume(boot, volume, window) ||
            ::statx(AT_FDCWD, volume.mount.c_str(), AT_SYMLINK_NOFOLLOW, STATX_MNT_ID, &named) ||
            !(named.stx_mask & STATX_MNT_ID) || named.stx_mnt_id != pinned.stx_mnt_id) { return {}; }
        const auto identity = "horus-emmc-archive-v1:" + boot.facts().root_serial + ':' + std::string(uuid) + ':' +
            std::to_string(volume.partition.start_sector) + ':' + std::to_string(volume.partition.sectors);
        update::Digest digest{};
        unsigned size{};
        if (::EVP_Digest(identity.data(), identity.size(), digest.data(), &size, ::EVP_sha256(), nullptr) != 1 ||
            size != digest.size()) { return {}; }
        std::uint64_t value{};
        for (const auto octet : std::span{digest}.first<sizeof value>()) { value = (value << 8U) | octet; }
        EmmcArchiveIdentity result;
        result.mount_ = volume.mount;
        result.mount_id_ = pinned.stx_mnt_id;
        result.device_ = directory.st_dev;
        // A high-bit tag keeps this namespace distinct from legacy Linux dev_t.
        result.persistent_device_ = value | (std::uint64_t{1} << 63U);
        return result;
    } catch (...) {
        return {};
    }
}
}  // namespace sbk::edge::platform::linux
