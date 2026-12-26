#pragma once
#include <sbk_edge/platform/linux/boot_source.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <nlohmann/json.hpp>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace sbk::edge::boot_lab {
namespace native = platform::linux;
using Json = nlohmann::json;
class Clock final : public update::UpdateClock {
public:
    std::int64_t offset{};
    std::optional<update::ClockPair> now() const noexcept override {
        const auto host = native::LinuxHostClock{}.sample(); if (!host) { return {}; }
        return update::ClockPair{(host->monotonic_before_ns + (host->monotonic_after_ns - host->monotonic_before_ns) / 2) / 1'000'000 + offset, host->boottime_ns / 1'000'000 + offset};
    }
};
inline void need(bool condition, const std::string& message) { if (!condition) { throw std::runtime_error(message); } }
inline update::UpdateWindow window(Clock& clock, std::stop_token stop = {}) {
    const auto now = clock.now(); need(now.has_value(), "clock"); return {clock, *now, now->monotonic_ms + 500, 5, stop};
}
// Cửa sổ rộng cho fixture ghi nhiều fsync/compact trên đĩa CI chậm hoặc ASan; KHÔNG dùng cho ca cố ý kiểm tra hết hạn.
inline update::UpdateWindow wide_window(Clock& clock, std::int64_t milliseconds = 15'000) {
    const auto now = clock.now(); need(now.has_value(), "clock"); return {clock, *now, now->monotonic_ms + milliseconds, 5, {}};
}
inline native::NorBootPolicy load_policy(const char* path) {
    const int descriptor = ::open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    need(descriptor >= 0, "profile open"); struct Close { int descriptor; ~Close() { (void)::close(descriptor); } } close{descriptor};
    struct stat stamp{}; need(!::fstat(descriptor, &stamp) && S_ISREG(stamp.st_mode) && stamp.st_uid == 0 && !(stamp.st_mode & 0022) && stamp.st_nlink == 1 && stamp.st_size > 0 && stamp.st_size <= 16384, "profile shape");
    std::string bytes(static_cast<std::size_t>(stamp.st_size), '\0'); std::size_t offset{};
    while (offset < bytes.size()) {
        const auto size = ::read(descriptor, bytes.data() + offset, bytes.size() - offset);
        if (size < 0 && errno == EINTR) { continue; }
        need(size > 0, "profile read"); offset += static_cast<std::size_t>(size);
    }
    std::vector<std::set<std::string>> keys;
    const auto object = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        need(depth <= 8, "profile depth");
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        else if (event == Json::parse_event_t::key) { need(!keys.empty() && keys.back().insert(value.get<std::string>()).second, "duplicate profile key"); }
        else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    });
    need(object.is_object() && object.size() == 9 && object.at("format") == "sbk.edge.lab-boot-source" && object.at("version").is_number_unsigned() && object.at("version") == 2, "profile format");
    const auto integer = [&](const char* key, std::uint64_t maximum) {
        const auto& value = object.at(key); need(value.is_number_unsigned(), "profile integer");
        const auto number = value.get<std::uint64_t>(); need(number <= maximum, "profile range"); return number;
    };
    const auto u32 = [&](const char* key) { return static_cast<std::uint32_t>(integer(key, std::numeric_limits<std::uint32_t>::max())); };
    native::NorBootPolicy policy{object.at("mtd_name").get<std::string>(), u32("mtd_bytes"), u32("erase_bytes"),
        u32("environment_bytes"), u32("maximum_attempts"), integer("environment_offset", std::numeric_limits<std::uint64_t>::max()), {}};
    need(object.at("slots").is_array() && object.at("slots").size() <= 8, "profile slots");
    for (const auto& value : object.at("slots")) {
        need(value.is_object() && value.size() == 3, "slot profile");
        policy.slots.push_back({value.at("id").get<std::string>(), value.at("bootname").get<std::string>(), value.at("serial").get<std::string>()});
    }
    need(native::valid_nor_boot_policy(policy), "profile policy"); return policy;
}
inline std::string hex(const update::Identity& value) {
    static constexpr char digits[] = "0123456789abcdef"; std::string result;
    for (const auto byte : value) { result += digits[byte >> 4U]; result += digits[byte & 15U]; } return result;
}
}  // namespace sbk::edge::boot_lab
