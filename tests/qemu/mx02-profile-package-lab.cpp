#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/modbus/pty_rtu_pool.hpp>
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>
#include <sbk_edge/profiles/modbus_profile_package.hpp>

#include "profiles/mx02_golden.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace std::chrono_literals;
using Json = nlohmann::json;
using profiles::ModbusProfilePackage;
constexpr std::string_view profile_id = "sungrow.string-inverter";
constexpr std::string_view selector = "selection.json";
constexpr std::string_view pending = "selection.next";
constexpr std::size_t selector_limit = 1024;
constexpr int injected_exit = 87;

void require(bool condition, const char* code) { if (!condition) { throw std::runtime_error(code); } }
void checked(platform::FileResult result, const char* code) { require(result.ok(), code); }

struct Reference {
    unsigned revision;
    std::string manifest_sha, payload_sha;
    bool operator==(const Reference&) const = default;
};

Reference reference(const ModbusProfilePackage& package) {
    const auto revision = package.profile->revision();
    require(package.profile->id() == profile_id && (revision == 1 || revision == 2), "lab_profile_scope");
    return {revision, package.manifest_sha256, package.profile_sha256};
}

std::string directory(unsigned revision) { return "revision-" + std::to_string(revision); }

Json encode(const Reference& ref) {
    return {{"revision", ref.revision}, {"manifest_sha256", ref.manifest_sha}, {"profile_sha256", ref.payload_sha}};
}

Reference decode(const Json& value) {
    require(value.is_object() && value.size() == 3, "selector_reference");
    const auto& revision = value.at("revision");
    require(revision.is_number_unsigned() && (revision == 1 || revision == 2), "selector_revision");
    return {revision.get<unsigned>(), value.at("manifest_sha256").get<std::string>(),
        value.at("profile_sha256").get<std::string>()};
}

struct Selection {
    std::uint64_t generation;
    Reference active;
    std::optional<Reference> previous;
};

Json encode(const Selection& selection) {
    return {{"generation", selection.generation}, {"active", encode(selection.active)},
        {"previous", selection.previous ? encode(*selection.previous) : Json(nullptr)}};
}

enum class Cut { none, before_write, before_replace, after_replace, after_sync };

Cut cut_arg(std::string_view arg) {
    if (arg == "before-write") { return Cut::before_write; }
    if (arg == "before-replace") { return Cut::before_replace; }
    if (arg == "after-replace") { return Cut::after_replace; }
    if (arg == "after-sync") { return Cut::after_sync; }
    throw std::invalid_argument("invalid_cut");
}

void checkpoint(Cut selected, Cut current) { if (selected == current) { ::_exit(injected_exit); } }

class PackageStore {
public:
    explicit PackageStore(const std::filesystem::path& root) {
        auto opened = platform::linux::open_durable_files(root);
        require(opened.ok(), "store_lock");
        files_ = std::move(opened.files);
    }

    ModbusProfilePackage load(const Reference& ref) {
        auto result = profiles::load_modbus_profile_package(*files_, directory(ref.revision));
        require(result.package && reference(*result.package) == ref, "selected_package_integrity");
        return std::move(*result.package);
    }

    std::optional<Selection> read() {
        checked(files_->check_root(), "store_root_changed");
        const auto record = files_->read(selector, selector_limit);
        if (record.error == platform::FileError::missing) { return {}; }
        checked(record, "selector_read");
        const auto json = Json::parse(record.bytes);
        require(json.is_object() && json.size() == 3 && json.dump() == record.bytes, "selector_record");
        const auto& generation = json.at("generation");
        require(generation.is_number_unsigned() && generation > 0, "selector_generation");
        auto active = decode(json.at("active"));
        const auto& previous = json.at("previous");
        auto predecessor = previous.is_null() ? std::optional<Reference>{} : decode(previous);
        require(generation == 1 ? active.revision == 1 && !predecessor :
            predecessor && predecessor->revision != active.revision, "selector_chain");
        (void)load(active);
        if (predecessor) { (void)load(*predecessor); }
        return Selection{generation.get<std::uint64_t>(), std::move(active), std::move(predecessor)};
    }

    void check_candidate(const ModbusProfilePackage& package) {
        const auto ref = reference(package);
        const auto entries = files_->list(directory(ref.revision), 2);
        if (entries.error != platform::FileError::missing) { (void)load(ref); }
    }

    void install(const ModbusProfilePackage& package) {
        const auto ref = reference(package);
        const auto final = directory(ref.revision);
        const auto entries = files_->list(final, 2);
        if (entries.error != platform::FileError::missing) { (void)load(ref); return; }

        const auto stage = "stage-" + final;
        const auto staged = files_->list(stage, 2);
        if (staged.error != platform::FileError::missing) {
            checked(staged, "package_staging_layout");
            for (const auto& item : staged.entries) {
                require(!item.directory && (item.name == profiles::profile_manifest_name ||
                    item.name == profiles::profile_payload_name), "package_staging_layout");
            }
            for (const auto& item : staged.entries) { checked(files_->remove_file(stage + '/' + item.name), "staging_cleanup"); }
            checked(files_->remove_directory(stage), "staging_cleanup");
        }
        checked(files_->create_directory(stage), "package_stage_create");
        checked(files_->write_new(stage + "/manifest.json", package.manifest), "package_stage_manifest");
        checked(files_->write_new(stage + "/profile.json", package.payload), "package_stage_payload");
        auto staged_package = profiles::load_modbus_profile_package(*files_, stage);
        require(staged_package.package && reference(*staged_package.package) == ref, "stage_readback");
        checked(files_->sync_directory(stage), "package_stage_sync");
        checked(files_->publish_directory(stage, final), "package_publish");
        checked(files_->sync_directory({}), "package_root_sync");
        (void)load(ref);
    }

    void publish(const Selection& state, Cut cut) {
        checked(files_->check_root(), "store_root_changed");
        (void)load(state.active);
        if (state.previous) { (void)load(*state.previous); }
        checkpoint(cut, Cut::before_write);
        const auto stale = files_->read(pending, selector_limit);
        if (stale.ok()) { checked(files_->remove_file(pending), "selector_cleanup"); }
        else { require(stale.error == platform::FileError::missing, "selector_pending_unsafe"); }
        checked(files_->write_new(pending, encode(state).dump()), "selector_stage");
        checkpoint(cut, Cut::before_replace);
        checked(files_->replace_file(pending, selector), "selector_replace");
        checkpoint(cut, Cut::after_replace);
        checked(files_->sync_directory({}), "selector_sync");
        checkpoint(cut, Cut::after_sync);
        const auto reopened = read();
        require(reopened && encode(*reopened) == encode(state), "selector_readback");
    }

private:
    std::unique_ptr<platform::DurableFiles> files_;
};

std::string format_epoch(const domain::RuntimeEpoch& epoch) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string name;
    for (const auto byte : epoch.bytes) {
        name.push_back(digits[byte >> 4U]);
        name.push_back(digits[byte & 15U]);
    }
    return name;
}

Json live_memory() {
    std::ifstream meminfo("/proc/meminfo");
    auto readings = Json::object();
    for (std::string line; std::getline(meminfo, line);) {
        for (const std::string key : {"MemTotal", "MemAvailable", "SwapTotal"}) {
            if (line.starts_with(key + ':')) { readings[key] = std::stoull(line.substr(key.size() + 1)); }
        }
    }
    require(readings.size() == 3, "proc_meminfo");
    return readings;
}

Json decode_samples(const profiles::ModbusReadProfile& profile, std::size_t block_index,
    std::span<const std::uint16_t> words, platform::MonotonicClock::TimePoint time) {
    std::array<domain::PointSample, profiles::max_profile_points> samples{};
    const auto used = profile.decode_block(block_index, profiles::BlockRead::received, words, time, samples);
    require(used && *used != 0, "probe_decode");
    const auto& block = profile.blocks()[block_index];
    auto rows = Json::array();
    for (std::size_t idx = 0; idx < *used; ++idx) {
        const auto& sample = samples[idx];
        const auto* point = domain::find_point_definition(sample.key.id);
        require(point && sample.reading.quality == domain::PointQuality::good && sample.reading.value, "probe_quality");
        rows.push_back({{"point", point->key}, {"instance", sample.key.instance}, {"unit", point->unit},
            {"register", block.address + block.points[idx].word_offset}, {"value", *sample.reading.value}, {"quality", "good"}});
    }
    return rows;
}

struct Probe {
    const std::filesystem::path hardware_path, pty;

    std::optional<Json> operator()(const ModbusProfilePackage& package) const {
        const auto hw = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(hardware_path);
        require(hw.valid() && hw.profile->inventory().environment == domain::Environment::lab &&
            hw.profile->inventory().rs485_ports.size() == 1, "lab_hardware_scope");
        const auto& profile = *package.profile;
        require(profile.identity() && profile.transport() == profiles::ReadTransport::rtu &&
            profile.function() == profiles::ReadFunction::input_registers, "lab_probe_scope");
        const auto& port = hw.profile->inventory().rs485_ports.front().id;
        const std::array bindings{modbus::PtyBinding{port, pty}};
        modbus::PtyRtuPool session(*hw.profile, bindings);
        platform::SteadyClock clock;
        const platform::ResourceOperation operation{clock, clock.now() + 4s};
        const auto runtime = platform::linux::LinuxRuntimeEpochProvider{}.create(operation);
        require(runtime.successful(), "probe_epoch");
        const auto identity = *profile.identity();
        std::array<std::uint16_t, profiles::max_registers_per_block> words{};
        auto read = std::span(words).first(identity.count);
        if (session.read_input(port, 1, identity.address, read, operation) != modbus::ReadStatus::ok ||
            !profile.matches_device(read)) { return {}; }
        auto rows = Json::array();
        for (std::size_t index = 0; index < profile.blocks().size(); ++index) {
            const auto& block = profile.blocks()[index];
            read = std::span(words).first(block.count);
            if (session.read_input(port, 1, block.address, read, operation) != modbus::ReadStatus::ok ||
                operation.interruption()) { return {}; }
            try {
                for (auto& row : decode_samples(profile, index, read, clock.now())) { rows.push_back(std::move(row)); }
            } catch (const std::runtime_error&) { return {}; }
        }
        return Json{{"runtime_epoch", format_epoch(*runtime.epoch)}, {"profile", encode(reference(package))},
            {"rows", std::move(rows)}, {"live_memory_kib", live_memory()}};
    }
};

Json preview(const ModbusProfilePackage& input) {
    const auto& profile = *input.profile;
    require(profile.blocks().size() == 1 && profile.blocks()[0].address == fixtures::sg33cx::telemetry_address &&
        profile.blocks()[0].count == fixtures::mx02::telemetry.size(), "preview_scope");
    return decode_samples(profile, 0, fixtures::mx02::telemetry, platform::MonotonicClock::TimePoint{});
}

ModbusProfilePackage candidate(const std::filesystem::path& root, std::string_view child) {
    auto input = platform::linux::open_durable_files(root);
    require(input.ok(), "package_input_root");
    auto result = profiles::load_modbus_profile_package(*input.files, child);
    require(result.package.has_value(), "package_validation");
    return std::move(*result.package);
}

Json observed(const Selection& state, const ModbusProfilePackage& package, const Probe& probe, std::string_view outcome) {
    auto verified = probe(package);
    require(verified.has_value(), "active_probe_rejected");
    return {{"outcome", outcome}, {"selection", encode(state)}, {"observation", std::move(*verified)}};
}

Json run(std::string_view action, PackageStore& store, const Probe& probe,
    std::optional<ModbusProfilePackage> input, Cut cut) {
    const auto old = store.read();
    if (action == "seed") {
        require(!old && input && reference(*input).revision == 1, "seed_precondition");
        const Selection initial{1, reference(*input), {}};
        auto result = observed(initial, *input, probe, "seeded");
        store.install(*input);
        store.publish(initial, cut);
        return result;
    }
    require(old.has_value(), "store_uninitialized");
    const auto active = store.load(old->active);
    if (action == "inspect") { return observed(*old, active, probe, "active"); }
    if (action == "preview") {
        require(input.has_value(), "missing_package");
        store.check_candidate(*input);
        return {{"outcome", "preview"}, {"selection", encode(*old)}, {"candidate", encode(reference(*input))},
            {"active_preview", preview(active)}, {"candidate_preview", preview(*input)}};
    }
    require(old->generation < std::numeric_limits<std::uint64_t>::max(), "generation_exhausted");
    if (action == "apply") {
        require(input.has_value(), "missing_package");
        const auto ref = reference(*input);
        store.check_candidate(*input);
        if (ref == old->active) { return {{"outcome", "already_active"}, {"selection", encode(*old)}}; }
        require(ref.revision > old->active.revision, "use_explicit_rollback");
        auto tested = probe(*input);
        if (!tested) { return observed(*old, active, probe, "trial_rejected_recovered"); }
        const Selection next{old->generation + 1, ref, old->active};
        store.install(*input);
        store.publish(next, cut);
        return {{"outcome", "applied"}, {"selection", encode(next)}, {"observation", std::move(*tested)}};
    }
    require(action == "rollback" && old->previous && old->previous->revision < old->active.revision, "rollback_precondition");
    const auto predecessor = store.load(*old->previous);
    const Selection next{old->generation + 1, *old->previous, old->active};
    auto result = observed(next, predecessor, probe, "rolled_back");
    store.publish(next, cut);
    return result;
}
}  // namespace

int main(int argc, char** argv) {
    ::umask(0077);
    try {
        require(argc >= 5, "usage");
        const std::string_view action = argv[1];
        const bool has_input = action == "seed" || action == "apply" || action == "preview";
        const int args = has_input ? 7 : 5;
        const bool fault = argc == args + 1;
        require(argc == args || fault, "usage");
        require(!fault || action == "apply" || action == "rollback", "fault_scope");
        const auto cut = fault ? cut_arg(argv[args]) : Cut::none;
        PackageStore store(argv[2]);
        auto input = has_input ? std::optional(candidate(argv[5], argv[6])) : std::nullopt;
        std::cout << run(action, store, Probe{argv[3], argv[4]}, std::move(input), cut).dump() << '\n';
        return 0;
    } catch (const Json::exception&) {
        std::cout << "{\"outcome\":\"rejected\",\"reason\":\"invalid_record\"}\n";
    } catch (const std::exception& error) {
        std::cout << Json{{"outcome", "rejected"}, {"reason", error.what()}}.dump() << '\n';
    }
    return 2;
}
