#include <array>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <signal.h>
#include <unistd.h>

extern char** environ;
int main(int argc, char** argv) {
    if (argc != 3) { return 10; }
    const char* member = nullptr;
    const bool retained = std::strcmp(argv[1], "retained-signature") == 0;
    if (std::strcmp(argv[1], "manifest") == 0) { member = "sbk-release.json"; }
    else if (std::strcmp(argv[1], "horus-fit") == 0) { member = "boot.img"; }
    else if (std::strcmp(argv[1], "horus-rootfs") == 0) { member = "rootfs.img"; }
    else if (std::strcmp(argv[1], "signature") != 0 && !retained) { return 10; }
    char* end = nullptr; errno = 0; const auto parent = std::strtol(argv[2], &end, 10);
    if (errno || !*argv[2] || *end || parent <= 1 || parent > INT_MAX || ::getppid() != parent ||
        ::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) || ::getppid() != parent) { return 10; }
    std::array<char, 4> magic{};
    struct stat tool{}, bundle{};
    const auto tool_flags = ::fcntl(5, F_GETFL), input_flags = ::fcntl(3, F_GETFL);
    if (tool_flags < 0 || input_flags < 0 || (tool_flags & O_ACCMODE) != O_RDONLY ||
        (input_flags & O_ACCMODE) != O_RDONLY || ::fstat(5, &tool) || ::fstat(3, &bundle) ||
        !S_ISREG(tool.st_mode) || !S_ISREG(bundle.st_mode) || (tool.st_mode & 07022U) ||
        (tool.st_uid != 0 && tool.st_uid != ::geteuid()) ||
        ::pread(5, magic.data(), magic.size(), 0) != 4 || magic != std::array<char, 4>{127, 'E', 'L', 'F'}) { return 10; }
    const rlimit memory{96 * 1024 * 1024, 96 * 1024 * 1024}, cpu{15, 15}, zero{0, 0};
    if (::setrlimit(RLIMIT_AS, &memory) || ::setrlimit(RLIMIT_CPU, &cpu) || ::setrlimit(RLIMIT_FSIZE, &zero) ||
        ::setrlimit(RLIMIT_CORE, &zero) || ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) { return 11; }
    for (int fd : {5, 6}) { if (::fcntl(fd, F_SETFD, FD_CLOEXEC)) { return 11; } }
    if (member && ::fcntl(4, F_SETFD, FD_CLOEXEC)) { return 11; }
    if (!member) {
        std::array<char*, 5> signature{const_cast<char*>("rauc-reader"), const_cast<char*>("3"), const_cast<char*>("4"),
            retained ? const_cast<char*>("retained") : nullptr, nullptr};
        ::fexecve(5, signature.data(), environ); return 12;
    }
    std::array<char*, 15> args{const_cast<char*>("unsquashfs"), const_cast<char*>("-cat"), const_cast<char*>("-strict-errors"),
        const_cast<char*>("-no-progress"), const_cast<char*>("-no-wildcards"), const_cast<char*>("-p"), const_cast<char*>("1"),
        const_cast<char*>("-da"), const_cast<char*>("4"), const_cast<char*>("-fr"), const_cast<char*>("4"),
        const_cast<char*>("/proc/self/fd/3"), const_cast<char*>(member), nullptr, nullptr};
    ::fexecve(5, args.data(), environ);
    return 12;
}
