#include <sbk_edge/update/release_manifest.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <nlohmann/json.hpp>
#include <iostream>
#include <exception>
#include <string>
int main(int argc, char** argv) {
    using namespace sbk::edge;
    try {
        if (argc != 2) { return 2; }
        const auto file = platform::read_regular_file(argv[1], update::release_manifest_max_bytes);
        if (!file.successful()) { return 2; }
        const auto parsed = update::parse_release_manifest(file.bytes);
        if (!parsed.document) { return 3; }
        const auto& m = parsed.document->manifest(); std::string hash;
        constexpr char digits[] = "0123456789abcdef";
        for (const auto b : parsed.document->sha256()) { hash += digits[b >> 4U]; hash += digits[b & 15U]; }
        std::cout << nlohmann::json{{"metadata_only", true}, {"sha256", hash}, {"release_id", m.release_id},
            {"compatible", m.platform.compatible}, {"version", std::to_string(m.version.major) + "." + std::to_string(m.version.minor) + "." + std::to_string(m.version.patch)}}.dump() << '\n';
        return std::cout ? 0 : 4;
    } catch (const std::exception&) { return 2; }
}
