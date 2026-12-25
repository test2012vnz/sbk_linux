#include <sbk_edge/commissioning/commissioning_engine.hpp>

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <unordered_map>

namespace sbk::edge::commissioning {
namespace {

using json = nlohmann::json;

constexpr std::size_t kSha256HexLength = 64;
constexpr std::size_t kMaxReportBytes = 1U << 20;  // chặn input verify quá lớn
constexpr const char* kBindingDigestDomain = "sbk.commissioning.binding.v1";

bool text_ok(std::string_view value, bool allow_empty) noexcept {
    if (value.size() > kMaxEndpointFieldLength) return false;
    if (value.empty()) return allow_empty;
    return std::none_of(value.begin(), value.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20U || u == 0x7FU;
    });
}

bool role_valid(DeviceRole role) noexcept {
    switch (role) {
        case DeviceRole::pcc_meter:
        case DeviceRole::pv_inverter:
        case DeviceRole::bess_pcs:
        case DeviceRole::weather_sensor:
            return true;
    }
    return false;
}

bool limits_valid(const CommissioningLimits& limits) noexcept {
    return limits.max_devices > 0 && limits.max_devices_per_rs485_bus > 0 && limits.max_rtt_ms > 0 &&
           limits.min_consecutive_good_cycles > 0 && std::isfinite(limits.power_tolerance_ratio) &&
           limits.power_tolerance_ratio >= 0.0 && limits.power_tolerance_ratio <= 1.0;
}

std::string hex_lower(const unsigned char* data, std::size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out(size * 2U, '0');
    for (std::size_t i = 0; i < size; ++i) {
        out[2U * i] = digits[data[i] >> 4U];
        out[2U * i + 1U] = digits[data[i] & 0x0FU];
    }
    return out;
}

// SHA-256 hex thường; chuỗi rỗng khi OpenSSL lỗi (không bao giờ trả hash giả).
std::string sha256_hex(std::string_view bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != 32U) {
        return {};
    }
    return hex_lower(digest.data(), size);
}

std::string canonical_dump(const json& value) {
    return value.dump(-1, ' ', false, json::error_handler_t::replace);
}

json binding_json(const DeviceBinding& b) {
    json item = {{"device_id", b.device_id},
                 {"role", device_role_name(b.role)},
                 {"profile_id", b.profile_id},
                 {"profile_version", b.profile_version},
                 {"transport", b.transport == EndpointTransport::rs485 ? "rs485" : "modbus_tcp"},
                 {"unit_id", b.unit_id},
                 {"rated_kw", b.rated_kw == 0.0 ? 0.0 : b.rated_kw}};
    if (b.transport == EndpointTransport::rs485) {
        item["bus_id"] = b.bus_id;
    } else {
        item["host"] = b.host;
        item["port"] = b.port;
    }
    return item;
}

std::string compute_binding_digest(const std::string& hardware_profile_hash,
                                   const std::vector<DeviceBinding>& sorted_bindings) {
    json list = json::array();
    for (const DeviceBinding& b : sorted_bindings) list.push_back(binding_json(b));
    const json root = {{"domain", kBindingDigestDomain},
                       {"hardware_profile_hash", hardware_profile_hash},
                       {"bindings", std::move(list)}};
    return sha256_hex(canonical_dump(root));
}

bool is_hex_lower(std::string_view value) noexcept {
    return std::all_of(value.begin(), value.end(),
                       [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool pv_like(DeviceRole role) noexcept { return role == DeviceRole::pv_inverter; }

}  // namespace

const char* device_role_name(DeviceRole role) noexcept {
    switch (role) {
        case DeviceRole::pcc_meter: return "pcc_meter";
        case DeviceRole::pv_inverter: return "pv_inverter";
        case DeviceRole::bess_pcs: return "bess_pcs";
        case DeviceRole::weather_sensor: return "weather_sensor";
    }
    return "unknown";
}

const char* binding_error_name(BindingError error) noexcept {
    switch (error) {
        case BindingError::none: return "none";
        case BindingError::invalid_limits: return "invalid_limits";
        case BindingError::invalid_hardware_profile_hash: return "invalid_hardware_profile_hash";
        case BindingError::empty_bindings: return "empty_bindings";
        case BindingError::empty_device_id: return "empty_device_id";
        case BindingError::empty_profile_id: return "empty_profile_id";
        case BindingError::invalid_field: return "invalid_field";
        case BindingError::invalid_endpoint: return "invalid_endpoint";
        case BindingError::invalid_rated_kw: return "invalid_rated_kw";
        case BindingError::duplicate_device_id: return "duplicate_device_id";
        case BindingError::duplicate_endpoint: return "duplicate_endpoint";
        case BindingError::unknown_bus_id: return "unknown_bus_id";
        case BindingError::max_devices_exceeded: return "max_devices_exceeded";
        case BindingError::max_devices_per_bus_exceeded: return "max_devices_per_bus_exceeded";
    }
    return "unknown";
}

const char* gate_status_name(GateStatus status) noexcept {
    switch (status) {
        case GateStatus::pending: return "pending";
        case GateStatus::passed: return "passed";
        case GateStatus::invalidated: return "invalidated";
    }
    return "unknown";
}

const char* preflight_outcome_name(PreflightOutcome outcome) noexcept {
    switch (outcome) {
        case PreflightOutcome::passed: return "passed";
        case PreflightOutcome::rejected_quality: return "rejected_quality";
        case PreflightOutcome::rejected_stale: return "rejected_stale";
        case PreflightOutcome::rejected_unit_sign_unverified: return "rejected_unit_sign_unverified";
        case PreflightOutcome::rejected_rtt: return "rejected_rtt";
        case PreflightOutcome::unknown_device: return "unknown_device";
        case PreflightOutcome::no_bindings: return "no_bindings";
    }
    return "unknown";
}

const char* shadow_outcome_name(ShadowOutcome outcome) noexcept {
    switch (outcome) {
        case ShadowOutcome::good_cycle: return "good_cycle";
        case ShadowOutcome::bad_cycle_reset: return "bad_cycle_reset";
        case ShadowOutcome::preflight_not_passed: return "preflight_not_passed";
        case ShadowOutcome::no_bindings: return "no_bindings";
    }
    return "unknown";
}

CommissioningEngine::CommissioningEngine(CommissioningLimits limits) : limits_(std::move(limits)) {}

BindingResult CommissioningEngine::set_bindings(std::string hardware_profile_hash,
                                                std::vector<DeviceBinding> bindings,
                                                std::uint64_t now_ms) {
    const auto reject = [](BindingError error, std::string detail = {}) {
        BindingResult result;
        result.error = error;
        result.detail = std::move(detail);
        return result;
    };
    if (!limits_valid(limits_)) return reject(BindingError::invalid_limits);
    if (hardware_profile_hash.empty() || !text_ok(hardware_profile_hash, false)) {
        return reject(BindingError::invalid_hardware_profile_hash);
    }
    if (bindings.empty()) return reject(BindingError::empty_bindings);
    if (bindings.size() > limits_.max_devices) return reject(BindingError::max_devices_exceeded);

    const std::set<std::string> allowed_buses(limits_.allowed_bus_ids.begin(), limits_.allowed_bus_ids.end());
    std::set<std::string> device_ids;
    std::set<std::string> endpoint_keys;
    std::map<std::string, std::size_t> per_bus;
    for (const DeviceBinding& b : bindings) {
        if (b.device_id.empty()) return reject(BindingError::empty_device_id);
        if (b.profile_id.empty()) return reject(BindingError::empty_profile_id, b.device_id);
        if (!text_ok(b.device_id, false) || !text_ok(b.profile_id, false) ||
            !text_ok(b.profile_version, false) || !role_valid(b.role)) {
            return reject(BindingError::invalid_field, b.device_id);
        }
        const Endpoint endpoint = b.endpoint();
        if (!endpoint_valid(endpoint)) return reject(BindingError::invalid_endpoint, b.device_id);
        if (!std::isfinite(b.rated_kw) || b.rated_kw < 0.0) {
            return reject(BindingError::invalid_rated_kw, b.device_id);
        }
        if (!device_ids.insert(b.device_id).second) {
            return reject(BindingError::duplicate_device_id, b.device_id);
        }
        if (!endpoint_keys.insert(endpoint_key(endpoint)).second) {
            return reject(BindingError::duplicate_endpoint, b.device_id);
        }
        if (b.transport == EndpointTransport::rs485) {
            if (!allowed_buses.contains(b.bus_id)) return reject(BindingError::unknown_bus_id, b.device_id);
            if (++per_bus[b.bus_id] > limits_.max_devices_per_rs485_bus) {
                return reject(BindingError::max_devices_per_bus_exceeded, b.bus_id);
            }
        }
    }

    std::sort(bindings.begin(), bindings.end(),
              [](const DeviceBinding& a, const DeviceBinding& b) { return a.device_id < b.device_id; });
    std::string digest = compute_binding_digest(hardware_profile_hash, bindings);
    if (digest.empty()) return reject(BindingError::invalid_field, "digest_unavailable");

    std::lock_guard lock(mutex_);
    last_update_ms_ = now_ms;
    BindingResult result;
    result.ok = true;
    result.binding_digest = digest;
    if (digest == binding_digest_) return result;  // cùng nội dung: không đổi gì

    const bool had_state = !binding_digest_.empty();
    hardware_profile_hash_ = std::move(hardware_profile_hash);
    binding_digest_ = std::move(digest);
    devices_.clear();
    devices_.reserve(bindings.size());
    for (DeviceBinding& b : bindings) devices_.push_back(DeviceRecord{std::move(b), false, 0, {}});
    consecutive_good_cycles_ = 0;
    // Binding đổi: gate cũ không còn hiệu lực cho tới khi chạy lại trên binding mới.
    preflight_invalidated_ = had_state;
    shadow_invalidated_ = had_state;
    result.digest_changed = had_state;
    return result;
}

bool CommissioningEngine::preflight_passed_locked() const noexcept {
    return !devices_.empty() && std::all_of(devices_.begin(), devices_.end(),
                                            [](const DeviceRecord& d) { return d.preflight_passed; });
}

bool CommissioningEngine::shadow_passed_locked() const noexcept {
    return preflight_passed_locked() && consecutive_good_cycles_ >= limits_.min_consecutive_good_cycles;
}

PreflightOutcome CommissioningEngine::record_preflight_sample(std::string_view device_id,
                                                              const PreflightSample& sample,
                                                              std::uint64_t now_ms) {
    std::lock_guard lock(mutex_);
    if (devices_.empty()) return PreflightOutcome::no_bindings;
    const auto it = std::find_if(devices_.begin(), devices_.end(),
                                 [&](const DeviceRecord& d) { return d.binding.device_id == device_id; });
    if (it == devices_.end()) return PreflightOutcome::unknown_device;
    last_update_ms_ = now_ms;

    PreflightOutcome outcome = PreflightOutcome::passed;
    if (sample.quality != domain::PointQuality::good) {
        outcome = PreflightOutcome::rejected_quality;
    } else if (sample.stale) {
        outcome = PreflightOutcome::rejected_stale;
    } else if (!sample.unit_and_sign_verified) {
        outcome = PreflightOutcome::rejected_unit_sign_unverified;
    } else if (sample.read_rtt_ms > limits_.max_rtt_ms) {
        outcome = PreflightOutcome::rejected_rtt;
    }
    it->preflight_passed = outcome == PreflightOutcome::passed;
    it->preflight_rtt_ms = sample.read_rtt_ms;
    it->preflight_reason = it->preflight_passed ? std::string{} : preflight_outcome_name(outcome);
    if (!it->preflight_passed) consecutive_good_cycles_ = 0;  // shadow phải chạy lại
    if (preflight_passed_locked()) preflight_invalidated_ = false;
    return outcome;
}

ShadowOutcome CommissioningEngine::record_shadow_cycle(const ShadowObservation& observation,
                                                       std::uint64_t now_ms) {
    std::lock_guard lock(mutex_);
    if (devices_.empty()) return ShadowOutcome::no_bindings;
    last_update_ms_ = now_ms;
    if (!preflight_passed_locked()) {
        consecutive_good_cycles_ = 0;
        return ShadowOutcome::preflight_not_passed;
    }

    const auto bad_cycle = [&] {
        consecutive_good_cycles_ = 0;
        return ShadowOutcome::bad_cycle_reset;
    };
    if (observation.devices.size() != devices_.size()) return bad_cycle();
    std::unordered_map<std::string_view, const ShadowDeviceSample*> samples;
    for (const ShadowDeviceSample& s : observation.devices) {
        if (!samples.emplace(s.device_id, &s).second) return bad_cycle();
    }

    const double ratio = limits_.power_tolerance_ratio;
    double pv_total_kw = 0.0;
    double pv_rated_total_kw = 0.0;
    for (const DeviceRecord& record : devices_) {
        const auto found = samples.find(record.binding.device_id);
        if (found == samples.end()) return bad_cycle();
        const ShadowDeviceSample& s = *found->second;
        if (s.quality != domain::PointQuality::good || s.stale || s.communication_error) return bad_cycle();
        if (record.binding.role == DeviceRole::weather_sensor) continue;  // không có công suất
        if (!s.active_power_kw.has_value() || !std::isfinite(*s.active_power_kw)) return bad_cycle();
        const double p = *s.active_power_kw;
        const double rated = record.binding.rated_kw;
        const double tolerance = rated * ratio;
        if (std::fabs(p) > rated + tolerance) return bad_cycle();
        if (pv_like(record.binding.role)) {
            if (p < -tolerance) return bad_cycle();  // PV không được hút công suất
            pv_total_kw += p;
            pv_rated_total_kw += rated;
        }
    }
    if (pv_total_kw > pv_rated_total_kw * (1.0 + ratio)) return bad_cycle();

    if (consecutive_good_cycles_ < std::numeric_limits<std::size_t>::max()) ++consecutive_good_cycles_;
    if (shadow_passed_locked()) shadow_invalidated_ = false;
    return ShadowOutcome::good_cycle;
}

CommissioningStatus CommissioningEngine::status_locked() const {
    CommissioningStatus status;
    status.hardware_profile_hash = hardware_profile_hash_;
    status.binding_digest = binding_digest_;
    const bool bound = !devices_.empty();
    const bool preflight_ok = preflight_passed_locked();
    const bool shadow_ok = shadow_passed_locked();
    status.inventory = bound ? GateStatus::passed : GateStatus::pending;
    status.preflight = preflight_ok ? GateStatus::passed
                                    : (preflight_invalidated_ ? GateStatus::invalidated : GateStatus::pending);
    status.shadow = shadow_ok ? GateStatus::passed
                              : (shadow_invalidated_ ? GateStatus::invalidated : GateStatus::pending);
    if (status.preflight == GateStatus::invalidated || status.shadow == GateStatus::invalidated) {
        status.invalidation_reason = "binding_changed";
    }
    status.consecutive_good_cycles = consecutive_good_cycles_;
    status.required_good_cycles = limits_.min_consecutive_good_cycles;
    status.control_enable_eligible = bound && preflight_ok && shadow_ok;
    status.last_update_ms = last_update_ms_;
    status.devices.reserve(devices_.size());
    for (const DeviceRecord& d : devices_) {
        status.devices.push_back(DeviceGateState{d.binding.device_id, d.preflight_passed,
                                                 d.preflight_rtt_ms, d.preflight_reason});
    }
    return status;
}

bool CommissioningEngine::control_enable_eligible() const {
    std::lock_guard lock(mutex_);
    return !devices_.empty() && preflight_passed_locked() && shadow_passed_locked();
}

CommissioningStatus CommissioningEngine::status() const {
    std::lock_guard lock(mutex_);
    return status_locked();
}

std::optional<std::string> CommissioningEngine::export_report_json(std::string_view site_id,
                                                                   std::string_view report_id,
                                                                   std::string_view generated_at_utc) const {
    if (site_id.empty() || report_id.empty() || generated_at_utc.empty() || generated_at_utc.back() != 'Z' ||
        !text_ok(site_id, false) || !text_ok(report_id, false) || !text_ok(generated_at_utc, false)) {
        return std::nullopt;
    }
    json root;
    {
        std::lock_guard lock(mutex_);
        const CommissioningStatus status = status_locked();
        const auto gate = [&](GateStatus value) {
            json g = {{"status", gate_status_name(value)}};
            if (value == GateStatus::invalidated) g["reason"] = status.invalidation_reason;
            return g;
        };
        json devices = json::array();
        for (const DeviceRecord& d : devices_) {
            json item = binding_json(d.binding);
            item["preflight"] = {{"passed", d.preflight_passed},
                                 {"rtt_ms", d.preflight_rtt_ms},
                                 {"reason", d.preflight_reason}};
            devices.push_back(std::move(item));
        }
        root = {{"schema_version", 1},
                {"report_id", std::string(report_id)},
                {"site_id", std::string(site_id)},
                {"generated_at_utc", std::string(generated_at_utc)},
                {"hardware_profile_hash", status.hardware_profile_hash},
                {"binding_digest", status.binding_digest},
                {"control_enable_eligible", status.control_enable_eligible},
                {"gates",
                 {{"inventory", gate(status.inventory)},
                  {"preflight", gate(status.preflight)},
                  {"shadow", [&] {
                       json g = gate(status.shadow);
                       g["consecutive_good_cycles"] = status.consecutive_good_cycles;
                       g["required_good_cycles"] = status.required_good_cycles;
                       return g;
                   }()}}},
                {"devices", std::move(devices)}};
    }
    const std::string hash = sha256_hex(canonical_dump(root));
    if (hash.empty()) return std::nullopt;
    root["report_sha256"] = hash;
    return canonical_dump(root);
}

bool verify_commissioning_report_hash(std::string_view report_json) {
    if (report_json.empty() || report_json.size() > kMaxReportBytes) return false;
    json root = json::parse(report_json.begin(), report_json.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) return false;
    const auto schema = root.find("schema_version");
    if (schema == root.end() || !schema->is_number_integer() || schema->get<std::int64_t>() != 1) return false;
    const auto stored_it = root.find("report_sha256");
    if (stored_it == root.end() || !stored_it->is_string()) return false;
    const std::string stored = stored_it->get<std::string>();
    if (stored.size() != kSha256HexLength || !is_hex_lower(stored)) return false;
    root.erase("report_sha256");
    const std::string expected = sha256_hex(canonical_dump(root));
    if (expected.size() != kSha256HexLength) return false;
    return CRYPTO_memcmp(expected.data(), stored.data(), kSha256HexLength) == 0;
}

}  // namespace sbk::edge::commissioning
