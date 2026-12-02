#include <sbk_edge/config/time_config.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <new>
#include <unordered_set>
#include <vector>

namespace sbk::edge::config {
namespace {
using Json = nlohmann::json;
struct Rejected { TimePolicyError error; };
TimePolicyLoadResult fail(TimePolicyError error) { return {nullptr, error}; }
Json parse(std::string_view bytes) {
    if (bytes.find('\0') != bytes.npos) { throw Rejected{TimePolicyError::malformed}; }
    std::size_t events{};
    std::vector<std::unordered_set<std::string>> keys;
    const auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > time_policy_max_depth || ++events > time_policy_max_events) { throw Rejected{TimePolicyError::complexity}; }
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        else if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        else if (event == Json::parse_event_t::key && !keys.back().insert(value.get_ref<const std::string&>()).second) {
            throw Rejected{TimePolicyError::duplicate_key};
        }
        return true;
    };
    return Json::parse(bytes.begin(), bytes.end(), callback);
}
template<std::size_t N> void exact_keys(const Json& value, const std::array<std::string_view, N>& allowed) {
    if (!value.is_object()) { throw Rejected{TimePolicyError::invalid}; }
    for (const auto& [key, ignored] : value.items()) {
        (void)ignored;
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) { throw Rejected{TimePolicyError::invalid}; }
    }
}
std::int64_t number(const Json& value, const char* key, std::int64_t fallback, std::int64_t minimum, std::int64_t maximum) {
    if (!value.contains(key)) { return fallback; }
    const auto& member = value.at(key);
    if (!member.is_number_integer() || member < minimum || member > maximum) { throw Rejected{TimePolicyError::invalid}; }
    return member.get<std::int64_t>();
}
TimePolicySettings settings(const Json& value, domain::Environment environment) {
    exact_keys(value, std::array<std::string_view, 6>{"schema_version", "backend", "policy", "chronyc", "monitor_port", "fixture_utc_ms"});
    if (!value.contains("schema_version") || !value.at("schema_version").is_number_integer()) { throw Rejected{TimePolicyError::invalid}; }
    if (value.at("schema_version") != 1) { throw Rejected{TimePolicyError::unsupported_version}; }
    if (environment != domain::Environment::lab && environment != domain::Environment::production) { throw Rejected{TimePolicyError::invalid}; }
    if (!value.contains("backend") || !value.at("backend").is_string()) { throw Rejected{TimePolicyError::invalid}; }
    TimePolicySettings result;
    const auto& backend = value.at("backend").get_ref<const std::string&>();
    if (backend == "fixture") { result.backend = TimeBackend::fixture; }
    else if (backend != "linux") { throw Rejected{TimePolicyError::invalid}; }
    if (result.backend == TimeBackend::fixture && environment != domain::Environment::lab) { throw Rejected{TimePolicyError::fixture_forbidden}; }
    if (!value.contains("policy")) { throw Rejected{TimePolicyError::invalid}; }
    const auto& policy = value.at("policy");
    exact_keys(policy, std::array<std::string_view, 9>{"source_max_age_ms", "holdover_ms", "stable_ms", "jump_ms", "suspend_ms",
        "max_error_ms", "rtc_tolerance_ms", "rtc_boot_valid_ms", "trust_rtc"});
    auto& p = result.policy;
    p.source_max_age_ms = number(policy, "source_max_age_ms", p.source_max_age_ms, 1000, 86400000);
    p.holdover_ms = number(policy, "holdover_ms", p.holdover_ms, 0, 86400000);
    p.stable_ms = number(policy, "stable_ms", p.stable_ms, 100, 60000);
    p.jump_ms = number(policy, "jump_ms", p.jump_ms, 10, 60000);
    p.suspend_ms = number(policy, "suspend_ms", p.suspend_ms, 1, 1000);
    p.max_error_ms = number(policy, "max_error_ms", p.max_error_ms, 1, 60000);
    p.rtc_tolerance_ms = number(policy, "rtc_tolerance_ms", p.rtc_tolerance_ms, 1000, 60000);
    p.rtc_boot_valid_ms = number(policy, "rtc_boot_valid_ms", p.rtc_boot_valid_ms, 0, 86400000);
    if (policy.contains("trust_rtc")) {
        if (!policy.at("trust_rtc").is_boolean()) { throw Rejected{TimePolicyError::invalid}; }
        p.trust_rtc = policy.at("trust_rtc").get<bool>();
    }
    if (!time::valid_policy(p)) { throw Rejected{TimePolicyError::invalid}; }
    if (value.contains("chronyc")) {
        if (!value.at("chronyc").is_string()) { throw Rejected{TimePolicyError::invalid}; }
        result.chronyc = value.at("chronyc").get<std::string>();
    }
    if (!result.chronyc.is_absolute() || result.chronyc != result.chronyc.lexically_normal() || result.chronyc.native().find('\0') != std::string::npos) {
        throw Rejected{TimePolicyError::invalid};
    }
    result.monitor_port = static_cast<std::uint16_t>(number(value, "monitor_port", result.monitor_port, 1, UINT16_MAX));
    if (value.contains("fixture_utc_ms")) {
        if (result.backend != TimeBackend::fixture) { throw Rejected{TimePolicyError::invalid}; }
        result.fixture_utc_ms = number(value, "fixture_utc_ms", result.fixture_utc_ms, time::utc_min_ms, time::utc_max_ms - 86400000 - 1);
    }
    return result;
}
}  // namespace
TimePolicyLoadResult parse_time_policy(std::string_view bytes, domain::Environment environment) noexcept {
    return parse_time_policy(bytes, environment, OpenSslProfileHasher{});
}
TimePolicyLoadResult parse_time_policy(std::string_view bytes, domain::Environment environment, const ProfileHasher& hasher) noexcept {
    try {
        if (bytes.size() > time_policy_max_bytes) { return fail(TimePolicyError::size_limit); }
        auto value = settings(parse(bytes), environment);
        std::optional<std::string> hash;
        try { hash = hasher.digest(bytes); }
        catch (const std::bad_alloc&) { return fail(TimePolicyError::capacity); }
        catch (...) { return fail(TimePolicyError::hash_failed); }
        if (!hash || hash->size() != 64 || !std::all_of(hash->begin(), hash->end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) { return fail(TimePolicyError::hash_failed); }
        return {std::shared_ptr<const TimePolicyDocument>(new TimePolicyDocument(std::move(value), std::string(bytes), std::move(*hash))), TimePolicyError::none};
    } catch (const Rejected& error) { return fail(error.error); }
    catch (const Json::parse_error&) { return fail(TimePolicyError::malformed); }
    catch (const std::bad_alloc&) { return fail(TimePolicyError::capacity); }
    catch (...) { return fail(TimePolicyError::invalid); }
}
}  // namespace sbk::edge::config
