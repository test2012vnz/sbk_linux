#pragma once
#include "boot_effect_support.hpp"
#include <sys/prctl.h>

namespace sbk::edge::boot_effect_lab {
inline Fd owner_lease(int journal, bool already_provisioned = false) {
    const auto flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | (already_provisioned ? 0 : O_CREAT);
    auto value = high(::openat(journal, "owner.lock", flags, 0600)); struct stat stamp{};
    need(!::fstat(value.get(), &stamp) && S_ISREG(stamp.st_mode) && stamp.st_uid == 0 && !(stamp.st_mode & 077) && stamp.st_nlink == 1 && !::flock(value.get(), LOCK_EX | LOCK_NB), "one protected owner"); return value;
}
inline int reap(pid_t pid) {
    const auto end = std::chrono::steady_clock::now() + 6s; int status{};
    for (;;) { const auto result = ::waitpid(pid, &status, WNOHANG); if (result == pid) { return status; }
        need(result == 0 || (result < 0 && errno == EINTR), "reap child"); need(std::chrono::steady_clock::now() < end, "reap deadline"); std::this_thread::sleep_for(1ms); }
}
inline void orphan_lease(int journal) {
    const auto before = environment(); int descriptors[2]; need(!::pipe2(descriptors, O_CLOEXEC), "owner report pipe"); Fd read_end(descriptors[0]), write_end(descriptors[1]);
    Child owner; owner.pid = ::fork(); need(owner.pid >= 0, "owner fork");
    if (!owner.pid) {
        try {
            auto lease = owner_lease(journal); auto script = high(::memfd_create("orphan-not-granted", MFD_CLOEXEC | MFD_ALLOW_SEALING)); write_all(script.get(), "SBK_ORPHAN_DISABLED never\n");
            need(!::fcntl(script.get(), F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) && ::lseek(script.get(), 0, SEEK_SET) == 0, "orphan script");
            int sockets[2]; need(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets), "orphan channel"); auto server = high(sockets[0]); auto client = high(sockets[1]); int yes = 1;
            need(!::setsockopt(server.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)), "orphan credentials");
            auto cancellation = high(static_cast<int>(::syscall(SYS_pidfd_open, ::getpid(), 0)));
            auto log = high(::open("/run/guard-orphan.log", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
            Child writer; spawn(writer, client.get(), script.get(), cancellation.get(), lease.get(), log.get()); sbk_lab_guard_request request{}; request_from(server.get(), writer.pid, request);
            need(!::kill(writer.pid, SIGSTOP), "stop ungranted writer"); int status{}; need(::waitpid(writer.pid, &status, WUNTRACED) == writer.pid && WIFSTOPPED(status), "writer stopped");
            write_all(write_end.get(), {reinterpret_cast<const char*>(&writer.pid), sizeof(writer.pid)});
            for (;;) { (void)::pause(); }
        } catch (...) { ::_exit(91); }
    }
    write_end.reset();
    pollfd available{read_end.get(), POLLIN, 0}; need(::poll(&available, 1, 5000) > 0 && (available.revents & POLLIN), "orphan report deadline");
    pid_t writer{}; need(::read(read_end.get(), &writer, sizeof(writer)) == static_cast<ssize_t>(sizeof(writer)) && writer > 1, "orphan writer identity");
    need(!::kill(owner.pid, SIGKILL), "kill owner"); const auto owner_status = reap(owner.pid); owner.pid = -1; need(WIFSIGNALED(owner_status) && WTERMSIG(owner_status) == SIGKILL, "owner death");
    {
        Fd probe(::openat(journal, "owner.lock", O_RDWR | O_CLOEXEC | O_NOFOLLOW)); need(probe.get() >= 0, "lease probe");
        need(::flock(probe.get(), LOCK_EX | LOCK_NB) != 0 && (errno == EWOULDBLOCK || errno == EAGAIN), "orphan did not retain lease");
    }
    need(!::kill(writer, SIGCONT), "resume orphan"); const auto writer_status = reap(writer); need(WIFEXITED(writer_status) && WEXITSTATUS(writer_status) != 0, "orphan was not denied");
    { auto available_lease = owner_lease(journal); }
    need(environment() == before, "orphan changed NOR");
}
inline Json reconcile(int journal, const std::string& prefix, std::string_view boot,
                      const rauc_record_publication::Publisher* publisher = nullptr) {
    const auto intent = load_record(journal, prefix + "intent.json", boot_effect_record::Kind::intent, publisher);
    const auto bytes = environment(); need(intent.at("boot") == boot && hs(hash(bytes.data(), bytes.size())) == intent.at("after").get_ref<const std::string&>(), "unresolved boot/postimage; no grant");
    if (record_exists(journal, prefix + "receipt.json", publisher)) {
        const auto value = load_record(journal, prefix + "receipt.json", boot_effect_record::Kind::receipt, publisher);
        need(boot_effect_record::same_operation(intent, value), "existing receipt mismatch"); return value;
    }
    need(!publisher && intent.at("version") != 5, "planned health requires plan-bound receipt recovery");
    Json value{{"format", "sbk.edge.nor-guard-lab-receipt"}, {"version", intent.at("version")}, {"action", intent.at("action")}, {"operation", intent.at("operation")}, {"boot", intent.at("boot")}, {"after", intent.at("after")},
        {"resolved_by_readback", true}, {"child_quiesced", true}, {"completion_ack_used", false}, {"effect_dispatches", 1}, {"observed_exit", nullptr}, {"reconciled", true}, {"install_authority", false}};
    if (intent.at("version") >= 4) { value["context"] = intent.at("context"); }
    save(journal, prefix + "receipt.json", value); return load_record(journal, prefix + "receipt.json", boot_effect_record::Kind::receipt);
}
inline void owner_crash_cases(int journal, Clock& clock, const platform::linux::NorBootPolicy& policy, std::string_view boot) {
    need(!::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), "subreaper"); orphan_lease(journal);
    LabBinding binding; need(::RAND_bytes(binding.operation.data(), static_cast<int>(binding.operation.size())) == 1, "recovery operation");
    const auto now = clock.now(); need(now.has_value(), "recovery clock"); binding.issued = *now; binding.deadline_ms = now->monotonic_ms + 1000;
    binding.prefix = "recovery-" + hs(binding.operation) + '-'; binding.action = "recovery-probe"; binding.marker = "SBK_RECOVERY"; binding.order = variables(environment()).at("BOOT_ORDER"); binding.crash_after_readback = true;
    Child owner; owner.pid = ::fork(); need(owner.pid >= 0, "recovery owner fork");
    if (!owner.pid) {
        try { auto lease = owner_lease(journal); (void)exercise(journal, lease.get(), clock, policy, boot, "lost-ack", &binding); } catch (...) { ::_exit(92); }
        ::_exit(93);
    }
    need(owner.join() == 86, "owner did not crash after readback"); auto lease = owner_lease(journal);
    struct stat stamp{}; need(::fstatat(journal, (binding.prefix + "receipt.json").c_str(), &stamp, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT, "receipt existed before recovery");
    for (;;) { const auto sampled = clock.now(); need(sampled.has_value(), "recovery clock"); if (sampled->monotonic_ms >= binding.deadline_ms) { break; } std::this_thread::sleep_for(1ms); }
    auto canonical_boot = std::string(boot); std::erase(canonical_boot, '-');
    const auto current = platform::linux::capture_linux_nor_boot(policy, window(clock)); need(current.boot != nullptr && hs(current.boot->facts().boot) == canonical_boot, "recovery actual boot");
    const auto recovered = reconcile(journal, binding.prefix, boot), again = reconcile(journal, binding.prefix, boot);
    need(recovered == again && recovered.at("reconciled") == true && recovered.at("observed_exit").is_null(), "recovery replay");
}
}  // namespace sbk::edge::boot_effect_lab
