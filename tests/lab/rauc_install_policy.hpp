#pragma once
#include "boot_effect_record.hpp"

namespace sbk::edge::rauc_install_lab {
using Json = nlohmann::json;
inline void kernel_fields(const Json& value) {
    using namespace boot_effect_record;
    require(value.at("layout") == "qemu-slot-kernel-v1" && hex(value.at("kernel_sha256").get<std::string>(), 64));
    const auto release = value.at("kernel_release").get<std::string>();
    require(!release.empty() && release.size() <= 64 && release.front() >= '0' && release.front() <= '9' && release.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-") == release.npos);
}
inline Json document(std::string_view bytes) {
        using namespace boot_effect_record;
        require(!bytes.empty() && bytes.size() <= 4096); std::vector<std::set<std::string>> keys; unsigned events{};
        auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& item) {
            require(depth <= 3 && ++events <= 128);
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            else if (event == Json::parse_event_t::key) { require(!keys.empty() && keys.back().insert(item.get<std::string>()).second); }
            else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
            return true;
        });
        return value;
}
inline std::optional<Json> policy(std::string_view bytes) noexcept {
    try {
        using namespace boot_effect_record; const auto value = document(bytes);
        const auto version = integer(value.at("version"), 4); require(version >= 1);
        if (version == 1) { exact(value, {"format", "version", "compatible", "image_bytes", "image_sha256", "production_admission"}); }
        else if (version == 2) { exact(value, {"format", "version", "compatible", "image_bytes", "image_sha256", "production_admission", "layout", "kernel_sha256", "kernel_release"}); kernel_fields(value); }
        else if (version == 3) {
            exact(value, {"format", "version", "compatible", "image_bytes", "image_sha256", "production_admission", "layout", "kernel_sha256", "kernel_release", "reader_gate", "reader_denials", "reader_bundles"}); kernel_fields(value);
            require(value.at("reader_gate").is_boolean() && value.at("reader_gate")==true);
            const auto& denied=value.at("reader_denials"); exact(denied,{"missing","binding","unsupported","legacy"});
            std::set<std::string> images;
            for (const auto* name:{"missing","binding","unsupported","legacy"}) {
                const auto digest=denied.at(name).get<std::string>(); require(hex(digest,64) && digest!=value.at("image_sha256").get<std::string>() && images.insert(digest).second);
            }
            const auto& bundles=value.at("reader_bundles"); exact(bundles,{"valid","badca","tampered","missing","binding","unsupported","legacy"});
            for (const auto* name:{"valid","badca","tampered","missing","binding","unsupported","legacy"}) { require(hex(bundles.at(name).get<std::string>(),64)); }
        } else {
            exact(value,{"format","version","compatible","image_bytes","image_sha256","production_admission","layout","kernel_sha256","kernel_release",
                         "reader_gate","job","bundle_sha256","release_sha256"});
            kernel_fields(value);
            require(value.at("reader_gate").is_boolean() && value.at("reader_gate")==true && hex(value.at("job").get<std::string>(),32) &&
                    hex(value.at("bundle_sha256").get<std::string>(),64) && hex(value.at("release_sha256").get<std::string>(),64));
        }
        require(value.at("format") == "sbk.edge.qemu.signed-install-policy");
        require(value.at("compatible") == (version == 1 ? "sbk.edge.qemu.signed-install-lab" : "sbk.edge.qemu.paired-gateway-lab") && integer(value.at("image_bytes"), 256 * 1024 * 1024) == (version == 1 ? 64 * 1024 * 1024 : 256 * 1024 * 1024));
        require(hex(value.at("image_sha256").get<std::string>(), 64) && value.at("production_admission").is_boolean() && value.at("production_admission") == false);
        return value;
    } catch (...) { return {}; }
}
inline const Json& expected_bundle(const Json& policy_value,const std::string& selector) {
    if (policy_value.at("version")==4) {
        boot_effect_record::require(selector=="valid");
        return policy_value.at("bundle_sha256");
    }
    return policy_value.at("reader_bundles").at(selector);
}
inline unsigned receipt_version(const Json& policy_value) {
    const auto version=boot_effect_record::integer(policy_value.at("version"),3); boot_effect_record::require(version>=1); return version==1 ? 1U : 2U;
}
inline std::optional<Json> receipt(std::string_view bytes) noexcept {
    try {
        using namespace boot_effect_record; const auto value = document(bytes);
        const auto version = integer(value.at("version"), 2); require(version == 1 || version == 2);
        if (version == 1) { exact(value, {"event", "version", "operation", "boot", "candidate_sha256", "active_sha256", "image_bytes", "wrong_ca_denied", "tamper_denied", "inactive_written", "readback_verified", "readback_mode", "child_quiesced", "boot_activation", "production_admission", "max_sampled_rauc_pss_kib", "min_sampled_mem_available_kib"}); }
        else { exact(value, {"event", "version", "operation", "boot", "candidate_sha256", "active_sha256", "image_bytes", "wrong_ca_denied", "tamper_denied", "inactive_written", "readback_verified", "readback_mode", "child_quiesced", "boot_activation", "production_admission", "max_sampled_rauc_pss_kib", "min_sampled_mem_available_kib", "layout", "kernel_sha256", "kernel_release"}); kernel_fields(value); }
        require(value.at("event") == "uboot_signed_install" && integer(value.at("image_bytes"), 256 * 1024 * 1024) == (version == 1 ? 64 * 1024 * 1024 : 256 * 1024 * 1024));
        require(hex(value.at("operation").get<std::string>(), 32) && uuid(value.at("boot").get<std::string>()));
        for (const auto* field : {"candidate_sha256", "active_sha256"}) { require(hex(value.at(field).get<std::string>(), 64)); }
        for (const auto* field : {"wrong_ca_denied", "tamper_denied", "inactive_written", "readback_verified", "child_quiesced"}) { require(value.at(field).is_boolean() && value.at(field) == true); }
        for (const auto* field : {"boot_activation", "production_admission"}) { require(value.at(field).is_boolean() && value.at(field) == false); }
        require(value.at("readback_mode") == "direct");
        for (const auto* field : {"max_sampled_rauc_pss_kib", "min_sampled_mem_available_kib"}) { require(integer(value.at(field), 256 * 1024) > 0); }
        return value;
    } catch (...) { return {}; }
}
}
