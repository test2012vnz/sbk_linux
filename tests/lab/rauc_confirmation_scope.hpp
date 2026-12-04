#pragma once
#include "boot_effect_support.hpp"
#include <sbk_edge/platform/linux/runtime_sources.hpp>
#include <sstream>

namespace sbk::edge::rauc_confirmation_lab {
using namespace sbk::edge::boot_effect_lab;
enum class HealthBootOrder { preserve, promote_exhausted_fallback };
inline Map healthy_boot_state(Map before, std::string_view current, HealthBootOrder order = HealthBootOrder::preserve) {
    need(current == "A" || current == "B", "known healthy boot slot");
    need(order == HealthBootOrder::preserve || order == HealthBootOrder::promote_exhausted_fallback, "known healthy boot order policy");
    need(before.at("BOOT_ORDER") == "A B" || before.at("BOOT_ORDER") == "B A", "closed boot order");
    for (const auto* name : {"BOOT_A_LEFT", "BOOT_B_LEFT"}) {
        const auto& value = before.at(name); need(value.size() == 1 && value[0] >= '0' && value[0] <= '3', "closed boot counter");
    }
    if (order == HealthBootOrder::promote_exhausted_fallback) {
        const auto* other = current == "A" ? "B" : "A";
        need(before.at(std::string("BOOT_") + other + "_LEFT") == "0", "fallback peer must be exhausted");
        before["BOOT_ORDER"] = std::string(current) + ' ' + other;
    }
    before[std::string("BOOT_") + std::string(current) + "_LEFT"] = "3";
    return before;
}
// Root-side kernel check. The caller still authenticates the channel/role and
// native image/admission; a JSON requester identity alone is never authority.
inline void check_requester(int pidfd, const Json& expected) {
    const auto pid = expected.at("pid").get<std::uint32_t>();
    pollfd alive{pidfd, POLLIN, 0}; need(pidfd >= 0 && ::poll(&alive, 1, 0) == 0, "original updater exited");
    const auto descriptor = "/proc/self/fd/" + std::to_string(pidfd);
    std::array<char, 64> link{}; need(::readlink(descriptor.c_str(), link.data(), link.size()) == 18 && std::string_view(link.data(), 18) == "anon_inode:[pidfd]", "original requester pidfd");
    const auto info = "/proc/self/fdinfo/" + std::to_string(pidfd); std::istringstream descriptor_info(read_file(info.c_str(), 4096));
    std::string line; unsigned references{};
    while (std::getline(descriptor_info, line)) {
        std::istringstream fields(line); std::string key; fields >> key;
        if (key == "Pid:") { std::uint32_t actual{}; need(static_cast<bool>(fields >> actual) && actual == pid, "requester pidfd target"); ++references; }
    }
    need(references == 1, "requester pidfd info");
    const auto root = "/proc/" + std::to_string(pid);
    const auto birth = platform::linux::parse_process_birth(read_file((root + "/stat").c_str(), 4096));
    need(birth && birth->pid == pid && birth->start_ticks == expected.at("birth").get<std::uint64_t>(), "original requester birth");
    std::istringstream status(read_file((root + "/status").c_str(), 16384)); unsigned seen{};
    while (std::getline(status, line)) {
        std::istringstream fields(line); std::string key, value; fields >> key;
        if (key == "Uid:" || key == "Gid:") {
            const auto admitted = expected.at(key == "Uid:" ? "uid" : "gid").get<unsigned>();
            need(admitted > 0, "nonprivileged requester");
            for (int i = 0; i < 4; ++i) { unsigned actual{}; need(static_cast<bool>(fields >> actual) && actual == admitted, "requester credentials"); } ++seen;
        }
        if (key == "CapEff:" || key == "CapPrm:") { need(static_cast<bool>(fields >> value) && value == std::string(16, '0'), "requester capabilities"); ++seen; }
        if (key == "NoNewPrivs:") { need(static_cast<bool>(fields >> value) && value == "1", "requester NNP"); ++seen; }
    }
    need(seen == 5, "requester status");
    for (const auto* name : {"time", "mnt", "pid"}) {
        struct stat self{}, peer{};
        need(!::stat((std::string("/proc/self/ns/") + name).c_str(), &self) && !::stat((root + "/ns/" + name).c_str(), &peer) &&
            self.st_dev == peer.st_dev && self.st_ino == peer.st_ino, "requester namespaces");
    }
    need(::poll(&alive, 1, 0) == 0, "requester exited during capture");
}
}
