#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/release_verifier.hpp>
#include <sbk_edge/update/development/installed_catalog.hpp>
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
namespace native = platform::linux;
template<class Bytes> std::string hex(const Bytes& bytes);

bool check_archive(const std::filesystem::path& policy, const native::SignatureVerifiedRelease& release,
                   const update::UpdateWindow& window) {
    auto trust = update::development::load_installed_bootstrap(policy, window);
    if (!trust.bootstrap || !trust.bootstrap->settings().slots) { return false; }
    const auto target = release.horus_payloads()->target;
    const auto& slot = (*trust.bootstrap->settings().slots)[target == native::EmmcBootSlot::a ? 0U : 1U];
    if (!native::open_durable_files(slot.retained_stage_root).ok()) { return false; }
    const auto& artifact = release.artifact()->identity();
    const storage::ConfigInstalledSlot reference{slot.slot, hex(release.document().sha256()), 1,
        std::string(32, 'a'), hex(artifact.job)};
    const auto paths = update::development::installed_slot_paths(trust.bootstrap->settings(), reference);
    if (!paths) { return false; }
    auto first = update::development::retain_signed_slot_archive(*trust.bootstrap, reference, release, window);
    if (!first.archive || !first.archive->artifact().nodes() || !release.artifact()->nodes() ||
        first.archive->artifact().nodes()->root == release.artifact()->nodes()->root) { return false; }
    first.archive.reset();
    auto second_reference = reference;
    second_reference.generation = 2;
    second_reference.operation_id = std::string(32, 'b');
    auto second = update::development::retain_signed_slot_archive(*trust.bootstrap, second_reference, release, window);
    if (!second.archive || !second.archive->check(window)) { return false; }
    second.archive.reset();
    auto extra = reference;
    extra.generation = 3;
    extra.operation_id = std::string(32, 'c');
    if (update::development::retain_signed_slot_archive(*trust.bootstrap, extra, release, window).error != native::StagingError::limit) {
        return false;
    }
    auto retry = update::development::retain_signed_slot_archive(*trust.bootstrap, reference, release, window);
    if (!retry.archive || !retry.archive->check(window)) { return false; }
    retry.archive.reset();
    const auto& settings = trust.bootstrap->settings();
    const auto reopened = update::development::verify_retained_slot_archive(settings, paths->stage_root, artifact, window);
    if (settings.compact_horus && (!reopened.release || !reopened.release->retained_horus_evidence() ||
        reopened.release->bundle_identity() != artifact ||
        reopened.release->artifact()->identity().bytes > native::horus_retained_evidence_max_bytes ||
        reopened.release->extract_horus_images(window).error != native::ReleaseVerifyError::invalid_policy)) { return false; }
    return reopened.release && reopened.release->document().sha256() == release.document().sha256() &&
        reopened.release->horus_payloads() && reopened.release->horus_payloads()->target == target;
}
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
        const auto maximum = config.value("horus_payload_probe", false) ? 56ULL * 1024 * 1024 : 1024ULL * 1024;
        auto opened = linux::open_artifact_staging(root, {maximum, 2 * maximum, 0});
        if (!opened.store) { std::cerr << "staging open error " << static_cast<int>(opened.error) << '\n'; return 3; }
        const auto& expected = config.at("expected");
        const linux::ArtifactIdentity identity{unhex<16>(expected.at("job").get<std::string>()), unhex<32>(expected.at("sha256").get<std::string>()), expected.at("bytes").get<std::uint64_t>()};
        const int fd = ::open(config.at("bundle").get<std::string>().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) { return 2; }
        Clock clock; const auto begin = clock.now(); if (!begin) { (void)::close(fd); return 2; }
        const update::UpdateWindow window{clock, *begin, begin->monotonic_ms + 10000, 5, {}};
        auto staged = opened.store->import_file(fd, identity, window); (void)::close(fd);
        if (!staged.artifact) { std::cerr << "staging import error " << static_cast<int>(staged.error) << '\n'; return 3; }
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
            if (const auto& horus = verified.release->horus_payloads()) {
                report["horus_payloads"] = {{"target_bootname", linux::emmc_boot_name(horus->target)},
                    {"fit_sha256", hex(horus->fit.sha256)}, {"fit_bytes", horus->fit.bytes},
                    {"rootfs_sha256", hex(horus->rootfs.sha256)}, {"rootfs_bytes", horus->rootfs.bytes}};
                const auto payloads = verified.release->extract_horus_images(window);
                constexpr int sealed = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
                const auto readonly_sealed = [sealed](int fd) {
                    const auto flags = ::fcntl(fd, F_GETFL);
                    const auto seals = ::fcntl(fd, F_GET_SEALS);
                    return flags >= 0 && (flags & O_ACCMODE) == O_RDONLY && seals >= 0 && (seals & sealed) == sealed;
                };
                report["horus_extraction"] = {{"error", static_cast<int>(payloads.error)}, {"child_exit", payloads.child_exit_code},
                    {"verified", payloads.images && readonly_sealed(payloads.images->fit_fd()) && readonly_sealed(payloads.images->rootfs_fd())}};
                if (config.contains("archive_fixture")) {
                    const auto fixture = config.at("archive_fixture").get<std::string>();
                    report["horus_archive_reopened"] = fixture.starts_with("/var/tmp/") && check_archive(fixture, *verified.release, window);
                }
            }
        }
        std::cout << report.dump() << '\n'; return verified.release && report.at("live") == true ? 0 : 4;
    } catch (const std::exception&) { return 2; }
}
