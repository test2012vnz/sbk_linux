#include "rauc_effect_peer.hpp"
#include <charconv>
#include <cstdlib>
#include <grp.h>
#include <iostream>
#include <linux/capability.h>
#include <signal.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

int main(int argc, char** argv) {
    using sbk::edge::boot_effect_record::require;
    namespace peer = sbk::edge::rauc_effect_peer;
    try {
        require(argc == 4 && peer::operation(argv[2])); const std::string_view role(argv[1]);
        require(role == "dbus" || role == "service" || role == "status" || role == "mark" || role == "confirm" || role == "forged"); peer::lab_image(); require(::geteuid() == 0);
        unsigned parent{}; const std::string_view parent_text(argv[3]); const auto parent_parse = std::from_chars(parent_text.data(), parent_text.data() + parent_text.size(), parent);
        require(parent_parse.ec == std::errc{} && parent_parse.ptr == parent_text.data() + parent_text.size() && parent > 1 && parent <= 4194304 && ::getppid() == static_cast<pid_t>(parent));
        pollfd parent_reference{9, POLLIN, 0}; std::array<char, 64> parent_link{};
        require(::readlink("/proc/self/fd/9", parent_link.data(), parent_link.size()) == 18 && std::string_view(parent_link.data(), 18) == "anon_inode:[pidfd]" && ::poll(&parent_reference, 1, 0) == 0);
        const auto root = peer::directory(argv[2]);
        const auto identity_file = root + "/identity"; const auto identity = peer::small_file(identity_file.c_str()); unsigned uid{};
        const auto parsed = std::from_chars(identity.data(), identity.data() + identity.size(), uid); require(parsed.ec == std::errc{} && parsed.ptr == identity.data() + identity.size() && uid >= 21100 && uid < 21116);
        struct stat stamp{}; require(!::lstat(identity_file.c_str(), &stamp) && S_ISREG(stamp.st_mode) && stamp.st_uid == 0 && stamp.st_nlink == 1 && !(stamp.st_mode & 0022));
        require(::setsid() == ::getpid() && !::setgroups(0, nullptr) && !::setresgid(uid, uid, uid));
        if (role == "service" || role == "forged") { require(!::setresuid(uid, uid, uid)); }
        require(!::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) && ::getppid() == static_cast<pid_t>(parent) && ::poll(&parent_reference, 1, 0) == 0);
        require(!::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) && !::prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0));
        __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0}; std::array<__user_cap_data_struct, 2> caps{}; require(!::syscall(SYS_capset, &header, caps.data()));
        (void)::umask(0007); require(!::clearenv()); const auto bus = "unix:path=" + root + "/bus.sock", temporary = role == "service" ? root + "/data" : "/run";
        require(!::setenv("PATH", "/bin", 1) && !::setenv("LANG", "C", 1) && !::setenv("LD_LIBRARY_PATH", "/lib", 1) && !::setenv("TMPDIR", temporary.c_str(), 1) && !::setenv("DBUS_SYSTEM_BUS_ADDRESS", bus.c_str(), 1));
        const auto config = "--conf=" + root + "/system.conf";
        if (role == "dbus") { const auto file = "--config-file=" + root + "/dbus.conf"; ::execl("/bin/dbus-daemon", "dbus-daemon", "--nofork", "--nopidfile", file.c_str(), static_cast<char*>(nullptr)); }
        else if (role == "service") { ::execl("/bin/rauc", "rauc", config.c_str(), "service", static_cast<char*>(nullptr)); }
        else if (role == "status") { ::execl("/bin/rauc", "rauc", config.c_str(), "status", "--output-format=json", static_cast<char*>(nullptr)); }
        else if (role == "mark") { ::execl("/bin/rauc", "rauc", config.c_str(), "status", "mark-active", "other", static_cast<char*>(nullptr)); }
        else if (role == "confirm") { ::execl("/bin/rauc", "rauc", config.c_str(), "status", "mark-good", "booted", static_cast<char*>(nullptr)); }
        else { ::execl("/bin/rauc-boot-client-lab", "rauc-boot-client-lab", argv[2], "set-primary", "A", static_cast<char*>(nullptr)); }
        throw std::runtime_error("exec");
    } catch (...) { std::cerr << "RAUC guard launcher rejected role/context\n"; return 1; }
}
