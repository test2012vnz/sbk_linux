#pragma once
#include "rauc_install_policy.hpp"
#include <map>
#include <string_view>

namespace sbk::edge::rauc_image_lab {
using Json = nlohmann::json;
inline const std::map<std::string, std::string> applications{
    {"runtime", "bin/sbk-edge-runtime-service"}, {"manager", "bin/sbk-edge-manager-config-lab"},
    {"connector", "bin/sbk-edge-connector"}, {"updater", "bin/sbk-edge-update-lab"}};
// The gateway image calls this service "updater"; signed release manifests
// publish the same executable under the component ID "update-agent".
inline std::string_view release_component_id_for_application(std::string_view application_id) noexcept {
    return application_id == "updater" ? "update-agent" : application_id;
}
inline std::optional<Json> manifest(std::string_view bytes) noexcept {
    try {
        using namespace boot_effect_record; require(!bytes.empty() && bytes.size() <= 8192); std::vector<std::set<std::string>> keys; unsigned events{};
        const auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& item) {
            require(depth <= 4 && ++events <= 192);
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            else if (event == Json::parse_event_t::key) { require(!keys.empty() && keys.back().insert(item.get<std::string>()).second); }
            else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
            return true;
        });
        exact(value, {"format", "version", "layout", "kernel", "applications"});
        require(value.at("format") == "sbk.edge.qemu.slot-image" && integer(value.at("version"), 1) == 1 && value.at("layout") == "qemu-slot-kernel-v1");
        const auto& kernel = value.at("kernel"); exact(kernel, {"path", "bytes", "sha256", "release"});
        require(kernel.at("path") == "boot/Image" && integer(kernel.at("bytes"), 96 * 1024 * 1024) >= 64 && hex(kernel.at("sha256").get<std::string>(), 64));
        rauc_install_lab::kernel_fields(Json{{"layout", value.at("layout")}, {"kernel_sha256", kernel.at("sha256")}, {"kernel_release", kernel.at("release")}});
        const auto& files = value.at("applications"); require(files.is_array() && files.size() == applications.size()); std::set<std::string> seen;
        for (const auto& file : files) {
            exact(file, {"id", "path", "bytes", "sha256"}); const auto id = file.at("id").get<std::string>(); const auto expected = applications.find(id);
            require(expected != applications.end() && seen.insert(id).second && file.at("path") == expected->second && integer(file.at("bytes"), 32 * 1024 * 1024) > 0 && hex(file.at("sha256").get<std::string>(), 64));
        }
        return value;
    } catch (...) { return {}; }
}
}
