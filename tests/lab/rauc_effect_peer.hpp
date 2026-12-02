#pragma once
#include "boot_effect_record.hpp"
#include <array>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::rauc_effect_peer {
using Json = nlohmann::json;
inline bool operation(std::string_view value) { return boot_effect_record::hex(value, 32); }
inline std::string directory(std::string_view op) { boot_effect_record::require(operation(op)); return "/run/rauc-gate/" + std::string(op); }
inline std::string small_file(const char* path) {
    const int fd = ::open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC); boot_effect_record::require(fd >= 0);
    struct Close { int fd; ~Close() { (void)::close(fd); } } close{fd};
    std::array<char, 513> bytes{}; const auto count = ::read(fd, bytes.data(), bytes.size()); boot_effect_record::require(count > 0 && count < static_cast<ssize_t>(bytes.size()));
    return {bytes.data(), static_cast<std::size_t>(count)};
}
inline void lab_image() {
    boot_effect_record::require(small_file("/etc/sbk-nor-guard-lab") == "nor-guard-v1\n");
    boot_effect_record::require(small_file("/proc/device-tree/compatible").find(std::string("linux,dummy-virt\0", 17)) != std::string::npos);
}
inline bool arguments(const std::vector<std::string>& values) {
    if (values.empty() || values.size() > 3) { return false; }
    if (values[0] == "get-current" || values[0] == "get-primary") { return values.size() == 1; }
    if (values[0] != "get-state" && values[0] != "set-primary" && values[0] != "set-state") { return false; }
    if (values.size() < 2 || values[1].empty() || values[1].size() > 16 || values[1].find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != values[1].npos) { return false; }
    return values[0] == "set-state" ? values.size() == 3 && (values[2] == "good" || values[2] == "bad") : values.size() == 2;
}
inline std::optional<std::vector<std::string>> request(std::string_view bytes, std::string_view op) noexcept {
    try {
        boot_effect_record::require(operation(op) && !bytes.empty() && bytes.size() <= 512); std::set<std::string> keys; unsigned events{};
        const auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& item) {
            boot_effect_record::require(depth <= 3 && ++events <= 32); if (event == Json::parse_event_t::key) { boot_effect_record::require(keys.insert(item.get<std::string>()).second); }
            return true;
        });
        boot_effect_record::exact(value, {"version", "operation", "arguments"});
        boot_effect_record::require(boot_effect_record::integer(value.at("version"), 1) == 1 && value.at("operation") == op && value.at("arguments").is_array() && value.at("arguments").size() <= 3);
        const auto args = value.at("arguments").get<std::vector<std::string>>(); boot_effect_record::require(arguments(args)); return args;
    } catch (...) { return {}; }
}
}  // namespace sbk::edge::rauc_effect_peer
