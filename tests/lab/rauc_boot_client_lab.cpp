#include "rauc_effect_peer.hpp"
#include <cerrno>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

int main(int argc, char** argv) {
    namespace peer = sbk::edge::rauc_effect_peer;
    try {
        using sbk::edge::boot_effect_record::require;
        require(argc >= 3 && argc <= 5 && peer::operation(argv[1])); std::vector<std::string> args;
        for (int i = 2; i < argc; ++i) { args.emplace_back(argv[i]); } require(peer::arguments(args)); peer::lab_image();
        const std::string path = peer::directory(argv[1]) + "/control.sock"; const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0); require(fd >= 0);
        struct Close { int fd; ~Close() { (void)::close(fd); } } close{fd};
        sockaddr_un address{}; address.sun_family = AF_UNIX; require(path.size() < sizeof(address.sun_path)); std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
        require(!::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)));
        ucred authority{}; socklen_t length = sizeof(authority); require(!::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &authority, &length) && length == sizeof(authority) && authority.uid == 0);
        const auto request = peer::Json{{"version", 1}, {"operation", argv[1]}, {"arguments", args}}.dump();
        require(::send(fd, request.data(), request.size(), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(request.size()));
        pollfd readable{fd, POLLIN, 0}; require(::poll(&readable, 1, 5000) > 0 && (readable.revents & POLLIN));
        std::array<char, 513> bytes{}; const auto count = ::recv(fd, bytes.data(), bytes.size(), MSG_TRUNC | MSG_DONTWAIT); require(count > 0 && static_cast<std::size_t>(count) < bytes.size());
        const auto value = peer::Json::parse(bytes.data(), bytes.data() + count); sbk::edge::boot_effect_record::exact(value, {"version", "ok", "value", "reason"});
        require(value.at("version") == 1 && value.at("ok").is_boolean() && value.at("value").is_string() && value.at("reason").is_string());
        const auto output = value.at("value").get<std::string>(), reason = value.at("reason").get<std::string>();
        require(output.size() <= 64 && output.find_first_of("\r\n\0", 0, 3) == output.npos && reason.size() <= 32);
        if (value.at("ok") != true) { require(output.empty()); std::cerr << "rauc peer denied: " << reason << '\n'; return 3; }
        require(reason.empty()); if (!output.empty()) { std::cout << output << '\n'; } return 0;
    } catch (...) { std::cerr << "rauc peer unavailable or invalid request\n"; return 3; }
}
