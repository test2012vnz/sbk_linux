#include "catalog_main.hpp"
#include <sbk_edge/update/development/manager_catalog.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cerrno>
#include <filesystem>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace update::development;
using Json = nlohmann::json;
template<class T> std::string hex(const T& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out; out.reserve(bytes.size() * 2);
    for (auto c : bytes) { out += digits[c >> 4U]; out += digits[c & 15U]; } return out;
}
Json version(const ipc::manager_config::Version& v) {
    return {{"store", hex(v.store)}, {"binding", v.binding}, {"epoch", hex(v.epoch)}, {"revision", v.revision}, {"generation", hex(v.generation)}};
}
Json owner_report(const ipc::manager_config::ConfigCatalog& owner) {
    auto documents = Json::array();
    for (const auto& d : owner.documents) { documents.push_back({{"name", d.name}, {"schema_id", d.schema_id}, {"schema_version", d.schema_version}}); }
    const auto name = owner.owner == ipc::manager_config::CatalogOwner::primary ? "primary" :
        owner.owner == ipc::manager_config::CatalogOwner::polling ? "polling" : "time_policy";
    Json result{{"owner", name}, {"producer", hex(owner.producer)}, {"sequence", owner.sequence}, {"sampled_ns", owner.sampled_ns}, {"version", version(owner.current)},
        {"hardware_sha256", hex(owner.hardware)}, {"content_sha256", hex(owner.content)},
        {"generation_metadata_format", owner.generation_metadata_format}, {"store_metadata_format", owner.store_metadata_format}, {"documents", std::move(documents)}};
    if (owner.inventory) {
        const auto& inventory = *owner.inventory;
        result["inventory"] = {{"sha256", hex(inventory.digest)}, {"binding_count", inventory.binding_count}, {"generation_count", inventory.generation_count},
            {"began_ns", inventory.began_ns}, {"valid_until_ns", inventory.valid_until_ns}, {"formats", Json::array()}};
        for (const auto& row : inventory.formats) {
            Json format{{"id", row.id}, {"present", row.observed.has_value()}};
            if (row.observed) { format["minimum"] = row.observed->minimum; format["maximum"] = row.observed->maximum; }
            result["inventory"]["formats"].push_back(std::move(format));
        }
    }
    return result;
}
Json report(const CatalogReadResult& r, std::uint64_t sequence, CatalogRequirements required) {
    Json out{{"event", "catalog_result"}, {"input_sequence", sequence}, {"ready", r.catalog.has_value()},
        {"failure", catalog_failure_name(r.failure)}, {"config_owners_only", !required.archive && !required.time_policy},
        {"requires_archive", required.archive}, {"requires_time_policy", required.time_policy}, {"requires_storage_inventory", required.storage_inventory},
        {"catalog_complete", false}, {"install_authority", false}};
    if (!r.catalog) { return out; }
    const auto& c = *r.catalog;
    out["manager_instance"] = hex(c.manager); out["host_boot"] = hex(c.host_boot);
    out["namespace_device"] = c.clock.namespace_device.value(); out["namespace_inode"] = c.clock.namespace_inode.value();
    out["captured_ns"] = c.captured_ns; out["valid_until_ns"] = c.valid_until_ns;
    out["owners"] = Json::array();
    for (const auto& owner : c.owners) { out["owners"].push_back(owner_report(owner)); }
    if (c.time_policy) { out["time_policy"] = owner_report(*c.time_policy); }
    if (c.archive) {
        const auto& a = *c.archive;
        out["archive"] = {{"producer", hex(a.producer)}, {"sequence", a.sequence}, {"sampled_ns", a.sampled_ns}, {"valid_until_ns", a.valid_until_ns},
            {"hardware_sha256", hex(a.hardware)}, {"station_identity", hex(a.station)}, {"common_address", a.common_address}, {"data_schema", a.data_schema},
            {"lineage_format", a.lineage->format}, {"branch", hex(a.lineage->branch)},
            {"origin", a.lineage->origin == ipc::manager_config::ArchiveOrigin::created ? "created" : "adopted"},
            {"operation", a.lineage->operation ? Json(hex(*a.lineage->operation)) : Json(nullptr)}};
    }
    return out;
}
}
nlohmann::json manager_catalog_report(const CatalogReadResult& result, std::uint64_t sequence, CatalogRequirements required) {
    return report(result, sequence, required);
}
int catalog_main(const char* endpoint, const char* keys, const char* hardware, bool archive, bool time_policy) {
    try {
        platform::linux::ProcessSignalBridge signals; platform::linux::BoundedStdout output;
        struct stat input_stat{}; if (::fstat(STDIN_FILENO, &input_stat) || !S_ISFIFO(input_stat.st_mode)) { return 2; }
        const auto profile = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_file(hardware);
        if (!profile.valid()) { return 2; }
        ipc::ProfileHash digest{}; const auto& text = profile.profile->sha256();
        for (std::size_t i = 0; i < digest.size(); ++i) { digest[i] = static_cast<std::uint8_t>(std::stoul(text.substr(i * 2, 2), nullptr, 16)); }
        const std::filesystem::path vault(keys);
        const CatalogRequirements required{archive, time_policy};
        ManagerCatalogClient client({endpoint, vault / "catalog.secret", vault / "catalog.public", vault / "server.public", {}, {}}, digest, required);
        if (!output.write_line(Json{{"event", "catalog_ready"}, {"config_owners_only", !archive && !time_policy}, {"requires_archive", archive},
            {"requires_time_policy", time_policy}, {"catalog_complete", false}, {"install_authority", false}}.dump())) { return 5; }
        std::string line; line.reserve(32); std::array<char, 128> buffer{}; std::uint64_t sequence{}; bool stopping{};
        while (!stopping && !signals.cancellation().stop_requested()) {
            signals.wait_until(std::chrono::steady_clock::now());
            pollfd input{STDIN_FILENO, POLLIN, 0}; const auto n = ::poll(&input, 1, 50);
            if (n < 0) { if (errno == EINTR) { continue; } return 3; }
            if (!n) { continue; }
            if (input.revents & (POLLHUP | POLLERR | POLLNVAL)) { break; }
            const auto count = ::read(STDIN_FILENO, buffer.data(), buffer.size());
            if (count < 0) { if (errno == EINTR || errno == EAGAIN) { continue; } return 3; }
            if (!count) { break; }
            for (std::ptrdiff_t i = 0; i < count; ++i) {
                const auto c = buffer[static_cast<std::size_t>(i)];
                if (c != '\n') { if (line.size() == 32) { return 2; } line += c; continue; }
                if (line == "quit") { stopping = true; break; }
                if (line != "capture" || sequence == UINT64_MAX) { return 2; }
                signals.wait_until(std::chrono::steady_clock::now());
                if (signals.cancellation().stop_requested()) { stopping = true; break; }
                const auto result = client.capture(std::chrono::steady_clock::now() + std::chrono::milliseconds(500), signals.cancellation());
                signals.wait_until(std::chrono::steady_clock::now());
                if (signals.cancellation().stop_requested()) { stopping = true; break; }
                if (!output.write_line(report(result, ++sequence, required).dump())) { return 5; } line.clear();
            }
        }
        client.stop(); return output.finish() && signals.finish() ? 0 : 5;
    } catch (const std::exception&) { return 2; }
}
