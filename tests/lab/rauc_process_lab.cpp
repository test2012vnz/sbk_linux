#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <grp.h>
#include <iostream>
#include <iterator>
#include <linux/capability.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
void need(bool value, const char* message) { if (!value) { throw std::runtime_error(message); } }
std::string read_small(const char* path) {
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK); need(fd >= 0, "LAB image required");
    struct Close { int fd; ~Close() { (void)::close(fd); } } close{fd};
    std::array<char, 513> bytes{}; const auto size = ::read(fd, bytes.data(), bytes.size());
    need(size > 0 && size < static_cast<ssize_t>(bytes.size()), "LAB marker bounds"); return {bytes.data(), static_cast<std::size_t>(size)};
}
void contain() {
    need(!::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), "no-new-privileges");
    need(!::prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0), "ambient capabilities");
    struct __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    std::array<struct __user_cap_data_struct, 2> data{};
    need(!::syscall(SYS_capset, &header, data.data()), "clear capabilities");
    need(!::clearenv(), "clear environment");
    need(!::setenv("PATH", "/bin", 1) && !::setenv("LANG", "C", 1) && !::setenv("LD_LIBRARY_PATH", "/lib", 1) &&
        !::setenv("TMPDIR", "/run/rauc-lab/tmp", 1) && !::setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/run/rauc-lab/bus", 1), "service environment");
}
}
int main(int argc, char** argv) {
    try {
        need(argc == 2, "usage: rauc-process-lab dbus|rauc|denied"); const std::string_view role(argv[1]);
        need(role == "dbus" || role == "rauc" || role == "denied", "unsupported role");
        need(read_small("/etc/sbk-rauc-readonly") == "readonly-rauc-v1\n", "LAB marker");
        const auto compatible = read_small("/proc/device-tree/compatible");
        need(compatible.find(std::string_view("linux,dummy-virt\0", 17)) != compatible.npos, "QEMU LAB only");
        if (role == "denied") {
            need(!::setgroups(0, nullptr) && !::setresgid(65534, 65534, 65534) && !::setresuid(65534, 65534, 65534), "test identity");
        }
        contain();
        if (role == "denied") {
            const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); need(fd >= 0, "socket");
            struct sockaddr_un address{}; address.sun_family = AF_UNIX;
            constexpr char path[] = "/run/rauc-lab/bus"; std::copy(std::begin(path), std::end(path), address.sun_path);
            const int result = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)); const int error = errno; (void)::close(fd);
            need(result < 0 && error == EACCES, "unprivileged socket access was not denied"); std::cout << "permission-denied\n"; return 0;
        }
        if (role == "dbus") {
            ::execl("/bin/dbus-daemon", "dbus-daemon", "--nofork", "--nopidfile", "--config-file=/etc/rauc-lab-dbus.conf", static_cast<char*>(nullptr));
        } else {
            ::execl("/bin/rauc", "rauc", "--conf=/etc/rauc/system.conf", "service", static_cast<char*>(nullptr));
        }
        throw std::runtime_error("exec failed");
    } catch (const std::exception& error) { std::cerr << "rauc-process LAB: " << error.what() << '\n'; return 1; }
}
