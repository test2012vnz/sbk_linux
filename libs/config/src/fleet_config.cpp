#include <sbk_edge/config/fleet_config.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <memory>
#include <set>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;

constexpr std::array<std::string_view, 5> allowed_sections{
    "site", "storage", "polling", "alerts", "control_policy"
};

constexpr std::array<std::string_view, 22> forbidden_key_tokens{
    "board_id", "board", "hardware", "hardware_profile", "hardware_sha256",
    "update_platform", "identity", "cloud_identity", "device_identity",
    "private_key", "secret", "token", "password", "passphrase", "psk",
    "vpn_credential", "ca_private", "signing_key", "store_id", "config_epoch",
    "ssh_key", "client_key"
};

bool is_lower_hex_64(std::string_view text) noexcept {
    if (text.size() != 64U) { return false; }
    return std::ranges::all_of(text, [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
}

std::string to_lower_ascii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

bool is_forbidden_key(std::string_view key) {
    const auto lower = to_lower_ascii(key);
    for (const auto token : forbidden_key_tokens) {
        if (lower == token || lower.find(token) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool is_allowed_section(std::string_view key) noexcept {
    return std::ranges::any_of(allowed_sections, [&](std::string_view allowed) { return allowed == key; });
}

std::optional<std::string> sha256_hex(std::string_view bytes) {
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex2(ctx.get(), EVP_sha256(), nullptr) != 1 ||
        EVP_DigestUpdate(ctx.get(), bytes.data(), bytes.size()) != 1) {
        return std::nullopt;
    }
    std::array<unsigned char, 32> digest{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &size) != 1 || size != digest.size()) {
        return std::nullopt;
    }
    constexpr std::string_view hex = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (const auto byte : digest) {
        result.push_back(hex[static_cast<std::size_t>(byte >> 4U)]);
        result.push_back(hex[static_cast<std::size_t>(byte & 0x0fU)]);
    }
    return result;
}

struct ParseResult {
    std::optional<FleetConfigError> error;
    Json value;
};

ParseResult parse_strict_object(std::string_view bytes) {
    if (bytes.size() > max_fleet_document_bytes) {
        return {FleetConfigError::size_exceeded, {}};
    }
    bool depth_exceeded = false;
    bool duplicate_key = false;
    std::vector<std::set<std::string>> seen_keys;
    try {
        Json parsed = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
            if (depth > static_cast<int>(max_fleet_json_depth)) {
                depth_exceeded = true;
                return false;
            }
            if (event == Json::parse_event_t::object_start) {
                seen_keys.emplace_back();
            } else if (event == Json::parse_event_t::key) {
                if (!seen_keys.empty() && !seen_keys.back().insert(value.get<std::string>()).second) {
                    duplicate_key = true;
                    return false;
                }
            } else if (event == Json::parse_event_t::object_end) {
                if (!seen_keys.empty()) { seen_keys.pop_back(); }
            }
            return true;
        });
        if (depth_exceeded) { return {FleetConfigError::depth_exceeded, {}}; }
        if (duplicate_key || !parsed.is_object()) { return {FleetConfigError::invalid_json, {}}; }
        return {std::nullopt, std::move(parsed)};
    } catch (const Json::exception&) {
        if (depth_exceeded) { return {FleetConfigError::depth_exceeded, {}}; }
        return {FleetConfigError::invalid_json, {}};
    }
}

std::string escape_pointer_token(std::string_view token) {
    std::string out;
    out.reserve(token.size());
    for (const char ch : token) {
        if (ch == '~') { out += "~0"; }
        else if (ch == '/') { out += "~1"; }
        else { out.push_back(ch); }
    }
    return out;
}

std::optional<std::pair<FleetConfigError, std::string>> validate_document_policy(
    const Json& node, const std::string& path, bool top_level) {
    if (!node.is_object()) {
        if (node.is_array()) {
            for (std::size_t idx = 0; idx < node.size(); ++idx) {
                if (auto err = validate_document_policy(node[idx], path + "/" + std::to_string(idx), false)) {
                    return err;
                }
            }
        }
        return std::nullopt;
    }
    for (auto it = node.begin(); it != node.end(); ++it) {
        const auto& key = it.key();
        const std::string child_path = path + "/" + escape_pointer_token(key);
        if (is_forbidden_key(key)) {
            return std::make_pair(FleetConfigError::forbidden_identity_or_secret, child_path);
        }
        if (top_level && !is_allowed_section(key)) {
            return std::make_pair(FleetConfigError::disallowed_section, child_path);
        }
        if (auto err = validate_document_policy(it.value(), child_path, false)) {
            return err;
        }
    }
    return std::nullopt;
}

void merge_objects(Json& target, const Json& overlay) {
    for (auto it = overlay.begin(); it != overlay.end(); ++it) {
        const auto& key = it.key();
        if (it.value().is_object() && target.contains(key) && target[key].is_object()) {
            merge_objects(target[key], it.value());
        } else {
            target[key] = it.value();
        }
    }
}

void diff_recursive(const Json& reported, const Json& desired, const std::string& path,
    std::vector<DriftEntry>& entries, bool& truncated) {
    if (entries.size() >= max_fleet_drift_entries) {
        truncated = true;
        return;
    }
    if (reported.is_object() && desired.is_object()) {
        for (auto it = reported.begin(); it != reported.end(); ++it) {
            const std::string child = path + "/" + escape_pointer_token(it.key());
            if (!desired.contains(it.key())) {
                if (entries.size() >= max_fleet_drift_entries) { truncated = true; return; }
                entries.push_back({child, DriftKind::removed});
            } else {
                diff_recursive(it.value(), desired.at(it.key()), child, entries, truncated);
            }
        }
        for (auto it = desired.begin(); it != desired.end(); ++it) {
            if (!reported.contains(it.key())) {
                if (entries.size() >= max_fleet_drift_entries) { truncated = true; return; }
                entries.push_back({path + "/" + escape_pointer_token(it.key()), DriftKind::added});
            }
        }
        return;
    }
    if (reported != desired) {
        entries.push_back({path.empty() ? "/" : path, DriftKind::changed});
    }
}

}  // namespace

std::optional<std::string> compute_canonical_json_sha256(std::string_view json_bytes,
    std::string* canonical_out) {
    const auto parsed = parse_strict_object(json_bytes);
    if (parsed.error) { return std::nullopt; }
    const std::string canonical = parsed.value.dump();
    if (canonical.size() > max_fleet_document_bytes) { return std::nullopt; }
    auto digest = sha256_hex(canonical);
    if (!digest) { return std::nullopt; }
    if (canonical_out) { *canonical_out = canonical; }
    return digest;
}

DesiredConfigResult compose_desired_config(const FleetReportedState& reported,
    const FleetTemplate& templ, const std::optional<SiteOverride>& site_override) {
    DesiredConfigResult result;
    if (reported.board_model.empty() || reported.hardware_profile_id.empty() ||
        !is_lower_hex_64(reported.hardware_profile_sha256) || reported.config_schema_version == 0 ||
        reported.config_revision == 0 || templ.template_id.empty() || templ.allowed_board_models.empty()) {
        result.error = FleetConfigError::invalid_state;
        return result;
    }
    if (std::ranges::find(templ.allowed_board_models, reported.board_model) == templ.allowed_board_models.end()) {
        result.error = FleetConfigError::incompatible_board;
        return result;
    }
    if (templ.required_schema_version != reported.config_schema_version) {
        result.error = FleetConfigError::incompatible_schema;
        return result;
    }
    if (!templ.allowed_hardware_profiles.empty() &&
        std::ranges::find(templ.allowed_hardware_profiles, reported.hardware_profile_id) ==
            templ.allowed_hardware_profiles.end()) {
        result.error = FleetConfigError::incompatible_hardware_profile;
        return result;
    }

    auto base = parse_strict_object(templ.config_json);
    if (base.error) {
        result.error = base.error;
        return result;
    }
    if (auto err = validate_document_policy(base.value, "", true)) {
        result.error = err->first;
        result.offending_path = std::move(err->second);
        return result;
    }

    if (site_override) {
        if (site_override->site_id.empty()) {
            result.error = FleetConfigError::invalid_state;
            return result;
        }
        auto over = parse_strict_object(site_override->config_json);
        if (over.error) {
            result.error = over.error;
            return result;
        }
        if (auto err = validate_document_policy(over.value, "", true)) {
            result.error = err->first;
            result.offending_path = std::move(err->second);
            return result;
        }
        merge_objects(base.value, over.value);
    }

    const std::string canonical = base.value.dump();
    if (canonical.size() > max_fleet_document_bytes) {
        result.error = FleetConfigError::size_exceeded;
        return result;
    }
    auto digest = sha256_hex(canonical);
    if (!digest) {
        result.error = FleetConfigError::hash_failure;
        return result;
    }
    result.canonical_json = canonical;
    result.sha256 = std::move(*digest);
    return result;
}

DriftReport detect_config_drift(std::string_view reported_json, std::string_view desired_json) {
    DriftReport report;
    auto rep = parse_strict_object(reported_json);
    if (rep.error) { report.error = rep.error; return report; }
    auto des = parse_strict_object(desired_json);
    if (des.error) { report.error = des.error; return report; }
    if (auto err = validate_document_policy(rep.value, "", true)) {
        report.error = err->first;
        return report;
    }
    if (auto err = validate_document_policy(des.value, "", true)) {
        report.error = err->first;
        return report;
    }

    auto rep_hash = sha256_hex(rep.value.dump());
    auto des_hash = sha256_hex(des.value.dump());
    if (!rep_hash || !des_hash) {
        report.error = FleetConfigError::hash_failure;
        return report;
    }
    report.reported_sha256 = std::move(*rep_hash);
    report.desired_sha256 = std::move(*des_hash);
    diff_recursive(rep.value, des.value, "", report.entries, report.truncated);
    report.in_sync = report.entries.empty() && report.reported_sha256 == report.desired_sha256;
    return report;
}

FleetJobCoordinator::FleetJobCoordinator(FleetReportedState initial_state)
    : reported_(std::move(initial_state)) {
    if (reported_.board_model.empty() || reported_.hardware_profile_id.empty() ||
        !is_lower_hex_64(reported_.hardware_profile_sha256) || reported_.config_schema_version == 0 ||
        reported_.config_revision == 0) {
        return;
    }
    auto parsed = parse_strict_object(reported_.active_config_json);
    if (parsed.error || validate_document_policy(parsed.value, "", true)) {
        return;
    }
    std::string canonical = parsed.value.dump();
    auto digest = sha256_hex(canonical);
    if (!digest) { return; }
    if (!reported_.config_sha256.empty() && reported_.config_sha256 != *digest) {
        return;
    }
    reported_.active_config_json = std::move(canonical);
    reported_.config_sha256 = std::move(*digest);
    valid_ = true;
}

bool FleetJobCoordinator::notify_local_config_change(std::uint64_t new_revision, std::string_view new_config_json) {
    if (!valid_ || new_revision <= reported_.config_revision) { return false; }
    auto parsed = parse_strict_object(new_config_json);
    if (parsed.error || validate_document_policy(parsed.value, "", true)) { return false; }
    std::string canonical = parsed.value.dump();
    auto digest = sha256_hex(canonical);
    if (!digest) { return false; }
    reported_.config_revision = new_revision;
    reported_.active_config_json = std::move(canonical);
    reported_.config_sha256 = std::move(*digest);
    return true;
}

void FleetJobCoordinator::record_receipt(const FleetJobReceipt& receipt) {
    if (receipt_history_.size() >= max_fleet_receipt_history) {
        receipt_history_.pop_front();
    }
    receipt_history_.push_back(receipt);
    if (pending_reports_.size() >= max_fleet_pending_reports) {
        pending_reports_.pop_front();
    }
    pending_reports_.push_back(receipt);
}

FleetJobReceipt FleetJobCoordinator::process_job(const FleetConfigJob& job, std::int64_t now_utc_ms,
    bool utc_trusted, const ApplyCallback& apply_hook) {
    FleetJobReceipt receipt;
    receipt.job_id = job.job_id;
    receipt.fleet_generation = job.fleet_generation;
    receipt.config_revision_before = reported_.config_revision;
    receipt.config_revision_after = reported_.config_revision;
    receipt.config_sha256_after = reported_.config_sha256;
    receipt.processed_utc_ms = now_utc_ms;

    if (!valid_ || job.job_id.empty() || job.job_id.size() > 64U || job.fleet_generation == 0 ||
        job.expected_config_revision == 0 || !apply_hook) {
        receipt.outcome = FleetJobOutcome::rejected_invalid_payload;
        receipt.detail_error = FleetConfigError::invalid_state;
        return receipt;
    }

    // 1. Duplicate job check (idempotent replay returns prior outcome without re-applying).
    for (const auto& existing : receipt_history_) {
        if (existing.job_id == job.job_id) {
            FleetJobReceipt dup = existing;
            dup.outcome = FleetJobOutcome::duplicate_idempotent;
            return dup;
        }
    }

    // 2. Expiry & trusted UTC gate (blocks replaying expired jobs after long offline).
    if (!utc_trusted || job.expires_at_utc_ms <= 0 || now_utc_ms > job.expires_at_utc_ms) {
        receipt.outcome = FleetJobOutcome::rejected_expired;
        record_receipt(receipt);
        return receipt;
    }

    // 3. Monotonic fleet generation gate (blocks reordered / stale backend jobs).
    if (job.fleet_generation <= high_water_generation_) {
        receipt.outcome = FleetJobOutcome::rejected_reordered;
        record_receipt(receipt);
        return receipt;
    }

    // 4. Preflight template + override validation (board/schema/profile compatibility + identity/secret exclusion).
    const auto composed = compose_desired_config(reported_, job.templ, job.site_override);
    if (composed.error) {
        receipt.detail_error = *composed.error;
        receipt.detail_path = composed.offending_path;
        if (*composed.error == FleetConfigError::forbidden_identity_or_secret ||
            *composed.error == FleetConfigError::disallowed_section) {
            receipt.outcome = FleetJobOutcome::rejected_forbidden_field;
        } else if (*composed.error == FleetConfigError::incompatible_board ||
            *composed.error == FleetConfigError::incompatible_schema ||
            *composed.error == FleetConfigError::incompatible_hardware_profile) {
            receipt.outcome = FleetJobOutcome::rejected_incompatible;
        } else {
            receipt.outcome = FleetJobOutcome::rejected_invalid_payload;
        }
        record_receipt(receipt);
        return receipt;
    }

    // 5. CAS conflict check against local ConfigOwner revision & SHA-256.
    if (job.expected_config_revision != reported_.config_revision ||
        (job.expected_config_sha256 && *job.expected_config_sha256 != reported_.config_sha256)) {
        receipt.outcome = FleetJobOutcome::conflict_cas;
        record_receipt(receipt);
        return receipt;
    }

    // 6. Drift check: skip redundant commit when desired matches active config.
    if (composed.sha256 == reported_.config_sha256) {
        high_water_generation_ = job.fleet_generation;
        receipt.outcome = FleetJobOutcome::already_in_sync;
        record_receipt(receipt);
        return receipt;
    }

    // 7. Delegate atomic persistence to ConfigOwner apply hook; rollback preserves prior state.
    const std::uint64_t next_revision = reported_.config_revision + 1U;
    if (!apply_hook(composed.canonical_json, next_revision)) {
        receipt.outcome = FleetJobOutcome::rolled_back;
        record_receipt(receipt);
        return receipt;
    }

    reported_.config_revision = next_revision;
    reported_.active_config_json = composed.canonical_json;
    reported_.config_sha256 = composed.sha256;
    high_water_generation_ = job.fleet_generation;

    receipt.outcome = FleetJobOutcome::applied;
    receipt.config_revision_after = reported_.config_revision;
    receipt.config_sha256_after = reported_.config_sha256;
    record_receipt(receipt);
    return receipt;
}

bool FleetJobCoordinator::acknowledge_report(std::string_view job_id) {
    const auto it = std::ranges::find_if(pending_reports_, [&](const auto& item) { return item.job_id == job_id; });
    if (it == pending_reports_.end()) { return false; }
    pending_reports_.erase(it);
    return true;
}

std::string_view to_string(FleetConfigError err) noexcept {
    switch (err) {
        case FleetConfigError::invalid_state: return "invalid_state";
        case FleetConfigError::invalid_json: return "invalid_json";
        case FleetConfigError::size_exceeded: return "size_exceeded";
        case FleetConfigError::depth_exceeded: return "depth_exceeded";
        case FleetConfigError::incompatible_board: return "incompatible_board";
        case FleetConfigError::incompatible_schema: return "incompatible_schema";
        case FleetConfigError::incompatible_hardware_profile: return "incompatible_hardware_profile";
        case FleetConfigError::disallowed_section: return "disallowed_section";
        case FleetConfigError::forbidden_identity_or_secret: return "forbidden_identity_or_secret";
        case FleetConfigError::hash_failure: return "hash_failure";
    }
    return "invalid_state";
}

std::string_view to_string(DriftKind kind) noexcept {
    switch (kind) {
        case DriftKind::added: return "added";
        case DriftKind::removed: return "removed";
        case DriftKind::changed: return "changed";
    }
    return "changed";
}

std::string_view to_string(FleetJobOutcome outcome) noexcept {
    switch (outcome) {
        case FleetJobOutcome::applied: return "applied";
        case FleetJobOutcome::already_in_sync: return "already_in_sync";
        case FleetJobOutcome::duplicate_idempotent: return "duplicate_idempotent";
        case FleetJobOutcome::conflict_cas: return "conflict_cas";
        case FleetJobOutcome::rejected_reordered: return "rejected_reordered";
        case FleetJobOutcome::rejected_expired: return "rejected_expired";
        case FleetJobOutcome::rejected_incompatible: return "rejected_incompatible";
        case FleetJobOutcome::rejected_forbidden_field: return "rejected_forbidden_field";
        case FleetJobOutcome::rejected_invalid_payload: return "rejected_invalid_payload";
        case FleetJobOutcome::rolled_back: return "rolled_back";
    }
    return "rejected_invalid_payload";
}

}  // namespace sbk::edge::config
