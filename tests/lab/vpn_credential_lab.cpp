#include "credential_manifest.hpp"

#include <sbk_edge/platform/linux/durable_files.hpp>

#include <algorithm>
#include <charconv>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {

using namespace sbk::edge;
using vpn::CredentialRevision;
using vpn::CredentialStoreStatus;
using Json = nlohmann::json;

constexpr std::array<std::string_view, vpn::CredentialLimits::ca_count_per_group> anchor_names{
    "anchor-1", "anchor-2", "anchor-3", "anchor-4"};

std::string_view name(CredentialStoreStatus status) {
    switch (status) {
        case CredentialStoreStatus::ok: return "ok";
        case CredentialStoreStatus::not_initialized: return "not_initialized";
        case CredentialStoreStatus::conflict: return "conflict";
        case CredentialStoreStatus::staged_exists: return "staged_exists";
        case CredentialStoreStatus::nothing_staged: return "nothing_staged";
        case CredentialStoreStatus::invalid_reference: return "invalid_reference";
        case CredentialStoreStatus::rejected_material: return "rejected_material";
        case CredentialStoreStatus::capacity: return "capacity";
        case CredentialStoreStatus::recovery_required: return "recovery_required";
        case CredentialStoreStatus::io_error: return "io_error";
        case CredentialStoreStatus::indeterminate: return "indeterminate";
        case CredentialStoreStatus::cleanup_pending: return "cleanup_pending";
    }
    return "internal_error";
}

std::string_view name(vpn::CredentialValidationError error) {
    using Error = vpn::CredentialValidationError;
    switch (error) {
        case Error::input_limit: return "input_limit";
        case Error::missing_material: return "missing_material";
        case Error::missing_trust_anchors: return "missing_trust_anchors";
        case Error::invalid_identity: return "invalid_identity";
        case Error::untrusted_time: return "untrusted_time";
        case Error::malformed_certificate: return "malformed_certificate";
        case Error::malformed_private_key: return "malformed_private_key";
        case Error::trailing_data: return "trailing_data";
        case Error::encrypted_private_key: return "encrypted_private_key";
        case Error::unsupported_key: return "unsupported_key";
        case Error::unsupported_signature: return "unsupported_signature";
        case Error::invalid_certificate_usage: return "invalid_certificate_usage";
        case Error::identity_mismatch: return "identity_mismatch";
        case Error::key_mismatch: return "key_mismatch";
        case Error::certificate_not_yet_valid: return "certificate_not_yet_valid";
        case Error::certificate_expired: return "certificate_expired";
        case Error::untrusted_chain: return "untrusted_chain";
        case Error::internal_error: return "internal_error";
    }
    return "internal_error";
}

int fail(std::string_view status) {
    std::cout << Json{{"status", status}}.dump() << '\n';
    return 1;
}

int show(vpn::CredentialStore& store, vpn::CredentialStoreResult result = {}) {
    if (!result.ok()) {
        Json error{{"status", name(result.status)}};
        if (result.validation_error) {
            error["validation"] = name(*result.validation_error);
        }
        std::cout << error.dump() << '\n';
        return 1;
    }
    const auto* snapshot = store.inspect();
    if (!snapshot) {
        return fail("recovery_required");
    }
    Json output{{"status", "ok"}, {"revision", snapshot->revision}, {"state", "empty"}};
    if (snapshot->revision == 0) {
        output["state"] = "uninitialized";
    } else if (const auto& staged = snapshot->staged) {
        output["state"] = "staged";
        output["generation"] = staged->generation;
        output["credential_ref"] = staged->credential_ref;
        output["trust_ref"] = staged->trust_ref;
        output["valid_until_utc"] = staged->validation.valid_until_utc.time_since_epoch().count();
    }
    std::cout << output.dump() << '\n';
    return 0;
}

template <typename Number>
bool parse_decimal(std::string_view text, Number& value) {
    if (text.empty()) {
        return false;
    }
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

struct InputInventory {
    std::size_t count{};
    std::uint64_t bytes{};
};

template <std::size_t Count>
std::optional<InputInventory> input_inventory(platform::DurableFiles& input,
    const std::array<std::string_view, Count>& names, std::size_t minimum) {
    const auto listing = input.list("", names.size() + 1);
    if (!listing.ok()) {
        return std::nullopt;
    }
    std::array<bool, Count> present{};
    InputInventory result;
    for (const auto& entry : listing.entries) {
        if (entry.name == "owner.lock" && !entry.directory) {
            continue;
        }
        const auto match = std::find(names.begin(), names.end(), entry.name);
        if (entry.directory || match == names.end() || entry.bytes == 0) {
            return std::nullopt;
        }
        const auto index = static_cast<std::size_t>(match - names.begin());
        const auto limit = entry.name == "key" ? vpn::CredentialLimits::private_key_bytes :
                                                 vpn::CredentialLimits::certificate_bytes;
        if (entry.bytes > limit) {
            return std::nullopt;
        }
        present[index] = true;
        ++result.count;
        result.bytes += entry.bytes;
    }
    if (result.count < minimum ||
        !std::all_of(present.begin(), present.begin() + static_cast<std::ptrdiff_t>(result.count),
                     [](bool file_exists) { return file_exists; })) {
        return std::nullopt;
    }
    return result;
}

int stage(vpn::CredentialStore& store, CredentialRevision expected, const char* const argv[]) {
    const auto* snapshot = store.inspect();
    if (!snapshot || snapshot->revision != expected) {
        return fail("conflict");
    }
    if (expected == 0 || snapshot->staged) {
        return fail(expected == 0 ? "not_initialized" : "staged_exists");
    }
    std::int64_t utc = 0;
    if (!vpn::detail::valid_reference(argv[4]) || !vpn::detail::valid_reference(argv[5]) ||
        !parse_decimal(argv[7], utc)) {
        return fail("usage");
    }
    auto input = platform::linux::open_durable_files(argv[8]);
    auto issuers = platform::linux::open_durable_files(argv[9]);
    if (!input.ok() || !issuers.ok()) {
        return fail("input_unavailable");
    }
    const auto candidate = input_inventory(*input.files, vpn::detail::material_names, 2);
    const auto issuer = input_inventory(*issuers.files, anchor_names, 1);
    const std::string_view identity = argv[6];
    if (!candidate || !issuer || identity.size() > 253 ||
        candidate->bytes + issuer->bytes + identity.size() > vpn::CredentialLimits::total_bytes) {
        return fail("invalid_input_inventory");
    }

    auto leaf = input.files->read("leaf", vpn::CredentialLimits::certificate_bytes);
    if (!leaf.ok()) {
        return fail("input_unavailable");
    }
    vpn::CredentialKeyBuffer key;
    const auto key_read = input.files->read_into("key", key.buffer());
    if (!key_read.ok()) {
        return fail("input_unavailable");
    }
    std::array<std::string, vpn::CredentialLimits::ca_count_per_group> intermediate_bytes;
    std::array<std::string, vpn::CredentialLimits::ca_count_per_group> anchor_bytes;
    std::array<std::string_view, vpn::CredentialLimits::ca_count_per_group> intermediates{};
    std::array<std::string_view, vpn::CredentialLimits::ca_count_per_group> anchors{};
    const auto intermediate_count = candidate->count - 2;
    for (std::size_t i = 0; i < intermediate_count; ++i) {
        auto material = input.files->read(vpn::detail::material_names[i + 2], vpn::CredentialLimits::certificate_bytes);
        if (!material.ok()) {
            return fail("input_unavailable");
        }
        intermediate_bytes[i] = std::move(material.bytes);
        intermediates[i] = intermediate_bytes[i];
    }
    for (std::size_t i = 0; i < issuer->count; ++i) {
        auto material = issuers.files->read(anchor_names[i], vpn::CredentialLimits::certificate_bytes);
        if (!material.ok()) {
            return fail("input_unavailable");
        }
        anchor_bytes[i] = std::move(material.bytes);
        anchors[i] = anchor_bytes[i];
    }
    const vpn::CredentialMaterialView material{
        leaf.bytes, {key.buffer().data(), key_read.bytes}, std::span{intermediates}.first(intermediate_count)};
    const vpn::CredentialValidationPolicy policy{
        std::span{anchors}.first(issuer->count), identity, std::chrono::sys_seconds{std::chrono::seconds{utc}}};
    return show(store, store.stage(expected, argv[4], argv[5], material, policy));
}

int run(int argc, const char* const argv[]) {
    if (argc < 3) {
        return fail("usage");
    }
    const std::string_view action = argv[1];
    const bool known = ((action == "init" || action == "inspect") && argc == 3) ||
                       (action == "discard" && argc == 4) || (action == "stage" && argc == 10);
    CredentialRevision expected = 0;
    if (!known || (argc >= 4 && !parse_decimal(argv[3], expected))) {
        return fail("usage");
    }
    if (::getuid() != ::geteuid() || ::getgid() != ::getegid() ||
        ::prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) != 0) {
        return fail("local_policy");
    }
    ::umask(0077);
    auto root = platform::linux::open_durable_files(argv[2]);
    if (!root.ok()) {
        return fail(root.error == platform::FileError::locked ? "owner_locked" : "root_unavailable");
    }
    auto opened = vpn::CredentialStore::open(std::move(root.files));
    if (!opened.store) {
        return fail(name(opened.status));
    }
    auto& store = *opened.store;
    if (action == "init") {
        return show(store, store.initialize(0));
    }
    if (action == "discard") {
        return show(store, store.discard(expected));
    }
    if (action == "stage") {
        return stage(store, expected, argv);
    }
    return show(store);
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        return run(argc, argv);
    } catch (const std::exception&) {
        return fail("internal_error");
    }
}
