#include <sbk_edge/control/anti_export.hpp>
#include <sbk_edge/control/site_power.hpp>
#include <sbk_edge/control/solar_ceiling.hpp>

#include "evn-read-lab.hpp"
#ifdef SBK_EDGE_IEC104_LAB
#include "iec104-read-lab.hpp"
#endif
#include "site-power-projection-lab.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace sbk::edge;
using namespace std::chrono;
using namespace std::chrono_literals;
using Json = nlohmann::json;
using domain::DeviceSnapshot;
using control::ExportShadowReason;

void require(bool condition, const char* message) {
    if (!condition) { throw std::runtime_error(message); }
}

std::string_view reason_name(control::ReleaseReason reason) {
    using enum control::ReleaseReason;
    switch (reason) {
        case unavailable: return "unavailable";
        case curtail: return "curtail";
        case rearming: return "rearming";
        case repeated_pcc: return "repeated_pcc";
        case pending_effect: return "pending_effect";
        case deadband: return "deadband";
        case no_headroom: return "no_headroom";
        case rate_limited: return "rate_limited";
        case released: return "released";
    }
    throw std::runtime_error("unknown anti-export reason");
}

std::string_view reason_name(control::SolarCeilingReason reason) {
    using enum control::SolarCeilingReason;
    switch (reason) {
        case unavailable: return "unavailable";
        case rearming: return "rearming";
        case repeated_sample: return "repeated_sample";
        case normal: return "normal";
        case cut: return "cut";
        case waiting_for_effect: return "waiting_for_effect";
        case hysteresis: return "hysteresis";
        case released: return "released";
    }
    throw std::runtime_error("unknown Solar ceiling reason");
}

std::string_view reason_name(ExportShadowReason reason) {
    switch (reason) {
        case ExportShadowReason::invalid_input: return "invalid_input";
        case ExportShadowReason::binding_or_capability_mismatch: return "binding_or_capability_mismatch";
        case ExportShadowReason::owner_unavailable: return "owner_unavailable";
        case ExportShadowReason::pcc_incomplete: return "pcc_incomplete";
        case ExportShadowReason::pcc_stale: return "pcc_stale";
        case ExportShadowReason::production_incomplete: return "production_incomplete";
        case ExportShadowReason::sample_skew: return "sample_skew";
        case ExportShadowReason::curtail: return "curtail";
        case ExportShadowReason::hold: return "hold";
    }
    throw std::runtime_error("unknown CT01 reason");
}

Json read_fixture(std::istream& stream) {
    std::array<char, 8192> input{};
    stream.getline(input.data(), static_cast<std::streamsize>(input.size()), '\0');
    require(stream.eof() && !stream.fail(), "invalid CT01 fixture size");
    return Json::parse(input.data());
}

struct ControlLimits {
    control::AntiExportPolicy anti_export;
    control::SolarCeilingPolicy solar;
    control::SolarCeilingDemand demand;
};

struct Fixture {
    std::array<control::SitePowerSource, 4> sources;
    std::size_t source_count{};
    milliseconds max_age;
    milliseconds max_skew;
    control::ExportShadowPolicy policy;
    std::optional<ControlLimits> limits;

    explicit Fixture(const Json& config)
        : max_age(config.at("max_age_ms").get<milliseconds::rep>()),
          max_skew(config.at("max_sample_skew_ms").get<milliseconds::rep>()) {
        require(max_age > 0ms && max_age <= 5s && max_skew >= 0ms && max_skew <= max_age, "invalid CT01 window");
        policy.production_ceiling_w = config.at("production_ceiling_w").get<std::uint32_t>();
        if (config.contains("control_limits")) {
            const auto& values = config.at("control_limits");
            const auto watts = [&](std::string_view key) { return values.at(key).get<std::uint32_t>(); };
            limits = ControlLimits{
                {policy, watts("deadband_w"), watts("rate_w_per_second"), watts("max_step_w")},
                {watts("busbar_threshold_w"), policy.production_ceiling_w,
                    watts("solar_release_step_w"), watts("solar_settle_tolerance_w")},
                {policy.production_ceiling_w, watts("uncontrolled_pv_reserve_w"), policy.pcc_meter_offset_w}
            };
        }
        const auto& inputs = config.at("sources");
        require(inputs.is_array() && inputs.size() == (limits ? 4U : 3U), "invalid shadow source count");
        source_count = inputs.size();
        for (std::size_t i = 0; i < source_count; ++i) {
            const auto& input = inputs.at(i);
            auto& source = sources[i];
            const auto role = input.at("role").get<std::string_view>();
            require(role == "pcc" || role == "pv" || role == "pcs" || (limits && role == "busbar"), "invalid shadow role");
            source.role = role == "pcc" ? control::SitePowerRole::pcc :
                role == "pv" ? control::SitePowerRole::pv :
                role == "pcs" ? control::SitePowerRole::pcs : control::SitePowerRole::busbar;
            const auto* point = domain::find_point_definition(input.at("point").get<std::string_view>());
            require(point != nullptr, "unknown CT01 point");
            source.point = {point->id, 0};
            source.polarity = input.at("inverted").get<bool>()
                ? control::PowerPolarity::inverted : control::PowerPolarity::as_reported;
            // These fixture publishers rebind together to the second lab epoch after startup.
            source.expected = {{{2}}, input.at("id").get<std::uint32_t>(), 1, 1};
        }
        require(!control::aggregate_site_power(std::span(sources).first(source_count), {steady_clock::now(), max_age, max_skew}).error,
            "invalid CT01 topology");
    }
};

DeviceSnapshot::TimePoint time_at(const Json& ns) {
    return DeviceSnapshot::TimePoint{duration_cast<DeviceSnapshot::Duration>(nanoseconds(ns.get<nanoseconds::rep>()))};
}

domain::PointReading read_point(const Json& observation) {
    domain::PointReading reading;
    reading.quality = static_cast<domain::PointQuality>(observation.at("quality").get<std::uint8_t>());
    if (!observation.at("watts").is_null()) { reading.value = observation.at("watts").get<double>(); }
    if (!observation.at("sampled_ns").is_null()) { reading.sampled_at = time_at(observation.at("sampled_ns")); }
    return reading;
}

struct EvnProbe {
    struct SolarBkFixtureDevice {
        std::uint32_t id;
        modbus::SolarBkDeviceClass kind;
        std::string profile;
        std::string product;
        modbus::SolarBkMeterRole meter_role;
    };
    struct SolarBkFixture {
        std::uint8_t unit;
        std::string serial;
        std::uint32_t production_capacity_w;
        std::vector<SolarBkFixtureDevice> devices;
        std::optional<lab::EvnControlLab::SolarBkLimits> limits;
    };
    using Sources = std::span<const control::SitePowerSource>;
    using Snapshots = std::span<const std::shared_ptr<const DeviceSnapshot>>;

    std::optional<SolarBkFixture> solarbk;
    bool connector_feed;
    lab::EvnReadLab server;
#ifdef SBK_EDGE_IEC104_LAB
#ifdef SBK_EDGE_IEC104_ARCHIVE_LAB
    std::optional<iec104::EvnArchiveWorker> archive;
    bool archive_seed_quota{};
#endif
    std::optional<lab::Iec104ReadLab> iec104;
#endif
    std::uint64_t sequence{};

    static std::optional<SolarBkFixture> load_solarbk(const Json& config) {
        if (!config.contains("solarbk")) { return std::nullopt; }
        const auto& input = config.at("solarbk");
        require(input.at("unit").is_number_unsigned() && input.at("production_capacity_w").is_number_unsigned(),
            "invalid SolarBK fixture numbers");
        const auto unit = input.at("unit").get<std::uint64_t>();
        const auto capacity = input.at("production_capacity_w").get<std::uint64_t>();
        const auto serial = input.at("serial").get<std::string>();
        require(unit > 0 && unit <= 247 && capacity <= UINT32_MAX &&
            !serial.empty() && serial.size() <= modbus::solarbk_serial_bytes &&
            std::ranges::all_of(serial, [](char byte) { return byte >= ' ' && byte <= '~'; }),
            "invalid SolarBK fixture");
        SolarBkFixture fixture{static_cast<std::uint8_t>(unit), serial, static_cast<std::uint32_t>(capacity), {}, {}};
        const auto& devices = input.at("devices");
        require(devices.is_array() && !devices.empty() && devices.size() <= 4, "invalid SolarBK fixture inventory");
        for (const auto& entry : devices) {
            require(entry.at("id").is_number_unsigned(), "invalid SolarBK fixture device ID");
            const auto id = entry.at("id").get<std::uint64_t>();
            const auto kind = entry.at("class").get<std::string_view>();
            const auto profile = entry.at("profile").get<std::string>();
            const auto product = entry.value("product", std::string{});
            const auto role = entry.value("meter_role", 0);
            require(id > 0 && id <= UINT32_MAX && !profile.empty() && profile.size() <= 64 &&
                product.size() <= modbus::solarbk_serial_bytes && role >= 0 && role <= 4 &&
                (kind == "inverter" || kind == "meter" || kind == "other"), "invalid SolarBK fixture device");
            using Class = modbus::SolarBkDeviceClass;
            fixture.devices.push_back({static_cast<std::uint32_t>(id),
                kind == "inverter" ? Class::inverter : kind == "meter" ? Class::meter : Class::other,
                profile, product, static_cast<modbus::SolarBkMeterRole>(role)});
        }
        if (input.contains("control")) {
            const auto& limits = input.at("control");
            const auto limit_w = [&](std::string_view key) {
                const auto& value = limits.at(key);
                require(value.is_number_unsigned(), "invalid SolarBK simulated control limit");
                const auto watts = value.get<std::uint64_t>();
                require(watts > 0 && watts <= INT32_MAX, "invalid SolarBK simulated control power");
                return static_cast<std::int32_t>(watts);
            };
            const auto pv_w = static_cast<std::uint32_t>(limit_w("pv_w"));
            require(pv_w <= capacity, "SolarBK PV control above declared capacity");
            fixture.limits = lab::EvnControlLab::SolarBkLimits{pv_w, {-limit_w("pcs_charge_w"), limit_w("pcs_discharge_w")}};
        }
        return fixture;
    }

    EvnProbe(const Json& config, const std::string& device)
        : solarbk(load_solarbk(config)), connector_feed(config.value("connector_feed", false)),
          server(config.at("address").get<std::string>(), config.at("port").get<std::uint16_t>(), device,
            {config.at("legacy_unit").get<std::uint8_t>(), config.at("current_unit").get<std::uint8_t>()},
            config.value("writer_address", std::string{}), solarbk ? solarbk->unit : 0, solarbk ? solarbk->limits : std::nullopt) {
        if (!config.contains("iec104")) { return; }
#ifdef SBK_EDGE_IEC104_LAB
        const auto& input = config.at("iec104");
        const auto number = [&](std::string_view key, unsigned minimum, unsigned maximum) {
            const auto& value = input.at(key);
            require(value.is_number_unsigned(), "invalid IEC104 fixture number");
            const auto raw = value.get<std::uint64_t>();
            require(raw >= minimum && raw <= maximum, "IEC104 fixture number out of range");
            return static_cast<unsigned>(raw);
        };
        const auto profile = input.at("profile").get<std::string_view>();
        require(profile == "evn.legacy-v1" || profile == "evn.2026-v1", "invalid IEC104 fixture profile");
        const auto& offset = input.at("utc_offset_minutes");
        require(offset.is_number_integer() && (!offset.is_number_unsigned() || offset.get<std::uint64_t>() <= 840),
            "invalid IEC104 fixture UTC offset");
        const auto minutes = offset.get<std::int64_t>();
        require(minutes >= -840 && minutes <= 840, "IEC104 fixture UTC offset out of range");
        std::optional<std::uint64_t> utc;
        if (input.contains("simulated_utc_at_start_ms")) {
            const auto& epoch = input.at("simulated_utc_at_start_ms");
            require(epoch.is_number_unsigned(), "invalid IEC104 simulated calendar");
            utc = epoch.get<std::uint64_t>();
        }
        std::optional<lab::Iec104ReadLab::ControlBinding> control;
        if (input.contains("control")) {
            const auto& binding = input.at("control");
            auto* owner = server.command_control();
            require(owner != nullptr, "IEC104 control needs the shared Modbus control owner");
            control.emplace(lab::Iec104ReadLab::ControlBinding{*owner, binding.at("writer_address").get<std::string>(),
                binding.value("direct_operate_allowed", false)});
        }
        lab::Iec104ReadLab::Config listener{
            config.at("address").get<std::string>(), static_cast<std::uint16_t>(number("port", 1, UINT16_MAX)),
            static_cast<std::uint16_t>(number("common_address", 1, UINT16_MAX - 1U)),
            profile == "evn.2026-v1" ? sbk::edge::iec104::EvnProfile::evn_2026_v1 : sbk::edge::iec104::EvnProfile::legacy_v1,
            static_cast<std::int16_t>(minutes), milliseconds{number("period_ms", 100, 60'000)},
            static_cast<int>(number("max_clients", 1, lab::Iec104ReadLab::max_slots)), lab::fixture_iec104_utc(utc), std::move(control)};
        if (input.contains("archive")) {
#ifdef SBK_EDGE_IEC104_ARCHIVE_LAB
            const auto& settings = input.at("archive");
            const auto retention = settings.at("retention_ms").get<std::uint64_t>();
            require(utc && *utc > retention + 1000 && retention >= 60'000 && retention <= 864'000'000,
                "invalid IEC104 archive fixture clock or retention");
            const auto& id = settings.at("identity");
            require(id.is_array() && id.size() == 16 && std::ranges::all_of(id, [](const auto& byte) {
                return byte.is_number_unsigned() && byte.template get<std::uint64_t>() <= UINT8_MAX;
            }), "invalid IEC104 archive fixture identity");
            const sbk::edge::iec104::EvnArchiveStation station{id.get<std::array<std::uint8_t, 16>>(), listener.common_address};
            const auto max_records = settings.at("max_records").get<std::uint32_t>();
            const bool seed = settings.value("seed_fixture", false);
            if (seed) {
                archive_seed_quota = lab::seed_iec104_archive("/archive/evn.db", station, {max_records, 2048}, *utc, retention,
                    listener.offset_minutes);
            }
            archive.emplace(iec104::EvnArchiveWorker::Config{"/archive/evn.db", station, {max_records, 2048}, listener.utc_now,
                retention, listener.offset_minutes, !seed});
            listener.archive = &*archive;
            listener.archive_peer = settings.at("replay_address").get<std::string>();
#else
            throw std::runtime_error("IEC104 archive fixture needs SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB");
#endif
        }
        iec104.emplace(std::move(listener));
#else
        throw std::runtime_error("IEC104 fixture needs SBK_EDGE_ENABLE_IEC104_LAB");
#endif
    }

    [[nodiscard]] lab::EvnReadLab::SolarBkCapture solarbk_capture(Sources sources, Snapshots snapshots,
        domain::RuntimeEpoch epoch, control::SitePowerWindow window) const {
        const auto aggregate = control::aggregate_site_power(sources, window);
        require(!aggregate.error, "invalid SolarBK fixture capture");
        modbus::SolarBkHeader header;
        std::ranges::copy(solarbk->serial, header.serial.begin());
        const auto epoch_seconds = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
        header.captured_at_epoch_seconds = static_cast<std::uint32_t>(std::clamp<std::int64_t>(epoch_seconds, 0, UINT32_MAX));
        header.production_capacity_w = solarbk->production_capacity_w;
        auto valid_until = window.now + window.max_age;
        const auto flag = [&](modbus::SolarBkFeedbackFlag value) {
            header.feedback.flags |= static_cast<std::uint16_t>(value);
        };
        const auto power_w = [&](const control::SitePowerSubtotal& subtotal) -> std::optional<std::int32_t> {
            if (!subtotal.complete() || !subtotal.observed_w || !subtotal.samples) { return std::nullopt; }
            valid_until = std::min(valid_until, subtotal.samples->oldest + window.max_age);
            return static_cast<std::int32_t>(std::clamp<std::int64_t>(*subtotal.observed_w, INT32_MIN, INT32_MAX));
        };
        if (aggregate.pv.configured_sources != 0) { flag(modbus::SolarBkFeedbackFlag::pv_present); }
        if (aggregate.pcs.configured_sources != 0) { flag(modbus::SolarBkFeedbackFlag::pcs_present); }
        if (const auto pv = power_w(aggregate.pv)) {
            header.production_active_power_w = static_cast<double>(*aggregate.pv.observed_w);
            header.feedback.pv_measured_power_w = *pv;
            flag(modbus::SolarBkFeedbackFlag::pv_data_valid);
        }
        if (const auto pcs = power_w(aggregate.pcs)) {
            // Publish only the measured power, because this fixture capture has no PCS availability/readback.
            header.feedback.pcs_measured_power_w = *pcs;
        }
        header.feedback.grid_power_w = power_w(aggregate.pcc).value_or(0);
        for (const auto& source : sources) {
            if (source.role != control::SitePowerRole::pv || !source.snapshot ||
                source.snapshot->stamp().binding != source.expected) { continue; }
            const auto reading = [&](domain::PointId point) {
                const auto value = source.snapshot->read({point}, window.now, window.max_age);
                if (!value || value->quality != domain::PointQuality::good) { return 0.0; }
                valid_until = std::min(valid_until, *value->sampled_at + window.max_age);
                return *value->value;
            };
            header.reactive_power_var += reading(domain::PointId::reactive_power_total);
            header.daily_energy_wh += reading(domain::PointId::daily_energy_generated);
            header.total_energy_wh += reading(domain::PointId::total_energy_generated);
        }
        require(solarbk->devices.size() == sources.size() && sources.size() == snapshots.size(),
            "SolarBK inventory does not match configured sources");
        std::array<modbus::SolarBkInventoryDevice, 4> inventory;
        std::size_t count = 0;
        for (const auto& device : solarbk->devices) {
            const auto source = std::ranges::find_if(sources, [&](const auto& candidate) {
                return candidate.expected.device_id == device.id;
            });
            require(source != sources.end(), "SolarBK fixture device not configured");
            auto& item = inventory[count++];
            item.expected = source->expected;
            item.device_class = device.kind;
            item.profile_id = device.profile;
            item.meter_role = device.meter_role;
            item.snapshot = snapshots[static_cast<std::size_t>(source - sources.begin())];
            std::ranges::copy(device.product, item.product.begin());
        }
        auto map = modbus::SolarBkInputMap::build(header, epoch, window.now, window.max_age, std::span(inventory).first(count));
        require(map.has_value(), "invalid SolarBK inventory capture");
        return {std::move(*map), valid_until};
    }

    Json publish(Sources sources, Snapshots snapshots, DeviceSnapshot::TimePoint at, milliseconds age, milliseconds skew) {
        std::array<northbound::EvnPowerSource, 4> inputs;
        std::size_t count = 0;
        for (const auto& source : sources) {
            if (source.role == control::SitePowerRole::busbar) { continue; }
            const auto role = source.role == control::SitePowerRole::pcc ? northbound::EvnSourceRole::pcc :
                source.role == control::SitePowerRole::pv ? northbound::EvnSourceRole::pv : northbound::EvnSourceRole::pcs;
            inputs[count++] = {source.expected, role, source.point, source.polarity == control::PowerPolarity::inverted, source.snapshot};
        }
        constexpr northbound::EvnScope scope{{{2}}, 1};
        const northbound::EvnCapture capture{scope, ++sequence, at, age, skew};
        const auto configured = std::span(inputs).first(count);
        const auto ready = std::ranges::all_of(configured, [&](const auto& input) {
            if (!input.snapshot || input.snapshot->stamp().binding != input.binding) { return false; }
            const auto power = input.snapshot->read(input.power, at, age);
            return power && power->quality == domain::PointQuality::good;
        });
        const auto view = northbound::project_evn_telemetry(capture, configured, {}, {},
            northbound::EvnExportPolicy{scope, -5000, true, ready, at});
        require(view.value.has_value(), "bad EVN projection");
        const auto& p_out = view.value->fields[static_cast<std::size_t>(northbound::EvnMetric::active_out_kw)];
        Json result{{"event", "evn_published"}, {"sequence", sequence},
            {"p_out_kw", p_out.value ? Json(*p_out.value) : Json(nullptr)},
            {"p_out_quality", static_cast<unsigned>(p_out.quality)}, {"fault", view.value->device_status_fault}};
        if (connector_feed) {
            const auto stamp = [](const auto& time) {
                return time ? Json(duration_cast<nanoseconds>(time->time_since_epoch()).count()) : Json(nullptr);
            };
            const auto field = [&](const auto& item) {
                return Json::array({static_cast<unsigned>(item.quality), item.value ? Json(*item.value) : Json(nullptr),
                    stamp(item.oldest_sample_at), stamp(item.newest_sample_at)});
            };
            auto fields = Json::array();
            for (const auto& item : view.value->fields) { fields.push_back(field(item)); }
            result["projection"] = {{"epoch", scope.runtime_epoch.bytes}, {"site_revision", scope.site_revision},
                {"sequence", sequence}, {"captured_ns", duration_cast<nanoseconds>(at.time_since_epoch()).count()},
                {"max_age_ms", age.count()}, {"max_skew_ms", skew.count()}, {"fields", std::move(fields)},
                {"limit", field(view.value->limit_applied_kw)}, {"fault", view.value->device_status_fault},
                {"enable_applied", view.value->enable_applied}};
        }
        std::optional<lab::EvnReadLab::SolarBkCapture> header;
        if (solarbk) {
            header = solarbk_capture(sources, snapshots, scope.runtime_epoch, {at, age, skew});
            const auto& coverage = header->map.coverage();
            result["solarbk_coverage"] = {{"configured", coverage.configured},
                {"inverter_slots", coverage.inverter_slots}, {"meter_slots", coverage.meter_slots},
                {"irradiation_configured", coverage.irradiation_configured}, {"unmapped_device_ids", coverage.unmapped_device_ids}};
        }
        server.publish(*view.value, ready, std::move(header));
#ifdef SBK_EDGE_IEC104_LAB
        if (iec104) { iec104->publish(*view.value, ready); }
#endif
        return result;
    }
};

Json evaluate(const Fixture& fixture, const Json& request, control::AntiExportShadow& anti_export,
    control::SolarCeilingShadow& solar, EvnProbe* evn) {
    const auto mode = request.at("mode").get<std::string_view>();
    const auto now = steady_clock::now();
#ifdef SBK_EDGE_IEC104_LAB
    if (mode == "iec104_stats") {
        require(evn && evn->iec104, "IEC104 lab listener is disabled");
        const auto status = evn->iec104->report();
        return {{"event", "iec104_stats"}, {"opened", status.opened}, {"closed", status.closed},
            {"activated", status.activated}, {"deactivated", status.deactivated}, {"max_open", status.max_open},
            {"interrogations", status.interrogations}, {"rejected", status.rejected},
            {"periodic_batches", status.periodic_batches}, {"skipped_batches", status.skipped_batches},
            {"selects", status.selects}, {"accepted", status.accepted}, {"committed", status.committed},
            {"denied", status.denied}, {"retired", status.retired}};
    }
#ifdef SBK_EDGE_IEC104_ARCHIVE_LAB
    if (mode == "iec104_archive_stats") {
        require(evn && evn->archive, "IEC104 archive is disabled");
        const auto report = evn->archive->report();
        return {{"event", "iec104_archive_stats"}, {"cursor", report.state.cursor}, {"last_sequence", report.state.last_sequence},
            {"records", report.state.records}, {"expired", report.state.expired}, {"faults", report.faults},
            {"quota_observed", report.quota_observed || evn->archive_seed_quota}};
    }
#endif
#endif
    if (mode == "evn_stats") {
        require(evn && !evn->server.failed(), "EVN fixture failed");
        return {{"event", "evn_stats"}, {"replies", evn->server.replies()}, {"timed_out", evn->server.timed_out()},
            {"max_clients", evn->server.high_watermark()}};
    }
    if (mode == "evn_control_pause") {
        require(evn && evn->server.pause_control(request.at("paused").get<bool>()), "EVN lab control is disabled");
        return {{"event", "evn_control_paused"}};
    }
    if (mode == "evn_control_stats") {
        require(evn && !evn->server.failed(), "EVN fixture failed");
        const auto report = evn->server.control_report();
        require(report.has_value(), "EVN lab control is disabled");
        const auto& policy = report->policy;
        Json result{{"event", "evn_control_stats"}, {"revision", policy.grid.revision},
            {"stored_import_w", policy.grid.stored_import_w}, {"applied_import_w", policy.grid.effective_import_w()},
            {"accepted", report->accepted}, {"committed", report->committed}, {"expired", report->expired},
            {"revoked", report->revoked}, {"setpoint_enabled", policy.grid.setpoint_enabled},
            {"solarbk_external", policy.mode == control::SitePolicyMode::external_slave},
            {"solarbk_heartbeat", policy.external.has_value()},
            {"solarbk_pv_w", nullptr}, {"solarbk_pcs_w", nullptr}};
        if (policy.external) {
            if (policy.external->pv_ceiling_w) { result["solarbk_pv_w"] = *policy.external->pv_ceiling_w; }
            if (policy.external->pcs_target_w) { result["solarbk_pcs_w"] = *policy.external->pcs_target_w; }
        }
        return result;
    }
    if (mode == "discard_increase") {
        require(fixture.limits.has_value(), "CT03 policy is missing");
        const auto ticket = request.at("ticket").get<std::uint64_t>();
        const bool resolved = anti_export.resolve_increase(ticket, control::IncreaseOutcome::definitively_not_applied, now, now);
        return {{"event", "increase_resolved"}, {"resolved", resolved}, {"at_ns", duration_cast<nanoseconds>(now.time_since_epoch()).count()}};
    }
    auto configured = fixture.sources;
    auto sources = std::span(configured).first(fixture.source_count);
    std::array<std::shared_ptr<const DeviceSnapshot>, 4> snapshots;
    const auto& observations = request.at("samples");
    require(observations.is_array() && observations.size() <= sources.size(), "invalid CT01 snapshot count");
    for (const auto& observation : observations) {
        if (observation.is_null()) { continue; }
        const auto id = observation.at("id").get<std::uint32_t>();
        const auto source = std::ranges::find_if(sources, [id](const auto& candidate) {
            return candidate.expected.device_id == id;
        });
        require(source != sources.end() && !source->snapshot, "unknown or duplicate CT01 source");
        require(domain::find_point_definition(source->point.id)->key == observation.at("point").get<std::string_view>(),
            "CT01 point mismatch");
        domain::DeviceSnapshotStamp stamp;
        stamp.binding = {domain::RuntimeEpoch{observation.at("epoch").get<decltype(stamp.binding.runtime_epoch.bytes)>()},
            id, observation.at("config_revision").get<std::uint64_t>(), observation.at("identity_generation").get<std::uint64_t>()};
        stamp.sequence = observation.at("sequence").get<std::uint64_t>();
        std::vector<domain::PointSample> points{{source->point, read_point(observation)}};
        if (mode == "evn_capture" && observation.contains("extra_points")) {
            using Points = std::span<const domain::PointId>;
            const auto permitted = source->role == control::SitePowerRole::pv ? Points(lab::solarbk_inverter_points) :
                source->role == control::SitePowerRole::pcc || source->role == control::SitePowerRole::busbar ?
                Points(lab::solarbk_meter_points) : Points{};
            const auto& extras = observation.at("extra_points");
            require(extras.is_array() && extras.size() <= permitted.size(), "bad northbound fixture points");
            for (const auto& item : extras) {
                const auto* def = domain::find_point_definition(item.at("point").get<std::string_view>());
                require(def && std::ranges::find(permitted, def->id) != permitted.end(), "unexpected northbound point");
                points.push_back({{def->id}, read_point(item)});
            }
        }
        constexpr auto max_points = 1 + std::max(std::size(lab::solarbk_inverter_points), std::size(lab::solarbk_meter_points));
        auto built = domain::build_device_snapshot(stamp, time_at(observation.at("received_ns")), now, std::move(points), max_points);
        require(built.snapshot != nullptr, "invalid CT01 projected snapshot");
        auto& snapshot = snapshots[static_cast<std::size_t>(source - sources.begin())];
        snapshot = std::move(built.snapshot);
        source->snapshot = snapshot.get();
    }
    if (mode == "evn_capture") {
        require(evn, "EVN fixture is disabled");
        return evn->publish(sources, std::span(snapshots).first(sources.size()), now, fixture.max_age, fixture.max_skew);
    }

    require(mode == "normal" || mode == "expired" || mode == "owner_unavailable" || (mode == "limits" && fixture.limits),
        "unknown shadow mode");
    const auto evaluation_at = mode == "expired" ? now + fixture.max_age + 1ms : now;
    const auto started = steady_clock::now();
    const control::SitePowerWindow window{evaluation_at, fixture.max_age, fixture.max_skew};
    const control::ExportShadowContext context{true, mode != "owner_unavailable"};
    control::ExportShadowResult decision{};
    std::optional<control::AntiExportResult> anti_result;
    std::optional<control::SolarCeilingResult> solar_result;
    if (mode == "limits") {
        constexpr control::SiteControlAuthority authority{{{2}}, 1, 1, 1};
        anti_result = anti_export.evaluate(sources, window, fixture.limits->anti_export, context, authority);
        decision = anti_result->base;
        solar_result = solar.evaluate(decision.site, window, fixture.limits->solar, fixture.limits->demand, context, authority);
    } else {
        decision = control::evaluate_export_shadow(sources, window, fixture.policy, context);
    }
    const auto elapsed = duration_cast<nanoseconds>(steady_clock::now() - started).count();
    const auto optional_json = [](const auto& item) { return item ? Json(*item) : Json(nullptr); };
    Json result{{"event", "site_power"}, {"reason", reason_name(decision.reason)}, {"eval_ns", elapsed},
        {"pcc_w", optional_json(decision.site.pcc.observed_w)}, {"pv_w", optional_json(decision.site.pv.observed_w)},
        {"pcs_w", optional_json(decision.site.pcs.observed_w)}, {"load_w", optional_json(decision.site.estimated_load_w)},
        {"proposal_w", optional_json(decision.proposed_production_w)}, {"pcc_stale", decision.site.pcc.stale_sources}};
    if (decision.site.oldest_sample_at && decision.site.newest_sample_at) {
        result["sample_skew_ns"] = duration_cast<nanoseconds>(*decision.site.newest_sample_at - *decision.site.oldest_sample_at).count();
        result["oldest_age_ns"] = duration_cast<nanoseconds>(evaluation_at - *decision.site.oldest_sample_at).count();
    }
    if (anti_result && solar_result) {
        result["limits"] = {
            {"release_reason", reason_name(anti_result->reason)}, {"target_w", optional_json(anti_result->new_target_w)},
            {"ticket", optional_json(anti_result->increase_ticket)}, {"solar_reason", reason_name(solar_result->reason)},
            {"flow_w", optional_json(solar_result->busbar_flow_w)}, {"pv_cap_w", optional_json(solar_result->pv_cap_w)},
            {"pv_budget_w", optional_json(solar_result->controllable_pv_budget_w)},
            {"branch_w", optional_json(decision.site.busbar.observed_w)},
        };
    }
    return result;
}

void emit(const Json& result) { std::cout << result.dump() << '\n' << std::flush; }
}  // namespace

int main(int argc, char** argv) {
    try {
#ifdef SBK_EDGE_IEC104_ARCHIVE_LAB
        if (argc == 3 && std::string_view(argv[1]) == "--seed-iec104-archive") {
            std::ifstream file(argv[2]);
            const auto config = read_fixture(file);
            const auto& listener = config.at("iec104");
            const auto& input = listener.at("archive");
            const auto quota = lab::seed_iec104_archive("/archive/evn.db",
                {input.at("identity").get<std::array<std::uint8_t, 16>>(), listener.at("common_address").get<std::uint16_t>()},
                {input.at("max_records").get<std::uint32_t>(), 2048}, listener.at("simulated_utc_at_start_ms").get<std::uint64_t>(),
                input.at("retention_ms").get<std::uint64_t>(), listener.at("utc_offset_minutes").get<std::int16_t>());
            emit({{"event", "archive_fixture_seeded"}, {"quota_observed", quota}});
            return 0;
        }
#endif
        require(argc == 2 || argc == 4, "usage: sbk-edge-ct01-site-power-lab FIXTURE_JSON [EVN_JSON LAN_INTERFACE]");
        std::ifstream config(argv[1]);
        const Fixture fixture(read_fixture(config));
        control::AntiExportShadow anti_export;
        control::SolarCeilingShadow solar;
        std::unique_ptr<EvnProbe> evn;
        if (argc == 4) {
            std::ifstream evn_config(argv[2]);
            evn = std::make_unique<EvnProbe>(read_fixture(evn_config), argv[3]);
        }
        emit({{"event", "site_power_ready"}});
        std::array<char, 8192> command{};
        while (std::cin.getline(command.data(), static_cast<std::streamsize>(command.size()))) {
            if (std::string_view(command.data()) == "quit") {
                emit({{"event", "site_power_stopped"}});
                return 0;
            }
            emit(evaluate(fixture, Json::parse(command.data()), anti_export, solar, evn.get()));
        }
        throw std::runtime_error("CT01 lab did not receive quit");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
