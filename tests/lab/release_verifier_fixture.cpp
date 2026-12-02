// Synthetic trusted child for boundary tests only. No cryptographic authority.
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <array>
#include <cstring>
#include <string>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
int main(int argc, char** argv) {
    rlimit as{}, cpu{}, core{}, size{};
    if (::prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1 || ::getrlimit(RLIMIT_AS, &as) || as.rlim_cur > 96 * 1024 * 1024 ||
        ::getrlimit(RLIMIT_CPU, &cpu) || cpu.rlim_cur > 15 || ::getrlimit(RLIMIT_CORE, &core) || core.rlim_cur != 0 ||
        ::getrlimit(RLIMIT_FSIZE, &size) || size.rlim_cur != 0) { return 9; }
    std::string bytes; std::array<char, 4096> buffer{}; off_t offset = 0;
    for (;;) {
        const auto n = ::pread(3, buffer.data(), buffer.size(), offset);
        if (n < 0) { return 2; } if (!n) { break; }
        bytes.append(buffer.data(), static_cast<std::size_t>(n)); offset += n;
        if (bytes.size() > 1024 * 1024) { return 2; }
    }
    auto emit = [](int fd, const std::string& text) {
        std::size_t sent = 0;
        while (sent < text.size()) { const auto n = ::write(fd, text.data() + sent, text.size() - sent); if (n <= 0) { return false; } sent += static_cast<std::size_t>(n); }
        return true;
    };
    if (argc > 1 && !std::strcmp(argv[1], "-cat")) { return emit(1, bytes) ? 0 : 3; }
    if (argc != 3) { return 2; }
    const auto n = ::pread(4, buffer.data(), buffer.size(), 0);
    if (n <= 0) { return 2; }
    std::string mode(buffer.data(), static_cast<std::size_t>(n));
    if (mode == "hang" || mode == "closed_hang") {
        if (mode == "closed_hang") { (void)::close(1); (void)::close(2); }
        (void)::sleep(60); return 4;
    }
    if (mode == "stdout" || mode == "stderr") { (void)emit(mode == "stdout" ? 1 : 2, std::string(1024 * 1024, 'x')); return 0; }
    if (mode == "exit13") { return 13; }
    std::array<unsigned char, 32> digest{}; unsigned count{};
    if (::EVP_Digest(bytes.data(), bytes.size(), digest.data(), &count, ::EVP_sha256(), nullptr) != 1) { return 5; }
    constexpr char digits[] = "0123456789abcdef"; std::string hex;
    for (auto b : digest) { hex += digits[b >> 4U]; hex += digits[b & 15U]; }
    timespec now{}; if (::clock_gettime(CLOCK_REALTIME, &now)) { return 6; }
    const auto ms = static_cast<std::int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
    nlohmann::json meta{{"protocol", mode == "legacy" ? "sbk.edge.rauc-reader.v1" : "sbk.edge.rauc-reader.v2"},
        {"manifest_sha256", mode == "hash" ? std::string(64, '1') : hex}, {"rauc_manifest_sha256", std::string(64, 'a')},
        {"compatible", mode == "platform" ? "wrong" : "sbk.edge.qemu.ab-model"},
        {"version", mode == "version" ? "0.3.0" : "0.2.0"},
        {"valid_from_utc_ms", mode == "future" ? ms + 60000 : ms - 60000},
        {"valid_until_utc_ms", mode == "expired" ? ms - 1 : ms + (mode == "near_expiry" ? 1500 : 120000)}};
    if (mode == "fractional_time") { meta["valid_from_utc_ms"] = static_cast<double>(ms - 60000); }
    if (mode == "nested") { meta["version"] = {{{{"value", "deep"}}}}; }
    auto text = meta.dump();
    if (mode == "duplicate") { text.insert(1, "\"protocol\":\"duplicate\","); }
    if (mode == "descendant") {
        const auto parent = ::getppid();
        if (::fork() == 0) { const auto name = "sbot-" + std::to_string(parent); (void)::prctl(PR_SET_NAME, name.c_str()); (void)::sleep(60); ::_exit(0); }
    }
    return emit(1, text) ? 0 : 7;
}
