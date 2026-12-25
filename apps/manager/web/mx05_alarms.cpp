#include "mx05_alarms.hpp"
#include "strict_json.hpp"

#include <sbk_edge/ipc/development/health_report.hpp>
#include <charconv>
#include <limits>

namespace sbk::edge::manager::web {
namespace {
namespace mc = ipc::manager_config;
using Json = nlohmann::json;

mc::ClientOptions options(const Json& value) {
    if (!value.is_object() || value.size() != 4) { throw detail::WebJsonError{}; }
    const auto path = [&](const char* name) {
        const auto text = value.at(name).get<std::string>();
        std::filesystem::path result{text};
        if (!result.is_absolute() || text.find('\0') != std::string::npos) { throw detail::WebJsonError{}; }
        return result;
    };
    mc::ClientOptions result{path("endpoint_directory"), path("secret_key_file"), path("public_key_file"),
        path("server_key_file"), {}, {}};
    result.offer_mx05_alarms = true;
    return result;
}

CapabilitiesResponse failure(const ipc::Result<mc::Message>& result) {
    if (result.error == ipc::CodecError::deadline_expired) { return {504, capabilities_unavailable("request_deadline").body}; }
    if (result.error == ipc::CodecError::resource_limit) { return {429, capabilities_unavailable("rate_limited").body}; }
    if (result.value) {
        if (const auto* error = std::get_if<mc::Error>(&result.value->payload)) {
            switch (error->code) {
                case ipc::ErrorCode::forbidden: return {403, capabilities_unavailable("forbidden").body};
                case ipc::ErrorCode::deadline_expired: return {504, capabilities_unavailable("request_deadline").body};
                case ipc::ErrorCode::busy:
                case ipc::ErrorCode::resource_limit: return {429, capabilities_unavailable("rate_limited").body};
                default: break;
            }
        }
    }
    return capabilities_unavailable("manager_unavailable");
}

std::uint8_t nibble(char c) {
    if (c >= '0' && c <= '9') { return static_cast<std::uint8_t>(c - '0'); }
    if (c >= 'a' && c <= 'f') { return static_cast<std::uint8_t>(c - 'a' + 10); }
    throw detail::WebJsonError{};
}
}

mc::AlarmAckRequest parse_alarm_ack(std::string_view body) {
    const auto input = detail::parse_web_json(body);
    if (!input.is_object() || input.size() != 3 || !input.at("rule_id").is_number_unsigned() ||
        input.at("rule_id") == 0 || input.at("rule_id") > std::numeric_limits<std::uint32_t>::max()) {
        throw detail::WebJsonError{};
    }
    const auto epoch = input.at("manager_epoch").get<std::string>();
    const auto id = input.at("occurrence_id").get<std::string>();
    mc::AlarmAckRequest ack;
    if (epoch.size() != ack.manager_epoch.size() * 2 || id.empty() || id.front() == '0') { throw detail::WebJsonError{}; }
    bool nonzero = false;
    for (std::size_t i = 0; i < ack.manager_epoch.size(); ++i) {
        ack.manager_epoch[i] = static_cast<std::uint8_t>((nibble(epoch[2*i]) << 4U) | nibble(epoch[2*i+1]));
        nonzero = nonzero || ack.manager_epoch[i] != 0;
    }
    const auto [end, error] = std::from_chars(id.data(), id.data() + id.size(), ack.occurrence_id);
    if (!nonzero || error != std::errc{} || end != id.data() + id.size()) { throw detail::WebJsonError{}; }
    ack.rule_id = input.at("rule_id").get<std::uint32_t>();
    return ack;
}

Mx05Alarms::Mx05Alarms(const Json& settings) : client_(options(settings)) {}

CapabilitiesResponse Mx05Alarms::read(bool can_ack, Clock::time_point deadline) {
    const auto result = client_.call(mc::GetAlarmView{}, deadline);
    const auto* view = result.successful() ? std::get_if<mc::AlarmView>(&result.value->payload) : nullptr;
    if (!view) { return failure(result); }
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    Json body{{"manager_epoch", ipc::development::health_identity(view->manager_epoch)}, {"active", nullptr},
        {"can_ack", can_ack}, {"source_state", "unavailable"}, {"production_kw", nullptr},
        {"sample_age_ms", nullptr}, {"sample_max_age_ms", nullptr}};
    if (view->active) {
        const auto& active = *view->active;
        body["active"] = {{"rule_id", active.rule_id}, {"rule_revision", std::to_string(active.rule_revision)},
            {"occurrence_id", std::to_string(active.occurrence_id)}, {"acknowledged", active.acknowledged}};
    }
    if (view->reading && view->reading->oldest_ns <= now && now < view->reading->valid_until_ns) {
        const auto& reading = *view->reading;
        body["source_state"] = "good";
        body["production_kw"] = reading.production_kw;
        body["sample_age_ms"] = (now - reading.oldest_ns + 999'999) / 1'000'000;
        body["sample_max_age_ms"] = (reading.valid_until_ns - reading.oldest_ns) / 1'000'000;
    }
    return {200, body.dump()};
}

CapabilitiesResponse Mx05Alarms::acknowledge(mc::AlarmAckRequest ack, Clock::time_point deadline) {
    const auto result = client_.call(std::move(ack), deadline);
    const auto* reply = result.successful() ? std::get_if<mc::AlarmAckReply>(&result.value->payload) : nullptr;
    if (!reply) { return failure(result); }
    switch (reply->outcome) {
        case mc::AlarmAckOutcome::acknowledged: return {200, R"({"result":"acknowledged"})"};
        case mc::AlarmAckOutcome::already_acknowledged: return {200, R"({"result":"already_acknowledged"})"};
        case mc::AlarmAckOutcome::stale_manager: return {409, capabilities_unavailable("stale_manager").body};
        case mc::AlarmAckOutcome::occurrence_not_active: return {409, capabilities_unavailable("occurrence_not_active").body};
    }
    return capabilities_unavailable("manager_unavailable");
}

}
