#include <sbk_edge/platform/linux/ota_staging.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include <charconv>
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace {
class Clock final : public sbk::edge::update::UpdateClock {
public:
    std::optional<sbk::edge::update::ClockPair> now() const noexcept override {
        const auto value = sbk::edge::platform::linux::LinuxHostClock{}.sample(); if (!value) { return {}; }
        return sbk::edge::update::ClockPair{(value->monotonic_before_ns + (value->monotonic_after_ns - value->monotonic_before_ns) / 2) / 1000000,
            value->boottime_ns / 1000000};
    }
};
template<class Bytes> bool decode(std::string_view text, Bytes& result) {
    if (text.size() != result.size() * 2) { return false; }
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto a = digit(text[i * 2]), b = digit(text[i * 2 + 1]); if (a < 0 || b < 0) { return false; }
        result[i] = static_cast<std::uint8_t>(a * 16 + b);
    } return true;
}
}
// LAB-only import into an explicitly provided private FILE staging root. No install/backend/block-device API.
int main(int argc, char** argv) {
    using namespace sbk::edge; namespace native = platform::linux;
    if (argc != 6) { return 2; }
    native::ArtifactIdentity identity{}; const std::string_view size(argv[5]);
    const auto parsed = std::from_chars(size.data(), size.data() + size.size(), identity.bytes);
    if (!decode(argv[3], identity.job) || !decode(argv[4], identity.sha256) || parsed.ec != std::errc{} ||
        parsed.ptr != size.data() + size.size() || !identity.bytes || std::to_string(identity.bytes) != size) { return 2; }
    const int fd = ::open(argv[2], O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC); struct stat stamp{};
    if (fd < 0) { return 2; }
    if (::fstat(fd, &stamp) || !S_ISREG(stamp.st_mode)) { (void)::close(fd); return 2; }
    Clock clock; const auto now = clock.now(); if (!now) { (void)::close(fd); return 3; }
    auto opened = native::open_artifact_staging(argv[1], {536870912, 1073741824, 0});
    if (!opened.store) { (void)::close(fd); return 3; }
    const auto staged = opened.store->import_file(fd, identity, {clock, *now, now->monotonic_ms + 30000, 5, {}});
    (void)::close(fd); std::cout << static_cast<int>(staged.error) << '\n';
    return staged.artifact ? 0 : 4;
}
