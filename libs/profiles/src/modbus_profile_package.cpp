#include <sbk_edge/profiles/modbus_profile_package.hpp>
#include <sbk_edge/platform/durable_files.hpp>

#include "modbus_profile_package_schema.hpp"
#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <array>
#include <set>
#include <utility>

namespace sbk::edge::profiles {
namespace {
using Json = nlohmann::json;
using Error = ProfilePackageError;

ProfilePackageLoad reject(Error error) { return {{}, error}; }

struct InvalidManifest {};

struct SchemaError final : nlohmann::json_schema::error_handler {
    void error(const Json::json_pointer&, const Json&, const std::string&) override { invalid = true; }
    bool invalid{};
};

std::optional<Json> parse_manifest(std::string_view text) {
    if (text.find('\0') != text.npos) { return {}; }
    std::set<std::string> keys;
    unsigned events{};
    try {
        auto manifest = Json::parse(text, [&](int depth, Json::parse_event_t event, Json& value) {
            if (depth > 1 || ++events > 16 || (event == Json::parse_event_t::key &&
                    !keys.insert(value.get_ref<const std::string&>()).second)) { throw InvalidManifest{}; }
            return true;
        });
        static const nlohmann::json_schema::json_validator validator(Json::parse(detail::package_schema));
        SchemaError error;
        (void)validator.validate(manifest, error);
        if (error.invalid || !manifest.at("package_schema_version").is_number_integer() ||
            !manifest.at("profile_revision").is_number_integer()) { return {}; }
        return manifest;
    } catch (const InvalidManifest&) { return {}; }
    catch (const Json::exception&) { return {}; }
}
}  // namespace

std::optional<std::string> profile_package_sha256(std::string_view text) {
    std::array<unsigned char, 32> digest{};
    unsigned length{};
    if (EVP_Digest(text.data(), text.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 ||
        length != digest.size()) { return {}; }
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        result.push_back(digits[byte >> 4U]);
        result.push_back(digits[byte & 15U]);
    }
    return result;
}

ProfilePackageLoad load_modbus_profile_package(std::string manifest, std::string payload) {
    if (manifest.size() > max_profile_manifest_bytes || payload.size() > max_profile_bytes) {
        return reject(Error::input_too_large);
    }
    const auto metadata = parse_manifest(manifest);
    if (!metadata) { return reject(Error::manifest); }
    auto manifest_digest = profile_package_sha256(manifest);
    auto payload_digest = profile_package_sha256(payload);
    if (!manifest_digest || !payload_digest || metadata->at("profile_sha256") != *payload_digest) {
        return reject(Error::digest);
    }
    auto decoded = load_modbus_read_profile(payload);
    if (!decoded.profile) { return reject(Error::mapping); }
    if (metadata->at("profile_id") != decoded.profile->id() ||
        metadata->at("profile_revision") != decoded.profile->revision()) { return reject(Error::identity); }
    return {ModbusProfilePackage{std::move(manifest), std::move(payload), std::move(*manifest_digest),
        std::move(*payload_digest), std::move(decoded.profile)}, {}};
}

ProfilePackageLoad load_modbus_profile_package(platform::DurableFiles& files, std::string_view directory) {
    if (directory.empty() || directory == "." || directory == ".." || directory.find('/') != directory.npos) {
        return reject(Error::file_layout);
    }
    const auto entries = files.list(directory, 2);
    if (!entries.ok() || entries.entries.size() != 2) { return reject(Error::file_layout); }
    for (const auto& item : entries.entries) {
        if (item.directory || (item.name != profile_manifest_name && item.name != profile_payload_name)) {
            return reject(Error::file_layout);
        }
    }
    const auto prefix = std::string(directory) + '/';
    auto manifest = files.read(prefix + std::string(profile_manifest_name), max_profile_manifest_bytes);
    auto payload = files.read(prefix + std::string(profile_payload_name), max_profile_bytes);
    if (!manifest.ok() || !payload.ok()) {
        return reject(manifest.error == platform::FileError::limit || payload.error == platform::FileError::limit ?
            Error::input_too_large : Error::file_layout);
    }
    return load_modbus_profile_package(std::move(manifest.bytes), std::move(payload.bytes));
}

}  // namespace sbk::edge::profiles
