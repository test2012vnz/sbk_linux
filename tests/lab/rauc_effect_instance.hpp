#pragma once
#include "boot_effect_recovery.hpp"
#include "rauc_effect_peer.hpp"
#include "rauc_confirmation_scope.hpp"
#include <charconv>
#include <iostream>
#include <sstream>
#include <sys/un.h>

namespace sbk::edge::rauc_effect_lab {
using namespace sbk::edge::boot_effect_lab;
namespace peer = sbk::edge::rauc_effect_peer;
namespace record = sbk::edge::boot_effect_record;

enum class HealthCheckStage { preflight, prepared_grant };

inline void role(Child& child, const std::string& name, const std::string& op, const std::string& log_name) {
    auto log = high(::open(log_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)); SpawnActions actions;
    auto parent_reference = high(static_cast<int>(::syscall(SYS_pidfd_open, ::getpid(), 0)));
    need(!::posix_spawn_file_actions_adddup2(&actions.actions, log.get(), 1) && !::posix_spawn_file_actions_adddup2(&actions.actions, log.get(), 2) && !::posix_spawn_file_actions_adddup2(&actions.actions, parent_reference.get(), 9), "RAUC role descriptors");
    for (int fd = 3; fd < 9; ++fd) { need(!::posix_spawn_file_actions_addclose(&actions.actions, fd), "RAUC close descriptor"); }
    need(!::posix_spawn_file_actions_addclosefrom_np(&actions.actions, 10), "RAUC closefrom");
    char exe[] = "rauc-guard-process-lab", path[] = "PATH=/bin", libraries[] = "LD_LIBRARY_PATH=/lib", locale[] = "LC_ALL=C";
    const auto parent = std::to_string(::getpid());
    char* argv[]{exe, const_cast<char*>(name.c_str()), const_cast<char*>(op.c_str()), const_cast<char*>(parent.c_str()), nullptr}; char* env[]{path, libraries, locale, nullptr}; pid_t pid{-1};
    need(!::posix_spawn(&pid, "/bin/rauc-guard-process-lab", &actions.actions, &actions.attributes, argv, env), "spawn RAUC role"); child.pid = pid;
}
inline void stop_group(Child& child) {
    if (child.pid <= 0) { return; } const auto group = child.pid;
    (void)::kill(-group, SIGTERM); (void)::kill(group, SIGTERM); const auto end = std::chrono::steady_clock::now() + 3s; bool forced{};
    for (;;) {
        int status{}; const auto reaped = ::waitpid(-group, &status, WNOHANG);
        if (reaped == child.pid) { child.pid = -1; }
        if (::kill(-group, 0) && errno == ESRCH) { break; }
        if (!forced && std::chrono::steady_clock::now() + 2s >= end) { (void)::kill(-group, SIGKILL); if (child.pid > 0) { (void)::kill(child.pid, SIGKILL); } forced = true; }
        need(std::chrono::steady_clock::now() < end, "RAUC group still live"); std::this_thread::sleep_for(5ms);
    }
    if (child.pid > 0) { const auto result = reap(child.pid); (void)result; child.pid = -1; }
}
inline void credentials(pid_t pid, unsigned uid) {
    const auto path = "/proc/" + std::to_string(pid) + "/status"; std::istringstream input(read_file(path.c_str(), 16384)); std::string line; unsigned seen{};
    while (std::getline(input, line)) {
        std::istringstream fields(line); std::string key, value; fields >> key;
        if (key == "Uid:") { for (int i = 0; i < 4; ++i) { unsigned actual{}; need(static_cast<bool>(fields >> actual) && actual == uid, "RAUC uid"); } ++seen; }
        if (key == "CapEff:" || key == "CapPrm:") { need(static_cast<bool>(fields >> value) && !value.empty() && value.find_first_not_of('0') == value.npos, "RAUC capability"); ++seen; }
        if (key == "NoNewPrivs:") { need(static_cast<bool>(fields >> value) && value == "1", "RAUC NNP"); ++seen; }
    }
    need(seen == 4, "RAUC credential fields");
}
enum class Effect { primary_a, trial_b, confirm_b, healthy_a, healthy_b };
class Instance {
public:
    Instance(int journal, int lease, Clock& clock, const sbk::edge::platform::linux::NorBootPolicy& policy, std::string boot, Effect effect = Effect::primary_a)
        : journal_(journal), lease_(lease), clock_(clock), policy_(policy), boot_(std::move(boot)), effect_(effect) {
        need(::RAND_bytes(binding_.operation.data(), static_cast<int>(binding_.operation.size())) == 1, "RAUC operation"); op_ = hs(binding_.operation); root_ = peer::directory(op_);
        need(!::mkdir("/run/rauc-gate", 0711) || errno == EEXIST, "RAUC run root");
        Fd base(::open("/run/rauc-gate", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)); struct stat stamp{};
        need(base.get() >= 0 && !::fstat(base.get(), &stamp) && stamp.st_uid == 0 && !(stamp.st_mode & 0022), "RAUC root authority");
        for (unsigned candidate = 21100; candidate < 21116; ++candidate) {
            const auto name = "uid-" + std::to_string(candidate); Fd reservation(::openat(base.get(), name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
            if (reservation.get() < 0 && errno == EEXIST) { continue; } need(reservation.get() >= 0, "UID reservation"); write_all(reservation.get(), op_); uid_ = candidate; break;
        }
        need(uid_ != 0 && !::mkdir(root_.c_str(), 0750) && !::chown(root_.c_str(), 0, uid_) && !::chmod(root_.c_str(), 0750), "operation directory");
        const auto data = root_ + "/data"; need(!::mkdir(data.c_str(), 0750) && !::chown(data.c_str(), uid_, uid_) && !::chmod(data.c_str(), 0750), "RAUC private data");
        file("identity", std::to_string(uid_), 0440);
        file("backend.sh", "#!/bin/sh\nexec /bin/rauc-boot-client-lab " + op_ + " \"$@\"\n", 0550);
        file("system.conf", "[system]\ncompatible=sbk.edge.qemu.readonly-lab\nbootloader=custom\ndata-directory=" + data + "\nstatusfile=" + data + "/status.raucs\nactivate-installed=false\n"
            "[keyring]\npath=/etc/rauc-guard-lab-ca.pem\ncheck-purpose=codesign\n[handlers]\nbootloader-custom-backend=" + root_ + "/backend.sh\n"
            "[slot.rootfs.0]\ndevice=/dev/vdb\ntype=ext4\nbootname=A\nreadonly=true\n[slot.rootfs.1]\ndevice=/dev/vdc\ntype=ext4\nbootname=B\nreadonly=true\n", 0440);
        file("dbus.conf", "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
            "<busconfig><type>system</type><listen>unix:path=" + root_ + "/bus.sock</listen><auth>EXTERNAL</auth>"
            "<policy context=\"default\"><deny user=\"*\"/><allow user=\"0\"/><allow user=\"" + std::to_string(uid_) + "\"/><deny send_destination=\"*\"/><deny own=\"*\"/></policy>"
            "<policy user=\"0\"><allow own=\"*\"/><allow send_destination=\"*\"/><allow receive_sender=\"*\"/></policy>"
            "<policy user=\"" + std::to_string(uid_) + "\"><allow own=\"de.pengutronix.rauc\"/><allow send_destination=\"org.freedesktop.DBus\"/>"
            "<allow send_type=\"method_return\"/><allow send_type=\"error\"/><allow send_type=\"signal\"/><allow receive_sender=\"*\"/></policy>"
            "<limit name=\"max_completed_connections\">8</limit><limit name=\"max_connections_per_user\">8</limit>"
            "<limit name=\"max_message_size\">131072</limit><limit name=\"max_incoming_bytes\">262144</limit><limit name=\"max_outgoing_bytes\">262144</limit>"
            "<limit name=\"max_message_unix_fds\">16</limit><limit name=\"max_incoming_unix_fds\">16</limit><limit name=\"max_outgoing_unix_fds\">16</limit></busconfig>\n", 0440);
        listener_ = high(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)); int yes = 1; need(!::setsockopt(listener_.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)), "broker credentials");
        sockaddr_un address{}; address.sun_family = AF_UNIX; const auto path = root_ + "/control.sock"; need(path.size() < sizeof(address.sun_path), "broker path"); std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
        need(!::bind(listener_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) && !::chown(path.c_str(), 0, uid_) && !::chmod(path.c_str(), 0660) && !::listen(listener_.get(), 4), "broker bind");
        binding_.prefix = "rauc-" + op_ + '-';
        if (effect_ == Effect::primary_a) { binding_.action = "rauc-primary-A"; binding_.marker = "SBK_RAUC"; binding_.reset_a = true; }
        else if (scoped()) { binding_.journal_version = 4; binding_.action = std::string("rauc-healthy-") + confirmation_slot(); binding_.marker = "SBK_HEALTH"; }
        else { binding_.journal_version = 3; binding_.order = "B A"; binding_.reset_b = effect_ == Effect::trial_b ? 1U : 3U; binding_.action = effect_ == Effect::trial_b ? "rauc-primary-B" : "rauc-confirm-B"; binding_.marker = effect_ == Effect::trial_b ? "SBK_TRIAL" : "SBK_CONFIRM"; }
    }
    ~Instance() {
        if (!closed_) { try { close(); } catch (...) { for (auto* child : {&service_, &bus_}) { if (child->pid > 0) { (void)::kill(-child->pid, SIGKILL); (void)::kill(child->pid, SIGKILL); } } } }
    }
    void close() { stop_group(service_); stop_group(bus_); closed_ = true; }
    void start() {
        role(bus_, "dbus", op_, root_ + "/dbus.log"); const auto end = std::chrono::steady_clock::now() + 5s; struct stat socket{};
        while (::lstat((root_ + "/bus.sock").c_str(), &socket) != 0) { need(std::chrono::steady_clock::now() < end, "bus startup"); std::this_thread::sleep_for(10ms); }
        need(S_ISSOCK(socket.st_mode), "bus socket"); role(service_, "service", op_, root_ + "/service.log"); service_pidfd_ = high(static_cast<int>(::syscall(SYS_pidfd_open, service_.pid, 0)));
        for (unsigned attempt = 0; attempt < 10; ++attempt) {
            const auto log = root_ + "/status-" + std::to_string(attempt) + ".log"; if (command("status", log) == 0) { credentials(service_.pid, uid_); credentials(bus_.pid, 0); return; }
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error("RAUC service startup");
    }
    int command(const std::string& name, const std::string& log) {
        Child caller; role(caller, name, op_, log); const auto end = std::chrono::steady_clock::now() + 12s;
        for (;;) {
            int status{}; const auto done = ::waitpid(caller.pid, &status, WNOHANG);
            if (done == caller.pid) { caller.pid = -1; need(WIFEXITED(status), "RAUC caller signal"); return WEXITSTATUS(status); }
            need(done == 0 || (done < 0 && errno == EINTR), "RAUC caller wait"); need(std::chrono::steady_clock::now() < end, "RAUC command deadline");
            pollfd readable{listener_.get(), POLLIN, 0}; if (::poll(&readable, 1, 5) > 0 && (readable.revents & POLLIN)) { serve(); }
        }
    }
    void begin(bool expired) { need(!scoped(), "scoped writer cannot renew main window"); const auto now = clock_.now(); need(now.has_value(), "Mark origin clock"); binding_.issued = *now; binding_.deadline_ms = now->monotonic_ms + (expired ? 1 : 5000); issued_ = true; }
    void forged() {
        const auto before = environment(); need(command("forged", root_ + "/forged.log") == 3 && peer_denials_ == 1 && environment() == before, "same-UID foreign session not denied");
        need(read_file((root_ + "/forged.log").c_str(), 8192).find("rauc peer denied: peer") != std::string::npos, "specific peer denial");
    }
    void expired() {
        const auto before = environment(); begin(true); std::this_thread::sleep_for(2ms); need(command(mark_role(), root_ + "/expired.log") != 0 && expired_denials_ == 1 && writes_ == 0 && environment() == before, "expired Mark mutated state");
    }
    void mark() {
        need(!scoped(), "health confirmation requires original scope");
        begin(false); need(command(mark_role(), root_ + "/mark.log") == 0 && writes_ == 1, "actual Mark failed");
        need(command(mark_role(), root_ + "/duplicate.log") == 0 && writes_ == 1 && duplicates_ == 1, "duplicate Mark wrote again");
        need(command("status", root_ + "/post-status.log") == 0, "post-Mark status");
    }
    std::optional<Json> mark_scoped(const Json& context, int requester_pidfd, std::function<void(const update::UpdateWindow&, HealthCheckStage)> native_check,
                     bool crash_after_readback = false, bool crash_before_commit = false,
                     LabBinding::Prepare prepare_health = {}, LabBinding::Persist persist_health = {},
                     rauc_confirmation_lab::HealthBootOrder order = rauc_confirmation_lab::HealthBootOrder::preserve,
                     const rauc_record_publication::Publisher* health_records = nullptr,
                     bool rolling_grant = false, LabBinding::Timing grant_timing = {}, std::stop_token grant_stop = {}) {
        need(scoped() && !issued_ && writes_ == 0 && static_cast<bool>(native_check), "one scoped confirmation");
        const auto request = update::development::decode_confirmation_request(context.at("request").get<std::string>());
        need(request && request->binding && request->binding->slot == confirmation_slot(), "scoped current slot");
        const auto deadline = std::min(request->deadline_ms, context.at("health_valid_until_ms").get<std::int64_t>());
        Json probe{{"context", context}, {"action", binding_.action}, {"operation", hs(request->operation)}, {"boot", boot_},
            {"issued_monotonic_ms", request->issued.monotonic_ms}, {"issued_boottime_ms", request->issued.boottime_ms}, {"deadline_ms", deadline}};
        record::confirmation_context(probe);
        const update::UpdateWindow original{clock_, request->issued, deadline, request->suspend_ms, grant_stop};
        need(original.live(), "original main window expired");
        const auto source = platform::linux::capture_linux_nor_boot(policy_, original);
        need(source.boot && source.boot->facts().current_bootname == confirmation_slot() && hs(source.boot->facts().boot) == hs(request->boot), "native confirmation boot mismatch");
        original_requester_ = high(::fcntl(requester_pidfd, F_DUPFD_CLOEXEC, 10));
        sbk::edge::rauc_confirmation_lab::check_requester(original_requester_.get(), context.at("requester"));
        binding_.operation = request->operation; binding_.issued = request->issued; binding_.deadline_ms = deadline;
        binding_.prefix = "healthy-" + hs(request->operation) + '-'; binding_.context = context;
        binding_.crash_after_readback = crash_after_readback;
        binding_.crash_before_commit = crash_before_commit;
        need(static_cast<bool>(prepare_health) == static_cast<bool>(persist_health), "paired planned health hooks");
        need(!health_records || prepare_health, "mapped records require planned health");
        struct ScopedCallbacks {
            LabBinding& binding;
            ~ScopedCallbacks() {
                binding.before_grant = {};
                binding.prepare_health = {};
                binding.persist_health = {};
                binding.grant_timing = {};
                binding.grant_stop = {};
            }
        } callbacks{binding_};
        binding_.health_records = health_records;
        binding_.rolling_grant = rolling_grant ? &rolling_grant_ : nullptr;
        binding_.grant_timing = std::move(grant_timing);
        binding_.grant_stop = grant_stop;
        if (prepare_health) {
            binding_.journal_version = 5; binding_.prepare_health = std::move(prepare_health); binding_.persist_health = std::move(persist_health);
        }
        const auto confirmed = sbk::edge::rauc_confirmation_lab::healthy_boot_state(variables(environment()), confirmation_slot(), order);
        binding_.order = confirmed.at("BOOT_ORDER");
        binding_.reset_a = effect_ == Effect::healthy_a; binding_.reset_b = effect_ == Effect::healthy_b ? 3U : 0U;
        binding_.cancellation = original_requester_.get();
        const auto check = [this, native = std::move(native_check)](const update::UpdateWindow& w, HealthCheckStage stage) {
            sbk::edge::rauc_confirmation_lab::check_requester(original_requester_.get(), binding_.context->at("requester"));
            native(w, stage);
            sbk::edge::rauc_confirmation_lab::check_requester(original_requester_.get(), binding_.context->at("requester"));
        };
        check(original, HealthCheckStage::preflight);
        binding_.before_grant = [check](const update::UpdateWindow& w) { check(w, HealthCheckStage::prepared_grant); };
        issued_ = true;
        const auto status = command("confirm", root_ + "/scoped-mark.log");
        if (rolling_grant) {
            need(rolling_grant_.readback().has_value(), "rolling RAUC confirmation has no exact readback");
            return std::nullopt;
        }
        need(status == 0 && writes_ == 1, "scoped RAUC confirmation not complete");
        const auto intent = load_record(journal_, binding_.prefix + "intent.json", record::Kind::intent, binding_.health_records);
        const auto receipt = load_record(journal_, binding_.prefix + "receipt.json", record::Kind::receipt, binding_.health_records);
        const auto readback = environment();
        need(record::same_operation(intent, receipt) && receipt.at("context") == context &&
            (receipt.at("observed_exit") == 0 || (binding_.journal_version == 5 && receipt.at("reconciled") == true)) &&
            receipt.at("after") == hs(hash(readback.data(), readback.size())), "scoped durable readback receipt");
        return receipt;
    }
    const std::optional<RollingNorReadback>& rolling_readback() const noexcept { return rolling_grant_.readback(); }
    const std::string& op() const { return op_; } unsigned uid() const { return uid_; }
private:
    bool scoped() const { return effect_ == Effect::healthy_a || effect_ == Effect::healthy_b; }
    const char* confirmation_slot() const { return effect_ == Effect::healthy_a ? "A" : "B"; }
    std::string mark_role() const { return effect_ == Effect::confirm_b || scoped() ? "confirm" : "mark"; }
    void file(const std::string& name, const std::string& bytes, mode_t mode) {
        const auto path = root_ + '/' + name; Fd fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)); need(fd.get() >= 0, "operation file");
        write_all(fd.get(), bytes); need(!::fchown(fd.get(), 0, uid_) && !::fchmod(fd.get(), mode), "operation file protection");
    }
    void serve() {
        auto connection = high(::accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK)); std::string reason = "frame", output; bool ok{};
        try {
            need(++requests_ <= 128, "broker request quota"); ucred identity{}; socklen_t length = sizeof(identity);
            need(!::getsockopt(connection.get(), SOL_SOCKET, SO_PEERCRED, &identity, &length) && length == sizeof(identity), "peer credential");
            int raw_pidfd{-1}; length = sizeof(raw_pidfd); need(!::getsockopt(connection.get(), SOL_SOCKET, SO_PEERPIDFD, &raw_pidfd, &length), "peer pidfd"); auto peer_pidfd = high(raw_pidfd); need(length == sizeof(raw_pidfd), "peer pidfd ABI");
            pollfd alive[]{ {peer_pidfd.get(), POLLIN, 0}, {service_pidfd_.get(), POLLIN, 0} };
            pollfd readable{connection.get(), POLLIN, 0}; need(::poll(&readable, 1, 1000) > 0 && (readable.revents & POLLIN), "peer request deadline");
            std::array<char, 513> bytes{}; alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred))> controls{};
            iovec data{bytes.data(), bytes.size()}; msghdr message{}; message.msg_iov = &data; message.msg_iovlen = 1; message.msg_control = controls.data(); message.msg_controllen = controls.size();
            const auto count = ::recvmsg(connection.get(), &message, MSG_TRUNC | MSG_DONTWAIT); need(count > 0 && static_cast<std::size_t>(count) < bytes.size() && !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)), "peer frame");
            const auto* control = CMSG_FIRSTHDR(&message); need(control && control->cmsg_level == SOL_SOCKET && control->cmsg_type == SCM_CREDENTIALS && control->cmsg_len == CMSG_LEN(sizeof(ucred)), "message credentials");
            ucred sender{}; std::memcpy(&sender, CMSG_DATA(control), sizeof(sender)); need(sender.pid == identity.pid && sender.uid == identity.uid && sender.gid == identity.gid && ::poll(alive, 2, 0) == 0, "sender changed");
            reason = "peer";
            if (identity.uid != uid_ || identity.gid != uid_ || ::getsid(identity.pid) != service_.pid) { ++peer_denials_; throw std::runtime_error("foreign peer"); }
            reason = "frame"; const auto args = peer::request({bytes.data(), static_cast<std::size_t>(count)}, op_); need(args.has_value(), "peer command");
            reason = "scope";
            if (args->at(0).starts_with("get-")) {
                const auto operation = window(clock_); const auto observed = sbk::edge::platform::linux::capture_linux_nor_boot(policy_, operation); need(observed.boot != nullptr, "native boot unavailable"); const auto& facts = observed.boot->facts();
                const auto available = [&](std::string_view bootname) { return std::find(facts.order.begin(), facts.order.end(), bootname) != facts.order.end() && std::any_of(facts.attempts.begin(), facts.attempts.end(), [&](const auto& attempt) { return attempt.bootname == bootname && attempt.remaining > 0; }); };
                if (args->at(0) == "get-current") { output = facts.current_bootname; }
                else if (args->at(0) == "get-primary") { const auto name = std::find_if(facts.order.begin(), facts.order.end(), available); need(name != facts.order.end(), "no primary"); output = *name; }
                else { need(std::any_of(policy_.slots.begin(), policy_.slots.end(), [&](const auto& slot) { return slot.bootname == args->at(1); }), "unknown bootname"); output = available(args->at(1)) ? "good" : "bad"; }
                need(observed.boot->check(operation) == sbk::edge::platform::linux::ReleaseFilesError::none && ::poll(alive, 2, 0) == 0, "read context expired");
            } else {
                const auto expected = effect_ == Effect::confirm_b || scoped() ? std::vector<std::string>{"set-state", scoped() ? confirmation_slot() : "B", "good"} : std::vector<std::string>{"set-primary", effect_ == Effect::primary_a ? "A" : "B"};
                need(*args == expected, "unsupported write action");
                if (writes_ > 0) {
                    if (!binding_.rolling_grant) { (void)reconcile(journal_, binding_.prefix, boot_, binding_.health_records); }
                    ++duplicates_;
                }
                else {
                    reason = "expired"; const auto now = clock_.now();
                    if (!issued_ || !now || now->monotonic_ms >= binding_.deadline_ms) { ++expired_denials_; throw std::runtime_error("original Mark expired"); }
                    need(!binding_.rolling_grant || !binding_.rolling_grant->attempted(), "rolling health grant already attempted");
                    reason = "unavailable"; need(::poll(alive, 2, 0) == 0, "requester exited");
                    if (scoped()) { need(binding_.context.has_value() && static_cast<bool>(binding_.before_grant), "scoped writer context missing"); sbk::edge::rauc_confirmation_lab::check_requester(original_requester_.get(), binding_.context->at("requester")); }
                    else { binding_.cancellation = peer_pidfd.get(); }
                    (void)exercise(journal_, lease_, clock_, policy_, boot_, "lost-ack", &binding_); ++writes_;
                }
            }
            ok = true; reason.clear();
        } catch (...) {}
        const auto response = Json{{"version", 1}, {"ok", ok}, {"value", ok ? output : ""}, {"reason", reason}}.dump();
        if (::send(connection.get(), response.data(), response.size(), MSG_NOSIGNAL | MSG_DONTWAIT) != static_cast<ssize_t>(response.size())) { ++lost_replies_; }
    }
    int journal_, lease_; Clock& clock_; const sbk::edge::platform::linux::NorBootPolicy& policy_; std::string boot_, op_, root_; unsigned uid_{}, requests_{}, peer_denials_{}, expired_denials_{}, writes_{}, duplicates_{}, lost_replies_{};
    LabBinding binding_; RollingGrant rolling_grant_; Effect effect_; bool issued_{}, closed_{}; Fd listener_, service_pidfd_, original_requester_; Child bus_, service_;
};
}
