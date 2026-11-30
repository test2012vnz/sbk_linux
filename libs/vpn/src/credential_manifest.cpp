#include "credential_manifest.hpp"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <limits>
#include <set>
#include <utility>

namespace sbk::edge::vpn::detail {
namespace {

using Json = nlohmann::json;
constexpr unsigned format_version = 1;
constexpr std::string_view hex_chars = "0123456789abcdef";
constexpr std::int64_t latest_x509_utc_seconds = 253402300799;
struct InvalidManifest {};

bool lower_letter(char ch) {
    return ch >= 'a' && ch <= 'z';
}

bool digit(char ch) {
    return ch >= '0' && ch <= '9';
}

bool valid_identity(std::string_view value) {
    if (value.size() < 3 || value.size() > 253) {
        return false;
    }
    const auto alnum = [](char ch) { return digit(ch) || lower_letter(ch); };
    bool has_dot = false;
    for (;;) {
        const auto dot = value.find('.');
        const auto label = value.substr(0, dot);
        if (label.empty() || label.size() > 63 || !alnum(label.front()) || !alnum(label.back()) ||
            !std::all_of(label.begin(), label.end(), [&](char ch) { return alnum(ch) || ch == '-'; })) {
            return false;
        }
        if (dot == value.npos) {
            return has_dot && lower_letter(label.front());
        }
        has_dot = true;
        value.remove_prefix(dot + 1);
    }
}

std::string hex_digest(const Digest& digest) {
    std::string output;
    output.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        output.push_back(hex_chars[byte >> 4]);
        output.push_back(hex_chars[byte & 0xf]);
    }
    return output;
}

Digest decode_digest(const Json& input) {
    const auto& text = input.get_ref<const std::string&>();
    Digest result{};
    if (text.size() != result.size() * 2) {
        throw InvalidManifest{};
    }
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto high = hex_chars.find(text[i * 2]);
        const auto low = hex_chars.find(text[i * 2 + 1]);
        if (high == hex_chars.npos || low == hex_chars.npos) {
            throw InvalidManifest{};
        }
        result[i] = static_cast<unsigned char>((high << 4) | low);
    }
    return result;
}

void require_fields(const Json& json, std::initializer_list<std::string_view> keys) {
    if (!json.is_object() || json.size() != keys.size() ||
        !std::all_of(keys.begin(), keys.end(), [&](std::string_view key) { return json.contains(key); })) {
        throw InvalidManifest{};
    }
}

CredentialRevision unsigned_number(const Json& json) {
    if (!json.is_number_unsigned()) {
        throw InvalidManifest{};
    }
    return json.get<CredentialRevision>();
}

}  // namespace

bool valid_reference(std::string_view value) {
    return !value.empty() && value.size() <= 64 && lower_letter(value.front()) &&
           std::all_of(value.begin(), value.end(), [](char ch) {
               return lower_letter(ch) || digit(ch) || ch == '_' || ch == '-';
           });
}

std::optional<Digest> hash_blob(std::string_view bytes) {
    Digest digest{};
    unsigned int size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != digest.size()) {
        return std::nullopt;
    }
    return digest;
}

std::optional<Manifest> parse_manifest(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > manifest_limit || bytes.starts_with("\xef\xbb\xbf") ||
        bytes.find('\0') != bytes.npos) {
        return std::nullopt;
    }
    try {
        std::array<std::set<std::string>, 4> keys;
        const auto json = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& node) {
            if (depth < 0 || static_cast<std::size_t>(depth) >= keys.size()) {
                throw InvalidManifest{};
            }
            const auto level = static_cast<std::size_t>(depth);
            if (event == Json::parse_event_t::object_start) {
                if (level + 1 >= keys.size()) {
                    throw InvalidManifest{};
                }
                keys[level + 1].clear();
            } else if (event == Json::parse_event_t::key &&
                       !keys[level].insert(node.get_ref<const std::string&>()).second) {
                throw InvalidManifest{};
            }
            return true;
        });
        require_fields(json, {"format", "revision", "staged"});
        Manifest manifest{};
        manifest.snapshot.revision = unsigned_number(json.at("revision"));
        if (unsigned_number(json.at("format")) != format_version || manifest.snapshot.revision == 0 ||
            manifest.snapshot.revision == std::numeric_limits<CredentialRevision>::max()) {
            return std::nullopt;
        }
        const auto& node = json.at("staged");
        if (node.is_null()) {
            return manifest;
        }
        require_fields(node, {"generation", "credential_ref", "trust_ref", "local_identity",
                              "leaf_sha256", "valid_until_utc", "material_sha256"});
        auto& staged = manifest.snapshot.staged.emplace();
        staged.generation = unsigned_number(node.at("generation"));
        staged.credential_ref = node.at("credential_ref").get<std::string>();
        staged.trust_ref = node.at("trust_ref").get<std::string>();
        staged.local_identity = node.at("local_identity").get<std::string>();
        const auto utc = unsigned_number(node.at("valid_until_utc"));
        const auto& digests = node.at("material_sha256");
        if (staged.generation < 2 || staged.generation != manifest.snapshot.revision ||
            !valid_reference(staged.credential_ref) || !valid_reference(staged.trust_ref) ||
            !valid_identity(staged.local_identity) || utc > static_cast<std::uint64_t>(latest_x509_utc_seconds) ||
            !digests.is_array() || digests.size() < 2 || digests.size() > manifest.digests.size()) {
            return std::nullopt;
        }
        staged.validation = {decode_digest(node.at("leaf_sha256")),
                             std::chrono::sys_seconds{std::chrono::seconds{static_cast<std::int64_t>(utc)}}};
        manifest.material_count = digests.size();
        for (std::size_t i = 0; i < manifest.material_count; ++i) {
            manifest.digests[i] = decode_digest(digests[i]);
        }
        return manifest;
    } catch (const Json::exception&) {
        return std::nullopt;
    } catch (const InvalidManifest&) {
        return std::nullopt;
    }
}

std::string serialize_manifest(const Manifest& manifest) {
    Json node;
    if (const auto& staged = manifest.snapshot.staged) {
        Json digests = Json::array();
        for (std::size_t i = 0; i < manifest.material_count; ++i) {
            digests.push_back(hex_digest(manifest.digests[i]));
        }
        node = {{"generation", staged->generation}, {"credential_ref", staged->credential_ref},
                {"trust_ref", staged->trust_ref}, {"local_identity", staged->local_identity},
                {"leaf_sha256", hex_digest(staged->validation.leaf_sha256)},
                {"valid_until_utc", staged->validation.valid_until_utc.time_since_epoch().count()},
                {"material_sha256", std::move(digests)}};
    }
    const Json json{{"format", format_version}, {"revision", manifest.snapshot.revision},
                    {"staged", std::move(node)}};
    return json.dump() + '\n';
}

}  // namespace sbk::edge::vpn::detail
