#include <sbk_edge/update/development/confirmation_channel.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <initializer_list>
#include <limits>
#include <set>
#include <stdexcept>
#include <vector>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
constexpr auto max_tick = std::numeric_limits<std::int64_t>::max() / 4;
void require(bool ok) { if (!ok) { throw std::invalid_argument("confirmation_channel_frame"); } }
void exact(const Json& x, std::initializer_list<const char*> keys) {
    require(x.is_object() && x.size() == keys.size());
    for (const auto* key : keys) { require(x.contains(key)); }
}
std::int64_t number(const Json& x, std::int64_t maximum = max_tick) {
    require(x.is_number_integer());
    if (x.is_number_unsigned()) { require(x.get<std::uint64_t>() <= static_cast<std::uint64_t>(maximum)); }
    const auto result = x.get<std::int64_t>(); require(result >= 0 && result <= maximum); return result;
}
template<class Bytes> bool present(const Bytes& x) { return std::any_of(x.begin(), x.end(), [](auto b) { return b != 0; }); }
template<class Bytes> std::string hex(const Bytes& x) {
    constexpr char digits[] = "0123456789abcdef"; std::string out; out.reserve(2 * x.size());
    for (auto byte : x) { out += digits[byte >> 4U]; out += digits[byte & 15U]; } return out;
}
template<class Bytes> Bytes bytes(const Json& x, bool nonzero = true) {
    const auto s = x.get<std::string>(); Bytes result{}; require(s.size() == 2 * result.size());
    const auto digit = [](char c) -> unsigned {
        require((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
        return c <= '9' ? static_cast<unsigned>(c - '0') : static_cast<unsigned>(c - 'a' + 10);
    };
    for (std::size_t i = 0; i < result.size(); ++i) { result[i] = static_cast<std::uint8_t>(16 * digit(s[2*i]) + digit(s[2*i+1])); }
    require(!nonzero || present(result)); return result;
}
Json clock_json(ClockPair x) { return {{"monotonic_ms", x.monotonic_ms}, {"boottime_ms", x.boottime_ms}}; }
ClockPair clock_value(const Json& x) {
    exact(x, {"monotonic_ms", "boottime_ms"});
    ClockPair out{number(x.at("monotonic_ms")), number(x.at("boottime_ms"))};
    require(out.boottime_ms - out.monotonic_ms >= -2); return out;
}
Json binding_json(const TrialBinding& x) {
    return {{"job", hex(x.job)}, {"boot", hex(x.boot)}, {"release", hex(x.release)}, {"hardware", hex(x.hardware)},
        {"config", hex(x.config)}, {"data", hex(x.data)}, {"attempt", x.attempt}, {"slot", x.slot}};
}
TrialBinding binding_value(const Json& x) {
    exact(x, {"job", "boot", "release", "hardware", "config", "data", "attempt", "slot"});
    TrialBinding out{bytes<Identity>(x.at("job")), bytes<Identity>(x.at("boot")), bytes<Digest>(x.at("release")),
        bytes<Digest>(x.at("hardware")), bytes<Digest>(x.at("config")), bytes<Digest>(x.at("data")),
        static_cast<std::uint32_t>(number(x.at("attempt"), 32)), x.at("slot").get<std::string>()};
    const TrialHealthGate valid(out, {}, {}); return out;
}
Json policy_json(const TrialPolicy& x) {
    return {{"probation_ms", x.probation_ms}, {"deadline_ms", x.deadline_ms}, {"max_age_ms", x.max_age_ms},
        {"max_gap_ms", x.max_gap_ms}, {"suspend_ms", x.suspend_ms}, {"require_time", x.require_time}};
}
TrialPolicy policy_value(const Json& x) {
    exact(x, {"probation_ms", "deadline_ms", "max_age_ms", "max_gap_ms", "suspend_ms", "require_time"});
    require(x.at("require_time").is_boolean());
    return {number(x.at("probation_ms")), number(x.at("deadline_ms")), number(x.at("max_age_ms")),
        number(x.at("max_gap_ms")), number(x.at("suspend_ms")), x.at("require_time").get<bool>()};
}
Json observation_json(const BackendObservation& x) {
    return {{"binding", binding_json(x.binding)}, {"policy", policy_json(x.policy)}, {"begin", clock_json(x.begin)},
        {"current_boot", hex(x.current_boot)}, {"operation", hex(x.operation)}, {"sampled_ms", x.sampled_ms},
        {"max_attempts", x.max_attempts}, {"phase", static_cast<int>(x.phase)}, {"admitted", x.admitted},
        {"rollback_permitted", x.rollback_permitted}};
}
BackendObservation observation_value(const Json& x) {
    exact(x, {"binding", "policy", "begin", "current_boot", "operation", "sampled_ms", "max_attempts", "phase", "admitted", "rollback_permitted"});
    BackendObservation out;
    out.binding = binding_value(x.at("binding")); out.policy = policy_value(x.at("policy")); out.begin = clock_value(x.at("begin"));
    out.current_boot = bytes<Identity>(x.at("current_boot")); out.operation = bytes<Identity>(x.at("operation"), false);
    out.sampled_ms = number(x.at("sampled_ms")); out.max_attempts = static_cast<std::uint32_t>(number(x.at("max_attempts"), 32));
    out.phase = static_cast<BackendPhase>(number(x.at("phase"), static_cast<int>(BackendPhase::not_applied)));
    require(out.phase == BackendPhase::trial || out.phase == BackendPhase::confirm_pending ||
        out.phase == BackendPhase::confirmed || out.phase == BackendPhase::not_applied);
    require(x.at("admitted").is_boolean() && x.at("admitted") == true && x.at("rollback_permitted").is_boolean() && x.at("rollback_permitted") == false);
    out.admitted = true;
    require(out.current_boot == out.binding.boot && out.phase != BackendPhase::unavailable && out.sampled_ms >= out.begin.monotonic_ms &&
        out.max_attempts >= out.binding.attempt && out.max_attempts > 0 && present(out.operation) == (out.phase != BackendPhase::trial));
    const TrialHealthGate valid(out.binding, out.policy, out.begin); return out;
}
const char* method(ConfirmationMethod x) {
    require(x == ConfirmationMethod::inspect || x == ConfirmationMethod::confirm);
    return x == ConfirmationMethod::inspect ? "inspect" : "confirm";
}
ConfirmationMethod method_value(const Json& x) {
    require(x == "inspect" || x == "confirm"); return x == "inspect" ? ConfirmationMethod::inspect : ConfirmationMethod::confirm;
}
Json parse(std::string_view text) {
    require(!text.empty() && text.size() <= confirmation_frame_bytes);
    std::vector<std::set<std::string>> objects; unsigned events{};
    return Json::parse(text, [&](int depth, Json::parse_event_t event, Json& item) {
        require(depth <= 4 && ++events <= 256);
        if (event == Json::parse_event_t::object_start) { objects.emplace_back(); }
        else if (event == Json::parse_event_t::key) { require(!objects.empty() && objects.back().insert(item.get<std::string>()).second); }
        else if (event == Json::parse_event_t::object_end) { objects.pop_back(); }
        return true;
    });
}
template<class T> void common(T& out, const Json& x, std::string_view kind) {
    const auto version = number(x.at("version"), 2);
    require(x.at("format") == "sbk.edge.boot-confirmation" && (version == 1 || (version == 2 && kind == "response")) && x.at("kind") == kind);
    out.session = bytes<Identity>(x.at("session")); out.sequence = static_cast<std::uint64_t>(number(x.at("sequence"), confirmation_max_sequence));
    require(out.sequence != 0); out.method = method_value(x.at("method"));
}
}
std::optional<ConfirmationRequest> decode_confirmation_request(std::string_view text) noexcept {
    try {
        const auto x = parse(text); exact(x, {"format", "version", "kind", "session", "sequence", "method", "boot", "issued", "deadline_ms", "suspend_ms", "binding", "operation"});
        ConfirmationRequest out; common(out, x, "request"); out.boot = bytes<Identity>(x.at("boot")); out.issued = clock_value(x.at("issued"));
        out.deadline_ms = number(x.at("deadline_ms")); out.suspend_ms = number(x.at("suspend_ms"), 1000);
        require(out.suspend_ms > 0 && out.deadline_ms > out.issued.monotonic_ms && out.deadline_ms - out.issued.monotonic_ms <= 1000);
        out.operation = bytes<Identity>(x.at("operation"), false);
        if (out.method == ConfirmationMethod::confirm) {
            out.binding = binding_value(x.at("binding")); require(out.binding->boot == out.boot && present(out.operation));
        } else { require(x.at("binding").is_null() && !present(out.operation)); }
        return out;
    } catch (...) { return {}; }
}
std::string encode_confirmation_request(const ConfirmationRequest& x) {
    auto body = Json{{"format", "sbk.edge.boot-confirmation"}, {"version", 1}, {"kind", "request"}, {"session", hex(x.session)},
        {"sequence", x.sequence}, {"method", method(x.method)}, {"boot", hex(x.boot)}, {"issued", clock_json(x.issued)},
        {"deadline_ms", x.deadline_ms}, {"suspend_ms", x.suspend_ms}, {"binding", x.binding ? binding_json(*x.binding) : Json(nullptr)}, {"operation", hex(x.operation)}}.dump();
    require(decode_confirmation_request(body).has_value()); return body;
}
std::optional<ConfirmationResponse> decode_confirmation_response(std::string_view text) noexcept {
    try {
        const auto x = parse(text); exact(x, {"format", "version", "kind", "session", "sequence", "method", "observation", "action"});
        ConfirmationResponse out; common(out, x, "response");
        if (out.method == ConfirmationMethod::inspect) {
            require(x.at("action").is_null()); if (!x.at("observation").is_null()) { out.observation = observation_value(x.at("observation")); }
        } else {
            require(x.at("observation").is_null()); out.action = static_cast<BackendAction>(number(x.at("action"), static_cast<int>(BackendAction::rejected)));
        }
        const bool terminal = out.observation && out.observation->phase == BackendPhase::not_applied;
        require(number(x.at("version"), 2) == (terminal ? 2 : 1));
        return out;
    } catch (...) { return {}; }
}
std::string encode_confirmation_response(const ConfirmationResponse& x) {
    const bool terminal = x.observation && x.observation->phase == BackendPhase::not_applied;
    auto body = Json{{"format", "sbk.edge.boot-confirmation"}, {"version", terminal ? 2 : 1}, {"kind", "response"}, {"session", hex(x.session)},
        {"sequence", x.sequence}, {"method", method(x.method)}, {"observation", x.observation ? observation_json(*x.observation) : Json(nullptr)},
        {"action", x.action ? Json(static_cast<int>(*x.action)) : Json(nullptr)}}.dump();
    require(decode_confirmation_response(body).has_value()); return body;
}
}
