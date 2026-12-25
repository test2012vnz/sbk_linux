#include <sbk_edge/update/development/service_health.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
constexpr std::array names{"manager", "runtime", "connector"};
constexpr std::array scope_fields{"config_epoch", "config_generation", "revision", "site_epoch", "site_generation", "site_revision",
    "hardware_sha256", "runtime_epoch", "time_epoch", "time_generation", "archive_schema", "archive_identity", "archive_address", "archive_profile",
    "time_policy_store", "time_policy_epoch", "time_policy_generation", "time_policy_revision", "held_source_plan"};
constexpr std::array time_policy_fields{"time_policy_store", "time_policy_epoch", "time_policy_generation", "time_policy_revision"};
constexpr auto max_tick = INT64_MAX / 4;
void require(bool ok) { if (!ok) { throw std::invalid_argument("service_health_snapshot"); } }
std::uint64_t number(const Json& value, std::uint64_t high = UINT64_MAX) {
    require(value.is_number_integer() && !value.is_boolean() && value >= 0);
    const auto n = value.get<std::uint64_t>(); require(n > 0 && n <= high); return n;
}
template<class Bytes> Bytes hex(const Json& value) {
    require(value.is_string()); const auto& text = value.get_ref<const std::string&>();
    Bytes out{}; require(text.size() == out.size() * 2);
    const auto nibble = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        require(c >= 'a' && c <= 'f'); return static_cast<unsigned>(c - 'a' + 10);
    };
    for (std::size_t i = 0; i < out.size(); ++i) { out[i] = static_cast<std::uint8_t>(16 * nibble(text[2*i]) + nibble(text[2*i+1])); }
    require(std::any_of(out.begin(), out.end(), [](auto b) { return b != 0; })); return out;
}
Digest digest(const Json& value) {
    const auto bytes = value.dump(); Digest result{}; unsigned size{};
    if (::EVP_Digest(bytes.data(), bytes.size(), result.data(), &size, EVP_sha256(), nullptr) != 1 || size != result.size()) {
        throw std::runtime_error("service_health_hash");
    }
    return result;
}
bool flag(const Json& value, std::string_view key) { const auto& x = value.at(key); require(x.is_boolean()); return x.get<bool>(); }
struct Parsed {
    ServiceContext context;
    Identity reporter{};
    Digest graph{};
    std::array<std::uint64_t, 3> pid{}, sequence{};
    std::array<std::int64_t, 3> sampled{};
    std::array<Digest, 3> frame{};
    bool available{true}, config{true}, io{true}, storage{}, time{}, maintenance{};
};
Parsed parse(std::string_view bytes, const std::optional<Digest>& fallback_source_plan = {}) {
    require(!bytes.empty() && bytes.size() <= 16 * 1024);
    std::vector<std::set<std::string>> keys;
    const auto x = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 12);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) { require(keys.back().insert(value.get<std::string>()).second); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    });
    require(number(x.at("schema_version"), 1) == 1);
    Parsed p; p.reporter = hex<Identity>(x.at("supervisor_instance"));
    p.maintenance = !x.at("maintenance").is_null();
    const auto& services = x.at("services"); require(services.is_object() && services.size() <= 8);
    std::array<Json, 3> scopes, checks;
    Json graph = Json::array({"sbk.edge.ota-service-graph.v1", x.at("supervisor_instance")});
    bool held_source_available = false;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto& service = services.at(names[i]); const auto& h = service.at("health");
        require(h.at("component") == names[i]);
        p.pid[i] = number(service.at("pid"), INT32_MAX);
        p.sequence[i] = number(h.at("sequence"));
        require(h.at("sampled_ms").is_number_integer() && h.at("sampled_ms") >= 0 && h.at("sampled_ms") <= max_tick);
        p.sampled[i] = h.at("sampled_ms").get<std::int64_t>();
        const auto state = h.at("state").get<std::string>(); require(state == "healthy" || state == "degraded" || state == "unavailable");
        p.available = p.available && flag(service, "ready") && !flag(service, "paused") && state != "unavailable";
        scopes[i] = h.at("scope"); checks[i] = h.at("checks");
        require(scopes[i].is_object() && scopes[i].size() <= 16 && checks[i].is_object() && checks[i].size() <= 16);
        if (scopes[i].contains("held_source_plan")) {
            require(i == 0 && !flag(checks[i], "owner_available"));
            const auto held = hex<Digest>(scopes[i].at("held_source_plan"));
            held_source_available = fallback_source_plan == held && state == "degraded" && flag(checks[i], "reset_idle");
        }
        bool any_failed = false;
        for (const auto& [key, value] : checks[i].items()) {
            require(!key.empty() && key.size() <= 32 && value.is_boolean());
            if (!value.get<bool>()) {
                any_failed = true;
                // Even future checks must revoke health. Only the two explicit
                // UTC checks are delegated to TrialPolicy.require_time.
                if (key != "time_valid" && key != "time_ready" &&
                    !(i == 0 && key == "owner_available" && held_source_available)) { p.available = false; }
            }
        }
        if (state == "degraded" && !any_failed) { p.available = false; }
        for (const auto& [key, value] : scopes[i].items()) {
            require(std::find(scope_fields.begin(), scope_fields.end(), key) != scope_fields.end());
            if (key == "archive_profile") { require(value == "evn.legacy-v1" || value == "evn.2026-v1"); }
            else if (key == "hardware_sha256" || key == "held_source_plan") { (void)hex<Digest>(value); }
            else if (key == "revision" || key == "site_revision" || key == "time_generation" || key == "time_policy_revision") { (void)number(value); }
            else if (key == "archive_schema") { (void)number(value, 1); }
            else if (key == "archive_address") { (void)number(value, 65534); }
            else { (void)hex<Identity>(value); }
        }
        const bool any_policy = std::any_of(time_policy_fields.begin(), time_policy_fields.end(), [&](auto key) { return scopes[i].contains(key); });
        const bool full_policy = std::all_of(time_policy_fields.begin(), time_policy_fields.end(), [&](auto key) { return scopes[i].contains(key); });
        if (any_policy) { require(i == 0 && full_policy && checks[i].contains("time_policy_applied")); }
        if (checks[i].contains("time_policy_applied") && flag(checks[i], "time_policy_applied")) { require(i == 0 && full_policy); }
        p.frame[i] = digest(Json::array({p.sequence[i], p.sampled[i], scopes[i], checks[i]}));
        graph.push_back(Json::array({names[i], p.pid[i], scopes[i]}));
    }
    auto& m = scopes[0]; auto& r = scopes[1]; auto& c = scopes[2];
    p.context.hardware = hex<Digest>(m.at("hardware_sha256"));
    require(hex<Digest>(r.at("hardware_sha256")) == p.context.hardware);
    Json config = Json::array({"sbk.edge.ota-service-config.v1"});
    for (const auto key : {"site_epoch", "site_generation"}) { (void)hex<Identity>(m.at(key)); config.push_back(m.at(key)); }
    (void)number(m.at("site_revision")); config.push_back(m.at("site_revision"));
    for (const auto key : {"config_epoch", "config_generation"}) {
        (void)hex<Identity>(m.at(key)); require(m.at(key) == r.at(key)); config.push_back(m.at(key));
    }
    (void)number(m.at("revision")); require(m.at("revision") == r.at("revision") && r.at("revision") == c.at("revision"));
    config.push_back(m.at("revision"));
    if (m.contains("time_policy_store")) {
        config.push_back(Json::array({"sbk.edge.time-policy.v1", m.at("time_policy_store"), m.at("time_policy_epoch"),
            m.at("time_policy_generation"), m.at("time_policy_revision")}));
    }
    p.context.config = digest(config);
    (void)hex<Identity>(r.at("runtime_epoch")); require(r.at("runtime_epoch") == c.at("runtime_epoch"));
    (void)hex<Identity>(c.at("archive_identity")); (void)number(c.at("archive_schema"), 1); (void)number(c.at("archive_address"), 65534);
    require(c.at("archive_profile") == "evn.legacy-v1" || c.at("archive_profile") == "evn.2026-v1");
    p.context.data = digest(Json::array({"sbk.edge.ota-service-data.v1", c.at("archive_schema"), c.at("archive_identity"),
                                       c.at("archive_address"), c.at("archive_profile")}));
    p.available = p.available && (flag(checks[0], "owner_available") || held_source_available) &&
                  flag(checks[1], "manager_connected") && flag(checks[2], "runtime_connected");
    p.config = flag(checks[0], "polling_available") && flag(checks[0], "reset_idle") && flag(checks[1], "config_current");
    p.io = flag(checks[1], "polling_running") && flag(checks[1], "telemetry_fresh") && flag(checks[1], "telemetry_good") &&
           flag(checks[2], "telemetry_fresh") && flag(checks[2], "telemetry_good");
    p.storage = flag(checks[2], "archive_ready");
    p.time = false;
    if (m.contains("time_epoch") || c.contains("time_epoch") || m.contains("time_generation") || c.contains("time_generation")) {
        (void)hex<Identity>(m.at("time_epoch")); (void)number(m.at("time_generation"));
        p.time = m.at("time_epoch") == c.at("time_epoch") && m.at("time_generation") == c.at("time_generation") &&
                 flag(checks[0], "time_valid") && flag(checks[2], "time_ready");
    }
    p.graph = digest(graph); return p;
}
}
std::optional<ServiceContext> service_context(std::string_view bytes) {
    try { return parse(bytes).context; }
    catch (const Json::exception&) { return {}; }
    catch (const std::invalid_argument&) { return {}; }
    catch (const std::runtime_error&) { return {}; }
}
std::optional<Digest> decode_health_plan_digest(std::string_view value) {
    if (value.size() != 64) { return {}; }
    try { return hex<Digest>(Json(value)); }
    catch (const std::invalid_argument&) { return {}; }
}
class ServiceHealthAdapter::Impl {
public:
    Impl(TrialBinding b, TrialPolicy p, std::optional<Digest> fallback) : binding(std::move(b)), policy(p),
        fallback_source_plan(fallback) { const TrialHealthGate valid(binding, policy, {0, 0}); }
    ServiceProjection negative(ServiceProjectionState state, ClockPair now) {
        // Negative evidence can revoke, never grant health or renew a permit.
        return {state, TrialHealthProof{binding, {}, {}, next(), now.monotonic_ms, false, false, false, false, false}};
    }
    std::uint64_t next() { if (sequence == UINT64_MAX) { return 0; } return ++sequence; }
    ServiceProjection capture(std::string_view bytes, ClockPair now) {
        Parsed p;
        try { p = parse(bytes, fallback_source_plan); }
        catch (const Json::exception&) { return negative(ServiceProjectionState::invalid, now); }
        catch (const std::invalid_argument&) { return negative(ServiceProjectionState::invalid, now); }
        catch (const std::runtime_error&) { return negative(ServiceProjectionState::invalid, now); }
        if (p.context != ServiceContext{binding.hardware, binding.config, binding.data}) { return negative(ServiceProjectionState::context_mismatch, now); }
        if (now.monotonic_ms < 0 || now.monotonic_ms > max_tick) { return negative(ServiceProjectionState::invalid, now); }
        bool all_advanced = !emitted || emitted->reporter != p.reporter || emitted->graph != p.graph;
        if (!all_advanced) {
            all_advanced = true;
            for (std::size_t i = 0; i < 3; ++i) { all_advanced = all_advanced && p.sequence[i] > emitted->sequence[i]; }
        }
        for (std::size_t i = 0; i < 3; ++i) {
            if (p.sampled[i] > now.monotonic_ms || now.monotonic_ms - p.sampled[i] >= policy.max_age_ms) {
                return negative(ServiceProjectionState::unhealthy, now);
            }
            if (previous && previous->reporter == p.reporter && previous->pid[i] == p.pid[i] &&
                (p.sequence[i] < previous->sequence[i] || p.sampled[i] < previous->sampled[i] ||
                 (p.sequence[i] == previous->sequence[i] && p.frame[i] != previous->frame[i]))) {
                return negative(ServiceProjectionState::replay, now);
            }
        }
        previous = p;
        const bool healthy = p.available && p.config && p.io && p.storage && (!policy.require_time || p.time) && !p.maintenance;
        if (!healthy) { return negative(ServiceProjectionState::unhealthy, now); }
        if (!all_advanced) { return {ServiceProjectionState::duplicate, {}}; }
        emitted = p;
        return {ServiceProjectionState::fresh, TrialHealthProof{binding, p.reporter, p.graph, next(),
            *std::min_element(p.sampled.begin(), p.sampled.end()), true, true, true, true, p.time}};
    }
    TrialBinding binding;
    TrialPolicy policy;
    std::optional<Digest> fallback_source_plan;
    std::optional<Parsed> previous, emitted;
    std::uint64_t sequence{};
};
ServiceHealthAdapter::ServiceHealthAdapter(TrialBinding b, TrialPolicy p, std::optional<Digest> fallback)
    : impl_(std::make_unique<Impl>(std::move(b), p, fallback)) {}
ServiceHealthAdapter::~ServiceHealthAdapter() = default;
ServiceProjection ServiceHealthAdapter::capture(std::string_view bytes, ClockPair now) { return impl_->capture(bytes, now); }
}
