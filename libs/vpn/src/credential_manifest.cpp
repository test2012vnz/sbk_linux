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
constexpr unsigned format_version_v1 = 1;
constexpr unsigned format_version_v2 = 2;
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
    if (!input.is_string()) {
        throw InvalidManifest{};
    }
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

void parse_slot_v2(
    const Json& node, CredentialRevision revision,
    std::optional<CredentialSlotRecord>& record_out, std::optional<SlotFiles>& files_out) {
    if (node.is_null()) {
        return;
    }
    require_fields(node, {
        "generation", "credential_ref", "trust_ref", "local_identity",
        "issuer_policy_id", "issuer_policy_revision",
        "leaf_sha256", "valid_until_utc", "trust_valid_until_utc",
        "intermediate_count", "remote_ca_count", "remote_crl_count",
        "binding_digest", "material_sha256",
    });
    CredentialSlotRecord record{};
    record.generation = unsigned_number(node.at("generation"));
    record.credential_ref = node.at("credential_ref").get<std::string>();
    record.trust_ref = node.at("trust_ref").get<std::string>();
    record.local_identity = node.at("local_identity").get<std::string>();
    record.issuer_policy_id = node.at("issuer_policy_id").get<std::string>();
    record.issuer_policy_revision = unsigned_number(node.at("issuer_policy_revision"));
    const auto utc = unsigned_number(node.at("valid_until_utc"));
    const auto trust_utc = unsigned_number(node.at("trust_valid_until_utc"));
    record.intermediate_count = static_cast<std::size_t>(unsigned_number(node.at("intermediate_count")));
    record.remote_ca_count = static_cast<std::size_t>(unsigned_number(node.at("remote_ca_count")));
    record.remote_crl_count = static_cast<std::size_t>(unsigned_number(node.at("remote_crl_count")));

    if (record.generation < 2 || record.generation > revision ||
        !valid_reference(record.credential_ref) || !valid_reference(record.trust_ref) ||
        !valid_identity(record.local_identity) ||
        (!record.issuer_policy_id.empty() && !valid_reference(record.issuer_policy_id)) ||
        utc > static_cast<std::uint64_t>(latest_x509_utc_seconds) ||
        trust_utc > static_cast<std::uint64_t>(latest_x509_utc_seconds) ||
        record.intermediate_count > CredentialLimits::ca_count_per_group ||
        record.remote_ca_count > CredentialLimits::ca_count_per_group ||
        record.remote_crl_count > CredentialLimits::ca_count_per_group) {
        throw InvalidManifest{};
    }
    record.validation = {
        decode_digest(node.at("leaf_sha256")),
        std::chrono::sys_seconds{std::chrono::seconds{static_cast<std::int64_t>(utc)}},
    };
    record.trust_valid_until_utc =
        std::chrono::sys_seconds{std::chrono::seconds{static_cast<std::int64_t>(trust_utc)}};
    record.binding_digest = decode_digest(node.at("binding_digest"));

    SlotFiles files{};
    files.intermediate_count = record.intermediate_count;
    files.remote_ca_count = record.remote_ca_count;
    files.remote_crl_count = record.remote_crl_count;
    const auto& digests = node.at("material_sha256");
    if (!digests.is_array() || digests.size() != files.total_files()) {
        throw InvalidManifest{};
    }
    for (std::size_t pos = 0; pos < files.total_files(); ++pos) {
        files.digests[files.index_for_slot_position(pos)] = decode_digest(digests[pos]);
    }
    const auto recomputed = compute_binding_digest(record, files);
    if (!recomputed || *recomputed != record.binding_digest) {
        throw InvalidManifest{};
    }
    record_out = std::move(record);
    files_out = files;
}

Json serialize_slot_v2(const std::optional<CredentialSlotRecord>& record, const std::optional<SlotFiles>& files) {
    if (!record || !files) {
        return nullptr;
    }
    Json digests = Json::array();
    for (std::size_t pos = 0; pos < files->total_files(); ++pos) {
        digests.push_back(hex_digest(files->digests[files->index_for_slot_position(pos)]));
    }
    return {
        {"generation", record->generation},
        {"credential_ref", record->credential_ref},
        {"trust_ref", record->trust_ref},
        {"local_identity", record->local_identity},
        {"issuer_policy_id", record->issuer_policy_id},
        {"issuer_policy_revision", record->issuer_policy_revision},
        {"leaf_sha256", hex_digest(record->validation.leaf_sha256)},
        {"valid_until_utc", record->validation.valid_until_utc.time_since_epoch().count()},
        {"trust_valid_until_utc", record->trust_valid_until_utc.time_since_epoch().count()},
        {"intermediate_count", record->intermediate_count},
        {"remote_ca_count", record->remote_ca_count},
        {"remote_crl_count", record->remote_crl_count},
        {"binding_digest", hex_digest(record->binding_digest)},
        {"material_sha256", std::move(digests)},
    };
}

}  // namespace

bool valid_reference(std::string_view value) {
    return !value.empty() && value.size() <= 64 && lower_letter(value.front()) &&
           std::all_of(value.begin(), value.end(), [](char ch) {
               return lower_letter(ch) || digit(ch) || ch == '_' || ch == '-';
           });
}

bool valid_operation_id(std::string_view value) {
    return !value.empty() && value.size() <= 64 &&
           std::all_of(value.begin(), value.end(), [](char ch) {
               return lower_letter(ch) || (ch >= 'A' && ch <= 'Z') || digit(ch) || ch == '_' || ch == '-' || ch == '.';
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

std::optional<BindingDigest> compute_binding_digest(
    const CredentialSlotRecord& record, const SlotFiles& files) {
    std::string canonical;
    canonical.reserve(512);
    canonical += "sbk-cred-binding-v2|";
    canonical += std::to_string(record.generation);
    canonical.push_back('|');
    canonical += record.credential_ref;
    canonical.push_back('|');
    canonical += record.trust_ref;
    canonical.push_back('|');
    canonical += record.local_identity;
    canonical.push_back('|');
    canonical += record.issuer_policy_id;
    canonical.push_back('|');
    canonical += std::to_string(record.issuer_policy_revision);
    for (std::size_t pos = 0; pos < files.total_files(); ++pos) {
        const auto idx = files.index_for_slot_position(pos);
        canonical.push_back('|');
        canonical += material_names[idx];
        canonical.push_back('=');
        canonical += hex_digest(files.digests[idx]);
    }
    return hash_blob(canonical);
}

std::optional<Manifest> parse_manifest(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > manifest_limit || bytes.starts_with("\xef\xbb\xbf") ||
        bytes.find('\0') != bytes.npos) {
        return std::nullopt;
    }
    try {
        std::array<std::set<std::string>, 5> keys;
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
        if (!json.is_object() || !json.contains("format") || !json.contains("revision")) {
            return std::nullopt;
        }
        const auto format = unsigned_number(json.at("format"));
        const auto revision = unsigned_number(json.at("revision"));
        if (revision == 0 || revision == std::numeric_limits<CredentialRevision>::max()) {
            return std::nullopt;
        }

        Manifest manifest{};
        manifest.snapshot.revision = revision;

        if (format == format_version_v1) {
            require_fields(json, {"format", "revision", "staged"});
            manifest.snapshot.format_version = format_version_v1;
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
        }

        if (format != format_version_v2) {
            return std::nullopt;
        }

        require_fields(json, {"format", "revision", "staged", "active", "previous", "trial", "revocations"});
        manifest.snapshot.format_version = format_version_v2;
        parse_slot_v2(json.at("staged"), revision, manifest.snapshot.staged_v2, manifest.staged_files);
        parse_slot_v2(json.at("active"), revision, manifest.snapshot.active, manifest.active_files);
        parse_slot_v2(json.at("previous"), revision, manifest.snapshot.previous, manifest.previous_files);

        if (manifest.snapshot.staged_v2) {
            const auto& s = *manifest.snapshot.staged_v2;
            manifest.snapshot.staged = StagedCredential{
                s.generation, s.credential_ref, s.trust_ref, s.local_identity, s.validation};
        }

        // Generations across slots must be strictly distinct.
        std::set<CredentialRevision> gens;
        for (const auto* slot : {manifest.snapshot.staged_v2 ? &*manifest.snapshot.staged_v2 : nullptr,
                                 manifest.snapshot.active ? &*manifest.snapshot.active : nullptr,
                                 manifest.snapshot.previous ? &*manifest.snapshot.previous : nullptr}) {
            if (slot && !gens.insert(slot->generation).second) {
                return std::nullopt;
            }
        }

        const auto& trial_node = json.at("trial");
        if (!trial_node.is_null()) {
            require_fields(trial_node, {"generation", "operation_id", "config_revision", "binding_digest"});
            TrialIntent intent{};
            intent.generation = unsigned_number(trial_node.at("generation"));
            intent.operation_id = trial_node.at("operation_id").get<std::string>();
            intent.config_revision = unsigned_number(trial_node.at("config_revision"));
            intent.binding_digest = decode_digest(trial_node.at("binding_digest"));
            if (!valid_operation_id(intent.operation_id) ||
                !manifest.snapshot.staged_v2 ||
                manifest.snapshot.staged_v2->generation != intent.generation ||
                manifest.snapshot.staged_v2->binding_digest != intent.binding_digest) {
                return std::nullopt;
            }
            manifest.snapshot.trial = std::move(intent);
        }

        const auto& rev_node = json.at("revocations");
        if (!rev_node.is_array() || rev_node.size() > CredentialStore::max_revocations) {
            return std::nullopt;
        }
        for (const auto& entry : rev_node) {
            require_fields(entry, {"generation", "leaf_sha256", "revoked_at_revision"});
            RevocationTombstone tomb{};
            tomb.generation = unsigned_number(entry.at("generation"));
            tomb.leaf_sha256 = decode_digest(entry.at("leaf_sha256"));
            tomb.revoked_at_revision = unsigned_number(entry.at("revoked_at_revision"));
            if (tomb.generation < 2 || tomb.revoked_at_revision > revision) {
                return std::nullopt;
            }
            manifest.snapshot.revocations.push_back(tomb);
        }

        if (manifest.snapshot.trial) {
            manifest.snapshot.binding_digest = manifest.snapshot.trial->binding_digest;
        } else if (manifest.snapshot.active) {
            manifest.snapshot.binding_digest = manifest.snapshot.active->binding_digest;
        }
        return manifest;
    } catch (const Json::exception&) {
        return std::nullopt;
    } catch (const InvalidManifest&) {
        return std::nullopt;
    }
}

std::string serialize_manifest(const Manifest& manifest) {
    if (manifest.snapshot.format_version == format_version_v1) {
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
        const Json json{{"format", format_version_v1}, {"revision", manifest.snapshot.revision},
                        {"staged", std::move(node)}};
        return json.dump() + '\n';
    }

    Json trial = nullptr;
    if (const auto& t = manifest.snapshot.trial) {
        trial = {
            {"generation", t->generation},
            {"operation_id", t->operation_id},
            {"config_revision", t->config_revision},
            {"binding_digest", hex_digest(t->binding_digest)},
        };
    }
    Json revocations = Json::array();
    for (const auto& r : manifest.snapshot.revocations) {
        revocations.push_back({
            {"generation", r.generation},
            {"leaf_sha256", hex_digest(r.leaf_sha256)},
            {"revoked_at_revision", r.revoked_at_revision},
        });
    }
    const Json json{
        {"format", format_version_v2},
        {"revision", manifest.snapshot.revision},
        {"staged", serialize_slot_v2(manifest.snapshot.staged_v2, manifest.staged_files)},
        {"active", serialize_slot_v2(manifest.snapshot.active, manifest.active_files)},
        {"previous", serialize_slot_v2(manifest.snapshot.previous, manifest.previous_files)},
        {"trial", std::move(trial)},
        {"revocations", std::move(revocations)},
    };
    return json.dump() + '\n';
}

}  // namespace sbk::edge::vpn::detail
