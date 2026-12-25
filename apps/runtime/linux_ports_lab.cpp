#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/platform/linux/port_observer.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>
#ifdef SBK_EDGE_HORUS_WAN_BENCH
#include <sbk_edge/ipc/development/health_report.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/process_support.hpp>
#include "horus_wan_ports.hpp"

#include <nlohmann/json.hpp>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <functional>
#include <iostream>
#include <limits>
#include <poll.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace sbk::edge::domain;
using namespace std::chrono_literals;
using Sample = ipc::RuntimeReadSource::PortObservation;
using platform::linux::ObservedLink;
using platform::linux::ObservedNode;
using platform::linux::PortObserver;

struct Binding {
    std::string selector;
    SelectorKind selector_kind{SelectorKind::interface_name};
    std::optional<ObservedLink> link;
    std::optional<ObservedNode> node;
    bool revoked{};
};

bool matches(const Binding& port, const ObservedLink& link) {
    return port.selector_kind == SelectorKind::interface_name ? port.selector == link.name : port.selector == link.mac;
}

void unavailable(ipc::ResourceRecord& row, ResourceErrorCode reason) {
    row.availability = Availability::unavailable;
    row.status_reason = reason;
    row.admin_up.reset();
    row.observed_carrier.reset();
    if (row.key.kind == ResourceKind::rs485) {
        row.node_present = reason == ResourceErrorCode::resource_not_found ? std::optional<bool>{false} : std::nullopt;
    }
}

void present(ipc::ResourceRecord& row, const ObservedLink* link = nullptr) {
    row.availability = Availability::available;
    row.status_reason.reset();
    if (link) {
        row.admin_up = link->admin_up;
        row.observed_carrier = link->carrier < 0 ? LinkState::unknown : link->carrier == 0 ? LinkState::down : LinkState::up;
    } else { row.node_present = true; }
}

ipc::ProfileHash profile_hash(std::string_view hex) {
    ipc::ProfileHash hash{};
    if (hex.size() != hash.size() * 2) { throw std::runtime_error("p3_profile_hash_invalid"); }
    for (auto& byte : hash) {
        const auto parsed = std::from_chars(hex.data(), hex.data() + 2, byte, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != hex.data() + 2) { throw std::runtime_error("p3_profile_hash_invalid"); }
        hex.remove_prefix(2);
    }
    return hash;
}

class Inventory final {
public:
    using Links = std::function<platform::linux::LinkObservation()>;
    using Node = std::function<platform::linux::NodeObservation(std::string_view)>;

    Inventory(const HardwareProfile& profile, Links links, Node node = {})
        : links_(std::move(links)), node_(std::move(node)) {
        const auto& inventory = profile.inventory();
        if (inventory.environment != Environment::lab ||
            std::ranges::any_of(inventory.peripherals, [](const auto& declaration) { return declaration.present; })) {
            throw std::runtime_error("p3_ports_lab_profile_required");
        }
        const platform::SteadyClock clock;
        const auto epoch = platform::linux::LinuxRuntimeEpochProvider{}.create({clock, clock.now() + 100ms});
        if (!epoch.successful()) { throw std::runtime_error("p3_runtime_epoch_unavailable"); }
        state_.view = {epoch.epoch->bytes, 1, profile_hash(profile.sha256())};
        state_.profile_id = inventory.profile_id;
        state_.profile_revision = inventory.profile_revision;
        state_.profile_schema_version = inventory.schema_version;
        state_.status_revision = 1;
        state_.provenance = {false, false, false};
        state_.linux_observer = true;
        const auto started_at = std::chrono::steady_clock::now();
        const auto observed = links_();
        if (!observed.valid) { throw std::runtime_error("p3_link_inventory_unavailable"); }
        for (const auto& port : inventory.ethernet_ports) {
            auto& row = record(ResourceKind::ethernet, port.id, port.required);
            if (port.selector_kind == SelectorKind::device_tree_path) { reject("p3_selector_unsupported", row); }
            Binding binding;
            binding.selector_kind = port.selector_kind;
            binding.selector = port.selector;
            for (const auto& link : observed.links) {
                if (!matches(binding, link)) { continue; }
                if (binding.link) { reject("p3_resource_ambiguous", row); }
                binding.link = link;
            }
            if (binding.link && std::ranges::find(observed.deleted, binding.link->index) != observed.deleted.end()) {
                reject("p3_identity_changed", row);
            }
            if (binding.link && std::ranges::any_of(bindings_, [&](const auto& other) {
                    return other.link && other.link->index == binding.link->index;
                })) { reject("p3_duplicate_resource", row); }
            bind(row, std::move(binding));
        }
        for (const auto& port : inventory.rs485_ports) {
            auto& row = record(ResourceKind::rs485, port.id, port.required);
            if (!node_) {
                bind(row, Binding{}, false);
                continue;
            }
            if (port.adapter != "linux_termios" || port.direction_backend != "kernel_rs485" ||
                !PortObserver::valid_node_path(port.device)) { reject("p3_selector_unsupported", row); }
            Binding binding;
            binding.selector = port.device;
            auto observation = node_(binding.selector);
            binding.node = std::move(observation.node);
            if (binding.node && std::ranges::any_of(bindings_, [&](const auto& other) {
                    return other.node && binding.node->same_live_node(*other.node);
                })) { reject("p3_duplicate_resource", row); }
            bind(row, std::move(binding), observation.not_found);
        }
        for (const auto type : {ResourceKind::wifi, ResourceKind::bluetooth, ResourceKind::cellular,
                               ResourceKind::rtc, ResourceKind::watchdog}) {
            auto& row = record(type, {}, false);
            row.resolution = ResolutionOutcome::not_declared;
            row.availability = Availability::not_applicable;
            row.health = ResourceHealth::not_applicable;
        }
        publish(started_at);
    }

    [[nodiscard]] std::shared_ptr<const Sample> read() const { return sample_.load(); }

    void observe() {
        const auto started_at = std::chrono::steady_clock::now();
        const auto links = links_();
        bool changed = false;
        for (std::size_t i = 0; i < bindings_.size(); ++i) {
            auto& binding = bindings_[i];
            auto& row = state_.resources[i];
            const auto previous = row;
            if (binding.revoked || row.resolution != ResolutionOutcome::resolved) { continue; }
            if (binding.link) {
                const auto index = binding.link->index;
                const auto current = std::ranges::find(links.links, index, &ObservedLink::index);
                if (!links.valid || current == links.links.end() || current->mac != binding.link->mac ||
                    !matches(binding, *current) || std::ranges::find(links.deleted, index) != links.deleted.end()) {
                    binding.revoked = true;
                    unavailable(row, ResourceErrorCode::resource_unavailable);
                } else { present(row, &*current); }
            } else {
                const auto current = node_(binding.selector);
                if (!current.node || !current.node->same_live_node(*binding.node)) {
                    binding.revoked = true;
                    unavailable(row, current.not_found ? ResourceErrorCode::resource_not_found :
                                                         ResourceErrorCode::resource_unavailable);
                } else { present(row); }
            }
            changed = changed || previous != row;
        }
        if (changed) {
            if (state_.status_revision == std::numeric_limits<std::uint64_t>::max()) {
                throw std::runtime_error("p3_status_revision_exhausted");
            }
            ++state_.status_revision;
        }
        publish(started_at);
    }

private:
    const Links links_;
    const Node node_;
    ipc::Snapshot state_;
    std::vector<Binding> bindings_;
    std::atomic<std::shared_ptr<const Sample>> sample_;

    ipc::ResourceRecord& record(ResourceKind type, std::string id, bool required) {
        auto& row = state_.resources.emplace_back();
        row.key = {type, std::move(id)};
        row.required = required;
        return row;
    }

    [[noreturn]] static void reject(const char* error, const ipc::ResourceRecord& row) {
        std::cerr << error << ' ' << row.key.id << '\n';
        throw std::runtime_error("p3_inventory_rejected");
    }

    void bind(ipc::ResourceRecord& row, Binding binding, bool not_found = true) {
        if (binding.link || binding.node) {
            row.resolution = ResolutionOutcome::resolved;
            present(row, binding.link ? &*binding.link : nullptr);
        } else {
            if (row.required) { reject("p3_required_resource_unavailable", row); }
            const auto reason = not_found ? ResourceErrorCode::resource_not_found : ResourceErrorCode::resource_unavailable;
            row.resolution_reason = reason;
            unavailable(row, reason);
        }
        bindings_.push_back(std::move(binding));
    }

    void publish(MonotonicTime sampled_at) {
        state_.lifecycle = std::ranges::any_of(state_.resources, [](const auto& row) {
            return row.availability == Availability::unavailable;
        }) ? RuntimeLifecycle::degraded : RuntimeLifecycle::running;
        sample_.store(std::make_shared<const Sample>(Sample{state_, sampled_at}));
    }
};
}  // namespace

#ifdef SBK_EDGE_HORUS_WAN_BENCH
int sbk::edge::runtime::run_horus_wan_ports(const char* hardware, const char* ipc_config) {
    using Json = nlohmann::json;
    if (::geteuid() == 0) { return 2; }
    platform::linux::ProcessSignalBridge signals;
    platform::linux::BoundedStdout output;
    const auto profile = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}
        .load_profile_file(hardware);
    if (!profile.valid() || profile.profile->inventory().board.update_platform_id != "horus-r1-ota-bench") { return 2; }
    const auto input = platform::read_regular_file(ipc_config, 16 * 1024);
    if (!input.successful()) { return 2; }
    const auto settings = Json::parse(input.bytes);
    if (!settings.is_object() || settings.size() != 5 || !settings.at("schema_version").is_number_integer() ||
        settings.at("schema_version") != 1 || settings.at("resource_profile") != "low_memory_256_mib") { return 2; }
    const auto path = [&settings](const char* key) {
        const auto text = settings.at(key).get<std::string>();
        const std::filesystem::path value(text);
        if (!value.is_absolute() || text.find('\0') != text.npos) { throw std::invalid_argument("horus_wan_ipc_path"); }
        return value;
    };
    const platform::SteadyClock clock;
    platform::linux::NetlinkLinkObserver observer;
    Inventory inventory(*profile.profile, [&] { return observer.read({clock, clock.now() + 100ms}); });
    ipc::QueryServerOptions options;
    options.endpoint_directory = path("endpoint_directory");
    options.secret_key_file = path("secret_key_file");
    options.peers = {{path("manager_public_key_file"), "horus-wan-web"}};
    options.resource_profile = ipc::ResourceProfile::low_memory_256_mib;
    options.runtime.linux_ports = [&] { return inventory.read(); };
    ipc::QueryServer server(std::move(options));
    server.start();
    const auto view = inventory.read()->snapshot.view;
    const Json ready{{"event", "production_bootstrap_ready"}, {"bootstrap_ready", true}, {"ready_for_control", false},
        {"runtime_epoch", ipc::development::health_identity(view.epoch)}, {"generation", view.generation}};
    if (!output.write_line(ready.dump())) { return 1; }
    while (!signals.cancellation().stop_requested()) {
        signals.wait_until(clock.now() + 150ms);
        if (!signals.cancellation().stop_requested()) { inventory.observe(); }
    }
    server.stop();
    return output.finish() && signals.finish() ? 0 : 1;
}
#else
int main(int argc, char** argv) {
    ::umask(0177);
    if (argc != 7) {
        std::cerr << "usage: sbk-edge-linux-ports-lab IPC_DIR KEYS_DIR HARDWARE_JSON NETNS DEVPTS standard|low_memory_256_mib\n";
        return 2;
    }
    try {
        const std::string_view mode(argv[6]);
        const bool low_memory = mode == "low_memory_256_mib";
        if (!low_memory && mode != "standard") { throw std::runtime_error("p3_capacity_invalid"); }
        PortObserver observer(argv[4], argv[5]);
        const auto profile = config::HardwareConfigLoader(low_memory ? config::HardwareCapacityProfile::low_memory_256_mib :
            config::HardwareCapacityProfile::standard).load_profile_file(argv[3]);
        if (!profile.valid()) { throw std::runtime_error("p3_profile_invalid"); }
        // On rejection there is no listener and no immutable view to publish.
        Inventory inventory(*profile.profile, [&] { return observer.links(); },
            [&](std::string_view path) { return observer.node(path); });
        ipc::QueryServerOptions options;
        const std::filesystem::path keys(argv[2]);
        options.endpoint_directory = argv[1];
        options.secret_key_file = keys / "server.secret";
        options.peers = {{keys / "allowed.public", "p3-reader"}, {keys / "denied.public", "p3-denied", false}};
        options.runtime.linux_ports = [&] { return inventory.read(); };
        if (low_memory) { options.resource_profile = ipc::ResourceProfile::low_memory_256_mib; }
        ipc::QueryServer server(std::move(options));
        server.start();
        std::cout << "p3_listening\n" << std::flush;
        for (;;) {
            pollfd input{STDIN_FILENO, POLLIN, 0};
            const int status = ::poll(&input, 1, 150);
            if (status > 0 || (status < 0 && errno != EINTR)) { break; }
            if (status == 0) { inventory.observe(); }
        }
        server.stop();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
#endif
