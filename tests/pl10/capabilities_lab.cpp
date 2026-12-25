#include <sbk_edge/manager/web/hardware_capabilities.hpp>
#include <nlohmann/json.hpp>
#include <iostream>

int main(int argc, char** argv) {
    using namespace sbk::edge;
    if (argc != 4) { return 2; }
    try {
        const std::filesystem::path keys = argv[2];
        ipc::QueryClientOptions options{argv[1], keys / "allowed.secret", keys / "allowed.public", keys / "server.public", {}};
        const std::string profile = argv[3];
        if (profile == "low-memory") { options.resource_profile = ipc::ResourceProfile::low_memory_256_mib; }
        else if (profile != "standard") { return 2; }
        manager::web::HardwareCapabilities reader(std::move(options));
        std::cout << "{\"event\":\"listening\"}" << std::endl;
        std::string line;
        while (std::getline(std::cin, line)) {
            if (line == "quit") { break; }
            if (line != "read") { return 2; }
            const auto response = reader.read();
            std::cout << nlohmann::json{{"status", response.status}, {"body", nlohmann::json::parse(response.body)}}.dump() << std::endl;
        }
        reader.stop();
        return 0;
    } catch (...) {
        std::cerr << "capabilities_lab_failed\n";
        return 1;
    }
}
