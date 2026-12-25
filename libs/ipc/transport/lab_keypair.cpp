#include <sbk_edge/ipc/query.hpp>
#include <algorithm>
#include <fcntl.h>
#include <sodium.h>
#include <stdexcept>
#include <unistd.h>
#include <zmq.h>

namespace sbk::edge::ipc {
void create_lab_keypair(const std::filesystem::path& directory, std::string_view name) {
    if (name.empty() || name.size() > 48 || !std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    })) { throw std::runtime_error("ipc_key_name"); }
    const int dir = platform::linux::open_private_directory(directory, ::geteuid(), 0700);
    std::array<char, 41> pub{}, secret{};
    if (::zmq_curve_keypair(pub.data(), secret.data())) { ::close(dir); throw std::runtime_error("ipc_key_generation"); }
    bool okay = true;
    for (const bool private_key : {false, true}) {
        const auto file = std::string(name) + (private_key ? ".secret" : ".public");
        const int fd = ::openat(dir, file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) { okay = false; break; }
        const auto written = ::write(fd, private_key ? secret.data() : pub.data(), 40);
        if (written != 40 || ::fsync(fd)) { okay = false; }
        if (::close(fd)) { okay = false; }
        if (!okay) { break; }
    }
    sodium_memzero(secret.data(), secret.size()); ::close(dir);
    if (!okay) { throw std::runtime_error("ipc_key_write"); }
}
}  // namespace sbk::edge::ipc
