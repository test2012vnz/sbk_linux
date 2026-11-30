#include <sbk_edge/iec104/evn_control.hpp>
#include <sbk_edge/northbound/grid_limit.hpp>

#include <cs101_information_objects.h>

#include <memory>
#include <utility>

namespace sbk::edge::iec104 {
namespace {

using Error = EvnCommandError;
constexpr int enable_ioa = 11;
constexpr int legacy_percent_ioa = 12;
constexpr int legacy_kw_ioa = 13;
constexpr int single_payload_size = 4;
constexpr int setpoint_payload_size = 8;

EvnGridDecode fail(Error error) noexcept { return {{}, error}; }

}  // namespace

EvnGridDecode decode_evn_grid_command(EvnProfile profile, CS101_ASDU asdu, std::uint16_t expected_ca,
    std::optional<std::uint64_t> controllable_capacity_w) noexcept {
    if (!asdu || expected_ca == 0 || expected_ca == UINT16_MAX ||
        (profile != EvnProfile::legacy_v1 && profile != EvnProfile::evn_2026_v1) ||
        CS101_ASDU_getCA(asdu) != expected_ca || CS101_ASDU_getCOT(asdu) != CS101_COT_ACTIVATION ||
        CS101_ASDU_isTest(asdu) || CS101_ASDU_isNegative(asdu)) { return fail(Error::invalid_envelope); }

    const auto type = CS101_ASDU_getTypeID(asdu);
    const bool single = type == C_SC_NA_1;
    if (!single && type != C_SE_NC_1) { return fail(Error::unsupported_type); }
    if (CS101_ASDU_isSequence(asdu) || CS101_ASDU_getNumberOfElements(asdu) != 1 ||
        CS101_ASDU_getPayloadSize(asdu) != (single ? single_payload_size : setpoint_payload_size)) {
        return fail(Error::invalid_object);
    }
    const std::unique_ptr<sInformationObject, decltype(&InformationObject_destroy)> object{
        CS101_ASDU_getElement(asdu, 0), InformationObject_destroy};
    if (!object) { return fail(Error::invalid_object); }
    const int ioa = InformationObject_getObjectAddress(object.get());
    const int originator = CS101_ASDU_getOA(asdu);
    if (single) {
        if (ioa != enable_ioa) { return fail(Error::invalid_ioa); }
        const auto value = reinterpret_cast<SingleCommand>(object.get());
        const bool enabled = SingleCommand_getState(value);
        return {EvnGridCommand{profile, type, expected_ca, ioa, originator, SingleCommand_getQU(value), enabled ? 1.0F : 0.0F,
            SingleCommand_isSelect(value), {{}, enabled, false, {}}}, {}};
    }
    const bool current = profile == EvnProfile::evn_2026_v1;
    const auto percent_ioa = current ? legacy_kw_ioa : legacy_percent_ioa;
    if (ioa != legacy_percent_ioa && ioa != legacy_kw_ioa) { return fail(Error::invalid_ioa); }
    const auto value = reinterpret_cast<SetpointCommandShort>(object.get());
    const auto wire = SetpointCommandShort_getValue(value);
    const bool percent = ioa == percent_ioa;
    const auto unit = percent ? northbound::GridLimitUnit::percent : northbound::GridLimitUnit::kw;
    const auto target = northbound::canonical_grid_import_w({unit, wire}, controllable_capacity_w);
    if (!target) { return fail(Error::invalid_value); }
    return {EvnGridCommand{profile, type, expected_ca, ioa, originator, SetpointCommandShort_getQL(value), wire,
        SetpointCommandShort_isSelect(value), {target, {}, current, percent ? controllable_capacity_w : std::nullopt, !current}}, {}};
}

bool EvnSelectGate::select(const EvnGridCommand& command, std::uint64_t policy_revision, TimePoint now) noexcept {
    reset();
    if (!command.select || policy_revision == 0 || now < TimePoint{} || now >= TimePoint::max() - select_lifetime) {
        return false;
    }
    pending_ = Pending{command, policy_revision, now, now + select_lifetime};
    return true;
}

bool EvnSelectGate::execute(const EvnGridCommand& command, std::uint64_t policy_revision, TimePoint now,
    bool direct_operate_allowed) noexcept {
    const auto selected = std::exchange(pending_, std::nullopt);
    if (command.select || policy_revision == 0 || now < TimePoint{}) { return false; }
    if (!selected) { return direct_operate_allowed; }
    const auto& prior = selected->command;
    return now >= selected->received_at && now < selected->deadline && policy_revision == selected->policy_revision &&
        command.profile == prior.profile && command.type == prior.type && command.common_address == prior.common_address &&
        command.ioa == prior.ioa && command.originator == prior.originator &&
        command.qualifier == prior.qualifier && command.wire_value == prior.wire_value &&
        command.change.target_import_w == prior.change.target_import_w && command.change.enable == prior.change.enable &&
        command.change.requires_enabled == prior.change.requires_enabled &&
        command.change.percentage_basis_w == prior.change.percentage_basis_w &&
        command.change.enable_on_target == prior.change.enable_on_target;
}

}  // namespace sbk::edge::iec104
