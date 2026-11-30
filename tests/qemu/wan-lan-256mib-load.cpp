#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/query.hpp>
#include <sbk_edge/domain/resource_status.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <thread>
#include <variant>

int main(int argc, char** argv) {
    namespace ipc = sbk::edge::ipc;
    namespace mc = ipc::manager_config;
    using sbk::edge::domain::RuntimeLifecycle;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    const auto mode = argc == 6 ? std::string_view(argv[5]) : std::string_view{};
    if (argc != 5 && mode != "--evn-control" && mode != "--solarbk-control" && mode != "--iec104" && mode != "--iec104-control") {
        std::cerr << "Usage: wan-lan-load MANAGER_ENDPOINT MANAGER_KEYS RUNTIME_ENDPOINT RUNTIME_KEYS"
                  << " [--evn-control|--solarbk-control|--iec104|--iec104-control]\n";
        return 2;
    }
    const unsigned rounds = mode == "--iec104-control" ? 96U :
        mode == "--solarbk-control" || mode == "--iec104" ? 72U : mode == "--evn-control" ? 56U : 40U;
    constexpr unsigned expected_resources = 9;
    constexpr unsigned expected_revision = 1;
    try {
        const std::filesystem::path manager_keys{argv[2]}, runtime_keys{argv[4]};
        // The net-agent owns the only network principal session in this profile.
        mc::Client manager({argv[1], manager_keys / "observer.secret", manager_keys / "observer.public",
                            manager_keys / "server.public", {}, {}});
        ipc::QueryClient runtime({argv[3], runtime_keys / "allowed.secret", runtime_keys / "allowed.public",
                                  runtime_keys / "server.public", {}, false, ipc::ResourceProfile::low_memory_256_mib});
        std::chrono::microseconds max_pair{};
        auto initial_lifecycle = RuntimeLifecycle::created;
        for (unsigned i = 0; i < rounds; ++i) {
            const auto start = Clock::now();
            const auto snapshot = runtime.query(ipc::Query::snapshot, start + 1s);
            const auto* view = snapshot.message ? std::get_if<ipc::Snapshot>(&snapshot.message->payload) : nullptr;
            if (!view || view->resources.size() != expected_resources ||
                (view->lifecycle != RuntimeLifecycle::running && view->lifecycle != RuntimeLifecycle::degraded) ||
                (i != 0 && view->lifecycle != initial_lifecycle)) {
                const auto* error = snapshot.message ? std::get_if<ipc::ErrorPayload>(&snapshot.message->payload) : nullptr;
                std::cout << "{\"event\":\"lab_failure\",\"reason\":\"runtime_snapshot\",\"round\":" << i + 1
                          << ",\"failure\":" << (snapshot.failure ? static_cast<int>(*snapshot.failure) : -1)
                          << ",\"error\":" << (error ? static_cast<int>(error->code) : -1)
                          << ",\"lifecycle\":" << (view ? static_cast<int>(view->lifecycle) : -1) << "}" << std::endl;
                return 1;
            }
            const auto status = manager.call(mc::GetOwnerStatus{}, Clock::now() + 1s);
            const auto* owner = status.value ? std::get_if<mc::OwnerStatus>(&status.value->payload) : nullptr;
            if (!owner || !owner->current || owner->current->revision != expected_revision ||
                owner->readiness != mc::Readiness::ready || owner->lifecycle != mc::Lifecycle::running) {
                const auto* error = status.value ? std::get_if<mc::Error>(&status.value->payload) : nullptr;
                std::cout << "{\"event\":\"lab_failure\",\"reason\":\"manager_status\",\"round\":" << i + 1
                          << ",\"failure\":" << (status.error ? static_cast<int>(*status.error) : -1)
                          << ",\"error\":" << (error ? static_cast<int>(error->code) : -1) << "}" << std::endl;
                return 1;
            }
            max_pair = std::max(max_pair, std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start));
            if (i == 0) {
                initial_lifecycle = view->lifecycle;
                std::cout << "{\"event\":\"load_ready\"}" << std::endl;
            }
            std::this_thread::sleep_until(start + 250ms);
        }
        std::cout << "{\"snapshot_ok\":" << rounds << ",\"owner_status_ok\":" << rounds
                  << ",\"max_pair_us\":" << max_pair.count() << ",\"runtime_lifecycle\":\""
                  << (initial_lifecycle == RuntimeLifecycle::running ? "running" : "degraded") << "\"}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
