#pragma once
#include "boot_source_support.hpp"
#include "boot-effect-lab-wire.h"
#include "boot-commit-lab-wire.h"
#include "boot_effect_record.hpp"
#include "rauc_record_publication.hpp"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <poll.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <utility>
#include <linux/magic.h>

namespace sbk::edge::boot_effect_lab {
using namespace sbk::edge::boot_lab;
using namespace std::chrono_literals;
using Map = std::map<std::string, std::string>;
class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) { (void)::close(fd_); } }
    Fd(const Fd&) = delete; Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    Fd& operator=(Fd&& other) noexcept { if (this != &other) { if (fd_ >= 0) { (void)::close(fd_); } fd_ = std::exchange(other.fd_, -1); } return *this; }
    void reset() { if (fd_ >= 0) { (void)::close(fd_); fd_ = -1; } }
    int get() const { return fd_; }
    int release() { return std::exchange(fd_,-1); }
private:
    int fd_;
};
inline Fd high(int fd) { need(fd >= 0, "descriptor"); Fd original(fd); const int value = ::fcntl(fd, F_DUPFD_CLOEXEC, 10); need(value >= 0, "descriptor duplicate"); return Fd(value); }
template<class Bytes> std::string hs(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out;
    for (auto raw : bytes) { const auto value = static_cast<unsigned char>(raw); out += digits[value >> 4U]; out += digits[value & 15U]; }
    return out;
}
inline std::array<unsigned char, 32> hash(const void* data, std::size_t size) {
    std::array<unsigned char, 32> out{}; unsigned bytes{};
    need(::EVP_Digest(data, size, out.data(), &bytes, ::EVP_sha256(), nullptr) == 1 && bytes == out.size(), "digest"); return out;
}
inline void write_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) { const auto count = ::write(fd, bytes.data(), bytes.size()); if (count < 0 && errno == EINTR) { continue; }
        need(count > 0, "write"); bytes.remove_prefix(static_cast<std::size_t>(count)); }
}
inline std::string read_file(const char* path, std::size_t maximum) {
    Fd fd(::open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)); need(fd.get() >= 0, "LAB input");
    std::string out; std::array<char, 4096> buffer{};
    for (;;) { const auto count = ::read(fd.get(), buffer.data(), buffer.size()); if (count < 0 && errno == EINTR) { continue; }
        need(count >= 0, "read"); if (!count) { return out; } need(static_cast<std::size_t>(count) <= maximum - out.size(), "input cap"); out.append(buffer.data(), static_cast<std::size_t>(count)); }
}
inline std::string environment() {
    Fd fd(::open("/dev/mtd0", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)); need(fd.get() >= 0, "NOR open");
    std::string out(SBK_LAB_ERASE_BYTES, '\0'); std::size_t offset{};
    while (offset < out.size()) { const auto count = ::pread(fd.get(), out.data() + offset, out.size() - offset, static_cast<off_t>(SBK_LAB_ENV_OFFSET + offset));
        if (count < 0 && errno == EINTR) { continue; } need(count > 0, "NOR read"); offset += static_cast<std::size_t>(count); }
    return out;
}
// Expensive archive/image hashing must not carry a stale 500 ms boot view
// into admission. Reobserve the same boot/devices and the complete NOR sector.
inline std::shared_ptr<const native::ObservedLinuxBoot> reobserve_boot(const native::NorBootPolicy& policy,
        const native::ObservedLinuxBoot& previous, std::string_view sector, const update::UpdateWindow& window) {
    auto observed = native::capture_linux_nor_boot(policy, window);
    need(observed.boot != nullptr, "fresh Root boot capture");
    const auto& before = previous.facts();
    const auto& after = observed.boot->facts();
    need(before.boot == after.boot && before.current_slot == after.current_slot &&
         before.current_bootname == after.current_bootname && before.root_major == after.root_major &&
         before.root_minor == after.root_minor && before.mtd_major == after.mtd_major &&
         before.mtd_minor == after.mtd_minor && before.order == after.order && before.attempts == after.attempts &&
         environment() == sector && observed.boot->check(window) == native::ReleaseFilesError::none,
         "Root boot or NOR changed during verification");
    return std::move(observed.boot);
}
inline Map variables(std::string_view bytes) {
    bytes = bytes.substr(0, SBK_LAB_ENV_BYTES);
    const std::array<std::string, 2> slots{"A", "B"};
    need(sbk::edge::platform::linux::parse_uboot_environment(bytes, slots, 3).has_value(), "NOR CRC/format");
    Map result; auto rest = bytes.substr(4, bytes.find(std::string_view("\0\0", 2), 4) - 4);
    while (!rest.empty()) { const auto end = rest.find('\0'); const auto entry = rest.substr(0, end); const auto equal = entry.find('=');
        need(equal != entry.npos && result.emplace(entry.substr(0, equal), entry.substr(equal + 1)).second, "NOR variables");
        rest = end == rest.npos ? std::string_view{} : rest.substr(end + 1); }
    return result;
}
inline void save(int directory, const std::string& name, const Json& value) {
    const auto text = value.dump() + '\n'; need(text.size() <= 4096, "journal bound");
    const auto kind = value.at("format") == "sbk.edge.nor-guard-lab-intent" ? boot_effect_record::Kind::intent : boot_effect_record::Kind::receipt;
    need(boot_effect_record::parse(text, kind).has_value(), "journal output schema");
    Fd fd(::openat(directory, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)); need(fd.get() >= 0, "journal create");
    write_all(fd.get(), text); need(!::fsync(fd.get()) && !::fsync(directory), "journal durability");
}
inline bool record_exists(int directory, const std::string& name,
                          const rauc_record_publication::Publisher* publisher = nullptr) {
    if (rauc_record_publication::logical_read(publisher, directory, name)) { return true; }
    struct stat stamp{};
    if (!::fstatat(directory, name.c_str(), &stamp, AT_SYMLINK_NOFOLLOW)) { return true; }
    need(errno == ENOENT, "journal lookup");
    return false;
}
inline std::vector<std::string> journal_names(int directory, std::size_t maximum,
                                              const rauc_record_publication::Publisher* publisher = nullptr) {
    std::vector<std::string> names;
    const auto path = "/proc/self/fd/" + std::to_string(directory);
    for (const auto& item : std::filesystem::directory_iterator(path)) {
        need(names.size() < maximum, "journal scan quota");
        names.push_back(item.path().filename().string());
    }
    return rauc_record_publication::merge_names(std::move(names), publisher, maximum);
}
inline std::string read_record_bytes(int directory, const std::string& name,
                                     const rauc_record_publication::Publisher* publisher = nullptr) {
    need(!name.empty() && name.size() <= 128 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") == name.npos && name.ends_with(".json"), "record leaf");
    if (auto bytes = rauc_record_publication::logical_read(publisher, directory, name)) { return std::move(*bytes); }
    Fd fd(::openat(directory, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)); struct stat before{}, after{};
    need(fd.get() >= 0 && !::fstat(fd.get(), &before) && S_ISREG(before.st_mode) && before.st_uid == 0 && !(before.st_mode & 077) && before.st_nlink == 1 && before.st_size > 0 && before.st_size <= 4096, "protected journal file");
    std::string bytes(static_cast<std::size_t>(before.st_size), '\0'); std::size_t offset{};
    while (offset < bytes.size()) { const auto count = ::read(fd.get(), bytes.data() + offset, bytes.size() - offset); if (count < 0 && errno == EINTR) { continue; }
        need(count > 0, "record read"); offset += static_cast<std::size_t>(count); }
    char extra{}; need(::read(fd.get(), &extra, 1) == 0 && !::fstat(fd.get(), &after) && before.st_dev == after.st_dev && before.st_ino == after.st_ino && before.st_mode == after.st_mode &&
        before.st_uid == after.st_uid && before.st_gid == after.st_gid && before.st_nlink == after.st_nlink && before.st_size == after.st_size &&
        before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec && before.st_ctim.tv_sec == after.st_ctim.tv_sec && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec, "record changed");
    return bytes;
}
inline Json load_record(int directory, const std::string& name, boot_effect_record::Kind kind,
                        const rauc_record_publication::Publisher* publisher = nullptr) {
    auto value = boot_effect_record::parse(read_record_bytes(directory, name, publisher), kind); need(value.has_value(), "record schema"); return std::move(*value);
}
struct Child {
    pid_t pid{-1};
    bool permit_sent{};
    ~Child() {
        if (pid > 0) {
            // Before a grant, the pinned hook cannot write. After a grant, a
            // local timeout must not kill a possibly active erase/restore.
            if (!permit_sent) { (void)::kill(pid, SIGKILL); }
            while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        }
    }
    int join(std::chrono::steady_clock::time_point end=std::chrono::steady_clock::now()+6s) {
        int status{};
        for (;;) { const auto result = ::waitpid(pid, &status, WNOHANG); if (result == pid) { pid = -1; need(WIFEXITED(status), "child signal"); return WEXITSTATUS(status); }
            need(result == 0 || (result < 0 && errno == EINTR), "wait child"); need(std::chrono::steady_clock::now() < end, "child timeout"); std::this_thread::sleep_for(5ms); }
    }
};
struct SpawnActions {
    posix_spawn_file_actions_t actions{}; posix_spawnattr_t attributes{};
    SpawnActions() { need(!::posix_spawn_file_actions_init(&actions), "spawn actions"); if (::posix_spawnattr_init(&attributes)) { (void)::posix_spawn_file_actions_destroy(&actions); throw std::runtime_error("spawn attributes"); } }
    ~SpawnActions() { (void)::posix_spawnattr_destroy(&attributes); (void)::posix_spawn_file_actions_destroy(&actions); }
};
inline void spawn(Child& child, int channel, int script, int cancellation, int lease, int log, int test_gate = -1) {
    SpawnActions action;
    for (const auto& [from, to] : {std::pair{channel, 3}, {script, 4}, {cancellation, 5}, {lease, 6}, {log, 1}, {log, 2}}) {
        need(!::posix_spawn_file_actions_adddup2(&action.actions, from, to), "spawn dup");
    }
    if (test_gate >= 0) { need(!::posix_spawn_file_actions_adddup2(&action.actions, test_gate, 7), "spawn test gate"); }
    need(!::posix_spawn_file_actions_addclosefrom_np(&action.actions, test_gate >= 0 ? 8 : 7), "spawn close");
    char name[] = "fw_setenv", config[] = "-c", config_file[] = "/etc/fw_env.config", lock[] = "-l", lock_dir[] = "/run", script_arg[] = "-s", script_file[] = "/proc/self/fd/4";
    char* argv[]{name, config, config_file, lock, lock_dir, script_arg, script_file, nullptr};
    char path[] = "PATH=/bin", locale[] = "LC_ALL=C", libraries[] = "LD_LIBRARY_PATH=/lib"; char* env[]{path, locale, libraries, nullptr};
    pid_t spawned{-1}; need(!::posix_spawn(&spawned, "/bin/fw-env-guarded", &action.actions, &action.attributes, argv, env), "spawn tool"); child.pid = spawned;
}
inline void request_from(int channel, pid_t child, sbk_lab_guard_request& request) {
    pollfd wait{channel, POLLIN, 0}; need(::poll(&wait, 1, 5000) > 0 && (wait.revents & POLLIN), "guard request deadline");
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred))> control{};
    iovec buffer{&request, sizeof(request)}; msghdr message{}; message.msg_iov = &buffer; message.msg_iovlen = 1;
    message.msg_control = control.data(); message.msg_controllen = control.size();
    need(::recvmsg(channel, &message, MSG_TRUNC | MSG_DONTWAIT) == static_cast<ssize_t>(sizeof(request)) && !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)), "guard request frame");
    const auto* credential = CMSG_FIRSTHDR(&message); need(credential && credential->cmsg_level == SOL_SOCKET && credential->cmsg_type == SCM_CREDENTIALS && credential->cmsg_len == CMSG_LEN(sizeof(ucred)), "kernel credentials");
    ucred peer{}; std::memcpy(&peer, CMSG_DATA(credential), sizeof(peer)); need(peer.pid == child && peer.uid == 0 && peer.gid == 0, "child identity");
}
struct RollingNorReadback {
    std::string operation, boot, action, before_sha256, after_sha256;
};

class RollingGrant final {
public:
    void latch_attempt() {
        need(!attempted_, "rolling health grant already attempted");
        attempted_ = true;
    }
    void record_quiescent_readback(RollingNorReadback observed) {
        need(attempted_ && !readback_, "rolling health readback is not from the one grant attempt");
        readback_ = std::move(observed);
    }
    bool attempted() const noexcept { return attempted_; }
    const std::optional<RollingNorReadback>& readback() const noexcept { return readback_; }
private:
    bool attempted_{};
    std::optional<RollingNorReadback> readback_;
};

// A rolling grant ends at the quiescent NOR readback. Journal completion
// belongs to the authenticated storage-only inspector, even if the original
// grant still has time left. Other callers keep their synchronous receipt.
inline void complete_health_readback(RollingGrant* rolling, RollingNorReadback readback,
        const std::function<void()>& persist_legacy) {
    if (rolling) { rolling->record_quiescent_readback(std::move(readback)); }
    else { persist_legacy(); }
}

struct LabBinding {
    using Prepare = std::function<void(const Json&, std::string_view, std::string_view)>;
    using Persist = std::function<void(const Json&)>;
    using Timing = std::function<void(const char*)>;
    std::array<unsigned char, 16> operation{};
    update::ClockPair issued{};
    std::int64_t deadline_ms{};
    std::string prefix, action{"order-switch"}, marker{"SBK_GUARD"}, order{"A B"};
    int cancellation{-1};
    bool crash_after_readback{}, crash_before_commit{}, reset_a{};
    unsigned reset_b{}, journal_version{2};
    std::optional<Json> context;
    std::function<void(const update::UpdateWindow&)> before_grant;
    Prepare prepare_health;
    Persist persist_health;
    Timing grant_timing;
    std::stop_token grant_stop;
    RollingGrant* rolling_grant{};
    const rauc_record_publication::Publisher* health_records{};
};
inline update::UpdateWindow confirmation_source_window(Clock& clock,const LabBinding* binding) {
    if(binding&&binding->context){return {clock,binding->issued,binding->deadline_ms,5,{}};}
    return window(clock);
}
inline bool same_confirmation_boot(const platform::linux::LinuxBootFacts& before,const platform::linux::LinuxBootFacts& after) {
    return after.sampled_ms>=before.sampled_ms&&before.boot==after.boot&&before.current_slot==after.current_slot&&
        before.current_bootname==after.current_bootname&&before.root_serial==after.root_serial&&before.mtd_name==after.mtd_name&&
        before.root_major==after.root_major&&before.root_minor==after.root_minor&&before.mtd_major==after.mtd_major&&
        before.mtd_minor==after.mtd_minor&&before.mtd_bytes==after.mtd_bytes&&before.erase_bytes==after.erase_bytes&&
        before.environment_bytes==after.environment_bytes&&before.environment_offset==after.environment_offset&&
        before.order==after.order&&before.attempts==after.attempts;
}
inline std::string exercise(int journal, int lease, Clock& clock, const sbk::edge::platform::linux::NorBootPolicy& policy, std::string_view boot, const std::string& scenario, const LabBinding* binding = nullptr) {
    if (binding && binding->journal_version >= 4) {
        need(binding->context.has_value() && static_cast<bool>(binding->before_grant) && binding->cancellation >= 0, "native scoped grant required");
    }
    if (binding && binding->journal_version == 5) {
        need(static_cast<bool>(binding->prepare_health) && static_cast<bool>(binding->persist_health), "planned health journal required");
    }
    const auto initial = environment(); const auto before_hash = hash(initial.data(), initial.size()); auto expected = variables(initial);
    const auto grant_stamp = [&](const char* phase) { if (binding && binding->grant_timing) { binding->grant_timing(phase); } };
    std::array<unsigned char, 16> operation{};
    if (binding) { operation = binding->operation; } else { need(::RAND_bytes(operation.data(), static_cast<int>(operation.size())) == 1, "operation entropy"); }
    const auto op = hs(operation); need(boot_effect_record::hex(op, 32), "operation identity");
    const std::string marker = binding ? binding->marker : "SBK_GUARD", order = binding ? binding->order : "A B", prefix = binding ? binding->prefix : "", action = binding ? binding->action : "order-switch";
    expected["BOOT_ORDER"] = order; expected[marker + "_OP"] = op; expected[marker + "_BOOT"] = boot;
    std::string transaction = "BOOT_ORDER " + order + '\n' + marker + "_OP " + op + '\n' + marker + "_BOOT " + std::string(boot) + '\n';
    if (binding && binding->reset_a) { expected["BOOT_A_LEFT"] = "3"; transaction += "BOOT_A_LEFT 3\n"; }
    if (binding && binding->reset_b) { need(binding->reset_b <= 3, "B trial counter scope"); expected["BOOT_B_LEFT"] = std::to_string(binding->reset_b); transaction += "BOOT_B_LEFT " + std::to_string(binding->reset_b) + '\n'; }
    if (scenario == "outside-scope") { transaction += "SBK_UNAUTHORIZED rejected\n"; }
    auto script = high(::memfd_create("sbk-guard-transaction", MFD_CLOEXEC | MFD_ALLOW_SEALING)); write_all(script.get(), transaction);
    need(!::fcntl(script.get(), F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) && ::lseek(script.get(), 0, SEEK_SET) == 0, "seal transaction");
    int descriptors[2]; need(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, descriptors), "channel");
    auto server = high(descriptors[0]); auto client = high(descriptors[1]); int yes = 1;
    need(!::setsockopt(server.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)), "credentials option");
    const auto log_file = "/run/guard-" + prefix + scenario + ".log"; auto log = high(::open(log_file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    auto now = clock.now(); need(now.has_value(), "clock"); if (binding) { now = binding->issued; }
    const auto source_window = confirmation_source_window(clock,binding);
    auto source = sbk::edge::platform::linux::capture_linux_nor_boot(policy, source_window); need(source.boot != nullptr, "native context");
    const auto original_boot=source.boot->facts();
    Child requester;
    if (scenario == "requester-exited") { requester.pid = ::fork(); need(requester.pid >= 0, "requester fork"); if (!requester.pid) { for (;;) { (void)::pause(); } } }
    const auto reference_pid = requester.pid > 0 ? requester.pid : ::getpid();
    auto self_cancellation = high(static_cast<int>(::syscall(SYS_pidfd_open, reference_pid, 0)));
    const int cancellation = binding && binding->cancellation >= 0 ? binding->cancellation : self_cancellation.get();
    Fd barrier, barrier_child;
    const bool before_commit_cut = binding && binding->crash_before_commit;
    if (before_commit_cut) {
        need(binding->journal_version >= 4 && scenario == "lost-ack", "scoped precommit fault only");
        int gate[2]; need(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, gate), "precommit barrier");
        barrier = high(gate[0]); barrier_child = high(gate[1]);
        need(!::setsockopt(barrier.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)), "precommit credentials");
    }
    Child child; spawn(child, client.get(), script.get(), cancellation, lease, log.get(), barrier_child.get());
    // Verify the actual child still pins the same owner lease, not just an argv.
    struct stat held{}, actual{}; const auto child_lease = "/proc/" + std::to_string(child.pid) + "/fd/6";
    sbk_lab_guard_request request{};
    if (scenario == "missing") { (void)::shutdown(server.get(), SHUT_RDWR); }
    else {
        request_from(server.get(), child.pid, request);
        need(!::fstat(lease, &held) && !::stat(child_lease.c_str(), &actual) && held.st_dev == actual.st_dev && held.st_ino == actual.st_ino, "inherited lease");
        need(request.magic == SBK_LAB_GUARD_MAGIC && request.version == SBK_LAB_GUARD_VERSION && request.offset == SBK_LAB_ENV_OFFSET && request.bytes == SBK_LAB_ENV_BYTES && request.erase_bytes == SBK_LAB_ERASE_BYTES &&
            request.major_number == source.boot->facts().mtd_major && request.minor_number == source.boot->facts().mtd_minor && std::equal(before_hash.begin(), before_hash.end(), request.before_sha256), "request preimage/geometry");
        const auto proposed_sector = std::string(reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)) + initial.substr(SBK_LAB_ENV_BYTES);
        const auto proposed_hash = hash(proposed_sector.data(), proposed_sector.size());
        need(std::equal(proposed_hash.begin(), proposed_hash.end(), request.proposed_sector_sha256), "candidate sector tail binding");
        const bool scope_matches = variables({reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)}) == expected;
        need(scope_matches != (scenario == "outside-scope"), "proposal scope/unrelated variables");
        sbk_lab_guard_reply reply{}; reply.magic = SBK_LAB_GUARD_MAGIC; reply.version = SBK_LAB_GUARD_VERSION;
        reply.issued_monotonic_ms = now->monotonic_ms; reply.issued_boottime_ms = now->boottime_ms; reply.deadline_ms = binding ? binding->deadline_ms : now->monotonic_ms + 5000; reply.suspend_ms = 5;
        const auto request_hash = hash(&request, sizeof(request)); std::copy(request_hash.begin(), request_hash.end(), reply.request_sha256); std::copy(operation.begin(), operation.end(), reply.operation);
        std::copy(boot.begin(), boot.end(), reply.boot_id);
        if (scenario == "expired") { reply.deadline_ms = now->monotonic_ms + 1; }
        if (scenario == "expired") { for (;;) { const auto sampled = clock.now(); need(sampled.has_value(), "expiry clock"); if (sampled->monotonic_ms >= reply.deadline_ms) { break; } std::this_thread::sleep_for(1ms); } }
        if (scenario == "stale") { reply.request_sha256[0] ^= 1; }
        if (scenario == "wrong-boot") { reply.boot_id[0] = reply.boot_id[0] == '0' ? '1' : '0'; }
        if (requester.pid > 0) { const auto pid = requester.pid; need(!::kill(pid, SIGKILL), "requester exit"); int status{}; while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {} requester.pid = -1; }
        if (scenario == "revoked" || !scope_matches) { (void)::shutdown(server.get(), SHUT_RDWR); }
        else {
            need(source.boot->check(source_window) == sbk::edge::platform::linux::ReleaseFilesError::none, "native context changed before grant");
            if (scenario == "lost-ack") {
                Json intent{{"format", "sbk.edge.nor-guard-lab-intent"}, {"version", binding ? binding->journal_version : 2}, {"action", action}, {"operation", op}, {"boot", boot}, {"before", hs(before_hash)}, {"after", hs(proposed_hash)},
                    {"issued_monotonic_ms", reply.issued_monotonic_ms}, {"issued_boottime_ms", reply.issued_boottime_ms}, {"deadline_ms", reply.deadline_ms}, {"production_admission", false}};
                if (binding && binding->context) { intent["context"] = *binding->context; }
                if (binding && binding->persist_health) { binding->persist_health(intent); }
                else { save(journal, prefix + "intent.json", intent); }
                if (binding && binding->prepare_health) { binding->prepare_health(intent, initial, proposed_sector); }
            }
            if(binding&&binding->context){
                // Journal I/O can outlive a native observation's freshness.
                // Re-observe within the same original request, without moving
                // its issued time/deadline or accepting a changed preimage.
                auto fresh=sbk::edge::platform::linux::capture_linux_nor_boot(policy,source_window);
                need(fresh.boot&&same_confirmation_boot(original_boot,fresh.boot->facts())&&environment()==initial,
                     "scoped native context changed during journal I/O");
                source=std::move(fresh);
            }
            need(source.boot->check(source_window) == sbk::edge::platform::linux::ReleaseFilesError::none, "native context expired during journal I/O");
            if (binding && binding->before_grant) {
                const update::UpdateWindow original{clock, binding->issued, binding->deadline_ms, 5, binding->grant_stop};
                need(original.live(), "original confirmation window expired");
                binding->before_grant(original);
                need(original.live() && source.boot->check(source_window) == sbk::edge::platform::linux::ReleaseFilesError::none, "confirmation context expired before grant");
                if (binding->rolling_grant) {
                    need(environment() == initial && original.live(), "rolling health NOR preimage or deadline changed before grant");
                }
            }
            grant_stamp("preimage_ready");
            if (binding && binding->rolling_grant) { binding->rolling_grant->latch_attempt(); }
            child.permit_sent = true; // Conservative even if send reports an ambiguous failure.
            need(::send(server.get(), &reply, sizeof(reply), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(sizeof(reply)), "grant reply");
            grant_stamp("sent");
            if (before_commit_cut) {
                pollfd wait{barrier.get(), POLLIN, 0}; need(::poll(&wait, 1, 3000) > 0 && (wait.revents & POLLIN), "precommit event deadline");
                sbk_lab_commit_event event{}; alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred))> ancillary{};
                iovec data{&event, sizeof(event)}; msghdr message{}; message.msg_iov = &data; message.msg_iovlen = 1;
                message.msg_control = ancillary.data(); message.msg_controllen = ancillary.size();
                need(::recvmsg(barrier.get(), &message, MSG_TRUNC | MSG_DONTWAIT | MSG_CMSG_CLOEXEC) == static_cast<ssize_t>(sizeof(event)) &&
                    !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)), "precommit event shape");
                auto* header = CMSG_FIRSTHDR(&message); ucred sender{};
                need(header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_CREDENTIALS &&
                    header->cmsg_len == CMSG_LEN(sizeof(sender)) && !CMSG_NXTHDR(&message, header), "precommit event credential");
                std::memcpy(&sender, CMSG_DATA(header), sizeof(sender));
                const update::UpdateWindow original{clock, binding->issued, binding->deadline_ms, 5, {}};
                need(sender.pid == child.pid && sender.uid == 0 && sender.gid == 0 && sbk_lab_commit_ack_valid(&event, &event.binding) &&
                    event.binding.stage == SBK_LAB_BEFORE_COMMIT && std::equal(operation.begin(), operation.end(), event.binding.operation) &&
                    !std::memcmp(reply.request_sha256, event.binding.request_sha256, 32) &&
                    original.contains({event.validated_monotonic_ms, event.validated_boottime_ms}), "precommit event original scope");
                std::optional<update::ClockPair> expired;
                do { expired = clock.now(); need(expired.has_value(), "precommit expiry clock");
                    if (expired->monotonic_ms < binding->deadline_ms) { std::this_thread::sleep_for(1ms); }
                } while (expired->monotonic_ms < binding->deadline_ms);
                need(environment() == initial, "precommit barrier changed NOR");
                std::cout << Json{{"event","uboot_health_precommit_expired"},{"operation",op},{"boot",boot},
                    {"writer_pid",child.pid},{"issued_ms",binding->issued.monotonic_ms},{"deadline_ms",binding->deadline_ms},
                    {"validated_ms",event.validated_monotonic_ms},{"expired_ms",expired->monotonic_ms},{"before",hs(before_hash)},
                    {"grant_dispatches",1},{"production_admission",false}}.dump() << '\n' << std::flush;
                need(::send(barrier.get(), &event.binding, sizeof(event.binding), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(sizeof(event.binding)), "precommit barrier release");
            }
        }
    }
    const int code = child.join(); // Lease remains held and no fresh operation is dispatched before actual exit.
    const auto after = environment();
    if (before_commit_cut) {
        need(code != 0 && after == initial, "expired scoped writer changed NOR");
        const auto diagnostic = read_file(log_file.c_str(), 8192);
        need(diagnostic.find("SBK guarded NOR: denied before first erase") != diagnostic.npos, "expired scoped writer diagnostic");
        std::cout << Json{{"event","uboot_health_no_effect_cut"},{"operation",op},{"boot",boot},
            {"observed_sha256",hs(before_hash)},{"writer_exit",code},{"child_quiesced",true},
            {"grant_dispatches",1},{"outcome_published",false},{"production_admission",false}}.dump() << '\n' << std::flush;
        ::_exit(87); // Actual main intent remains; no receipt/outcome/ACK is invented.
    }
    if (scenario == "lost-ack") {
        // Treat the completion ACK as lost: only exact readback resolves success.
        const auto proposed_sector = std::string(reinterpret_cast<const char*>(request.proposed), sizeof(request.proposed)) + initial.substr(SBK_LAB_ENV_BYTES);
        need(variables(after) == expected && after == proposed_sector, "positive readback/tail");
        const auto after_sha = hs(hash(after.data(), after.size()));
        grant_stamp("nor_readback");
        if (binding && binding->crash_after_readback) { ::_exit(86); }
        complete_health_readback(binding ? binding->rolling_grant : nullptr,
                {op, std::string(boot), action, hs(before_hash), after_sha}, [&] {
            Json receipt{{"format", "sbk.edge.nor-guard-lab-receipt"}, {"version", binding ? binding->journal_version : 2},
                {"action", action}, {"operation", op}, {"boot", boot}, {"after", after_sha},
                {"resolved_by_readback", true}, {"child_quiesced", true}, {"completion_ack_used", false},
                {"effect_dispatches", 1}, {"observed_exit", code}, {"reconciled", false}, {"install_authority", false}};
            if (binding && binding->context) { receipt["context"] = *binding->context; }
            if (binding && binding->journal_version == 5) {
                receipt = boot_effect_record::recovery_receipt(load_record(journal, prefix + "intent.json",
                    boot_effect_record::Kind::intent, binding->health_records));
            }
            if (binding && binding->persist_health) { binding->persist_health(receipt); }
            else { save(journal, prefix + "receipt.json", receipt); }
        });
    } else {
        need(code != 0 && initial == after, "denied operation changed NOR");
        const auto diagnostic = read_file(log_file.c_str(), 8192); need(diagnostic.find("SBK guarded NOR: denied before first erase") != diagnostic.npos, "specific guard denial");
    }
    return op;
}
}
