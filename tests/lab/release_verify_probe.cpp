#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/release_verifier.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <time.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out; out.reserve(bytes.size() * 2);
    for (auto b : bytes) { out += digits[b >> 4U]; out += digits[b & 15U]; } return out;
}
template<std::size_t N> std::array<std::uint8_t, N> unhex(const std::string& text) {
    if (text.size() != N * 2) { throw std::runtime_error("hex"); }
    auto digit = [](char c) -> unsigned { if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); } throw std::runtime_error("hex"); };
    std::array<std::uint8_t, N> result{};
    for (std::size_t i = 0; i < N; ++i) { result[i] = static_cast<std::uint8_t>(digit(text[i * 2]) * 16 + digit(text[i * 2 + 1])); } return result;
}
class Clock final : public update::UpdateClock {
public:
    std::optional<update::ClockPair> now() const noexcept override {
        timespec mono{}, boot{}, last{};
        if (::clock_gettime(CLOCK_MONOTONIC, &mono) || ::clock_gettime(CLOCK_BOOTTIME, &boot) || ::clock_gettime(CLOCK_MONOTONIC, &last)) { return {}; }
        const auto a = static_cast<std::int64_t>(mono.tv_sec) * 1000 + mono.tv_nsec / 1000000;
        const auto b = static_cast<std::int64_t>(last.tv_sec) * 1000 + last.tv_nsec / 1000000;
        if (b < a || b - a > 5) { return {}; }
        return update::ClockPair{a + (b - a) / 2, static_cast<std::int64_t>(boot.tv_sec) * 1000 + boot.tv_nsec / 1000000};
    }
};
}
int main(int argc, char** argv) {
    using namespace sbk::edge;
    namespace linux = platform::linux;
    try {
        if (argc != 2) { return 2; }
        const auto input = platform::read_regular_file(argv[1], 8192);
        if (!input.successful()) { return 2; }
        const auto config = nlohmann::json::parse(input.bytes);
        auto file = [&](const char* name) {
            const auto& value = config.at(name);
            return linux::VerifierFile{value.at("path").get<std::string>(), unhex<32>(value.at("sha256").get<std::string>())};
        };
        linux::ReleaseVerifierPolicy policy{file("reader"), file("sandbox"), file("unsquashfs"), file("keyring"), config.at("library_directory").get<std::string>(), 5000};
        const auto root = std::filesystem::path(config.at("stage_root").get<std::string>());
        if (!root.string().starts_with("/var/tmp/")) { return 2; } // File-only lab entry, never a service/installer.
        auto opened = linux::open_artifact_staging(root, {1024 * 1024, 2 * 1024 * 1024, 0});
        if (!opened.store) { return 3; }
        const auto& expected = config.at("expected");
        const linux::ArtifactIdentity identity{unhex<16>(expected.at("job").get<std::string>()), unhex<32>(expected.at("sha256").get<std::string>()), expected.at("bytes").get<std::uint64_t>()};
        const int fd = ::open(config.at("bundle").get<std::string>().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { return 2; }
        Clock clock; const auto begin = clock.now(); if (!begin) { (void)::close(fd); return 2; }
        const update::UpdateWindow window{clock, *begin, begin->monotonic_ms + 10000, 5, {}};
        auto staged = opened.store->import_file(fd, identity, window); (void)::close(fd);
        if (!staged.artifact) { return 3; }
        auto verified = linux::LinuxReleaseVerifier(std::move(policy)).verify(staged.artifact, window);
        staged.artifact.reset();
        nlohmann::json report{{"signature_verified", verified.release != nullptr}, {"install_authority", false},
            {"error_code", static_cast<int>(verified.error)}, {"child_exit_code", verified.child_exit_code}, {"target_assessment", "unknown"}};
        constexpr std::array<const char*, 13> names{"none", "invalid_policy", "staging_changed", "input_changed", "io", "window_closed",
            "output_limit", "child_failed", "reader_protocol", "manifest_hash", "invalid_manifest", "metadata_mismatch", "certificate_time"};
        report["error"] = names.at(static_cast<std::size_t>(verified.error));
        if (verified.release) {
            const auto& document = verified.release->document();
            report["release_id"] = document.manifest().release_id; report["compatible"] = document.manifest().platform.compatible;
            const auto& support = document.manifest().storage_support;
            report["manifest_sha256"] = hex(document.sha256());
            report["storage_support"] = support.has_value();
            report["storage_owners"] = support ? support->owners.size() : 0;
            report["startup_readers"] = support ? support->startup.size() : 0;
            report["pin_kept"] = opened.store->discard(identity, window) == linux::StagingError::busy;
            report["live"] = verified.release->check(window) == linux::ReleaseVerifyError::none;
            report["target_not_admitted"] = update::assess_release(document, {}).decision == update::CompatibilityDecision::unknown;
        }
        std::cout << report.dump() << '\n'; return verified.release && report.at("live") == true ? 0 : 4;
    } catch (const std::exception&) { return 2; }
}
