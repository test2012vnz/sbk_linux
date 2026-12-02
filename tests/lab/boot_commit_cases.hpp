#pragma once
#include "boot_effect_recovery.hpp"
#include "boot-commit-lab-wire.h"
#include <grp.h>

namespace sbk::edge::boot_effect_lab::commit_cases {
inline std::pair<Fd, Fd> channel() {
    int descriptors[2]; need(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, descriptors), "commit channel");
    auto first = high(descriptors[0]), second = high(descriptors[1]); int yes = 1;
    need(!::setsockopt(first.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)), "commit credentials");
    return {std::move(first), std::move(second)};
}
template<class T> T receive(int fd, pid_t expected_pid, int timeout = 10000) {
    pollfd wait{fd, POLLIN, 0}; need(::poll(&wait, 1, timeout) > 0 && (wait.revents & POLLIN), "commit frame deadline");
    T result{}; alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred))> control{};
    iovec bytes{&result, sizeof(result)}; msghdr message{}; message.msg_iov = &bytes; message.msg_iovlen = 1;
    message.msg_control = control.data(); message.msg_controllen = control.size();
    need(::recvmsg(fd, &message, MSG_TRUNC | MSG_DONTWAIT | MSG_CMSG_CLOEXEC) == static_cast<ssize_t>(sizeof(result)) &&
        !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)), "commit frame shape");
    auto* header = CMSG_FIRSTHDR(&message);
    need(header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_CREDENTIALS &&
        header->cmsg_len == CMSG_LEN(sizeof(ucred)) && !CMSG_NXTHDR(&message, header), "commit credential frame");
    ucred peer{}; std::memcpy(&peer, CMSG_DATA(header), sizeof(peer));
    need(peer.pid == expected_pid && peer.uid == 0 && peer.gid == 0, "commit exact Root sender"); return result;
}
template<class T> void send(int fd, const T& value) {
    need(::send(fd, &value, sizeof(value), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(sizeof(value)), "commit send");
}
struct Report {
    pid_t writer{}, requester{};
    sbk_lab_guard_reply grant{};
    std::array<unsigned char, 32> after{};
};
inline void requester(Child& process) {
    int descriptors[2]; need(!::pipe2(descriptors, O_CLOEXEC), "requester ready pipe");
    auto read_end = high(descriptors[0]), write_end = high(descriptors[1]);
    process.pid = ::fork(); need(process.pid >= 0, "commit requester fork");
    if (!process.pid) {
        // No privileged channel, lease or journal FD survives into the dummy.
        if (::dup2(write_end.get(), 3) < 0 || ::syscall(SYS_close_range, 4U, ~0U, 0U) ||
            ::setgroups(0, nullptr) || ::setgid(21005) || ::setuid(21005) ||
            ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) { ::_exit(90); }
        const char ready = 'R'; if (::write(3, &ready, 1) != 1) { ::_exit(91); }
        (void)::close(3); for (;;) { (void)::pause(); }
    }
    write_end.reset(); pollfd ready{read_end.get(), POLLIN, 0}; char value{};
    need(::poll(&ready, 1, 5000) > 0 && ::read(read_end.get(), &value, 1) == 1 && value == 'R', "unprivileged requester ready");
}
inline void owner(int report, int gate, int journal, Clock& clock, std::string_view boot,
                  const platform::linux::NorBootPolicy& policy, const std::string& scenario,
                  const std::array<unsigned char, 16>& operation, const std::string& initial) {
    auto lease = owner_lease(journal); Child dummy; requester(dummy);
    const auto text = "SBK_COMMIT_OP " + hs(operation) + "\nSBK_COMMIT_BOOT " + std::string(boot) + '\n';
    auto script = high(::memfd_create("commit-test-transaction", MFD_CLOEXEC | MFD_ALLOW_SEALING)); write_all(script.get(), text);
    need(!::fcntl(script.get(), F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) &&
        ::lseek(script.get(), 0, SEEK_SET) == 0, "commit sealed script");
    auto [server, client] = channel();
    auto cancellation = high(static_cast<int>(::syscall(SYS_pidfd_open, dummy.pid, 0)));
    const auto log_path = "/run/guard-commit-" + scenario + ".log";
    auto log = high(::open(log_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    Child writer; spawn(writer, client.get(), script.get(), cancellation.get(), lease.get(), log.get(), gate);
    sbk_lab_guard_request request{}; request_from(server.get(), writer.pid, request);
    const auto source_window = window(clock); const auto source = platform::linux::capture_linux_nor_boot(policy, source_window);
    need(source.boot != nullptr, "commit native source");
    auto expected = variables(initial); expected["SBK_COMMIT_OP"] = hs(operation); expected["SBK_COMMIT_BOOT"] = boot;
    const auto before = hash(initial.data(), initial.size());
    need(request.magic == SBK_LAB_GUARD_MAGIC && request.version == SBK_LAB_GUARD_VERSION &&
        request.offset == SBK_LAB_ENV_OFFSET && request.bytes == SBK_LAB_ENV_BYTES && request.erase_bytes == SBK_LAB_ERASE_BYTES &&
        request.major_number == source.boot->facts().mtd_major && request.minor_number == source.boot->facts().mtd_minor &&
        std::equal(before.begin(), before.end(), request.before_sha256) &&
        variables({reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)}) == expected, "commit scoped proposal");
    const auto proposed = std::string(reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)) + initial.substr(SBK_LAB_ENV_BYTES);
    Report value; value.writer = writer.pid; value.requester = dummy.pid; value.after = hash(proposed.data(), proposed.size());
    need(std::equal(value.after.begin(), value.after.end(), request.proposed_sector_sha256), "commit preserved sector tail");
    struct stat held{}, inherited{};
    need(!::fstat(lease.get(), &held) && !::stat(("/proc/" + std::to_string(writer.pid) + "/fd/6").c_str(), &inherited) &&
        held.st_dev == inherited.st_dev && held.st_ino == inherited.st_ino, "commit writer inherited lease");
    need(source.boot->check(source_window) == platform::linux::ReleaseFilesError::none, "commit source changed before grant");
    const auto issued = clock.now(); need(issued.has_value(), "commit grant clock");
    value.grant.magic = SBK_LAB_GUARD_MAGIC; value.grant.version = SBK_LAB_GUARD_VERSION;
    value.grant.issued_monotonic_ms = issued->monotonic_ms; value.grant.issued_boottime_ms = issued->boottime_ms;
    value.grant.deadline_ms = issued->monotonic_ms + 5000; value.grant.suspend_ms = 5;
    const auto request_hash = hash(&request, sizeof(request)); std::copy(request_hash.begin(), request_hash.end(), value.grant.request_sha256);
    std::copy(operation.begin(), operation.end(), value.grant.operation); std::copy(boot.begin(), boot.end(), value.grant.boot_id);
    send(report, value); writer.permit_sent = true; send(server.get(), value.grant);
    // Fault coordinator owns the bounded barrier; never kill a granted writer.
    int status{}; pid_t ended;
    do { ended = ::waitpid(writer.pid, &status, 0); } while (ended < 0 && errno == EINTR);
    need(ended == writer.pid && WIFEXITED(status), "commit writer exit"); writer.pid = -1;
    need(!::kill(dummy.pid, SIGKILL), "commit requester cleanup"); (void)reap(dummy.pid); dummy.pid = -1;
    send(report, status);
}
inline void blocked_lease(int journal) {
    Fd probe(::openat(journal, "owner.lock", O_RDWR | O_CLOEXEC | O_NOFOLLOW));
    need(probe.get() >= 0 && ::flock(probe.get(), LOCK_EX | LOCK_NB) != 0 &&
        (errno == EWOULDBLOCK || errno == EAGAIN), "commit writer must retain lease");
}
inline bool exited(int pidfd) { pollfd wait{pidfd, POLLIN, 0}; return ::poll(&wait, 1, 0) == 1 && (wait.revents & POLLIN); }
inline void kill_exact(int pidfd) { need(!::syscall(SYS_pidfd_send_signal, pidfd, SIGKILL, nullptr, 0), "commit pidfd kill"); }
inline Json run_one(int journal, Clock& clock, std::string_view boot, const platform::linux::NorBootPolicy& policy,
                    bool after, const std::string& fault) {
    const std::string scenario = (after ? "after-" : "before-") + fault;
    const auto initial = environment(); std::array<unsigned char, 16> operation{};
    need(::RAND_bytes(operation.data(), static_cast<int>(operation.size())) == 1, "commit operation entropy");
    auto [gate, gate_client] = channel(); auto [reports, reports_client] = channel();
    Child process; Fd writer_pidfd, requester_pidfd; Report report{};
    process.pid = ::fork(); need(process.pid >= 0, "commit owner fork");
    if (!process.pid) {
        gate.reset(); reports.reset();
        try { owner(reports_client.get(), gate_client.get(), journal, clock, boot, policy, scenario, operation, initial); ::_exit(0); }
        catch (const std::exception& error) { std::cerr << "commit owner " << scenario << ": " << error.what() << '\n'; ::_exit(92); }
    }
    gate_client.reset(); reports_client.reset();
    try {
        report = receive<Report>(reports.get(), process.pid);
        need(report.writer > 1 && report.requester > 1 && report.writer != report.requester, "commit child identities");
        writer_pidfd = high(static_cast<int>(::syscall(SYS_pidfd_open, report.writer, 0)));
        requester_pidfd = high(static_cast<int>(::syscall(SYS_pidfd_open, report.requester, 0)));
        const auto status = read_file(("/proc/" + std::to_string(report.requester) + "/status").c_str(), 16384);
        need(status.find("Uid:\t21005\t21005\t21005\t21005\n") != status.npos &&
            status.find("Gid:\t21005\t21005\t21005\t21005\n") != status.npos &&
            status.find("CapEff:\t0000000000000000\n") != status.npos && status.find("NoNewPrivs:\t1\n") != status.npos, "commit requester privilege proof");
        sbk_lab_commit_event event{};
        for (const auto stage : {SBK_LAB_BEFORE_COMMIT, SBK_LAB_AFTER_COMMIT}) {
            event = receive<sbk_lab_commit_event>(gate.get(), report.writer);
            need(sbk_lab_commit_ack_valid(&event, &event.binding) && event.binding.stage == stage &&
                std::equal(operation.begin(), operation.end(), event.binding.operation) &&
                !std::memcmp(report.grant.request_sha256, event.binding.request_sha256, 32) &&
                sbk_lab_guard_clock_valid(&report.grant, event.validated_monotonic_ms, event.validated_boottime_ms), "commit event correlation/original window");
            need(environment() == initial && !exited(writer_pidfd.get()), "NOR changed before physical erase"); blocked_lease(journal);
            if (!after || stage == SBK_LAB_AFTER_COMMIT) { break; }
            send(gate.get(), event.binding);
        }
        if (fault == "deadline") {
            for (;;) { const auto now = clock.now(); need(now.has_value(), "commit expiry clock");
                if (now->monotonic_ms >= report.grant.deadline_ms) { break; } std::this_thread::sleep_for(1ms); }
        } else if (fault == "requester") {
            kill_exact(requester_pidfd.get()); pollfd wait{requester_pidfd.get(), POLLIN, 0};
            need(::poll(&wait, 1, 5000) > 0 && (wait.revents & POLLIN), "commit requester death observed");
        } else {
            need(fault == "owner", "commit closed fault set"); kill_exact(high(static_cast<int>(::syscall(SYS_pidfd_open, process.pid, 0))).get());
            const auto result = reap(process.pid); process.pid = -1;
            need(WIFSIGNALED(result) && WTERMSIG(result) == SIGKILL && !exited(writer_pidfd.get()), "commit owner dead writer alive");
            blocked_lease(journal);
        }
        const auto fault_clock = clock.now(); need(fault_clock.has_value(), "commit fault clock");
        const bool requester_dead = exited(requester_pidfd.get());
        need(requester_dead == (fault == "requester") && environment() == initial && !exited(writer_pidfd.get()), "commit paused writer/preimage");
        send(gate.get(), event.binding);
        int writer_status{};
        if (fault == "owner") {
            writer_status = reap(report.writer); kill_exact(requester_pidfd.get()); (void)reap(report.requester);
        } else {
            writer_status = receive<int>(reports.get(), process.pid); need(process.join() == 0, "commit owner cleanup");
        }
        need(WIFEXITED(writer_status) && (WEXITSTATUS(writer_status) == 0) == after && exited(writer_pidfd.get()) &&
            exited(requester_pidfd.get()), "commit expected outcome and quiescence");
        { auto available = owner_lease(journal); }
        const auto actual = environment(); const auto actual_hash = hs(hash(actual.data(), actual.size()));
        auto expected = variables(initial); expected["SBK_COMMIT_OP"] = hs(operation); expected["SBK_COMMIT_BOOT"] = boot;
        need(after ? variables(actual) == expected && actual_hash == hs(report.after) && actual.substr(SBK_LAB_ENV_BYTES) == initial.substr(SBK_LAB_ENV_BYTES)
                   : actual == initial, "commit full-sector outcome/unrelated variables");
        return Json{{"scenario", scenario}, {"operation", hs(operation)}, {"before", hs(hash(initial.data(), initial.size()))},
            {"after", actual_hash}, {"proposed", hs(report.after)}, {"writer_exit", WEXITSTATUS(writer_status)},
            {"issued_monotonic_ms", report.grant.issued_monotonic_ms}, {"deadline_ms", report.grant.deadline_ms},
            {"issued_boottime_ms", report.grant.issued_boottime_ms}, {"validated_boottime_ms", event.validated_boottime_ms},
            {"validated_monotonic_ms", event.validated_monotonic_ms}, {"fault_monotonic_ms", fault_clock->monotonic_ms},
            {"requester_dead_at_fault", requester_dead}, {"owner_dead_at_fault", fault == "owner"}, {"stage", event.binding.stage},
            {"lease_held", true}, {"lease_reacquired", true}, {"quiesced", true}, {"grant_dispatches", 1}};
    } catch (...) {
        // Closing the test gate never aborts a committed writer. Reap it after
        // owner death; requester pidfd avoids signaling a recycled numeric PID.
        if (requester_pidfd.get() >= 0) { (void)::syscall(SYS_pidfd_send_signal, requester_pidfd.get(), SIGKILL, nullptr, 0); }
        if (process.pid > 0) { (void)::kill(process.pid, SIGKILL); while (::waitpid(process.pid, nullptr, 0) < 0 && errno == EINTR) {} process.pid = -1; }
        (void)::shutdown(gate.get(), SHUT_RDWR);
        for (const auto pid : {report.writer, report.requester}) { if (pid > 1) { while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {} } }
        throw;
    }
}
inline Json run(Clock& clock, std::string_view boot, const platform::linux::NorBootPolicy& policy) {
    need(!::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), "commit subreaper");
    need(!::mkdir("/state/nor-commit", 0700), "commit test journal");
    Fd journal(::open("/state/nor-commit", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    need(journal.get() >= 0, "commit journal open"); Json result = Json::array();
    for (const auto after : {false, true}) { for (const auto* fault : {"deadline", "requester", "owner"}) {
        result.push_back(run_one(journal.get(), clock, boot, policy, after, fault));
    } }
    int status{}; need(::waitpid(-1, &status, WNOHANG) < 0 && errno == ECHILD, "commit no surviving children");
    return result;
}
}  // namespace sbk::edge::boot_effect_lab::commit_cases
