#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/release_files.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <time.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using Json = nlohmann::json;
namespace linux = platform::linux;
template<std::size_t N> std::array<std::uint8_t, N> unhex(const std::string& text) {
    if (text.size() != N * 2) { throw std::runtime_error("hex"); }
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); }
        throw std::runtime_error("hex");
    };
    std::array<std::uint8_t, N> result{};
    for (std::size_t i = 0; i < N; ++i) { result[i] = static_cast<std::uint8_t>(digit(text[i * 2]) * 16 + digit(text[i * 2 + 1])); }
    return result;
}
class Clock final : public update::UpdateClock {
public:
    std::optional<update::ClockPair> now() const noexcept override {
        timespec first{}, boot{}, last{};
        if (::clock_gettime(CLOCK_MONOTONIC, &first) || ::clock_gettime(CLOCK_BOOTTIME, &boot) || ::clock_gettime(CLOCK_MONOTONIC, &last)) { return {}; }
        const auto a = static_cast<std::int64_t>(first.tv_sec) * 1000 + first.tv_nsec / 1000000;
        const auto b = static_cast<std::int64_t>(last.tv_sec) * 1000 + last.tv_nsec / 1000000;
        if (b < a || b - a > 5) { return {}; }
        return update::ClockPair{a + (b - a) / 2, static_cast<std::int64_t>(boot.tv_sec) * 1000 + boot.tv_nsec / 1000000};
    }
};
}
// BUILD_TESTING only. JSON is LAB composition, never a production trust source.
int main(int argc, char** argv) {
    try {
        if (argc != 2) { return 2; }
        const auto input = platform::read_regular_file(argv[1], 32768); if (!input.successful()) { return 2; }
        const auto config = Json::parse(input.bytes);
        const auto root = std::filesystem::path(config.at("lab_root").get<std::string>());
        if (!root.is_absolute() || root.lexically_normal() != root || !root.string().starts_with("/var/tmp/")) { return 2; }
        const auto file = [&](const char* name) {
            const auto& value = config.at(name);
            return linux::VerifierFile{value.at("path").get<std::string>(), unhex<32>(value.at("sha256").get<std::string>())};
        };
        const linux::ReleaseVerifierPolicy verifier{file("reader"), file("sandbox"), file("unsquashfs"), file("keyring"),
            config.at("library_directory").get<std::string>(), 10000};
        Clock clock; const auto began = clock.now(); if (!began) { return 2; }
        const update::UpdateWindow window{clock, *began, began->monotonic_ms + 20000, 5, {}};
        constexpr std::array<const char*, 3> roles{"candidate", "current", "fallback"};
        std::array<std::unique_ptr<linux::ArtifactStaging>, 3> stores;
        std::array<std::shared_ptr<const linux::SignatureVerifiedRelease>, 3> releases;
        Json report{{"install_authority", false}, {"target_assessment", "unknown"}, {"requirements_fixture", true},
            {"pair_verified", false}, {"signature_verified", false}, {"live", false}};
        const auto fail = [&](const char* phase, int error) {
            report["phase"] = phase; report["error"] = error; std::cout << report.dump() << '\n'; return 4;
        };
        for (std::size_t i = 0; i < roles.size(); ++i) {
            auto opened = linux::open_artifact_staging(root / (std::string("stage-") + roles[i]), {1024 * 1024, 2 * 1024 * 1024, 0});
            if (!opened.store) { return 3; } stores[i] = std::move(opened.store);
            const auto& item = config.at(roles[i]); const auto& expected = item.at("expected");
            const linux::ArtifactIdentity id{unhex<16>(expected.at("job").get<std::string>()), unhex<32>(expected.at("sha256").get<std::string>()), expected.at("bytes").get<std::uint64_t>()};
            const int fd = ::open(item.at("bundle").get<std::string>().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
            if (fd < 0) { return 2; }
            auto staged = stores[i]->import_file(fd, id, window); (void)::close(fd);
            if (!staged.artifact) { return fail("stage", static_cast<int>(staged.error)); }
            auto verified = linux::LinuxReleaseVerifier(verifier).verify(staged.artifact, window);
            if (!verified.release) { report["signature_role"] = roles[i]; return fail("signature", static_cast<int>(verified.error)); }
            releases[i] = std::move(verified.release);
        }
        report["signature_verified"] = true;
        linux::ReleaseFilesPolicy current, fallback;
        current.record = {root / "current", "record.json", static_cast<std::uint32_t>(::geteuid())};
        fallback.record = {root / "fallback", "record.json", static_cast<std::uint32_t>(::geteuid())}; fallback.expected_role = update::InstallationRole::fallback;
        const auto paired = linux::verify_installed_pair(current, releases[1], fallback, releases[2], window);
        if (!paired.pair) { return fail("pair", static_cast<int>(paired.error)); }
        report["pair_verified"] = true;
        const auto policy = linux::load_platform_deployment({root, "platform.json", static_cast<std::uint32_t>(::geteuid())}, window);
        if (!policy.platform) { return fail("platform", static_cast<int>(policy.error)); }
        const auto& requirements = config.at("fixture_requirements");
        std::vector<update::OwnerStorageRequirement> observed; std::vector<update::StartupConfigRequirement> startup;
        if (requirements.at("owners").size() > 16 || requirements.at("startup").size() > 32) { return 2; }
        for (const auto& item : requirements.at("owners")) {
            update::OwnerStorageRequirement owner{item.at("owner"), item.at("component"), item.at("schema_id"), item.at("schema"), {}};
            if (item.at("formats").size() > 16) { return 2; }
            for (const auto& format : item.at("formats")) { owner.formats.push_back({format.at("id"), format.at("version")}); }
            observed.push_back(std::move(owner));
        }
        for (const auto& item : requirements.at("startup")) { startup.push_back({item.at("component"), item.at("schema_id"), item.at("version")}); }
        const auto assessed = linux::assess_installed_storage(*policy.platform, *paired.pair, *releases[0], observed, startup, window);
        if (!assessed.readers) { return fail("storage", static_cast<int>(assessed.error)); }
        report["storage_decision"] = static_cast<int>(assessed.readers->decision);
        report["storage_issues"] = assessed.readers->issues.size();
        report["current_release"] = paired.pair->current().release()->document().manifest().release_id;
        report["fallback_release"] = paired.pair->fallback().release()->document().manifest().release_id;
        report["live"] = paired.pair->check(window) == linux::ReleaseFilesError::none && releases[0]->check(window) == linux::ReleaseVerifyError::none;
        std::cout << report.dump() << '\n'; return report.at("live") == true ? 0 : 4;
    } catch (const std::exception&) { return 2; }
}
